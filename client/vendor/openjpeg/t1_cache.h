/* Bounded raw Tier-1 reuse. Include after opj_includes.h. */
#ifndef OPJ_T1_CACHE_H
#define OPJ_T1_CACHE_H
typedef struct opj_t1_cache opj_t1_cache;
typedef struct opj_t1_slot opj_t1_slot;
/* Bytes of entries, coefficients and keys, that a cache holds at most. */
#define OPJ_T1_CACHE_SLOTS 1024u
#define OPJ_T1_CACHE_BUDGET (OPJ_T1_CACHE_SLOTS * (12288u + 64u))
opj_t1_cache *opj_t1_cache_create(void);
void opj_t1_cache_destroy(opj_t1_cache *cache);
/* Coordinator-only lookup; jobs capture the pointer before queue submission. */
opj_t1_cache *opj_active_t1_cache(void);
size_t opj_t1_cache_stat(const opj_t1_cache *cache, unsigned which);
/* Begin once per tile. The coordinator assigns each slot to at most one job. */
void opj_t1_cache_begin(opj_t1_cache *cache);
opj_t1_slot *opj_t1_cache_claim(opj_t1_cache *cache, OPJ_UINT64 ordinal, OPJ_BOOL whole,
    const opj_tcd_cblk_dec_t *block, OPJ_UINT32 orient, OPJ_UINT32 resno);
/* Raw coefficients of a block of at most 14 bitplanes, in rows of its width:
 * 8 bits each up to 6 bitplanes, and otherwise 16. */
OPJ_BOOL opj_t1_is_wide(const opj_tcd_cblk_dec_t *block);
void opj_t1_pack(const opj_tcd_cblk_dec_t *block, const OPJ_INT32 *pixels, void *packed);
void opj_t1_unpack(const opj_tcd_cblk_dec_t *block, const void *packed, OPJ_INT32 *pixels);
/* The packed coefficients of the same block in the slot, or NULL. They stay there
 * until the slot is claimed for another tile. */
const void *opj_t1_cache_find(opj_t1_slot *slot, const opj_tcd_cblk_dec_t *block,
    OPJ_UINT32 orient, OPJ_UINT32 roishift, OPJ_UINT32 style);
/* Packs and stores them. NULL if they do not fit. */
const void *opj_t1_cache_store(opj_t1_slot *slot, const opj_tcd_cblk_dec_t *block,
    OPJ_UINT32 orient, OPJ_UINT32 roishift, OPJ_UINT32 style, const OPJ_INT32 *pixels);
#endif
