/* hvc_cache.h: the client's store of delivered data-bins.
 *
 * One source owns one store. Each data-bin is identified by its class,
 * codestream and Bin-ID. Messages may append or replay identical bytes.
 * Gaps, conflicting bytes and inconsistent final sizes are rejected.
 *
 * A bin is complete once a message sets the last-byte flag. Bins stay in
 * memory for the life of the source, complete or not. A channel normally
 * skips bytes it has already sent; a replacement channel may replay them.
 * Dropping cached bytes requires a new source/channel (no subtractive model).
 * A replacement channel for the same immutable target can be synchronized
 * with hvc_cache_model without discarding the store.
 *
 * The store is a hash table of pages, each holding 16 neighbouring Bin-IDs, so
 * it holds the many codestreams of a movie; memory is its only limit. Small
 * complete bins are packed into shared chunks. Others have their own buffer.
 */
#ifndef HVC_CACHE_H
#define HVC_CACHE_H

#include <stddef.h>
#include <stdint.h>

#include "hvc_jpp.h"

#ifdef __cplusplus
extern "C" {
#endif

/* One delivered data-bin. */
typedef struct {
    uint8_t *data;
    uint32_t length;
    uint32_t packet_bytes; /* byte boundary of the confirmed packets */
    uint32_t capacity;     /* of the bin's own buffer, or 0 if it is packed */
    uint16_t layers;       /* whole precinct packets confirmed by the host */
    uint8_t  used;         /* some of this bin was received */
    uint8_t  complete;
} hvc_bin;

enum { HVC_PAGE_BINS = 16 };

struct hvc_frame;
typedef struct {
    uint64_t codestream;
    uint64_t first;          /* Bin-ID of bins[0], a multiple of HVC_PAGE_BINS */
    struct hvc_frame *frame; /* Prepared information for main-header bin 0. */
    int      bin_class;
    hvc_bin  bins[HVC_PAGE_BINS];
} hvc_page;

struct hvc_chunk;
typedef struct {
    hvc_page **pages;    /* the table: capacity / HVC_PAGE_BINS slots, a power of two */
    hvc_page *last;      /* the page of the last message */
    struct hvc_chunk *chunks; /* small complete bins, the newest chunk first */
    size_t  page_count;
    size_t  count;        /* bins held */
    size_t  capacity;     /* positions hvc_cache_at can visit */
    char error[256];     /* Empty unless the last hvc_cache_apply failed. */
} hvc_cache;

/* Prepares an empty store. */
void hvc_cache_begin(hvc_cache *cache);

/* Applies one message, accepting identical overlap and appending its new suffix.
 * Returns 0 on conflicting bytes, gaps, inconsistent final sizes, bins of 4 GiB
 * or more, or allocation failure. A rejected message leaves the stored bytes and completion unchanged. */
int hvc_cache_apply(hvc_cache *cache, const hvc_jpp_message *message);

/* Looks a bin up, or NULL when the client has not received any of it. The
 * bin stays in place until hvc_cache_release(). A complete bin's data does too;
 * hvc_cache_apply() may move the data of an unfinished one. */
const hvc_bin *hvc_cache_find(const hvc_cache *cache, int bin_class,
                               uint64_t codestream, uint64_t bin_id);

/* The page that would hold a bin, or NULL. */
hvc_page *hvc_cache_page(const hvc_cache *cache, int bin_class, uint64_t codestream,
                         uint64_t bin_id);

/* hvc_cache_find() for a walk over the Bin-IDs of one class and codestream.
 * Start with *page NULL. */
static inline hvc_bin *hvc_cache_walk(const hvc_cache *cache, int bin_class, uint64_t codestream,
                                      uint64_t bin_id, hvc_page **page) {
    hvc_bin *bin;
    if (*page == NULL || bin_id < (*page)->first || bin_id - (*page)->first >= HVC_PAGE_BINS)
        *page = hvc_cache_page(cache, bin_class, codestream, bin_id);
    if (*page == NULL) return NULL;
    bin = &(*page)->bins[bin_id % HVC_PAGE_BINS];
    return bin->used ? bin : NULL;
}

/* The bin at a position below cache->capacity and its page, or NULL. */
const hvc_bin *hvc_cache_at(const hvc_cache *cache, size_t position, const hvc_page **page);

/* Writes a comma-separated explicit JPIP cache model, in batches. Start
 * *cursor at zero and repeat until it reaches cache->capacity. Do not change
 * the cache between batches. Returns bytes written (excluding the NUL), or
 * -1 if a descriptor cannot fit or its bin class or length cannot be declared.
 * Bin identities must belong to the same supported target on the server.
 * Metadata must be complete: partial M0 declarations cannot restore the
 * server's placeholder traversal. */
int hvc_cache_model(const hvc_cache *cache, size_t *cursor, char *text, size_t size);

/* Checks a metadata range repeated while establishing a replacement channel.
 * It must match a complete cached bin exactly over that range. Never modifies
 * the cache. Unlike normal ingestion, it accepts only already-held metadata. */
int hvc_cache_match_metadata(const hvc_cache *cache, const hvc_jpp_message *message);

/* A nonempty diagnostic after a failed hvc_cache_apply(). */
const char *hvc_cache_error(const hvc_cache *cache);

/* Releases every bin. Safe on an already-released store. */
void hvc_cache_release(hvc_cache *cache);

#ifdef __cplusplus
}
#endif
#endif /* HVC_CACHE_H */
