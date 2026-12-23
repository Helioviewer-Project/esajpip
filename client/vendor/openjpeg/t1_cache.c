/* Exact byte-verified reuse, before ROI shift/dequantization. No MQ state is
 * retained. Cache allocation failure is a miss, never a decoding failure. */
#define OPJ_SKIP_POISON
#include "opj_includes.h"
#include "t1_cache.h"

/* A 2048-square level has 1024 64x64 blocks. Reserve more bytes for its
 * 1024-square prefix, where coefficients and compressed keys are larger. */
#define SLOTS 1024
#define LARGE_SLOTS (SLOTS / 4)
#define LARGE_BYTES 12288

struct opj_t1_slot {
    OPJ_BYTE *data;
    size_t hits, misses;
    OPJ_UINT32 capacity, key_size, pixel_size, limit, tag, epoch;
};

struct opj_t1_cache {
    opj_t1_slot slots[SLOTS];
    OPJ_UINT32 epoch;
};

#define SMALL_BYTES ((OPJ_T1_CACHE_BUDGET - sizeof(opj_t1_cache) - \
                      LARGE_SLOTS * LARGE_BYTES) / (SLOTS - LARGE_SLOTS))

opj_t1_cache *opj_t1_cache_create(void) {
    opj_t1_cache *c = opj_calloc(1, sizeof(*c));
    if (c) {
        for (unsigned i = 0; i < SLOTS; ++i)
            c->slots[i].limit = i < LARGE_SLOTS ? LARGE_BYTES : SMALL_BYTES;
    }
    return c;
}

void opj_t1_cache_destroy(opj_t1_cache *c) {
    if (!c) return;
    for (unsigned i = 0; i < SLOTS; ++i) opj_free(c->slots[i].data);
    opj_free(c);
}

size_t opj_t1_cache_stat(const opj_t1_cache *c, unsigned which) {
    if (!c) return 0;
    size_t total = which ? 0 : sizeof(*c);
    for (unsigned i = 0; i < SLOTS; ++i) {
        const opj_t1_slot *slot = &c->slots[i];
        total += which == 0 ? slot->capacity : which == 1 ? slot->hits : slot->misses;
    }
    return total;
}

void opj_t1_cache_begin(opj_t1_cache *c) {
    if (c && ++c->epoch == 0) {
        for (unsigned i = 0; i < SLOTS; ++i) c->slots[i].epoch = 0;
        c->epoch = 1;
    }
}

/* The coordinator visits blocks in resolution order. Whole-tile ordinals
 * are stable across upgrades. For a moving crop, prefer the block's spatial
 * position so the overlap can survive a change of window. Only one job may
 * use a slot until all components of the tile have drained. */
opj_t1_slot *opj_t1_cache_claim(opj_t1_cache *c, OPJ_UINT64 ordinal, OPJ_BOOL whole,
                               const opj_tcd_cblk_dec_t *b, OPJ_UINT32 orient, OPJ_UINT32 resno) {
    if (!c || ordinal >= SLOTS || !b->numchunks) return NULL;
    if (whole) return &c->slots[ordinal];

    OPJ_UINT32 hash = (OPJ_UINT32)b->x0 * 0x9e3779b9U + (OPJ_UINT32)b->y0 * 0x85ebca6bU +
                      (resno * 4U + orient) * 0xc2b2ae35U;
    unsigned first = b->numbps > 6 ? 0 : LARGE_SLOTS;
    unsigned count = b->numbps > 6 ? LARGE_SLOTS : SLOTS - LARGE_SLOTS;
    unsigned start = (hash ^ (hash >> 16)) % count;
    /* The probe order changes as a window moves. Prefer the previous
     * position, then evict the oldest entry. The tag is only a hint.
     * Workers still verify the entire key, including compressed bytes. */
    unsigned selected = SLOTS;
    for (unsigned i = 0; i < 16; ++i) {
        unsigned index = first + (start + i) % count;
        if (c->slots[index].epoch == c->epoch) continue;
        if (c->slots[index].tag == hash) {
            selected = index;
            break;
        }
        if (selected == SLOTS || c->slots[index].epoch < c->slots[selected].epoch)
            selected = index;
    }
    if (selected == SLOTS) return NULL;
    c->slots[selected].tag = hash;
    c->slots[selected].epoch = c->epoch;
    return &c->slots[selected];
}

/* Writes the next part of a key, or compares it with the stored one. */
static OPJ_BOOL key_part(OPJ_BYTE **p, const void *data, size_t n, OPJ_BOOL store) {
    if (n && store) memcpy(*p, data, n);
    else if (n && memcmp(*p, data, n) != 0) return OPJ_FALSE;
    *p += n;
    return OPJ_TRUE;
}

static OPJ_BOOL transfer_key(OPJ_BYTE *p, const OPJ_UINT32 *header, size_t header_size,
                             const opj_tcd_cblk_dec_t *b, OPJ_BOOL store) {
    if (!key_part(&p, header, header_size, store)) return OPJ_FALSE;
    for (OPJ_UINT32 i=0; i<b->real_num_segs; ++i) {
        if (!key_part(&p, &b->segs[i].len, 4, store) ||
                !key_part(&p, &b->segs[i].real_num_passes, 4, store)) return OPJ_FALSE;
    }
    for (OPJ_UINT32 i=0; i<b->numchunks; ++i) {
        if (!key_part(&p, &b->chunks[i].len, 4, store) ||
                !key_part(&p, b->chunks[i].data, b->chunks[i].len, store)) return OPJ_FALSE;
    }
    return OPJ_TRUE;
}

OPJ_BOOL opj_t1_cache_transfer(opj_t1_slot *slot, const opj_tcd_cblk_dec_t *b,
    OPJ_UINT32 orient, OPJ_UINT32 roishift, OPJ_UINT32 style, OPJ_INT32 *pixels, OPJ_BOOL store) {
    OPJ_UINT32 header[] = {(OPJ_UINT32)(b->x1-b->x0), (OPJ_UINT32)(b->y1-b->y0),
        orient, roishift, style, b->numbps, b->Mb, b->real_num_segs, b->numchunks};
    /* MQ coefficients carry a sign and one extra midpoint bit. */
    if (!slot || b->corrupted || !b->numchunks || roishift || b->numbps > 14 ||
            header[0] > 1024 || header[1] > 1024) return OPJ_FALSE;
    size_t count = (size_t)header[0] * header[1];
    size_t bytes = count * (b->numbps <= 6 ? 1 : 2);
    size_t size = sizeof(header);
    if (!count || count > 4096 || b->real_num_segs > (LARGE_BYTES-size)/8) return OPJ_FALSE;
    size += (size_t)b->real_num_segs*8;
    if (b->numchunks > (LARGE_BYTES-size)/4) return OPJ_FALSE;
    size += (size_t)b->numchunks*4;
    for (OPJ_UINT32 i=0; i<b->numchunks; ++i) {
        if (b->chunks[i].len > LARGE_BYTES-size) return OPJ_FALSE;
        size += b->chunks[i].len;
    }
    if (bytes + size > slot->limit) return OPJ_FALSE;
    if (!store) {
        if (slot->key_size != size || slot->pixel_size != bytes ||
                !transfer_key(slot->data + bytes, header, sizeof(header), b, OPJ_FALSE)) {
            ++slot->misses;
            return OPJ_FALSE;
        }
        if (b->numbps <= 6) {
            const int8_t *data = (const int8_t *)slot->data;
            for (size_t i = 0; i < count; ++i) pixels[i] = data[i];
        } else {
            const int16_t *data = (const int16_t *)slot->data;
            for (size_t i = 0; i < count; ++i) pixels[i] = data[i];
        }
        ++slot->hits;
        return OPJ_TRUE;
    }
    if (slot->capacity < size + bytes) {
        OPJ_BYTE *data = opj_realloc(slot->data, size + bytes);
        if (!data) return OPJ_FALSE;
        slot->data = data;
        slot->capacity = (OPJ_UINT32)(size + bytes);
    }
    slot->key_size = (OPJ_UINT32)size;
    slot->pixel_size = (OPJ_UINT32)bytes;
    if (b->numbps <= 6) {
        int8_t *data = (int8_t *)slot->data;
        for (size_t i = 0; i < count; ++i) data[i] = (int8_t)pixels[i];
    } else {
        int16_t *data = (int16_t *)slot->data;
        for (size_t i = 0; i < count; ++i) data[i] = (int16_t)pixels[i];
    }
    return transfer_key(slot->data + bytes, header, sizeof(header), b, OPJ_TRUE);
}
