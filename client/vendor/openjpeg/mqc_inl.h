/*
 * The copyright in this software is being made available under the 2-clauses
 * BSD License, included below. This software may be subject to other third
 * party and contributor rights, including patent rights, and no such rights
 * are granted under this license.
 *
 * Copyright (c) 2002-2014, Universite catholique de Louvain (UCL), Belgium
 * Copyright (c) 2002-2014, Professor Benoit Macq
 * Copyright (c) 2001-2003, David Janssens
 * Copyright (c) 2002-2003, Yannick Verschueren
 * Copyright (c) 2003-2007, Francois-Olivier Devaux
 * Copyright (c) 2003-2014, Antonin Descampe
 * Copyright (c) 2005, Herve Drolon, FreeImage Team
 * Copyright (c) 2008, Jerome Fimes, Communications & Systemes <jerome.fimes@c-s.fr>
 * All rights reserved.
 *
 * Redistribution and use in source and binary forms, with or without
 * modification, are permitted provided that the following conditions
 * are met:
 * 1. Redistributions of source code must retain the above copyright
 *    notice, this list of conditions and the following disclaimer.
 * 2. Redistributions in binary form must reproduce the above copyright
 *    notice, this list of conditions and the following disclaimer in the
 *    documentation and/or other materials provided with the distribution.
 *
 * THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS `AS IS'
 * AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE
 * IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE
 * ARE DISCLAIMED.  IN NO EVENT SHALL THE COPYRIGHT OWNER OR CONTRIBUTORS BE
 * LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR
 * CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF
 * SUBSTITUTE GOODS OR SERVICES; LOSS OF USE, DATA, OR PROFITS; OR BUSINESS
 * INTERRUPTION) HOWEVER CAUSED AND ON ANY THEORY OF LIABILITY, WHETHER IN
 * CONTRACT, STRICT LIABILITY, OR TORT (INCLUDING NEGLIGENCE OR OTHERWISE)
 * ARISING IN ANY WAY OUT OF THE USE OF THIS SOFTWARE, EVEN IF ADVISED OF THE
 * POSSIBILITY OF SUCH DAMAGE.
 */

#ifndef OPJ_MQC_INL_H
#define OPJ_MQC_INL_H

/* For decoder passes specialized by their constant arguments. */
#if defined(__GNUC__)
#define OPJ_ALWAYS_INLINE __inline__ __attribute__((always_inline))
#define OPJ_NOINLINE __attribute__((noinline))
#else
#define OPJ_ALWAYS_INLINE INLINE
#define OPJ_NOINLINE
#endif

/**
Decode a symbol using raw-decoder. Cfr p.506 TAUBMAN
@param mqc MQC handle
@return Returns the decoded symbol (0 or 1)
*/
static OPJ_ALWAYS_INLINE OPJ_UINT32 opj_mqc_raw_decode(opj_mqc_t *mqc)
{
    OPJ_UINT32 d;
    if (mqc->ct == 0) {
        /* Given opj_mqc_raw_init_dec() we know that at some point we will */
        /* have a 0xFF 0xFF artificial marker */
        if (mqc->c == 0xff) {
            if (*mqc->bp  > 0x8f) {
                mqc->c = 0xff;
                mqc->ct = 8;
            } else {
                mqc->c = *mqc->bp;
                mqc->bp ++;
                mqc->ct = 7;
            }
        } else {
            mqc->c = *mqc->bp;
            mqc->bp ++;
            mqc->ct = 8;
        }
    }
    mqc->ct--;
    d = ((OPJ_UINT32)mqc->c >> mqc->ct) & 0x01U;

    return d;
}


/* The four bytes at p as a big-endian number. */
static INLINE OPJ_UINT32 opj_mqc_load_be32(const OPJ_BYTE *p)
{
    OPJ_UINT32 v;
    memcpy(&v, p, sizeof(v));
#if defined(OPJ_BIG_ENDIAN)
    return v;
#elif defined(__GNUC__)
    return __builtin_bswap32(v);
#else
    return ((v & 0xffU) << 24) | ((v & 0xff00U) << 8) |
           ((v >> 8) & 0xff00U) | (v >> 24);
#endif
}

/* Whether none of the four bytes at p is 0xff. */
static INLINE OPJ_BOOL opj_mqc_no_ff32(const OPJ_BYTE *p)
{
    OPJ_UINT32 v;
    memcpy(&v, p, sizeof(v));
    v = ~v;
    /* Nonzero exactly when a byte of v is zero. */
    return ((v - 0x01010101U) & ~v & 0x80808080U) == 0;
}

/* c holds the 16-bit code value in its top bits (48..63) and buffers up to 48
 * following bits below it. ct is the number of buffered bits, at most 16 when
 * a refill starts. A refill adds whole bytes, four at a time when no 0xff
 * byte stuffing is involved. Reading ahead only adds bits below the ones in
 * use, so decisions do not change. */
#define opj_mqc_bytein_macro(mqc, c, ct) \
{ \
        const OPJ_BYTE *bp_ = mqc->bp; \
        /* Given opj_mqc_init_dec() we know that at some point we will */ \
        /* have a 0xFF 0xFF artificial marker */ \
        /* With three bytes to end, bp_[4] is still in the marker. */ \
        if (mqc->end - bp_ >= 3 && opj_mqc_no_ff32(bp_)) { \
            c += (OPJ_UINT64)opj_mqc_load_be32(bp_ + 1) << (16 - ct); \
            mqc->bp += 4; \
            ct += 32; \
        } else { \
            do { \
                if (*mqc->bp == 0xff) { \
                    if (mqc->bp[1] > 0x8f) { \
                        c += (OPJ_UINT64)0xff << (40 - ct); \
                        ct += 8; \
                        mqc->end_of_byte_stream_counter ++; \
                    } else { \
                        mqc->bp++; \
                        c += (OPJ_UINT64)*mqc->bp << (41 - ct); \
                        ct += 7; \
                    } \
                } else { \
                    mqc->bp++; \
                    c += (OPJ_UINT64)*mqc->bp << (40 - ct); \
                    ct += 8; \
                } \
            } while (ct <= 40); \
        } \
}

/* The decoder's interval, held in registers during a pass. Both values are
 * left-aligned: a in bits 48..63, and c as in mqc->c. */
typedef struct {
    OPJ_UINT64 a, c;
    OPJ_UINT32 ct;
} opj_mqc_regs_t;

#define OPJ_MQC_QE_MASK ((OPJ_UINT64)0xffff << 48)

static OPJ_ALWAYS_INLINE opj_mqc_regs_t opj_mqc_load_regs(const opj_mqc_t *mqc)
{
    opj_mqc_regs_t r;
    r.a = (OPJ_UINT64)mqc->a << 48;
    r.c = mqc->c;
    r.ct = mqc->ct;
    return r;
}

static OPJ_ALWAYS_INLINE void opj_mqc_store_regs(opj_mqc_t *mqc, const opj_mqc_regs_t *r)
{
    mqc->a = (OPJ_UINT32)(r->a >> 48);
    mqc->c = r->c;
    mqc->ct = r->ct;
}

/* The left shift that brings a nonzero a to at least 0x8000 << 48. */
static OPJ_ALWAYS_INLINE OPJ_UINT32 opj_mqc_renorm_shift(OPJ_UINT64 a)
{
#if defined(__GNUC__)
    return (OPJ_UINT32)__builtin_clzll(a);
#elif defined(_MSC_VER)
    unsigned long msb;
    _BitScanReverse(&msb, (unsigned long)(a >> 32));
    return 31U - (OPJ_UINT32)msb;
#else
    OPJ_UINT32 n = 0;
    for (; !(a >> 63); a <<= 1) {
        ++n;
    }
    return n;
#endif
}

#if defined(__GNUC__) || defined(__clang__)
#define OPJ_MQC_LIKELY(x)   __builtin_expect(!!(x), 1)
#define OPJ_MQC_UNLIKELY(x) __builtin_expect(!!(x), 0)
#else
#define OPJ_MQC_LIKELY(x)   (x)
#define OPJ_MQC_UNLIKELY(x) (x)
#endif

#if defined(__has_attribute)
#if __has_attribute(preserve_most) && (defined(__aarch64__) || defined(__x86_64__))
#define OPJ_MQC_PRESERVE_MOST __attribute__((preserve_most))
#endif
#endif

#ifdef OPJ_MQC_PRESERVE_MOST
/* A call that keeps nearly all registers, so that the rare refill does not make
 * a pass spill its state around each decision. */
typedef struct {
    OPJ_UINT64 c;
    OPJ_UINT32 ct;
} opj_mqc_refill_t;

static OPJ_NOINLINE OPJ_MQC_PRESERVE_MOST opj_mqc_refill_t opj_mqc_refill(
        opj_mqc_t *mqc, OPJ_UINT64 c, OPJ_UINT32 ct)
{
    opj_mqc_refill_t out;
    opj_mqc_bytein_macro(mqc, c, ct);
    out.c = c;
    out.ct = ct;
    return out;
}
#endif

static OPJ_ALWAYS_INLINE void opj_mqc_renormd(opj_mqc_t *mqc, opj_mqc_regs_t *r,
                                   OPJ_UINT32 shift)
{
    if (OPJ_MQC_UNLIKELY(shift > r->ct)) {
#ifdef OPJ_MQC_PRESERVE_MOST
        opj_mqc_refill_t ref = opj_mqc_refill(mqc, r->c, r->ct);
        r->c = ref.c;
        r->ct = ref.ct;
#else
        opj_mqc_bytein_macro(mqc, r->c, r->ct);
#endif
    }
    r->a <<= shift;
    r->c <<= shift;
    r->ct -= shift;
}

/* Keeps a value in a register: compilers otherwise merge the two loads below
 * into one that waits for the decision. */
#if defined(__GNUC__)
#define opj_mqc_keep(x) __asm__("" : "+r"(x))
#else
#define opj_mqc_keep(x) (void)(x)
#endif

/* Implements ISO 15444-1 C.3.2 Decoding a decision (DECODE), for contexts
 * whose symbols are close to random: selects replace the LPS/MPS branches, so
 * a mispredicted symbol costs no branch. Both possible next states are loaded
 * while the decision is pending, as decisions in one context depend on each
 * other. state is *ctx, which a caller can load ahead. */
static OPJ_ALWAYS_INLINE OPJ_UINT32 opj_mqc_decode_state(opj_mqc_t *mqc,
        opj_mqc_regs_t *r, OPJ_UINT64 *ctx, OPJ_UINT64 state)
{
    const OPJ_BYTE *const next = (const OPJ_BYTE *)opj_mqc_dstates_next +
                                 (OPJ_UINT32)state;
    OPJ_UINT64 after_mps = ((const OPJ_UINT64 *)next)[0];
    OPJ_UINT64 after_lps = ((const OPJ_UINT64 *)next)[1];
    const OPJ_UINT64 qe = state & OPJ_MQC_QE_MASK;
    const OPJ_UINT64 rest = r->a - qe;
    const OPJ_UINT64 above = r->c - qe;
    const OPJ_BOOL low = r->c < qe;         /* the lower subinterval */
    const OPJ_BOOL exchange = rest < qe;    /* the MPS has the smaller one */
    OPJ_UINT64 upper, lower;

    opj_mqc_keep(after_mps);
    opj_mqc_keep(after_lps);
    /* Without a renormalization the state stays. That is only possible in the
     * upper subinterval, and then rest is at least qe. */
    upper = rest >> 63 ? state : after_mps;
    opj_mqc_keep(upper);
    upper = exchange ? after_lps : upper;
    lower = exchange ? after_mps : after_lps;
    opj_mqc_keep(upper);
    opj_mqc_keep(lower);
    *ctx = low ? lower : upper;

    r->c = low ? r->c : above;
    r->a = low ? qe : rest;
    opj_mqc_renormd(mqc, r, opj_mqc_renorm_shift(r->a));
    return (OPJ_UINT32)(state >> 32 & 1) ^ (OPJ_UINT32)low ^ (OPJ_UINT32)exchange;
}

static OPJ_ALWAYS_INLINE OPJ_UINT32 opj_mqc_decode(opj_mqc_t *mqc,
        opj_mqc_regs_t *r, OPJ_UINT64 *ctx)
{
    return opj_mqc_decode_state(mqc, r, ctx, *ctx);
}

/* Uniform context (state 46, Qe = 0x5601, MPS = 0): never changes state. */
static OPJ_ALWAYS_INLINE OPJ_UINT32 opj_mqc_decode_uni(opj_mqc_t *mqc,
        opj_mqc_regs_t *r)
{
    const OPJ_UINT64 qe = (OPJ_UINT64)0x5601 << 48;
    const OPJ_UINT64 rest = r->a - qe;
    const OPJ_UINT64 above = r->c - qe;
    const OPJ_BOOL low = r->c < qe;
    const OPJ_BOOL exchange = rest < qe;
    r->c = low ? r->c : above;
    r->a = low ? qe : rest;
    opj_mqc_renormd(mqc, r, opj_mqc_renorm_shift(r->a));
    return (OPJ_UINT32)low ^ (OPJ_UINT32)exchange;
}

/* The same decision for contexts with a predictable symbol. */
static OPJ_ALWAYS_INLINE OPJ_UINT32 opj_mqc_decode_skewed(opj_mqc_t *mqc,
        opj_mqc_regs_t *r, OPJ_UINT64 *ctx)
{
    const OPJ_UINT64 state = *ctx;
    const OPJ_UINT64 qe = state & OPJ_MQC_QE_MASK;
    const OPJ_UINT64 rest = r->a - qe;
    OPJ_UINT32 exchange;

    if (OPJ_MQC_LIKELY(r->c >= qe)) {
        r->c -= qe;
        r->a = rest;
        if (OPJ_MQC_LIKELY(rest >> 63)) {
            return (OPJ_UINT32)(state >> 32) & 1;
        }
        exchange = rest < qe;
    } else {
        r->a = qe;
        exchange = rest >= qe;
    }
    *ctx = ((const OPJ_UINT64 *)((const OPJ_BYTE *)opj_mqc_dstates_next +
                                 (OPJ_UINT32)state))[exchange];
    opj_mqc_renormd(mqc, r, opj_mqc_renorm_shift(r->a));
    return ((OPJ_UINT32)(state >> 32) & 1) ^ exchange;
}

#define DOWNLOAD_MQC_VARIABLES(mqc, curctx, a, c, ct) \
        register const opj_mqc_state_t **curctx = mqc->curctx; \
        register OPJ_UINT64 c = mqc->c; \
        register OPJ_UINT32 a = mqc->a; \
        register OPJ_UINT32 ct = mqc->ct

#define UPLOAD_MQC_VARIABLES(mqc, curctx, a, c, ct) \
        mqc->curctx = curctx; \
        mqc->c = c; \
        mqc->a = a; \
        mqc->ct = ct;

/**
Output a byte, doing bit-stuffing if necessary.
After a 0xff byte, the next byte must be smaller than 0x90.
@param mqc MQC handle
*/
void opj_mqc_byteout(opj_mqc_t *mqc);

/**
Renormalize mqc->a and mqc->c while encoding, so that mqc->a stays between 0x8000 and 0x10000
@param mqc MQC handle
@param a_ value of mqc->a
@param c_ value of mqc->c_
@param ct_ value of mqc->ct_
*/
#define opj_mqc_renorme_macro(mqc, a_, c_, ct_) \
{ \
    do { \
        a_ <<= 1; \
        c_ <<= 1; \
        ct_--; \
        if (ct_ == 0) { \
            mqc->c = c_; \
            opj_mqc_byteout(mqc); \
            c_ = mqc->c; \
            ct_ = mqc->ct; \
        } \
    } while( (a_ & 0x8000) == 0); \
}

#define opj_mqc_codemps_macro(mqc, curctx, a, c, ct) \
{ \
    a -= (*curctx)->qeval; \
    if ((a & 0x8000) == 0) { \
        if (a < (*curctx)->qeval) { \
            a = (*curctx)->qeval; \
        } else { \
            c += (*curctx)->qeval; \
        } \
        *curctx = (*curctx)->nmps; \
        opj_mqc_renorme_macro(mqc, a, c, ct); \
    } else { \
        c += (*curctx)->qeval; \
    } \
}

#define opj_mqc_codelps_macro(mqc, curctx, a, c, ct) \
{ \
    a -= (*curctx)->qeval; \
    if (a < (*curctx)->qeval) { \
        c += (*curctx)->qeval; \
    } else { \
        a = (*curctx)->qeval; \
    } \
    *curctx = (*curctx)->nlps; \
    opj_mqc_renorme_macro(mqc, a, c, ct); \
}

#define opj_mqc_encode_macro(mqc, curctx, a, c, ct, d) \
{ \
    if ((*curctx)->mps == (d)) { \
        opj_mqc_codemps_macro(mqc, curctx, a, c, ct); \
    } else { \
        opj_mqc_codelps_macro(mqc, curctx, a, c, ct); \
    } \
}


#define opj_mqc_bypass_enc_macro(mqc, c, ct, d) \
{\
    if (ct == BYPASS_CT_INIT) {\
        ct = 8;\
    }\
    ct--;\
    c = c + ((d) << ct);\
    if (ct == 0) {\
        *mqc->bp = (OPJ_BYTE)c;\
        ct = 8;\
        /* If the previous byte was 0xff, make sure that the next msb is 0 */ \
        if (*mqc->bp == 0xff) {\
            ct = 7;\
        }\
        mqc->bp++;\
        c = 0;\
    }\
}

#endif /* OPJ_MQC_INL_H */
