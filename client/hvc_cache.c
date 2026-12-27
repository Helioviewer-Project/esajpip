/* hvc_cache.c: see hvc_cache.h. */
#include "hvc_cache.h"
#include "hvc_frame.h"

#include <stdlib.h>
#include <string.h>
#include <inttypes.h>
#include <limits.h>
#include <stdio.h>

void hvc_cache_begin(hvc_cache *cache) {
    *cache = (hvc_cache){0};
}

/* Complete bins are never removed or resized, so small ones need no allocation
 * each. */
struct hvc_chunk {
    struct hvc_chunk *next;
    size_t used;
    uint8_t data[];
};

enum {
    CHUNK_BYTES = (32 << 10) - (int) sizeof(struct hvc_chunk),
    PACKED_BYTES = CHUNK_BYTES / 4, /* of the largest bin in a chunk */
    OPEN_CHUNKS = 4                 /* the newest ones, which may have room */
};

/* Unsigned arithmetic that wraps on purpose, which Clang's
 * -fsanitize=integer would report. */
#if defined(__clang__)
#define WRAPS __attribute__((no_sanitize("unsigned-integer-overflow", "unsigned-shift-base")))
#else
#define WRAPS
#endif

/* The table is open-addressed: a page sits at the first free slot from the one
 * its identity hashes to, and the table is at most half full. */
WRAPS static size_t Slot(hvc_page *const *pages, size_t slots, int bin_class,
                         uint64_t codestream, uint64_t first) {
    uint64_t hash = (codestream * 8 + (uint64_t) bin_class) * UINT64_C(0x9E3779B97F4A7C15) ^
                    first;
    size_t index;
    hash ^= hash >> 31;
    hash *= UINT64_C(0xBF58476D1CE4E5B9);
    hash ^= hash >> 29;
    for (index = (size_t) hash & (slots - 1); pages[index] != NULL;
         index = (index + 1) & (slots - 1)) {
        if (pages[index]->bin_class == bin_class && pages[index]->codestream == codestream &&
            pages[index]->first == first)
            break;
    }
    return index;
}

hvc_page *hvc_cache_page(const hvc_cache *cache, int bin_class, uint64_t codestream,
                         uint64_t bin_id) {
    hvc_page *last = cache->last;
    uint64_t first = bin_id - bin_id % HVC_PAGE_BINS;
    if (cache->capacity == 0) return NULL;
    if (last != NULL && last->first == first && last->codestream == codestream &&
        last->bin_class == bin_class)
        return last;
    return cache->pages[Slot(cache->pages, cache->capacity / HVC_PAGE_BINS, bin_class,
                             codestream, first)];
}

const hvc_bin *hvc_cache_find(const hvc_cache *cache, int bin_class,
                               uint64_t codestream, uint64_t bin_id) {
    hvc_page *page = NULL;
    return hvc_cache_walk(cache, bin_class, codestream, bin_id, &page);
}

const hvc_bin *hvc_cache_at(const hvc_cache *cache, size_t position, const hvc_page **page) {
    const hvc_bin *bin;
    *page = cache->pages[position / HVC_PAGE_BINS];
    if (*page == NULL) return NULL;
    bin = &(*page)->bins[position % HVC_PAGE_BINS];
    return bin->used ? bin : NULL;
}

/* Adds an empty page. A failure leaves the table as it was. */
static hvc_page *AddPage(hvc_cache *cache, const hvc_jpp_message *message) {
    size_t slots = cache->capacity / HVC_PAGE_BINS, index;
    hvc_page *page;
    if (2 * (cache->page_count + 1) > slots) {
        size_t wider = slots ? slots * 2 : 16;
        hvc_page **pages;
        if (wider > SIZE_MAX / HVC_PAGE_BINS) return NULL;
        pages = (hvc_page **) calloc(wider, sizeof *pages);
        if (pages == NULL) return NULL;
        for (index = 0; index < slots; index++) {
            page = cache->pages[index];
            if (page != NULL)
                pages[Slot(pages, wider, page->bin_class, page->codestream, page->first)] = page;
        }
        free(cache->pages);
        cache->pages = pages;
        cache->capacity = wider * HVC_PAGE_BINS;
        slots = wider;
    }
    page = (hvc_page *) calloc(1, sizeof *page);
    if (page == NULL) return NULL;
    page->bin_class = message->bin_class;
    page->codestream = message->codestream;
    page->first = message->bin_id - message->bin_id % HVC_PAGE_BINS;
    cache->pages[Slot(cache->pages, slots, page->bin_class, page->codestream, page->first)] = page;
    cache->page_count++;
    return page;
}

/* Space for a small complete bin. */
static uint8_t *Pack(hvc_cache *cache, size_t size) {
    struct hvc_chunk *chunk = cache->chunks;
    int tried;
    for (tried = 0; chunk != NULL && size > CHUNK_BYTES - chunk->used; chunk = chunk->next)
        if (++tried == OPEN_CHUNKS) {
            chunk = NULL;
            break;
        }
    if (chunk == NULL) {
        chunk = (struct hvc_chunk *) malloc(sizeof *chunk + CHUNK_BYTES);
        if (chunk == NULL) return NULL;
        chunk->used = 0;
        chunk->next = cache->chunks;
        cache->chunks = chunk;
    }
    chunk->used += size;
    return chunk->data + chunk->used - size;
}

/* Grows an unfinished bin's buffer geometrically. */
static int Reserve(hvc_bin *bin, size_t needed) {
    size_t capacity = bin->capacity ? bin->capacity : 256;
    uint8_t *grown;
    if (needed <= bin->capacity) return 0;
    while (capacity < needed) capacity = capacity <= UINT32_MAX / 2 ? capacity * 2 : UINT32_MAX;
    grown = (uint8_t *) realloc(bin->data, capacity);
    if (grown == NULL) return -1;
    bin->data = grown;
    bin->capacity = (uint32_t) capacity;
    return 0;
}

/* Completes a bin with the bytes that follow the ones it holds. */
static int Complete(hvc_cache *cache, hvc_bin *bin, const uint8_t *suffix, size_t count) {
    size_t size = bin->length + count;
    uint8_t *data = NULL;
    if (size > PACKED_BYTES) {
        data = (uint8_t *) realloc(bin->data, size);
        if (data == NULL) return -1;
        bin->capacity = (uint32_t) size;
    } else if (size != 0) {
        data = Pack(cache, size);
        if (data == NULL) return -1;
        if (bin->length != 0) memcpy(data, bin->data, bin->length);
        if (bin->capacity != 0) free(bin->data);
        bin->capacity = 0;
    }
    if (count != 0) memcpy(data + bin->length, suffix, count);
    bin->data = data;
    bin->length = (uint32_t) size;
    bin->complete = 1;
    return 0;
}

int hvc_cache_apply(hvc_cache *cache, const hvc_jpp_message *message) {
    hvc_page *page = hvc_cache_page(cache, message->bin_class, message->codestream,
                                    message->bin_id);
    hvc_bin *bin = page != NULL ? &page->bins[message->bin_id % HVC_PAGE_BINS] : NULL;
    size_t needed, held = bin != NULL ? bin->length : 0, overlap;
    const uint8_t *suffix;

    cache->error[0] = 0;

    if (message->offset > UINT32_MAX || message->length > UINT32_MAX - message->offset) {
        strcpy(cache->error, "Data-bin range reaches 4 GiB");
        return 0;
    }
    needed = (size_t) message->offset + (size_t) message->length;

    if (message->offset > held) {
        strcpy(cache->error, "Message leaves a gap in the data-bin");
        return 0;
    }
    if ((bin != NULL && bin->complete && needed > held) ||
        (message->last_byte && needed < held)) {
        snprintf(cache->error, sizeof cache->error,
                 "Message disagrees with the data-bin's final size: class=%d, "
                 "codestream=%" PRIu64 ", bin=%" PRIu64 ", stored=%zu (final=%d), "
                 "incoming-end=%zu (final=%d)",
                 message->bin_class, message->codestream, message->bin_id,
                 held, bin->complete, needed, message->last_byte);
        return 0;
    }
    overlap = held - (size_t)message->offset;
    if (overlap > message->length) overlap = (size_t)message->length;
    if (overlap != 0 && memcmp(bin->data + (size_t)message->offset,
                                message->data, overlap) != 0) {
        strcpy(cache->error, "Message conflicts with cached data-bin bytes");
        return 0;
    }
    if (page == NULL) {
        page = AddPage(cache, message);
        if (page == NULL) {
            strcpy(cache->error, "Out of memory for the data-bin table");
            return 0;
        }
        bin = &page->bins[message->bin_id % HVC_PAGE_BINS];
    }
    cache->last = page;
    suffix = overlap ? message->data + overlap : message->data;
    if (message->last_byte && !bin->complete) {
        if (Complete(cache, bin, suffix, needed - held) != 0) {
            strcpy(cache->error, "Out of memory for a data-bin");
            return 0;
        }
    } else if (needed > held) {
        if (Reserve(bin, needed) != 0) {
            strcpy(cache->error, "Out of memory for a data-bin");
            return 0;
        }
        memcpy(bin->data + held, suffix, needed - held);
        bin->length = (uint32_t) needed;
    }
    if (!bin->used) {
        bin->used = 1;
        cache->count++;
    }
    return 1;
}

const char *hvc_cache_error(const hvc_cache *cache) {
    return cache->error;
}

int hvc_cache_model(const hvc_cache *cache, size_t *cursor, char *text, size_t size) {
    size_t used = 0;
    if (size == 0) return -1;
    text[0] = '\0';
    while (*cursor < cache->capacity) {
        const hvc_page *page;
        const hvc_bin *bin = hvc_cache_at(cache, *cursor, &page);
        uint64_t bin_id;
        char descriptor[128];
        int length;
        const char *kind;
        if (bin == NULL || (!bin->complete && bin->length == 0)) {
            ++*cursor;
            continue;
        }
        bin_id = page->first + *cursor % HVC_PAGE_BINS;
        switch (page->bin_class) {
        case HVC_BIN_META_DATA: kind = "M"; break;
        case HVC_BIN_MAIN_HEADER: kind = "Hm"; break;
        case HVC_BIN_TILE_HEADER: kind = "H"; break;
        case HVC_BIN_PRECINCT: kind = "P"; break;
        default: return -1;
        }
        if ((page->bin_class == HVC_BIN_META_DATA && !bin->complete) ||
            (!bin->complete && bin->length >= INT_MAX) || bin_id > INT_MAX ||
            ((page->bin_class == HVC_BIN_MAIN_HEADER || page->bin_class == HVC_BIN_TILE_HEADER) &&
             bin_id != 0)) return -1;
        if (page->bin_class == HVC_BIN_META_DATA)
            length = snprintf(descriptor, sizeof descriptor, "M%" PRIu64, bin_id);
        else if (page->bin_class == HVC_BIN_MAIN_HEADER)
            length = snprintf(descriptor, sizeof descriptor, "[%" PRIu64 "]Hm", page->codestream);
        else
            length = snprintf(descriptor, sizeof descriptor, "[%" PRIu64 "]%s%" PRIu64,
                              page->codestream, kind, bin_id);
        if (!bin->complete)
            length += snprintf(descriptor + length, sizeof descriptor - (size_t)length,
                               ":%" PRIu32, bin->length);
        if (length < 0 || (size_t)length >= sizeof descriptor) return -1;
        if (used + (used != 0) + (size_t)length >= size)
            return used ? (int)used : -1;
        if (used) text[used++] = ',';
        memcpy(text + used, descriptor, (size_t)length + 1);
        used += (size_t)length;
        ++*cursor;
    }
    return (int)used;
}

int hvc_cache_match_metadata(const hvc_cache *cache, const hvc_jpp_message *message) {
    const hvc_bin *bin;
    if (message->bin_class != HVC_BIN_META_DATA) return 0;
    bin = hvc_cache_find(cache, HVC_BIN_META_DATA, message->codestream, message->bin_id);
    if (bin == NULL || !bin->complete || message->offset > bin->length ||
        message->length > bin->length - (size_t)message->offset ||
        (message->last_byte && message->offset + message->length != bin->length)) return 0;
    return message->length == 0 ||
           memcmp(bin->data + (size_t)message->offset, message->data,
                  (size_t)message->length) == 0;
}

void hvc_cache_release(hvc_cache *cache) {
    size_t slot, index;
    for (slot = 0; slot < cache->capacity / HVC_PAGE_BINS; slot++) {
        hvc_page *page = cache->pages[slot];
        if (page == NULL) continue;
        for (index = 0; index < HVC_PAGE_BINS; index++)
            if (page->bins[index].capacity != 0) free(page->bins[index].data);
        hvc_frame_free(page->frame);
        free(page);
    }
    while (cache->chunks != NULL) {
        struct hvc_chunk *next = cache->chunks->next;
        free(cache->chunks);
        cache->chunks = next;
    }
    free(cache->pages);
    *cache = (hvc_cache){0};
}
