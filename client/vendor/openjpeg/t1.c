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
 * Copyright (c) 2007, Callum Lerwick <seg@haxxed.com>
 * Copyright (c) 2012, Carl Hetherington
 * Copyright (c) 2017, IntoPIX SA <support@intopix.com>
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

#define OPJ_SKIP_POISON
#include "opj_includes.h"
#include "t1_cache.h"
#include "simd_128.h"

#if (defined(__AVX2__) || defined(__AVX512F__))
#include <immintrin.h>
#endif

#if defined(__GNUC__)
#pragma GCC poison malloc calloc realloc free
#endif

#include "t1_luts.h"
#include "t1_dec_luts.h"

/** @defgroup T1 T1 - Implementation of the tier-1 coding */
/*@{*/

#define T1_FLAGS(x, y) (t1->flags[x + 1 + ((y / 4) + 1) * (t1->w+2)])

#define opj_t1_setcurctx(curctx, ctxno)  curctx = &(mqc)->ctxs[(OPJ_UINT32)(ctxno)]

/* Macros to deal with signed integer with just MSB bit set for
 * negative values (smr = signed magnitude representation) */
#define opj_smr_abs(x)  (((OPJ_UINT32)(x)) & 0x7FFFFFFFU)
#define opj_smr_sign(x) (((OPJ_UINT32)(x)) >> 31)
#define opj_to_smr(x)   ((x) >= 0 ? (OPJ_UINT32)(x) : ((OPJ_UINT32)(-x) | 0x80000000U))


/** @name Local static functions */
/*@{*/

static INLINE OPJ_BYTE opj_t1_getctxno_zc(opj_mqc_t *mqc, OPJ_UINT32 f);
static INLINE OPJ_UINT32 opj_t1_getctxno_mag(OPJ_UINT32 f);
static OPJ_INT16 opj_t1_getnmsedec_sig(OPJ_UINT32 x, OPJ_UINT32 bitpos);
static OPJ_INT16 opj_t1_getnmsedec_ref(OPJ_UINT32 x, OPJ_UINT32 bitpos);
static INLINE void opj_t1_update_flags(opj_flag_t *flagsp, OPJ_UINT32 ci,
                                       OPJ_UINT32 s, OPJ_UINT32 stride,
                                       OPJ_UINT32 vsc);


/**
Encode refinement pass
*/
static void opj_t1_enc_refpass(opj_t1_t *t1,
                               OPJ_INT32 bpno,
                               OPJ_INT32 *nmsedec,
                               OPJ_BYTE type);

/**
Encode clean-up pass
*/
static void opj_t1_enc_clnpass(
    opj_t1_t *t1,
    OPJ_INT32 bpno,
    OPJ_INT32 *nmsedec,
    OPJ_UINT32 cblksty);

static OPJ_FLOAT64 opj_t1_getwmsedec(
    OPJ_INT32 nmsedec,
    OPJ_UINT32 compno,
    OPJ_UINT32 level,
    OPJ_UINT32 orient,
    OPJ_INT32 bpno,
    OPJ_UINT32 qmfbid,
    OPJ_FLOAT64 stepsize,
    OPJ_UINT32 numcomps,
    const OPJ_FLOAT64 * mct_norms,
    OPJ_UINT32 mct_numcomps);

/** Return "cumwmsedec" that should be used to increase tile->distotile */
static double opj_t1_encode_cblk(opj_t1_t *t1,
                                 opj_tcd_cblk_enc_t* cblk,
                                 OPJ_UINT32 orient,
                                 OPJ_UINT32 compno,
                                 OPJ_UINT32 level,
                                 OPJ_UINT32 qmfbid,
                                 OPJ_FLOAT64 stepsize,
                                 OPJ_UINT32 cblksty,
                                 OPJ_UINT32 numcomps,
                                 const OPJ_FLOAT64 * mct_norms,
                                 OPJ_UINT32 mct_numcomps);

/**
Decode 1 code-block
@param t1 T1 handle
@param cblk Code-block coding parameters
@param orient
@param roishift Region of interest shifting value
@param cblksty Code-block style
@param p_manager the event manager
@param p_manager_mutex mutex for the event manager
@param check_pterm whether PTERM correct termination should be checked
*/
static OPJ_BOOL opj_t1_decode_cblk(opj_t1_t *t1,
                                   opj_tcd_cblk_dec_t* cblk,
                                   OPJ_UINT32 orient,
                                   OPJ_UINT32 roishift,
                                   OPJ_UINT32 cblksty,
                                   opj_event_mgr_t *p_manager,
                                   opj_mutex_t* p_manager_mutex,
                                   OPJ_BOOL check_pterm);

/**
Decode 1 HT code-block
@param t1 T1 handle
@param cblk Code-block coding parameters
@param orient
@param roishift Region of interest shifting value
@param cblksty Code-block style
@param p_manager the event manager
@param p_manager_mutex mutex for the event manager
@param check_pterm whether PTERM correct termination should be checked
*/
OPJ_BOOL opj_t1_ht_decode_cblk(opj_t1_t *t1,
                               opj_tcd_cblk_dec_t* cblk,
                               OPJ_UINT32 orient,
                               OPJ_UINT32 roishift,
                               OPJ_UINT32 cblksty,
                               opj_event_mgr_t *p_manager,
                               opj_mutex_t* p_manager_mutex,
                               OPJ_BOOL check_pterm);


static OPJ_BOOL opj_t1_allocate_buffers(opj_t1_t *t1,
                                        OPJ_UINT32 w,
                                        OPJ_UINT32 h,
                                        OPJ_BOOL clear_data);

/*@}*/

/*@}*/

/* ----------------------------------------------------------------------- */

static INLINE OPJ_BYTE opj_t1_getctxno_zc(opj_mqc_t *mqc, OPJ_UINT32 f)
{
    return mqc->lut_ctxno_zc_orient[(f & T1_SIGMA_NEIGHBOURS)];
}

static INLINE OPJ_UINT32 opj_t1_getctxtno_sc_or_spb_index(OPJ_UINT32 fX,
        OPJ_UINT32 pfX,
        OPJ_UINT32 nfX,
        OPJ_UINT32 ci)
{
    /*
      0 pfX T1_CHI_THIS           T1_LUT_SGN_W
      1 tfX T1_SIGMA_1            T1_LUT_SIG_N
      2 nfX T1_CHI_THIS           T1_LUT_SGN_E
      3 tfX T1_SIGMA_3            T1_LUT_SIG_W
      4  fX T1_CHI_(THIS - 1)     T1_LUT_SGN_N
      5 tfX T1_SIGMA_5            T1_LUT_SIG_E
      6  fX T1_CHI_(THIS + 1)     T1_LUT_SGN_S
      7 tfX T1_SIGMA_7            T1_LUT_SIG_S
    */

    OPJ_UINT32 lu = (fX >> (ci * 3U)) & (T1_SIGMA_1 | T1_SIGMA_3 | T1_SIGMA_5 |
                                         T1_SIGMA_7);

    lu |= (pfX >> (T1_CHI_THIS_I      + (ci * 3U))) & (1U << 0);
    lu |= (nfX >> (T1_CHI_THIS_I - 2U + (ci * 3U))) & (1U << 2);
    if (ci == 0U) {
        lu |= (fX >> (T1_CHI_0_I - 4U)) & (1U << 4);
    } else {
        lu |= (fX >> (T1_CHI_1_I - 4U + ((ci - 1U) * 3U))) & (1U << 4);
    }
    lu |= (fX >> (T1_CHI_2_I - 6U + (ci * 3U))) & (1U << 6);
    return lu;
}

static INLINE OPJ_BYTE opj_t1_getctxno_sc(OPJ_UINT32 lu)
{
    return lut_ctxno_sc[lu];
}

static INLINE OPJ_UINT32 opj_t1_getctxno_mag(OPJ_UINT32 f)
{
    OPJ_UINT32 tmp = (f & T1_SIGMA_NEIGHBOURS) ? T1_CTXNO_MAG + 1 : T1_CTXNO_MAG;
    OPJ_UINT32 tmp2 = (f & T1_MU_0) ? T1_CTXNO_MAG + 2 : tmp;
    return tmp2;
}

static INLINE OPJ_BYTE opj_t1_getspb(OPJ_UINT32 lu)
{
    return lut_spb[lu];
}

static OPJ_INT16 opj_t1_getnmsedec_sig(OPJ_UINT32 x, OPJ_UINT32 bitpos)
{
    if (bitpos > 0) {
        return lut_nmsedec_sig[(x >> (bitpos)) & ((1 << T1_NMSEDEC_BITS) - 1)];
    }

    return lut_nmsedec_sig0[x & ((1 << T1_NMSEDEC_BITS) - 1)];
}

static OPJ_INT16 opj_t1_getnmsedec_ref(OPJ_UINT32 x, OPJ_UINT32 bitpos)
{
    if (bitpos > 0) {
        return lut_nmsedec_ref[(x >> (bitpos)) & ((1 << T1_NMSEDEC_BITS) - 1)];
    }

    return lut_nmsedec_ref0[x & ((1 << T1_NMSEDEC_BITS) - 1)];
}

#define opj_t1_update_flags_macro(flags, flagsp, ci, s, stride, vsc) \
{ \
    /* east */ \
    flagsp[-1] |= T1_SIGMA_5 << (3U * ci); \
 \
    /* mark target as significant */ \
    flags |= ((s << T1_CHI_1_I) | T1_SIGMA_4) << (3U * ci); \
 \
    /* west */ \
    flagsp[1] |= T1_SIGMA_3 << (3U * ci); \
 \
    /* north-west, north, north-east */ \
    if (ci == 0U && !(vsc)) { \
        opj_flag_t* north = flagsp - (stride); \
        *north |= (s << T1_CHI_5_I) | T1_SIGMA_16; \
        north[-1] |= T1_SIGMA_17; \
        north[1] |= T1_SIGMA_15; \
    } \
 \
    /* south-west, south, south-east */ \
    if (ci == 3U) { \
        opj_flag_t* south = flagsp + (stride); \
        *south |= (s << T1_CHI_0_I) | T1_SIGMA_1; \
        south[-1] |= T1_SIGMA_2; \
        south[1] |= T1_SIGMA_0; \
    } \
}


static INLINE void opj_t1_update_flags(opj_flag_t *flagsp, OPJ_UINT32 ci,
                                       OPJ_UINT32 s, OPJ_UINT32 stride,
                                       OPJ_UINT32 vsc)
{
    opj_t1_update_flags_macro(*flagsp, flagsp, ci, s, stride, vsc);
}

/**
Encode significant pass
*/
#define opj_t1_enc_sigpass_step_macro(mqc, curctx, a, c, ct, flagspIn, datapIn, bpno, one, nmsedec, type, ciIn, vscIn) \
{ \
    OPJ_UINT32 v; \
    const OPJ_UINT32 ci = (ciIn); \
    const OPJ_UINT32 vsc = (vscIn); \
    const OPJ_INT32* l_datap = (datapIn); \
    opj_flag_t* flagsp = (flagspIn); \
    OPJ_UINT32 const flags = *flagsp; \
    if ((flags & ((T1_SIGMA_THIS | T1_PI_THIS) << (ci * 3U))) == 0U && \
            (flags & (T1_SIGMA_NEIGHBOURS << (ci * 3U))) != 0U) { \
        OPJ_UINT32 ctxt1 = opj_t1_getctxno_zc(mqc, flags >> (ci * 3U)); \
        v = (opj_smr_abs(*l_datap) & (OPJ_UINT32)one) ? 1 : 0; \
/* #ifdef DEBUG_ENC_SIG */ \
/*        fprintf(stderr, "   ctxt1=%d\n", ctxt1); */ \
/* #endif */ \
        opj_t1_setcurctx(curctx, ctxt1); \
        if (type == T1_TYPE_RAW) {  /* BYPASS/LAZY MODE */ \
            opj_mqc_bypass_enc_macro(mqc, c, ct, v); \
        } else { \
            opj_mqc_encode_macro(mqc, curctx, a, c, ct, v); \
        } \
        if (v) { \
            OPJ_UINT32 lu = opj_t1_getctxtno_sc_or_spb_index( \
                                *flagsp, \
                                flagsp[-1], flagsp[1], \
                                ci); \
            OPJ_UINT32 ctxt2 = opj_t1_getctxno_sc(lu); \
            v = opj_smr_sign(*l_datap); \
            *nmsedec += opj_t1_getnmsedec_sig(opj_smr_abs(*l_datap), \
                                              (OPJ_UINT32)bpno); \
/* #ifdef DEBUG_ENC_SIG */ \
/*            fprintf(stderr, "   ctxt2=%d\n", ctxt2); */ \
/* #endif */ \
            opj_t1_setcurctx(curctx, ctxt2); \
            if (type == T1_TYPE_RAW) {  /* BYPASS/LAZY MODE */ \
                opj_mqc_bypass_enc_macro(mqc, c, ct, v); \
            } else { \
                OPJ_UINT32 spb = opj_t1_getspb(lu); \
/* #ifdef DEBUG_ENC_SIG */ \
/*                fprintf(stderr, "   spb=%d\n", spb); */ \
/* #endif */ \
                opj_mqc_encode_macro(mqc, curctx, a, c, ct, v ^ spb); \
            } \
            opj_t1_update_flags(flagsp, ci, v, t1->w + 2, vsc); \
        } \
        *flagsp |= T1_PI_THIS << (ci * 3U); \
    } \
}

static void opj_t1_enc_sigpass(opj_t1_t *t1,
                               OPJ_INT32 bpno,
                               OPJ_INT32 *nmsedec,
                               OPJ_BYTE type,
                               OPJ_UINT32 cblksty
                              )
{
    OPJ_UINT32 i, k;
    OPJ_INT32 const one = 1 << (bpno + T1_NMSEDEC_FRACBITS);
    opj_flag_t* f = &T1_FLAGS(0, 0);
    OPJ_UINT32 const extra = 2;
    opj_mqc_t* mqc = &(t1->mqc);
    DOWNLOAD_MQC_VARIABLES(mqc, curctx, a, c, ct);
    const OPJ_INT32* datap = t1->data;

    *nmsedec = 0;
#ifdef DEBUG_ENC_SIG
    fprintf(stderr, "enc_sigpass: bpno=%d\n", bpno);
#endif
    for (k = 0; k < (t1->h & ~3U); k += 4, f += extra) {
        const OPJ_UINT32 w = t1->w;
#ifdef DEBUG_ENC_SIG
        fprintf(stderr, " k=%d\n", k);
#endif
        for (i = 0; i < w; ++i, ++f, datap += 4) {
#ifdef DEBUG_ENC_SIG
            fprintf(stderr, " i=%d\n", i);
#endif
            if (*f == 0U) {
                /* Nothing to do for any of the 4 data points */
                continue;
            }
            opj_t1_enc_sigpass_step_macro(
                mqc, curctx, a, c, ct,
                f,
                &datap[0],
                bpno,
                one,
                nmsedec,
                type,
                0, cblksty & J2K_CCP_CBLKSTY_VSC);
            opj_t1_enc_sigpass_step_macro(
                mqc, curctx, a, c, ct,
                f,
                &datap[1],
                bpno,
                one,
                nmsedec,
                type,
                1, 0);
            opj_t1_enc_sigpass_step_macro(
                mqc, curctx, a, c, ct,
                f,
                &datap[2],
                bpno,
                one,
                nmsedec,
                type,
                2, 0);
            opj_t1_enc_sigpass_step_macro(
                mqc, curctx, a, c, ct,
                f,
                &datap[3],
                bpno,
                one,
                nmsedec,
                type,
                3, 0);
        }
    }

    if (k < t1->h) {
        OPJ_UINT32 j;
#ifdef DEBUG_ENC_SIG
        fprintf(stderr, " k=%d\n", k);
#endif
        for (i = 0; i < t1->w; ++i, ++f) {
#ifdef DEBUG_ENC_SIG
            fprintf(stderr, " i=%d\n", i);
#endif
            if (*f == 0U) {
                /* Nothing to do for any of the 4 data points */
                datap += (t1->h - k);
                continue;
            }
            for (j = k; j < t1->h; ++j, ++datap) {
                opj_t1_enc_sigpass_step_macro(
                    mqc, curctx, a, c, ct,
                    f,
                    &datap[0],
                    bpno,
                    one,
                    nmsedec,
                    type,
                    j - k,
                    (j == k && (cblksty & J2K_CCP_CBLKSTY_VSC) != 0));
            }
        }
    }

    UPLOAD_MQC_VARIABLES(mqc, curctx, a, c, ct);
}

/**
Encode refinement pass step
*/
#define opj_t1_enc_refpass_step_macro(mqc, curctx, a, c, ct, flags, flagsUpdated, datap, bpno, one, nmsedec, type, ci) \
{\
    OPJ_UINT32 v; \
    if ((flags & ((T1_SIGMA_THIS | T1_PI_THIS) << ((ci) * 3U))) == (T1_SIGMA_THIS << ((ci) * 3U))) { \
        const OPJ_UINT32 shift_flags = (flags >> ((ci) * 3U)); \
        OPJ_UINT32 ctxt = opj_t1_getctxno_mag(shift_flags); \
        OPJ_UINT32 abs_data = opj_smr_abs(*datap); \
        *nmsedec += opj_t1_getnmsedec_ref(abs_data, \
                                          (OPJ_UINT32)bpno); \
        v = ((OPJ_INT32)abs_data & one) ? 1 : 0; \
/* #ifdef DEBUG_ENC_REF */ \
/*        fprintf(stderr, "  ctxt=%d\n", ctxt); */ \
/* #endif */ \
        opj_t1_setcurctx(curctx, ctxt); \
        if (type == T1_TYPE_RAW) {  /* BYPASS/LAZY MODE */ \
            opj_mqc_bypass_enc_macro(mqc, c, ct, v); \
        } else { \
            opj_mqc_encode_macro(mqc, curctx, a, c, ct, v); \
        } \
        flagsUpdated |= T1_MU_THIS << ((ci) * 3U); \
    } \
}


static void opj_t1_enc_refpass(
    opj_t1_t *t1,
    OPJ_INT32 bpno,
    OPJ_INT32 *nmsedec,
    OPJ_BYTE type)
{
    OPJ_UINT32 i, k;
    const OPJ_INT32 one = 1 << (bpno + T1_NMSEDEC_FRACBITS);
    opj_flag_t* f = &T1_FLAGS(0, 0);
    const OPJ_UINT32 extra = 2U;
    opj_mqc_t* mqc = &(t1->mqc);
    DOWNLOAD_MQC_VARIABLES(mqc, curctx, a, c, ct);
    const OPJ_INT32* datap = t1->data;

    *nmsedec = 0;
#ifdef DEBUG_ENC_REF
    fprintf(stderr, "enc_refpass: bpno=%d\n", bpno);
#endif
    for (k = 0; k < (t1->h & ~3U); k += 4, f += extra) {
#ifdef DEBUG_ENC_REF
        fprintf(stderr, " k=%d\n", k);
#endif
        for (i = 0; i < t1->w; ++i, f++, datap += 4) {
            const OPJ_UINT32 flags = *f;
            OPJ_UINT32 flagsUpdated = flags;
#ifdef DEBUG_ENC_REF
            fprintf(stderr, " i=%d\n", i);
#endif
            if ((flags & (T1_SIGMA_4 | T1_SIGMA_7 | T1_SIGMA_10 | T1_SIGMA_13)) == 0) {
                /* none significant */
                continue;
            }
            if ((flags & (T1_PI_0 | T1_PI_1 | T1_PI_2 | T1_PI_3)) ==
                    (T1_PI_0 | T1_PI_1 | T1_PI_2 | T1_PI_3)) {
                /* all processed by sigpass */
                continue;
            }

            opj_t1_enc_refpass_step_macro(
                mqc, curctx, a, c, ct,
                flags, flagsUpdated,
                &datap[0],
                bpno,
                one,
                nmsedec,
                type,
                0);
            opj_t1_enc_refpass_step_macro(
                mqc, curctx, a, c, ct,
                flags, flagsUpdated,
                &datap[1],
                bpno,
                one,
                nmsedec,
                type,
                1);
            opj_t1_enc_refpass_step_macro(
                mqc, curctx, a, c, ct,
                flags, flagsUpdated,
                &datap[2],
                bpno,
                one,
                nmsedec,
                type,
                2);
            opj_t1_enc_refpass_step_macro(
                mqc, curctx, a, c, ct,
                flags, flagsUpdated,
                &datap[3],
                bpno,
                one,
                nmsedec,
                type,
                3);
            *f = flagsUpdated;
        }
    }

    if (k < t1->h) {
        OPJ_UINT32 j;
        const OPJ_UINT32 remaining_lines = t1->h - k;
#ifdef DEBUG_ENC_REF
        fprintf(stderr, " k=%d\n", k);
#endif
        for (i = 0; i < t1->w; ++i, ++f) {
#ifdef DEBUG_ENC_REF
            fprintf(stderr, " i=%d\n", i);
#endif
            if ((*f & (T1_SIGMA_4 | T1_SIGMA_7 | T1_SIGMA_10 | T1_SIGMA_13)) == 0) {
                /* none significant */
                datap += remaining_lines;
                continue;
            }
            for (j = 0; j < remaining_lines; ++j, datap ++) {
                opj_t1_enc_refpass_step_macro(
                    mqc, curctx, a, c, ct,
                    *f, *f,
                    &datap[0],
                    bpno,
                    one,
                    nmsedec,
                    type,
                    j);
            }
        }
    }

    UPLOAD_MQC_VARIABLES(mqc, curctx, a, c, ct);
}


/**
Encode clean-up pass step
*/
#define opj_t1_enc_clnpass_step_macro(mqc, curctx, a, c, ct, flagspIn, datapIn, bpno, one, nmsedec, agg, runlen, lim, cblksty) \
{ \
    OPJ_UINT32 v; \
    OPJ_UINT32 ci; \
    opj_flag_t* const flagsp = (flagspIn); \
    const OPJ_INT32* l_datap = (datapIn); \
    const OPJ_UINT32 check = (T1_SIGMA_4 | T1_SIGMA_7 | T1_SIGMA_10 | T1_SIGMA_13 | \
                              T1_PI_0 | T1_PI_1 | T1_PI_2 | T1_PI_3); \
 \
    if ((*flagsp & check) == check) { \
        if (runlen == 0) { \
            *flagsp &= ~(T1_PI_0 | T1_PI_1 | T1_PI_2 | T1_PI_3); \
        } else if (runlen == 1) { \
            *flagsp &= ~(T1_PI_1 | T1_PI_2 | T1_PI_3); \
        } else if (runlen == 2) { \
            *flagsp &= ~(T1_PI_2 | T1_PI_3); \
        } else if (runlen == 3) { \
            *flagsp &= ~(T1_PI_3); \
        } \
    } \
    else \
    for (ci = runlen; ci < lim; ++ci) { \
        OPJ_BOOL goto_PARTIAL = OPJ_FALSE; \
        if ((agg != 0) && (ci == runlen)) { \
            goto_PARTIAL = OPJ_TRUE; \
        } \
        else if (!(*flagsp & ((T1_SIGMA_THIS | T1_PI_THIS) << (ci * 3U)))) { \
            OPJ_UINT32 ctxt1 = opj_t1_getctxno_zc(mqc, *flagsp >> (ci * 3U)); \
/* #ifdef DEBUG_ENC_CLN */ \
/*            printf("   ctxt1=%d\n", ctxt1); */ \
/* #endif */ \
            opj_t1_setcurctx(curctx, ctxt1); \
            v = (opj_smr_abs(*l_datap) & (OPJ_UINT32)one) ? 1 : 0; \
            opj_mqc_encode_macro(mqc, curctx, a, c, ct, v); \
            if (v) { \
                goto_PARTIAL = OPJ_TRUE; \
            } \
        } \
        if( goto_PARTIAL ) { \
            OPJ_UINT32 vsc; \
            OPJ_UINT32 ctxt2, spb; \
            OPJ_UINT32 lu = opj_t1_getctxtno_sc_or_spb_index( \
                        *flagsp, \
                        flagsp[-1], flagsp[1], \
                        ci); \
            *nmsedec += opj_t1_getnmsedec_sig(opj_smr_abs(*l_datap), \
                                                (OPJ_UINT32)bpno); \
            ctxt2 = opj_t1_getctxno_sc(lu); \
/* #ifdef DEBUG_ENC_CLN */ \
/*           printf("   ctxt2=%d\n", ctxt2); */ \
/* #endif */ \
            opj_t1_setcurctx(curctx, ctxt2); \
 \
            v = opj_smr_sign(*l_datap); \
            spb = opj_t1_getspb(lu); \
/* #ifdef DEBUG_ENC_CLN */ \
/*           printf("   spb=%d\n", spb); */\
/* #endif */ \
            opj_mqc_encode_macro(mqc, curctx, a, c, ct, v ^ spb); \
            vsc = ((cblksty & J2K_CCP_CBLKSTY_VSC) && (ci == 0)) ? 1 : 0; \
            opj_t1_update_flags(flagsp, ci, v, t1->w + 2U, vsc); \
        } \
        *flagsp &= ~(T1_PI_THIS << (3U * ci)); \
        l_datap ++; \
    } \
}

static void opj_t1_enc_clnpass(
    opj_t1_t *t1,
    OPJ_INT32 bpno,
    OPJ_INT32 *nmsedec,
    OPJ_UINT32 cblksty)
{
    OPJ_UINT32 i, k;
    const OPJ_INT32 one = 1 << (bpno + T1_NMSEDEC_FRACBITS);
    opj_mqc_t* mqc = &(t1->mqc);
    DOWNLOAD_MQC_VARIABLES(mqc, curctx, a, c, ct);
    const OPJ_INT32* datap = t1->data;
    opj_flag_t *f = &T1_FLAGS(0, 0);
    const OPJ_UINT32 extra = 2U;

    *nmsedec = 0;
#ifdef DEBUG_ENC_CLN
    printf("enc_clnpass: bpno=%d\n", bpno);
#endif
    for (k = 0; k < (t1->h & ~3U); k += 4, f += extra) {
#ifdef DEBUG_ENC_CLN
        printf(" k=%d\n", k);
#endif
        for (i = 0; i < t1->w; ++i, f++) {
            OPJ_UINT32 agg, runlen;
#ifdef DEBUG_ENC_CLN
            printf("  i=%d\n", i);
#endif
            agg = !*f;
#ifdef DEBUG_ENC_CLN
            printf("   agg=%d\n", agg);
#endif
            if (agg) {
                for (runlen = 0; runlen < 4; ++runlen, ++datap) {
                    if (opj_smr_abs(*datap) & (OPJ_UINT32)one) {
                        break;
                    }
                }
                opj_t1_setcurctx(curctx, T1_CTXNO_AGG);
                opj_mqc_encode_macro(mqc, curctx, a, c, ct, runlen != 4);
                if (runlen == 4) {
                    continue;
                }
                opj_t1_setcurctx(curctx, T1_CTXNO_UNI);
                opj_mqc_encode_macro(mqc, curctx, a, c, ct, runlen >> 1);
                opj_mqc_encode_macro(mqc, curctx, a, c, ct, runlen & 1);
            } else {
                runlen = 0;
            }
            opj_t1_enc_clnpass_step_macro(
                mqc, curctx, a, c, ct,
                f,
                datap,
                bpno,
                one,
                nmsedec,
                agg,
                runlen,
                4U,
                cblksty);
            datap += 4 - runlen;
        }
    }
    if (k < t1->h) {
        const OPJ_UINT32 agg = 0;
        const OPJ_UINT32 runlen = 0;
#ifdef DEBUG_ENC_CLN
        printf(" k=%d\n", k);
#endif
        for (i = 0; i < t1->w; ++i, f++) {
#ifdef DEBUG_ENC_CLN
            printf("  i=%d\n", i);
            printf("   agg=%d\n", agg);
#endif
            opj_t1_enc_clnpass_step_macro(
                mqc, curctx, a, c, ct,
                f,
                datap,
                bpno,
                one,
                nmsedec,
                agg,
                runlen,
                t1->h - k,
                cblksty);
            datap += t1->h - k;
        }
    }

    UPLOAD_MQC_VARIABLES(mqc, curctx, a, c, ct);
}

/* ---- Decoding passes ----
 *
 * Each opj_t1_group_t describes 8 columns of a stripe of four rows. A sample
 * map has 6 bits per column and gives sample (column, row) bit
 * 6 * column + row, so that bits ascend in scan order. A pass loads the
 * group's surroundings into one word, shifted by T1_SELF: the 6 rows from the
 * one above the stripe to the one below it, for 10 columns starting with the
 * last one of the previous group. That word shifted right by a sample's bit is
 * the sample's 3x3 neighbourhood:
 *
 *      0  6 12
 *      1  7 13
 *      2  8 14
 *
 * The passes visit only the set bits of a map, so samples that a pass does not
 * code cost no branches, and a new significant sample updates registers only.
 * Significance and signs have separate words: the next zero coding context
 * then does not wait for the sign being decoded. */

#define T1_SELF      7
#define T1_ROW0      ((OPJ_UINT64)0x0000041041041041ULL)
#define T1_SAMPLES   (T1_ROW0 * 15)
/* The columns of the group itself in a surroundings word. */
#define T1_INNER     ((OPJ_UINT64)0x003fffffffffffc0ULL)
/* A neighbourhood without its own sample. */
#define T1_NEAR      0x7147U
/* The neighbours of a sample that come after it: the next row, and the three
 * rows of the next column. */
#define T1_LATER     ((OPJ_UINT64)0xe2)

/* Called only with a nonzero mask. */
static OPJ_ALWAYS_INLINE OPJ_UINT32 opj_t1_first_bit(OPJ_UINT64 mask)
{
#if defined(__GNUC__)
    return (OPJ_UINT32)__builtin_ctzll(mask);
#elif defined(_MSC_VER) && defined(_WIN64)
    unsigned long bit;
    _BitScanForward64(&bit, mask);
    return (OPJ_UINT32)bit;
#else
    OPJ_UINT32 bit = 0;
    while ((mask & 1U) == 0) {
        mask >>= 1;
        ++bit;
    }
    return bit;
#endif
}

static OPJ_ALWAYS_INLINE OPJ_UINT32 opj_t1_zc_index(OPJ_UINT64 around)
{
    const OPJ_UINT32 n = (OPJ_UINT32)around & T1_NEAR;
    return (n | n >> 9) & 0x1ff;
}

static OPJ_ALWAYS_INLINE OPJ_UINT32 opj_t1_sc_index(OPJ_UINT64 around,
        OPJ_UINT64 negative)
{
    const OPJ_UINT32 n = ((OPJ_UINT32)around & 0x2142U) |
                         ((OPJ_UINT32)negative & 0x2142U) << 1;
    return ((n | n >> 9) >> 1) & 0x1ff;
}

/* Rows -1 to 4 of a group's own columns, from the maps of its stripe and the
 * stripes above and below. */
#define opj_t1_rows(g, map, stride, vsc) \
    ((g)->map << T1_SELF | \
     ((g)[-(OPJ_INT32)(stride)].map & T1_ROW0 << 3) << (T1_SELF - 4) | \
     ((vsc) ? 0 : ((g)[(stride)].map & T1_ROW0) << (T1_SELF + 4)))

static OPJ_ALWAYS_INLINE opj_t1_group_t *opj_t1_stripe_groups(opj_t1_t *t1,
        OPJ_UINT32 y)
{
    return t1->groups + (y / 4 + 1) * t1->groups_stride + 1;
}

/* The words that slide along a stripe. */
typedef struct {
    OPJ_UINT64 sig, neg;            /* the surroundings of the group */
    OPJ_UINT64 next_sig, next_neg;  /* rows of the next group */
} opj_t1_window_t;

static OPJ_ALWAYS_INLINE void opj_t1_window_start(opj_t1_window_t *w,
        const opj_t1_group_t *g, OPJ_UINT32 stride, OPJ_UINT32 vsc)
{
    w->sig = w->neg = 0;
    w->next_sig = opj_t1_rows(g, sig, stride, vsc);
    w->next_neg = opj_t1_rows(g, neg, stride, vsc);
}

static OPJ_ALWAYS_INLINE void opj_t1_window_load(opj_t1_window_t *w,
        const opj_t1_group_t *g, OPJ_UINT32 stride, OPJ_UINT32 vsc)
{
    const OPJ_UINT64 sig = opj_t1_rows(g + 1, sig, stride, vsc);
    const OPJ_UINT64 neg = opj_t1_rows(g + 1, neg, stride, vsc);
    w->sig = (w->sig & T1_INNER) >> 48 | w->next_sig | (sig & 0xfc0) << 48;
    w->neg = (w->neg & T1_INNER) >> 48 | w->next_neg | (neg & 0xfc0) << 48;
    w->next_sig = sig;
    w->next_neg = neg;
    /* Pairing the two words in a vector register would add its transfer time
     * to each decision. */
    opj_mqc_keep(w->sig);
    opj_mqc_keep(w->neg);
}

static OPJ_ALWAYS_INLINE void opj_t1_window_store(const opj_t1_window_t *w,
        opj_t1_group_t *g)
{
    g->sig = w->sig >> T1_SELF & T1_SAMPLES;
    g->neg = w->neg >> T1_SELF & T1_SAMPLES;
}

/* The samples of a group with a significant neighbour, or significant. */
static OPJ_ALWAYS_INLINE OPJ_UINT64 opj_t1_window_near(const opj_t1_window_t *w)
{
    OPJ_UINT64 v = w->sig | w->sig << 1 | w->sig >> 1;
    v |= v << 6 | v >> 6;
    return v >> T1_SELF & T1_SAMPLES;
}

/* The samples of the group at column x that are in the block. */
static OPJ_ALWAYS_INLINE OPJ_UINT64 opj_t1_group_samples(OPJ_UINT32 columns,
        OPJ_UINT32 rows)
{
    OPJ_UINT64 samples = T1_SAMPLES;
    if (columns < 8) {
        samples &= ((OPJ_UINT64)1 << (6 * columns)) - 1;
    }
    if (rows < 4) {
        samples &= T1_ROW0 * ((1U << rows) - 1U);
    }
    return samples;
}

/* Marks a sample as significant, once its sign is decoded. */
static OPJ_ALWAYS_INLINE void opj_t1_set_significant(opj_t1_window_t *w,
        OPJ_UINT32 bit, OPJ_UINT32 negative)
{
    w->sig |= (OPJ_UINT64)1 << (bit + T1_SELF);
    opj_mqc_keep(w->sig);
    w->neg |= (OPJ_UINT64)negative << (bit + T1_SELF);
    opj_mqc_keep(w->neg);
}

static OPJ_ALWAYS_INLINE void opj_t1_dec_sigpass_internal(opj_t1_t *t1,
        OPJ_INT32 bpno, OPJ_BOOL raw, OPJ_UINT32 vsc)
{
    opj_mqc_t *const mqc = &t1->mqc;
    const OPJ_BYTE *const lut_zc = mqc->lut_ctxno_zc_orient;
    const OPJ_INT32 oneplushalf = (1 << bpno) | ((1 << bpno) >> 1);
    const OPJ_UINT32 stride = t1->groups_stride;
    opj_mqc_regs_t r = opj_mqc_load_regs(mqc);
    OPJ_UINT32 x, y;

    for (y = 0; y < t1->h; y += 4) {
        opj_t1_group_t *g = opj_t1_stripe_groups(t1, y);
        OPJ_INT32 *data = t1->data + (OPJ_SIZE_T)y * t1->w;
        opj_t1_window_t w;
        opj_t1_window_start(&w, g, stride, vsc);

        for (x = 0; x < t1->w; x += 8, ++g, data += 8) {
            OPJ_UINT64 samples, todo, visited;
            opj_t1_window_load(&w, g, stride, vsc);
            /* With no significant neighbours this group has no symbols.
             * The preceding cleanup pass already cleared visited. */
            if (!w.sig) {
                continue;
            }
            samples = T1_SAMPLES & ~(g->sig | g->refined);
            visited = todo = opj_t1_window_near(&w) & samples;

            while (todo) {
                const OPJ_UINT32 bit = opj_t1_first_bit(todo);
                const OPJ_UINT64 around = w.sig >> bit;
                OPJ_UINT32 v;
                todo &= todo - 1;
                if (raw) {
                    if (!opj_mqc_raw_decode(mqc)) {
                        continue;
                    }
                    v = opj_mqc_raw_decode(mqc);
                } else {
                    /* Look the sign's state up while this decision is pending.
                     * The two use disjoint contexts. */
                    const OPJ_BYTE sc = lut_dec_sc[opj_t1_sc_index(around, w.neg >> bit)];
                    OPJ_UINT64 *const sign = &mqc->dctxs[sc & 0x1f];
                    const OPJ_UINT64 sign_state = *sign;
                    if (!opj_mqc_decode(mqc, &r,
                                        &mqc->dctxs[lut_zc[opj_t1_zc_index(around)]])) {
                        continue;
                    }
                    v = opj_mqc_decode_state(mqc, &r, sign, sign_state) ^ (sc >> 7);
                }
                opj_t1_set_significant(&w, bit, v);
                data[t1->offsets[bit]] = v ? -oneplushalf : oneplushalf;
                {
                    /* samples has none that were significant before this pass,
                     * and those found by it come earlier. */
                    const OPJ_UINT64 later = T1_LATER << bit & samples;
                    todo |= later;
                    visited |= later;
                }
            }
            g->visited = visited;
            opj_t1_window_store(&w, g);
        }
    }
    if (!raw) {
        opj_mqc_store_regs(mqc, &r);
    }
}

static OPJ_NOINLINE void opj_t1_dec_sigpass_raw(opj_t1_t *t1, OPJ_INT32 bpno,
        OPJ_UINT32 vsc)
{
    opj_t1_dec_sigpass_internal(t1, bpno, OPJ_TRUE, vsc);
}

static OPJ_NOINLINE void opj_t1_dec_sigpass_mqc_vsc(opj_t1_t *t1, OPJ_INT32 bpno)
{
    opj_t1_dec_sigpass_internal(t1, bpno, OPJ_FALSE, 1);
}

static OPJ_NOINLINE void opj_t1_dec_sigpass_mqc_novsc(opj_t1_t *t1, OPJ_INT32 bpno)
{
    opj_t1_dec_sigpass_internal(t1, bpno, OPJ_FALSE, 0);
}

/* The samples of a group with a significant neighbour. */
static OPJ_ALWAYS_INLINE OPJ_UINT64 opj_t1_neighbours(const opj_t1_group_t *g,
        OPJ_UINT32 stride, OPJ_UINT32 vsc)
{
    const OPJ_UINT64 sig = opj_t1_rows(g, sig, stride, vsc) |
                           (opj_t1_rows(g - 1, sig, stride, vsc) & T1_INNER) >> 48 |
                           (opj_t1_rows(g + 1, sig, stride, vsc) & 0xfc0) << 48;
    const OPJ_UINT64 column = sig << 1 | sig >> 1;
    const OPJ_UINT64 all = column | sig;
    return (column | all << 6 | all >> 6) >> T1_SELF & T1_SAMPLES;
}

/* Refinement changes no context, so one loop first lists the block's samples
 * and the next decodes them without unpredictable branches. */
static OPJ_NOINLINE void opj_t1_dec_refpass(opj_t1_t *t1, OPJ_INT32 bpno,
        OPJ_BOOL raw, OPJ_UINT32 vsc)
{
    opj_mqc_t *const mqc = &t1->mqc;
    const OPJ_INT32 poshalf = (1 << bpno) >> 1;
    const OPJ_UINT32 stride = t1->groups_stride;
    /* Ends the listing of a group. */
    const OPJ_UINT64 stop = (OPJ_UINT64)1 << 63;
    OPJ_UINT32 x, y, i, count = 0;

    for (y = 0; y < t1->h; y += 4) {
        opj_t1_group_t *g = opj_t1_stripe_groups(t1, y);
        for (x = 0; x < t1->w; x += 8, ++g) {
            /* Samples that became significant in an earlier bit-plane. */
            const OPJ_UINT64 refine = g->sig & ~g->visited;
            const OPJ_UINT64 refined = g->refined;
            const OPJ_UINT32 at = y * t1->w + x;
            OPJ_UINT64 around, todo = refine | stop;
            if (!refine) {
                continue;
            }
            around = opj_t1_neighbours(g, stride, vsc);
            g->refined = refined | refine;
            do {
                /* Four at a time, whether or not the group has that many. */
                for (i = 0; i < 4; ++i) {
                    const OPJ_UINT32 bit = opj_t1_first_bit(todo);
                    const OPJ_UINT32 first = around >> bit & 1;
                    t1->list_ctxno[count] = (OPJ_BYTE)(T1_CTXNO_MAG +
                                                       (refined >> bit & 1 ? 2U : first));
                    t1->list_offset[count] = (OPJ_UINT16)(at + t1->offsets[bit]);
                    count += bit != 63;
                    todo = (todo & (todo - 1)) | stop;
                }
            } while (todo != stop);
        }
    }

    if (raw) {
        for (i = 0; i < count; ++i) {
            OPJ_INT32 *const sample = t1->data + t1->list_offset[i];
            const OPJ_UINT32 v = opj_mqc_raw_decode(mqc);
            *sample += (v ^ (*sample < 0)) ? poshalf : -poshalf;
        }
    } else {
        /* Successive decisions mostly share a context. Its state is quicker to
         * pass on in a register than through memory. */
        OPJ_UINT64 *const mag = &mqc->dctxs[T1_CTXNO_MAG];
        OPJ_UINT64 state0 = mag[0], state1 = mag[1], state2 = mag[2];
        opj_mqc_regs_t r = opj_mqc_load_regs(mqc);
        for (i = 0; i < count; ++i) {
            OPJ_INT32 *const sample = t1->data + t1->list_offset[i];
            const OPJ_UINT32 ctxno = t1->list_ctxno[i];
            OPJ_UINT64 state = ctxno == T1_CTXNO_MAG ? state0 : state1;
            OPJ_UINT32 v;
            opj_mqc_keep(state);
            state = ctxno == T1_CTXNO_MAG + 2 ? state2 : state;
            opj_mqc_keep(state);
            v = opj_mqc_decode_state(mqc, &r, &state, state);
            state0 = ctxno == T1_CTXNO_MAG ? state : state0;
            opj_mqc_keep(state0);
            state1 = ctxno == T1_CTXNO_MAG + 1 ? state : state1;
            opj_mqc_keep(state1);
            state2 = ctxno == T1_CTXNO_MAG + 2 ? state : state2;
            opj_mqc_keep(state2);
            *sample += (v ^ (*sample < 0)) ? poshalf : -poshalf;
        }
        mag[0] = state0;
        mag[1] = state1;
        mag[2] = state2;
        opj_mqc_store_regs(mqc, &r);
    }
}

/* sparse decodes zero coding with a branch on the likely symbol. */
static OPJ_ALWAYS_INLINE void opj_t1_dec_clnpass_internal(opj_t1_t *t1,
        OPJ_INT32 bpno, OPJ_BOOL sparse, OPJ_UINT32 vsc)
{
    opj_mqc_t *const mqc = &t1->mqc;
    const OPJ_BYTE *const lut_zc = mqc->lut_ctxno_zc_orient;
    const OPJ_INT32 oneplushalf = (1 << bpno) | ((1 << bpno) >> 1);
    const OPJ_UINT32 stride = t1->groups_stride;
    /* Only cleanup uses the aggregation context. Keep it local across
     * consecutive run decisions, then publish the final state once. */
    OPJ_UINT64 agg = mqc->dctxs[T1_CTXNO_AGG];
    opj_mqc_regs_t r = opj_mqc_load_regs(mqc);
    OPJ_UINT32 x, y;

    for (y = 0; y < t1->h; y += 4) {
        opj_t1_group_t *g = opj_t1_stripe_groups(t1, y);
        OPJ_INT32 *data = t1->data + (OPJ_SIZE_T)y * t1->w;
        opj_t1_window_t w;
        opj_t1_window_start(&w, g, stride, vsc);

        for (x = 0; x < t1->w; x += 8, ++g, data += 8) {
            OPJ_UINT64 todo, runs;
            OPJ_UINT32 col;
            opj_t1_window_load(&w, g, stride, vsc);
            todo = T1_SAMPLES & ~(g->sig | g->visited | g->refined);
            if (!w.sig && todo == T1_SAMPLES) {
                /* Eight likely runs without renormalization. Qe < 0x1000
                 * keeps their sum below half the interval range. */
                const OPJ_UINT64 eight = (agg & OPJ_MQC_QE_MASK) << 3;
                if (!(agg >> 32 & 1U) && (agg >> 60) == 0 && r.c >= eight &&
                        r.a >= ((OPJ_UINT64)1 << 63) + eight) {
                    r.a -= eight;
                    r.c -= eight;
                    continue;
                }
                /* Otherwise decode the runs one by one up to the first
                 * significant sample. The loop below does the rest. */
                for (col = 0; col < 8U; ++col) {
                    if (OPJ_MQC_UNLIKELY(opj_mqc_decode_skewed(mqc, &r, &agg))) {
                        OPJ_UINT32 bit = 6U * col, v;
                        bit += opj_mqc_decode_uni(mqc, &r) << 1;
                        bit += opj_mqc_decode_uni(mqc, &r);
                        v = opj_mqc_decode(mqc, &r, &mqc->dctxs[T1_CTXNO_SC]);
                        opj_t1_set_significant(&w, bit, v);
                        data[t1->offsets[bit]] = v ? -oneplushalf : oneplushalf;
                        todo &= ~(((OPJ_UINT64)2 << bit) - 1U);
                        break;
                    }
                }
                if (col == 8U) {
                    continue;
                }
            }
            /* A run needs a full column with no significant neighbour.
             * Check row three to exclude incomplete bottom stripes. */
            runs = opj_t1_window_near(&w);
            runs |= runs >> 1;
            runs = ~(runs | runs >> 2) & T1_ROW0 & todo & (todo >> 3);

            while (todo) {
                OPJ_UINT32 bit = opj_t1_first_bit(todo);
                OPJ_UINT32 v, sc;
                if (runs >> bit & 1) {
                    if (!opj_mqc_decode_skewed(mqc, &r, &agg)) {
                        todo &= ~((OPJ_UINT64)15 << bit);
                        continue;
                    }
                    v = opj_mqc_decode_uni(mqc, &r) << 1;
                    v |= opj_mqc_decode_uni(mqc, &r);
                    todo &= ~((OPJ_UINT64)((2U << v) - 1U) << bit);
                    bit += v;
                    /* No neighbour is significant: the neutral context. */
                    sc = T1_CTXNO_SC;
                } else {
                    const OPJ_UINT64 around = w.sig >> bit;
                    OPJ_UINT64 *const ctx = &mqc->dctxs[lut_zc[opj_t1_zc_index(around)]];
                    todo &= todo - 1;
                    if (sparse && !opj_mqc_decode_skewed(mqc, &r, ctx)) {
                        continue;
                    }
                    sc = lut_dec_sc[opj_t1_sc_index(around, w.neg >> bit)];
                    if (!sparse && !opj_mqc_decode(mqc, &r, ctx)) {
                        continue;
                    }
                }
                v = opj_mqc_decode(mqc, &r, &mqc->dctxs[sc & 0x1f]) ^ (sc >> 7);
                opj_t1_set_significant(&w, bit, v);
                data[t1->offsets[bit]] = v ? -oneplushalf : oneplushalf;
                /* Only row zero can start a run. In a six-bit column,
                 * the next such bit is 3 to 6 positions ahead. */
                runs &= ~((OPJ_UINT64)0x78 << bit);
            }
            g->visited = 0;
            opj_t1_window_store(&w, g);
        }
    }
    mqc->dctxs[T1_CTXNO_AGG] = agg;
    opj_mqc_store_regs(mqc, &r);
}

static OPJ_NOINLINE void opj_t1_dec_clnpass_vsc(opj_t1_t *t1, OPJ_INT32 bpno)
{
    opj_t1_dec_clnpass_internal(t1, bpno, OPJ_FALSE, 1);
}

static OPJ_NOINLINE void opj_t1_dec_clnpass_sparse(opj_t1_t *t1, OPJ_INT32 bpno)
{
    opj_t1_dec_clnpass_internal(t1, bpno, OPJ_TRUE, 0);
}

static OPJ_NOINLINE void opj_t1_dec_clnpass_dense(opj_t1_t *t1, OPJ_INT32 bpno)
{
    opj_t1_dec_clnpass_internal(t1, bpno, OPJ_FALSE, 0);
}

static void opj_t1_dec_clnpass(opj_t1_t *t1, OPJ_INT32 bpno, OPJ_UINT32 cblksty)
{
    opj_mqc_t *const mqc = &t1->mqc;
    /* Branch on zeros when the no-neighbour context favours them at least as
     * strongly as at reset (state 4, Qe = 0x0521). Both ways make the same
     * MQ decisions. */
    const OPJ_UINT64 state = mqc->dctxs[T1_CTXNO_ZC];
    const OPJ_BOOL sparse = !(state >> 32 & 1U) && (state >> 48) <= 0x0521U;
    if (cblksty & J2K_CCP_CBLKSTY_VSC) {
        opj_t1_dec_clnpass_vsc(t1, bpno);
    } else if (sparse) {
        opj_t1_dec_clnpass_sparse(t1, bpno);
    } else {
        opj_t1_dec_clnpass_dense(t1, bpno);
    }
    if (cblksty & J2K_CCP_CBLKSTY_SEGSYM) {
        /* The segmentation symbol is read, and not checked. */
        opj_mqc_regs_t r = opj_mqc_load_regs(mqc);
        int i;
        for (i = 0; i < 4; ++i) {
            opj_mqc_decode_uni(mqc, &r);
        }
        opj_mqc_store_regs(mqc, &r);
    }
}

static OPJ_FLOAT64 opj_t1_getwmsedec(
    OPJ_INT32 nmsedec,
    OPJ_UINT32 compno,
    OPJ_UINT32 level,
    OPJ_UINT32 orient,
    OPJ_INT32 bpno,
    OPJ_UINT32 qmfbid,
    OPJ_FLOAT64 stepsize,
    OPJ_UINT32 numcomps,
    const OPJ_FLOAT64 * mct_norms,
    OPJ_UINT32 mct_numcomps)
{
    OPJ_FLOAT64 w1 = 1, w2, wmsedec;
    OPJ_ARG_NOT_USED(numcomps);

    if (mct_norms && (compno < mct_numcomps)) {
        w1 = mct_norms[compno];
    }

    if (qmfbid == 1) {
        w2 = opj_dwt_getnorm(level, orient);
    } else {    /* if (qmfbid == 0) */
        const OPJ_INT32 log2_gain = (orient == 0) ? 0 :
                                    (orient == 3) ? 2 : 1;
        w2 = opj_dwt_getnorm_real(level, orient);
        /* Not sure this is right. But preserves past behaviour */
        stepsize /= (1 << log2_gain);
    }

    wmsedec = w1 * w2 * stepsize * (1 << bpno);
    wmsedec *= wmsedec * nmsedec / 8192.0;

    return wmsedec;
}

static OPJ_BOOL opj_t1_ensure_data(
    opj_t1_t *t1,
    OPJ_UINT32 w,
    OPJ_UINT32 h)
{
    OPJ_UINT32 datasize;

    assert(w <= 1024);
    assert(h <= 1024);
    assert(w * h <= 4096);

    datasize = w * h;
    if (datasize > t1->datasize) {
        opj_aligned_free(t1->data);
        t1->datasize = 0;
        t1->data = (OPJ_INT32*) opj_aligned_malloc(datasize * sizeof(OPJ_INT32));
        if (!t1->data) {
            return OPJ_FALSE;
        }
        t1->datasize = datasize;
    }
    t1->w = w;
    t1->h = h;
    return OPJ_TRUE;
}

static OPJ_BOOL opj_t1_allocate_buffers(
    opj_t1_t *t1,
    OPJ_UINT32 w,
    OPJ_UINT32 h,
    OPJ_BOOL clear_data)
{
    OPJ_UINT32 flagssize;
    OPJ_UINT32 flags_stride;

    /* No risk of overflow. Prior checks ensure those assert are met */
    /* They are per the specification */
    assert(w <= 1024);
    assert(h <= 1024);
    assert(w * h <= 4096);

    if (clear_data) {
        OPJ_UINT32 datasize = w * h;

        if (!opj_t1_ensure_data(t1, w, h)) {
            return OPJ_FALSE;
        }
        /* memset first arg is declared to never be null by gcc */
        if (t1->data != NULL) {
            memset(t1->data, 0, datasize * sizeof(OPJ_INT32));
        }
    }

    flags_stride = w + 2U; /* can't be 0U */

    flagssize = (h + 3U) / 4U + 2U;

    flagssize *= flags_stride;
    {
        opj_flag_t* p;
        OPJ_UINT32 x;
        OPJ_UINT32 flags_height = (h + 3U) / 4U;

        if (flagssize > t1->flagssize) {

            opj_aligned_free(t1->flags);
            t1->flagssize = 0;
            t1->flags = (opj_flag_t*) opj_aligned_malloc(flagssize * sizeof(
                            opj_flag_t));
            if (!t1->flags) {
                /* FIXME event manager error callback */
                return OPJ_FALSE;
            }
            t1->flagssize = flagssize;
        }

        memset(t1->flags, 0, flagssize * sizeof(opj_flag_t));

        p = &t1->flags[0];
        for (x = 0; x < flags_stride; ++x) {
            /* magic value to hopefully stop any passes being interested in this entry */
            *p++ = (T1_PI_0 | T1_PI_1 | T1_PI_2 | T1_PI_3);
        }

        p = &t1->flags[((flags_height + 1) * flags_stride)];
        for (x = 0; x < flags_stride; ++x) {
            /* magic value to hopefully stop any passes being interested in this entry */
            *p++ = (T1_PI_0 | T1_PI_1 | T1_PI_2 | T1_PI_3);
        }

        if (h % 4) {
            OPJ_UINT32 v = 0;
            p = &t1->flags[((flags_height) * flags_stride)];
            if (h % 4 == 1) {
                v |= T1_PI_1 | T1_PI_2 | T1_PI_3;
            } else if (h % 4 == 2) {
                v |= T1_PI_2 | T1_PI_3;
            } else if (h % 4 == 3) {
                v |= T1_PI_3;
            }
            for (x = 0; x < flags_stride; ++x) {
                *p++ = v;
            }
        }
    }

    t1->w = w;
    t1->h = h;

    return OPJ_TRUE;
}

/* ----------------------------------------------------------------------- */

/* ----------------------------------------------------------------------- */
/**
 * Creates a new Tier 1 handle
 * and initializes the look-up tables of the Tier-1 coder/decoder
 * @return a new T1 handle if successful, returns NULL otherwise
*/
opj_t1_t* opj_t1_create(OPJ_BOOL isEncoder)
{
    opj_t1_t *l_t1 = 00;

    l_t1 = (opj_t1_t*) opj_calloc(1, sizeof(opj_t1_t));
    if (!l_t1) {
        return 00;
    }

    l_t1->encoder = isEncoder;

    return l_t1;
}


/**
 * Destroys a previously created T1 handle
 *
 * @param p_t1 Tier 1 handle to destroy
*/
void opj_t1_destroy(opj_t1_t *p_t1)
{
    if (! p_t1) {
        return;
    }

    if (p_t1->data) {
        opj_aligned_free(p_t1->data);
        p_t1->data = 00;
    }

    if (p_t1->flags) {
        opj_aligned_free(p_t1->flags);
        p_t1->flags = 00;
    }

    opj_free(p_t1->cblkdatabuffer);

    opj_free(p_t1);
}

typedef struct {
    opj_t1_slot *cache;
    OPJ_BOOL whole_tile_decoding;
    OPJ_UINT32 resno;
    opj_tcd_cblk_dec_t* cblk;
    opj_tcd_band_t* band;
    opj_tcd_tilecomp_t* tilec;
    opj_tccp_t* tccp;
    OPJ_BOOL mustuse_cblkdatabuffer;
    volatile OPJ_BOOL* pret;
    opj_event_mgr_t *p_manager;
    opj_mutex_t* p_manager_mutex;
    OPJ_BOOL check_pterm;
    struct opj_t1_strips *strips;
} opj_t1_cblk_decode_processing_job_t;

static void opj_t1_destroy_wrapper(void* t1)
{
    opj_t1_destroy((opj_t1_t*) t1);
}

typedef struct {
    opj_tcd_cblk_dec_t *cblk;
    opj_tcd_band_t *band;
    OPJ_UINT32 resno;
    opj_t1_slot *cache;
} opj_t1_cblk_item_t;

typedef struct opj_t1_strips opj_t1_strips_t;

typedef struct {
    opj_tcd_tilecomp_t *tilec;
    opj_tccp_t *tccp;
    volatile OPJ_BOOL *pret;
    opj_event_mgr_t *p_manager;
    opj_mutex_t *p_manager_mutex;
    OPJ_BOOL whole_tile_decoding;
    OPJ_BOOL check_pterm;
    OPJ_BOOL threaded;
    opj_t1_strips_t *strips;
    OPJ_UINT32 count;
    volatile OPJ_UINT32 next_index;
    volatile OPJ_UINT32 active_workers;
    opj_t1_cblk_item_t items[];
} opj_t1_work_t;

typedef struct opj_t1_cell {
    struct opj_t1_cell *next;
} opj_t1_cell_t;

#define T1_SLAB_CELLS 16U
#define T1_SLAB_HEADER 64U
typedef struct opj_t1_slab {
    struct opj_t1_slab *next;
} opj_t1_slab_t;

struct opj_t1_strips {
    opj_dwt97_strips_t dwt;
    volatile OPJ_BOOL *pret;
    opj_thread_pool_t *pool;
    opj_mutex_t *mutex;             /* NULL without threads */
    void *memory;                   /* for the strips */
    OPJ_UINT32 threads;             /* that can run strips */
    OPJ_UINT32 runners;             /* submitted jobs that look for strips */
    OPJ_UINT32 count;               /* of units, and strips */
    OPJ_UINT32 planned;             /* units whose blocks are known */
    /* Blocks yet to be decoded below the finest levels, and of those levels but
     * the finest one, and one more until all are counted. */
    volatile OPJ_UINT32 coarse_blocks, middle_blocks;
    volatile OPJ_UINT32 num_ready;  /* read without the lock as a hint */
    OPJ_UINT32 *ready;
    /* Stacks, so that the memory used last is used next. */
    struct opj_t1_scratch {
        void *data;
        OPJ_UINT32 next;            /* the strip after the last one there */
    } *scratch;
    OPJ_UINT32 num_scratch;
    /* Cells hold a block of 8-bit coefficients each. */
    opj_t1_cell_t *cells;
    opj_t1_slab_t *slabs;
    OPJ_SIZE_T cell_size;
    struct opj_t1_unit {
        volatile OPJ_UINT32 blocks; /* yet to be decoded */
        OPJ_UINT32 readers;         /* strips yet to use it */
        /* Of the strip with its number: units, the coarse levels and the
         * blocks of the middle ones. */
        OPJ_UINT32 waits;
    } *units;
};

/* Who frees the coefficients of a block: the cache or nobody, the strips' cells,
 * or free. */
enum { T1_BORROWED, T1_CELL, T1_ALLOCATED };

static void opj_t1_strips_lock(opj_t1_strips_t *s)
{
    if (s->mutex) {
        opj_mutex_lock(s->mutex);
    }
}

static void opj_t1_strips_unlock(opj_t1_strips_t *s)
{
    if (s->mutex) {
        opj_mutex_unlock(s->mutex);
    }
}

static INLINE OPJ_UINT32 opj_t1_atomic_sub(volatile OPJ_UINT32 *v, OPJ_UINT32 n)
{
#if defined(__GNUC__) || defined(__clang__)
    return __atomic_sub_fetch(v, n, __ATOMIC_ACQ_REL);
#elif defined(_MSC_VER)
    return (OPJ_UINT32)_InterlockedExchangeAdd((volatile long *)v, -(long)n) - n;
#else
#error "opj_t1_atomic_sub requires __atomic or _Interlocked intrinsics"
#endif
}

static INLINE OPJ_UINT32 opj_t1_atomic_load(volatile OPJ_UINT32 *v)
{
#if defined(__GNUC__) || defined(__clang__)
    return __atomic_load_n(v, __ATOMIC_RELAXED);
#else
    return *v;
#endif
}

static INLINE void opj_t1_atomic_store(volatile OPJ_UINT32 *v, OPJ_UINT32 n)
{
#if defined(__GNUC__) || defined(__clang__)
    __atomic_store_n(v, n, __ATOMIC_RELAXED);
#else
    *v = n;
#endif
}

void opj_t1_strips_create(opj_tcd_t *tcd)
{
    opj_tcd_tile_t *tile = tcd->tcd_image->tiles;
    const opj_tccp_t *tccp = tcd->tcp->tccps;
    OPJ_UINT32 threads = (OPJ_UINT32)opj_thread_pool_get_thread_count(
                             tcd->thread_pool) + 1U;
    opj_dwt97_strips_t dwt;
    opj_t1_strips_t *s;
    OPJ_UINT32 i, count;
    OPJ_SIZE_T blocks;
    OPJ_INT32 *data;

    tcd->t1_strips = NULL;
    if (tile->numcomps != 1 || tccp->qmfbid != 0 ||
            (tcd->used_component && !tcd->used_component[0]) ||
            !opj_dwt97_strips_init(tcd, tile->comps, &dwt)) {
        return;
    }
    count = dwt.num_units;
    for (i = 0, blocks = 0; i < dwt.depth; ++i) {
        blocks += OPJ_DWT97_BLOCKS(&dwt.bands[i]);
    }
    if (dwt.scratch_size > SIZE_MAX / 4U / threads) {
        return;
    }
    s = (opj_t1_strips_t *)opj_calloc(1, sizeof(*s) +
                                      opj_uint_min(threads, count) * sizeof(s->scratch[0]) +
                                      blocks * sizeof(opj_dwt97_block_t) +
                                      count * (sizeof(s->units[0]) + sizeof(OPJ_UINT32)));
    if (!s) {
        return;
    }
    if (threads > 1U) {
        s->mutex = opj_mutex_create();
    }
    s->threads = opj_uint_min(threads, count);
    s->memory = opj_image_data_alloc(s->threads * dwt.scratch_size);
    /* The tile's own buffer holds the coarser levels. The caller also takes
     * it as a sign that the component was decoded. */
    if (tcd->whole_tile_decoding) {
        tile->comps->data_size_needed = dwt.plane_samples * sizeof(OPJ_FLOAT32);
        data = opj_alloc_tile_component_data(tile->comps) ? tile->comps->data : NULL;
    } else {
        opj_image_data_free(tile->comps->data_win);
        data = tile->comps->data_win = (OPJ_INT32 *)opj_image_data_alloc(
                                           dwt.plane_samples * sizeof(OPJ_FLOAT32));
    }
    if (!data || !s->memory || (threads > 1U && !s->mutex)) {
        if (s->mutex) {
            opj_mutex_destroy(s->mutex);
        }
        opj_image_data_free(s->memory);
        opj_free(s);
        return;
    }
    s->dwt = dwt;
    s->pret = &tcd->t1_ok;
    s->pool = tcd->thread_pool;
    s->count = count;
    s->coarse_blocks = s->middle_blocks = 1U;
    s->scratch = (struct opj_t1_scratch *)(s + 1);
    s->dwt.bands[0].blocks = (opj_dwt97_block_t *)(s->scratch + s->threads);
    for (i = 1U; i < dwt.depth; ++i) {
        s->dwt.bands[i].blocks = s->dwt.bands[i - 1U].blocks +
                                 OPJ_DWT97_BLOCKS(&dwt.bands[i - 1U]);
    }
    s->units = (struct opj_t1_unit *)(s->dwt.bands[0].blocks + blocks);
    s->ready = (OPJ_UINT32 *)(s->units + count);
    s->cell_size = (OPJ_SIZE_T)1 << (dwt.bands[0].block_w + dwt.bands[0].block_h);
    opj_dwt97_strips_bind(&s->dwt, (OPJ_FLOAT32 *)data);
    for (i = 0; i < s->threads; ++i) {
        s->scratch[s->num_scratch++].data = (OPJ_BYTE *)s->memory + i * dwt.scratch_size;
    }
    for (i = 0; i < count; ++i) {
        s->units[i].waits = i ? 4U : 3U;
        s->units[i].readers = i + 1U < count ? 2U : 1U;
    }
    tcd->t1_strips = s;
}

/* Frees the coefficients of a block. The caller holds the lock. */
static void opj_t1_strips_release(opj_t1_strips_t *s, opj_dwt97_block_t *block)
{
    if (block->owner == T1_CELL) {
        opj_t1_cell_t *cell = (opj_t1_cell_t *)block->data;
        cell->next = s->cells;
        s->cells = cell;
    } else if (block->owner == T1_ALLOCATED) {
        opj_free((void *)block->data);
    }
    block->data = NULL;
    block->owner = T1_BORROWED;
}

void opj_t1_strips_destroy(opj_tcd_t *tcd)
{
    opj_t1_strips_t *s = tcd->t1_strips;
    if (s) {
        opj_dwt97_block_t *const end = (opj_dwt97_block_t *)s->units;
        opj_dwt97_block_t *block;
        for (block = s->dwt.bands[0].blocks; block < end; ++block) {
            opj_t1_strips_release(s, block);
        }
        while (s->slabs) {
            opj_t1_slab_t *slab = s->slabs;
            s->slabs = slab->next;
            opj_aligned_free(slab);
        }
        if (s->mutex) {
            opj_mutex_destroy(s->mutex);
        }
        opj_image_data_free(s->memory);
        opj_free(s);
        tcd->t1_strips = NULL;
    }
}

OPJ_BOOL opj_t1_strips_idle(opj_t1_strips_t *s)
{
    OPJ_BOOL idle;
    opj_t1_strips_lock(s);
    idle = s->runners < s->threads;
    opj_t1_strips_unlock(s);
    return idle;
}

static void opj_t1_strips_run(opj_t1_strips_t *s);

static void opj_t1_strips_job(void *user, opj_tls_t *tls)
{
    opj_t1_strips_t *s = (opj_t1_strips_t *)user;
    (void)tls;
    opj_t1_strips_run(s);
    opj_t1_strips_lock(s);
    --s->runners;
    opj_t1_strips_unlock(s);
}

/* Strips [first, end) wait for one thing less. The caller runs one that became
 * ready. Workers that found no more blocks have left, so the others may need
 * new jobs. */
static void opj_t1_strips_advance(opj_t1_strips_t *s, OPJ_UINT32 first,
                                  OPJ_UINT32 end)
{
    OPJ_UINT32 i, num_ready, jobs = 0U;
    opj_t1_strips_lock(s);
    num_ready = s->num_ready;
    for (i = first; i < end && i < s->count; ++i) {
        if (--s->units[i].waits == 0U) {
            s->ready[num_ready++] = i;
        }
    }
    opj_t1_atomic_store(&s->num_ready, num_ready);
    if (num_ready > 1U && s->runners < s->threads) {
        jobs = opj_uint_min(num_ready - 1U, s->threads - s->runners);
        s->runners += jobs;
    }
    opj_t1_strips_unlock(s);
    for (i = 0; i < jobs; ++i) {
        if (!opj_thread_pool_submit_job(s->pool, opj_t1_strips_job, s)) {
            opj_t1_strips_lock(s);
            s->runners -= jobs - i;
            opj_t1_strips_unlock(s);
            break;
        }
    }
}

static void opj_t1_strips_unit_done(opj_t1_strips_t *s, OPJ_UINT32 unit)
{
    opj_t1_strips_advance(s, unit, unit + 2U);
}

/* Memory for the coefficients of a block that the cache does not hold. */
static void *opj_t1_strips_alloc(opj_t1_strips_t *s, OPJ_SIZE_T size, OPJ_BYTE *owner)
{
    opj_t1_cell_t *cell;
    if (size > s->cell_size) {
        void *data = opj_malloc(size);
        if (data) {
            *owner = T1_ALLOCATED;
        }
        return data;
    }
    opj_t1_strips_lock(s);
    if (!s->cells) {
        opj_t1_slab_t *slab = (opj_t1_slab_t *)opj_aligned_malloc(
                                  T1_SLAB_HEADER + T1_SLAB_CELLS * s->cell_size);
        if (slab) {
            OPJ_UINT32 i;
            slab->next = s->slabs;
            s->slabs = slab;
            for (i = T1_SLAB_CELLS; i-- > 0U;) {
                cell = (opj_t1_cell_t *)((OPJ_BYTE *)slab + T1_SLAB_HEADER + i * s->cell_size);
                cell->next = s->cells;
                s->cells = cell;
            }
        }
    }
    cell = s->cells;
    if (cell) {
        s->cells = cell->next;
        *owner = T1_CELL;
    }
    opj_t1_strips_unlock(s);
    return cell;
}

static void opj_t1_strips_coarse_done(opj_t1_strips_t *s)
{
    if (!opj_t1_status_ok(s->pret)) {
        return;
    }
    if (!opj_dwt97_strips_coarse(&s->dwt)) {
        opj_t1_status_fail(s->pret);
        return;
    }
    opj_t1_strips_advance(s, 0U, s->count);
}

/* No strip needs the coefficients of the unit any more. */
static void opj_t1_strips_unit_free(opj_t1_strips_t *s, OPJ_UINT32 unit)
{
    const opj_dwt97_bands_t *const b = &s->dwt.bands[0];
    OPJ_UINT32 band, first, end, i;
    opj_dwt97_strips_unit_rows(&s->dwt, unit, &first, &end);
    for (band = 0; band < 3U; ++band) {
        opj_dwt97_block_t *const blocks = b->blocks +
                                          band * (OPJ_SIZE_T)b->blocks_h * b->blocks_w;
        for (i = first * b->blocks_w; i < end * b->blocks_w; ++i) {
            opj_t1_strips_release(s, &blocks[i]);
        }
    }
}

/* Decodes the strips that have their coefficients. */
static void opj_t1_strips_run(opj_t1_strips_t *s)
{
    while (opj_t1_atomic_load(&s->num_ready) && opj_t1_status_ok(s->pret)) {
        OPJ_UINT32 i, unit;
        struct opj_t1_scratch scratch;
        opj_t1_strips_lock(s);
        if (!s->num_ready) {
            opj_t1_strips_unlock(s);
            return;
        }
        i = s->ready[s->num_ready - 1U];
        opj_t1_atomic_store(&s->num_ready, s->num_ready - 1U);
        scratch = s->scratch[--s->num_scratch];
        opj_t1_strips_unlock(s);

        opj_dwt97_strips_decode(&s->dwt, scratch.data, i, i && scratch.next == i);
        scratch.next = i + 1U;

        opj_t1_strips_lock(s);
        s->scratch[s->num_scratch++] = scratch;
        for (unit = i ? i - 1U : 0U; unit <= i; ++unit) {
            if (--s->units[unit].readers == 0U) {
                opj_t1_strips_unit_free(s, unit);
            }
        }
        opj_t1_strips_unlock(s);
    }
}

/* n blocks below the finest levels, or of those but the finest, are done. */
static void opj_t1_strips_blocks_done(opj_t1_strips_t *s, OPJ_BOOL coarse, OPJ_UINT32 n)
{
    if (opj_t1_atomic_sub(coarse ? &s->coarse_blocks : &s->middle_blocks, n) == 0U) {
        if (coarse) {
            opj_t1_strips_coarse_done(s);
        } else {
            opj_t1_strips_advance(s, 0U, s->count);
        }
    }
}

static void opj_t1_strips_block_done(opj_t1_strips_t *s, const opj_t1_cblk_item_t *item)
{
    if (item->resno < s->dwt.top) {
        opj_t1_strips_blocks_done(s, item->resno + s->dwt.depth <= s->dwt.top, 1U);
    } else {
        const OPJ_UINT32 unit = opj_dwt97_strips_unit(&s->dwt, item->cblk->y0);
        if (opj_t1_atomic_sub(&s->units[unit].blocks, 1U) == 0U) {
            opj_t1_strips_unit_done(s, unit);
        }
    }
}

/* Counts the blocks of a batch before it is submitted, and sorts those of the
 * finest bands by units. */
static OPJ_BOOL opj_t1_strips_plan(opj_t1_strips_t *s, OPJ_UINT32 first_res,
                                   OPJ_UINT32 end_res, OPJ_UINT32 end_unit,
                                   opj_t1_work_t *work)
{
    const OPJ_UINT32 top = s->dwt.top;
    const OPJ_UINT32 count = work ? work->count : 0U;
    OPJ_UINT32 coarse = 0U, middle, i, at = 0U;

    while (coarse < count && work->items[coarse].resno + s->dwt.depth <= top) {
        ++coarse;
    }
    middle = coarse;
    while (middle < count && work->items[middle].resno < top) {
        ++middle;
    }
    if (count > middle) {
        const OPJ_UINT32 n = count - middle;
        opj_t1_cblk_item_t *from = (opj_t1_cblk_item_t *)opj_malloc(n * sizeof(*from));
        OPJ_UINT32 *next = (OPJ_UINT32 *)opj_malloc(s->count * sizeof(*next));
        if (!from || !next) {
            opj_free(from);
            opj_free(next);
            return OPJ_FALSE;
        }
        memcpy(from, work->items + middle, n * sizeof(*from));
        for (i = 0; i < n; ++i) {
            ++s->units[opj_dwt97_strips_unit(&s->dwt, from[i].cblk->y0)].blocks;
        }
        for (i = s->planned; i < s->count; ++i) {
            next[i] = middle + at;
            at += s->units[i].blocks;
        }
        for (i = 0; i < n; ++i) {
            work->items[next[opj_dwt97_strips_unit(&s->dwt, from[i].cblk->y0)]++] = from[i];
        }
        opj_free(from);
        opj_free(next);
    }
    /* The first batch has all blocks below the finest levels. */
    if (first_res == 0U) {
        s->coarse_blocks = 1U + coarse;
        opj_t1_strips_blocks_done(s, OPJ_TRUE, 1U);
    }
    if (first_res < top) {
        /* Those of earlier batches may be under way. */
        opj_t1_atomic_sub(&s->middle_blocks, 0U - (middle - coarse));
        if (end_res >= top) {
            opj_t1_strips_blocks_done(s, OPJ_FALSE, 1U);
        }
    }
    if (end_res > top) {
        for (; s->planned < end_unit; ++s->planned) {
            if (!s->units[s->planned].blocks) {
                opj_t1_strips_unit_done(s, s->planned);
            }
        }
    }
    return OPJ_TRUE;
}

static INLINE OPJ_BOOL opj_t1_cblk_is_empty(const opj_tcd_cblk_dec_t* cblk,
        const opj_tccp_t* tccp,
        OPJ_BOOL check_pterm)
{
    if ((tccp->cblksty & J2K_CCP_CBLKSTY_HT) != 0) {
        return tccp->roishift == 0 && (cblk->Mb == 0 || cblk->numchunks == 0);
    }
    if ((OPJ_INT32)((OPJ_UINT32)tccp->roishift + cblk->numbps) >= 31) {
        return OPJ_FALSE;
    }
    return cblk->numchunks == 0 || (!check_pterm && cblk->real_num_segs == 0);
}

static void opj_t1_clbl_decode_processor(void* user_data, opj_tls_t* tls)
{
    opj_tcd_cblk_dec_t* cblk;
    opj_tcd_band_t* band;
    opj_tcd_tilecomp_t* tilec;
    opj_tccp_t* tccp;
    OPJ_INT32* OPJ_RESTRICT datap;
    OPJ_UINT32 cblk_w, cblk_h;
    OPJ_INT32 x, y;
    OPJ_UINT32 i, j;
    opj_t1_cblk_decode_processing_job_t* job;
    opj_t1_t* t1;
    OPJ_UINT32 resno;
    OPJ_UINT32 tile_w;
    opj_dwt97_block_t *block = NULL;
    const void *cached;

    job = (opj_t1_cblk_decode_processing_job_t*) user_data;

    cblk = job->cblk;
    resno = job->resno;
    band = job->band;
    tilec = job->tilec;
    tccp = job->tccp;

    if (!opj_t1_status_ok(job->pret)) {
        return;
    }

    if (job->strips) {
        const OPJ_BOOL packed = resno + job->strips->dwt.depth > job->strips->dwt.top;
        if (opj_t1_cblk_is_empty(cblk, tccp, job->check_pterm)) {
            if (!packed) {
                opj_dwt97_strips_store(&job->strips->dwt, resno, band, cblk, NULL);
            }
            return;
        }
        if (packed) {
            block = opj_dwt97_strips_block(&job->strips->dwt, resno, band, cblk);
            if (!block) {
                return;
            }
            block->stride = (OPJ_UINT16)(cblk->x1 - cblk->x0);
            block->wide = (OPJ_BYTE)opj_t1_is_wide(cblk);
            /* The transform reads it in the cache. */
            block->data = opj_t1_cache_find(job->cache, cblk, band->bandno,
                                            (OPJ_UINT32)tccp->roishift, tccp->cblksty);
            if (block->data) {
                return;
            }
        }
    } else if (job->whole_tile_decoding) {
        assert(!cblk->decoded_data);
        if (opj_t1_cblk_is_empty(cblk, tccp, job->check_pterm)) {
            cblk_w = (OPJ_UINT32)(cblk->x1 - cblk->x0);
            cblk_h = (OPJ_UINT32)(cblk->y1 - cblk->y0);
            if (cblk_w > 0 && cblk_h > 0) {
                OPJ_INT32* OPJ_RESTRICT tiledp;
                tile_w = (OPJ_UINT32)(tilec->resolutions[tilec->minimum_num_resolutions - 1].x1
                                      -
                                      tilec->resolutions[tilec->minimum_num_resolutions - 1].x0);
                x = cblk->x0 - band->x0;
                y = cblk->y0 - band->y0;
                if (band->bandno & 1) {
                    opj_tcd_resolution_t* pres = &tilec->resolutions[resno - 1];
                    x += pres->x1 - pres->x0;
                }
                if (band->bandno & 2) {
                    opj_tcd_resolution_t* pres = &tilec->resolutions[resno - 1];
                    y += pres->y1 - pres->y0;
                }
                tiledp = &tilec->data[(OPJ_SIZE_T)y * tile_w + (OPJ_SIZE_T)x];
                for (j = 0; j < cblk_h; ++j) {
                    memset(tiledp + (OPJ_SIZE_T)j * tile_w, 0, cblk_w * sizeof(OPJ_INT32));
                }
            }
            return;
        }
    } else if (!tilec->strip_width) {
        cblk_w = (OPJ_UINT32)(cblk->x1 - cblk->x0);
        cblk_h = (OPJ_UINT32)(cblk->y1 - cblk->y0);

        cblk->decoded_data = (OPJ_INT32*)opj_aligned_malloc(sizeof(OPJ_INT32) *
                             cblk_w * cblk_h);
        if (cblk->decoded_data == NULL) {
            if (job->p_manager_mutex) {
                opj_mutex_lock(job->p_manager_mutex);
            }
            opj_event_msg(job->p_manager, EVT_ERROR,
                          "Cannot allocate cblk->decoded_data\n");
            if (job->p_manager_mutex) {
                opj_mutex_unlock(job->p_manager_mutex);
            }
            opj_t1_status_fail(job->pret);
            return;
        }
        /* Zero-init required */
        memset(cblk->decoded_data, 0, sizeof(OPJ_INT32) * cblk_w * cblk_h);
    }

    tile_w = (OPJ_UINT32)(tilec->resolutions[tilec->minimum_num_resolutions - 1].x1
                          -
                          tilec->resolutions[tilec->minimum_num_resolutions - 1].x0);

    t1 = (opj_t1_t*) opj_tls_get(tls, OPJ_TLS_KEY_T1);
    if (t1 == NULL) {
        t1 = opj_t1_create(OPJ_FALSE);
        if (t1 == NULL) {
            opj_event_msg(job->p_manager, EVT_ERROR,
                          "Cannot allocate Tier 1 handle\n");
            opj_t1_status_fail(job->pret);
            return;
        }
        if (!opj_tls_set(tls, OPJ_TLS_KEY_T1, t1, opj_t1_destroy_wrapper)) {
            opj_event_msg(job->p_manager, EVT_ERROR,
                          "Unable to set t1 handle as TLS\n");
            opj_t1_destroy(t1);
            opj_t1_status_fail(job->pret);
            return;
        }
    }
    t1->mustuse_cblkdatabuffer = job->mustuse_cblkdatabuffer;

    cached = block ? NULL : opj_t1_cache_find(job->cache, cblk, band->bandno,
             (OPJ_UINT32)tccp->roishift, tccp->cblksty);
    if (cached) {
        /* Raw coefficients still pass through the normal dequantization. */
        if (!cblk->decoded_data && !opj_t1_ensure_data(t1, (OPJ_UINT32)(cblk->x1 - cblk->x0),
                (OPJ_UINT32)(cblk->y1 - cblk->y0))) {
            opj_t1_status_fail(job->pret);
            return;
        }
        t1->w = (OPJ_UINT32)(cblk->x1 - cblk->x0);
        t1->h = (OPJ_UINT32)(cblk->y1 - cblk->y0);
        opj_t1_unpack(cblk, cached, cblk->decoded_data ? cblk->decoded_data : t1->data);
    } else if ((tccp->cblksty & J2K_CCP_CBLKSTY_HT) != 0) {
        if (OPJ_FALSE == opj_t1_ht_decode_cblk(
                    t1,
                    cblk,
                    band->bandno,
                    (OPJ_UINT32)tccp->roishift,
                    tccp->cblksty,
                    job->p_manager,
                    job->p_manager_mutex,
                    job->check_pterm)) {
            opj_t1_status_fail(job->pret);
            return;
        }
    } else {
        if (OPJ_FALSE == opj_t1_decode_cblk(
                    t1,
                    cblk,
                    band->bandno,
                    (OPJ_UINT32)tccp->roishift,
                    tccp->cblksty,
                    job->p_manager,
                    job->p_manager_mutex,
                    job->check_pterm)) {
            opj_t1_status_fail(job->pret);
            return;
        }
    }

    if (!cached) {
        cached = opj_t1_cache_store(job->cache, cblk, band->bandno,
                                    (OPJ_UINT32)tccp->roishift, tccp->cblksty,
                                    cblk->decoded_data ? cblk->decoded_data : t1->data);
    }
    if (block) {
        if (!cached) {
            void *data = opj_t1_strips_alloc(job->strips, ((OPJ_SIZE_T)t1->w * t1->h) <<
                                             block->wide, &block->owner);
            if (!data) {
                opj_t1_status_fail(job->pret);
                return;
            }
            opj_t1_pack(cblk, t1->data, data);
            cached = data;
        }
        block->data = cached;
        return;
    }

    x = cblk->x0 - band->x0;
    y = cblk->y0 - band->y0;
    if (band->bandno & 1) {
        opj_tcd_resolution_t* pres = &tilec->resolutions[resno - 1];
        x += pres->x1 - pres->x0;
    }
    if (band->bandno & 2) {
        opj_tcd_resolution_t* pres = &tilec->resolutions[resno - 1];
        y += pres->y1 - pres->y0;
    }

    datap = cblk->decoded_data ? cblk->decoded_data : t1->data;
    cblk_w = t1->w;
    cblk_h = t1->h;

    if (tccp->roishift) {
        if (tccp->roishift >= 31) {
            for (j = 0; j < cblk_h; ++j) {
                for (i = 0; i < cblk_w; ++i) {
                    datap[(j * cblk_w) + i] = 0;
                }
            }
        } else {
            OPJ_INT32 thresh = 1 << tccp->roishift;
            for (j = 0; j < cblk_h; ++j) {
                for (i = 0; i < cblk_w; ++i) {
                    OPJ_INT32 val = datap[(j * cblk_w) + i];
                    OPJ_INT32 mag = abs(val);
                    if (mag >= thresh) {
                        mag >>= tccp->roishift;
                        datap[(j * cblk_w) + i] = val < 0 ? -mag : mag;
                    }
                }
            }
        }
    }

    if (job->strips) {
        opj_dwt97_strips_store(&job->strips->dwt, resno, band, cblk, datap);
        return;
    }

    /* Both can be non NULL if for example decoding a full tile and then */
    /* partially a tile. In which case partial decoding should be the */
    /* priority */
    assert(cblk->decoded_data || tilec->data || tilec->strip_width);

    if (cblk->decoded_data) {
        OPJ_UINT32 cblk_size = cblk_w * cblk_h;
        if (tccp->qmfbid == 1) {
            for (i = 0; i < cblk_size; ++i) {
                datap[i] /= 2;
            }
        } else {        /* if (tccp->qmfbid == 0) */
            const float stepsize = 0.5f * band->stepsize;
            i = 0;
#ifdef OPJ_SIMD_128
            {
                const opj_simd_f32x4_t vstep = opj_simd_f32_splat(stepsize);
                for (; i < (cblk_size & ~15U); i += 16) {
                    opj_simd_f32x4_t d0 = opj_simd_i32_to_f32(opj_simd_i32_load(datap + 0));
                    opj_simd_f32x4_t d1 = opj_simd_i32_to_f32(opj_simd_i32_load(datap + 4));
                    opj_simd_f32x4_t d2 = opj_simd_i32_to_f32(opj_simd_i32_load(datap + 8));
                    opj_simd_f32x4_t d3 = opj_simd_i32_to_f32(opj_simd_i32_load(datap + 12));
                    opj_simd_f32_store(datap + 0, opj_simd_f32_mul(d0, vstep));
                    opj_simd_f32_store(datap + 4, opj_simd_f32_mul(d1, vstep));
                    opj_simd_f32_store(datap + 8, opj_simd_f32_mul(d2, vstep));
                    opj_simd_f32_store(datap + 12, opj_simd_f32_mul(d3, vstep));
                    datap += 16;
                }
            }
#endif
            for (; i < cblk_size; ++i) {
                OPJ_FLOAT32 tmp = ((OPJ_FLOAT32)(*datap)) * stepsize;
                memcpy(datap, &tmp, sizeof(tmp));
                datap++;
            }
        }
    } else if (tccp->qmfbid == 1) {
        OPJ_INT32* OPJ_RESTRICT tiledp = &tilec->data[(OPJ_SIZE_T)y * tile_w +
                                                       (OPJ_SIZE_T)x];
        for (j = 0; j < cblk_h; ++j) {
            //positive -> round down aka.  (83)/2 =  41.5 ->  41
            //negative -> round up   aka. (-83)/2 = -41.5 -> -41
#if defined(__AVX512F__)
            OPJ_INT32* ptr_in = datap + (j * cblk_w);
            OPJ_INT32* ptr_out = tiledp + (j * (OPJ_SIZE_T)tile_w);
            for (i = 0; i < cblk_w / 16; ++i) {
                __m512i in_avx = _mm512_loadu_si512((__m512i*)(ptr_in));
                const __m512i add_avx = _mm512_srli_epi32(in_avx, 31);
                in_avx = _mm512_add_epi32(in_avx, add_avx);
                _mm512_storeu_si512((__m512i*)(ptr_out), _mm512_srai_epi32(in_avx, 1));
                ptr_in += 16;
                ptr_out += 16;
            }

            for (i = 0; i < cblk_w % 16; ++i) {
                ptr_out[i] = ptr_in[i] / 2;
            }
#elif defined(__AVX2__)
            OPJ_INT32* ptr_in = datap + (j * cblk_w);
            OPJ_INT32* ptr_out = tiledp + (j * (OPJ_SIZE_T)tile_w);
            for (i = 0; i < cblk_w / 8; ++i) {
                __m256i in_avx = _mm256_loadu_si256((__m256i*)(ptr_in));
                const __m256i add_avx = _mm256_srli_epi32(in_avx, 31);
                in_avx = _mm256_add_epi32(in_avx, add_avx);
                _mm256_storeu_si256((__m256i*)(ptr_out), _mm256_srai_epi32(in_avx, 1));
                ptr_in += 8;
                ptr_out += 8;
            }

            for (i = 0; i < cblk_w % 8; ++i) {
                ptr_out[i] = ptr_in[i] / 2;
            }
#else
            const OPJ_INT32* OPJ_RESTRICT ptr_in = datap + (OPJ_SIZE_T)j * cblk_w;
            OPJ_INT32* OPJ_RESTRICT ptr_out = tiledp + (OPJ_SIZE_T)j * tile_w;
            for (i = 0; i < cblk_w; ++i) {
                ptr_out[i] = ptr_in[i] / 2;
            }
#endif
        }
    } else {        /* if (tccp->qmfbid == 0) */
        const float stepsize = 0.5f * band->stepsize;
        OPJ_INT32 *plane = tilec->data;
        OPJ_UINT32 cols = cblk_w;
        if (tilec->strip_width) {
            /* LL0 and the first detail bands have the same sampling. */
            OPJ_UINT32 level = tilec->minimum_num_resolutions - 1 - resno;
            OPJ_UINT32 shift = level + (resno != 0);
            OPJ_UINT32 start = tilec->strip_left >> shift;
            OPJ_UINT32 low = opj_uint_ceildivpow2(tilec->strip_width, shift);
            OPJ_UINT32 high = opj_uint_ceildivpow2(tilec->strip_width, level) - low;
            OPJ_UINT32 end = start + ((band->bandno & 1) ? high : low);
            OPJ_UINT32 lo = opj_uint_max(start, (OPJ_UINT32)cblk->x0);
            OPJ_UINT32 hi = opj_uint_min(end, (OPJ_UINT32)cblk->x1);
            if (lo >= hi) {
                return;
            }
            plane = tilec->data_win;
            tile_w = tilec->strip_width;
            x = (OPJ_INT32)((lo - start) + ((band->bandno & 1) ? low : 0));
            datap += lo - (OPJ_UINT32)cblk->x0;
            cols = hi - lo;
        }
        for (j = 0; j < cblk_h; ++j) {
            OPJ_FLOAT32 *OPJ_RESTRICT out = (OPJ_FLOAT32 *)plane +
                                           ((OPJ_SIZE_T)y + j) * tile_w + x;
            const OPJ_INT32 *in = datap + (OPJ_SIZE_T)j * cblk_w;
            for (i = 0; i < cols; ++i) {
                out[i] = (OPJ_FLOAT32)in[i] * stepsize;
            }
        }
    }

}


static INLINE OPJ_UINT32 opj_t1_work_take_one(opj_t1_work_t *work)
{
#if defined(__GNUC__) || defined(__clang__)
    return __atomic_fetch_add(&work->next_index, 1U, __ATOMIC_RELAXED);
#elif defined(_MSC_VER)
    return (OPJ_UINT32)_InterlockedIncrement((volatile long *)&work->next_index) - 1U;
#else
#error "opj_t1_work_take_one requires __atomic or _Interlocked intrinsics"
#endif
}

static void opj_t1_work_release(opj_t1_work_t *work, OPJ_UINT32 n)
{
    OPJ_UINT32 rem;
#if defined(__GNUC__) || defined(__clang__)
    rem = __atomic_sub_fetch(&work->active_workers, n, __ATOMIC_ACQ_REL);
#elif defined(_MSC_VER)
    rem = (OPJ_UINT32)_InterlockedExchangeAdd((volatile long *)&work->active_workers,
                                              -(long)n) - n;
#else
#error "opj_t1_work_release requires __atomic or _Interlocked intrinsics"
#endif
    if (rem == 0U) {
        opj_free(work);
    }
}

static void opj_t1_work_worker(void *data, opj_tls_t *tls)
{
    opj_t1_work_t *work = (opj_t1_work_t *)data;
    opj_t1_cblk_decode_processing_job_t job;

    job.whole_tile_decoding = work->whole_tile_decoding;
    job.tilec = work->tilec;
    job.tccp = work->tccp;
    job.mustuse_cblkdatabuffer = work->threaded;
    job.pret = work->pret;
    job.p_manager = work->p_manager;
    job.p_manager_mutex = work->p_manager_mutex;
    job.check_pterm = work->check_pterm;
    job.strips = work->strips;

    /* Claim codeblocks one at a time in increasing resolution order so that
     * cheaper high-resolution blocks run last at the tail of the tile. */
    for (;;) {
        OPJ_UINT32 idx;
        const opj_t1_cblk_item_t *item;
        if (!opj_t1_status_ok(work->pret)) {
            break;
        }
        if (work->strips) {
            opj_t1_strips_run(work->strips);
        }
        idx = opj_t1_work_take_one(work);
        if (idx >= work->count) {
            break;
        }
        item = &work->items[idx];
        job.cblk = item->cblk;
        job.band = item->band;
        job.resno = item->resno;
        job.cache = item->cache;
        opj_t1_clbl_decode_processor(&job, tls);
        if (work->strips) {
            opj_t1_strips_block_done(work->strips, item);
        }
    }
    if (work->strips) {
        opj_t1_strips_lock(work->strips);
        --work->strips->runners;
        opj_t1_strips_unlock(work->strips);
    }
    opj_t1_work_release(work, 1U);
}

void opj_t1_decode_cblks(opj_tcd_t* tcd,
                         OPJ_UINT32 end_res,
                         OPJ_UINT32 end_prec,
                         opj_tcd_tilecomp_t* tilec,
                         opj_tccp_t* tccp,
                         opj_event_mgr_t *p_manager,
                         opj_mutex_t* p_manager_mutex,
                         OPJ_BOOL check_pterm
                        )
{
    volatile OPJ_BOOL *pret = &tcd->t1_ok;
    opj_thread_pool_t* tp = tcd->thread_pool;
    OPJ_UINT32 resno, bandno, precno, cblkno;
    const int num_workers = opj_thread_pool_get_thread_count(tp);
    const OPJ_BOOL threaded = num_workers > 0;
    opj_t1_strips_t *const strips = tcd->t1_strips;
    opj_t1_work_t *work = NULL;
    OPJ_UINT32 work_capacity = 0U, end_unit = 0U;
    opj_t1_cache *cache = check_pterm || (tccp->cblksty & J2K_CCP_CBLKSTY_HT) ?
                          NULL : opj_active_t1_cache();
    /* Components may run concurrently. Interleave their block ordinals. */
    OPJ_UINT64 ordinal = tcd->t1_first_res ? tcd->t1_next_ordinal : tilec->compno;
    tcd->has_decoded_data |= !tcd->whole_tile_decoding && !strips;

#ifdef DEBUG_VERBOSE
    OPJ_UINT32 codeblocks_decoded = 0;
    printf("Enter opj_t1_decode_cblks()\n");
#endif

    for (resno = tcd->t1_first_res; resno < end_res; ++resno) {
        opj_tcd_resolution_t* res = &tilec->resolutions[resno];

        const OPJ_UINT32 first = resno == tcd->t1_first_res ? tcd->t1_first_prec : 0U;
        const OPJ_UINT32 end = resno + 1U == end_res ?
                               opj_uint_min(end_prec, res->numprecincts) : res->numprecincts;

        for (bandno = 0; bandno < res->numbands; ++bandno) {
            opj_tcd_band_t* OPJ_RESTRICT band = &res->bands[bandno];

            for (precno = first; precno < end; ++precno) {
                opj_tcd_precinct_t* precinct = &band->precincts[precno];

                if (!opj_tcd_is_subband_area_of_interest(tcd,
                        tilec->compno,
                        resno,
                        band->bandno,
                        (OPJ_UINT32)precinct->x0,
                        (OPJ_UINT32)precinct->y0,
                        (OPJ_UINT32)precinct->x1,
                        (OPJ_UINT32)precinct->y1)) {
                    continue;
                }

                for (cblkno = 0; cblkno < precinct->cw * precinct->ch; ++cblkno) {
                    opj_tcd_cblk_dec_t* cblk = &precinct->cblks.dec[cblkno];

                    if (!opj_tcd_is_subband_area_of_interest(tcd,
                            tilec->compno,
                            resno,
                            band->bandno,
                            (OPJ_UINT32)cblk->x0,
                            (OPJ_UINT32)cblk->y0,
                            (OPJ_UINT32)cblk->x1,
                            (OPJ_UINT32)cblk->y1)) {
                        continue;
                    }

                    if (!tcd->whole_tile_decoding) {
                        OPJ_UINT32 cblk_w = (OPJ_UINT32)(cblk->x1 - cblk->x0);
                        OPJ_UINT32 cblk_h = (OPJ_UINT32)(cblk->y1 - cblk->y0);
                        assert(!cblk->decoded_data);
                        if (cblk_w == 0 || cblk_h == 0) {
                            continue;
                        }
                        if (opj_t1_cblk_is_empty(cblk, tccp, check_pterm)) {
                            continue;
                        }
#ifdef DEBUG_VERBOSE
                        printf("Decoding codeblock %d,%d at resno=%d, bandno=%d\n",
                               cblk->x0, cblk->y0, resno, bandno);
#endif
                    }

                    /* No other size of a whole image shares its finest level. */
                    opj_t1_slot *slot = tcd->whole_tile_decoding &&
                                        resno + 1U == tilec->numresolutions ? NULL :
                                        opj_t1_cache_claim(cache, ordinal,
                                                tcd->whole_tile_decoding, cblk, band->bandno, resno);
                    ordinal += tcd->image->numcomps;
                    if (threaded || strips) {
                        if (work == NULL || work->count == work_capacity) {
                            OPJ_UINT32 new_cap;
                            OPJ_SIZE_T alloc_sz;
                            opj_t1_work_t *grown;
                            if (work_capacity == 0U) {
                                new_cap = 64U;
                            } else if (work_capacity <= (UINT32_MAX / 4U)) {
                                new_cap = work_capacity * 2U;
                            } else if (work_capacity < (UINT32_MAX / 2U)) {
                                new_cap = UINT32_MAX / 2U;
                            } else {
                                opj_free(work);
                                opj_t1_status_fail(pret);
                                return;
                            }
                            if ((OPJ_SIZE_T)new_cap >
                                    (SIZE_MAX - sizeof(opj_t1_work_t)) / sizeof(opj_t1_cblk_item_t)) {
                                opj_free(work);
                                opj_t1_status_fail(pret);
                                return;
                            }
                            alloc_sz = sizeof(opj_t1_work_t) +
                                       (OPJ_SIZE_T)new_cap * sizeof(opj_t1_cblk_item_t);
                            grown = (opj_t1_work_t *)opj_realloc(work, alloc_sz);
                            if (!grown) {
                                opj_free(work);
                                opj_t1_status_fail(pret);
                                return;
                            }
                            if (work == NULL) {
                                grown->tilec = tilec;
                                grown->tccp = tccp;
                                grown->pret = pret;
                                grown->p_manager = p_manager;
                                grown->p_manager_mutex = p_manager_mutex;
                                grown->whole_tile_decoding = tcd->whole_tile_decoding;
                                grown->check_pterm = check_pterm;
                                grown->threaded = threaded || tcd->tcp->m_data_borrowed;
                                grown->strips = strips;
                                grown->count = 0U;
                                grown->next_index = 0U;
                                grown->active_workers = 0U;
                            }
                            work = grown;
                            work_capacity = new_cap;
                        }
                        {
                            opj_t1_cblk_item_t *item = &work->items[work->count++];
                            item->cblk = cblk;
                            item->band = band;
                            item->resno = resno;
                            item->cache = slot;
                        }
                    } else {
                        opj_t1_cblk_decode_processing_job_t stack_job;
                        stack_job.whole_tile_decoding = tcd->whole_tile_decoding;
                        stack_job.cache = slot;
                        stack_job.resno = resno;
                        stack_job.cblk = cblk;
                        stack_job.band = band;
                        stack_job.tilec = tilec;
                        stack_job.tccp = tccp;
                        stack_job.pret = pret;
                        stack_job.p_manager_mutex = p_manager_mutex;
                        stack_job.p_manager = p_manager;
                        stack_job.check_pterm = check_pterm;
                        stack_job.mustuse_cblkdatabuffer = tcd->tcp->m_data_borrowed;
                        stack_job.strips = NULL;
                        opj_thread_pool_submit_job(tp, opj_t1_clbl_decode_processor, &stack_job);
                        if (!opj_t1_status_ok(pret)) {
                            return;
                        }
                    }
#ifdef DEBUG_VERBOSE
                    codeblocks_decoded ++;
#endif
                } /* cblkno */
            } /* precno */
        } /* bandno */
    } /* resno */
    tcd->t1_next_ordinal = ordinal;
    if (strips) {
        const opj_tcd_resolution_t *res = &tilec->resolutions[end_res - 1U];
        end_unit = end_prec == UINT32_MAX ? strips->count :
                   ((end_prec / res->pw) << res->cbgheightexpn) / OPJ_DWT97_UNIT_ROWS;
    }

    if (strips && !opj_t1_strips_plan(strips, tcd->t1_first_res, end_res, end_unit, work)) {
        opj_free(work);
        opj_t1_status_fail(pret);
        return;
    }
    if (work != NULL) {
        const OPJ_UINT32 max_jobs = (OPJ_UINT32)num_workers + 1U;
        OPJ_UINT32 num_jobs = max_jobs < work->count ? max_jobs : work->count;
        OPJ_UINT32 j;
        work->active_workers = num_jobs + 1U;
        if (strips) {
            opj_t1_strips_lock(strips);
            strips->runners += num_jobs;
            opj_t1_strips_unlock(strips);
        }
        for (j = 0; j < num_jobs; ++j) {
            if (!opj_thread_pool_submit_job(tp, opj_t1_work_worker, work)) {
                opj_t1_status_fail(pret);
                opj_t1_work_release(work, num_jobs - j);
                break;
            }
        }
        opj_t1_work_release(work, 1U);
    } else if (strips) {
        opj_t1_strips_run(strips);
    }

#ifdef DEBUG_VERBOSE
    printf("Leave opj_t1_decode_cblks(). Number decoded: %d\n", codeblocks_decoded);
#endif
    return;
}


static OPJ_BOOL opj_t1_decode_cblk(opj_t1_t *t1,
                                   opj_tcd_cblk_dec_t* cblk,
                                   OPJ_UINT32 orient,
                                   OPJ_UINT32 roishift,
                                   OPJ_UINT32 cblksty,
                                   opj_event_mgr_t *p_manager,
                                   opj_mutex_t* p_manager_mutex,
                                   OPJ_BOOL check_pterm)
{
    opj_mqc_t *mqc = &(t1->mqc);   /* MQC component */

    OPJ_INT32 bpno_plus_one;
    OPJ_UINT32 passtype;
    OPJ_UINT32 segno, passno;
    OPJ_BYTE* cblkdata = NULL;
    OPJ_UINT32 cblkdataindex = 0;
    OPJ_BYTE type = T1_TYPE_MQ; /* BYPASS mode */
    OPJ_INT32* original_t1_data = NULL;

    mqc->lut_ctxno_zc_orient = lut_dec_zc[orient];

    if (cblk->decoded_data) {   /* already cleared */
        t1->w = (OPJ_UINT32)(cblk->x1 - cblk->x0);
        t1->h = (OPJ_UINT32)(cblk->y1 - cblk->y0);
    } else {
        if (!opj_t1_ensure_data(t1, (OPJ_UINT32)(cblk->x1 - cblk->x0),
                                (OPJ_UINT32)(cblk->y1 - cblk->y0))) {
            return OPJ_FALSE;
        }
        if (t1->data) {
            memset(t1->data, 0, (OPJ_SIZE_T)t1->w * t1->h * sizeof(OPJ_INT32));
        }
    }

    bpno_plus_one = (OPJ_INT32)(roishift + cblk->numbps);
    if (bpno_plus_one >= 31) {
        if (p_manager_mutex) {
            opj_mutex_lock(p_manager_mutex);
        }
        opj_event_msg(p_manager, EVT_WARNING,
                      "opj_t1_decode_cblk(): unsupported bpno_plus_one = %d >= 31\n",
                      bpno_plus_one);
        if (p_manager_mutex) {
            opj_mutex_unlock(p_manager_mutex);
        }
        return OPJ_FALSE;
    }
    passtype = 2;

    t1->groups_stride = (t1->w + 7U) / 8U + 2U;
    {
        const OPJ_UINT32 count = t1->groups_stride * ((t1->h + 3U) / 4U + 2U);
        OPJ_UINT32 bit;
        /* Bit one is the second row of column zero. Its offset is the
         * width used to build this worker's table. */
        if (t1->offsets[1] != t1->w) {
            for (bit = 0; bit < 48; ++bit) {
                t1->offsets[bit] = (OPJ_UINT16)(bit % 6 * t1->w + bit / 6);
            }
        }
        assert(count <= T1_MAX_GROUPS);
        memset(t1->groups, 0, count * sizeof(*t1->groups));
    }
    /* Mark padding once instead of clipping the groups in every pass.
     * A real refined sample is already significant. Padding stays
     * insignificant, so it cannot affect neighbours or be refined. */
    if ((t1->w & 7U) || (t1->h & 3U)) {
        OPJ_UINT32 y;
        for (y = 0; y < t1->h; y += 4U) {
            opj_t1_group_t *g = opj_t1_stripe_groups(t1, y);
            OPJ_UINT32 x = t1->h - y < 4U ? 0U : (t1->w & ~7U);
            for (; x < t1->w; x += 8U) {
                g[x / 8U].refined = T1_SAMPLES ^ opj_t1_group_samples(t1->w - x, t1->h - y);
            }
        }
    }
    opj_mqc_reset_dec(mqc);

    if (cblk->corrupted) {
        assert(cblk->numchunks == 0);
        return OPJ_TRUE;
    }

    /* Even if we have a single chunk, in multi-threaded decoding */
    /* the insertion of our synthetic marker might potentially override */
    /* valid codestream of other codeblocks decoded in parallel. */
    if (cblk->numchunks > 1 || (t1->mustuse_cblkdatabuffer &&
                                cblk->numchunks > 0)) {
        OPJ_UINT32 i;
        OPJ_UINT32 cblk_len;

        /* Compute whole codeblock length from chunk lengths */
        cblk_len = 0;
        for (i = 0; i < cblk->numchunks; i++) {
            cblk_len += cblk->chunks[i].len;
        }

        /* Allocate temporary memory if needed */
        if (cblk_len + OPJ_COMMON_CBLK_DATA_EXTRA > t1->cblkdatabuffersize) {
            cblkdata = (OPJ_BYTE*)opj_realloc(t1->cblkdatabuffer,
                                              cblk_len + OPJ_COMMON_CBLK_DATA_EXTRA);
            if (cblkdata == NULL) {
                return OPJ_FALSE;
            }
            t1->cblkdatabuffer = cblkdata;
            memset(t1->cblkdatabuffer + cblk_len, 0, OPJ_COMMON_CBLK_DATA_EXTRA);
            t1->cblkdatabuffersize = cblk_len + OPJ_COMMON_CBLK_DATA_EXTRA;
        }

        /* Concatenate all chunks */
        cblkdata = t1->cblkdatabuffer;
        cblk_len = 0;
        for (i = 0; i < cblk->numchunks; i++) {
            memcpy(cblkdata + cblk_len, cblk->chunks[i].data, cblk->chunks[i].len);
            cblk_len += cblk->chunks[i].len;
        }
    } else if (cblk->numchunks == 1) {
        cblkdata = cblk->chunks[0].data;
    } else {
        /* Not sure if that can happen in practice, but avoid Coverity to */
        /* think we will dereference a null cblkdta pointer */
        return OPJ_TRUE;
    }

    /* For subtile decoding, directly decode in the decoded_data buffer of */
    /* the code-block. Hack t1->data to point to it, and restore it later */
    if (cblk->decoded_data) {
        original_t1_data = t1->data;
        t1->data = cblk->decoded_data;
    }

    for (segno = 0; segno < cblk->real_num_segs; ++segno) {
        opj_tcd_seg_t *seg = &cblk->segs[segno];

        /* BYPASS mode */
        type = ((bpno_plus_one <= ((OPJ_INT32)(cblk->numbps)) - 4) && (passtype < 2) &&
                (cblksty & J2K_CCP_CBLKSTY_LAZY)) ? T1_TYPE_RAW : T1_TYPE_MQ;

        if (type == T1_TYPE_RAW) {
            opj_mqc_raw_init_dec(mqc, cblkdata + cblkdataindex, seg->len,
                                 OPJ_COMMON_CBLK_DATA_EXTRA);
        } else {
            opj_mqc_init_dec(mqc, cblkdata + cblkdataindex, seg->len,
                             OPJ_COMMON_CBLK_DATA_EXTRA);
        }
        cblkdataindex += seg->len;

        for (passno = 0; (passno < seg->real_num_passes) &&
                (bpno_plus_one >= 1); ++passno) {
            switch (passtype) {
            case 0:
                if (type == T1_TYPE_RAW) {
                    opj_t1_dec_sigpass_raw(t1, bpno_plus_one,
                                           cblksty & J2K_CCP_CBLKSTY_VSC);
                } else if (cblksty & J2K_CCP_CBLKSTY_VSC) {
                    opj_t1_dec_sigpass_mqc_vsc(t1, bpno_plus_one);
                } else {
                    opj_t1_dec_sigpass_mqc_novsc(t1, bpno_plus_one);
                }
                break;
            case 1:
                opj_t1_dec_refpass(t1, bpno_plus_one, type == T1_TYPE_RAW,
                                   cblksty & J2K_CCP_CBLKSTY_VSC);
                break;
            case 2:
                opj_t1_dec_clnpass(t1, bpno_plus_one, cblksty);
                break;
            }

            if ((cblksty & J2K_CCP_CBLKSTY_RESET) && type == T1_TYPE_MQ) {
                opj_mqc_reset_dec(mqc);
            }
            if (++passtype == 3) {
                passtype = 0;
                bpno_plus_one--;
            }
        }

        if (check_pterm && type == T1_TYPE_MQ) {
            opj_mqc_dec_unread(mqc);
        }
        opq_mqc_finish_dec(mqc);
    }

    if (check_pterm) {
        if (mqc->bp + 2 < mqc->end) {
            if (p_manager_mutex) {
                opj_mutex_lock(p_manager_mutex);
            }
            opj_event_msg(p_manager, EVT_WARNING,
                          "PTERM check failure: %d remaining bytes in code block (%d used / %d)\n",
                          (int)(mqc->end - mqc->bp) - 2,
                          (int)(mqc->bp - mqc->start),
                          (int)(mqc->end - mqc->start));
            if (p_manager_mutex) {
                opj_mutex_unlock(p_manager_mutex);
            }
        } else if (mqc->end_of_byte_stream_counter > 2) {
            if (p_manager_mutex) {
                opj_mutex_lock(p_manager_mutex);
            }
            opj_event_msg(p_manager, EVT_WARNING,
                          "PTERM check failure: %d synthesized 0xFF markers read\n",
                          mqc->end_of_byte_stream_counter);
            if (p_manager_mutex) {
                opj_mutex_unlock(p_manager_mutex);
            }
        }
    }

    /* Restore original t1->data is needed */
    if (cblk->decoded_data) {
        t1->data = original_t1_data;
    }

    return OPJ_TRUE;
}


typedef struct {
    OPJ_UINT32 compno;
    OPJ_UINT32 resno;
    opj_tcd_cblk_enc_t* cblk;
    opj_tcd_tile_t *tile;
    opj_tcd_band_t* band;
    opj_tcd_tilecomp_t* tilec;
    opj_tccp_t* tccp;
    const OPJ_FLOAT64 * mct_norms;
    OPJ_UINT32 mct_numcomps;
    volatile OPJ_BOOL* pret;
    opj_mutex_t* mutex;
} opj_t1_cblk_encode_processing_job_t;

/** Procedure to deal with a asynchronous code-block encoding job.
 *
 * @param user_data Pointer to a opj_t1_cblk_encode_processing_job_t* structure
 * @param tls       TLS handle.
 */
static void opj_t1_cblk_encode_processor(void* user_data, opj_tls_t* tls)
{
    opj_t1_cblk_encode_processing_job_t* job =
        (opj_t1_cblk_encode_processing_job_t*)user_data;
    opj_tcd_cblk_enc_t* cblk = job->cblk;
    const opj_tcd_band_t* band = job->band;
    const opj_tcd_tilecomp_t* tilec = job->tilec;
    const opj_tccp_t* tccp = job->tccp;
    const OPJ_UINT32 resno = job->resno;
    opj_t1_t* t1;
    const OPJ_UINT32 tile_w = (OPJ_UINT32)(tilec->x1 - tilec->x0);

    OPJ_INT32* OPJ_RESTRICT tiledp;
    OPJ_UINT32 cblk_w;
    OPJ_UINT32 cblk_h;
    OPJ_UINT32 i, j;

    OPJ_INT32 x = cblk->x0 - band->x0;
    OPJ_INT32 y = cblk->y0 - band->y0;

    if (!opj_t1_status_ok(job->pret)) {
        opj_free(job);
        return;
    }

    t1 = (opj_t1_t*) opj_tls_get(tls, OPJ_TLS_KEY_T1);
    if (t1 == NULL) {
        t1 = opj_t1_create(OPJ_TRUE); /* OPJ_TRUE == T1 for encoding */
        opj_tls_set(tls, OPJ_TLS_KEY_T1, t1, opj_t1_destroy_wrapper);
    }

    if (band->bandno & 1) {
        opj_tcd_resolution_t *pres = &tilec->resolutions[resno - 1];
        x += pres->x1 - pres->x0;
    }
    if (band->bandno & 2) {
        opj_tcd_resolution_t *pres = &tilec->resolutions[resno - 1];
        y += pres->y1 - pres->y0;
    }

    if (!opj_t1_allocate_buffers(
                t1,
                (OPJ_UINT32)(cblk->x1 - cblk->x0),
                (OPJ_UINT32)(cblk->y1 - cblk->y0),
                OPJ_TRUE)) {
        opj_t1_status_fail(job->pret);
        opj_free(job);
        return;
    }

    cblk_w = t1->w;
    cblk_h = t1->h;

    tiledp = &tilec->data[(OPJ_SIZE_T)y * tile_w + (OPJ_SIZE_T)x];

    if (tccp->qmfbid == 1) {
        /* Do multiplication on unsigned type, even if the
            * underlying type is signed, to avoid potential
            * int overflow on large value (the output will be
            * incorrect in such situation, but whatever...)
            * This assumes complement-to-2 signed integer
            * representation
            * Fixes https://github.com/uclouvain/openjpeg/issues/1053
            */
        OPJ_UINT32* OPJ_RESTRICT tiledp_u = (OPJ_UINT32*) tiledp;
        OPJ_UINT32* OPJ_RESTRICT t1data = (OPJ_UINT32*) t1->data;
        /* Change from "natural" order to "zigzag" order of T1 passes */
        for (j = 0; j < (cblk_h & ~3U); j += 4) {
#if defined(__AVX512F__)
            const __m512i perm1 = _mm512_setr_epi64(2, 3, 10, 11, 4, 5, 12, 13);
            const __m512i perm2 = _mm512_setr_epi64(6, 7, 14, 15, 0, 0, 0, 0);
            OPJ_UINT32* ptr = tiledp_u;
            for (i = 0; i < cblk_w / 16; ++i) {
                //                      INPUT                                        OUTPUT
                // 00 01 02 03 04 05 06 07 08 09 0A 0B 0C 0D 0E 0F   00 10 20 30 01 11 21 31 02 12 22 32 03 13 23 33
                // 10 11 12 13 14 15 16 17 18 19 1A 1B 1C 1D 1E 1F   04 14 24 34 05 15 25 35 06 16 26 36 07 17 27 37
                // 20 21 22 23 24 25 26 27 28 29 2A 2B 2C 2D 2E 2F   08 18 28 38 09 19 29 39 0A 1A 2A 3A 0B 1B 2B 3B
                // 30 31 32 33 34 35 36 37 38 39 3A 3B 3C 3D 3E 3F   0C 1C 2C 3C 0D 1D 2D 3D 0E 1E 2E 3E 0F 1F 2F 3F
                __m512i in1 = _mm512_slli_epi32(_mm512_loadu_si512((__m512i*)(ptr +
                                                (j + 0) * tile_w)), T1_NMSEDEC_FRACBITS);
                __m512i in2 = _mm512_slli_epi32(_mm512_loadu_si512((__m512i*)(ptr +
                                                (j + 1) * tile_w)), T1_NMSEDEC_FRACBITS);
                __m512i in3 = _mm512_slli_epi32(_mm512_loadu_si512((__m512i*)(ptr +
                                                (j + 2) * tile_w)), T1_NMSEDEC_FRACBITS);
                __m512i in4 = _mm512_slli_epi32(_mm512_loadu_si512((__m512i*)(ptr +
                                                (j + 3) * tile_w)), T1_NMSEDEC_FRACBITS);

                __m512i tmp1 = _mm512_unpacklo_epi32(in1, in2);
                __m512i tmp2 = _mm512_unpacklo_epi32(in3, in4);
                __m512i tmp3 = _mm512_unpackhi_epi32(in1, in2);
                __m512i tmp4 = _mm512_unpackhi_epi32(in3, in4);

                in1 = _mm512_unpacklo_epi64(tmp1, tmp2);
                in2 = _mm512_unpacklo_epi64(tmp3, tmp4);
                in3 = _mm512_unpackhi_epi64(tmp1, tmp2);
                in4 = _mm512_unpackhi_epi64(tmp3, tmp4);

                _mm_storeu_si128((__m128i*)(t1data + 0), _mm512_castsi512_si128(in1));
                _mm_storeu_si128((__m128i*)(t1data + 4), _mm512_castsi512_si128(in3));
                _mm_storeu_si128((__m128i*)(t1data + 8), _mm512_castsi512_si128(in2));
                _mm_storeu_si128((__m128i*)(t1data + 12), _mm512_castsi512_si128(in4));

                tmp1 = _mm512_permutex2var_epi64(in1, perm1, in3);
                tmp2 = _mm512_permutex2var_epi64(in2, perm1, in4);

                _mm256_storeu_si256((__m256i*)(t1data + 16), _mm512_castsi512_si256(tmp1));
                _mm256_storeu_si256((__m256i*)(t1data + 24), _mm512_castsi512_si256(tmp2));
                _mm256_storeu_si256((__m256i*)(t1data + 32), _mm512_extracti64x4_epi64(tmp1,
                                    0x1));
                _mm256_storeu_si256((__m256i*)(t1data + 40), _mm512_extracti64x4_epi64(tmp2,
                                    0x1));
                _mm256_storeu_si256((__m256i*)(t1data + 48),
                                    _mm512_castsi512_si256(_mm512_permutex2var_epi64(in1, perm2, in3)));
                _mm256_storeu_si256((__m256i*)(t1data + 56),
                                    _mm512_castsi512_si256(_mm512_permutex2var_epi64(in2, perm2, in4)));
                t1data += 64;
                ptr += 16;
            }
            for (i = 0; i < cblk_w % 16; ++i) {
                t1data[0] = ptr[(j + 0) * tile_w] << T1_NMSEDEC_FRACBITS;
                t1data[1] = ptr[(j + 1) * tile_w] << T1_NMSEDEC_FRACBITS;
                t1data[2] = ptr[(j + 2) * tile_w] << T1_NMSEDEC_FRACBITS;
                t1data[3] = ptr[(j + 3) * tile_w] << T1_NMSEDEC_FRACBITS;
                t1data += 4;
                ptr += 1;
            }
#elif defined(__AVX2__)
            OPJ_UINT32* ptr = tiledp_u;
            for (i = 0; i < cblk_w / 8; ++i) {
                //          INPUT                  OUTPUT
                // 00 01 02 03 04 05 06 07   00 10 20 30 01 11 21 31
                // 10 11 12 13 14 15 16 17   02 12 22 32 03 13 23 33
                // 20 21 22 23 24 25 26 27   04 14 24 34 05 15 25 35
                // 30 31 32 33 34 35 36 37   06 16 26 36 07 17 27 37
                __m256i in1 = _mm256_slli_epi32(_mm256_loadu_si256((__m256i*)(ptr +
                                                (j + 0) * tile_w)), T1_NMSEDEC_FRACBITS);
                __m256i in2 = _mm256_slli_epi32(_mm256_loadu_si256((__m256i*)(ptr +
                                                (j + 1) * tile_w)), T1_NMSEDEC_FRACBITS);
                __m256i in3 = _mm256_slli_epi32(_mm256_loadu_si256((__m256i*)(ptr +
                                                (j + 2) * tile_w)), T1_NMSEDEC_FRACBITS);
                __m256i in4 = _mm256_slli_epi32(_mm256_loadu_si256((__m256i*)(ptr +
                                                (j + 3) * tile_w)), T1_NMSEDEC_FRACBITS);

                __m256i tmp1 = _mm256_unpacklo_epi32(in1, in2);
                __m256i tmp2 = _mm256_unpacklo_epi32(in3, in4);
                __m256i tmp3 = _mm256_unpackhi_epi32(in1, in2);
                __m256i tmp4 = _mm256_unpackhi_epi32(in3, in4);

                in1 = _mm256_unpacklo_epi64(tmp1, tmp2);
                in2 = _mm256_unpacklo_epi64(tmp3, tmp4);
                in3 = _mm256_unpackhi_epi64(tmp1, tmp2);
                in4 = _mm256_unpackhi_epi64(tmp3, tmp4);

                _mm_storeu_si128((__m128i*)(t1data + 0), _mm256_castsi256_si128(in1));
                _mm_storeu_si128((__m128i*)(t1data + 4), _mm256_castsi256_si128(in3));
                _mm_storeu_si128((__m128i*)(t1data + 8), _mm256_castsi256_si128(in2));
                _mm_storeu_si128((__m128i*)(t1data + 12), _mm256_castsi256_si128(in4));
                _mm256_storeu_si256((__m256i*)(t1data + 16), _mm256_permute2x128_si256(in1, in3,
                                    0x31));
                _mm256_storeu_si256((__m256i*)(t1data + 24), _mm256_permute2x128_si256(in2, in4,
                                    0x31));
                t1data += 32;
                ptr += 8;
            }
            for (i = 0; i < cblk_w % 8; ++i) {
                t1data[0] = ptr[(j + 0) * tile_w] << T1_NMSEDEC_FRACBITS;
                t1data[1] = ptr[(j + 1) * tile_w] << T1_NMSEDEC_FRACBITS;
                t1data[2] = ptr[(j + 2) * tile_w] << T1_NMSEDEC_FRACBITS;
                t1data[3] = ptr[(j + 3) * tile_w] << T1_NMSEDEC_FRACBITS;
                t1data += 4;
                ptr += 1;
            }
#else
            for (i = 0; i < cblk_w; ++i) {
                t1data[0] = tiledp_u[(j + 0) * tile_w + i] << T1_NMSEDEC_FRACBITS;
                t1data[1] = tiledp_u[(j + 1) * tile_w + i] << T1_NMSEDEC_FRACBITS;
                t1data[2] = tiledp_u[(j + 2) * tile_w + i] << T1_NMSEDEC_FRACBITS;
                t1data[3] = tiledp_u[(j + 3) * tile_w + i] << T1_NMSEDEC_FRACBITS;
                t1data += 4;
            }
#endif
        }
        if (j < cblk_h) {
            for (i = 0; i < cblk_w; ++i) {
                OPJ_UINT32 k;
                for (k = j; k < cblk_h; k++) {
                    t1data[0] = tiledp_u[k * tile_w + i] << T1_NMSEDEC_FRACBITS;
                    t1data ++;
                }
            }
        }
    } else {        /* if (tccp->qmfbid == 0) */
        OPJ_FLOAT32* OPJ_RESTRICT tiledp_f = (OPJ_FLOAT32*) tiledp;
        OPJ_INT32* OPJ_RESTRICT t1data = t1->data;
        /* Change from "natural" order to "zigzag" order of T1 passes */
        for (j = 0; j < (cblk_h & ~3U); j += 4) {
            for (i = 0; i < cblk_w; ++i) {
                t1data[0] = (OPJ_INT32)opj_lrintf((tiledp_f[(j + 0) * tile_w + i] /
                                                   band->stepsize) * (1 << T1_NMSEDEC_FRACBITS));
                t1data[1] = (OPJ_INT32)opj_lrintf((tiledp_f[(j + 1) * tile_w + i] /
                                                   band->stepsize) * (1 << T1_NMSEDEC_FRACBITS));
                t1data[2] = (OPJ_INT32)opj_lrintf((tiledp_f[(j + 2) * tile_w + i] /
                                                   band->stepsize) * (1 << T1_NMSEDEC_FRACBITS));
                t1data[3] = (OPJ_INT32)opj_lrintf((tiledp_f[(j + 3) * tile_w + i] /
                                                   band->stepsize) * (1 << T1_NMSEDEC_FRACBITS));
                t1data += 4;
            }
        }
        if (j < cblk_h) {
            for (i = 0; i < cblk_w; ++i) {
                OPJ_UINT32 k;
                for (k = j; k < cblk_h; k++) {
                    t1data[0] = (OPJ_INT32)opj_lrintf((tiledp_f[k * tile_w + i] / band->stepsize)
                                                      * (1 << T1_NMSEDEC_FRACBITS));
                    t1data ++;
                }
            }
        }
    }

    {
        OPJ_FLOAT64 cumwmsedec =
            opj_t1_encode_cblk(
                t1,
                cblk,
                band->bandno,
                job->compno,
                tilec->numresolutions - 1 - resno,
                tccp->qmfbid,
                band->stepsize,
                tccp->cblksty,
                job->tile->numcomps,
                job->mct_norms,
                job->mct_numcomps);
        if (job->mutex) {
            opj_mutex_lock(job->mutex);
        }
        job->tile->distotile += cumwmsedec;
        if (job->mutex) {
            opj_mutex_unlock(job->mutex);
        }
    }

    opj_free(job);
}


OPJ_BOOL opj_t1_encode_cblks(opj_tcd_t* tcd,
                             opj_tcd_tile_t *tile,
                             opj_tcp_t *tcp,
                             const OPJ_FLOAT64 * mct_norms,
                             OPJ_UINT32 mct_numcomps
                            )
{
    volatile OPJ_BOOL ret = OPJ_TRUE;
    opj_thread_pool_t* tp = tcd->thread_pool;
    OPJ_UINT32 compno, resno, bandno, precno, cblkno;
    opj_mutex_t* mutex = opj_mutex_create();

    tile->distotile = 0;

    for (compno = 0; compno < tile->numcomps; ++compno) {
        opj_tcd_tilecomp_t* tilec = &tile->comps[compno];
        opj_tccp_t* tccp = &tcp->tccps[compno];

        for (resno = 0; resno < tilec->numresolutions; ++resno) {
            opj_tcd_resolution_t *res = &tilec->resolutions[resno];

            for (bandno = 0; bandno < res->numbands; ++bandno) {
                opj_tcd_band_t* OPJ_RESTRICT band = &res->bands[bandno];

                /* Skip empty bands */
                if (opj_tcd_is_band_empty(band)) {
                    continue;
                }
                for (precno = 0; precno < res->pw * res->ph; ++precno) {
                    opj_tcd_precinct_t *prc = &band->precincts[precno];

                    for (cblkno = 0; cblkno < prc->cw * prc->ch; ++cblkno) {
                        opj_tcd_cblk_enc_t* cblk = &prc->cblks.enc[cblkno];

                        opj_t1_cblk_encode_processing_job_t* job =
                            (opj_t1_cblk_encode_processing_job_t*) opj_calloc(1,
                                    sizeof(opj_t1_cblk_encode_processing_job_t));
                        if (!job) {
                            opj_t1_status_fail(&ret);
                            goto end;
                        }
                        job->compno = compno;
                        job->tile = tile;
                        job->resno = resno;
                        job->cblk = cblk;
                        job->band = band;
                        job->tilec = tilec;
                        job->tccp = tccp;
                        job->mct_norms = mct_norms;
                        job->mct_numcomps = mct_numcomps;
                        job->pret = &ret;
                        job->mutex = mutex;
                        opj_thread_pool_submit_job(tp, opj_t1_cblk_encode_processor, job);

                    } /* cblkno */
                } /* precno */
            } /* bandno */
        } /* resno  */
    } /* compno  */

end:
    opj_thread_pool_wait_completion(tcd->thread_pool, 0);
    if (mutex) {
        opj_mutex_destroy(mutex);
    }

    return opj_t1_status_ok(&ret);
}

/* Returns whether the pass (bpno, passtype) is terminated */
static int opj_t1_enc_is_term_pass(opj_tcd_cblk_enc_t* cblk,
                                   OPJ_UINT32 cblksty,
                                   OPJ_INT32 bpno,
                                   OPJ_UINT32 passtype)
{
    /* Is it the last cleanup pass ? */
    if (passtype == 2 && bpno == 0) {
        return OPJ_TRUE;
    }

    if (cblksty & J2K_CCP_CBLKSTY_TERMALL) {
        return OPJ_TRUE;
    }

    if ((cblksty & J2K_CCP_CBLKSTY_LAZY)) {
        /* For bypass arithmetic bypass, terminate the 4th cleanup pass */
        if ((bpno == ((OPJ_INT32)cblk->numbps - 4)) && (passtype == 2)) {
            return OPJ_TRUE;
        }
        /* and beyond terminate all the magnitude refinement passes (in raw) */
        /* and cleanup passes (in MQC) */
        if ((bpno < ((OPJ_INT32)(cblk->numbps) - 4)) && (passtype > 0)) {
            return OPJ_TRUE;
        }
    }

    return OPJ_FALSE;
}


static OPJ_FLOAT64 opj_t1_encode_cblk(opj_t1_t *t1,
                                      opj_tcd_cblk_enc_t* cblk,
                                      OPJ_UINT32 orient,
                                      OPJ_UINT32 compno,
                                      OPJ_UINT32 level,
                                      OPJ_UINT32 qmfbid,
                                      OPJ_FLOAT64 stepsize,
                                      OPJ_UINT32 cblksty,
                                      OPJ_UINT32 numcomps,
                                      const OPJ_FLOAT64 * mct_norms,
                                      OPJ_UINT32 mct_numcomps)
{
    OPJ_FLOAT64 cumwmsedec = 0.0;

    opj_mqc_t *mqc = &(t1->mqc);   /* MQC component */

    OPJ_UINT32 passno;
    OPJ_INT32 bpno;
    OPJ_UINT32 passtype;
    OPJ_INT32 nmsedec = 0;
    OPJ_INT32 max;
    OPJ_UINT32 i, j;
    OPJ_BYTE type = T1_TYPE_MQ;
    OPJ_FLOAT64 tempwmsedec;
    OPJ_INT32* datap;

#ifdef EXTRA_DEBUG
    printf("encode_cblk(x=%d,y=%d,x1=%d,y1=%d,orient=%d,compno=%d,level=%d\n",
           cblk->x0, cblk->y0, cblk->x1, cblk->y1, orient, compno, level);
#endif

    mqc->lut_ctxno_zc_orient = lut_ctxno_zc + (orient << 9);

    max = 0;
    datap = t1->data;
    for (j = 0; j < t1->h; ++j) {
        const OPJ_UINT32 w = t1->w;
        for (i = 0; i < w; ++i, ++datap) {
            OPJ_INT32 tmp = *datap;
            if (tmp < 0) {
                OPJ_UINT32 tmp_unsigned;
                if (tmp == INT_MIN) {
                    /* To avoid undefined behaviour when negating INT_MIN */
                    /* but if we go here, it means we have supplied an input */
                    /* with more bit depth than we we can really support. */
                    /* Cf https://github.com/uclouvain/openjpeg/issues/1432 */
                    tmp = INT_MIN + 1;
                }
                max = opj_int_max(max, -tmp);
                tmp_unsigned = opj_to_smr(tmp);
                memcpy(datap, &tmp_unsigned, sizeof(OPJ_INT32));
            } else {
                max = opj_int_max(max, tmp);
            }
        }
    }

    cblk->numbps = max ? (OPJ_UINT32)((opj_int_floorlog2(max) + 1) -
                                      T1_NMSEDEC_FRACBITS) : 0;
    if (cblk->numbps == 0) {
        cblk->totalpasses = 0;
        return cumwmsedec;
    }

    bpno = (OPJ_INT32)(cblk->numbps - 1);
    passtype = 2;

    opj_mqc_resetstates(mqc);
    opj_mqc_setstate(mqc, T1_CTXNO_UNI, 0, 46);
    opj_mqc_setstate(mqc, T1_CTXNO_AGG, 0, 3);
    opj_mqc_setstate(mqc, T1_CTXNO_ZC, 0, 4);
    opj_mqc_init_enc(mqc, cblk->data);

    for (passno = 0; bpno >= 0; ++passno) {
        opj_tcd_pass_t *pass = &cblk->passes[passno];
        type = ((bpno < ((OPJ_INT32)(cblk->numbps) - 4)) && (passtype < 2) &&
                (cblksty & J2K_CCP_CBLKSTY_LAZY)) ? T1_TYPE_RAW : T1_TYPE_MQ;

        /* If the previous pass was terminating, we need to reset the encoder */
        if (passno > 0 && cblk->passes[passno - 1].term) {
            if (type == T1_TYPE_RAW) {
                opj_mqc_bypass_init_enc(mqc);
            } else {
                opj_mqc_restart_init_enc(mqc);
            }
        }

        switch (passtype) {
        case 0:
            opj_t1_enc_sigpass(t1, bpno, &nmsedec, type, cblksty);
            break;
        case 1:
            opj_t1_enc_refpass(t1, bpno, &nmsedec, type);
            break;
        case 2:
            opj_t1_enc_clnpass(t1, bpno, &nmsedec, cblksty);
            /* code switch SEGMARK (i.e. SEGSYM) */
            if (cblksty & J2K_CCP_CBLKSTY_SEGSYM) {
                opj_mqc_segmark_enc(mqc);
            }
            break;
        }

        tempwmsedec = opj_t1_getwmsedec(nmsedec, compno, level, orient, bpno, qmfbid,
                                        stepsize, numcomps, mct_norms, mct_numcomps) ;
        cumwmsedec += tempwmsedec;
        pass->distortiondec = cumwmsedec;

        if (opj_t1_enc_is_term_pass(cblk, cblksty, bpno, passtype)) {
            /* If it is a terminated pass, terminate it */
            if (type == T1_TYPE_RAW) {
                opj_mqc_bypass_flush_enc(mqc, cblksty & J2K_CCP_CBLKSTY_PTERM);
            } else {
                if (cblksty & J2K_CCP_CBLKSTY_PTERM) {
                    opj_mqc_erterm_enc(mqc);
                } else {
                    opj_mqc_flush(mqc);
                }
            }
            pass->term = 1;
            pass->rate = opj_mqc_numbytes(mqc);
        } else {
            /* Non terminated pass */
            OPJ_UINT32 rate_extra_bytes;
            if (type == T1_TYPE_RAW) {
                rate_extra_bytes = opj_mqc_bypass_get_extra_bytes(
                                       mqc, (cblksty & J2K_CCP_CBLKSTY_PTERM));
            } else {
                rate_extra_bytes = 3;
            }
            pass->term = 0;
            pass->rate = opj_mqc_numbytes(mqc) + rate_extra_bytes;
        }

        if (++passtype == 3) {
            passtype = 0;
            bpno--;
        }

        /* Code-switch "RESET" */
        if (cblksty & J2K_CCP_CBLKSTY_RESET) {
            opj_mqc_reset_enc(mqc);
        }
    }

    cblk->totalpasses = passno;

    if (cblk->totalpasses) {
        /* Make sure that pass rates are increasing */
        OPJ_UINT32 last_pass_rate = opj_mqc_numbytes(mqc);
        for (passno = cblk->totalpasses; passno > 0;) {
            opj_tcd_pass_t *pass = &cblk->passes[--passno];
            if (pass->rate > last_pass_rate) {
                pass->rate = last_pass_rate;
            } else {
                last_pass_rate = pass->rate;
            }
        }
    }

    for (passno = 0; passno < cblk->totalpasses; passno++) {
        opj_tcd_pass_t *pass = &cblk->passes[passno];

        /* Prevent generation of FF as last data byte of a pass*/
        /* For terminating passes, the flushing procedure ensured this already */
        assert(pass->rate > 0);
        if (cblk->data[pass->rate - 1] == 0xFF) {
            pass->rate--;
        }
        pass->len = pass->rate - (passno == 0 ? 0 : cblk->passes[passno - 1].rate);
    }

#ifdef EXTRA_DEBUG
    printf(" len=%d\n", (cblk->totalpasses) ? opj_mqc_numbytes(mqc) : 0);

    /* Check that there not 0xff >=0x90 sequences */
    if (cblk->totalpasses) {
        OPJ_UINT32 i;
        OPJ_UINT32 len = opj_mqc_numbytes(mqc);
        for (i = 1; i < len; ++i) {
            if (cblk->data[i - 1] == 0xff && cblk->data[i] >= 0x90) {
                printf("0xff %02x at offset %d\n", cblk->data[i], i - 1);
                abort();
            }
        }
    }
#endif

    return cumwmsedec;
}
