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
 * Copyright (c) 2007, Jonathan Ballard <dzonatas@dzonux.net>
 * Copyright (c) 2007, Callum Lerwick <seg@haxxed.com>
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

#include <assert.h>

#define OPJ_SKIP_POISON
#include "opj_includes.h"
#include "simd_128.h"

#ifdef __wasm_simd128__
#include "wasm-dwt-simd.h"
#define OPJ_DWT_SIMD_F32
#define OPJ_DWT_SIMD_I32
#define HVC_DWT_TRANSPOSE4
#elif defined(OPJ_SIMD_NEON)
#include "neon-dwt-simd.h"
#define OPJ_DWT_SIMD_F32
#define OPJ_DWT_SIMD_I32
#define HVC_DWT_TRANSPOSE4
#else
#ifdef __SSE__
#include <xmmintrin.h>
#endif
#ifdef __SSE2__
#include <emmintrin.h>
#endif
#ifdef __SSSE3__
#include <tmmintrin.h>
#endif
#if (defined(__AVX2__) || defined(__AVX512F__))
#include <immintrin.h>
#endif

#ifdef __SSE__
#define OPJ_DWT_SIMD_F32
#define HVC_DWT_TRANSPOSE4
#endif
#ifdef __SSE2__
#define OPJ_DWT_SIMD_I32
#endif
#endif

#if defined(OPJ_DWT_SIMD_I32) && !defined(OPJ_SIMD_128)
#error "OPJ_DWT_SIMD_I32 requires OPJ_SIMD_128 from simd_128.h"
#endif

#if defined(__GNUC__)
#pragma GCC poison malloc calloc realloc free
#endif

/** @defgroup DWT DWT - Implementation of a discrete wavelet transform */
/*@{*/

#define OPJ_WS(i) v->mem[(i)*2]
#define OPJ_WD(i) v->mem[(1+(i)*2)]

#if defined(__AVX512F__)
/** Number of int32 values in a AVX512 register */
#define VREG_INT_COUNT       16
#elif defined(__AVX2__)
/** Number of int32 values in a AVX2 register */
#define VREG_INT_COUNT       8
#else
/** Number of int32 values in a SSE2 register */
#define VREG_INT_COUNT       4
#endif

/** Number of columns that we can process in parallel in the vertical pass */
#define PARALLEL_COLS_53     (2*VREG_INT_COUNT)

/** @name Local data structures */
/*@{*/

typedef struct dwt_local {
    OPJ_INT32* mem;
    OPJ_INT32 dn;   /* number of elements in high pass band */
    OPJ_INT32 sn;   /* number of elements in low pass band */
    OPJ_INT32 cas;  /* 0 = start on even coord, 1 = start on odd coord */
} opj_dwt_t;

#define NB_ELTS_V8  8

typedef union {
    OPJ_FLOAT32 f[NB_ELTS_V8];
} opj_v8_t;

typedef struct v8dwt_local {
    opj_v8_t*   wavelet ;
    OPJ_INT32       dn ;  /* number of elements in high pass band */
    OPJ_INT32       sn ;  /* number of elements in low pass band */
    OPJ_INT32       cas ; /* 0 = start on even coord, 1 = start on odd coord */
    OPJ_UINT32      win_l_x0; /* start coord in low pass band */
    OPJ_UINT32      win_l_x1; /* end coord in low pass band */
    OPJ_UINT32      win_h_x0; /* start coord in high pass band */
    OPJ_UINT32      win_h_x1; /* end coord in high pass band */
} opj_v8dwt_t ;

/* From table F.4 from the standard */
static const OPJ_FLOAT32 opj_dwt_alpha =  -1.586134342f;
static const OPJ_FLOAT32 opj_dwt_beta  =  -0.052980118f;
static const OPJ_FLOAT32 opj_dwt_gamma = 0.882911075f;
static const OPJ_FLOAT32 opj_dwt_delta = 0.443506852f;

static const OPJ_FLOAT32 opj_K      = 1.230174105f;
static const OPJ_FLOAT32 opj_invK   = (OPJ_FLOAT32)(1.0 / 1.230174105);

/*@}*/

/** @name Local static functions */
/*@{*/

/**
Forward lazy transform (horizontal)
*/
static void opj_dwt_deinterleave_h(const OPJ_INT32 * OPJ_RESTRICT a,
                                   OPJ_INT32 * OPJ_RESTRICT b,
                                   OPJ_INT32 dn,
                                   OPJ_INT32 sn, OPJ_INT32 cas);

/**
Forward 9-7 wavelet transform in 1-D
*/
static void opj_dwt_encode_1_real(void *a, OPJ_INT32 dn, OPJ_INT32 sn,
                                  OPJ_INT32 cas);
/**
Explicit calculation of the Quantization Stepsizes
*/
static void opj_dwt_encode_stepsize(OPJ_INT32 stepsize, OPJ_INT32 numbps,
                                    opj_stepsize_t *bandno_stepsize);
static INLINE int opj_dwt_num_threads(opj_thread_pool_t *tp)
{
    /* The waiting caller runs a job too when a core is free for it. */
    const int num_workers = tp ? opj_thread_pool_get_thread_count(tp) : 0;
    return num_workers > 1 && opj_get_num_cpus() > num_workers ?
           num_workers + 1 : num_workers;
}

/**
Inverse wavelet transform in 2-D.
*/
static OPJ_BOOL opj_dwt_decode_tile(opj_thread_pool_t* tp,
                                    opj_tcd_tilecomp_t* tilec, OPJ_UINT32 i,
                                    const opj_dwt_gray8_t* gray8_out,
                                    OPJ_BOOL* gray8_done);

static OPJ_BOOL opj_dwt_decode_partial_tile(
    opj_tcd_tilecomp_t* tilec,
    OPJ_UINT32 numres);

/* Forward transform, for the vertical pass, processing cols columns */
/* where cols <= NB_ELTS_V8 */
/* Where void* is a OPJ_INT32* for 5x3 and OPJ_FLOAT32* for 9x7 */
typedef void (*opj_encode_and_deinterleave_v_fnptr_type)(
    void *array,
    void *tmp,
    OPJ_UINT32 height,
    OPJ_BOOL even,
    OPJ_UINT32 stride_width,
    OPJ_UINT32 cols);

/* Where void* is a OPJ_INT32* for 5x3 and OPJ_FLOAT32* for 9x7 */
typedef void (*opj_encode_and_deinterleave_h_one_row_fnptr_type)(
    void *row,
    void *tmp,
    OPJ_UINT32 width,
    OPJ_BOOL even);

static OPJ_BOOL opj_dwt_encode_procedure(opj_thread_pool_t* tp,
        opj_tcd_tilecomp_t * tilec,
        opj_encode_and_deinterleave_v_fnptr_type p_encode_and_deinterleave_v,
        opj_encode_and_deinterleave_h_one_row_fnptr_type
        p_encode_and_deinterleave_h_one_row);

static OPJ_UINT32 opj_dwt_max_resolution(opj_tcd_resolution_t* OPJ_RESTRICT r,
        OPJ_UINT32 i);

/* <summary>                             */
/* Inverse 9-7 wavelet transform in 1-D. */
/* </summary>                            */

/*@}*/

/*@}*/

#define OPJ_S(i) a[(i)*2]
#define OPJ_D(i) a[(1+(i)*2)]
#define OPJ_S_(i) ((i)<0?OPJ_S(0):((i)>=sn?OPJ_S(sn-1):OPJ_S(i)))
#define OPJ_D_(i) ((i)<0?OPJ_D(0):((i)>=dn?OPJ_D(dn-1):OPJ_D(i)))
/* new */
#define OPJ_SS_(i) ((i)<0?OPJ_S(0):((i)>=dn?OPJ_S(dn-1):OPJ_S(i)))
#define OPJ_DD_(i) ((i)<0?OPJ_D(0):((i)>=sn?OPJ_D(sn-1):OPJ_D(i)))

/* <summary>                                                              */
/* This table contains the norms of the 5-3 wavelets for different bands. */
/* </summary>                                                             */
/* FIXME! the array should really be extended up to 33 resolution levels */
/* See https://github.com/uclouvain/openjpeg/issues/493 */
static const OPJ_FLOAT64 opj_dwt_norms[4][10] = {
    {1.000, 1.500, 2.750, 5.375, 10.68, 21.34, 42.67, 85.33, 170.7, 341.3},
    {1.038, 1.592, 2.919, 5.703, 11.33, 22.64, 45.25, 90.48, 180.9},
    {1.038, 1.592, 2.919, 5.703, 11.33, 22.64, 45.25, 90.48, 180.9},
    {.7186, .9218, 1.586, 3.043, 6.019, 12.01, 24.00, 47.97, 95.93}
};

/* <summary>                                                              */
/* This table contains the norms of the 9-7 wavelets for different bands. */
/* </summary>                                                             */
/* FIXME! the array should really be extended up to 33 resolution levels */
/* See https://github.com/uclouvain/openjpeg/issues/493 */
static const OPJ_FLOAT64 opj_dwt_norms_real[4][10] = {
    {1.000, 1.965, 4.177, 8.403, 16.90, 33.84, 67.69, 135.3, 270.6, 540.9},
    {2.022, 3.989, 8.355, 17.04, 34.27, 68.63, 137.3, 274.6, 549.0},
    {2.022, 3.989, 8.355, 17.04, 34.27, 68.63, 137.3, 274.6, 549.0},
    {2.080, 3.865, 8.307, 17.18, 34.71, 69.59, 139.3, 278.6, 557.2}
};

/*
==========================================================
   local functions
==========================================================
*/

/* <summary>                             */
/* Forward lazy transform (horizontal).  */
/* </summary>                            */
static void opj_dwt_deinterleave_h(const OPJ_INT32 * OPJ_RESTRICT a,
                                   OPJ_INT32 * OPJ_RESTRICT b,
                                   OPJ_INT32 dn,
                                   OPJ_INT32 sn, OPJ_INT32 cas)
{
    OPJ_INT32 i;
    OPJ_INT32 * OPJ_RESTRICT l_dest = b;
    const OPJ_INT32 * OPJ_RESTRICT l_src = a + cas;

    for (i = 0; i < sn; ++i) {
        *l_dest++ = *l_src;
        l_src += 2;
    }

    l_dest = b + sn;
    l_src = a + 1 - cas;

    for (i = 0; i < dn; ++i)  {
        *l_dest++ = *l_src;
        l_src += 2;
    }
}

#ifdef STANDARD_SLOW_VERSION
/* <summary>                             */
/* Inverse lazy transform (horizontal).  */
/* </summary>                            */
static void opj_dwt_interleave_h(const opj_dwt_t* h, OPJ_INT32 *a)
{
    const OPJ_INT32 *ai = a;
    OPJ_INT32 *bi = h->mem + h->cas;
    OPJ_INT32  i    = h->sn;
    while (i--) {
        *bi = *(ai++);
        bi += 2;
    }
    ai  = a + h->sn;
    bi  = h->mem + 1 - h->cas;
    i   = h->dn ;
    while (i--) {
        *bi = *(ai++);
        bi += 2;
    }
}

/* <summary>                             */
/* Inverse lazy transform (vertical).    */
/* </summary>                            */
static void opj_dwt_interleave_v(const opj_dwt_t* v, OPJ_INT32 *a, OPJ_INT32 x)
{
    const OPJ_INT32 *ai = a;
    OPJ_INT32 *bi = v->mem + v->cas;
    OPJ_INT32  i = v->sn;
    while (i--) {
        *bi = *ai;
        bi += 2;
        ai += x;
    }
    ai = a + (v->sn * (OPJ_SIZE_T)x);
    bi = v->mem + 1 - v->cas;
    i = v->dn ;
    while (i--) {
        *bi = *ai;
        bi += 2;
        ai += x;
    }
}

#endif /* STANDARD_SLOW_VERSION */

#ifdef STANDARD_SLOW_VERSION
/* <summary>                            */
/* Inverse 5-3 wavelet transform in 1-D. */
/* </summary>                           */
static void opj_dwt_decode_1_(OPJ_INT32 *a, OPJ_INT32 dn, OPJ_INT32 sn,
                              OPJ_INT32 cas)
{
    OPJ_INT32 i;

    if (!cas) {
        if ((dn > 0) || (sn > 1)) { /* NEW :  CASE ONE ELEMENT */
            for (i = 0; i < sn; i++) {
                OPJ_S(i) -= (OPJ_D_(i - 1) + OPJ_D_(i) + 2) >> 2;
            }
            for (i = 0; i < dn; i++) {
                OPJ_D(i) += (OPJ_S_(i) + OPJ_S_(i + 1)) >> 1;
            }
        }
    } else {
        if (!sn  && dn == 1) {        /* NEW :  CASE ONE ELEMENT */
            OPJ_S(0) /= 2;
        } else {
            for (i = 0; i < sn; i++) {
                OPJ_D(i) -= (OPJ_SS_(i) + OPJ_SS_(i + 1) + 2) >> 2;
            }
            for (i = 0; i < dn; i++) {
                OPJ_S(i) += (OPJ_DD_(i) + OPJ_DD_(i - 1)) >> 1;
            }
        }
    }
}

static void opj_dwt_decode_1(const opj_dwt_t *v)
{
    opj_dwt_decode_1_(v->mem, v->dn, v->sn, v->cas);
}

#endif /* STANDARD_SLOW_VERSION */

#if defined(__AVX512F__)
static int32_t loop_short_sse(int32_t len, const int32_t** lf_ptr,
                              const int32_t** hf_ptr, int32_t** out_ptr,
                              int32_t* prev_even)
{
    int32_t next_even;
    __m128i odd, even_m1, unpack1, unpack2;
    const int32_t batch = (len - 2) / 8;
    const __m128i two = _mm_set1_epi32(2);

    for (int32_t i = 0; i < batch; i++) {
        const __m128i lf_ = _mm_loadu_si128((__m128i*)(*lf_ptr + 1));
        const __m128i hf1_ = _mm_loadu_si128((__m128i*)(*hf_ptr));
        const __m128i hf2_ = _mm_loadu_si128((__m128i*)(*hf_ptr + 1));

        __m128i even = _mm_add_epi32(hf1_, hf2_);
        even = _mm_add_epi32(even, two);
        even = _mm_srai_epi32(even, 2);
        even = _mm_sub_epi32(lf_, even);

        next_even = _mm_extract_epi32(even, 3);
        even_m1 = _mm_bslli_si128(even, 4);
        even_m1 = _mm_insert_epi32(even_m1, *prev_even, 0);

        //out[0] + out[2]
        odd = _mm_add_epi32(even_m1, even);
        odd = _mm_srai_epi32(odd, 1);
        odd = _mm_add_epi32(odd, hf1_);

        unpack1 = _mm_unpacklo_epi32(even_m1, odd);
        unpack2 = _mm_unpackhi_epi32(even_m1, odd);

        _mm_storeu_si128((__m128i*)(*out_ptr + 0), unpack1);
        _mm_storeu_si128((__m128i*)(*out_ptr + 4), unpack2);

        *prev_even = next_even;

        *out_ptr += 8;
        *lf_ptr += 4;
        *hf_ptr += 4;
    }
    return batch;
}
#endif

#if !defined(STANDARD_SLOW_VERSION)
static void opj_idwt53_h_cas0_to(OPJ_INT32* OPJ_RESTRICT out,
                                 const OPJ_INT32* OPJ_RESTRICT in_even,
                                 const OPJ_INT32* OPJ_RESTRICT in_odd,
                                 const OPJ_INT32 len)
{
    OPJ_INT32 i, j;

#ifdef TWO_PASS_VERSION
    /* For documentation purpose: performs lifting in two iterations, */
    /* but without explicit interleaving */

    assert(len > 1);

    /* Even */
    out[0] = in_even[0] - ((in_odd[0] + 1) >> 1);
    for (i = 2, j = 0; i <= len - 2; i += 2, j++) {
        out[i] = in_even[j + 1] - ((in_odd[j] + in_odd[j + 1] + 2) >> 2);
    }
    if (len & 1) { /* if len is odd */
        out[len - 1] = in_even[(len - 1) / 2] - ((in_odd[(len - 2) / 2] + 1) >> 1);
    }

    /* Odd */
    for (i = 1, j = 0; i < len - 1; i += 2, j++) {
        out[i] = in_odd[j] + ((out[i - 1] + out[i + 1]) >> 1);
    }
    if (!(len & 1)) { /* if len is even */
        out[len - 1] = in_odd[(len - 1) / 2] + out[len - 2];
    }
#else
#if defined(__AVX512F__)
    OPJ_INT32* out_ptr = out;
    int32_t prev_even = in_even[0] - ((in_odd[0] + 1) >> 1);

    const __m512i permutevar_mask = _mm512_setr_epi32(
                                        0x10, 0x00, 0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x08, 0x09, 0x0a, 0x0b,
                                        0x0c, 0x0d, 0x0e);
    const __m512i store1_perm = _mm512_setr_epi64(0x00, 0x01, 0x08, 0x09, 0x02,
                                0x03, 0x0a, 0x0b);
    const __m512i store2_perm = _mm512_setr_epi64(0x04, 0x05, 0x0c, 0x0d, 0x06,
                                0x07, 0x0e, 0x0f);

    const __m512i two = _mm512_set1_epi32(2);

    int32_t simd_batch_512 = (len - 2) / 32;
    int32_t leftover;

    for (i = 0; i < simd_batch_512; i++) {
        const __m512i lf_avx2 = _mm512_loadu_si512((__m512i*)(in_even + 1));
        const __m512i hf1_avx2 = _mm512_loadu_si512((__m512i*)(in_odd));
        const __m512i hf2_avx2 = _mm512_loadu_si512((__m512i*)(in_odd + 1));
        int32_t next_even;
        __m512i duplicate, even_m1, odd, unpack1, unpack2, store1, store2;

        __m512i even = _mm512_add_epi32(hf1_avx2, hf2_avx2);
        even = _mm512_add_epi32(even, two);
        even = _mm512_srai_epi32(even, 2);
        even = _mm512_sub_epi32(lf_avx2, even);

        next_even = _mm_extract_epi32(_mm512_extracti32x4_epi32(even, 3), 3);

        duplicate = _mm512_set1_epi32(prev_even);
        even_m1 = _mm512_permutex2var_epi32(even, permutevar_mask, duplicate);

        //out[0] + out[2]
        odd = _mm512_add_epi32(even_m1, even);
        odd = _mm512_srai_epi32(odd, 1);
        odd = _mm512_add_epi32(odd, hf1_avx2);

        unpack1 = _mm512_unpacklo_epi32(even_m1, odd);
        unpack2 = _mm512_unpackhi_epi32(even_m1, odd);

        store1 = _mm512_permutex2var_epi64(unpack1, store1_perm, unpack2);
        store2 = _mm512_permutex2var_epi64(unpack1, store2_perm, unpack2);

        _mm512_storeu_si512(out_ptr, store1);
        _mm512_storeu_si512(out_ptr + 16, store2);

        prev_even = next_even;

        out_ptr += 32;
        in_even += 16;
        in_odd += 16;
    }

    leftover = len - simd_batch_512 * 32;
    if (leftover > 8) {
        const int32_t* even_ptr = in_even;
        const int32_t* odd_ptr = in_odd;
        leftover -= 8 * loop_short_sse(leftover, &even_ptr, &odd_ptr, &out_ptr,
                                       &prev_even);
        in_even = even_ptr;
        in_odd = odd_ptr;
    }
    out_ptr[0] = prev_even;

    for (j = 1; j < (leftover - 2); j += 2) {
        out_ptr[2] = in_even[1] - ((in_odd[0] + (in_odd[1]) + 2) >> 2);
        out_ptr[1] = in_odd[0] + ((out_ptr[0] + out_ptr[2]) >> 1);
        in_even++;
        in_odd++;
        out_ptr += 2;
    }

    if (len & 1) {
        out_ptr[2] = in_even[1] - ((in_odd[0] + 1) >> 1);
        out_ptr[1] = in_odd[0] + ((out_ptr[0] + out_ptr[2]) >> 1);
    } else { //!(len & 1)
        out_ptr[1] = in_odd[0] + out_ptr[0];
    }
#elif  defined(__AVX2__)
    OPJ_INT32* out_ptr = out;
    int32_t prev_even = in_even[0] - ((in_odd[0] + 1) >> 1);

    const __m256i reg_permutevar_mask_move_right = _mm256_setr_epi32(0x00, 0x00,
            0x01, 0x02, 0x03, 0x04, 0x05, 0x06);
    const __m256i two = _mm256_set1_epi32(2);

    int32_t simd_batch = (len - 2) / 16;
    int32_t next_even;
    __m256i even_m1, odd, unpack1_avx2, unpack2_avx2;

    for (i = 0; i < simd_batch; i++) {
        const __m256i lf_avx2 = _mm256_loadu_si256((__m256i*)(in_even + 1));
        const __m256i hf1_avx2 = _mm256_loadu_si256((__m256i*)(in_odd));
        const __m256i hf2_avx2 = _mm256_loadu_si256((__m256i*)(in_odd + 1));

        __m256i even = _mm256_add_epi32(hf1_avx2, hf2_avx2);
        even = _mm256_add_epi32(even, two);
        even = _mm256_srai_epi32(even, 2);
        even = _mm256_sub_epi32(lf_avx2, even);

        next_even = _mm_extract_epi32(_mm256_extracti128_si256(even, 1), 3);
        even_m1 = _mm256_permutevar8x32_epi32(even, reg_permutevar_mask_move_right);
        even_m1 = _mm256_blend_epi32(even_m1, _mm256_set1_epi32(prev_even), (1 << 0));

        //out[0] + out[2]
        odd = _mm256_add_epi32(even_m1, even);
        odd = _mm256_srai_epi32(odd, 1);
        odd = _mm256_add_epi32(odd, hf1_avx2);

        unpack1_avx2 = _mm256_unpacklo_epi32(even_m1, odd);
        unpack2_avx2 = _mm256_unpackhi_epi32(even_m1, odd);

        _mm_storeu_si128((__m128i*)(out_ptr + 0), _mm256_castsi256_si128(unpack1_avx2));
        _mm_storeu_si128((__m128i*)(out_ptr + 4), _mm256_castsi256_si128(unpack2_avx2));
        _mm_storeu_si128((__m128i*)(out_ptr + 8), _mm256_extracti128_si256(unpack1_avx2,
                         0x1));
        _mm_storeu_si128((__m128i*)(out_ptr + 12),
                         _mm256_extracti128_si256(unpack2_avx2, 0x1));

        prev_even = next_even;

        out_ptr += 16;
        in_even += 8;
        in_odd += 8;
    }
    out_ptr[0] = prev_even;
    for (j = simd_batch * 16 + 1; j < (len - 2); j += 2) {
        out_ptr[2] = in_even[1] - ((in_odd[0] + in_odd[1] + 2) >> 2);
        out_ptr[1] = in_odd[0] + ((out_ptr[0] + out_ptr[2]) >> 1);
        in_even++;
        in_odd++;
        out_ptr += 2;
    }

    if (len & 1) {
        out_ptr[2] = in_even[1] - ((in_odd[0] + 1) >> 1);
        out_ptr[1] = in_odd[0] + ((out_ptr[0] + out_ptr[2]) >> 1);
    } else { //!(len & 1)
        out_ptr[1] = in_odd[0] + out_ptr[0];
    }
#elif defined(OPJ_DWT_SIMD_I32)
    OPJ_INT32* out_ptr = out;
    OPJ_INT32 prev_even = opj_int_sub_no_overflow(in_even[0],
                          opj_int_add_no_overflow(in_odd[0], 1) >> 1);
    const OPJ_INT32 simd_batch = (len - 2) / 8;

    assert(len > 1);

    if (simd_batch > 0) {
        const __m128i two = _mm_set1_epi32(2);
        __m128i prev_v = _mm_set1_epi32(prev_even);
        for (i = 0; i < simd_batch; ++i) {
            const __m128i lf = _mm_loadu_si128((const __m128i*)(in_even + 1));
            const __m128i hf0 = _mm_loadu_si128((const __m128i*)in_odd);
            const __m128i hf1 = _mm_loadu_si128((const __m128i*)(in_odd + 1));
            const __m128i even = _mm_sub_epi32(lf,
                                 _mm_srai_epi32(_mm_add_epi32(_mm_add_epi32(hf0, hf1), two), 2));
#if defined(OPJ_SIMD_NEON)
            const __m128i even_m1 = vextq_s32(prev_v, even, 3);
#elif defined(__wasm_simd128__)
            const __m128i even_m1 = wasm_i32x4_shuffle(prev_v, even, 3, 4, 5, 6);
#else
            const __m128i even_m1 = _mm_or_si128(_mm_slli_si128(even, 4),
                                                 _mm_srli_si128(prev_v, 12));
#endif
            const __m128i odd = _mm_add_epi32(hf0,
                                _mm_srai_epi32(_mm_add_epi32(even_m1, even), 1));
#if defined(OPJ_SIMD_NEON)
            int32x4x2_t pair = {{ even_m1, odd }};
            vst2q_s32(out_ptr, pair);
#else
            _mm_storeu_si128((__m128i*)(out_ptr + 0), _mm_unpacklo_epi32(even_m1, odd));
            _mm_storeu_si128((__m128i*)(out_ptr + 4), _mm_unpackhi_epi32(even_m1, odd));
#endif
            prev_v = even;
            out_ptr += 8;
            in_even += 4;
            in_odd += 4;
        }
#if defined(OPJ_SIMD_NEON)
        prev_even = vgetq_lane_s32(prev_v, 3);
#elif defined(__wasm_simd128__)
        prev_even = wasm_i32x4_extract_lane(prev_v, 3);
#else
        prev_even = _mm_cvtsi128_si32(_mm_srli_si128(prev_v, 12));
#endif
    }

    out_ptr[0] = prev_even;
    for (j = simd_batch * 8 + 1; j < (len - 2); j += 2) {
        out_ptr[2] = opj_int_sub_no_overflow(in_even[1],
                     opj_int_add_no_overflow(opj_int_add_no_overflow(in_odd[0], in_odd[1]), 2) >> 2);
        out_ptr[1] = opj_int_add_no_overflow(in_odd[0],
                     opj_int_add_no_overflow(out_ptr[0], out_ptr[2]) >> 1);
        in_even++;
        in_odd++;
        out_ptr += 2;
    }

    if (len & 1) {
        out_ptr[2] = opj_int_sub_no_overflow(in_even[1],
                     opj_int_add_no_overflow(in_odd[0], 1) >> 1);
        out_ptr[1] = opj_int_add_no_overflow(in_odd[0],
                     opj_int_add_no_overflow(out_ptr[0], out_ptr[2]) >> 1);
    } else {
        out_ptr[1] = opj_int_add_no_overflow(in_odd[0], out_ptr[0]);
    }
#else
    OPJ_INT32 d1c, d1n, s1n, s0c, s0n;

    assert(len > 1);

    /* Improved version of the TWO_PASS_VERSION: */
    /* Performs lifting in one single iteration. Saves memory */
    /* accesses and explicit interleaving. */
    s1n = in_even[0];
    d1n = in_odd[0];
    s0n = opj_int_sub_no_overflow(s1n, opj_int_add_no_overflow(d1n, 1) >> 1);

    for (i = 0, j = 1; i < (len - 3); i += 2, j++) {
        d1c = d1n;
        s0c = s0n;

        s1n = in_even[j];
        d1n = in_odd[j];

        s0n = opj_int_sub_no_overflow(s1n,
              opj_int_add_no_overflow(opj_int_add_no_overflow(d1c, d1n), 2) >> 2);

        out[i  ] = s0c;
        out[i + 1] = opj_int_add_no_overflow(d1c, opj_int_add_no_overflow(s0c,
                                             s0n) >> 1);
    }

    out[i] = s0n;

    if (len & 1) {
        out[len - 1] = opj_int_sub_no_overflow(in_even[(len - 1) / 2],
                       opj_int_add_no_overflow(d1n, 1) >> 1);
        out[len - 2] = opj_int_add_no_overflow(d1n,
                       opj_int_add_no_overflow(s0n, out[len - 1]) >> 1);
    } else {
        out[len - 1] = opj_int_add_no_overflow(d1n, s0n);
    }
#endif /*(__AVX512F__ || __AVX2__ || OPJ_DWT_SIMD_I32)*/
#endif /*TWO_PASS_VERSION*/
}

static void  opj_idwt53_h_cas0(OPJ_INT32* tmp,
                               const OPJ_INT32 sn,
                               const OPJ_INT32 len,
                               OPJ_INT32* tiledp)
{
    opj_idwt53_h_cas0_to(tmp, &tiledp[0], &tiledp[sn], len);
    memcpy(tiledp, tmp, (OPJ_SIZE_T)len * sizeof(OPJ_INT32));
}

static void  opj_idwt53_h_cas1(OPJ_INT32* tmp,
                               const OPJ_INT32 sn,
                               const OPJ_INT32 len,
                               OPJ_INT32* tiledp)
{
    OPJ_INT32 i, j;
    const OPJ_INT32* in_even = &tiledp[sn];
    const OPJ_INT32* in_odd = &tiledp[0];

#ifdef TWO_PASS_VERSION
    /* For documentation purpose: performs lifting in two iterations, */
    /* but without explicit interleaving */

    assert(len > 2);

    /* Odd */
    for (i = 1, j = 0; i < len - 1; i += 2, j++) {
        tmp[i] = in_odd[j] - ((in_even[j] + in_even[j + 1] + 2) >> 2);
    }
    if (!(len & 1)) {
        tmp[len - 1] = in_odd[len / 2 - 1] - ((in_even[len / 2 - 1] + 1) >> 1);
    }

    /* Even */
    tmp[0] = in_even[0] + tmp[1];
    for (i = 2, j = 1; i < len - 1; i += 2, j++) {
        tmp[i] = in_even[j] + ((tmp[i + 1] + tmp[i - 1]) >> 1);
    }
    if (len & 1) {
        tmp[len - 1] = in_even[len / 2] + tmp[len - 2];
    }
#else
    OPJ_INT32 s1, s2, dc, dn;

    assert(len > 2);

    /* Improved version of the TWO_PASS_VERSION: */
    /* Performs lifting in one single iteration. Saves memory */
    /* accesses and explicit interleaving. */

    s1 = in_even[1];
    dc = in_odd[0] - ((in_even[0] + s1 + 2) >> 2);
    tmp[0] = in_even[0] + dc;

    for (i = 1, j = 1; i < (len - 2 - !(len & 1)); i += 2, j++) {

        s2 = in_even[j + 1];

        dn = in_odd[j] - ((s1 + s2 + 2) >> 2);
        tmp[i  ] = dc;
        tmp[i + 1] = opj_int_add_no_overflow(s1, opj_int_add_no_overflow(dn, dc) >> 1);

        dc = dn;
        s1 = s2;
    }

    tmp[i] = dc;

    if (!(len & 1)) {
        dn = in_odd[len / 2 - 1] - ((s1 + 1) >> 1);
        tmp[len - 2] = s1 + ((dn + dc) >> 1);
        tmp[len - 1] = dn;
    } else {
        tmp[len - 1] = s1 + dc;
    }
#endif
    memcpy(tiledp, tmp, (OPJ_UINT32)len * sizeof(OPJ_INT32));
}


#endif /* !defined(STANDARD_SLOW_VERSION) */

/* <summary>                            */
/* Inverse 5-3 wavelet transform in 1-D for one row. */
/* </summary>                           */
/* Performs interleave, inverse wavelet transform and copy back to buffer */
static void opj_idwt53_h(const opj_dwt_t *dwt,
                         OPJ_INT32* tiledp)
{
#ifdef STANDARD_SLOW_VERSION
    /* For documentation purpose */
    opj_dwt_interleave_h(dwt, tiledp);
    opj_dwt_decode_1(dwt);
    memcpy(tiledp, dwt->mem, (OPJ_UINT32)(dwt->sn + dwt->dn) * sizeof(OPJ_INT32));
#else
    const OPJ_INT32 sn = dwt->sn;
    const OPJ_INT32 len = sn + dwt->dn;
    if (dwt->cas == 0) { /* Left-most sample is on even coordinate */
        if (len > 1) {
            opj_idwt53_h_cas0(dwt->mem, sn, len, tiledp);
        } else {
            /* Unmodified value */
        }
    } else { /* Left-most sample is on odd coordinate */
        if (len == 1) {
            tiledp[0] /= 2;
        } else if (len == 2) {
            OPJ_INT32* out = dwt->mem;
            const OPJ_INT32* in_even = &tiledp[sn];
            const OPJ_INT32* in_odd = &tiledp[0];
            out[1] = in_odd[0] - ((in_even[0] + 1) >> 1);
            out[0] = in_even[0] + out[1];
            memcpy(tiledp, dwt->mem, (OPJ_UINT32)len * sizeof(OPJ_INT32));
        } else if (len > 2) {
            opj_idwt53_h_cas1(dwt->mem, sn, len, tiledp);
        }
    }
#endif
}

#if (defined(OPJ_DWT_SIMD_I32) || defined(__AVX2__) || defined(__AVX512F__)) && !defined(STANDARD_SLOW_VERSION)

/* Conveniency macros to improve the readability of the formulas */
#if defined(__AVX512F__)
#define VREG        __m512i
#define LOAD_CST(x) _mm512_set1_epi32(x)
#define LOAD(x)     _mm512_loadu_si512((const VREG*)(x))
#define LOADU(x)    _mm512_loadu_si512((const VREG*)(x))
#define STORE(x,y)  _mm512_storeu_si512((VREG*)(x),(y))
#define STOREU(x,y) _mm512_storeu_si512((VREG*)(x),(y))
#define ADD(x,y)    _mm512_add_epi32((x),(y))
#define SUB(x,y)    _mm512_sub_epi32((x),(y))
#define AND(x,y)    _mm512_and_si512((x),(y))
#define SAR(x,y)    _mm512_srai_epi32((x),(y))
#elif defined(__AVX2__)
#define VREG        __m256i
#define LOAD_CST(x) _mm256_set1_epi32(x)
#define LOAD(x)     _mm256_load_si256((const VREG*)(x))
#define LOADU(x)    _mm256_loadu_si256((const VREG*)(x))
#define STORE(x,y)  _mm256_store_si256((VREG*)(x),(y))
#define STOREU(x,y) _mm256_storeu_si256((VREG*)(x),(y))
#define ADD(x,y)    _mm256_add_epi32((x),(y))
#define SUB(x,y)    _mm256_sub_epi32((x),(y))
#define AND(x,y)    _mm256_and_si256((x),(y))
#define SAR(x,y)    _mm256_srai_epi32((x),(y))
#else
#define VREG        __m128i
#define LOAD_CST(x) _mm_set1_epi32(x)
#define LOAD(x)     _mm_load_si128((const VREG*)(x))
#define LOADU(x)    _mm_loadu_si128((const VREG*)(x))
#define STORE(x,y)  _mm_store_si128((VREG*)(x),(y))
#define STOREU(x,y) _mm_storeu_si128((VREG*)(x),(y))
#define ADD(x,y)    _mm_add_epi32((x),(y))
#define SUB(x,y)    _mm_sub_epi32((x),(y))
#define AND(x,y)    _mm_and_si128((x),(y))
#define SAR(x,y)    _mm_srai_epi32((x),(y))
#endif
#define ADD3(x,y,z) ADD(ADD(x,y),z)
/* Exact floor((x + 1) / 2) for all int32 without 2*x+2 overflow. */
#define HALF_ROUND_UP(x, one) ADD(SAR((x), 1), AND((x), (one)))

static
void opj_idwt53_v_final_memcpy(OPJ_INT32* tiledp_col,
                               const OPJ_INT32* tmp,
                               OPJ_INT32 len,
                               OPJ_SIZE_T stride)
{
    OPJ_INT32 i;
    for (i = 0; i < len; ++i) {
        /* A memcpy(&tiledp_col[i * stride + 0],
                    &tmp[PARALLEL_COLS_53 * i + 0],
                    PARALLEL_COLS_53 * sizeof(OPJ_INT32))
           would do but would be a tiny bit slower.
           We can take here advantage of our knowledge of alignment */
        STOREU(&tiledp_col[(OPJ_SIZE_T)i * stride + 0],
               LOAD(&tmp[PARALLEL_COLS_53 * i + 0]));
        STOREU(&tiledp_col[(OPJ_SIZE_T)i * stride + VREG_INT_COUNT],
               LOAD(&tmp[PARALLEL_COLS_53 * i + VREG_INT_COUNT]));
    }
}

#define HVC_53_V_MAX_COLS 64U

/** Wide-strip vertical inverse 5x3 wavelet transform for `cols` columns
 * (multiple of PARALLEL_COLS_53, <= HVC_53_V_MAX_COLS) to avoid TLB and
 * cache-line thrashing on wide power-of-two strides. */
static INLINE void opj_idwt53_v_cas0_wide(
    OPJ_INT32* OPJ_RESTRICT tmp,
    const OPJ_INT32 sn,
    const OPJ_INT32 len,
    OPJ_INT32* OPJ_RESTRICT tiledp_col,
    const OPJ_SIZE_T stride,
    const OPJ_UINT32 cols)
{
    const OPJ_INT32* in_even = &tiledp_col[0];
    const OPJ_INT32* in_odd = &tiledp_col[(OPJ_SIZE_T)sn * stride];
    OPJ_INT32 d1_buf[HVC_53_V_MAX_COLS];
    OPJ_INT32 s0_buf[HVC_53_V_MAX_COLS];
    const VREG one = LOAD_CST(1);
    const VREG two = LOAD_CST(2);
    OPJ_INT32 i;
    OPJ_SIZE_T j;
    OPJ_UINT32 c;

    assert(len > 1);
    assert(cols >= PARALLEL_COLS_53 && cols <= HVC_53_V_MAX_COLS);
    assert((cols % PARALLEL_COLS_53) == 0U);
#if !defined(__AVX512F__)
    assert((OPJ_SIZE_T)tmp % (sizeof(OPJ_INT32) * VREG_INT_COUNT) == 0);
#endif

    for (c = 0; c < cols; c += PARALLEL_COLS_53) {
        VREG s1n_0 = LOADU(in_even + c);
        VREG s1n_1 = LOADU(in_even + c + VREG_INT_COUNT);
        VREG d1n_0 = LOADU(in_odd + c);
        VREG d1n_1 = LOADU(in_odd + c + VREG_INT_COUNT);
        STOREU(d1_buf + c, d1n_0);
        STOREU(d1_buf + c + VREG_INT_COUNT, d1n_1);
        STOREU(s0_buf + c, SUB(s1n_0, HALF_ROUND_UP(d1n_0, one)));
        STOREU(s0_buf + c + VREG_INT_COUNT,
               SUB(s1n_1, HALF_ROUND_UP(d1n_1, one)));
    }

    for (i = 0, j = 1; i < (len - 3); i += 2, j++) {
        const OPJ_INT32* erow = in_even + j * stride;
        const OPJ_INT32* orow = in_odd + j * stride;
        OPJ_INT32* out0 = tmp + (OPJ_SIZE_T)i * cols;
        OPJ_INT32* out1 = out0 + cols;
        for (c = 0; c < cols; c += PARALLEL_COLS_53) {
            VREG d1c_0 = LOADU(d1_buf + c);
            VREG d1c_1 = LOADU(d1_buf + c + VREG_INT_COUNT);
            VREG s0c_0 = LOADU(s0_buf + c);
            VREG s0c_1 = LOADU(s0_buf + c + VREG_INT_COUNT);
            VREG s1n_0 = LOADU(erow + c);
            VREG s1n_1 = LOADU(erow + c + VREG_INT_COUNT);
            VREG d1n_0 = LOADU(orow + c);
            VREG d1n_1 = LOADU(orow + c + VREG_INT_COUNT);
            VREG s0n_0 = SUB(s1n_0, SAR(ADD3(d1c_0, d1n_0, two), 2));
            VREG s0n_1 = SUB(s1n_1, SAR(ADD3(d1c_1, d1n_1, two), 2));
            STORE(out0 + c, s0c_0);
            STORE(out0 + c + VREG_INT_COUNT, s0c_1);
            STORE(out1 + c, ADD(d1c_0, SAR(ADD(s0c_0, s0n_0), 1)));
            STORE(out1 + c + VREG_INT_COUNT,
                  ADD(d1c_1, SAR(ADD(s0c_1, s0n_1), 1)));
            STOREU(d1_buf + c, d1n_0);
            STOREU(d1_buf + c + VREG_INT_COUNT, d1n_1);
            STOREU(s0_buf + c, s0n_0);
            STOREU(s0_buf + c + VREG_INT_COUNT, s0n_1);
        }
    }

    {
        OPJ_INT32* out_i = tmp + (OPJ_SIZE_T)i * cols;
        if (len & 1) {
            const OPJ_INT32* elast = in_even + (OPJ_SIZE_T)((len - 1) / 2) * stride;
            OPJ_INT32* out_m2 = tmp + (OPJ_SIZE_T)(len - 2) * cols;
            OPJ_INT32* out_m1 = tmp + (OPJ_SIZE_T)(len - 1) * cols;
            for (c = 0; c < cols; c += PARALLEL_COLS_53) {
                VREG d1n_0 = LOADU(d1_buf + c);
                VREG d1n_1 = LOADU(d1_buf + c + VREG_INT_COUNT);
                VREG s0n_0 = LOADU(s0_buf + c);
                VREG s0n_1 = LOADU(s0_buf + c + VREG_INT_COUNT);
                VREG s1n_0 = LOADU(elast + c);
                VREG s1n_1 = LOADU(elast + c + VREG_INT_COUNT);
                VREG last_0 = SUB(s1n_0, HALF_ROUND_UP(d1n_0, one));
                VREG last_1 = SUB(s1n_1, HALF_ROUND_UP(d1n_1, one));
                STORE(out_i + c, s0n_0);
                STORE(out_i + c + VREG_INT_COUNT, s0n_1);
                STORE(out_m2 + c, ADD(d1n_0, SAR(ADD(s0n_0, last_0), 1)));
                STORE(out_m2 + c + VREG_INT_COUNT,
                      ADD(d1n_1, SAR(ADD(s0n_1, last_1), 1)));
                STORE(out_m1 + c, last_0);
                STORE(out_m1 + c + VREG_INT_COUNT, last_1);
            }
        } else {
            OPJ_INT32* out_m1 = tmp + (OPJ_SIZE_T)(len - 1) * cols;
            for (c = 0; c < cols; c += PARALLEL_COLS_53) {
                VREG d1n_0 = LOADU(d1_buf + c);
                VREG d1n_1 = LOADU(d1_buf + c + VREG_INT_COUNT);
                VREG s0n_0 = LOADU(s0_buf + c);
                VREG s0n_1 = LOADU(s0_buf + c + VREG_INT_COUNT);
                STORE(out_i + c, s0n_0);
                STORE(out_i + c + VREG_INT_COUNT, s0n_1);
                STORE(out_m1 + c, ADD(d1n_0, s0n_0));
                STORE(out_m1 + c + VREG_INT_COUNT, ADD(d1n_1, s0n_1));
            }
        }
    }

    for (i = 0; i < len; ++i) {
        const OPJ_INT32* src_row = tmp + (OPJ_SIZE_T)i * cols;
        OPJ_INT32* dst_row = tiledp_col + (OPJ_SIZE_T)i * stride;
        for (c = 0; c < cols; c += PARALLEL_COLS_53) {
            STOREU(dst_row + c, LOAD(src_row + c));
            STOREU(dst_row + c + VREG_INT_COUNT, LOAD(src_row + c + VREG_INT_COUNT));
        }
    }
}

/** Vertical inverse 5x3 wavelet transform for 8 columns in SSE2, or
 * 16 in AVX2, when top-most pixel is on odd coordinate */
static void opj_idwt53_v_cas1_mcols_SSE2_OR_AVX2(
    OPJ_INT32* tmp,
    const OPJ_INT32 sn,
    const OPJ_INT32 len,
    OPJ_INT32* tiledp_col,
    const OPJ_SIZE_T stride)
{
    OPJ_INT32 i;
    OPJ_SIZE_T j;

    VREG s1_0, s2_0, dc_0, dn_0;
    VREG s1_1, s2_1, dc_1, dn_1;
    const VREG one = LOAD_CST(1);
    const VREG two = LOAD_CST(2);

    const OPJ_INT32* in_even = &tiledp_col[(OPJ_SIZE_T)sn * stride];
    const OPJ_INT32* in_odd = &tiledp_col[0];

    assert(len > 2);
#if defined(__AVX512F__)
    assert(PARALLEL_COLS_53 == 32);
    assert(VREG_INT_COUNT == 16);
#elif defined(__AVX2__)
    assert(PARALLEL_COLS_53 == 16);
    assert(VREG_INT_COUNT == 8);
#else
    assert(PARALLEL_COLS_53 == 8);
    assert(VREG_INT_COUNT == 4);
#endif

//For AVX512 code aligned load/store is set to it's unaligned equivalents
#if !defined(__AVX512F__)
    /* Note: loads of input even/odd values must be done in a unaligned */
    /* fashion. But stores in tmp can be done with aligned store, since */
    /* the temporary buffer is properly aligned */
    assert((OPJ_SIZE_T)tmp % (sizeof(OPJ_INT32) * VREG_INT_COUNT) == 0);
#endif

    s1_0 = LOADU(in_even + stride);
    /* in_odd[0] - ((in_even[0] + s1 + 2) >> 2); */
    dc_0 = SUB(LOADU(in_odd + 0),
               SAR(ADD3(LOADU(in_even + 0), s1_0, two), 2));
    STORE(tmp + PARALLEL_COLS_53 * 0, ADD(LOADU(in_even + 0), dc_0));

    s1_1 = LOADU(in_even + stride + VREG_INT_COUNT);
    /* in_odd[0] - ((in_even[0] + s1 + 2) >> 2); */
    dc_1 = SUB(LOADU(in_odd + VREG_INT_COUNT),
               SAR(ADD3(LOADU(in_even + VREG_INT_COUNT), s1_1, two), 2));
    STORE(tmp + PARALLEL_COLS_53 * 0 + VREG_INT_COUNT,
          ADD(LOADU(in_even + VREG_INT_COUNT), dc_1));

    for (i = 1, j = 1; i < (len - 2 - !(len & 1)); i += 2, j++) {

        s2_0 = LOADU(in_even + (j + 1) * stride);
        s2_1 = LOADU(in_even + (j + 1) * stride + VREG_INT_COUNT);

        /* dn = in_odd[j * stride] - ((s1 + s2 + 2) >> 2); */
        dn_0 = SUB(LOADU(in_odd + j * stride),
                   SAR(ADD3(s1_0, s2_0, two), 2));
        dn_1 = SUB(LOADU(in_odd + j * stride + VREG_INT_COUNT),
                   SAR(ADD3(s1_1, s2_1, two), 2));

        STORE(tmp + PARALLEL_COLS_53 * i, dc_0);
        STORE(tmp + PARALLEL_COLS_53 * i + VREG_INT_COUNT, dc_1);

        /* tmp[i + 1] = s1 + ((dn + dc) >> 1); */
        STORE(tmp + PARALLEL_COLS_53 * (i + 1) + 0,
              ADD(s1_0, SAR(ADD(dn_0, dc_0), 1)));
        STORE(tmp + PARALLEL_COLS_53 * (i + 1) + VREG_INT_COUNT,
              ADD(s1_1, SAR(ADD(dn_1, dc_1), 1)));

        dc_0 = dn_0;
        s1_0 = s2_0;
        dc_1 = dn_1;
        s1_1 = s2_1;
    }
    STORE(tmp + PARALLEL_COLS_53 * i, dc_0);
    STORE(tmp + PARALLEL_COLS_53 * i + VREG_INT_COUNT, dc_1);

    if (!(len & 1)) {
        /*dn = in_odd[(len / 2 - 1) * stride] - ((s1 + 1) >> 1); */
        dn_0 = SUB(LOADU(in_odd + (OPJ_SIZE_T)(len / 2 - 1) * stride),
                   HALF_ROUND_UP(s1_0, one));
        dn_1 = SUB(LOADU(in_odd + (OPJ_SIZE_T)(len / 2 - 1) * stride + VREG_INT_COUNT),
                   HALF_ROUND_UP(s1_1, one));

        /* tmp[len - 2] = s1 + ((dn + dc) >> 1); */
        STORE(tmp + PARALLEL_COLS_53 * (len - 2) + 0,
              ADD(s1_0, SAR(ADD(dn_0, dc_0), 1)));
        STORE(tmp + PARALLEL_COLS_53 * (len - 2) + VREG_INT_COUNT,
              ADD(s1_1, SAR(ADD(dn_1, dc_1), 1)));

        STORE(tmp + PARALLEL_COLS_53 * (len - 1) + 0, dn_0);
        STORE(tmp + PARALLEL_COLS_53 * (len - 1) + VREG_INT_COUNT, dn_1);
    } else {
        STORE(tmp + PARALLEL_COLS_53 * (len - 1) + 0, ADD(s1_0, dc_0));
        STORE(tmp + PARALLEL_COLS_53 * (len - 1) + VREG_INT_COUNT,
              ADD(s1_1, dc_1));
    }

    opj_idwt53_v_final_memcpy(tiledp_col, tmp, len, stride);
}

#undef VREG
#undef LOAD_CST
#undef LOADU
#undef LOAD
#undef STORE
#undef STOREU
#undef ADD
#undef ADD3
#undef SUB
#undef AND
#undef SAR
#undef HALF_ROUND_UP

#endif /* (defined(OPJ_DWT_SIMD_I32) || defined(__AVX2__)) && !defined(STANDARD_SLOW_VERSION) */

#if !defined(STANDARD_SLOW_VERSION)
/** Vertical inverse 5x3 wavelet transform for one column, when top-most
 * pixel is on even coordinate */
static void opj_idwt3_v_cas0(OPJ_INT32* tmp,
                             const OPJ_INT32 sn,
                             const OPJ_INT32 len,
                             OPJ_INT32* tiledp_col,
                             const OPJ_SIZE_T stride)
{
    OPJ_INT32 i, j;
    OPJ_INT32 d1c, d1n, s1n, s0c, s0n;

    assert(len > 1);

    /* Performs lifting in one single iteration. Saves memory */
    /* accesses and explicit interleaving. */

    s1n = tiledp_col[0];
    d1n = tiledp_col[(OPJ_SIZE_T)sn * stride];
    s0n = s1n - ((d1n + 1) >> 1);

    for (i = 0, j = 0; i < (len - 3); i += 2, j++) {
        d1c = d1n;
        s0c = s0n;

        s1n = tiledp_col[(OPJ_SIZE_T)(j + 1) * stride];
        d1n = tiledp_col[(OPJ_SIZE_T)(sn + j + 1) * stride];

        s0n = opj_int_sub_no_overflow(s1n,
                                      opj_int_add_no_overflow(opj_int_add_no_overflow(d1c, d1n), 2) >> 2);

        tmp[i  ] = s0c;
        tmp[i + 1] = opj_int_add_no_overflow(d1c, opj_int_add_no_overflow(s0c,
                                             s0n) >> 1);
    }

    tmp[i] = s0n;

    if (len & 1) {
        tmp[len - 1] =
            tiledp_col[(OPJ_SIZE_T)((len - 1) / 2) * stride] -
            ((d1n + 1) >> 1);
        tmp[len - 2] = d1n + ((s0n + tmp[len - 1]) >> 1);
    } else {
        tmp[len - 1] = d1n + s0n;
    }

    for (i = 0; i < len; ++i) {
        tiledp_col[(OPJ_SIZE_T)i * stride] = tmp[i];
    }
}


/** Vertical inverse 5x3 wavelet transform for one column, when top-most
 * pixel is on odd coordinate */
static void opj_idwt3_v_cas1(OPJ_INT32* tmp,
                             const OPJ_INT32 sn,
                             const OPJ_INT32 len,
                             OPJ_INT32* tiledp_col,
                             const OPJ_SIZE_T stride)
{
    OPJ_INT32 i, j;
    OPJ_INT32 s1, s2, dc, dn;
    const OPJ_INT32* in_even = &tiledp_col[(OPJ_SIZE_T)sn * stride];
    const OPJ_INT32* in_odd = &tiledp_col[0];

    assert(len > 2);

    /* Performs lifting in one single iteration. Saves memory */
    /* accesses and explicit interleaving. */

    s1 = in_even[stride];
    dc = in_odd[0] - ((in_even[0] + s1 + 2) >> 2);
    tmp[0] = in_even[0] + dc;
    for (i = 1, j = 1; i < (len - 2 - !(len & 1)); i += 2, j++) {

        s2 = in_even[(OPJ_SIZE_T)(j + 1) * stride];

        dn = in_odd[(OPJ_SIZE_T)j * stride] - ((s1 + s2 + 2) >> 2);
        tmp[i  ] = dc;
        tmp[i + 1] = s1 + ((dn + dc) >> 1);

        dc = dn;
        s1 = s2;
    }
    tmp[i] = dc;
    if (!(len & 1)) {
        dn = in_odd[(OPJ_SIZE_T)(len / 2 - 1) * stride] - ((s1 + 1) >> 1);
        tmp[len - 2] = s1 + ((dn + dc) >> 1);
        tmp[len - 1] = dn;
    } else {
        tmp[len - 1] = s1 + dc;
    }

    for (i = 0; i < len; ++i) {
        tiledp_col[(OPJ_SIZE_T)i * stride] = tmp[i];
    }
}
#endif /* !defined(STANDARD_SLOW_VERSION) */

/* <summary>                            */
/* Inverse vertical 5-3 wavelet transform in 1-D for several columns. */
/* </summary>                           */
/* Performs interleave, inverse wavelet transform and copy back to buffer */
static void opj_idwt53_v(const opj_dwt_t *dwt,
                         OPJ_INT32* tiledp_col,
                         OPJ_SIZE_T stride,
                         OPJ_INT32 nb_cols)
{
#ifdef STANDARD_SLOW_VERSION
    /* For documentation purpose */
    OPJ_INT32 k, c;
    for (c = 0; c < nb_cols; c ++) {
        opj_dwt_interleave_v(dwt, tiledp_col + c, stride);
        opj_dwt_decode_1(dwt);
        for (k = 0; k < dwt->sn + dwt->dn; ++k) {
            tiledp_col[c + k * stride] = dwt->mem[k];
        }
    }
#else
    const OPJ_INT32 sn = dwt->sn;
    const OPJ_INT32 len = sn + dwt->dn;
    if (dwt->cas == 0) {
        /* If len == 1, unmodified value */

#if (defined(OPJ_DWT_SIMD_I32) || defined(__AVX2__) || defined(__AVX512F__))
        if (len > 1 && nb_cols == PARALLEL_COLS_53) {
            opj_idwt53_v_cas0_wide(dwt->mem, sn, len, tiledp_col, stride,
                                   PARALLEL_COLS_53);
            return;
        }
        if (len > 1 && nb_cols > PARALLEL_COLS_53 &&
                (OPJ_UINT32)nb_cols <= HVC_53_V_MAX_COLS &&
                ((OPJ_UINT32)nb_cols % PARALLEL_COLS_53) == 0U) {
            opj_idwt53_v_cas0_wide(dwt->mem, sn, len, tiledp_col, stride,
                                   (OPJ_UINT32)nb_cols);
            return;
        }
#endif
        if (len > 1) {
            OPJ_INT32 c;
            for (c = 0; c < nb_cols; c++, tiledp_col++) {
                opj_idwt3_v_cas0(dwt->mem, sn, len, tiledp_col, stride);
            }
            return;
        }
    } else {
        if (len == 1) {
            OPJ_INT32 c;
            for (c = 0; c < nb_cols; c++, tiledp_col++) {
                tiledp_col[0] /= 2;
            }
            return;
        }

        if (len == 2) {
            OPJ_INT32 c;
            OPJ_INT32* out = dwt->mem;
            for (c = 0; c < nb_cols; c++, tiledp_col++) {
                OPJ_INT32 i;
                const OPJ_INT32* in_even = &tiledp_col[(OPJ_SIZE_T)sn * stride];
                const OPJ_INT32* in_odd = &tiledp_col[0];

                out[1] = in_odd[0] - ((in_even[0] + 1) >> 1);
                out[0] = in_even[0] + out[1];

                for (i = 0; i < len; ++i) {
                    tiledp_col[(OPJ_SIZE_T)i * stride] = out[i];
                }
            }

            return;
        }

#if (defined(OPJ_DWT_SIMD_I32) || defined(__AVX2__))
        if (len > 2 && nb_cols == PARALLEL_COLS_53) {
            /* Same as below general case, except that thanks to SSE2/AVX2 */
            /* we can efficiently process 8/16 columns in parallel */
            opj_idwt53_v_cas1_mcols_SSE2_OR_AVX2(dwt->mem, sn, len, tiledp_col, stride);
            return;
        }
#endif
        if (len > 2) {
            OPJ_INT32 c;
            for (c = 0; c < nb_cols; c++, tiledp_col++) {
                opj_idwt3_v_cas1(dwt->mem, sn, len, tiledp_col, stride);
            }
            return;
        }
    }
#endif
}

#if 0
static void opj_dwt_encode_step1(OPJ_FLOAT32* fw,
                                 OPJ_UINT32 end,
                                 const OPJ_FLOAT32 c)
{
    OPJ_UINT32 i = 0;
    for (; i < end; ++i) {
        fw[0] *= c;
        fw += 2;
    }
}
#else
static void opj_dwt_encode_step1_combined(OPJ_FLOAT32* fw,
        OPJ_UINT32 iters_c1,
        OPJ_UINT32 iters_c2,
        const OPJ_FLOAT32 c1,
        const OPJ_FLOAT32 c2)
{
    OPJ_UINT32 i = 0;
    const OPJ_UINT32 iters_common =  opj_uint_min(iters_c1, iters_c2);
    assert((((OPJ_SIZE_T)fw) & 0xf) == 0);
    assert(opj_int_abs((OPJ_INT32)iters_c1 - (OPJ_INT32)iters_c2) <= 1);
    for (; i + 3 < iters_common; i += 4) {
#ifdef OPJ_DWT_SIMD_F32
        const __m128 vcst = _mm_set_ps(c2, c1, c2, c1);
        *(__m128*)fw = _mm_mul_ps(*(__m128*)fw, vcst);
        *(__m128*)(fw + 4) = _mm_mul_ps(*(__m128*)(fw + 4), vcst);
#else
        fw[0] *= c1;
        fw[1] *= c2;
        fw[2] *= c1;
        fw[3] *= c2;
        fw[4] *= c1;
        fw[5] *= c2;
        fw[6] *= c1;
        fw[7] *= c2;
#endif
        fw += 8;
    }
    for (; i < iters_common; i++) {
        fw[0] *= c1;
        fw[1] *= c2;
        fw += 2;
    }
    if (i < iters_c1) {
        fw[0] *= c1;
    } else if (i < iters_c2) {
        fw[1] *= c2;
    }
}

#endif

static void opj_dwt_encode_step2(OPJ_FLOAT32* fl, OPJ_FLOAT32* fw,
                                 OPJ_UINT32 end,
                                 OPJ_UINT32 m,
                                 OPJ_FLOAT32 c)
{
    OPJ_UINT32 i;
    OPJ_UINT32 imax = opj_uint_min(end, m);
    if (imax > 0) {
        fw[-1] += (fl[0] + fw[0]) * c;
        fw += 2;
        i = 1;
        for (; i + 3 < imax; i += 4) {
            fw[-1] += (fw[-2] + fw[0]) * c;
            fw[1] += (fw[0] + fw[2]) * c;
            fw[3] += (fw[2] + fw[4]) * c;
            fw[5] += (fw[4] + fw[6]) * c;
            fw += 8;
        }
        for (; i < imax; ++i) {
            fw[-1] += (fw[-2] + fw[0]) * c;
            fw += 2;
        }
    }
    if (m < end) {
        assert(m + 1 == end);
        fw[-1] += (2 * fw[-2]) * c;
    }
}

static void opj_dwt_encode_1_real(void *aIn, OPJ_INT32 dn, OPJ_INT32 sn,
                                  OPJ_INT32 cas)
{
    OPJ_FLOAT32* w = (OPJ_FLOAT32*)aIn;
    OPJ_INT32 a, b;
    assert(dn + sn > 1);
    if (cas == 0) {
        a = 0;
        b = 1;
    } else {
        a = 1;
        b = 0;
    }
    opj_dwt_encode_step2(w + a, w + b + 1,
                         (OPJ_UINT32)dn,
                         (OPJ_UINT32)opj_int_min(dn, sn - b),
                         opj_dwt_alpha);
    opj_dwt_encode_step2(w + b, w + a + 1,
                         (OPJ_UINT32)sn,
                         (OPJ_UINT32)opj_int_min(sn, dn - a),
                         opj_dwt_beta);
    opj_dwt_encode_step2(w + a, w + b + 1,
                         (OPJ_UINT32)dn,
                         (OPJ_UINT32)opj_int_min(dn, sn - b),
                         opj_dwt_gamma);
    opj_dwt_encode_step2(w + b, w + a + 1,
                         (OPJ_UINT32)sn,
                         (OPJ_UINT32)opj_int_min(sn, dn - a),
                         opj_dwt_delta);
#if 0
    opj_dwt_encode_step1(w + b, (OPJ_UINT32)dn,
                         opj_K);
    opj_dwt_encode_step1(w + a, (OPJ_UINT32)sn,
                         opj_invK);
#else
    if (a == 0) {
        opj_dwt_encode_step1_combined(w,
                                      (OPJ_UINT32)sn,
                                      (OPJ_UINT32)dn,
                                      opj_invK,
                                      opj_K);
    } else {
        opj_dwt_encode_step1_combined(w,
                                      (OPJ_UINT32)dn,
                                      (OPJ_UINT32)sn,
                                      opj_K,
                                      opj_invK);
    }
#endif
}

static void opj_dwt_encode_stepsize(OPJ_INT32 stepsize, OPJ_INT32 numbps,
                                    opj_stepsize_t *bandno_stepsize)
{
    OPJ_INT32 p, n;
    p = opj_int_floorlog2(stepsize) - 13;
    n = 11 - opj_int_floorlog2(stepsize);
    bandno_stepsize->mant = (n < 0 ? stepsize >> -n : stepsize << n) & 0x7ff;
    bandno_stepsize->expn = numbps - p;
}

/*
==========================================================
   DWT interface
==========================================================
*/

/** Process one line for the horizontal pass of the 5x3 forward transform */
static
void opj_dwt_encode_and_deinterleave_h_one_row(void* rowIn,
        void* tmpIn,
        OPJ_UINT32 width,
        OPJ_BOOL even)
{
    OPJ_INT32* OPJ_RESTRICT row = (OPJ_INT32*)rowIn;
    OPJ_INT32* OPJ_RESTRICT tmp = (OPJ_INT32*)tmpIn;
    const OPJ_INT32 sn = (OPJ_INT32)((width + (even ? 1 : 0)) >> 1);
    const OPJ_INT32 dn = (OPJ_INT32)(width - (OPJ_UINT32)sn);

    if (even) {
        if (width > 1) {
            OPJ_INT32 i;
            for (i = 0; i < sn - 1; i++) {
                tmp[sn + i] = row[2 * i + 1] - ((row[(i) * 2] + row[(i + 1) * 2]) >> 1);
            }
            if ((width % 2) == 0) {
                tmp[sn + i] = row[2 * i + 1] - row[(i) * 2];
            }
            row[0] += (tmp[sn] + tmp[sn] + 2) >> 2;
            for (i = 1; i < dn; i++) {
                row[i] = row[2 * i] + ((tmp[sn + (i - 1)] + tmp[sn + i] + 2) >> 2);
            }
            if ((width % 2) == 1) {
                row[i] = row[2 * i] + ((tmp[sn + (i - 1)] + tmp[sn + (i - 1)] + 2) >> 2);
            }
            memcpy(row + sn, tmp + sn, (OPJ_SIZE_T)dn * sizeof(OPJ_INT32));
        }
    } else {
        if (width == 1) {
            row[0] *= 2;
        } else {
            OPJ_INT32 i;
            tmp[sn + 0] = row[0] - row[1];
            for (i = 1; i < sn; i++) {
                tmp[sn + i] = row[2 * i] - ((row[2 * i + 1] + row[2 * (i - 1) + 1]) >> 1);
            }
            if ((width % 2) == 1) {
                tmp[sn + i] = row[2 * i] - row[2 * (i - 1) + 1];
            }

            for (i = 0; i < dn - 1; i++) {
                row[i] = row[2 * i + 1] + ((tmp[sn + i] + tmp[sn + i + 1] + 2) >> 2);
            }
            if ((width % 2) == 0) {
                row[i] = row[2 * i + 1] + ((tmp[sn + i] + tmp[sn + i] + 2) >> 2);
            }
            memcpy(row + sn, tmp + sn, (OPJ_SIZE_T)dn * sizeof(OPJ_INT32));
        }
    }
}

/** Process one line for the horizontal pass of the 9x7 forward transform */
static
void opj_dwt_encode_and_deinterleave_h_one_row_real(void* rowIn,
        void* tmpIn,
        OPJ_UINT32 width,
        OPJ_BOOL even)
{
    OPJ_FLOAT32* OPJ_RESTRICT row = (OPJ_FLOAT32*)rowIn;
    OPJ_FLOAT32* OPJ_RESTRICT tmp = (OPJ_FLOAT32*)tmpIn;
    const OPJ_INT32 sn = (OPJ_INT32)((width + (even ? 1 : 0)) >> 1);
    const OPJ_INT32 dn = (OPJ_INT32)(width - (OPJ_UINT32)sn);
    if (width == 1) {
        return;
    }
    memcpy(tmp, row, width * sizeof(OPJ_FLOAT32));
    opj_dwt_encode_1_real(tmp, dn, sn, even ? 0 : 1);
    opj_dwt_deinterleave_h((OPJ_INT32 * OPJ_RESTRICT)tmp,
                           (OPJ_INT32 * OPJ_RESTRICT)row,
                           dn, sn, even ? 0 : 1);
}

typedef struct {
    opj_dwt_t h;
    OPJ_UINT32 rw; /* Width of the resolution to process */
    OPJ_UINT32 w; /* Width of tiledp */
    OPJ_INT32 * OPJ_RESTRICT tiledp;
    OPJ_UINT32 min_j;
    OPJ_UINT32 max_j;
    opj_encode_and_deinterleave_h_one_row_fnptr_type p_function;
} opj_dwt_encode_h_job_t;

static void opj_dwt_encode_h_func(void* user_data, opj_tls_t* tls)
{
    OPJ_UINT32 j;
    opj_dwt_encode_h_job_t* job;
    (void)tls;

    job = (opj_dwt_encode_h_job_t*)user_data;
    for (j = job->min_j; j < job->max_j; j++) {
        OPJ_INT32* OPJ_RESTRICT aj = job->tiledp + j * job->w;
        (*job->p_function)(aj, job->h.mem, job->rw,
                           job->h.cas == 0 ? OPJ_TRUE : OPJ_FALSE);
    }

    opj_aligned_free(job->h.mem);
    opj_free(job);
}

typedef struct {
    opj_dwt_t v;
    OPJ_UINT32 rh;
    OPJ_UINT32 w;
    OPJ_INT32 * OPJ_RESTRICT tiledp;
    OPJ_UINT32 min_j;
    OPJ_UINT32 max_j;
    opj_encode_and_deinterleave_v_fnptr_type p_encode_and_deinterleave_v;
} opj_dwt_encode_v_job_t;

static void opj_dwt_encode_v_func(void* user_data, opj_tls_t* tls)
{
    OPJ_UINT32 j;
    opj_dwt_encode_v_job_t* job;
    (void)tls;

    job = (opj_dwt_encode_v_job_t*)user_data;
    for (j = job->min_j; j + NB_ELTS_V8 - 1 < job->max_j; j += NB_ELTS_V8) {
        (*job->p_encode_and_deinterleave_v)(job->tiledp + j,
                                            job->v.mem,
                                            job->rh,
                                            job->v.cas == 0,
                                            job->w,
                                            NB_ELTS_V8);
    }
    if (j < job->max_j) {
        (*job->p_encode_and_deinterleave_v)(job->tiledp + j,
                                            job->v.mem,
                                            job->rh,
                                            job->v.cas == 0,
                                            job->w,
                                            job->max_j - j);
    }

    opj_aligned_free(job->v.mem);
    opj_free(job);
}

/** Fetch up to cols <= NB_ELTS_V8 for each line, and put them in tmpOut */
/* that has a NB_ELTS_V8 interleave factor. */
static void opj_dwt_fetch_cols_vertical_pass(const void *arrayIn,
        void *tmpOut,
        OPJ_UINT32 height,
        OPJ_UINT32 stride_width,
        OPJ_UINT32 cols)
{
    const OPJ_INT32* OPJ_RESTRICT array = (const OPJ_INT32 * OPJ_RESTRICT)arrayIn;
    OPJ_INT32* OPJ_RESTRICT tmp = (OPJ_INT32 * OPJ_RESTRICT)tmpOut;
    if (cols == NB_ELTS_V8) {
        OPJ_UINT32 k;
        for (k = 0; k < height; ++k) {
            memcpy(tmp + NB_ELTS_V8 * k,
                   array + k * stride_width,
                   NB_ELTS_V8 * sizeof(OPJ_INT32));
        }
    } else {
        OPJ_UINT32 k;
        for (k = 0; k < height; ++k) {
            OPJ_UINT32 c;
            for (c = 0; c < cols; c++) {
                tmp[NB_ELTS_V8 * k + c] = array[c + k * stride_width];
            }
            for (; c < NB_ELTS_V8; c++) {
                tmp[NB_ELTS_V8 * k + c] = 0;
            }
        }
    }
}

/* Deinterleave result of forward transform, where cols <= NB_ELTS_V8 */
/* and src contains NB_ELTS_V8 consecutive values for up to NB_ELTS_V8 */
/* columns. */
static INLINE void opj_dwt_deinterleave_v_cols(
    const OPJ_INT32 * OPJ_RESTRICT src,
    OPJ_INT32 * OPJ_RESTRICT dst,
    OPJ_INT32 dn,
    OPJ_INT32 sn,
    OPJ_UINT32 stride_width,
    OPJ_INT32 cas,
    OPJ_UINT32 cols)
{
    OPJ_INT32 k;
    OPJ_INT32 i = sn;
    OPJ_INT32 * OPJ_RESTRICT l_dest = dst;
    const OPJ_INT32 * OPJ_RESTRICT l_src = src + cas * NB_ELTS_V8;
    OPJ_UINT32 c;

    for (k = 0; k < 2; k++) {
        while (i--) {
            if (cols == NB_ELTS_V8) {
                memcpy(l_dest, l_src, NB_ELTS_V8 * sizeof(OPJ_INT32));
            } else {
                c = 0;
                switch (cols) {
                case 7:
                    l_dest[c] = l_src[c];
                    c++; /* fallthru */
                case 6:
                    l_dest[c] = l_src[c];
                    c++; /* fallthru */
                case 5:
                    l_dest[c] = l_src[c];
                    c++; /* fallthru */
                case 4:
                    l_dest[c] = l_src[c];
                    c++; /* fallthru */
                case 3:
                    l_dest[c] = l_src[c];
                    c++; /* fallthru */
                case 2:
                    l_dest[c] = l_src[c];
                    c++; /* fallthru */
                default:
                    l_dest[c] = l_src[c];
                    break;
                }
            }
            l_dest += stride_width;
            l_src += 2 * NB_ELTS_V8;
        }

        l_dest = dst + (OPJ_SIZE_T)sn * (OPJ_SIZE_T)stride_width;
        l_src = src + (1 - cas) * NB_ELTS_V8;
        i = dn;
    }
}


/* Forward 5-3 transform, for the vertical pass, processing cols columns */
/* where cols <= NB_ELTS_V8 */
static void opj_dwt_encode_and_deinterleave_v(
    void *arrayIn,
    void *tmpIn,
    OPJ_UINT32 height,
    OPJ_BOOL even,
    OPJ_UINT32 stride_width,
    OPJ_UINT32 cols)
{
    OPJ_INT32* OPJ_RESTRICT array = (OPJ_INT32 * OPJ_RESTRICT)arrayIn;
    OPJ_INT32* OPJ_RESTRICT tmp = (OPJ_INT32 * OPJ_RESTRICT)tmpIn;
    const OPJ_UINT32 sn = (height + (even ? 1 : 0)) >> 1;
    const OPJ_UINT32 dn = height - sn;

    opj_dwt_fetch_cols_vertical_pass(arrayIn, tmpIn, height, stride_width, cols);

#define OPJ_Sc(i) tmp[(i)*2* NB_ELTS_V8 + c]
#define OPJ_Dc(i) tmp[((1+(i)*2))* NB_ELTS_V8 + c]

#ifdef OPJ_DWT_SIMD_I32
    if (height == 1) {
        if (!even) {
            OPJ_UINT32 c;
            for (c = 0; c < NB_ELTS_V8; c++) {
                tmp[c] *= 2;
            }
        }
    } else if (even) {
        OPJ_UINT32 c;
        OPJ_UINT32 i;
        i = 0;
        if (i + 1 < sn) {
            __m128i xmm_Si_0 = *(const __m128i*)(tmp + 4 * 0);
            __m128i xmm_Si_1 = *(const __m128i*)(tmp + 4 * 1);
            for (; i + 1 < sn; i++) {
                __m128i xmm_Sip1_0 = *(const __m128i*)(tmp +
                                                       (i + 1) * 2 * NB_ELTS_V8 + 4 * 0);
                __m128i xmm_Sip1_1 = *(const __m128i*)(tmp +
                                                       (i + 1) * 2 * NB_ELTS_V8 + 4 * 1);
                __m128i xmm_Di_0 = *(const __m128i*)(tmp +
                                                     (1 + i * 2) * NB_ELTS_V8 + 4 * 0);
                __m128i xmm_Di_1 = *(const __m128i*)(tmp +
                                                     (1 + i * 2) * NB_ELTS_V8 + 4 * 1);
                xmm_Di_0 = _mm_sub_epi32(xmm_Di_0,
                                         _mm_srai_epi32(_mm_add_epi32(xmm_Si_0, xmm_Sip1_0), 1));
                xmm_Di_1 = _mm_sub_epi32(xmm_Di_1,
                                         _mm_srai_epi32(_mm_add_epi32(xmm_Si_1, xmm_Sip1_1), 1));
                *(__m128i*)(tmp + (1 + i * 2) * NB_ELTS_V8 + 4 * 0) =  xmm_Di_0;
                *(__m128i*)(tmp + (1 + i * 2) * NB_ELTS_V8 + 4 * 1) =  xmm_Di_1;
                xmm_Si_0 = xmm_Sip1_0;
                xmm_Si_1 = xmm_Sip1_1;
            }
        }
        if (((height) % 2) == 0) {
            for (c = 0; c < NB_ELTS_V8; c++) {
                OPJ_Dc(i) -= OPJ_Sc(i);
            }
        }
        for (c = 0; c < NB_ELTS_V8; c++) {
            OPJ_Sc(0) += (OPJ_Dc(0) + OPJ_Dc(0) + 2) >> 2;
        }
        i = 1;
        if (i < dn) {
            __m128i xmm_Dim1_0 = *(const __m128i*)(tmp + (1 +
                                                   (i - 1) * 2) * NB_ELTS_V8 + 4 * 0);
            __m128i xmm_Dim1_1 = *(const __m128i*)(tmp + (1 +
                                                   (i - 1) * 2) * NB_ELTS_V8 + 4 * 1);
            const __m128i xmm_two = _mm_set1_epi32(2);
            for (; i < dn; i++) {
                __m128i xmm_Di_0 = *(const __m128i*)(tmp +
                                                     (1 + i * 2) * NB_ELTS_V8 + 4 * 0);
                __m128i xmm_Di_1 = *(const __m128i*)(tmp +
                                                     (1 + i * 2) * NB_ELTS_V8 + 4 * 1);
                __m128i xmm_Si_0 = *(const __m128i*)(tmp +
                                                     (i * 2) * NB_ELTS_V8 + 4 * 0);
                __m128i xmm_Si_1 = *(const __m128i*)(tmp +
                                                     (i * 2) * NB_ELTS_V8 + 4 * 1);
                xmm_Si_0 = _mm_add_epi32(xmm_Si_0,
                                         _mm_srai_epi32(_mm_add_epi32(_mm_add_epi32(xmm_Dim1_0, xmm_Di_0), xmm_two), 2));
                xmm_Si_1 = _mm_add_epi32(xmm_Si_1,
                                         _mm_srai_epi32(_mm_add_epi32(_mm_add_epi32(xmm_Dim1_1, xmm_Di_1), xmm_two), 2));
                *(__m128i*)(tmp + (i * 2) * NB_ELTS_V8 + 4 * 0) = xmm_Si_0;
                *(__m128i*)(tmp + (i * 2) * NB_ELTS_V8 + 4 * 1) = xmm_Si_1;
                xmm_Dim1_0 = xmm_Di_0;
                xmm_Dim1_1 = xmm_Di_1;
            }
        }
        if (((height) % 2) == 1) {
            for (c = 0; c < NB_ELTS_V8; c++) {
                OPJ_Sc(i) += (OPJ_Dc(i - 1) + OPJ_Dc(i - 1) + 2) >> 2;
            }
        }
    } else {
        OPJ_UINT32 c;
        OPJ_UINT32 i;
        for (c = 0; c < NB_ELTS_V8; c++) {
            OPJ_Sc(0) -= OPJ_Dc(0);
        }
        i = 1;
        if (i < sn) {
            __m128i xmm_Dim1_0 = *(const __m128i*)(tmp + (1 +
                                                   (i - 1) * 2) * NB_ELTS_V8 + 4 * 0);
            __m128i xmm_Dim1_1 = *(const __m128i*)(tmp + (1 +
                                                   (i - 1) * 2) * NB_ELTS_V8 + 4 * 1);
            for (; i < sn; i++) {
                __m128i xmm_Di_0 = *(const __m128i*)(tmp +
                                                     (1 + i * 2) * NB_ELTS_V8 + 4 * 0);
                __m128i xmm_Di_1 = *(const __m128i*)(tmp +
                                                     (1 + i * 2) * NB_ELTS_V8 + 4 * 1);
                __m128i xmm_Si_0 = *(const __m128i*)(tmp +
                                                     (i * 2) * NB_ELTS_V8 + 4 * 0);
                __m128i xmm_Si_1 = *(const __m128i*)(tmp +
                                                     (i * 2) * NB_ELTS_V8 + 4 * 1);
                xmm_Si_0 = _mm_sub_epi32(xmm_Si_0,
                                         _mm_srai_epi32(_mm_add_epi32(xmm_Di_0, xmm_Dim1_0), 1));
                xmm_Si_1 = _mm_sub_epi32(xmm_Si_1,
                                         _mm_srai_epi32(_mm_add_epi32(xmm_Di_1, xmm_Dim1_1), 1));
                *(__m128i*)(tmp + (i * 2) * NB_ELTS_V8 + 4 * 0) = xmm_Si_0;
                *(__m128i*)(tmp + (i * 2) * NB_ELTS_V8 + 4 * 1) = xmm_Si_1;
                xmm_Dim1_0 = xmm_Di_0;
                xmm_Dim1_1 = xmm_Di_1;
            }
        }
        if (((height) % 2) == 1) {
            for (c = 0; c < NB_ELTS_V8; c++) {
                OPJ_Sc(i) -= OPJ_Dc(i - 1);
            }
        }
        i = 0;
        if (i + 1 < dn) {
            __m128i xmm_Si_0 = *((const __m128i*)(tmp + 4 * 0));
            __m128i xmm_Si_1 = *((const __m128i*)(tmp + 4 * 1));
            const __m128i xmm_two = _mm_set1_epi32(2);
            for (; i + 1 < dn; i++) {
                __m128i xmm_Sip1_0 = *(const __m128i*)(tmp +
                                                       (i + 1) * 2 * NB_ELTS_V8 + 4 * 0);
                __m128i xmm_Sip1_1 = *(const __m128i*)(tmp +
                                                       (i + 1) * 2 * NB_ELTS_V8 + 4 * 1);
                __m128i xmm_Di_0 = *(const __m128i*)(tmp +
                                                     (1 + i * 2) * NB_ELTS_V8 + 4 * 0);
                __m128i xmm_Di_1 = *(const __m128i*)(tmp +
                                                     (1 + i * 2) * NB_ELTS_V8 + 4 * 1);
                xmm_Di_0 = _mm_add_epi32(xmm_Di_0,
                                         _mm_srai_epi32(_mm_add_epi32(_mm_add_epi32(xmm_Si_0, xmm_Sip1_0), xmm_two), 2));
                xmm_Di_1 = _mm_add_epi32(xmm_Di_1,
                                         _mm_srai_epi32(_mm_add_epi32(_mm_add_epi32(xmm_Si_1, xmm_Sip1_1), xmm_two), 2));
                *(__m128i*)(tmp + (1 + i * 2) * NB_ELTS_V8 + 4 * 0) = xmm_Di_0;
                *(__m128i*)(tmp + (1 + i * 2) * NB_ELTS_V8 + 4 * 1) = xmm_Di_1;
                xmm_Si_0 = xmm_Sip1_0;
                xmm_Si_1 = xmm_Sip1_1;
            }
        }
        if (((height) % 2) == 0) {
            for (c = 0; c < NB_ELTS_V8; c++) {
                OPJ_Dc(i) += (OPJ_Sc(i) + OPJ_Sc(i) + 2) >> 2;
            }
        }
    }
#else
    if (even) {
        OPJ_UINT32 c;
        if (height > 1) {
            OPJ_UINT32 i;
            for (i = 0; i + 1 < sn; i++) {
                for (c = 0; c < NB_ELTS_V8; c++) {
                    OPJ_Dc(i) -= (OPJ_Sc(i) + OPJ_Sc(i + 1)) >> 1;
                }
            }
            if (((height) % 2) == 0) {
                for (c = 0; c < NB_ELTS_V8; c++) {
                    OPJ_Dc(i) -= OPJ_Sc(i);
                }
            }
            for (c = 0; c < NB_ELTS_V8; c++) {
                OPJ_Sc(0) += (OPJ_Dc(0) + OPJ_Dc(0) + 2) >> 2;
            }
            for (i = 1; i < dn; i++) {
                for (c = 0; c < NB_ELTS_V8; c++) {
                    OPJ_Sc(i) += (OPJ_Dc(i - 1) + OPJ_Dc(i) + 2) >> 2;
                }
            }
            if (((height) % 2) == 1) {
                for (c = 0; c < NB_ELTS_V8; c++) {
                    OPJ_Sc(i) += (OPJ_Dc(i - 1) + OPJ_Dc(i - 1) + 2) >> 2;
                }
            }
        }
    } else {
        OPJ_UINT32 c;
        if (height == 1) {
            for (c = 0; c < NB_ELTS_V8; c++) {
                OPJ_Sc(0) *= 2;
            }
        } else {
            OPJ_UINT32 i;
            for (c = 0; c < NB_ELTS_V8; c++) {
                OPJ_Sc(0) -= OPJ_Dc(0);
            }
            for (i = 1; i < sn; i++) {
                for (c = 0; c < NB_ELTS_V8; c++) {
                    OPJ_Sc(i) -= (OPJ_Dc(i) + OPJ_Dc(i - 1)) >> 1;
                }
            }
            if (((height) % 2) == 1) {
                for (c = 0; c < NB_ELTS_V8; c++) {
                    OPJ_Sc(i) -= OPJ_Dc(i - 1);
                }
            }
            for (i = 0; i + 1 < dn; i++) {
                for (c = 0; c < NB_ELTS_V8; c++) {
                    OPJ_Dc(i) += (OPJ_Sc(i) + OPJ_Sc(i + 1) + 2) >> 2;
                }
            }
            if (((height) % 2) == 0) {
                for (c = 0; c < NB_ELTS_V8; c++) {
                    OPJ_Dc(i) += (OPJ_Sc(i) + OPJ_Sc(i) + 2) >> 2;
                }
            }
        }
    }
#endif

    if (cols == NB_ELTS_V8) {
        opj_dwt_deinterleave_v_cols(tmp, array, (OPJ_INT32)dn, (OPJ_INT32)sn,
                                    stride_width, even ? 0 : 1, NB_ELTS_V8);
    } else {
        opj_dwt_deinterleave_v_cols(tmp, array, (OPJ_INT32)dn, (OPJ_INT32)sn,
                                    stride_width, even ? 0 : 1, cols);
    }
}

static void opj_v8dwt_encode_step1(OPJ_FLOAT32* fw,
                                   OPJ_UINT32 end,
                                   const OPJ_FLOAT32 cst)
{
    OPJ_UINT32 i;
#ifdef OPJ_DWT_SIMD_F32
    __m128* vw = (__m128*) fw;
    const __m128 vcst = _mm_set1_ps(cst);
    for (i = 0; i < end; ++i) {
        vw[0] = _mm_mul_ps(vw[0], vcst);
        vw[1] = _mm_mul_ps(vw[1], vcst);
        vw += 2 * (NB_ELTS_V8 * sizeof(OPJ_FLOAT32) / sizeof(__m128));
    }
#else
    OPJ_UINT32 c;
    for (i = 0; i < end; ++i) {
        for (c = 0; c < NB_ELTS_V8; c++) {
            fw[i * 2 * NB_ELTS_V8 + c] *= cst;
        }
    }
#endif
}

static void opj_v8dwt_encode_step2(OPJ_FLOAT32* fl, OPJ_FLOAT32* fw,
                                   OPJ_UINT32 end,
                                   OPJ_UINT32 m,
                                   OPJ_FLOAT32 cst)
{
    OPJ_UINT32 i;
    OPJ_UINT32 imax = opj_uint_min(end, m);
#ifdef OPJ_DWT_SIMD_F32
    __m128* vw = (__m128*) fw;
    __m128 vcst = _mm_set1_ps(cst);
    if (imax > 0) {
        __m128* vl = (__m128*) fl;
        vw[-2] = _mm_add_ps(vw[-2], _mm_mul_ps(_mm_add_ps(vl[0], vw[0]), vcst));
        vw[-1] = _mm_add_ps(vw[-1], _mm_mul_ps(_mm_add_ps(vl[1], vw[1]), vcst));
        vw += 2 * (NB_ELTS_V8 * sizeof(OPJ_FLOAT32) / sizeof(__m128));
        i = 1;

        for (; i < imax; ++i) {
            vw[-2] = _mm_add_ps(vw[-2], _mm_mul_ps(_mm_add_ps(vw[-4], vw[0]), vcst));
            vw[-1] = _mm_add_ps(vw[-1], _mm_mul_ps(_mm_add_ps(vw[-3], vw[1]), vcst));
            vw += 2 * (NB_ELTS_V8 * sizeof(OPJ_FLOAT32) / sizeof(__m128));
        }
    }
    if (m < end) {
        assert(m + 1 == end);
        vcst = _mm_add_ps(vcst, vcst);
        vw[-2] = _mm_add_ps(vw[-2], _mm_mul_ps(vw[-4], vcst));
        vw[-1] = _mm_add_ps(vw[-1], _mm_mul_ps(vw[-3], vcst));
    }
#else
    OPJ_INT32 c;
    if (imax > 0) {
        for (c = 0; c < NB_ELTS_V8; c++) {
            fw[-1 * NB_ELTS_V8 + c] += (fl[0 * NB_ELTS_V8 + c] + fw[0 * NB_ELTS_V8 + c]) *
                                       cst;
        }
        fw += 2 * NB_ELTS_V8;
        i = 1;
        for (; i < imax; ++i) {
            for (c = 0; c < NB_ELTS_V8; c++) {
                fw[-1 * NB_ELTS_V8 + c] += (fw[-2 * NB_ELTS_V8 + c] + fw[0 * NB_ELTS_V8 + c]) *
                                           cst;
            }
            fw += 2 * NB_ELTS_V8;
        }
    }
    if (m < end) {
        assert(m + 1 == end);
        for (c = 0; c < NB_ELTS_V8; c++) {
            fw[-1 * NB_ELTS_V8 + c] += (2 * fw[-2 * NB_ELTS_V8 + c]) * cst;
        }
    }
#endif
}

/* Forward 9-7 transform, for the vertical pass, processing cols columns */
/* where cols <= NB_ELTS_V8 */
static void opj_dwt_encode_and_deinterleave_v_real(
    void *arrayIn,
    void *tmpIn,
    OPJ_UINT32 height,
    OPJ_BOOL even,
    OPJ_UINT32 stride_width,
    OPJ_UINT32 cols)
{
    OPJ_FLOAT32* OPJ_RESTRICT array = (OPJ_FLOAT32 * OPJ_RESTRICT)arrayIn;
    OPJ_FLOAT32* OPJ_RESTRICT tmp = (OPJ_FLOAT32 * OPJ_RESTRICT)tmpIn;
    const OPJ_INT32 sn = (OPJ_INT32)((height + (even ? 1 : 0)) >> 1);
    const OPJ_INT32 dn = (OPJ_INT32)(height - (OPJ_UINT32)sn);
    OPJ_INT32 a, b;

    if (height == 1) {
        return;
    }

    opj_dwt_fetch_cols_vertical_pass(arrayIn, tmpIn, height, stride_width, cols);

    if (even) {
        a = 0;
        b = 1;
    } else {
        a = 1;
        b = 0;
    }
    opj_v8dwt_encode_step2(tmp + a * NB_ELTS_V8,
                           tmp + (b + 1) * NB_ELTS_V8,
                           (OPJ_UINT32)dn,
                           (OPJ_UINT32)opj_int_min(dn, sn - b),
                           opj_dwt_alpha);
    opj_v8dwt_encode_step2(tmp + b * NB_ELTS_V8,
                           tmp + (a + 1) * NB_ELTS_V8,
                           (OPJ_UINT32)sn,
                           (OPJ_UINT32)opj_int_min(sn, dn - a),
                           opj_dwt_beta);
    opj_v8dwt_encode_step2(tmp + a * NB_ELTS_V8,
                           tmp + (b + 1) * NB_ELTS_V8,
                           (OPJ_UINT32)dn,
                           (OPJ_UINT32)opj_int_min(dn, sn - b),
                           opj_dwt_gamma);
    opj_v8dwt_encode_step2(tmp + b * NB_ELTS_V8,
                           tmp + (a + 1) * NB_ELTS_V8,
                           (OPJ_UINT32)sn,
                           (OPJ_UINT32)opj_int_min(sn, dn - a),
                           opj_dwt_delta);
    opj_v8dwt_encode_step1(tmp + b * NB_ELTS_V8, (OPJ_UINT32)dn,
                           opj_K);
    opj_v8dwt_encode_step1(tmp + a * NB_ELTS_V8, (OPJ_UINT32)sn,
                           opj_invK);


    if (cols == NB_ELTS_V8) {
        opj_dwt_deinterleave_v_cols((OPJ_INT32*)tmp,
                                    (OPJ_INT32*)array,
                                    (OPJ_INT32)dn, (OPJ_INT32)sn,
                                    stride_width, even ? 0 : 1, NB_ELTS_V8);
    } else {
        opj_dwt_deinterleave_v_cols((OPJ_INT32*)tmp,
                                    (OPJ_INT32*)array,
                                    (OPJ_INT32)dn, (OPJ_INT32)sn,
                                    stride_width, even ? 0 : 1, cols);
    }
}


/* <summary>                            */
/* Forward 5-3 wavelet transform in 2-D. */
/* </summary>                           */
static INLINE OPJ_BOOL opj_dwt_encode_procedure(opj_thread_pool_t* tp,
        opj_tcd_tilecomp_t * tilec,
        opj_encode_and_deinterleave_v_fnptr_type p_encode_and_deinterleave_v,
        opj_encode_and_deinterleave_h_one_row_fnptr_type
        p_encode_and_deinterleave_h_one_row)
{
    OPJ_INT32 i;
    OPJ_INT32 *bj = 00;
    OPJ_UINT32 w;
    OPJ_INT32 l;

    OPJ_SIZE_T l_data_size;

    opj_tcd_resolution_t * l_cur_res = 0;
    opj_tcd_resolution_t * l_last_res = 0;
    const int num_threads = opj_thread_pool_get_thread_count(tp);
    OPJ_INT32 * OPJ_RESTRICT tiledp = tilec->data;

    w = (OPJ_UINT32)(tilec->x1 - tilec->x0);
    l = (OPJ_INT32)tilec->numresolutions - 1;

    l_cur_res = tilec->resolutions + l;
    l_last_res = l_cur_res - 1;

    l_data_size = opj_dwt_max_resolution(tilec->resolutions, tilec->numresolutions);
    /* overflow check */
    if (l_data_size > (SIZE_MAX / (NB_ELTS_V8 * sizeof(OPJ_INT32)))) {
        /* FIXME event manager error callback */
        return OPJ_FALSE;
    }
    l_data_size *= NB_ELTS_V8 * sizeof(OPJ_INT32);
    bj = (OPJ_INT32*)opj_aligned_32_malloc(l_data_size);
    /* l_data_size is equal to 0 when numresolutions == 1 but bj is not used */
    /* in that case, so do not error out */
    if (l_data_size != 0 && ! bj) {
        return OPJ_FALSE;
    }
    i = l;

    while (i--) {
        OPJ_UINT32 j;
        OPJ_UINT32 rw;           /* width of the resolution level computed   */
        OPJ_UINT32 rh;           /* height of the resolution level computed  */
        OPJ_UINT32
        rw1;      /* width of the resolution level once lower than computed one                                       */
        OPJ_UINT32
        rh1;      /* height of the resolution level once lower than computed one                                      */
        OPJ_INT32 cas_col;  /* 0 = non inversion on horizontal filtering 1 = inversion between low-pass and high-pass filtering */
        OPJ_INT32 cas_row;  /* 0 = non inversion on vertical filtering 1 = inversion between low-pass and high-pass filtering   */
        OPJ_INT32 dn, sn;

        rw  = (OPJ_UINT32)(l_cur_res->x1 - l_cur_res->x0);
        rh  = (OPJ_UINT32)(l_cur_res->y1 - l_cur_res->y0);
        rw1 = (OPJ_UINT32)(l_last_res->x1 - l_last_res->x0);
        rh1 = (OPJ_UINT32)(l_last_res->y1 - l_last_res->y0);

        cas_row = l_cur_res->x0 & 1;
        cas_col = l_cur_res->y0 & 1;

        sn = (OPJ_INT32)rh1;
        dn = (OPJ_INT32)(rh - rh1);

        /* Perform vertical pass */
        if (num_threads <= 1 || rw < 2 * NB_ELTS_V8) {
            for (j = 0; j + NB_ELTS_V8 - 1 < rw; j += NB_ELTS_V8) {
                p_encode_and_deinterleave_v(tiledp + j,
                                            bj,
                                            rh,
                                            cas_col == 0,
                                            w,
                                            NB_ELTS_V8);
            }
            if (j < rw) {
                p_encode_and_deinterleave_v(tiledp + j,
                                            bj,
                                            rh,
                                            cas_col == 0,
                                            w,
                                            rw - j);
            }
        }  else {
            OPJ_UINT32 num_jobs = (OPJ_UINT32)num_threads;
            OPJ_UINT32 step_j;

            if (rw < num_jobs) {
                num_jobs = rw;
            }
            step_j = ((rw / num_jobs) / NB_ELTS_V8) * NB_ELTS_V8;

            for (j = 0; j < num_jobs; j++) {
                opj_dwt_encode_v_job_t* job;

                job = (opj_dwt_encode_v_job_t*) opj_malloc(sizeof(opj_dwt_encode_v_job_t));
                if (!job) {
                    opj_thread_pool_wait_completion(tp, 0);
                    opj_aligned_free(bj);
                    return OPJ_FALSE;
                }
                job->v.mem = (OPJ_INT32*)opj_aligned_32_malloc(l_data_size);
                if (!job->v.mem) {
                    opj_thread_pool_wait_completion(tp, 0);
                    opj_free(job);
                    opj_aligned_free(bj);
                    return OPJ_FALSE;
                }
                job->v.dn = dn;
                job->v.sn = sn;
                job->v.cas = cas_col;
                job->rh = rh;
                job->w = w;
                job->tiledp = tiledp;
                job->min_j = j * step_j;
                job->max_j = (j + 1 == num_jobs) ? rw : (j + 1) * step_j;
                job->p_encode_and_deinterleave_v = p_encode_and_deinterleave_v;
                opj_thread_pool_submit_job(tp, opj_dwt_encode_v_func, job);
            }
            opj_thread_pool_wait_completion(tp, 0);
        }

        sn = (OPJ_INT32)rw1;
        dn = (OPJ_INT32)(rw - rw1);

        /* Perform horizontal pass */
        if (num_threads <= 1 || rh <= 1) {
            for (j = 0; j < rh; j++) {
                OPJ_INT32* OPJ_RESTRICT aj = tiledp + j * w;
                (*p_encode_and_deinterleave_h_one_row)(aj, bj, rw,
                                                       cas_row == 0 ? OPJ_TRUE : OPJ_FALSE);
            }
        }  else {
            OPJ_UINT32 num_jobs = (OPJ_UINT32)num_threads;
            OPJ_UINT32 step_j;

            if (rh < num_jobs) {
                num_jobs = rh;
            }
            step_j = (rh / num_jobs);

            for (j = 0; j < num_jobs; j++) {
                opj_dwt_encode_h_job_t* job;

                job = (opj_dwt_encode_h_job_t*) opj_malloc(sizeof(opj_dwt_encode_h_job_t));
                if (!job) {
                    opj_thread_pool_wait_completion(tp, 0);
                    opj_aligned_free(bj);
                    return OPJ_FALSE;
                }
                job->h.mem = (OPJ_INT32*)opj_aligned_32_malloc(l_data_size);
                if (!job->h.mem) {
                    opj_thread_pool_wait_completion(tp, 0);
                    opj_free(job);
                    opj_aligned_free(bj);
                    return OPJ_FALSE;
                }
                job->h.dn = dn;
                job->h.sn = sn;
                job->h.cas = cas_row;
                job->rw = rw;
                job->w = w;
                job->tiledp = tiledp;
                job->min_j = j * step_j;
                job->max_j = (j + 1U) * step_j; /* this can overflow */
                if (j == (num_jobs - 1U)) {  /* this will take care of the overflow */
                    job->max_j = rh;
                }
                job->p_function = p_encode_and_deinterleave_h_one_row;
                opj_thread_pool_submit_job(tp, opj_dwt_encode_h_func, job);
            }
            opj_thread_pool_wait_completion(tp, 0);
        }

        l_cur_res = l_last_res;

        --l_last_res;
    }

    opj_aligned_free(bj);
    return OPJ_TRUE;
}

/* Forward 5-3 wavelet transform in 2-D. */
/* </summary>                           */
OPJ_BOOL opj_dwt_encode(opj_tcd_t *p_tcd,
                        opj_tcd_tilecomp_t * tilec)
{
    return opj_dwt_encode_procedure(p_tcd->thread_pool, tilec,
                                    opj_dwt_encode_and_deinterleave_v,
                                    opj_dwt_encode_and_deinterleave_h_one_row);
}

static OPJ_BOOL opj_dwt_prepare_gray8(const opj_tcd_t *p_tcd,
                                      const opj_tcd_tilecomp_t *tilec,
                                      OPJ_UINT32 numres,
                                      opj_dwt_gray8_t *g8)
{
    const OPJ_UINT32 compno = (OPJ_UINT32)(tilec - p_tcd->tcd_image->tiles->comps);
    if (p_tcd->gray8 != NULL && compno == p_tcd->gray8_compno &&
            p_tcd->tcp->mct == 0 && numres >= 2U) {
        const opj_image_comp_t *img_comp = &p_tcd->image->comps[compno];
        const opj_tccp_t *tccp = &p_tcd->tcp->tccps[compno];
        OPJ_INT32 shift = tccp->m_dc_level_shift;
        if (img_comp->prec >= 8U && img_comp->prec <= 16U &&
                shift >= 0 && shift <= 65536) {
            OPJ_INT32 minv, maxv;
            g8->out = p_tcd->gray8;
            g8->stride = 0;
            g8->x0 = 0;
            g8->y0 = 0;
            g8->y1 = UINT32_MAX;
            if (img_comp->sgnd) {
                minv = -(1 << (img_comp->prec - 1U));
                maxv = (1 << (img_comp->prec - 1U)) - 1;
            } else {
                minv = 0;
                maxv = (OPJ_INT32)((1U << img_comp->prec) - 1U);
            }
            g8->lo = minv - shift;
            g8->hi = maxv - shift;
            g8->add = shift - minv;
            g8->shr = img_comp->prec - 8U;
            return OPJ_TRUE;
        }
    }
    return OPJ_FALSE;
}

/* <summary>                            */
/* Inverse 5-3 wavelet transform in 2-D. */
/* </summary>                           */
OPJ_BOOL opj_dwt_decode(opj_tcd_t *p_tcd, opj_tcd_tilecomp_t* tilec,
                        OPJ_UINT32 numres)
{
    if (p_tcd->whole_tile_decoding) {
        opj_dwt_gray8_t g8;
        const opj_dwt_gray8_t *gray8_out =
            opj_dwt_prepare_gray8(p_tcd, tilec, numres, &g8) ? &g8 : NULL;
        return opj_dwt_decode_tile(p_tcd->thread_pool, tilec, numres,
                                   gray8_out, &p_tcd->gray8_done);
    } else {
        return opj_dwt_decode_partial_tile(tilec, numres);
    }
}

/* <summary>                */
/* Get norm of 5-3 wavelet. */
/* </summary>               */
OPJ_FLOAT64 opj_dwt_getnorm(OPJ_UINT32 level, OPJ_UINT32 orient)
{
    /* FIXME ! This is just a band-aid to avoid a buffer overflow */
    /* but the array should really be extended up to 33 resolution levels */
    /* See https://github.com/uclouvain/openjpeg/issues/493 */
    if (orient == 0 && level >= 10) {
        level = 9;
    } else if (orient > 0 && level >= 9) {
        level = 8;
    }
    return opj_dwt_norms[orient][level];
}

/* <summary>                             */
/* Forward 9-7 wavelet transform in 2-D. */
/* </summary>                            */
OPJ_BOOL opj_dwt_encode_real(opj_tcd_t *p_tcd,
                             opj_tcd_tilecomp_t * tilec)
{
    return opj_dwt_encode_procedure(p_tcd->thread_pool, tilec,
                                    opj_dwt_encode_and_deinterleave_v_real,
                                    opj_dwt_encode_and_deinterleave_h_one_row_real);
}

/* <summary>                */
/* Get norm of 9-7 wavelet. */
/* </summary>               */
OPJ_FLOAT64 opj_dwt_getnorm_real(OPJ_UINT32 level, OPJ_UINT32 orient)
{
    /* FIXME ! This is just a band-aid to avoid a buffer overflow */
    /* but the array should really be extended up to 33 resolution levels */
    /* See https://github.com/uclouvain/openjpeg/issues/493 */
    if (orient == 0 && level >= 10) {
        level = 9;
    } else if (orient > 0 && level >= 9) {
        level = 8;
    }
    return opj_dwt_norms_real[orient][level];
}

void opj_dwt_calc_explicit_stepsizes(opj_tccp_t * tccp, OPJ_UINT32 prec)
{
    OPJ_UINT32 numbands, bandno;
    numbands = 3 * tccp->numresolutions - 2;
    for (bandno = 0; bandno < numbands; bandno++) {
        OPJ_FLOAT64 stepsize;
        OPJ_UINT32 resno, level, orient, gain;

        resno = (bandno == 0) ? 0 : ((bandno - 1) / 3 + 1);
        orient = (bandno == 0) ? 0 : ((bandno - 1) % 3 + 1);
        level = tccp->numresolutions - 1 - resno;
        gain = (tccp->qmfbid == 0) ? 0 : ((orient == 0) ? 0 : (((orient == 1) ||
                                          (orient == 2)) ? 1 : 2));
        if (tccp->qntsty == J2K_CCP_QNTSTY_NOQNT) {
            stepsize = 1.0;
        } else {
            OPJ_FLOAT64 norm = opj_dwt_getnorm_real(level, orient);
            stepsize = (1 << (gain)) / norm;
        }
        opj_dwt_encode_stepsize((OPJ_INT32) floor(stepsize * 8192.0),
                                (OPJ_INT32)(prec + gain), &tccp->stepsizes[bandno]);
    }
}

/* <summary>                             */
/* Determine maximum computed resolution level for inverse wavelet transform */
/* </summary>                            */
static OPJ_UINT32 opj_dwt_max_resolution(opj_tcd_resolution_t* OPJ_RESTRICT r,
        OPJ_UINT32 i)
{
    OPJ_UINT32 mr   = 0;
    OPJ_UINT32 w;
    while (--i) {
        ++r;
        if (mr < (w = (OPJ_UINT32)(r->x1 - r->x0))) {
            mr = w ;
        }
        if (mr < (w = (OPJ_UINT32)(r->y1 - r->y0))) {
            mr = w ;
        }
    }
    return mr ;
}

#define HVC_DWT53_MIN_JOB_AREA 65536U

#if !defined(STANDARD_SLOW_VERSION)
static INLINE OPJ_BYTE opj_dwt53_pack_gray8_scalar(OPJ_INT32 val,
        const opj_dwt_gray8_t *g)
{
    if (val < g->lo) {
        val = g->lo;
    } else if (val > g->hi) {
        val = g->hi;
    }
    return (OPJ_BYTE)((OPJ_UINT32)(val + g->add) >> g->shr);
}

static void opj_dwt53_pack_gray8_row(const OPJ_INT32* OPJ_RESTRICT src,
                                     OPJ_BYTE* OPJ_RESTRICT out,
                                     OPJ_UINT32 n,
                                     const opj_dwt_gray8_t *g)
{
    OPJ_UINT32 i;
    for (i = 0; i < n; ++i) {
        out[i] = opj_dwt53_pack_gray8_scalar(src[i], g);
    }
}

/* Advance vertical 5/3 state by one pair (updating s0_prev in place) and
 * directly pack the emitted even and odd output rows to gray8. */
static void opj_dwt53_v_emit_gray8_pair(OPJ_INT32* OPJ_RESTRICT s0_prev,
                                        const OPJ_INT32* OPJ_RESTRICT d_prev,
                                        const OPJ_INT32* OPJ_RESTRICT e_cur,
                                        const OPJ_INT32* OPJ_RESTRICT d_cur,
                                        OPJ_BYTE* OPJ_RESTRICT out_even,
                                        OPJ_BYTE* OPJ_RESTRICT out_odd,
                                        OPJ_UINT32 rw,
                                        const opj_dwt_gray8_t *g)
{
    OPJ_UINT32 i = 0;
#ifdef OPJ_SIMD_128
    const opj_simd_i32x4_t two = opj_simd_i32_splat(2);
    const opj_simd_i32x4_t lo = opj_simd_i32_splat(g->lo);
    const opj_simd_i32x4_t hi = opj_simd_i32_splat(g->hi);
    const opj_simd_i32x4_t add = opj_simd_i32_splat(g->add);
    const opj_simd_shr_t shr = opj_simd_shr_prep(g->shr);
    for (; i + 16U <= rw; i += 16U) {
        opj_simd_i32x4_t ve[4], vo[4];
        OPJ_UINT32 k;
        for (k = 0; k < 4U; ++k) {
            OPJ_UINT32 off = i + 4U * k;
            opj_simd_i32x4_t s0c = opj_simd_i32_load(s0_prev + off);
            opj_simd_i32x4_t d1c = opj_simd_i32_load(d_prev + off);
            opj_simd_i32x4_t s1n = opj_simd_i32_load(e_cur + off);
            opj_simd_i32x4_t d1n = opj_simd_i32_load(d_cur + off);
            opj_simd_i32x4_t s0n = opj_simd_i32_sub(s1n,
                                   opj_simd_i32_srai(opj_simd_i32_add(opj_simd_i32_add(d1c, d1n), two), 2));
            opj_simd_i32x4_t odd = opj_simd_i32_add(d1c,
                                   opj_simd_i32_srai(opj_simd_i32_add(s0c, s0n), 1));
            opj_simd_i32_store(s0_prev + off, s0n);
            ve[k] = opj_simd_i32_shr(opj_simd_i32_add(opj_simd_i32_clamp(s0c, lo, hi), add), shr);
            vo[k] = opj_simd_i32_shr(opj_simd_i32_add(opj_simd_i32_clamp(odd, lo, hi), add), shr);
        }
        opj_simd_store_u8x16(out_even + i, ve[0], ve[1], ve[2], ve[3]);
        opj_simd_store_u8x16(out_odd + i, vo[0], vo[1], vo[2], vo[3]);
    }
#endif
    for (; i < rw; ++i) {
        OPJ_INT32 s0c = s0_prev[i];
        OPJ_INT32 d1c = d_prev[i];
        OPJ_INT32 s0n = opj_int_sub_no_overflow(e_cur[i],
                        opj_int_add_no_overflow(opj_int_add_no_overflow(d1c, d_cur[i]), 2) >> 2);
        OPJ_INT32 odd = opj_int_add_no_overflow(d1c,
                        opj_int_add_no_overflow(s0c, s0n) >> 1);
        s0_prev[i] = s0n;
        out_even[i] = opj_dwt53_pack_gray8_scalar(s0c, g);
        out_odd[i] = opj_dwt53_pack_gray8_scalar(odd, g);
    }
}

static INLINE void opj_dwt53_h_row(OPJ_INT32* OPJ_RESTRICT dst,
                                   const OPJ_INT32* OPJ_RESTRICT a,
                                   OPJ_UINT32 row, OPJ_SIZE_T ws,
                                   OPJ_UINT32 h_sn, OPJ_UINT32 rw)
{
    const OPJ_INT32* src = a + (OPJ_SIZE_T)row * ws;
    opj_idwt53_h_cas0_to(dst, src, src + h_sn, (OPJ_INT32)rw);
}

/* Fused 2D H+V final 5/3 inverse DWT -> gray8 for row-pair band [p0, p1)
 * (0 <= p0 < p1 <= v_dn, h.cas == 0, v.cas == 0, rw >= 2, rh >= 2).
 * Reads tilec->data read-only so bands run in parallel without races. */
static void opj_dwt53_decode_2d_gray8_band(const OPJ_INT32* OPJ_RESTRICT a,
                                           OPJ_INT32* OPJ_RESTRICT scratch,
                                           OPJ_UINT32 w,
                                           OPJ_UINT32 rw,
                                           OPJ_UINT32 rh,
                                           OPJ_UINT32 h_sn,
                                           OPJ_UINT32 v_sn,
                                           OPJ_UINT32 v_dn,
                                           OPJ_UINT32 p0,
                                           OPJ_UINT32 p1,
                                           const opj_dwt_gray8_t *g)
{
    OPJ_INT32* s0_prev = scratch;
    OPJ_INT32* e_buf   = scratch + (OPJ_SIZE_T)rw;
    OPJ_INT32* d_prev  = scratch + (OPJ_SIZE_T)rw * 2U;
    OPJ_INT32* d_cur   = scratch + (OPJ_SIZE_T)rw * 3U;
    const OPJ_SIZE_T ws = (OPJ_SIZE_T)w;
    OPJ_UINT32 p, i;

    /* Decode starting pair p0 and initialize s0_prev = s0[p0]. */
    opj_dwt53_h_row(e_buf, a, p0, ws, h_sn, rw);
    opj_dwt53_h_row(d_prev, a, v_sn + p0, ws, h_sn, rw);
    if (p0 == 0U) {
        for (i = 0; i < rw; ++i) {
            s0_prev[i] = opj_int_sub_no_overflow(e_buf[i],
                         (d_prev[i] >> 1) + (d_prev[i] & 1));
        }
    } else {
        /* 1-row vertical halo from odd row p0 - 1. */
        opj_dwt53_h_row(d_cur, a, v_sn + p0 - 1U, ws, h_sn, rw);
        for (i = 0; i < rw; ++i) {
            s0_prev[i] = opj_int_sub_no_overflow(e_buf[i],
                         opj_int_add_no_overflow(opj_int_add_no_overflow(d_cur[i], d_prev[i]), 2) >> 2);
        }
    }

    for (p = p0 + 1U; p < p1; ++p) {
        OPJ_INT32* tmp_d;
        OPJ_BYTE* out_even = g->out + (OPJ_SIZE_T)(2U * (p - 1U)) * g->stride;
        OPJ_BYTE* out_odd  = out_even + g->stride;
        opj_dwt53_h_row(e_buf, a, p, ws, h_sn, rw);
        opj_dwt53_h_row(d_cur, a, v_sn + p, ws, h_sn, rw);
        opj_dwt53_v_emit_gray8_pair(s0_prev, d_prev, e_buf, d_cur,
                                    out_even, out_odd, rw, g);
        tmp_d = d_prev;
        d_prev = d_cur;
        d_cur = tmp_d;
    }

    /* Emit final pair p1 - 1 of this band (plus bottom odd row if last band). */
    {
        OPJ_BYTE* out_even = g->out + (OPJ_SIZE_T)(2U * (p1 - 1U)) * g->stride;
        OPJ_BYTE* out_odd  = out_even + g->stride;
        if (p1 < v_dn) {
            opj_dwt53_h_row(e_buf, a, p1, ws, h_sn, rw);
            opj_dwt53_h_row(d_cur, a, v_sn + p1, ws, h_sn, rw);
            opj_dwt53_v_emit_gray8_pair(s0_prev, d_prev, e_buf, d_cur,
                                        out_even, out_odd, rw, g);
        } else if (rh & 1U) {
            opj_dwt53_h_row(e_buf, a, v_dn, ws, h_sn, rw);
            for (i = 0; i < rw; ++i) {
                OPJ_INT32 s0n = opj_int_sub_no_overflow(e_buf[i],
                                (d_prev[i] >> 1) + (d_prev[i] & 1));
                d_cur[i] = opj_int_add_no_overflow(d_prev[i],
                           opj_int_add_no_overflow(s0_prev[i], s0n) >> 1);
                e_buf[i] = s0n;
            }
            opj_dwt53_pack_gray8_row(s0_prev, out_even, rw, g);
            opj_dwt53_pack_gray8_row(d_cur, out_odd, rw, g);
            opj_dwt53_pack_gray8_row(e_buf, out_odd + g->stride, rw, g);
        } else {
            for (i = 0; i < rw; ++i) {
                e_buf[i] = opj_int_add_no_overflow(d_prev[i], s0_prev[i]);
            }
            opj_dwt53_pack_gray8_row(s0_prev, out_even, rw, g);
            opj_dwt53_pack_gray8_row(e_buf, out_odd, rw, g);
        }
    }
}

typedef struct {
    const OPJ_INT32 *a;
    OPJ_INT32 *scratch;
    OPJ_UINT32 w, rw, rh, h_sn, v_sn, v_dn, p0, p1;
    opj_dwt_gray8_t g;
} opj_dwt53_decode_2d_gray8_job_t;

static void opj_dwt53_decode_2d_gray8_func(void* user_data, opj_tls_t* tls)
{
    opj_dwt53_decode_2d_gray8_job_t* job = (opj_dwt53_decode_2d_gray8_job_t*)user_data;
    (void)tls;
    opj_dwt53_decode_2d_gray8_band(job->a, job->scratch, job->w, job->rw, job->rh,
                                   job->h_sn, job->v_sn, job->v_dn,
                                   job->p0, job->p1, &job->g);
    opj_free(job);
}
#endif /* !defined(STANDARD_SLOW_VERSION) */

typedef struct {
    opj_dwt_t h;
    OPJ_UINT32 rw;
    OPJ_UINT32 w;
    OPJ_INT32 * OPJ_RESTRICT tiledp;
    OPJ_UINT32 min_j;
    OPJ_UINT32 max_j;
} opj_dwt_decode_h_job_t;

static void opj_dwt_decode_h_func(void* user_data, opj_tls_t* tls)
{
    OPJ_UINT32 j;
    opj_dwt_decode_h_job_t* job;
    (void)tls;

    job = (opj_dwt_decode_h_job_t*)user_data;
    for (j = job->min_j; j < job->max_j; j++) {
        opj_idwt53_h(&job->h, &job->tiledp[(OPJ_SIZE_T)j * job->w]);
    }

    opj_free(job);
}

typedef struct {
    opj_dwt_t v;
    OPJ_UINT32 rh;
    OPJ_UINT32 w;
    OPJ_UINT32 strip_cols;
    OPJ_INT32 * OPJ_RESTRICT tiledp;
    OPJ_UINT32 min_j;
    OPJ_UINT32 max_j;
} opj_dwt_decode_v_job_t;

static void opj_dwt53_run_v_range(const opj_dwt_t *v,
                                  OPJ_INT32 *tiledp,
                                  OPJ_SIZE_T w,
                                  OPJ_UINT32 min_j,
                                  OPJ_UINT32 max_j,
                                  OPJ_UINT32 strip_cols)
{
    OPJ_UINT32 j = min_j;
    if (v->cas == 0 && strip_cols > PARALLEL_COLS_53) {
        for (; j + strip_cols <= max_j; j += strip_cols) {
            opj_idwt53_v(v, &tiledp[j], w, (OPJ_INT32)strip_cols);
        }
    }
    for (; j + PARALLEL_COLS_53 <= max_j; j += PARALLEL_COLS_53) {
        opj_idwt53_v(v, &tiledp[j], w, PARALLEL_COLS_53);
    }
    if (j < max_j) {
        opj_idwt53_v(v, &tiledp[j], w, (OPJ_INT32)(max_j - j));
    }
}

static void opj_dwt_decode_v_func(void* user_data, opj_tls_t* tls)
{
    opj_dwt_decode_v_job_t* job;
    (void)tls;

    job = (opj_dwt_decode_v_job_t*)user_data;
    opj_dwt53_run_v_range(&job->v, job->tiledp, (OPJ_SIZE_T)job->w,
                          job->min_j, job->max_j, job->strip_cols);

    opj_free(job);
}


/* <summary>                            */
/* Inverse wavelet transform in 2-D.    */
/* </summary>                           */
static OPJ_BOOL opj_dwt_decode_tile(opj_thread_pool_t* tp,
                                    opj_tcd_tilecomp_t* tilec, OPJ_UINT32 numres,
                                    const opj_dwt_gray8_t* gray8_out,
                                    OPJ_BOOL* gray8_done)
{
    opj_dwt_t h;
    opj_dwt_t v;

    opj_tcd_resolution_t* tr = tilec->resolutions;

    OPJ_UINT32 rw = (OPJ_UINT32)(tr->x1 -
                                 tr->x0);  /* width of the resolution level computed */
    OPJ_UINT32 rh = (OPJ_UINT32)(tr->y1 -
                                 tr->y0);  /* height of the resolution level computed */

    OPJ_UINT32 w = (OPJ_UINT32)(tilec->resolutions[tilec->minimum_num_resolutions -
                                                               1].x1 -
                                tilec->resolutions[tilec->minimum_num_resolutions - 1].x0);
    const int num_threads = opj_dwt_num_threads(tp);
    OPJ_BOOL use_fused_gray8 = OPJ_FALSE;
    OPJ_UINT32 final_rw = 0U;
    OPJ_UINT32 max_h_dim = 0U, max_v_dim = 0U;
    OPJ_SIZE_T max_area = 0U;
    OPJ_UINT32 strip_cols = PARALLEL_COLS_53;
    OPJ_SIZE_T slice_ints = 0U, num_slices = 1U;
    OPJ_INT32* mem_base = NULL;

    /* Not entirely sure for the return code of w == 0 which is triggered per */
    /* https://github.com/uclouvain/openjpeg/issues/1505 */
    if (numres == 1U || w == 0) {
        return OPJ_TRUE;
    }

    {
        OPJ_UINT32 r;
#if !defined(STANDARD_SLOW_VERSION)
        const opj_tcd_resolution_t* final_tr = &tr[numres - 1U];
        const OPJ_UINT32 frw = (OPJ_UINT32)(final_tr->x1 - final_tr->x0);
        const OPJ_UINT32 frh = (OPJ_UINT32)(final_tr->y1 - final_tr->y0);
        if (gray8_out != NULL && (final_tr->x0 % 2) == 0 && (final_tr->y0 % 2) == 0 &&
                frw >= 2U && frh >= 2U) {
            use_fused_gray8 = OPJ_TRUE;
            final_rw = frw;
        }
#else
        (void)gray8_out;
        (void)gray8_done;
#endif
        for (r = 1U; r < numres; ++r) {
            const OPJ_UINT32 lrw = (OPJ_UINT32)(tr[r].x1 - tr[r].x0);
            const OPJ_UINT32 lrh = (OPJ_UINT32)(tr[r].y1 - tr[r].y0);
            const OPJ_SIZE_T area = (OPJ_SIZE_T)lrw * (OPJ_SIZE_T)lrh;
            if (area > max_area) {
                max_area = area;
            }
            if (!(use_fused_gray8 && r == numres - 1U)) {
                if (lrw > max_h_dim) {
                    max_h_dim = lrw;
                }
                if (lrh > max_v_dim) {
                    max_v_dim = lrh;
                }
            }
        }
    }

#if (defined(OPJ_DWT_SIMD_I32) || defined(__AVX2__) || defined(__AVX512F__)) && !defined(STANDARD_SLOW_VERSION)
    if (max_v_dim > 0U) {
        strip_cols = HVC_53_V_MAX_COLS;
        while (strip_cols > PARALLEL_COLS_53 &&
                (strip_cols > max_h_dim ||
                 (OPJ_SIZE_T)strip_cols * (OPJ_SIZE_T)max_v_dim > 131072U)) {
            strip_cols >>= 1U;
        }
        if (strip_cols < PARALLEL_COLS_53) {
            strip_cols = PARALLEL_COLS_53;
        }
    }
#endif

    if (max_v_dim > 0U) {
        if ((OPJ_SIZE_T)max_v_dim > SIZE_MAX / (OPJ_SIZE_T)strip_cols) {
            return OPJ_FALSE;
        }
        slice_ints = (OPJ_SIZE_T)strip_cols * (OPJ_SIZE_T)max_v_dim;
    }
    if ((OPJ_SIZE_T)max_h_dim > slice_ints) {
        slice_ints = (OPJ_SIZE_T)max_h_dim;
    }
    if (use_fused_gray8) {
        if ((OPJ_SIZE_T)final_rw > SIZE_MAX / 4U) {
            return OPJ_FALSE;
        }
        if ((OPJ_SIZE_T)final_rw * 4U > slice_ints) {
            slice_ints = (OPJ_SIZE_T)final_rw * 4U;
        }
    }
    if (slice_ints == 0U) {
        return OPJ_TRUE;
    }
    /* Keep every per-thread slice 32-byte aligned (multiple of PARALLEL_COLS_53). */
    if (slice_ints > SIZE_MAX - PARALLEL_COLS_53) {
        return OPJ_FALSE;
    }
    slice_ints = (slice_ints + PARALLEL_COLS_53 - 1U) &
                 ~((OPJ_SIZE_T)PARALLEL_COLS_53 - 1U);

    if (num_threads > 1 && max_area >= HVC_DWT53_MIN_JOB_AREA) {
        num_slices = (OPJ_SIZE_T)num_threads;
    }
    if (slice_ints > SIZE_MAX / sizeof(OPJ_INT32) / num_slices) {
        return OPJ_FALSE;
    }
    mem_base = (OPJ_INT32*)opj_aligned_32_malloc(num_slices * slice_ints *
                                                 sizeof(OPJ_INT32));
    if (!mem_base) {
        return OPJ_FALSE;
    }
    h.mem = mem_base;
    v.mem = mem_base;

    while (--numres) {
        OPJ_INT32 * OPJ_RESTRICT tiledp = tilec->data;
        OPJ_UINT32 j;

        ++tr;
        h.sn = (OPJ_INT32)rw;
        v.sn = (OPJ_INT32)rh;

        rw = (OPJ_UINT32)(tr->x1 - tr->x0);
        rh = (OPJ_UINT32)(tr->y1 - tr->y0);

        h.dn = (OPJ_INT32)(rw - (OPJ_UINT32)h.sn);
        h.cas = tr->x0 % 2;
        v.dn = (OPJ_INT32)(rh - (OPJ_UINT32)v.sn);
        v.cas = tr->y0 % 2;

#if !defined(STANDARD_SLOW_VERSION)
        if (numres == 1U && use_fused_gray8) {
            opj_dwt_gray8_t g8_level = *gray8_out;
            const OPJ_UINT32 v_dn = (OPJ_UINT32)v.dn;
            OPJ_UINT32 num_jobs = 1U;
            g8_level.stride = (OPJ_SIZE_T)rw;
            if (num_slices > 1U && v_dn >= 8U &&
                    (OPJ_SIZE_T)rw * (OPJ_SIZE_T)rh >= HVC_DWT53_MIN_JOB_AREA) {
                num_jobs = (OPJ_UINT32)num_slices;
                if (num_jobs > v_dn / 4U) {
                    num_jobs = v_dn / 4U;
                }
            }
            if (num_jobs <= 1U) {
                opj_dwt53_decode_2d_gray8_band(tiledp, mem_base, w, rw, rh,
                                               (OPJ_UINT32)h.sn, (OPJ_UINT32)v.sn,
                                               v_dn, 0U, v_dn, &g8_level);
            } else {
                for (j = 0; j < num_jobs; ++j) {
                    opj_dwt53_decode_2d_gray8_job_t* job =
                        (opj_dwt53_decode_2d_gray8_job_t*)opj_malloc(sizeof(*job));
                    if (!job) {
                        opj_thread_pool_wait_completion(tp, 0);
                        opj_aligned_free(mem_base);
                        return OPJ_FALSE;
                    }
                    job->a = tiledp;
                    job->scratch = mem_base + (OPJ_SIZE_T)j * slice_ints;
                    job->w = w;
                    job->rw = rw;
                    job->rh = rh;
                    job->h_sn = (OPJ_UINT32)h.sn;
                    job->v_sn = (OPJ_UINT32)v.sn;
                    job->v_dn = v_dn;
                    job->p0 = (OPJ_UINT32)(((OPJ_UINT64)v_dn * j) / num_jobs);
                    job->p1 = (OPJ_UINT32)(((OPJ_UINT64)v_dn * (j + 1U)) / num_jobs);
                    job->g = g8_level;
                    if (!opj_thread_pool_submit_job(tp, opj_dwt53_decode_2d_gray8_func, job)) {
                        opj_free(job);
                        opj_thread_pool_wait_completion(tp, 0);
                        opj_aligned_free(mem_base);
                        return OPJ_FALSE;
                    }
                }
                opj_thread_pool_wait_completion(tp, 0);
            }
            if (gray8_done != NULL) {
                *gray8_done = OPJ_TRUE;
            }
            break;
        }
#endif

        if (num_slices <= 1U || rh < 16U ||
                (OPJ_SIZE_T)rw * (OPJ_SIZE_T)rh < HVC_DWT53_MIN_JOB_AREA) {
            for (j = 0; j < rh; ++j) {
                opj_idwt53_h(&h, &tiledp[(OPJ_SIZE_T)j * w]);
            }
        } else {
            OPJ_UINT32 num_jobs = (OPJ_UINT32)num_slices;
            if (rh < num_jobs) {
                num_jobs = rh;
            }
            for (j = 0; j < num_jobs; j++) {
                opj_dwt_decode_h_job_t* job;

                job = (opj_dwt_decode_h_job_t*) opj_malloc(sizeof(opj_dwt_decode_h_job_t));
                if (!job) {
                    opj_thread_pool_wait_completion(tp, 0);
                    opj_aligned_free(mem_base);
                    return OPJ_FALSE;
                }
                job->h = h;
                job->h.mem = mem_base + (OPJ_SIZE_T)j * slice_ints;
                job->rw = rw;
                job->w = w;
                job->tiledp = tiledp;
                job->min_j = (OPJ_UINT32)(((OPJ_UINT64)rh * j) / num_jobs);
                job->max_j = (OPJ_UINT32)(((OPJ_UINT64)rh * (j + 1U)) / num_jobs);
                if (!opj_thread_pool_submit_job(tp, opj_dwt_decode_h_func, job)) {
                    opj_free(job);
                    opj_thread_pool_wait_completion(tp, 0);
                    opj_aligned_free(mem_base);
                    return OPJ_FALSE;
                }
            }
            opj_thread_pool_wait_completion(tp, 0);
        }

        if (num_slices <= 1U || rw < 2U * PARALLEL_COLS_53 ||
                (OPJ_SIZE_T)rw * (OPJ_SIZE_T)rh < HVC_DWT53_MIN_JOB_AREA) {
            opj_dwt53_run_v_range(&v, tiledp, (OPJ_SIZE_T)w, 0U, rw, strip_cols);
        } else {
            const OPJ_UINT32 align = (v.cas == 0 && rw >= 2U * strip_cols) ?
                                     strip_cols : PARALLEL_COLS_53;
            OPJ_UINT32 num_blocks = (rw + align - 1U) / align;
            OPJ_UINT32 num_jobs = (OPJ_UINT32)num_slices;
            if (num_blocks < num_jobs) {
                num_jobs = num_blocks;
            }
            for (j = 0; j < num_jobs; j++) {
                opj_dwt_decode_v_job_t* job;
                OPJ_UINT32 b0 = (OPJ_UINT32)(((OPJ_UINT64)num_blocks * j) / num_jobs);
                OPJ_UINT32 b1 = (OPJ_UINT32)(((OPJ_UINT64)num_blocks * (j + 1U)) / num_jobs);
                OPJ_UINT32 min_j = b0 * align;
                OPJ_UINT32 max_j = (j == num_jobs - 1U) ? rw : (b1 * align);
                if (max_j > rw) {
                    max_j = rw;
                }
                if (min_j >= max_j) {
                    continue;
                }

                job = (opj_dwt_decode_v_job_t*) opj_malloc(sizeof(opj_dwt_decode_v_job_t));
                if (!job) {
                    opj_thread_pool_wait_completion(tp, 0);
                    opj_aligned_free(mem_base);
                    return OPJ_FALSE;
                }
                job->v = v;
                job->v.mem = mem_base + (OPJ_SIZE_T)j * slice_ints;
                job->rh = rh;
                job->w = w;
                job->strip_cols = strip_cols;
                job->tiledp = tiledp;
                job->min_j = min_j;
                job->max_j = max_j;
                if (!opj_thread_pool_submit_job(tp, opj_dwt_decode_v_func, job)) {
                    opj_free(job);
                    opj_thread_pool_wait_completion(tp, 0);
                    opj_aligned_free(mem_base);
                    return OPJ_FALSE;
                }
            }
            opj_thread_pool_wait_completion(tp, 0);
        }
    }
    opj_aligned_free(mem_base);
    return OPJ_TRUE;
}

static void opj_dwt_interleave_partial_h(OPJ_INT32 *dest,
        OPJ_INT32 cas,
        opj_sparse_array_int32_t* sa,
        OPJ_UINT32 sa_line,
        OPJ_UINT32 sn,
        OPJ_UINT32 win_l_x0,
        OPJ_UINT32 win_l_x1,
        OPJ_UINT32 win_h_x0,
        OPJ_UINT32 win_h_x1)
{
    OPJ_BOOL ret;
    ret = opj_sparse_array_int32_read(sa,
                                      win_l_x0, sa_line,
                                      win_l_x1, sa_line + 1,
                                      dest + cas + 2 * win_l_x0,
                                      2, 0, OPJ_TRUE);
    assert(ret);
    ret = opj_sparse_array_int32_read(sa,
                                      sn + win_h_x0, sa_line,
                                      sn + win_h_x1, sa_line + 1,
                                      dest + 1 - cas + 2 * win_h_x0,
                                      2, 0, OPJ_TRUE);
    assert(ret);
    OPJ_UNUSED(ret);
}


static void opj_dwt_interleave_partial_v(OPJ_INT32 *dest,
        OPJ_INT32 cas,
        opj_sparse_array_int32_t* sa,
        OPJ_UINT32 sa_col,
        OPJ_UINT32 nb_cols,
        OPJ_UINT32 sn,
        OPJ_UINT32 win_l_y0,
        OPJ_UINT32 win_l_y1,
        OPJ_UINT32 win_h_y0,
        OPJ_UINT32 win_h_y1)
{
    OPJ_BOOL ret;
    ret  = opj_sparse_array_int32_read(sa,
                                       sa_col, win_l_y0,
                                       sa_col + nb_cols, win_l_y1,
                                       dest + cas * 4 + 2 * 4 * win_l_y0,
                                       1, 2 * 4, OPJ_TRUE);
    assert(ret);
    ret = opj_sparse_array_int32_read(sa,
                                      sa_col, sn + win_h_y0,
                                      sa_col + nb_cols, sn + win_h_y1,
                                      dest + (1 - cas) * 4 + 2 * 4 * win_h_y0,
                                      1, 2 * 4, OPJ_TRUE);
    assert(ret);
    OPJ_UNUSED(ret);
}

static void opj_dwt_decode_partial_1(OPJ_INT32 *a, OPJ_INT32 dn, OPJ_INT32 sn,
                                     OPJ_INT32 cas,
                                     OPJ_INT32 win_l_x0,
                                     OPJ_INT32 win_l_x1,
                                     OPJ_INT32 win_h_x0,
                                     OPJ_INT32 win_h_x1)
{
    OPJ_INT32 i;

    if (!cas) {
        if ((dn > 0) || (sn > 1)) { /* NEW :  CASE ONE ELEMENT */

            /* Naive version is :
            for (i = win_l_x0; i < i_max; i++) {
                OPJ_S(i) -= (OPJ_D_(i - 1) + OPJ_D_(i) + 2) >> 2;
            }
            for (i = win_h_x0; i < win_h_x1; i++) {
                OPJ_D(i) += (OPJ_S_(i) + OPJ_S_(i + 1)) >> 1;
            }
            but the compiler doesn't manage to unroll it to avoid bound
            checking in OPJ_S_ and OPJ_D_ macros
            */

            i = win_l_x0;
            if (i < win_l_x1) {
                OPJ_INT32 i_max;

                /* Left-most case */
                OPJ_S(i) -= (OPJ_D_(i - 1) + OPJ_D_(i) + 2) >> 2;
                i ++;

                i_max = win_l_x1;
                if (i_max > dn) {
                    i_max = dn;
                }
                for (; i < i_max; i++) {
                    /* No bound checking */
                    OPJ_S(i) -= (OPJ_D(i - 1) + OPJ_D(i) + 2) >> 2;
                }
                for (; i < win_l_x1; i++) {
                    /* Right-most case */
                    OPJ_S(i) -= (OPJ_D_(i - 1) + OPJ_D_(i) + 2) >> 2;
                }
            }

            i = win_h_x0;
            if (i < win_h_x1) {
                OPJ_INT32 i_max = win_h_x1;
                if (i_max >= sn) {
                    i_max = sn - 1;
                }
                for (; i < i_max; i++) {
                    /* No bound checking */
                    OPJ_D(i) += (OPJ_S(i) + OPJ_S(i + 1)) >> 1;
                }
                for (; i < win_h_x1; i++) {
                    /* Right-most case */
                    OPJ_D(i) += (OPJ_S_(i) + OPJ_S_(i + 1)) >> 1;
                }
            }
        }
    } else {
        if (!sn  && dn == 1) {        /* NEW :  CASE ONE ELEMENT */
            OPJ_S(0) /= 2;
        } else {
            for (i = win_l_x0; i < win_l_x1; i++) {
                OPJ_D(i) = opj_int_sub_no_overflow(OPJ_D(i),
                                                   opj_int_add_no_overflow(opj_int_add_no_overflow(OPJ_SS_(i), OPJ_SS_(i + 1)),
                                                           2) >> 2);
            }
            for (i = win_h_x0; i < win_h_x1; i++) {
                OPJ_S(i) = opj_int_add_no_overflow(OPJ_S(i),
                                                   opj_int_add_no_overflow(OPJ_DD_(i), OPJ_DD_(i - 1)) >> 1);
            }
        }
    }
}

#define OPJ_S_off(i,off) a[(OPJ_UINT32)(i)*2*4+off]
#define OPJ_D_off(i,off) a[(1+(OPJ_UINT32)(i)*2)*4+off]
#define OPJ_S__off(i,off) ((i)<0?OPJ_S_off(0,off):((i)>=sn?OPJ_S_off(sn-1,off):OPJ_S_off(i,off)))
#define OPJ_D__off(i,off) ((i)<0?OPJ_D_off(0,off):((i)>=dn?OPJ_D_off(dn-1,off):OPJ_D_off(i,off)))
#define OPJ_SS__off(i,off) ((i)<0?OPJ_S_off(0,off):((i)>=dn?OPJ_S_off(dn-1,off):OPJ_S_off(i,off)))
#define OPJ_DD__off(i,off) ((i)<0?OPJ_D_off(0,off):((i)>=sn?OPJ_D_off(sn-1,off):OPJ_D_off(i,off)))

static void opj_dwt_decode_partial_1_parallel(OPJ_INT32 *a,
        OPJ_UINT32 nb_cols,
        OPJ_INT32 dn, OPJ_INT32 sn,
        OPJ_INT32 cas,
        OPJ_INT32 win_l_x0,
        OPJ_INT32 win_l_x1,
        OPJ_INT32 win_h_x0,
        OPJ_INT32 win_h_x1)
{
    OPJ_INT32 i;
    OPJ_UINT32 off;

    (void)nb_cols;

    if (!cas) {
        if ((dn > 0) || (sn > 1)) { /* NEW :  CASE ONE ELEMENT */

            /* Naive version is :
            for (i = win_l_x0; i < i_max; i++) {
                OPJ_S(i) -= (OPJ_D_(i - 1) + OPJ_D_(i) + 2) >> 2;
            }
            for (i = win_h_x0; i < win_h_x1; i++) {
                OPJ_D(i) += (OPJ_S_(i) + OPJ_S_(i + 1)) >> 1;
            }
            but the compiler doesn't manage to unroll it to avoid bound
            checking in OPJ_S_ and OPJ_D_ macros
            */

            i = win_l_x0;
            if (i < win_l_x1) {
                OPJ_INT32 i_max;

                /* Left-most case */
                for (off = 0; off < 4; off++) {
                    OPJ_S_off(i, off) -= (OPJ_D__off(i - 1, off) + OPJ_D__off(i, off) + 2) >> 2;
                }
                i ++;

                i_max = win_l_x1;
                if (i_max > dn) {
                    i_max = dn;
                }

#ifdef OPJ_DWT_SIMD_I32
                if (i + 1 < i_max) {
                    const __m128i two = _mm_set1_epi32(2);
                    __m128i Dm1 = _mm_load_si128((__m128i * const)(a + 4 + (i - 1) * 8));
                    for (; i + 1 < i_max; i += 2) {
                        /* No bound checking */
                        __m128i S = _mm_load_si128((__m128i * const)(a + i * 8));
                        __m128i D = _mm_load_si128((__m128i * const)(a + 4 + i * 8));
                        __m128i S1 = _mm_load_si128((__m128i * const)(a + (i + 1) * 8));
                        __m128i D1 = _mm_load_si128((__m128i * const)(a + 4 + (i + 1) * 8));
                        S = _mm_sub_epi32(S,
                                          _mm_srai_epi32(_mm_add_epi32(_mm_add_epi32(Dm1, D), two), 2));
                        S1 = _mm_sub_epi32(S1,
                                           _mm_srai_epi32(_mm_add_epi32(_mm_add_epi32(D, D1), two), 2));
                        _mm_store_si128((__m128i*)(a + i * 8), S);
                        _mm_store_si128((__m128i*)(a + (i + 1) * 8), S1);
                        Dm1 = D1;
                    }
                }
#endif

                for (; i < i_max; i++) {
                    /* No bound checking */
                    for (off = 0; off < 4; off++) {
                        OPJ_S_off(i, off) -= (OPJ_D_off(i - 1, off) + OPJ_D_off(i, off) + 2) >> 2;
                    }
                }
                for (; i < win_l_x1; i++) {
                    /* Right-most case */
                    for (off = 0; off < 4; off++) {
                        OPJ_S_off(i, off) -= (OPJ_D__off(i - 1, off) + OPJ_D__off(i, off) + 2) >> 2;
                    }
                }
            }

            i = win_h_x0;
            if (i < win_h_x1) {
                OPJ_INT32 i_max = win_h_x1;
                if (i_max >= sn) {
                    i_max = sn - 1;
                }

#ifdef OPJ_DWT_SIMD_I32
                if (i + 1 < i_max) {
                    __m128i S =  _mm_load_si128((__m128i * const)(a + i * 8));
                    for (; i + 1 < i_max; i += 2) {
                        /* No bound checking */
                        __m128i D = _mm_load_si128((__m128i * const)(a + 4 + i * 8));
                        __m128i S1 = _mm_load_si128((__m128i * const)(a + (i + 1) * 8));
                        __m128i D1 = _mm_load_si128((__m128i * const)(a + 4 + (i + 1) * 8));
                        __m128i S2 = _mm_load_si128((__m128i * const)(a + (i + 2) * 8));
                        D = _mm_add_epi32(D, _mm_srai_epi32(_mm_add_epi32(S, S1), 1));
                        D1 = _mm_add_epi32(D1, _mm_srai_epi32(_mm_add_epi32(S1, S2), 1));
                        _mm_store_si128((__m128i*)(a + 4 + i * 8), D);
                        _mm_store_si128((__m128i*)(a + 4 + (i + 1) * 8), D1);
                        S = S2;
                    }
                }
#endif

                for (; i < i_max; i++) {
                    /* No bound checking */
                    for (off = 0; off < 4; off++) {
                        OPJ_D_off(i, off) += (OPJ_S_off(i, off) + OPJ_S_off(i + 1, off)) >> 1;
                    }
                }
                for (; i < win_h_x1; i++) {
                    /* Right-most case */
                    for (off = 0; off < 4; off++) {
                        OPJ_D_off(i, off) += (OPJ_S__off(i, off) + OPJ_S__off(i + 1, off)) >> 1;
                    }
                }
            }
        }
    } else {
        if (!sn  && dn == 1) {        /* NEW :  CASE ONE ELEMENT */
            for (off = 0; off < 4; off++) {
                OPJ_S_off(0, off) /= 2;
            }
        } else {
            for (i = win_l_x0; i < win_l_x1; i++) {
                for (off = 0; off < 4; off++) {
                    OPJ_D_off(i, off) = opj_int_sub_no_overflow(
                                            OPJ_D_off(i, off),
                                            opj_int_add_no_overflow(
                                                opj_int_add_no_overflow(OPJ_SS__off(i, off), OPJ_SS__off(i + 1, off)), 2) >> 2);
                }
            }
            for (i = win_h_x0; i < win_h_x1; i++) {
                for (off = 0; off < 4; off++) {
                    OPJ_S_off(i, off) = opj_int_add_no_overflow(
                                            OPJ_S_off(i, off),
                                            opj_int_add_no_overflow(OPJ_DD__off(i, off), OPJ_DD__off(i - 1, off)) >> 1);
                }
            }
        }
    }
}

static void opj_dwt_get_band_coordinates(opj_tcd_tilecomp_t* tilec,
        OPJ_UINT32 resno,
        OPJ_UINT32 bandno,
        OPJ_UINT32 tcx0,
        OPJ_UINT32 tcy0,
        OPJ_UINT32 tcx1,
        OPJ_UINT32 tcy1,
        OPJ_UINT32* tbx0,
        OPJ_UINT32* tby0,
        OPJ_UINT32* tbx1,
        OPJ_UINT32* tby1)
{
    /* Compute number of decomposition for this band. See table F-1 */
    OPJ_UINT32 nb = (resno == 0) ?
                    tilec->numresolutions - 1 :
                    tilec->numresolutions - resno;
    /* Map above tile-based coordinates to sub-band-based coordinates per */
    /* equation B-15 of the standard */
    OPJ_UINT32 x0b = bandno & 1;
    OPJ_UINT32 y0b = bandno >> 1;
    if (tbx0) {
        *tbx0 = (nb == 0) ? tcx0 :
                (tcx0 <= (1U << (nb - 1)) * x0b) ? 0 :
                opj_uint_ceildivpow2(tcx0 - (1U << (nb - 1)) * x0b, nb);
    }
    if (tby0) {
        *tby0 = (nb == 0) ? tcy0 :
                (tcy0 <= (1U << (nb - 1)) * y0b) ? 0 :
                opj_uint_ceildivpow2(tcy0 - (1U << (nb - 1)) * y0b, nb);
    }
    if (tbx1) {
        *tbx1 = (nb == 0) ? tcx1 :
                (tcx1 <= (1U << (nb - 1)) * x0b) ? 0 :
                opj_uint_ceildivpow2(tcx1 - (1U << (nb - 1)) * x0b, nb);
    }
    if (tby1) {
        *tby1 = (nb == 0) ? tcy1 :
                (tcy1 <= (1U << (nb - 1)) * y0b) ? 0 :
                opj_uint_ceildivpow2(tcy1 - (1U << (nb - 1)) * y0b, nb);
    }
}

static void opj_dwt_segment_grow(OPJ_UINT32 filter_width,
                                 OPJ_UINT32 max_size,
                                 OPJ_UINT32* start,
                                 OPJ_UINT32* end)
{
    *start = opj_uint_subs(*start, filter_width);
    *end = opj_uint_adds(*end, filter_width);
    *end = opj_uint_min(*end, max_size);
}


static opj_sparse_array_int32_t* opj_dwt_init_sparse_array(
    opj_tcd_tilecomp_t* tilec,
    OPJ_UINT32 numres)
{
    opj_tcd_resolution_t* tr_max = &(tilec->resolutions[numres - 1]);
    OPJ_UINT32 w = (OPJ_UINT32)(tr_max->x1 - tr_max->x0);
    OPJ_UINT32 h = (OPJ_UINT32)(tr_max->y1 - tr_max->y0);
    OPJ_UINT32 resno, bandno, precno, cblkno;
    opj_sparse_array_int32_t* sa = opj_sparse_array_int32_create(
                                       w, h, opj_uint_min(w, 64), opj_uint_min(h, 64));
    if (sa == NULL) {
        return NULL;
    }

    for (resno = 0; resno < numres; ++resno) {
        opj_tcd_resolution_t* res = &tilec->resolutions[resno];

        for (bandno = 0; bandno < res->numbands; ++bandno) {
            opj_tcd_band_t* band = &res->bands[bandno];

            for (precno = 0; precno < res->numprecincts; ++precno) {
                opj_tcd_precinct_t* precinct = &band->precincts[precno];
                for (cblkno = 0; cblkno < precinct->cw * precinct->ch; ++cblkno) {
                    opj_tcd_cblk_dec_t* cblk = &precinct->cblks.dec[cblkno];
                    if (cblk->decoded_data != NULL) {
                        OPJ_UINT32 x = (OPJ_UINT32)(cblk->x0 - band->x0);
                        OPJ_UINT32 y = (OPJ_UINT32)(cblk->y0 - band->y0);
                        OPJ_UINT32 cblk_w = (OPJ_UINT32)(cblk->x1 - cblk->x0);
                        OPJ_UINT32 cblk_h = (OPJ_UINT32)(cblk->y1 - cblk->y0);

                        if (band->bandno & 1) {
                            opj_tcd_resolution_t* pres = &tilec->resolutions[resno - 1];
                            x += (OPJ_UINT32)(pres->x1 - pres->x0);
                        }
                        if (band->bandno & 2) {
                            opj_tcd_resolution_t* pres = &tilec->resolutions[resno - 1];
                            y += (OPJ_UINT32)(pres->y1 - pres->y0);
                        }

                        if (!opj_sparse_array_int32_write(sa, x, y,
                                                          x + cblk_w, y + cblk_h,
                                                          cblk->decoded_data,
                                                          1, cblk_w, OPJ_TRUE)) {
                            opj_sparse_array_int32_free(sa);
                            return NULL;
                        }
                    }
                }
            }
        }
    }

    return sa;
}


static OPJ_BOOL opj_dwt_decode_partial_tile(
    opj_tcd_tilecomp_t* tilec,
    OPJ_UINT32 numres)
{
    opj_sparse_array_int32_t* sa;
    opj_dwt_t h;
    opj_dwt_t v;
    OPJ_UINT32 resno;
    /* This value matches the maximum left/right extension given in tables */
    /* F.2 and F.3 of the standard. */
    const OPJ_UINT32 filter_width = 2U;

    opj_tcd_resolution_t* tr = tilec->resolutions;
    opj_tcd_resolution_t* tr_max = &(tilec->resolutions[numres - 1]);

    OPJ_UINT32 rw = (OPJ_UINT32)(tr->x1 -
                                 tr->x0);  /* width of the resolution level computed */
    OPJ_UINT32 rh = (OPJ_UINT32)(tr->y1 -
                                 tr->y0);  /* height of the resolution level computed */

    OPJ_SIZE_T h_mem_size;

    /* Compute the intersection of the area of interest, expressed in tile coordinates */
    /* with the tile coordinates */
    OPJ_UINT32 win_tcx0 = tilec->win_x0;
    OPJ_UINT32 win_tcy0 = tilec->win_y0;
    OPJ_UINT32 win_tcx1 = tilec->win_x1;
    OPJ_UINT32 win_tcy1 = tilec->win_y1;

    if (tr_max->x0 == tr_max->x1 || tr_max->y0 == tr_max->y1) {
        return OPJ_TRUE;
    }

    sa = opj_dwt_init_sparse_array(tilec, numres);
    if (sa == NULL) {
        return OPJ_FALSE;
    }

    if (numres == 1U) {
        OPJ_BOOL ret = opj_sparse_array_int32_read(sa,
                       tr_max->win_x0 - (OPJ_UINT32)tr_max->x0,
                       tr_max->win_y0 - (OPJ_UINT32)tr_max->y0,
                       tr_max->win_x1 - (OPJ_UINT32)tr_max->x0,
                       tr_max->win_y1 - (OPJ_UINT32)tr_max->y0,
                       tilec->data_win,
                       1, tr_max->win_x1 - tr_max->win_x0,
                       OPJ_TRUE);
        assert(ret);
        OPJ_UNUSED(ret);
        opj_sparse_array_int32_free(sa);
        return OPJ_TRUE;
    }
    h_mem_size = opj_dwt_max_resolution(tr, numres);
    /* overflow check */
    /* in vertical pass, we process 4 columns at a time */
    if (h_mem_size > (SIZE_MAX / (4 * sizeof(OPJ_INT32)))) {
        /* FIXME event manager error callback */
        opj_sparse_array_int32_free(sa);
        return OPJ_FALSE;
    }

    h_mem_size *= 4 * sizeof(OPJ_INT32);
    h.mem = (OPJ_INT32*)opj_aligned_32_malloc(h_mem_size);
    if (! h.mem) {
        /* FIXME event manager error callback */
        opj_sparse_array_int32_free(sa);
        return OPJ_FALSE;
    }
    memset(h.mem, 0, h_mem_size);

    v.mem = h.mem;

    for (resno = 1; resno < numres; resno ++) {
        OPJ_UINT32 i, j;
        /* Window of interest subband-based coordinates */
        OPJ_UINT32 win_ll_x0, win_ll_y0, win_ll_x1, win_ll_y1;
        OPJ_UINT32 win_hl_x0, win_hl_x1;
        OPJ_UINT32 win_lh_y0, win_lh_y1;
        /* Window of interest tile-resolution-based coordinates */
        OPJ_UINT32 win_tr_x0, win_tr_x1, win_tr_y0, win_tr_y1;
        /* Tile-resolution subband-based coordinates */
        OPJ_UINT32 tr_ll_x0, tr_ll_y0, tr_hl_x0, tr_lh_y0;

        ++tr;

        h.sn = (OPJ_INT32)rw;
        v.sn = (OPJ_INT32)rh;

        rw = (OPJ_UINT32)(tr->x1 - tr->x0);
        rh = (OPJ_UINT32)(tr->y1 - tr->y0);

        h.dn = (OPJ_INT32)(rw - (OPJ_UINT32)h.sn);
        h.cas = tr->x0 % 2;

        v.dn = (OPJ_INT32)(rh - (OPJ_UINT32)v.sn);
        v.cas = tr->y0 % 2;

        /* Get the subband coordinates for the window of interest */
        /* LL band */
        opj_dwt_get_band_coordinates(tilec, resno, 0,
                                     win_tcx0, win_tcy0, win_tcx1, win_tcy1,
                                     &win_ll_x0, &win_ll_y0,
                                     &win_ll_x1, &win_ll_y1);

        /* HL band */
        opj_dwt_get_band_coordinates(tilec, resno, 1,
                                     win_tcx0, win_tcy0, win_tcx1, win_tcy1,
                                     &win_hl_x0, NULL, &win_hl_x1, NULL);

        /* LH band */
        opj_dwt_get_band_coordinates(tilec, resno, 2,
                                     win_tcx0, win_tcy0, win_tcx1, win_tcy1,
                                     NULL, &win_lh_y0, NULL, &win_lh_y1);

        /* Beware: band index for non-LL0 resolution are 0=HL, 1=LH and 2=HH */
        tr_ll_x0 = (OPJ_UINT32)tr->bands[1].x0;
        tr_ll_y0 = (OPJ_UINT32)tr->bands[0].y0;
        tr_hl_x0 = (OPJ_UINT32)tr->bands[0].x0;
        tr_lh_y0 = (OPJ_UINT32)tr->bands[1].y0;

        /* Subtract the origin of the bands for this tile, to the subwindow */
        /* of interest band coordinates, so as to get them relative to the */
        /* tile */
        win_ll_x0 = opj_uint_subs(win_ll_x0, tr_ll_x0);
        win_ll_y0 = opj_uint_subs(win_ll_y0, tr_ll_y0);
        win_ll_x1 = opj_uint_subs(win_ll_x1, tr_ll_x0);
        win_ll_y1 = opj_uint_subs(win_ll_y1, tr_ll_y0);
        win_hl_x0 = opj_uint_subs(win_hl_x0, tr_hl_x0);
        win_hl_x1 = opj_uint_subs(win_hl_x1, tr_hl_x0);
        win_lh_y0 = opj_uint_subs(win_lh_y0, tr_lh_y0);
        win_lh_y1 = opj_uint_subs(win_lh_y1, tr_lh_y0);

        opj_dwt_segment_grow(filter_width, (OPJ_UINT32)h.sn, &win_ll_x0, &win_ll_x1);
        opj_dwt_segment_grow(filter_width, (OPJ_UINT32)h.dn, &win_hl_x0, &win_hl_x1);

        opj_dwt_segment_grow(filter_width, (OPJ_UINT32)v.sn, &win_ll_y0, &win_ll_y1);
        opj_dwt_segment_grow(filter_width, (OPJ_UINT32)v.dn, &win_lh_y0, &win_lh_y1);

        /* Compute the tile-resolution-based coordinates for the window of interest */
        if (h.cas == 0) {
            win_tr_x0 = opj_uint_min(2 * win_ll_x0, 2 * win_hl_x0 + 1);
            win_tr_x1 = opj_uint_min(opj_uint_max(2 * win_ll_x1, 2 * win_hl_x1 + 1), rw);
        } else {
            win_tr_x0 = opj_uint_min(2 * win_hl_x0, 2 * win_ll_x0 + 1);
            win_tr_x1 = opj_uint_min(opj_uint_max(2 * win_hl_x1, 2 * win_ll_x1 + 1), rw);
        }

        if (v.cas == 0) {
            win_tr_y0 = opj_uint_min(2 * win_ll_y0, 2 * win_lh_y0 + 1);
            win_tr_y1 = opj_uint_min(opj_uint_max(2 * win_ll_y1, 2 * win_lh_y1 + 1), rh);
        } else {
            win_tr_y0 = opj_uint_min(2 * win_lh_y0, 2 * win_ll_y0 + 1);
            win_tr_y1 = opj_uint_min(opj_uint_max(2 * win_lh_y1, 2 * win_ll_y1 + 1), rh);
        }

        for (j = 0; j < rh; ++j) {
            if ((j >= win_ll_y0 && j < win_ll_y1) ||
                    (j >= win_lh_y0 + (OPJ_UINT32)v.sn && j < win_lh_y1 + (OPJ_UINT32)v.sn)) {

                /* Avoids dwt.c:1584:44 (in opj_dwt_decode_partial_1): runtime error: */
                /* signed integer overflow: -1094795586 + -1094795586 cannot be represented in type 'int' */
                /* on opj_decompress -i  ../../openjpeg/MAPA.jp2 -o out.tif -d 0,0,256,256 */
                /* This is less extreme than memsetting the whole buffer to 0 */
                /* although we could potentially do better with better handling of edge conditions */
                if (win_tr_x1 >= 1 && win_tr_x1 < rw) {
                    h.mem[win_tr_x1 - 1] = 0;
                }
                if (win_tr_x1 < rw) {
                    h.mem[win_tr_x1] = 0;
                }

                opj_dwt_interleave_partial_h(h.mem,
                                             h.cas,
                                             sa,
                                             j,
                                             (OPJ_UINT32)h.sn,
                                             win_ll_x0,
                                             win_ll_x1,
                                             win_hl_x0,
                                             win_hl_x1);
                opj_dwt_decode_partial_1(h.mem, h.dn, h.sn, h.cas,
                                         (OPJ_INT32)win_ll_x0,
                                         (OPJ_INT32)win_ll_x1,
                                         (OPJ_INT32)win_hl_x0,
                                         (OPJ_INT32)win_hl_x1);
                if (!opj_sparse_array_int32_write(sa,
                                                  win_tr_x0, j,
                                                  win_tr_x1, j + 1,
                                                  h.mem + win_tr_x0,
                                                  1, 0, OPJ_TRUE)) {
                    /* FIXME event manager error callback */
                    opj_sparse_array_int32_free(sa);
                    opj_aligned_free(h.mem);
                    return OPJ_FALSE;
                }
            }
        }

        for (i = win_tr_x0; i < win_tr_x1;) {
            OPJ_UINT32 nb_cols = opj_uint_min(4U, win_tr_x1 - i);
            opj_dwt_interleave_partial_v(v.mem,
                                         v.cas,
                                         sa,
                                         i,
                                         nb_cols,
                                         (OPJ_UINT32)v.sn,
                                         win_ll_y0,
                                         win_ll_y1,
                                         win_lh_y0,
                                         win_lh_y1);
            opj_dwt_decode_partial_1_parallel(v.mem, nb_cols, v.dn, v.sn, v.cas,
                                              (OPJ_INT32)win_ll_y0,
                                              (OPJ_INT32)win_ll_y1,
                                              (OPJ_INT32)win_lh_y0,
                                              (OPJ_INT32)win_lh_y1);
            if (!opj_sparse_array_int32_write(sa,
                                              i, win_tr_y0,
                                              i + nb_cols, win_tr_y1,
                                              v.mem + 4 * win_tr_y0,
                                              1, 4, OPJ_TRUE)) {
                /* FIXME event manager error callback */
                opj_sparse_array_int32_free(sa);
                opj_aligned_free(h.mem);
                return OPJ_FALSE;
            }

            i += nb_cols;
        }
    }
    opj_aligned_free(h.mem);

    {
        OPJ_BOOL ret = opj_sparse_array_int32_read(sa,
                       tr_max->win_x0 - (OPJ_UINT32)tr_max->x0,
                       tr_max->win_y0 - (OPJ_UINT32)tr_max->y0,
                       tr_max->win_x1 - (OPJ_UINT32)tr_max->x0,
                       tr_max->win_y1 - (OPJ_UINT32)tr_max->y0,
                       tilec->data_win,
                       1, tr_max->win_x1 - tr_max->win_x0,
                       OPJ_TRUE);
        assert(ret);
        OPJ_UNUSED(ret);
    }
    opj_sparse_array_int32_free(sa);
    return OPJ_TRUE;
}

/* Transpose four contiguous samples from four rows without scalar gathers.
 * Strides are in floats; bitwise SIMD shuffles preserve exact coefficients. */
#if defined(__wasm_simd128__)
static INLINE void opj_dwt_transpose4_vecs(v128_t a, v128_t b, v128_t c, v128_t d,
        v128_t *o0, v128_t *o1, v128_t *o2, v128_t *o3)
{
    v128_t ab0 = wasm_i32x4_shuffle(a, b, 0, 4, 1, 5);
    v128_t ab1 = wasm_i32x4_shuffle(a, b, 2, 6, 3, 7);
    v128_t cd0 = wasm_i32x4_shuffle(c, d, 0, 4, 1, 5);
    v128_t cd1 = wasm_i32x4_shuffle(c, d, 2, 6, 3, 7);
    *o0 = wasm_i32x4_shuffle(ab0, cd0, 0, 1, 4, 5);
    *o1 = wasm_i32x4_shuffle(ab0, cd0, 2, 3, 6, 7);
    *o2 = wasm_i32x4_shuffle(ab1, cd1, 0, 1, 4, 5);
    *o3 = wasm_i32x4_shuffle(ab1, cd1, 2, 3, 6, 7);
}
static void opj_dwt_transpose4(const OPJ_FLOAT32 *src, OPJ_SIZE_T ss,
                               OPJ_FLOAT32 *dst, OPJ_SIZE_T ds)
{
    v128_t o0, o1, o2, o3;
    opj_dwt_transpose4_vecs(wasm_v128_load(src), wasm_v128_load(src + ss),
                            wasm_v128_load(src + 2 * ss), wasm_v128_load(src + 3 * ss),
                            &o0, &o1, &o2, &o3);
    wasm_v128_store(dst, o0);
    wasm_v128_store(dst + ds, o1);
    wasm_v128_store(dst + 2 * ds, o2);
    wasm_v128_store(dst + 3 * ds, o3);
}
#elif defined(OPJ_SIMD_NEON)
static INLINE void opj_dwt_transpose4_vecs(float32x4_t a, float32x4_t b,
        float32x4_t c, float32x4_t d,
        float32x4_t *o0, float32x4_t *o1, float32x4_t *o2, float32x4_t *o3)
{
    float32x4_t ab0 = vzip1q_f32(a, b), ab1 = vzip2q_f32(a, b);
    float32x4_t cd0 = vzip1q_f32(c, d), cd1 = vzip2q_f32(c, d);
    *o0 = vcombine_f32(vget_low_f32(ab0), vget_low_f32(cd0));
    *o1 = vcombine_f32(vget_high_f32(ab0), vget_high_f32(cd0));
    *o2 = vcombine_f32(vget_low_f32(ab1), vget_low_f32(cd1));
    *o3 = vcombine_f32(vget_high_f32(ab1), vget_high_f32(cd1));
}
static void opj_dwt_transpose4(const OPJ_FLOAT32 *src, OPJ_SIZE_T ss,
                               OPJ_FLOAT32 *dst, OPJ_SIZE_T ds)
{
    float32x4_t o0, o1, o2, o3;
    opj_dwt_transpose4_vecs(vld1q_f32(src), vld1q_f32(src + ss),
                            vld1q_f32(src + 2 * ss), vld1q_f32(src + 3 * ss),
                            &o0, &o1, &o2, &o3);
    vst1q_f32(dst, o0);
    vst1q_f32(dst + ds, o1);
    vst1q_f32(dst + 2 * ds, o2);
    vst1q_f32(dst + 3 * ds, o3);
}
#elif defined(__SSE__)
static INLINE void opj_dwt_transpose4_vecs(__m128 a, __m128 b, __m128 c, __m128 d,
        __m128 *o0, __m128 *o1, __m128 *o2, __m128 *o3)
{
    __m128 ab0 = _mm_unpacklo_ps(a, b), ab1 = _mm_unpackhi_ps(a, b);
    __m128 cd0 = _mm_unpacklo_ps(c, d), cd1 = _mm_unpackhi_ps(c, d);
    *o0 = _mm_movelh_ps(ab0, cd0);
    *o1 = _mm_movehl_ps(cd0, ab0);
    *o2 = _mm_movelh_ps(ab1, cd1);
    *o3 = _mm_movehl_ps(cd1, ab1);
}
static void opj_dwt_transpose4(const OPJ_FLOAT32 *src, OPJ_SIZE_T ss,
                               OPJ_FLOAT32 *dst, OPJ_SIZE_T ds)
{
    __m128 o0, o1, o2, o3;
    opj_dwt_transpose4_vecs(_mm_loadu_ps(src), _mm_loadu_ps(src + ss),
                            _mm_loadu_ps(src + 2 * ss), _mm_loadu_ps(src + 3 * ss),
                            &o0, &o1, &o2, &o3);
    _mm_storeu_ps(dst, o0);
    _mm_storeu_ps(dst + ds, o1);
    _mm_storeu_ps(dst + 2 * ds, o2);
    _mm_storeu_ps(dst + 3 * ds, o3);
}
#endif

static void opj_v8dwt_store_h(const opj_v8dwt_t *dwt, OPJ_FLOAT32 *a,
                            OPJ_UINT32 width, OPJ_UINT32 count)
{
    OPJ_UINT32 i = 0, row;
#ifdef HVC_DWT_TRANSPOSE4
    for (; i + 4 <= count; i += 4) {
        opj_dwt_transpose4(dwt->wavelet[i].f, NB_ELTS_V8, a + i, width);
        opj_dwt_transpose4(dwt->wavelet[i].f + 4, NB_ELTS_V8,
                           a + i + (OPJ_SIZE_T)width * 4, width);
    }
#endif
    for (; i < count; ++i)
        for (row = 0; row < NB_ELTS_V8; ++row)
            a[i + (OPJ_SIZE_T)width * row] = dwt->wavelet[i].f[row];
}

static void opj_v8dwt_interleave_h(opj_v8dwt_t* OPJ_RESTRICT dwt,
                                   OPJ_FLOAT32* OPJ_RESTRICT a,
                                   OPJ_UINT32 width,
                                   OPJ_UINT32 remaining_height)
{
    OPJ_FLOAT32* OPJ_RESTRICT bi = (OPJ_FLOAT32*)(dwt->wavelet + dwt->cas);
    OPJ_UINT32 i, k;
    OPJ_UINT32 x0 = dwt->win_l_x0;
    OPJ_UINT32 x1 = dwt->win_l_x1;

    for (k = 0; k < 2; ++k) {
        if (remaining_height >= NB_ELTS_V8) {
            /* Fast code path (opj_dwt_transpose4 uses unaligned loads/stores) */
            i = x0;
#ifdef HVC_DWT_TRANSPOSE4
            for (; i + 4 <= x1; i += 4) {
                opj_dwt_transpose4(a + i, width, bi + (OPJ_SIZE_T)i * 2 * NB_ELTS_V8,
                                   2 * NB_ELTS_V8);
                opj_dwt_transpose4(a + i + (OPJ_SIZE_T)width * 4, width,
                                   bi + (OPJ_SIZE_T)i * 2 * NB_ELTS_V8 + 4, 2 * NB_ELTS_V8);
            }
#endif
            for (; i < x1; ++i) {
                OPJ_SIZE_T j = i;
                OPJ_FLOAT32* OPJ_RESTRICT dst = bi + (OPJ_SIZE_T)i * 2 * NB_ELTS_V8;
                dst[0] = a[j];
                j += width;
                dst[1] = a[j];
                j += width;
                dst[2] = a[j];
                j += width;
                dst[3] = a[j];
                j += width;
                dst[4] = a[j];
                j += width;
                dst[5] = a[j];
                j += width;
                dst[6] = a[j];
                j += width;
                dst[7] = a[j];
            }
        } else {
            /* Slow code path */
            for (i = x0; i < x1; ++i) {
                OPJ_SIZE_T j = i;
                OPJ_FLOAT32* OPJ_RESTRICT dst = bi + (OPJ_SIZE_T)i * 2 * NB_ELTS_V8;
                dst[0] = a[j];
                j += width;
                if (remaining_height == 1) {
                    continue;
                }
                dst[1] = a[j];
                j += width;
                if (remaining_height == 2) {
                    continue;
                }
                dst[2] = a[j];
                j += width;
                if (remaining_height == 3) {
                    continue;
                }
                dst[3] = a[j];
                j += width;
                if (remaining_height == 4) {
                    continue;
                }
                dst[4] = a[j];
                j += width;
                if (remaining_height == 5) {
                    continue;
                }
                dst[5] = a[j];
                j += width;
                if (remaining_height == 6) {
                    continue;
                }
                dst[6] = a[j];
                j += width;
                if (remaining_height == 7) {
                    continue;
                }
                dst[7] = a[j];
            }
        }

        bi = (OPJ_FLOAT32*)(dwt->wavelet + 1 - dwt->cas);
        a += dwt->sn;
        x0 = dwt->win_h_x0;
        x1 = dwt->win_h_x1;
    }
}

static void opj_v8dwt_interleave_partial_h(opj_v8dwt_t* dwt,
        opj_sparse_array_int32_t* sa,
        OPJ_UINT32 sa_line,
        OPJ_UINT32 remaining_height)
{
    OPJ_BOOL ret;
    ret = opj_sparse_array_int32_read(sa,
                                      dwt->win_l_x0, sa_line,
                                      dwt->win_l_x1, sa_line + remaining_height,
                                      /* Nasty cast from float* to int32* */
                                      (OPJ_INT32*)(dwt->wavelet + dwt->cas + 2 * dwt->win_l_x0),
                                      2 * NB_ELTS_V8, 1, OPJ_TRUE);
    assert(ret);
    ret = opj_sparse_array_int32_read(sa,
                                      (OPJ_UINT32)dwt->sn + dwt->win_h_x0, sa_line,
                                      (OPJ_UINT32)dwt->sn + dwt->win_h_x1, sa_line + remaining_height,
                                      /* Nasty cast from float* to int32* */
                                      (OPJ_INT32*)(dwt->wavelet + 1 - dwt->cas + 2 * dwt->win_h_x0),
                                      2 * NB_ELTS_V8, 1, OPJ_TRUE);
    assert(ret);
    OPJ_UNUSED(ret);
}

static INLINE void opj_v8dwt_interleave_v(opj_v8dwt_t* OPJ_RESTRICT dwt,
        OPJ_FLOAT32* OPJ_RESTRICT a,
        OPJ_UINT32 width,
        OPJ_UINT32 nb_elts_read)
{
    opj_v8_t* OPJ_RESTRICT bi = dwt->wavelet + dwt->cas;
    OPJ_UINT32 i;

    for (i = dwt->win_l_x0; i < dwt->win_l_x1; ++i) {
        memcpy(&bi[i * 2], &a[i * (OPJ_SIZE_T)width],
               (OPJ_SIZE_T)nb_elts_read * sizeof(OPJ_FLOAT32));
    }

    a += (OPJ_UINT32)dwt->sn * (OPJ_SIZE_T)width;
    bi = dwt->wavelet + 1 - dwt->cas;

    for (i = dwt->win_h_x0; i < dwt->win_h_x1; ++i) {
        memcpy(&bi[i * 2], &a[i * (OPJ_SIZE_T)width],
               (OPJ_SIZE_T)nb_elts_read * sizeof(OPJ_FLOAT32));
    }
}

static void opj_v8dwt_interleave_partial_v(opj_v8dwt_t* OPJ_RESTRICT dwt,
        opj_sparse_array_int32_t* sa,
        OPJ_UINT32 sa_col,
        OPJ_UINT32 nb_elts_read)
{
    OPJ_BOOL ret;
    ret = opj_sparse_array_int32_read(sa,
                                      sa_col, dwt->win_l_x0,
                                      sa_col + nb_elts_read, dwt->win_l_x1,
                                      (OPJ_INT32*)(dwt->wavelet + dwt->cas + 2 * dwt->win_l_x0),
                                      1, 2 * NB_ELTS_V8, OPJ_TRUE);
    assert(ret);
    ret = opj_sparse_array_int32_read(sa,
                                      sa_col, (OPJ_UINT32)dwt->sn + dwt->win_h_x0,
                                      sa_col + nb_elts_read, (OPJ_UINT32)dwt->sn + dwt->win_h_x1,
                                      (OPJ_INT32*)(dwt->wavelet + 1 - dwt->cas + 2 * dwt->win_h_x0),
                                      1, 2 * NB_ELTS_V8, OPJ_TRUE);
    assert(ret);
    OPJ_UNUSED(ret);
}

#ifdef OPJ_DWT_SIMD_F32

static void opj_v8dwt_decode_step1_sse(opj_v8_t* w,
                                       OPJ_UINT32 start,
                                       OPJ_UINT32 end,
                                       const __m128 c)
{
    __m128* OPJ_RESTRICT vw = (__m128*) w;
    OPJ_UINT32 i = start;
    /* To be adapted if NB_ELTS_V8 changes */
    vw += 4 * start;
    /* Note: attempt at loop unrolling x2 doesn't help */
    for (; i < end; ++i, vw += 4) {
        vw[0] = _mm_mul_ps(vw[0], c);
        vw[1] = _mm_mul_ps(vw[1], c);
    }
}

static void opj_v8dwt_decode_step2_sse(opj_v8_t* l, opj_v8_t* w,
                                       OPJ_UINT32 start,
                                       OPJ_UINT32 end,
                                       OPJ_UINT32 m,
                                       __m128 c)
{
    __m128* OPJ_RESTRICT vl = (__m128*) l;
    __m128* OPJ_RESTRICT vw = (__m128*) w;
    /* To be adapted if NB_ELTS_V8 changes */
    OPJ_UINT32 i;
    OPJ_UINT32 imax = opj_uint_min(end, m);
    if (start == 0) {
        if (imax >= 1) {
            vw[-2] = _mm_add_ps(vw[-2], _mm_mul_ps(_mm_add_ps(vl[0], vw[0]), c));
            vw[-1] = _mm_add_ps(vw[-1], _mm_mul_ps(_mm_add_ps(vl[1], vw[1]), c));
            vw += 4;
            start = 1;
        }
    } else {
        vw += start * 4;
    }

    i = start;
    /* Note: attempt at loop unrolling x2 doesn't help */
    for (; i < imax; ++i) {
        vw[-2] = _mm_add_ps(vw[-2], _mm_mul_ps(_mm_add_ps(vw[-4], vw[0]), c));
        vw[-1] = _mm_add_ps(vw[-1], _mm_mul_ps(_mm_add_ps(vw[-3], vw[1]), c));
        vw += 4;
    }
    if (m < end) {
        assert(m + 1 == end);
        c = _mm_add_ps(c, c);
        vw[-2] = _mm_add_ps(vw[-2], _mm_mul_ps(c, vw[-4]));
        vw[-1] = _mm_add_ps(vw[-1], _mm_mul_ps(c, vw[-3]));
    }
}

#else

static void opj_v8dwt_decode_step1(opj_v8_t* w,
                                   OPJ_UINT32 start,
                                   OPJ_UINT32 end,
                                   const OPJ_FLOAT32 c)
{
    OPJ_FLOAT32* OPJ_RESTRICT fw = (OPJ_FLOAT32*) w;
    OPJ_UINT32 i;
    /* To be adapted if NB_ELTS_V8 changes */
    for (i = start; i < end; ++i) {
        fw[i * 2 * 8    ] = fw[i * 2 * 8    ] * c;
        fw[i * 2 * 8 + 1] = fw[i * 2 * 8 + 1] * c;
        fw[i * 2 * 8 + 2] = fw[i * 2 * 8 + 2] * c;
        fw[i * 2 * 8 + 3] = fw[i * 2 * 8 + 3] * c;
        fw[i * 2 * 8 + 4] = fw[i * 2 * 8 + 4] * c;
        fw[i * 2 * 8 + 5] = fw[i * 2 * 8 + 5] * c;
        fw[i * 2 * 8 + 6] = fw[i * 2 * 8 + 6] * c;
        fw[i * 2 * 8 + 7] = fw[i * 2 * 8 + 7] * c;
    }
}

static void opj_v8dwt_decode_step2(opj_v8_t* l, opj_v8_t* w,
                                   OPJ_UINT32 start,
                                   OPJ_UINT32 end,
                                   OPJ_UINT32 m,
                                   OPJ_FLOAT32 c)
{
    OPJ_FLOAT32* fl = (OPJ_FLOAT32*) l;
    OPJ_FLOAT32* fw = (OPJ_FLOAT32*) w;
    OPJ_UINT32 i;
    OPJ_UINT32 imax = opj_uint_min(end, m);
    if (start > 0) {
        fw += 2 * NB_ELTS_V8 * start;
        fl = fw - 2 * NB_ELTS_V8;
    }
    /* To be adapted if NB_ELTS_V8 changes */
    for (i = start; i < imax; ++i) {
        fw[-8] = fw[-8] + ((fl[0] + fw[0]) * c);
        fw[-7] = fw[-7] + ((fl[1] + fw[1]) * c);
        fw[-6] = fw[-6] + ((fl[2] + fw[2]) * c);
        fw[-5] = fw[-5] + ((fl[3] + fw[3]) * c);
        fw[-4] = fw[-4] + ((fl[4] + fw[4]) * c);
        fw[-3] = fw[-3] + ((fl[5] + fw[5]) * c);
        fw[-2] = fw[-2] + ((fl[6] + fw[6]) * c);
        fw[-1] = fw[-1] + ((fl[7] + fw[7]) * c);
        fl = fw;
        fw += 2 * NB_ELTS_V8;
    }
    if (m < end) {
        assert(m + 1 == end);
        c += c;
        fw[-8] = fw[-8] + fl[0] * c;
        fw[-7] = fw[-7] + fl[1] * c;
        fw[-6] = fw[-6] + fl[2] * c;
        fw[-5] = fw[-5] + fl[3] * c;
        fw[-4] = fw[-4] + fl[4] * c;
        fw[-3] = fw[-3] + fl[5] * c;
        fw[-2] = fw[-2] + fl[6] * c;
        fw[-1] = fw[-1] + fl[7] * c;
    }
}

#endif

/* BUG_WEIRD_TWO_INVK (look for this identifier in tcd.c) */
/* Historic value for 2 / opj_invK */
/* Normally, we should use invK, but if we do so, we have failures in the */
/* conformance test, due to MSE and peak errors significantly higher than */
/* accepted value */
/* Due to using two_invK instead of invK, we have to compensate in tcd.c */
/* the computation of the stepsize for the non LL subbands */
static const OPJ_FLOAT32 opj_two_invK = 1.625732422f;

/* Whether the 1-D transform changes any sample. */
static OPJ_BOOL opj_v8dwt_has_lifting(const opj_v8dwt_t* dwt)
{
    return dwt->cas == 0 ? (dwt->dn > 0 || dwt->sn > 1) :
           (dwt->sn > 0 || dwt->dn > 1);
}

/* <summary>                             */
/* Inverse 9-7 wavelet transform in 1-D. */
/* </summary>                            */
/* With scaled set, the caller has already multiplied the low band by opj_K
 * and the high band by opj_two_invK. */
static void opj_v8dwt_decode_scaled(opj_v8dwt_t* OPJ_RESTRICT dwt,
                                    OPJ_BOOL scaled)
{
    OPJ_INT32 a, b;
    if (!opj_v8dwt_has_lifting(dwt)) {
        return;
    }
    if (dwt->cas == 0) {
        a = 0;
        b = 1;
    } else {
        a = 1;
        b = 0;
    }
#ifdef OPJ_DWT_SIMD_F32
    if (!scaled) {
        opj_v8dwt_decode_step1_sse(dwt->wavelet + a, dwt->win_l_x0, dwt->win_l_x1,
                                   _mm_set1_ps(opj_K));
        opj_v8dwt_decode_step1_sse(dwt->wavelet + b, dwt->win_h_x0, dwt->win_h_x1,
                                   _mm_set1_ps(opj_two_invK));
    }
    opj_v8dwt_decode_step2_sse(dwt->wavelet + b, dwt->wavelet + a + 1,
                               dwt->win_l_x0, dwt->win_l_x1,
                               (OPJ_UINT32)opj_int_min(dwt->sn, dwt->dn - a),
                               _mm_set1_ps(-opj_dwt_delta));
    opj_v8dwt_decode_step2_sse(dwt->wavelet + a, dwt->wavelet + b + 1,
                               dwt->win_h_x0, dwt->win_h_x1,
                               (OPJ_UINT32)opj_int_min(dwt->dn, dwt->sn - b),
                               _mm_set1_ps(-opj_dwt_gamma));
    opj_v8dwt_decode_step2_sse(dwt->wavelet + b, dwt->wavelet + a + 1,
                               dwt->win_l_x0, dwt->win_l_x1,
                               (OPJ_UINT32)opj_int_min(dwt->sn, dwt->dn - a),
                               _mm_set1_ps(-opj_dwt_beta));
    opj_v8dwt_decode_step2_sse(dwt->wavelet + a, dwt->wavelet + b + 1,
                               dwt->win_h_x0, dwt->win_h_x1,
                               (OPJ_UINT32)opj_int_min(dwt->dn, dwt->sn - b),
                               _mm_set1_ps(-opj_dwt_alpha));
#else
    if (!scaled) {
        opj_v8dwt_decode_step1(dwt->wavelet + a, dwt->win_l_x0, dwt->win_l_x1,
                               opj_K);
        opj_v8dwt_decode_step1(dwt->wavelet + b, dwt->win_h_x0, dwt->win_h_x1,
                               opj_two_invK);
    }
    opj_v8dwt_decode_step2(dwt->wavelet + b, dwt->wavelet + a + 1,
                           dwt->win_l_x0, dwt->win_l_x1,
                           (OPJ_UINT32)opj_int_min(dwt->sn, dwt->dn - a),
                           -opj_dwt_delta);
    opj_v8dwt_decode_step2(dwt->wavelet + a, dwt->wavelet + b + 1,
                           dwt->win_h_x0, dwt->win_h_x1,
                           (OPJ_UINT32)opj_int_min(dwt->dn, dwt->sn - b),
                           -opj_dwt_gamma);
    opj_v8dwt_decode_step2(dwt->wavelet + b, dwt->wavelet + a + 1,
                           dwt->win_l_x0, dwt->win_l_x1,
                           (OPJ_UINT32)opj_int_min(dwt->sn, dwt->dn - a),
                           -opj_dwt_beta);
    opj_v8dwt_decode_step2(dwt->wavelet + a, dwt->wavelet + b + 1,
                           dwt->win_h_x0, dwt->win_h_x1,
                           (OPJ_UINT32)opj_int_min(dwt->dn, dwt->sn - b),
                           -opj_dwt_alpha);
#endif
}

static void opj_v8dwt_decode(opj_v8dwt_t* OPJ_RESTRICT dwt)
{
    opj_v8dwt_decode_scaled(dwt, OPJ_FALSE);
}

/* The streaming row transform and the fused 2D passes mix SIMD with scalar ends.
 * Disable them on 32-bit x86 builds that mix SSE intrinsics with x87 scalar math
 * (-mfpmath=387) so output never depends on worker-band alignment. */
#if !defined(__i386__) || !defined(HVC_DWT_TRANSPOSE4) || defined(__SSE_MATH__)
#define HVC_DWT97_FUSED_2D_GRAY8 1
#endif

#ifdef HVC_DWT97_FUSED_2D_GRAY8
/* Horizontal 9/7 inverse transform of one row (cas == 0, rw >= 12) in pieces:
 * opj_v8dwt_h_start takes the first 3 pairs of low and high samples,
 * opj_v8dwt_h_lift any number of further ones and opj_v8dwt_h_end the end of
 * the row. Four samples of state, st, carry over. The output trails the input
 * by two pairs. */
static INLINE void opj_v8dwt_h_start(const OPJ_FLOAT32 *l, const OPJ_FLOAT32 *h,
                                     OPJ_FLOAT32 *dst, OPJ_FLOAT32 st[4])
{
    const OPJ_FLOAT32 c1 = -opj_dwt_delta, c2 = -opj_dwt_gamma;
    const OPJ_FLOAT32 c3 = -opj_dwt_beta, c4 = -opj_dwt_alpha;
    OPJ_FLOAT32 x0 = l[0] * opj_K, x1 = h[0] * opj_two_invK;
    OPJ_FLOAT32 x2 = l[1] * opj_K, x3 = h[1] * opj_two_invK;
    OPJ_FLOAT32 x4 = l[2] * opj_K, x5 = h[2] * opj_two_invK;

    x0 = x0 + ((x1 + x1) * c1);
    x2 = x2 + ((x1 + x3) * c1);
    x4 = x4 + ((x3 + x5) * c1);
    x1 = x1 + ((x0 + x2) * c2);
    x3 = x3 + ((x2 + x4) * c2);
    x0 = x0 + ((x1 + x1) * c3);
    x2 = x2 + ((x1 + x3) * c3);
    x1 = x1 + ((x0 + x2) * c4);
    dst[0] = x0;
    dst[1] = x1;
    st[0] = x2;
    st[1] = x3;
    st[2] = x4;
    st[3] = x5;
}

/* The samples of a band: floats, or 8-bit coefficients to multiply by step.
 * Neither means zeros. */
typedef struct {
    const OPJ_FLOAT32 *f;
    const OPJ_INT8 *q;
    OPJ_FLOAT32 step;
} opj_v8dwt_span_t;

#ifdef OPJ_SIMD_128
static OPJ_ALWAYS_INLINE opj_simd_f32x4_t opj_v8dwt_span_load(
    const opj_v8dwt_span_t *s, OPJ_UINT32 i)
{
    return s->f ? opj_simd_f32_load(s->f + i) :
           s->q ? opj_simd_f32_mul(opj_simd_s8x4_to_f32x4(s->q + i),
                                   opj_simd_f32_splat(s->step)) :
           opj_simd_f32_splat(0.0f);
}
#endif

/* Inlined once for each combination of formats below. */
static OPJ_ALWAYS_INLINE void opj_v8dwt_h_lift_spans(opj_v8dwt_span_t l,
        opj_v8dwt_span_t h, OPJ_UINT32 n, OPJ_FLOAT32 *dst, OPJ_FLOAT32 st[4])
{
    const OPJ_FLOAT32 c1 = -opj_dwt_delta, c2 = -opj_dwt_gamma;
    const OPJ_FLOAT32 c3 = -opj_dwt_beta, c4 = -opj_dwt_alpha;
    OPJ_UINT32 i = 0;
#ifdef OPJ_SIMD_128
    if (n >= 4U) {
        const opj_simd_f32x4_t vkl = opj_simd_f32_splat(opj_K);
        const opj_simd_f32x4_t vkh = opj_simd_f32_splat(opj_two_invK);
        const opj_simd_f32x4_t vc1 = opj_simd_f32_splat(c1);
        const opj_simd_f32x4_t vc2 = opj_simd_f32_splat(c2);
        const opj_simd_f32x4_t vc3 = opj_simd_f32_splat(c3);
        const opj_simd_f32x4_t vc4 = opj_simd_f32_splat(c4);
        /* Each step's previous vector. Only its last lane is used. */
        opj_simd_f32x4_t p0 = opj_simd_f32_splat(st[0]);
        opj_simd_f32x4_t p1 = opj_simd_f32_splat(st[1]);
        opj_simd_f32x4_t p2 = opj_simd_f32_splat(st[2]);
        opj_simd_f32x4_t p3 = opj_simd_f32_splat(st[3]);
        for (; i + 4U <= n; i += 4U) {
            opj_simd_f32x4_t x0 = opj_simd_f32_mul(opj_v8dwt_span_load(&l, i), vkl);
            opj_simd_f32x4_t x1 = opj_simd_f32_mul(opj_v8dwt_span_load(&h, i), vkh);
            opj_simd_f32x4_t t0, t1, t2, t3;
            t3 = opj_simd_f32_ext3(p3, x1);
            p3 = x1;
            x0 = opj_simd_f32_add(x0, opj_simd_f32_mul(opj_simd_f32_add(t3, x1), vc1));
            t2 = opj_simd_f32_ext3(p2, x0);
            p2 = x0;
            t3 = opj_simd_f32_add(t3, opj_simd_f32_mul(opj_simd_f32_add(t2, x0), vc2));
            t1 = opj_simd_f32_ext3(p1, t3);
            p1 = t3;
            t2 = opj_simd_f32_add(t2, opj_simd_f32_mul(opj_simd_f32_add(t1, t3), vc3));
            t0 = opj_simd_f32_ext3(p0, t2);
            p0 = t2;
            t1 = opj_simd_f32_add(t1, opj_simd_f32_mul(opj_simd_f32_add(t0, t2), vc4));
            opj_simd_f32_store_interleaved2(dst + 2U * i, t0, t1);
        }
        st[0] = opj_simd_f32_lane3(p0);
        st[1] = opj_simd_f32_lane3(p1);
        st[2] = opj_simd_f32_lane3(p2);
        st[3] = opj_simd_f32_lane3(p3);
    }
#endif
    for (; i < n; ++i) {
        OPJ_FLOAT32 x0 = (l.f ? l.f[i] : l.q ? (OPJ_FLOAT32)l.q[i] * l.step : 0.0f) * opj_K;
        OPJ_FLOAT32 x1 = (h.f ? h.f[i] : h.q ? (OPJ_FLOAT32)h.q[i] * h.step : 0.0f) *
                         opj_two_invK;
        x0 = x0 + ((st[3] + x1) * c1);
        st[3] = st[3] + ((st[2] + x0) * c2);
        st[2] = st[2] + ((st[1] + st[3]) * c3);
        st[1] = st[1] + ((st[0] + st[2]) * c4);
        dst[2U * i] = st[0];
        dst[2U * i + 1U] = st[1];
        st[0] = st[2];
        st[1] = st[3];
        st[2] = x0;
        st[3] = x1;
    }
}

static OPJ_NOINLINE void opj_v8dwt_h_lift(const OPJ_FLOAT32 *l, const OPJ_FLOAT32 *h,
        OPJ_UINT32 n, OPJ_FLOAT32 *dst, OPJ_FLOAT32 st[4])
{
    const opj_v8dwt_span_t ls = { l, NULL, 0.0f }, hs = { h, NULL, 0.0f };
    opj_v8dwt_h_lift_spans(ls, hs, n, dst, st);
}

/* Writes the last four samples, or five if the row ends with a low one. */
static INLINE void opj_v8dwt_h_end(const OPJ_FLOAT32 *last, OPJ_FLOAT32 *dst,
                                   OPJ_FLOAT32 st[4])
{
    const OPJ_FLOAT32 c1 = -opj_dwt_delta, c2 = -opj_dwt_gamma;
    const OPJ_FLOAT32 c3 = -opj_dwt_beta, c4 = -opj_dwt_alpha;
    if (last) {
        OPJ_FLOAT32 x0 = *last * opj_K;
        x0 = x0 + ((c1 + c1) * st[3]);
        st[3] = st[3] + ((st[2] + x0) * c2);
        st[2] = st[2] + ((st[1] + st[3]) * c3);
        x0 = x0 + ((c3 + c3) * st[3]);
        st[1] = st[1] + ((st[0] + st[2]) * c4);
        st[3] = st[3] + ((st[2] + x0) * c4);
        dst[4] = x0;
    } else {
        st[3] = st[3] + ((c2 + c2) * st[2]);
        st[2] = st[2] + ((st[1] + st[3]) * c3);
        st[1] = st[1] + ((st[0] + st[2]) * c4);
        st[3] = st[3] + ((c4 + c4) * st[2]);
    }
    memcpy(dst, st, 4U * sizeof(*dst));
}

static void opj_v8dwt_decode_split(const OPJ_FLOAT32 *high, OPJ_SIZE_T high_stride,
                                    const OPJ_FLOAT32* src,
                                    OPJ_FLOAT32* dst,
                                    OPJ_FLOAT32* OPJ_RESTRICT tmp,
                                    OPJ_SIZE_T src_stride,
                                    OPJ_SIZE_T dst_stride,
                                    OPJ_UINT32 nrows,
                                    OPJ_UINT32 rw,
                                    OPJ_UINT32 sn,
                                    OPJ_UINT32 dn)
{
    for (; nrows; --nrows, src += src_stride, high += high_stride, dst += dst_stride) {
        const OPJ_FLOAT32 *low = src;
        OPJ_FLOAT32 st[4];
        if (src == dst) {
            /* The output overtakes the low band, but not the high one. */
            memcpy(tmp, src, (OPJ_SIZE_T)sn * sizeof(*tmp));
            low = tmp;
        }
        opj_v8dwt_h_start(low, high, dst, st);
        opj_v8dwt_h_lift(low + 3, high + 3, dn - 3U, dst + 2, st);
        opj_v8dwt_h_end(rw & 1U ? low + dn : NULL, dst + 2U * dn - 4U, st);
    }
}

static void opj_v8dwt_decode_h_rows(const OPJ_FLOAT32* src,
                                    OPJ_FLOAT32* dst,
                                    OPJ_FLOAT32* OPJ_RESTRICT tmp,
                                    OPJ_SIZE_T src_stride,
                                    OPJ_SIZE_T dst_stride,
                                    OPJ_UINT32 nrows,
                                    OPJ_UINT32 rw,
                                    OPJ_UINT32 sn,
                                    OPJ_UINT32 dn)
{
    opj_v8dwt_decode_split(src + sn, src_stride, src, dst, tmp, src_stride,
                           dst_stride, nrows, rw, sn, dn);
}
#endif

/* Horizontal pass over eight full rows of a: interleave_h, decode and store_h
 * of rw samples. */
static void opj_v8dwt_decode_h(opj_v8dwt_t* OPJ_RESTRICT dwt,
                               OPJ_FLOAT32* OPJ_RESTRICT a,
                               OPJ_UINT32 width, OPJ_UINT32 rw)
{
#ifdef HVC_DWT97_FUSED_2D_GRAY8
    if (dwt->cas == 0 && rw >= 12U &&
            dwt->win_l_x0 == 0U && dwt->win_l_x1 == (OPJ_UINT32)dwt->sn &&
            dwt->win_h_x0 == 0U && dwt->win_h_x1 == (OPJ_UINT32)dwt->dn) {
        opj_v8dwt_decode_h_rows(a, a, (OPJ_FLOAT32*)dwt->wavelet,
                                (OPJ_SIZE_T)width, (OPJ_SIZE_T)width,
                                NB_ELTS_V8, rw, (OPJ_UINT32)dwt->sn,
                                (OPJ_UINT32)dwt->dn);
        return;
    }
#endif
    opj_v8dwt_interleave_h(dwt, a, width, NB_ELTS_V8);
    opj_v8dwt_decode(dwt);
    opj_v8dwt_store_h(dwt, a, width, rw);
}

/* Full-resolution rows are often a power-of-two stride apart, which maps a
 * column strip onto few cache sets. The vertical pass therefore processes
 * HVC_V8_STRIPS adjacent strips row by row, so that each fetched cache line
 * is used whole. */
#define HVC_V8_STRIPS 4

#ifdef OPJ_DWT_SIMD_F32
#define V97_T          __m128
#define V97_STEP       4U
#define V97_SET1(x)    _mm_set1_ps(x)
#define V97_LOAD(p)    _mm_loadu_ps(p)
#define V97_STORE(p,v) _mm_storeu_ps((p), (v))
#define V97_ADD(a,b)   _mm_add_ps((a), (b))
#define V97_MUL(a,b)   _mm_mul_ps((a), (b))
#else
#define V97_T          OPJ_FLOAT32
#define V97_STEP       1U
#define V97_SET1(x)    (x)
#define V97_LOAD(p)    (*(p))
#define V97_STORE(p,v) (*(p) = (v))
#define V97_ADD(a,b)   ((a) + (b))
#define V97_MUL(a,b)   ((a) * (b))
#endif

#define V97_MAX_LANES ((HVC_V8_STRIPS * NB_ELTS_V8) / V97_STEP)

/* Single-pass pipelined in-place vertical 9/7 inverse DWT for cas == 0,
 * rh >= 12, and ncols <= HVC_V8_STRIPS * NB_ELTS_V8 (a multiple of NB_ELTS_V8).
 * Keeps the 4-row lifting state in a 512-byte stack window (L1/registers),
 * saves only unread low-pass rows into save_buf right before overwriting them,
 * and writes reconstructed rows directly back to a while lines are hot.
 * Preserves the exact IEEE-754 operation order of opj_v8dwt_decode_step2*. */
static INLINE void opj_v8dwt_decode_v_pipelined(
    OPJ_FLOAT32* OPJ_RESTRICT a,
    OPJ_FLOAT32* OPJ_RESTRICT save_buf,
    const OPJ_SIZE_T stride,
    const OPJ_UINT32 rh,
    const OPJ_UINT32 sn,
    const OPJ_UINT32 dn,
    const OPJ_UINT32 ncols)
{
    const OPJ_UINT32 nlanes = ncols / V97_STEP;
    const OPJ_SIZE_T save_stride = ncols;
    const OPJ_FLOAT32* h_base = a + (OPJ_SIZE_T)sn * stride;
    const V97_T vkl = V97_SET1(opj_K);
    const V97_T vkh = V97_SET1(opj_two_invK);
    const V97_T vc1 = V97_SET1(-opj_dwt_delta);
    const V97_T vc2 = V97_SET1(-opj_dwt_gamma);
    const V97_T vc3 = V97_SET1(-opj_dwt_beta);
    const V97_T vc4 = V97_SET1(-opj_dwt_alpha);
    V97_T s0[V97_MAX_LANES];
    V97_T s1[V97_MAX_LANES];
    V97_T s2[V97_MAX_LANES];
    V97_T s3[V97_MAX_LANES];
    OPJ_UINT32 k, m;

    assert(rh >= 12U && sn >= 6U && dn >= 6U);
    assert(ncols <= HVC_V8_STRIPS * NB_ELTS_V8 && (ncols % V97_STEP) == 0);

    /* Prologue: load l[0..2] and h[0..2], run initial boundary lifting,
     * write final rows 0 and 1, and prime sliding state (X2, X3, X4, X5). */
    for (k = 0; k < nlanes; ++k) {
        const OPJ_SIZE_T off = (OPJ_SIZE_T)k * V97_STEP;
        V97_T x0 = V97_MUL(V97_LOAD(a + off), vkl);
        V97_T x1 = V97_MUL(V97_LOAD(h_base + off), vkh);
        V97_T x2 = V97_MUL(V97_LOAD(a + stride + off), vkl);
        V97_T x3 = V97_MUL(V97_LOAD(h_base + stride + off), vkh);
        V97_T x4 = V97_MUL(V97_LOAD(a + 2 * stride + off), vkl);
        V97_T x5 = V97_MUL(V97_LOAD(h_base + 2 * stride + off), vkh);

        /* Step 1 (-delta) on 0 (left boundary), 2, 4 */
        x0 = V97_ADD(x0, V97_MUL(V97_ADD(x1, x1), vc1));
        x2 = V97_ADD(x2, V97_MUL(V97_ADD(x1, x3), vc1));
        x4 = V97_ADD(x4, V97_MUL(V97_ADD(x3, x5), vc1));
        /* Step 2 (-gamma) on 1, 3 */
        x1 = V97_ADD(x1, V97_MUL(V97_ADD(x0, x2), vc2));
        x3 = V97_ADD(x3, V97_MUL(V97_ADD(x2, x4), vc2));
        /* Step 3 (-beta) on 0 (left boundary), 2 */
        x0 = V97_ADD(x0, V97_MUL(V97_ADD(x1, x1), vc3));
        x2 = V97_ADD(x2, V97_MUL(V97_ADD(x1, x3), vc3));
        /* Step 4 (-alpha) on 1 */
        x1 = V97_ADD(x1, V97_MUL(V97_ADD(x0, x2), vc4));

        V97_STORE(a + off, x0);
        V97_STORE(a + stride + off, x1);
        s0[k] = x2;
        s1[k] = x3;
        s2[k] = x4;
        s3[k] = x5;
    }

    /* m = 3: read l[3] from a[3], h[3] from h_base[3], overwrite a[2] and a[3]. */
    {
        OPJ_FLOAT32* out0 = a + 2 * stride;
        OPJ_FLOAT32* out1 = a + 3 * stride;
        const OPJ_FLOAT32* h_row = h_base + 3 * stride;
        for (k = 0; k < nlanes; ++k) {
            const OPJ_SIZE_T off = (OPJ_SIZE_T)k * V97_STEP;
            V97_T x0 = V97_MUL(V97_LOAD(out1 + off), vkl);
            V97_T x1 = V97_MUL(V97_LOAD(h_row + off), vkh);
            V97_T t0 = s0[k], t1 = s1[k], t2 = s2[k], t3 = s3[k];

            x0 = V97_ADD(x0, V97_MUL(V97_ADD(t3, x1), vc1));
            t3 = V97_ADD(t3, V97_MUL(V97_ADD(t2, x0), vc2));
            t2 = V97_ADD(t2, V97_MUL(V97_ADD(t1, t3), vc3));
            t1 = V97_ADD(t1, V97_MUL(V97_ADD(t0, t2), vc4));

            V97_STORE(out0 + off, t0);
            V97_STORE(out1 + off, t1);
            s0[k] = t2;
            s1[k] = t3;
            s2[k] = x0;
            s3[k] = x1;
        }
    }

    /* m = 4: read l[4] from a[4], save a[5] to save_buf[5], overwrite a[4], a[5]. */
    {
        OPJ_FLOAT32* out0 = a + 4 * stride;
        OPJ_FLOAT32* out1 = a + 5 * stride;
        const OPJ_FLOAT32* h_row = h_base + 4 * stride;
        OPJ_FLOAT32* save1 = save_buf + 5 * save_stride;
        for (k = 0; k < nlanes; ++k) {
            const OPJ_SIZE_T off = (OPJ_SIZE_T)k * V97_STEP;
            V97_T x0 = V97_MUL(V97_LOAD(out0 + off), vkl);
            V97_T x1 = V97_MUL(V97_LOAD(h_row + off), vkh);
            V97_T t0 = s0[k], t1 = s1[k], t2 = s2[k], t3 = s3[k];

            V97_STORE(save1 + off, V97_LOAD(out1 + off));

            x0 = V97_ADD(x0, V97_MUL(V97_ADD(t3, x1), vc1));
            t3 = V97_ADD(t3, V97_MUL(V97_ADD(t2, x0), vc2));
            t2 = V97_ADD(t2, V97_MUL(V97_ADD(t1, t3), vc3));
            t1 = V97_ADD(t1, V97_MUL(V97_ADD(t0, t2), vc4));

            V97_STORE(out0 + off, t0);
            V97_STORE(out1 + off, t1);
            s0[k] = t2;
            s1[k] = t3;
            s2[k] = x0;
            s3[k] = x1;
        }
    }

    /* Phase 1: m >= 5, 2*m - 3 < sn: save a[2m-4] and a[2m-3] right before overwriting. */
    for (m = 5U; 2U * m - 3U < sn; ++m) {
        const OPJ_UINT32 r = 2U * m - 4U;
        OPJ_FLOAT32* out0 = a + (OPJ_SIZE_T)r * stride;
        OPJ_FLOAT32* out1 = a + (OPJ_SIZE_T)(r + 1U) * stride;
        const OPJ_FLOAT32* l_row = save_buf + (OPJ_SIZE_T)m * save_stride;
        const OPJ_FLOAT32* h_row = h_base + (OPJ_SIZE_T)m * stride;
        OPJ_FLOAT32* save0 = save_buf + (OPJ_SIZE_T)r * save_stride;
        OPJ_FLOAT32* save1 = save_buf + (OPJ_SIZE_T)(r + 1U) * save_stride;
        for (k = 0; k < nlanes; ++k) {
            const OPJ_SIZE_T off = (OPJ_SIZE_T)k * V97_STEP;
            V97_T x0 = V97_MUL(V97_LOAD(l_row + off), vkl);
            V97_T x1 = V97_MUL(V97_LOAD(h_row + off), vkh);
            V97_T t0 = s0[k], t1 = s1[k], t2 = s2[k], t3 = s3[k];

            V97_STORE(save0 + off, V97_LOAD(out0 + off));
            V97_STORE(save1 + off, V97_LOAD(out1 + off));

            x0 = V97_ADD(x0, V97_MUL(V97_ADD(t3, x1), vc1));
            t3 = V97_ADD(t3, V97_MUL(V97_ADD(t2, x0), vc2));
            t2 = V97_ADD(t2, V97_MUL(V97_ADD(t1, t3), vc3));
            t1 = V97_ADD(t1, V97_MUL(V97_ADD(t0, t2), vc4));

            V97_STORE(out0 + off, t0);
            V97_STORE(out1 + off, t1);
            s0[k] = t2;
            s1[k] = t3;
            s2[k] = x0;
            s3[k] = x1;
        }
    }

    /* Boundary step if sn is odd (2*m - 4 == sn - 1): save row sn - 1 only. */
    if (m < dn && 2U * m - 4U == sn - 1U) {
        const OPJ_UINT32 r = 2U * m - 4U;
        OPJ_FLOAT32* out0 = a + (OPJ_SIZE_T)r * stride;
        OPJ_FLOAT32* out1 = a + (OPJ_SIZE_T)(r + 1U) * stride;
        const OPJ_FLOAT32* l_row = save_buf + (OPJ_SIZE_T)m * save_stride;
        const OPJ_FLOAT32* h_row = h_base + (OPJ_SIZE_T)m * stride;
        OPJ_FLOAT32* save0 = save_buf + (OPJ_SIZE_T)r * save_stride;
        for (k = 0; k < nlanes; ++k) {
            const OPJ_SIZE_T off = (OPJ_SIZE_T)k * V97_STEP;
            V97_T x0 = V97_MUL(V97_LOAD(l_row + off), vkl);
            V97_T x1 = V97_MUL(V97_LOAD(h_row + off), vkh);
            V97_T t0 = s0[k], t1 = s1[k], t2 = s2[k], t3 = s3[k];

            V97_STORE(save0 + off, V97_LOAD(out0 + off));

            x0 = V97_ADD(x0, V97_MUL(V97_ADD(t3, x1), vc1));
            t3 = V97_ADD(t3, V97_MUL(V97_ADD(t2, x0), vc2));
            t2 = V97_ADD(t2, V97_MUL(V97_ADD(t1, t3), vc3));
            t1 = V97_ADD(t1, V97_MUL(V97_ADD(t0, t2), vc4));

            V97_STORE(out0 + off, t0);
            V97_STORE(out1 + off, t1);
            s0[k] = t2;
            s1[k] = t3;
            s2[k] = x0;
            s3[k] = x1;
        }
        ++m;
    }

    /* Phase 2: 2*m - 4 >= sn: target rows in h_base already read, write directly. */
    for (; m < dn; ++m) {
        const OPJ_UINT32 r = 2U * m - 4U;
        OPJ_FLOAT32* out0 = a + (OPJ_SIZE_T)r * stride;
        OPJ_FLOAT32* out1 = a + (OPJ_SIZE_T)(r + 1U) * stride;
        const OPJ_FLOAT32* l_row = save_buf + (OPJ_SIZE_T)m * save_stride;
        const OPJ_FLOAT32* h_row = h_base + (OPJ_SIZE_T)m * stride;
        for (k = 0; k < nlanes; ++k) {
            const OPJ_SIZE_T off = (OPJ_SIZE_T)k * V97_STEP;
            V97_T x0 = V97_MUL(V97_LOAD(l_row + off), vkl);
            V97_T x1 = V97_MUL(V97_LOAD(h_row + off), vkh);
            V97_T t0 = s0[k], t1 = s1[k], t2 = s2[k], t3 = s3[k];

            x0 = V97_ADD(x0, V97_MUL(V97_ADD(t3, x1), vc1));
            t3 = V97_ADD(t3, V97_MUL(V97_ADD(t2, x0), vc2));
            t2 = V97_ADD(t2, V97_MUL(V97_ADD(t1, t3), vc3));
            t1 = V97_ADD(t1, V97_MUL(V97_ADD(t0, t2), vc4));

            V97_STORE(out0 + off, t0);
            V97_STORE(out1 + off, t1);
            s0[k] = t2;
            s1[k] = t3;
            s2[k] = x0;
            s3[k] = x1;
        }
    }

    /* Epilogue: finish bottom boundary with exact (c + c) * left mirroring. */
    if (rh & 1U) {
        const OPJ_FLOAT32* l_last = save_buf + (OPJ_SIZE_T)(sn - 1U) * save_stride;
        OPJ_FLOAT32* out_m5 = a + (OPJ_SIZE_T)(rh - 5U) * stride;
        OPJ_FLOAT32* out_m4 = a + (OPJ_SIZE_T)(rh - 4U) * stride;
        OPJ_FLOAT32* out_m3 = a + (OPJ_SIZE_T)(rh - 3U) * stride;
        OPJ_FLOAT32* out_m2 = a + (OPJ_SIZE_T)(rh - 2U) * stride;
        OPJ_FLOAT32* out_m1 = a + (OPJ_SIZE_T)(rh - 1U) * stride;
        const V97_T vc1_2 = V97_ADD(vc1, vc1);
        const V97_T vc3_2 = V97_ADD(vc3, vc3);
        for (k = 0; k < nlanes; ++k) {
            const OPJ_SIZE_T off = (OPJ_SIZE_T)k * V97_STEP;
            V97_T t0 = s0[k], t1 = s1[k], t2 = s2[k], t3 = s3[k];
            V97_T x0 = V97_MUL(V97_LOAD(l_last + off), vkl);

            x0 = V97_ADD(x0, V97_MUL(vc1_2, t3));
            t3 = V97_ADD(t3, V97_MUL(V97_ADD(t2, x0), vc2));
            t2 = V97_ADD(t2, V97_MUL(V97_ADD(t1, t3), vc3));
            x0 = V97_ADD(x0, V97_MUL(vc3_2, t3));
            t1 = V97_ADD(t1, V97_MUL(V97_ADD(t0, t2), vc4));
            t3 = V97_ADD(t3, V97_MUL(V97_ADD(t2, x0), vc4));

            V97_STORE(out_m5 + off, t0);
            V97_STORE(out_m4 + off, t1);
            V97_STORE(out_m3 + off, t2);
            V97_STORE(out_m2 + off, t3);
            V97_STORE(out_m1 + off, x0);
        }
    } else {
        OPJ_FLOAT32* out_m4 = a + (OPJ_SIZE_T)(rh - 4U) * stride;
        OPJ_FLOAT32* out_m3 = a + (OPJ_SIZE_T)(rh - 3U) * stride;
        OPJ_FLOAT32* out_m2 = a + (OPJ_SIZE_T)(rh - 2U) * stride;
        OPJ_FLOAT32* out_m1 = a + (OPJ_SIZE_T)(rh - 1U) * stride;
        const V97_T vc2_2 = V97_ADD(vc2, vc2);
        const V97_T vc4_2 = V97_ADD(vc4, vc4);
        for (k = 0; k < nlanes; ++k) {
            const OPJ_SIZE_T off = (OPJ_SIZE_T)k * V97_STEP;
            V97_T t0 = s0[k], t1 = s1[k], t2 = s2[k], t3 = s3[k];

            t3 = V97_ADD(t3, V97_MUL(vc2_2, t2));
            t2 = V97_ADD(t2, V97_MUL(V97_ADD(t1, t3), vc3));
            t1 = V97_ADD(t1, V97_MUL(V97_ADD(t0, t2), vc4));
            t3 = V97_ADD(t3, V97_MUL(vc4_2, t2));

            V97_STORE(out_m4 + off, t0);
            V97_STORE(out_m3 + off, t1);
            V97_STORE(out_m2 + off, t2);
            V97_STORE(out_m1 + off, t3);
        }
    }
}

#ifdef HVC_DWT97_FUSED_2D_GRAY8
static INLINE void opj_v8dwt_pack_gray8_scalar(const OPJ_FLOAT32 *src,
        OPJ_UINT32 n, OPJ_BYTE *dst, const opj_dwt_gray8_t *g)
{
    const OPJ_FLOAT32 lo = (OPJ_FLOAT32)g->lo;
    const OPJ_FLOAT32 hi = (OPJ_FLOAT32)g->hi;
    OPJ_UINT32 i;
    for (i = 0; i < n; ++i) {
        OPJ_FLOAT32 val = src[i];
        OPJ_INT32 iv;
        if (!(val >= lo)) {
            val = lo;
        } else if (val > hi) {
            val = hi;
        }
        iv = (OPJ_INT32)rintf(val) + g->add;
        dst[i] = (OPJ_BYTE)((OPJ_UINT32)iv >> g->shr);
    }
}

/* Pack 4 float32x4 vectors (16 samples) to 16 bytes. */
#ifdef OPJ_DWT_SIMD_I32
static INLINE void opj_v8dwt_pack_gray8_16(V97_T v0, V97_T v1, V97_T v2, V97_T v3,
        OPJ_BYTE *dst, const opj_dwt_gray8_t *g)
{
    /* For centered 8-bit output, saturate to signed bytes and flip the
     * sign bit to add the level shift to all 16 samples at once. */
    if (g->shr == 0 && g->add == 128) {
        opj_simd_store_centered_u8x16(dst, v0, v1, v2, v3);
        return;
    }
    const opj_simd_f32x4_t vlo = opj_simd_f32_splat((OPJ_FLOAT32)g->lo);
    const opj_simd_f32x4_t vhi = opj_simd_f32_splat((OPJ_FLOAT32)g->hi);
    const opj_simd_i32x4_t vadd = opj_simd_i32_splat(g->add);
    const opj_simd_shr_t shr = opj_simd_shr_prep(g->shr);
    opj_simd_i32x4_t i0 = opj_simd_i32_shr(opj_simd_i32_add(opj_simd_f32_clamp_round_i32(v0, vlo, vhi), vadd), shr);
    opj_simd_i32x4_t i1 = opj_simd_i32_shr(opj_simd_i32_add(opj_simd_f32_clamp_round_i32(v1, vlo, vhi), vadd), shr);
    opj_simd_i32x4_t i2 = opj_simd_i32_shr(opj_simd_i32_add(opj_simd_f32_clamp_round_i32(v2, vlo, vhi), vadd), shr);
    opj_simd_i32x4_t i3 = opj_simd_i32_shr(opj_simd_i32_add(opj_simd_f32_clamp_round_i32(v3, vlo, vhi), vadd), shr);
    opj_simd_store_u8x16(dst, i0, i1, i2, i3);
}
#endif

/* One level of the inverse transform, from top to bottom. The finest one writes
 * bytes. The others leave up to eight rows at a time in a ring of sixteen, and
 * the next finer one reads at most four at a time and none twice. */
typedef struct opj_dwt97_pass {
    struct opj_dwt97_pass *lower;   /* its low band, if that is not in a */
    const opj_dwt97_bands_t *bands; /* the others, if they are not in a */
    const OPJ_FLOAT32 *a;           /* bands in the tile, or a low band */
    OPJ_UINT32 w;                   /* distance between rows of a */
    OPJ_UINT32 width, height;       /* of the output */
    OPJ_UINT32 first;               /* pair of rows to start with */
    OPJ_UINT32 next;                /* pair to read next, or 0 before the start */
    OPJ_UINT32 ready;               /* rows in the ring so far */
    const opj_dwt_gray8_t *g;       /* the output, or else a ring */
    OPJ_FLOAT32 *ring;
    OPJ_SIZE_T stride;              /* of the rows in the following */
    OPJ_FLOAT32 *state;             /* four rows */
    /* Eight rows, and one of dequantized coefficients. The levels share them,
     * as none keeps anything there while a lower one runs. */
    OPJ_FLOAT32 *temp, *loaded;
} opj_dwt97_pass_t;

/* The passes of a strip, at the start of its scratch memory. */
#define HVC_DWT97_PASSES_SIZE ((OPJ_DWT97_LEVELS * sizeof(opj_dwt97_pass_t) + 63U) & ~(OPJ_SIZE_T)63U)

/* Rows of 4096 samples would otherwise compete for the same cache sets. */
#define HVC_DWT97_ROW_STRIDE(rw) ((OPJ_SIZE_T)(((rw) + 15U) & ~15U) + 48U)

static INLINE OPJ_FLOAT32 *opj_dwt97_row(const opj_dwt97_pass_t *pass, OPJ_UINT32 y)
{
    return pass->ring + (OPJ_SIZE_T)(y & 15U) * pass->stride;
}

/* Where an output row goes, or NULL for rows outside the window. */
static INLINE OPJ_BYTE *opj_dwt97_gray8_row(const opj_dwt_gray8_t *g, OPJ_UINT32 y)
{
    return y >= g->y0 && y < g->y1 ? g->out + (OPJ_SIZE_T)(y - g->y0) * g->stride : NULL;
}

static INLINE void opj_dwt97_output_row(const OPJ_FLOAT32 *src, OPJ_UINT32 y,
        const opj_dwt97_pass_t *pass)
{
    const opj_dwt_gray8_t *const g = pass->g;
    if (!g) {
        memcpy(opj_dwt97_row(pass, y), src, pass->width * sizeof(*src));
        return;
    }
    OPJ_BYTE *dst = opj_dwt97_gray8_row(g, y);
    if (!dst) {
        return;
    }
    OPJ_UINT32 x = 0;
    OPJ_UINT32 rw = (OPJ_UINT32)g->stride;
    src += g->x0;
#ifdef OPJ_DWT_SIMD_I32
    for (; x + 16U <= rw; x += 16U) {
        opj_v8dwt_pack_gray8_16(V97_LOAD(src + x + 0U),
                                V97_LOAD(src + x + 4U),
                                V97_LOAD(src + x + 8U),
                                V97_LOAD(src + x + 12U),
                                dst + x, g);
    }
#endif
    if (x < rw) {
        opj_v8dwt_pack_gray8_scalar(src + x, rw - x, dst + x, g);
    }
}

/* Advance the vertical 9/7 lifting pipeline by batch (1..4) already-horizontal-
 * decoded (l_buf, h_buf) pairs, emitting 2 * batch float or gray8 rows
 * starting at r_base. Processes 16 columns at a time across the batch so the
 * 4-row state s0..s3 is loaded and stored once per batch. */
static INLINE void opj_dwt97_v_emit_batch(const opj_dwt97_pass_t *pass,
        const OPJ_FLOAT32* OPJ_RESTRICT l_buf, const OPJ_FLOAT32* OPJ_RESTRICT h_buf,
        OPJ_UINT32 r_base, OPJ_UINT32 batch)
{
    const opj_dwt_gray8_t *const g = pass->g;
    const OPJ_SIZE_T row_stride = pass->stride;
    /* Horizontal lifting needs the halo. Vertical columns are independent. */
    const OPJ_UINT32 left = g ? g->x0 : 0U;
    const OPJ_UINT32 rw = g ? (OPJ_UINT32)g->stride : pass->width;
    OPJ_FLOAT32 *OPJ_RESTRICT const s0 = pass->state + left;
    OPJ_FLOAT32 *OPJ_RESTRICT const s1 = s0 + row_stride;
    OPJ_FLOAT32 *OPJ_RESTRICT const s2 = s1 + row_stride;
    OPJ_FLOAT32 *OPJ_RESTRICT const s3 = s2 + row_stride;
    OPJ_UINT32 x = 0;
    l_buf += left;
    h_buf += left;
#ifdef OPJ_DWT_SIMD_I32
    const V97_T vkl = V97_SET1(opj_K);
    const V97_T vkh = V97_SET1(opj_two_invK);
    const V97_T vc1 = V97_SET1(-opj_dwt_delta);
    const V97_T vc2 = V97_SET1(-opj_dwt_gamma);
    const V97_T vc3 = V97_SET1(-opj_dwt_beta);
    const V97_T vc4 = V97_SET1(-opj_dwt_alpha);
    for (; x + 16U <= rw; x += 16U) {
        V97_T out_v[8][4];
        OPJ_UINT32 q, b;
        for (q = 0; q < 4U; ++q) {
            const OPJ_SIZE_T col = (OPJ_SIZE_T)x + (OPJ_SIZE_T)q * 4U;
            V97_T t0 = V97_LOAD(s0 + col);
            V97_T t1 = V97_LOAD(s1 + col);
            V97_T t2 = V97_LOAD(s2 + col);
            V97_T t3 = V97_LOAD(s3 + col);
            for (b = 0; b < batch; ++b) {
                V97_T x0 = V97_MUL(V97_LOAD(l_buf + (OPJ_SIZE_T)b * row_stride + col), vkl);
                V97_T x1 = V97_MUL(V97_LOAD(h_buf + (OPJ_SIZE_T)b * row_stride + col), vkh);
                x0 = V97_ADD(x0, V97_MUL(V97_ADD(t3, x1), vc1));
                t3 = V97_ADD(t3, V97_MUL(V97_ADD(t2, x0), vc2));
                t2 = V97_ADD(t2, V97_MUL(V97_ADD(t1, t3), vc3));
                t1 = V97_ADD(t1, V97_MUL(V97_ADD(t0, t2), vc4));
                out_v[2U * b + 0U][q] = t0;
                out_v[2U * b + 1U][q] = t1;
                t0 = t2;
                t1 = t3;
                t2 = x0;
                t3 = x1;
            }
            V97_STORE(s0 + col, t0);
            V97_STORE(s1 + col, t1);
            V97_STORE(s2 + col, t2);
            V97_STORE(s3 + col, t3);
        }
        for (b = 0; b < 2U * batch; ++b) {
            if (!g) {
                OPJ_FLOAT32 *dst = opj_dwt97_row(pass, r_base + b) + x;
                for (q = 0; q < 4U; ++q) {
                    V97_STORE(dst + 4U * q, out_v[b][q]);
                }
                continue;
            }
            OPJ_BYTE *dst = opj_dwt97_gray8_row(g, r_base + b);
            if (dst) {
                opj_v8dwt_pack_gray8_16(out_v[b][0], out_v[b][1], out_v[b][2], out_v[b][3],
                                        dst + x, g);
            }
        }
    }
#endif
    for (; x < rw; ++x) {
        OPJ_FLOAT32 t0 = s0[x], t1 = s1[x], t2 = s2[x], t3 = s3[x];
        OPJ_UINT32 b;
        for (b = 0; b < batch; ++b) {
            OPJ_FLOAT32 x0 = l_buf[(OPJ_SIZE_T)b * row_stride + x] * opj_K;
            OPJ_FLOAT32 x1 = h_buf[(OPJ_SIZE_T)b * row_stride + x] * opj_two_invK;
            x0 = x0 + ((t3 + x1) * (-opj_dwt_delta));
            t3 = t3 + ((t2 + x0) * (-opj_dwt_gamma));
            t2 = t2 + ((t1 + t3) * (-opj_dwt_beta));
            t1 = t1 + ((t0 + t2) * (-opj_dwt_alpha));
            OPJ_UINT32 y = r_base + 2U * b;
            if (g) {
                OPJ_BYTE *even = opj_dwt97_gray8_row(g, y);
                OPJ_BYTE *odd = opj_dwt97_gray8_row(g, y + 1U);
                if (even) {
                    opj_v8dwt_pack_gray8_scalar(&t0, 1U, even + x, g);
                }
                if (odd) {
                    opj_v8dwt_pack_gray8_scalar(&t1, 1U, odd + x, g);
                }
            } else {
                opj_dwt97_row(pass, y)[x] = t0;
                opj_dwt97_row(pass, y + 1U)[x] = t1;
            }
            t0 = t2;
            t1 = t3;
            t2 = x0;
            t3 = x1;
        }
        s0[x] = t0;
        s1[x] = t1;
        s2[x] = t2;
        s3[x] = t3;
    }
}

static INLINE void opj_dwt97_pad_row(OPJ_FLOAT32 *dst, OPJ_UINT32 rw)
{
#ifdef OPJ_DWT_SIMD_F32
    for (; rw & 3U; ++rw) {
        dst[rw] = 0.0f;
    }
#else
    OPJ_ARG_NOT_USED(dst);
    OPJ_ARG_NOT_USED(rw);
#endif
}

static void opj_dwt97_decode_band(opj_dwt97_pass_t *pass, OPJ_UINT32 p1, OPJ_BOOL is_last);

/* The block of a band sample, both counted from the start of the window. */
static INLINE const opj_dwt97_block_t *opj_dwt97_block(const opj_dwt97_bands_t *s,
        OPJ_UINT32 band, OPJ_UINT32 x, OPJ_UINT32 y)
{
    return s->blocks + ((band - 1U) * (OPJ_SIZE_T)s->blocks_h +
                        (((s->above + y) >> s->block_h) - (s->above >> s->block_h))) *
           s->blocks_w + (((s->left + x) >> s->block_w) - (s->left >> s->block_w));
}

/* Where a sample of the window is in its block. */
static INLINE OPJ_SIZE_T opj_dwt97_block_offset(const opj_dwt97_bands_t *s,
        const opj_dwt97_block_t *block, OPJ_UINT32 x, OPJ_UINT32 y)
{
    return ((s->above + y) & ((1U << s->block_h) - 1U)) * (OPJ_SIZE_T)block->stride +
           ((s->left + x) & ((1U << s->block_w) - 1U));
}

/* Dequantizes part of a row of a band. Returns OPJ_FALSE if it is all zero. */
static OPJ_BOOL opj_dwt97_load_row(const opj_dwt97_bands_t *s, OPJ_UINT32 band,
                                   OPJ_UINT32 x, OPJ_UINT32 y, OPJ_UINT32 width,
                                   OPJ_FLOAT32 *OPJ_RESTRICT dst)
{
    const opj_dwt97_block_t *block = opj_dwt97_block(s, band, x, y);
    const OPJ_FLOAT32 step = s->step[band - 1U];
    const OPJ_UINT32 size = 1U << s->block_w;
    OPJ_BOOL any = OPJ_FALSE;
    OPJ_UINT32 i, n;
    for (; width; x += n, width -= n, dst += n, ++block) {
        n = opj_uint_min(size - ((s->left + x) & (size - 1U)), width);
        if (!block->data) {
            memset(dst, 0, n * sizeof(*dst));
            continue;
        }
        any = OPJ_TRUE;
        if (block->wide) {
            const OPJ_INT16 *src = (const OPJ_INT16 *)block->data +
                                   opj_dwt97_block_offset(s, block, x, y);
            for (i = 0; i < n; ++i) {
                dst[i] = (OPJ_FLOAT32)src[i] * step;
            }
        } else {
            const OPJ_INT8 *src = (const OPJ_INT8 *)block->data +
                                  opj_dwt97_block_offset(s, block, x, y);
            for (i = 0; i < n; ++i) {
                dst[i] = (OPJ_FLOAT32)src[i] * step;
            }
        }
    }
    return any;
}

/* The horizontal pass over rows of the vertical high bands. */
static void opj_dwt97_read_high(const opj_dwt97_pass_t *pass, OPJ_UINT32 y,
                                OPJ_UINT32 count, OPJ_FLOAT32 *dst)
{
    const OPJ_UINT32 rw = pass->width, sn = (rw + 1U) / 2U, dn = rw / 2U;
    for (; count; --count, ++y, dst += pass->stride) {
        const OPJ_FLOAT32 *src = pass->loaded;
        if (!pass->bands) {
            src = pass->a + (OPJ_SIZE_T)((pass->height + 1U) / 2U + y) * pass->w;
        } else {
            const OPJ_BOOL lh = opj_dwt97_load_row(pass->bands, 2, 0, y, sn, pass->loaded);
            const OPJ_BOOL hh = opj_dwt97_load_row(pass->bands, 3, 0, y, dn, pass->loaded + sn);
            if (!lh && !hh) {
                memset(dst, 0, ((rw + 3U) & ~3U) * sizeof(*dst));
                continue;
            }
        }
        opj_v8dwt_decode_split(src + sn, 0, src, dst, NULL, 0, 0, 1U, rw, sn, dn);
        opj_dwt97_pad_row(dst, rw);
    }
}

/* Runs a lower level just far enough to have rows y to y + count. */
static void opj_dwt97_produce(opj_dwt97_pass_t *pass, OPJ_UINT32 y, OPJ_UINT32 count)
{
    if (pass->ready < y + count) {
        const OPJ_UINT32 pairs = pass->height / 2U;
        const OPJ_UINT32 end = opj_uint_min((y + count + 7U) / 8U * 4U, pairs);
        opj_dwt97_decode_band(pass, end, end + 2U > pairs);
    }
    assert(pass->ready >= y + count && pass->ready - y <= 16U);
}

static void opj_dwt97_read_low(const opj_dwt97_pass_t *pass, OPJ_UINT32 y,
                               OPJ_UINT32 count, OPJ_FLOAT32 *dst)
{
    const OPJ_UINT32 rw = pass->width, sn = (rw + 1U) / 2U, dn = rw / 2U;
    if (pass->lower) {
        opj_dwt97_produce(pass->lower, y, count);
    }
    for (; count; --count, ++y, dst += pass->stride) {
        const OPJ_FLOAT32 *const src = pass->lower ? opj_dwt97_row(pass->lower, y) :
                                       pass->a + (OPJ_SIZE_T)y * pass->w;
        const OPJ_FLOAT32 *high = pass->loaded;
        if (pass->bands) {
            opj_dwt97_load_row(pass->bands, 1, 0, y, dn, pass->loaded);
        } else {
            high = pass->a + (OPJ_SIZE_T)y * pass->w + sn;
        }
        opj_v8dwt_decode_split(high, 0, src, dst, NULL, 0, 0, 1U, rw, sn, dn);
        opj_dwt97_pad_row(dst, rw);
    }
}

#ifdef OPJ_SIMD_128
/* The final pass over four pairs of rows, for whole rows of centered 8-bit
 * output. It works on about 128 columns at a time, so everything between the
 * bands and the output stays in the L1 cache, reads the coefficients in place
 * and skips high bands without any. */
#define HVC_DWT97_PAIRS 64U
/* Samples carried to the next chunk, so that whole vectors are emitted. */
#define HVC_DWT97_CARRY 12U
#define HVC_DWT97_CHUNK (HVC_DWT97_CARRY + 2U * HVC_DWT97_PAIRS + 4U)

/* Feeds n pairs from column k to the horizontal pass over row y of the vertical
 * low bands, or of the high ones if low is NULL. Returns OPJ_FALSE if the
 * samples are all zero. They may not have been written. */
static OPJ_BOOL opj_dwt97_h_chunk(const opj_dwt97_bands_t *s, const OPJ_FLOAT32 *low,
                                  OPJ_UINT32 k, OPJ_UINT32 y, OPJ_UINT32 n,
                                  OPJ_FLOAT32 *dst, OPJ_FLOAT32 st[4])
{
    OPJ_FLOAT32 l_buf[HVC_DWT97_PAIRS], h_buf[HVC_DWT97_PAIRS];
    const OPJ_UINT32 size = 1U << s->block_w, high_band = low ? 1U : 3U;
    const OPJ_BOOL first = k == 0U;
    const opj_dwt97_block_t *l, *h;
    OPJ_UINT32 count;

    if (first) {
        if (!low) {
            opj_dwt97_load_row(s, 2, 0, y, 3U, l_buf);
        }
        opj_dwt97_load_row(s, high_band, 0, y, 3U, h_buf);
        opj_v8dwt_h_start(low ? low : l_buf, h_buf, dst, st);
        k = 3U;
        n -= 3U;
        dst += 2;
    }
    h = opj_dwt97_block(s, high_band, k, y);
    l = low ? h : opj_dwt97_block(s, 2, k, y);
    if (!low && !first && st[0] == 0.0f && st[1] == 0.0f && st[2] == 0.0f &&
            st[3] == 0.0f) {
        const OPJ_UINT32 blocks = ((s->left + k + n - 1U) >> s->block_w) -
                                  ((s->left + k) >> s->block_w) + 1U;
        OPJ_UINT32 i = 0;
        while (i < blocks && !l[i].data && !h[i].data) {
            ++i;
        }
        if (i == blocks) {
            return OPJ_FALSE;
        }
    }
    for (; n; n -= count, k += count, dst += 2U * count, ++l, ++h) {
        const opj_v8dwt_span_t none = { NULL, NULL, 0.0f };
        const opj_v8dwt_span_t lf = { low ? low + k : NULL, NULL, 0.0f };
        opj_v8dwt_span_t hq = none;
        count = opj_uint_min(size - ((s->left + k) & (size - 1U)), n);
        if (!h->wide && h->data) {
            hq.q = (const OPJ_INT8 *)h->data + opj_dwt97_block_offset(s, h, k, y);
            hq.step = s->step[high_band - 1U];
        }
        /* Constant NULLs select the formats at compile time. */
        if (low) {
            if (hq.q) {
                opj_v8dwt_h_lift_spans(lf, hq, count, dst, st);
                continue;
            }
            if (!h->data) {
                opj_v8dwt_h_lift_spans(lf, none, count, dst, st);
                continue;
            }
        } else if (!l->wide && !h->wide) {
            opj_v8dwt_span_t lq = none;
            if (l->data) {
                lq.q = (const OPJ_INT8 *)l->data + opj_dwt97_block_offset(s, l, k, y);
                lq.step = s->step[1];
                if (hq.q) {
                    opj_v8dwt_h_lift_spans(lq, hq, count, dst, st);
                } else {
                    opj_v8dwt_h_lift_spans(lq, none, count, dst, st);
                }
                continue;
            }
            if (hq.q) {
                opj_v8dwt_h_lift_spans(none, hq, count, dst, st);
                continue;
            }
        }
        if (!low) {
            opj_dwt97_load_row(s, 2, k, y, count, l_buf);
        }
        opj_dwt97_load_row(s, high_band, k, y, count, h_buf);
        opj_v8dwt_h_lift(low ? low + k : l_buf, h_buf, count, dst, st);
    }
    return OPJ_TRUE;
}

/* Vertical lifting of eight columns. h is NULL if the high bands are zero. */
static OPJ_ALWAYS_INLINE void opj_dwt97_v_chunk8(OPJ_FLOAT32 *const s[4], OPJ_UINT32 x,
        const OPJ_FLOAT32 (*l)[HVC_DWT97_CHUNK], const OPJ_FLOAT32 (*h)[HVC_DWT97_CHUNK],
        OPJ_UINT32 i, opj_simd_i16x8_t out[8])
{
    const opj_simd_f32x4_t vkl = opj_simd_f32_splat(opj_K);
    const opj_simd_f32x4_t vkh = opj_simd_f32_splat(opj_two_invK);
    const opj_simd_f32x4_t vc1 = opj_simd_f32_splat(-opj_dwt_delta);
    const opj_simd_f32x4_t vc2 = opj_simd_f32_splat(-opj_dwt_gamma);
    const opj_simd_f32x4_t vc3 = opj_simd_f32_splat(-opj_dwt_beta);
    const opj_simd_f32x4_t vc4 = opj_simd_f32_splat(-opj_dwt_alpha);
    opj_simd_f32x4_t t0[2], t1[2], t2[2], t3[2];
    OPJ_UINT32 b, q;
    for (q = 0; q < 2U; ++q) {
        t0[q] = opj_simd_f32_load(s[0] + x + 4U * q);
        t1[q] = opj_simd_f32_load(s[1] + x + 4U * q);
        t2[q] = opj_simd_f32_load(s[2] + x + 4U * q);
        t3[q] = opj_simd_f32_load(s[3] + x + 4U * q);
    }
    for (b = 0; b < 4U; ++b) {
        opj_simd_f32x4_t x0[2], x1[2];
        for (q = 0; q < 2U; ++q) {
            x0[q] = opj_simd_f32_mul(opj_simd_f32_load(l[b] + i + 4U * q), vkl);
            x1[q] = h ? opj_simd_f32_mul(opj_simd_f32_load(h[b] + i + 4U * q), vkh) :
                    opj_simd_f32_splat(0.0f);
            x0[q] = opj_simd_f32_add(x0[q], opj_simd_f32_mul(opj_simd_f32_add(t3[q], x1[q]), vc1));
            t3[q] = opj_simd_f32_add(t3[q], opj_simd_f32_mul(opj_simd_f32_add(t2[q], x0[q]), vc2));
            t2[q] = opj_simd_f32_add(t2[q], opj_simd_f32_mul(opj_simd_f32_add(t1[q], t3[q]), vc3));
            t1[q] = opj_simd_f32_add(t1[q], opj_simd_f32_mul(opj_simd_f32_add(t0[q], t2[q]), vc4));
        }
        out[2U * b] = opj_simd_pack_centered_i16x8(t0[0], t0[1]);
        out[2U * b + 1U] = opj_simd_pack_centered_i16x8(t1[0], t1[1]);
        for (q = 0; q < 2U; ++q) {
            t0[q] = t2[q];
            t1[q] = t3[q];
            t2[q] = x0[q];
            t3[q] = x1[q];
        }
    }
    for (q = 0; q < 2U; ++q) {
        opj_simd_f32_store(s[0] + x + 4U * q, t0[q]);
        opj_simd_f32_store(s[1] + x + 4U * q, t1[q]);
        opj_simd_f32_store(s[2] + x + 4U * q, t2[q]);
        opj_simd_f32_store(s[3] + x + 4U * q, t3[q]);
    }
}

static OPJ_ALWAYS_INLINE void opj_dwt97_v_chunk(OPJ_FLOAT32 *const s[4], OPJ_UINT32 x,
        const OPJ_FLOAT32 (*l)[HVC_DWT97_CHUNK], const OPJ_FLOAT32 (*h)[HVC_DWT97_CHUNK],
        OPJ_UINT32 width, OPJ_BYTE *const rows[8])
{
    OPJ_UINT32 i, j;
    for (i = 0; i < width; i += 16U) {
        opj_simd_i16x8_t left[8], right[8];
        opj_dwt97_v_chunk8(s, x + i, l, h, i, left);
        opj_dwt97_v_chunk8(s, x + i + 8U, l, h, i + 8U, right);
        for (j = 0; j < 8U; ++j) {
            if (rows[j]) {
                opj_simd_store_centered_u8x16_from_i16(rows[j] + x + i, left[j], right[j]);
            }
        }
    }
}

/* Pairs m to m + 3 of rows of a multiple of 16 samples, more than 128. */
static OPJ_NOINLINE void opj_dwt97_decode_batch(const opj_dwt97_pass_t *pass,
        OPJ_UINT32 m)
{
    const opj_dwt_gray8_t *const g = pass->g;
    const OPJ_UINT32 rw = pass->width;
    OPJ_FLOAT32 *const s[4] = { pass->state, pass->state + pass->stride,
                                pass->state + 2U * pass->stride,
                                pass->state + 3U * pass->stride };
    OPJ_FLOAT32 l[4][HVC_DWT97_CHUNK], h[4][HVC_DWT97_CHUNK];
    OPJ_FLOAT32 l_state[4][4], h_state[4][4];
    const OPJ_FLOAT32 *low[4];
    OPJ_BYTE *rows[8];
    OPJ_UINT32 b, k, n, x = 0, carry = 0;
    OPJ_BOOL carry_any = OPJ_FALSE;

    opj_dwt97_produce(pass->lower, m, 4U);
    for (b = 0; b < 4U; ++b) {
        low[b] = opj_dwt97_row(pass->lower, m + b);
        rows[2U * b] = opj_dwt97_gray8_row(g, 2U * (m + b) - 4U);
        rows[2U * b + 1U] = opj_dwt97_gray8_row(g, 2U * (m + b) - 3U);
    }
    for (k = 0;; k += n) {
        /* k is a multiple of 64, as code-blocks usually start at one. */
        const OPJ_BOOL last = rw / 2U - k <= HVC_DWT97_PAIRS;
        OPJ_UINT32 end, width;
        OPJ_BOOL coded[4], any = OPJ_FALSE;
        n = last ? rw / 2U - k : HVC_DWT97_PAIRS;
        end = last ? rw - x : 2U * (k + n) - 4U - x;
        width = end & ~15U;
        for (b = 0; b < 4U; ++b) {
            opj_dwt97_h_chunk(pass->bands, low[b], k, m + b, n, l[b] + carry, l_state[b]);
            coded[b] = opj_dwt97_h_chunk(pass->bands, NULL, k, m + b, n, h[b] + carry,
                                         h_state[b]);
            any |= coded[b];
            if (last) {
                opj_v8dwt_h_end(NULL, l[b] + end - 4U, l_state[b]);
            }
        }
        if (!any && !carry_any) {
            opj_dwt97_v_chunk(s, x, l, NULL, width, rows);
        } else {
            for (b = 0; b < 4U; ++b) {
                if (!carry_any) {
                    memset(h[b], 0, carry * sizeof(h[b][0]));
                }
                if (!coded[b]) {
                    memset(h[b] + carry, 0, (end - carry) * sizeof(h[b][0]));
                } else if (last) {
                    opj_v8dwt_h_end(NULL, h[b] + end - 4U, h_state[b]);
                }
            }
            opj_dwt97_v_chunk(s, x, l, h, width, rows);
        }
        if (last) {
            break;
        }
        carry = end - width;
        carry_any = any;
        for (b = 0; b < 4U; ++b) {
            memcpy(l[b], l[b] + width, HVC_DWT97_CARRY * sizeof(l[b][0]));
            memcpy(h[b], h[b] + width, HVC_DWT97_CARRY * sizeof(h[b][0]));
        }
        x += width;
    }
}
#endif

/* Transforms the pairs of rows from where the pass is up to p1. */
static void opj_dwt97_decode_band(opj_dwt97_pass_t *pass, OPJ_UINT32 p1, OPJ_BOOL is_last)
{
    const opj_dwt_gray8_t *const g = pass->g;
    const OPJ_UINT32 rw = pass->width, rh = pass->height, p0 = pass->first;
    const OPJ_UINT32 v_sn = (rh + 1U) / 2U, v_dn = rh / 2U;
    const OPJ_SIZE_T row_stride = pass->stride;
    OPJ_FLOAT32* s0 = pass->state;
    OPJ_FLOAT32* s1 = s0 + row_stride;
    OPJ_FLOAT32* s2 = s1 + row_stride;
    OPJ_FLOAT32* s3 = s2 + row_stride;
    OPJ_FLOAT32* l_buf = pass->temp;
    OPJ_FLOAT32* h_buf = l_buf + 4U * row_stride;
    const V97_T vkl = V97_SET1(opj_K);
    const V97_T vkh = V97_SET1(opj_two_invK);
    const V97_T vc1 = V97_SET1(-opj_dwt_delta);
    const V97_T vc2 = V97_SET1(-opj_dwt_gamma);
    const V97_T vc3 = V97_SET1(-opj_dwt_beta);
    const V97_T vc4 = V97_SET1(-opj_dwt_alpha);
    const OPJ_UINT32 m_end = is_last ? v_dn : (p1 + 2U);
    OPJ_UINT32 m, x;

    assert(rw >= 12U && rh >= 12U && v_sn >= 6U && v_dn >= 6U);
    assert(p0 == 0U || (p0 >= 2U && p0 <= v_dn - 2U));
    assert(is_last || (p1 > p0 && p1 <= v_dn - 2U));

    if (pass->next) {
        m = pass->next;
    } else if (p0 == 0U) {
        opj_dwt97_read_low(pass, 0, 3U, l_buf);
        opj_dwt97_read_high(pass, 0, 3U, h_buf);
        for (x = 0; x < rw; x += V97_STEP) {
            V97_T x0 = V97_MUL(V97_LOAD(l_buf + x), vkl);
            V97_T x1 = V97_MUL(V97_LOAD(h_buf + x), vkh);
            V97_T x2 = V97_MUL(V97_LOAD(l_buf + row_stride + x), vkl);
            V97_T x3 = V97_MUL(V97_LOAD(h_buf + row_stride + x), vkh);
            V97_T x4 = V97_MUL(V97_LOAD(l_buf + 2U * row_stride + x), vkl);
            V97_T x5 = V97_MUL(V97_LOAD(h_buf + 2U * row_stride + x), vkh);

            x0 = V97_ADD(x0, V97_MUL(V97_ADD(x1, x1), vc1));
            x2 = V97_ADD(x2, V97_MUL(V97_ADD(x1, x3), vc1));
            x4 = V97_ADD(x4, V97_MUL(V97_ADD(x3, x5), vc1));
            x1 = V97_ADD(x1, V97_MUL(V97_ADD(x0, x2), vc2));
            x3 = V97_ADD(x3, V97_MUL(V97_ADD(x2, x4), vc2));
            x0 = V97_ADD(x0, V97_MUL(V97_ADD(x1, x1), vc3));
            x2 = V97_ADD(x2, V97_MUL(V97_ADD(x1, x3), vc3));
            x1 = V97_ADD(x1, V97_MUL(V97_ADD(x0, x2), vc4));

            V97_STORE(l_buf + x, x0);
            V97_STORE(l_buf + row_stride + x, x1);
            V97_STORE(s0 + x, x2);
            V97_STORE(s1 + x, x3);
            V97_STORE(s2 + x, x4);
            V97_STORE(s3 + x, x5);
        }
        opj_dwt97_output_row(l_buf, 0, pass);
        opj_dwt97_output_row(l_buf + row_stride, 1, pass);
        m = 3U;
    } else {
        /* Warm up exact steady-state (S2[p0], D1[p0], S1[p0+1], H0[p0+1]) from
         * L[p0-1..p0+1] and H[p0-2..p0+1]. */
        opj_dwt97_read_low(pass, p0 - 1U, 3U, l_buf);
        opj_dwt97_read_high(pass, p0 - 2U, 4U, h_buf);
        for (x = 0; x < rw; x += V97_STEP) {
            V97_T t3 = V97_MUL(V97_LOAD(h_buf + x), vkh);
            V97_T x0, x1, t0, t1, t2;

            x0 = V97_MUL(V97_LOAD(l_buf + x), vkl);
            x1 = V97_MUL(V97_LOAD(h_buf + row_stride + x), vkh);
            t2 = V97_ADD(x0, V97_MUL(V97_ADD(t3, x1), vc1));
            t3 = x1;

            x0 = V97_MUL(V97_LOAD(l_buf + row_stride + x), vkl);
            x1 = V97_MUL(V97_LOAD(h_buf + 2U * row_stride + x), vkh);
            x0 = V97_ADD(x0, V97_MUL(V97_ADD(t3, x1), vc1));
            t1 = V97_ADD(t3, V97_MUL(V97_ADD(t2, x0), vc2));
            t2 = x0;
            t3 = x1;

            x0 = V97_MUL(V97_LOAD(l_buf + 2U * row_stride + x), vkl);
            x1 = V97_MUL(V97_LOAD(h_buf + 3U * row_stride + x), vkh);
            x0 = V97_ADD(x0, V97_MUL(V97_ADD(t3, x1), vc1));
            t3 = V97_ADD(t3, V97_MUL(V97_ADD(t2, x0), vc2));
            t0 = V97_ADD(t2, V97_MUL(V97_ADD(t1, t3), vc3));

            V97_STORE(s0 + x, t0);
            V97_STORE(s1 + x, t3);
            V97_STORE(s2 + x, x0);
            V97_STORE(s3 + x, x1);
        }
        m = p0 + 2U;
    }

#ifdef OPJ_SIMD_128
    if (g && pass->lower && pass->bands && g->x0 == 0U && g->stride == rw && g->shr == 0 &&
            g->add == 128 && rw > 2U * HVC_DWT97_PAIRS && rw % 16U == 0U) {
        for (; m + 4U <= m_end; m += 4U) {
            opj_dwt97_decode_batch(pass, m);
        }
    }
#endif
    for (; m + 4U <= m_end; m += 4U) {
        opj_dwt97_read_low(pass, m, 4U, l_buf);
        opj_dwt97_read_high(pass, m, 4U, h_buf);
        opj_dwt97_v_emit_batch(pass, l_buf, h_buf, 2U * m - 4U, 4U);
    }
    if (m < m_end) {
        OPJ_UINT32 rem = m_end - m;
        opj_dwt97_read_low(pass, m, rem, l_buf);
        opj_dwt97_read_high(pass, m, rem, h_buf);
        opj_dwt97_v_emit_batch(pass, l_buf, h_buf, 2U * m - 4U, rem);
    }

    pass->next = m_end;
    pass->ready = is_last ? rh : 2U * m_end - 4U;
    if (!is_last) {
        return;
    }

    if (rh & 1U) {
        const V97_T vc1_2 = V97_ADD(vc1, vc1);
        const V97_T vc3_2 = V97_ADD(vc3, vc3);
        opj_dwt97_read_low(pass, v_sn - 1U, 1U, l_buf);
        for (x = 0; x < rw; x += V97_STEP) {
            V97_T t0 = V97_LOAD(s0 + x);
            V97_T t1 = V97_LOAD(s1 + x);
            V97_T t2 = V97_LOAD(s2 + x);
            V97_T t3 = V97_LOAD(s3 + x);
            V97_T x0 = V97_MUL(V97_LOAD(l_buf + x), vkl);

            x0 = V97_ADD(x0, V97_MUL(vc1_2, t3));
            t3 = V97_ADD(t3, V97_MUL(V97_ADD(t2, x0), vc2));
            t2 = V97_ADD(t2, V97_MUL(V97_ADD(t1, t3), vc3));
            x0 = V97_ADD(x0, V97_MUL(vc3_2, t3));
            t1 = V97_ADD(t1, V97_MUL(V97_ADD(t0, t2), vc4));
            t3 = V97_ADD(t3, V97_MUL(V97_ADD(t2, x0), vc4));

            V97_STORE(s0 + x, t0);
            V97_STORE(s1 + x, t1);
            V97_STORE(s2 + x, t2);
            V97_STORE(s3 + x, t3);
            V97_STORE(l_buf + x, x0);
        }
        opj_dwt97_output_row(s0, rh - 5U, pass);
        opj_dwt97_output_row(s1, rh - 4U, pass);
        opj_dwt97_output_row(s2, rh - 3U, pass);
        opj_dwt97_output_row(s3, rh - 2U, pass);
        opj_dwt97_output_row(l_buf, rh - 1U, pass);
    } else {
        const V97_T vc2_2 = V97_ADD(vc2, vc2);
        const V97_T vc4_2 = V97_ADD(vc4, vc4);
        for (x = 0; x < rw; x += V97_STEP) {
            V97_T t0 = V97_LOAD(s0 + x);
            V97_T t1 = V97_LOAD(s1 + x);
            V97_T t2 = V97_LOAD(s2 + x);
            V97_T t3 = V97_LOAD(s3 + x);

            t3 = V97_ADD(t3, V97_MUL(vc2_2, t2));
            t2 = V97_ADD(t2, V97_MUL(V97_ADD(t1, t3), vc3));
            t1 = V97_ADD(t1, V97_MUL(V97_ADD(t0, t2), vc4));
            t3 = V97_ADD(t3, V97_MUL(vc4_2, t2));

            V97_STORE(s0 + x, t0);
            V97_STORE(s1 + x, t1);
            V97_STORE(s2 + x, t2);
            V97_STORE(s3 + x, t3);
        }
        opj_dwt97_output_row(s0, rh - 4U, pass);
        opj_dwt97_output_row(s1, rh - 3U, pass);
        opj_dwt97_output_row(s2, rh - 2U, pass);
        opj_dwt97_output_row(s3, rh - 1U, pass);
    }
}

/* Floats that the passes need for an output of rw samples per row, or 0 on overflow. */
static OPJ_SIZE_T opj_dwt97_passes_samples(OPJ_UINT32 depth, OPJ_UINT32 rw)
{
    const OPJ_SIZE_T limit = (SIZE_MAX - HVC_DWT97_PASSES_SIZE) / sizeof(OPJ_FLOAT32);
    OPJ_SIZE_T stride, samples;
    if (rw > SIZE_MAX - 64U) {
        return 0U;
    }
    stride = HVC_DWT97_ROW_STRIDE((OPJ_SIZE_T)rw);
    if (stride > limit / 13U) {
        return 0U;
    }
    samples = 13U * stride;
    while (--depth) {
        rw = rw / 2U + (rw & 1U);
        stride = HVC_DWT97_ROW_STRIDE((OPJ_SIZE_T)rw);
        if (stride > (limit - samples) / 20U) {
            return 0U;
        }
        samples += 20U * stride;
    }
    return samples;
}

/* Prepares the passes over the finest levels, that one first. The bands are all
 * in a, or its low band is that of the coarsest pass and bands has the others. */
static void opj_dwt97_passes_init(opj_dwt97_pass_t *passes, OPJ_UINT32 depth,
                                  const OPJ_FLOAT32 *a, OPJ_UINT32 w, OPJ_UINT32 rw, OPJ_UINT32 rh,
                                  const opj_dwt97_bands_t *bands, const opj_dwt_gray8_t *g,
                                  OPJ_FLOAT32 *scratch)
{
    OPJ_UINT32 i;
    memset(passes, 0, depth * sizeof(*passes));
    for (i = 0; i < depth; ++i) {
        opj_dwt97_pass_t *const pass = &passes[i];
        pass->lower = i + 1U < depth ? pass + 1 : NULL;
        pass->bands = bands ? &bands[i] : NULL;
        pass->a = a;
        pass->w = w;
        pass->width = rw;
        pass->height = rh;
        pass->stride = HVC_DWT97_ROW_STRIDE(rw);
        pass->state = scratch;
        scratch += 4U * pass->stride;
        if (i == 0U) {
            pass->g = g;
            pass->temp = scratch;
            pass->loaded = scratch + 8U * pass->stride;
            scratch += 9U * pass->stride;
        } else {
            pass->temp = passes->temp;
            pass->loaded = passes->loaded;
            pass->ring = scratch;
            scratch += 16U * pass->stride;
        }
        rw = (rw + 1U) / 2U;
        rh = (rh + 1U) / 2U;
    }
}

/* Starts at a pair of rows, 0 or at least 2, and at least 2 from the end. Then a
 * pass needs low rows from the preceding one. */
static void opj_dwt97_passes_start(opj_dwt97_pass_t *pass, OPJ_UINT32 first)
{
    for (; pass; pass = pass->lower) {
        pass->first = opj_uint_min(first, pass->height / 2U - 2U);
        pass->next = pass->ready = 0U;
        first = first >= 5U ? (first - 1U) / 2U : 0U;
    }
}

static void opj_dwt97_decode_2d_gray8_band(const OPJ_FLOAT32 *a, OPJ_FLOAT32 *scratch,
        OPJ_UINT32 w, OPJ_UINT32 rw, OPJ_UINT32 rh, OPJ_UINT32 p0, OPJ_UINT32 p1,
        OPJ_BOOL is_last, const opj_dwt_gray8_t *g, OPJ_BOOL two_levels)
{
    opj_dwt97_pass_t passes[2];
    opj_dwt97_passes_init(passes, two_levels ? 2U : 1U, a, w, rw, rh, NULL, g, scratch);
    opj_dwt97_passes_start(passes, p0);
    opj_dwt97_decode_band(passes, p1, is_last);
}

typedef struct {
    const OPJ_FLOAT32* a;
    OPJ_FLOAT32* scratch;
    OPJ_UINT32 w;
    OPJ_UINT32 rw;
    OPJ_UINT32 rh;
    OPJ_UINT32 p0;
    OPJ_UINT32 p1;
    OPJ_BOOL is_last;
    opj_dwt_gray8_t gray8;
    OPJ_BOOL two_levels;
} opj_dwt97_decode_2d_gray8_job_t;

static void opj_dwt97_decode_2d_gray8_func(void* user_data, opj_tls_t* tls)
{
    opj_dwt97_decode_2d_gray8_job_t* job =
        (opj_dwt97_decode_2d_gray8_job_t*)user_data;
    (void)tls;

    opj_dwt97_decode_2d_gray8_band(job->a, job->scratch, job->w, job->rw, job->rh,
                                   job->p0, job->p1, job->is_last, &job->gray8, job->two_levels);
    opj_free(job);
}
#endif

#undef V97_T
#undef V97_STEP
#undef V97_SET1
#undef V97_LOAD
#undef V97_STORE
#undef V97_ADD
#undef V97_MUL
#undef V97_MAX_LANES

/* Vertical pass over nb_columns (a multiple of NB_ELTS_V8) of a. Strip s
 * uses the buffer at v->wavelet + s * rh. */
static void opj_v8dwt_decode_v_strips(const opj_v8dwt_t* v,
                                      OPJ_FLOAT32* OPJ_RESTRICT a,
                                      OPJ_UINT32 width,
                                      OPJ_UINT32 rh,
                                      OPJ_UINT32 nb_columns)
{
    opj_v8dwt_t dwt[HVC_V8_STRIPS];
    OPJ_UINT32 i, j, k, s, count;
    /* Scale while copying in, saving a pass over the buffer. Each sample gets
     * the same single multiply as in step1. */
    const OPJ_BOOL scaled = opj_v8dwt_has_lifting(v);
    const OPJ_FLOAT32 kl = scaled ? opj_K : 1.0f;
    const OPJ_FLOAT32 kh = scaled ? opj_two_invK : 1.0f;

    if (v->cas == 0 && rh >= 12U &&
            v->win_l_x0 == 0U && v->win_l_x1 == (OPJ_UINT32)v->sn &&
            v->win_h_x0 == 0U && v->win_h_x1 == (OPJ_UINT32)v->dn) {
        OPJ_FLOAT32* save_buf = (OPJ_FLOAT32*)v->wavelet;
        const OPJ_UINT32 full_w = HVC_V8_STRIPS * NB_ELTS_V8;
        for (j = 0; j + full_w <= nb_columns; j += full_w) {
            opj_v8dwt_decode_v_pipelined(a + j, save_buf, (OPJ_SIZE_T)width,
                                         rh, (OPJ_UINT32)v->sn, (OPJ_UINT32)v->dn,
                                         full_w);
        }
        if (j < nb_columns) {
            opj_v8dwt_decode_v_pipelined(a + j, save_buf, (OPJ_SIZE_T)width,
                                         rh, (OPJ_UINT32)v->sn, (OPJ_UINT32)v->dn,
                                         nb_columns - j);
        }
        return;
    }

    for (s = 0; s < HVC_V8_STRIPS; ++s) {
        dwt[s] = *v;
        dwt[s].wavelet = v->wavelet + s * (OPJ_SIZE_T)rh;
    }
    for (j = 0; j < nb_columns; j += count * NB_ELTS_V8) {
        const OPJ_FLOAT32* OPJ_RESTRICT l = a + j;
        const OPJ_FLOAT32* OPJ_RESTRICT h = l + (OPJ_UINT32)v->sn * (OPJ_SIZE_T)width;

        count = opj_uint_min(HVC_V8_STRIPS, (nb_columns - j) / NB_ELTS_V8);
        for (i = v->win_l_x0; i < v->win_l_x1; ++i) {
            for (s = 0; s < count; ++s) {
                OPJ_FLOAT32* OPJ_RESTRICT dst = dwt[s].wavelet[v->cas + i * 2].f;
                const OPJ_FLOAT32* src = &l[i * (OPJ_SIZE_T)width + s * NB_ELTS_V8];
                for (k = 0; k < NB_ELTS_V8; ++k) {
                    dst[k] = src[k] * kl;
                }
            }
        }
        for (i = v->win_h_x0; i < v->win_h_x1; ++i) {
            for (s = 0; s < count; ++s) {
                OPJ_FLOAT32* OPJ_RESTRICT dst = dwt[s].wavelet[1 - v->cas + i * 2].f;
                const OPJ_FLOAT32* src = &h[i * (OPJ_SIZE_T)width + s * NB_ELTS_V8];
                for (k = 0; k < NB_ELTS_V8; ++k) {
                    dst[k] = src[k] * kh;
                }
            }
        }
        for (s = 0; s < count; ++s) {
            opj_v8dwt_decode_scaled(&dwt[s], scaled);
        }
        for (i = 0; i < rh; ++i) {
            for (s = 0; s < count; ++s) {
                memcpy(&a[i * (OPJ_SIZE_T)width + j + s * NB_ELTS_V8], &dwt[s].wavelet[i],
                       NB_ELTS_V8 * sizeof(OPJ_FLOAT32));
            }
        }
    }
}

/* Levels below this area decode faster on the calling thread than split into
 * pool jobs. */
#define HVC_DWT97_MIN_JOB_AREA (512 * 512)

typedef struct {
    opj_v8dwt_t h;
    OPJ_UINT32 rw;
    OPJ_UINT32 w;
    OPJ_FLOAT32 * OPJ_RESTRICT aj;
    OPJ_UINT32 nb_rows;
} opj_dwt97_decode_h_job_t;

static void opj_dwt97_decode_h_func(void* user_data, opj_tls_t* tls)
{
    OPJ_UINT32 j;
    opj_dwt97_decode_h_job_t* job;
    OPJ_FLOAT32 * OPJ_RESTRICT aj;
    OPJ_UINT32 w;
    (void)tls;

    job = (opj_dwt97_decode_h_job_t*)user_data;
    w = job->w;

    assert((job->nb_rows % NB_ELTS_V8) == 0);

    aj = job->aj;
    for (j = 0; j + NB_ELTS_V8 <= job->nb_rows; j += NB_ELTS_V8) {
        opj_v8dwt_decode_h(&job->h, aj, w, job->rw);

        aj += w * NB_ELTS_V8;
    }

    opj_free(job);
}


typedef struct {
    opj_v8dwt_t v;
    OPJ_UINT32 rh;
    OPJ_UINT32 w;
    OPJ_FLOAT32 * OPJ_RESTRICT aj;
    OPJ_UINT32 nb_columns;
} opj_dwt97_decode_v_job_t;

static void opj_dwt97_decode_v_func(void* user_data, opj_tls_t* tls)
{
    opj_dwt97_decode_v_job_t* job;
    (void)tls;

    job = (opj_dwt97_decode_v_job_t*)user_data;

    assert((job->nb_columns % NB_ELTS_V8) == 0);

    opj_v8dwt_decode_v_strips(&job->v, job->aj, job->w, job->rh, job->nb_columns);

    opj_free(job);
}


/* <summary>                             */
/* Inverse 9-7 wavelet transform in 2-D. */
/* </summary>                            */
static
OPJ_BOOL opj_dwt_decode_tile_97(opj_thread_pool_t* tp,
                                opj_tcd_tilecomp_t* OPJ_RESTRICT tilec,
                                OPJ_UINT32 w,   /* row length of tilec->data */
                                OPJ_UINT32 numres,
                                const opj_dwt_gray8_t* gray8_out,
                                OPJ_BOOL* gray8_done)
{
    opj_v8dwt_t h;
    opj_v8dwt_t v;

    opj_tcd_resolution_t* res = tilec->resolutions;

    OPJ_UINT32 rw = (OPJ_UINT32)(res->x1 -
                                 res->x0);    /* width of the resolution level computed */
    OPJ_UINT32 rh = (OPJ_UINT32)(res->y1 -
                                 res->y0);    /* height of the resolution level computed */

    OPJ_SIZE_T l_data_size;
    const int num_threads = opj_dwt_num_threads(tp);
    /* Each job works in its own slice of one scratch buffer, allocated once
     * for all levels. */
    const OPJ_SIZE_T num_slices = num_threads > 1 ? (OPJ_SIZE_T)num_threads : 1;
    OPJ_SIZE_T slice;
#ifdef HVC_DWT97_FUSED_2D_GRAY8
    OPJ_BOOL two_levels = OPJ_FALSE;
#endif

    if (numres == 1) {
        return OPJ_TRUE;
    }

    /* A slice holds 32 rows. For two levels, allow 16 full-width
     * scratch rows, 16 half-width scratch rows and 16 half-width
     * output rows, each with the padding of HVC_DWT97_ROW_STRIDE. */
    l_data_size = opj_dwt_max_resolution(res, numres);
    l_data_size = ((l_data_size + 31U) & ~(OPJ_SIZE_T)31U) + 128U;
    /* overflow check */
    if (l_data_size > (SIZE_MAX / sizeof(opj_v8_t) / HVC_V8_STRIPS / num_slices)) {
        /* FIXME event manager error callback */
        return OPJ_FALSE;
    }
    slice = HVC_V8_STRIPS * l_data_size;
    h.wavelet = (opj_v8_t*) opj_aligned_malloc(num_slices * slice *
                                               sizeof(opj_v8_t));
    if (!h.wavelet) {
        /* FIXME event manager error callback */
        return OPJ_FALSE;
    }
    v.wavelet = h.wavelet;

    while (--numres) {
        OPJ_FLOAT32 * OPJ_RESTRICT aj = (OPJ_FLOAT32*) tilec->data;
        OPJ_UINT32 j;

        h.sn = (OPJ_INT32)rw;
        v.sn = (OPJ_INT32)rh;

        ++res;

        rw = (OPJ_UINT32)(res->x1 -
                          res->x0);   /* width of the resolution level computed */
        rh = (OPJ_UINT32)(res->y1 -
                          res->y0);   /* height of the resolution level computed */

        h.dn = (OPJ_INT32)(rw - (OPJ_UINT32)h.sn);
        h.cas = res->x0 % 2;

        h.win_l_x0 = 0;
        h.win_l_x1 = (OPJ_UINT32)h.sn;
        h.win_h_x0 = 0;
        h.win_h_x1 = (OPJ_UINT32)h.dn;

        v.dn = (OPJ_INT32)(rh - (OPJ_UINT32)v.sn);
        v.cas = res->y0 % 2;
        v.win_l_x0 = 0;
        v.win_l_x1 = (OPJ_UINT32)v.sn;
        v.win_h_x0 = 0;
        v.win_h_x1 = (OPJ_UINT32)v.dn;

#ifdef HVC_DWT97_FUSED_2D_GRAY8
        /* Leave the penultimate coefficients untouched. Each final band
         * will synthesize just the low rows it needs, including its halo. */
        if (numres == 2U && gray8_out && !res->x0 && !res->y0 &&
                !res[1].x0 && !res[1].y0 && rw >= 64U && rh >= 64U) {
            two_levels = OPJ_TRUE;
            continue;
        }
        if (numres == 1U && gray8_out != NULL &&
                h.cas == 0 && v.cas == 0 && rw >= 12U && rh >= 12U) {
            opj_dwt_gray8_t g8_level = *gray8_out;
            OPJ_UINT32 dn = (OPJ_UINT32)v.dn;
            OPJ_UINT32 num_jobs = 1U;
            if (!g8_level.stride) {
                g8_level.stride = rw;
            }
            if (num_threads > 1 && rh >= 24U &&
                    (OPJ_SIZE_T)rw * rh >= HVC_DWT97_MIN_JOB_AREA) {
                num_jobs = (OPJ_UINT32)num_threads;
                if (num_jobs > dn / 3U) {
                    num_jobs = dn / 3U;
                }
            }
            if (num_jobs <= 1U) {
                opj_dwt97_decode_2d_gray8_band(aj, (OPJ_FLOAT32*)h.wavelet,
                                               w, rw, rh, 0U, dn, OPJ_TRUE,
                                               &g8_level, two_levels);
            } else {
                for (j = 0; j < num_jobs; ++j) {
                    opj_dwt97_decode_2d_gray8_job_t* job =
                        (opj_dwt97_decode_2d_gray8_job_t*)opj_malloc(sizeof(*job));
                    if (!job) {
                        opj_thread_pool_wait_completion(tp, 0);
                        opj_aligned_free(h.wavelet);
                        return OPJ_FALSE;
                    }
                    job->a = aj;
                    job->scratch = (OPJ_FLOAT32*)(h.wavelet + j * slice);
                    job->w = w;
                    job->rw = rw;
                    job->rh = rh;
                    job->p0 = (j == 0U) ? 0U :
                              (OPJ_UINT32)(((OPJ_SIZE_T)j * dn) / num_jobs);
                    job->p1 = (j + 1U == num_jobs) ? dn :
                              (OPJ_UINT32)(((OPJ_SIZE_T)(j + 1U) * dn) / num_jobs);
                    job->is_last = (j + 1U == num_jobs);
                    job->gray8 = g8_level;
                    job->two_levels = two_levels;
                    if (!opj_thread_pool_submit_job(tp,
                                                    opj_dwt97_decode_2d_gray8_func,
                                                    job)) {
                        opj_free(job);
                        opj_thread_pool_wait_completion(tp, 0);
                        opj_aligned_free(h.wavelet);
                        return OPJ_FALSE;
                    }
                }
                opj_thread_pool_wait_completion(tp, 0);
            }
            if (gray8_done) {
                *gray8_done = OPJ_TRUE;
            }
            break;
        }
#else
        (void)gray8_out;
        (void)gray8_done;
#endif

        if (num_threads <= 1 || rh < 2 * NB_ELTS_V8 ||
                (OPJ_SIZE_T)rw * rh < HVC_DWT97_MIN_JOB_AREA) {
            for (j = 0; j + (NB_ELTS_V8 - 1) < rh; j += NB_ELTS_V8) {
                opj_v8dwt_decode_h(&h, aj, w, rw);

                aj += w * NB_ELTS_V8;
            }
        } else {
            OPJ_UINT32 num_jobs = (OPJ_UINT32)num_threads;
            OPJ_UINT32 step_j;

            if ((rh / NB_ELTS_V8) < num_jobs) {
                num_jobs = rh / NB_ELTS_V8;
            }
            step_j = ((rh / num_jobs) / NB_ELTS_V8) * NB_ELTS_V8;
            for (j = 0; j < num_jobs; j++) {
                opj_dwt97_decode_h_job_t* job;

                job = (opj_dwt97_decode_h_job_t*) opj_malloc(sizeof(opj_dwt97_decode_h_job_t));
                if (!job) {
                    opj_thread_pool_wait_completion(tp, 0);
                    opj_aligned_free(h.wavelet);
                    return OPJ_FALSE;
                }
                job->h.wavelet = h.wavelet + j * slice;
                job->h.dn = h.dn;
                job->h.sn = h.sn;
                job->h.cas = h.cas;
                job->h.win_l_x0 = h.win_l_x0;
                job->h.win_l_x1 = h.win_l_x1;
                job->h.win_h_x0 = h.win_h_x0;
                job->h.win_h_x1 = h.win_h_x1;
                job->rw = rw;
                job->w = w;
                job->aj = aj;
                job->nb_rows = (j + 1 == num_jobs) ? (rh & (OPJ_UINT32)~
                                                      (NB_ELTS_V8 - 1)) - j * step_j : step_j;
                aj += w * job->nb_rows;
                if (!opj_thread_pool_submit_job(tp, opj_dwt97_decode_h_func, job)) {
                    opj_free(job);
                    opj_thread_pool_wait_completion(tp, 0);
                    opj_aligned_free(h.wavelet);
                    return OPJ_FALSE;
                }
            }
            opj_thread_pool_wait_completion(tp, 0);
            j = rh & (OPJ_UINT32)~(NB_ELTS_V8 - 1);
        }

        if (j < rh) {
            OPJ_UINT32 k;
            opj_v8dwt_interleave_h(&h, aj, w, rh - j);
            opj_v8dwt_decode(&h);
            for (k = 0; k < rw; k++) {
                OPJ_UINT32 l;
                for (l = 0; l < rh - j; l++) {
                    aj[k + (OPJ_SIZE_T)w  * l ] = h.wavelet[k].f[l];
                }
            }
        }

        aj = (OPJ_FLOAT32*) tilec->data;
        if (num_threads <= 1 || rw < 2 * NB_ELTS_V8 ||
                (OPJ_SIZE_T)rw * rh < HVC_DWT97_MIN_JOB_AREA) {
            j = rw & (OPJ_UINT32)~(NB_ELTS_V8 - 1);
            opj_v8dwt_decode_v_strips(&v, aj, w, rh, j);
            aj += j;
        } else {
            OPJ_UINT32 num_jobs = (OPJ_UINT32)num_threads;
            OPJ_UINT32 pref_align = HVC_V8_STRIPS * NB_ELTS_V8;
            OPJ_UINT32 align = (rw >= num_jobs * pref_align) ?
                               pref_align : NB_ELTS_V8;
            OPJ_UINT32 step_j;

            if ((rw / align) < num_jobs) {
                num_jobs = rw / align;
            }
            step_j = ((rw / num_jobs) / align) * align;
            for (j = 0; j < num_jobs; j++) {
                opj_dwt97_decode_v_job_t* job;

                job = (opj_dwt97_decode_v_job_t*) opj_malloc(sizeof(opj_dwt97_decode_v_job_t));
                if (!job) {
                    opj_thread_pool_wait_completion(tp, 0);
                    opj_aligned_free(h.wavelet);
                    return OPJ_FALSE;
                }
                job->v.wavelet = h.wavelet + j * slice;
                job->v.dn = v.dn;
                job->v.sn = v.sn;
                job->v.cas = v.cas;
                job->v.win_l_x0 = v.win_l_x0;
                job->v.win_l_x1 = v.win_l_x1;
                job->v.win_h_x0 = v.win_h_x0;
                job->v.win_h_x1 = v.win_h_x1;
                job->rh = rh;
                job->w = w;
                job->aj = aj;
                job->nb_columns = (j + 1 == num_jobs) ? (rw & (OPJ_UINT32)~
                                  (NB_ELTS_V8 - 1)) - j * step_j : step_j;
                aj += job->nb_columns;
                if (!opj_thread_pool_submit_job(tp, opj_dwt97_decode_v_func, job)) {
                    opj_free(job);
                    opj_thread_pool_wait_completion(tp, 0);
                    opj_aligned_free(h.wavelet);
                    return OPJ_FALSE;
                }
            }
            opj_thread_pool_wait_completion(tp, 0);
        }

        if (rw & (NB_ELTS_V8 - 1)) {
            OPJ_UINT32 k;
            OPJ_UINT32 rem = rw & (NB_ELTS_V8 - 1);

            opj_v8dwt_interleave_v(&v, aj, w, rem);
            opj_v8dwt_decode(&v);

            for (k = 0; k < rh; ++k) {
                memcpy(&aj[k * (OPJ_SIZE_T)w], &v.wavelet[k],
                       (OPJ_SIZE_T)rem * sizeof(OPJ_FLOAT32));
            }
        }
    }

    opj_aligned_free(h.wavelet);
    return OPJ_TRUE;
}

static
OPJ_BOOL opj_dwt_decode_partial_97(opj_tcd_tilecomp_t* OPJ_RESTRICT tilec,
                                   OPJ_UINT32 numres)
{
    opj_sparse_array_int32_t* sa;
    opj_v8dwt_t h;
    opj_v8dwt_t v;
    OPJ_UINT32 resno;
    /* This value matches the maximum left/right extension given in tables */
    /* F.2 and F.3 of the standard. Note: in opj_tcd_is_subband_area_of_interest() */
    /* we currently use 3. */
    const OPJ_UINT32 filter_width = 4U;

    opj_tcd_resolution_t* tr = tilec->resolutions;
    opj_tcd_resolution_t* tr_max = &(tilec->resolutions[numres - 1]);

    OPJ_UINT32 rw = (OPJ_UINT32)(tr->x1 -
                                 tr->x0);    /* width of the resolution level computed */
    OPJ_UINT32 rh = (OPJ_UINT32)(tr->y1 -
                                 tr->y0);    /* height of the resolution level computed */

    OPJ_SIZE_T l_data_size;

    /* Compute the intersection of the area of interest, expressed in tile coordinates */
    /* with the tile coordinates */
    OPJ_UINT32 win_tcx0 = tilec->win_x0;
    OPJ_UINT32 win_tcy0 = tilec->win_y0;
    OPJ_UINT32 win_tcx1 = tilec->win_x1;
    OPJ_UINT32 win_tcy1 = tilec->win_y1;

    if (tr_max->x0 == tr_max->x1 || tr_max->y0 == tr_max->y1) {
        return OPJ_TRUE;
    }

    sa = opj_dwt_init_sparse_array(tilec, numres);
    if (sa == NULL) {
        return OPJ_FALSE;
    }

    if (numres == 1U) {
        OPJ_BOOL ret = opj_sparse_array_int32_read(sa,
                       tr_max->win_x0 - (OPJ_UINT32)tr_max->x0,
                       tr_max->win_y0 - (OPJ_UINT32)tr_max->y0,
                       tr_max->win_x1 - (OPJ_UINT32)tr_max->x0,
                       tr_max->win_y1 - (OPJ_UINT32)tr_max->y0,
                       tilec->data_win,
                       1, tr_max->win_x1 - tr_max->win_x0,
                       OPJ_TRUE);
        assert(ret);
        OPJ_UNUSED(ret);
        opj_sparse_array_int32_free(sa);
        return OPJ_TRUE;
    }

    l_data_size = opj_dwt_max_resolution(tr, numres);
    /* overflow check */
    if (l_data_size > (SIZE_MAX / sizeof(opj_v8_t))) {
        /* FIXME event manager error callback */
        opj_sparse_array_int32_free(sa);
        return OPJ_FALSE;
    }
    h.wavelet = (opj_v8_t*) opj_aligned_malloc(l_data_size * sizeof(opj_v8_t));
    if (!h.wavelet) {
        /* FIXME event manager error callback */
        opj_sparse_array_int32_free(sa);
        return OPJ_FALSE;
    }
    v.wavelet = h.wavelet;

    for (resno = 1; resno < numres; resno ++) {
        OPJ_UINT32 j;
        /* Window of interest subband-based coordinates */
        OPJ_UINT32 win_ll_x0, win_ll_y0, win_ll_x1, win_ll_y1;
        OPJ_UINT32 win_hl_x0, win_hl_x1;
        OPJ_UINT32 win_lh_y0, win_lh_y1;
        /* Window of interest tile-resolution-based coordinates */
        OPJ_UINT32 win_tr_x0, win_tr_x1, win_tr_y0, win_tr_y1;
        /* Tile-resolution subband-based coordinates */
        OPJ_UINT32 tr_ll_x0, tr_ll_y0, tr_hl_x0, tr_lh_y0;

        ++tr;

        h.sn = (OPJ_INT32)rw;
        v.sn = (OPJ_INT32)rh;

        rw = (OPJ_UINT32)(tr->x1 - tr->x0);
        rh = (OPJ_UINT32)(tr->y1 - tr->y0);

        h.dn = (OPJ_INT32)(rw - (OPJ_UINT32)h.sn);
        h.cas = tr->x0 % 2;

        v.dn = (OPJ_INT32)(rh - (OPJ_UINT32)v.sn);
        v.cas = tr->y0 % 2;

        /* Get the subband coordinates for the window of interest */
        /* LL band */
        opj_dwt_get_band_coordinates(tilec, resno, 0,
                                     win_tcx0, win_tcy0, win_tcx1, win_tcy1,
                                     &win_ll_x0, &win_ll_y0,
                                     &win_ll_x1, &win_ll_y1);

        /* HL band */
        opj_dwt_get_band_coordinates(tilec, resno, 1,
                                     win_tcx0, win_tcy0, win_tcx1, win_tcy1,
                                     &win_hl_x0, NULL, &win_hl_x1, NULL);

        /* LH band */
        opj_dwt_get_band_coordinates(tilec, resno, 2,
                                     win_tcx0, win_tcy0, win_tcx1, win_tcy1,
                                     NULL, &win_lh_y0, NULL, &win_lh_y1);

        /* Beware: band index for non-LL0 resolution are 0=HL, 1=LH and 2=HH */
        tr_ll_x0 = (OPJ_UINT32)tr->bands[1].x0;
        tr_ll_y0 = (OPJ_UINT32)tr->bands[0].y0;
        tr_hl_x0 = (OPJ_UINT32)tr->bands[0].x0;
        tr_lh_y0 = (OPJ_UINT32)tr->bands[1].y0;

        /* Subtract the origin of the bands for this tile, to the subwindow */
        /* of interest band coordinates, so as to get them relative to the */
        /* tile */
        win_ll_x0 = opj_uint_subs(win_ll_x0, tr_ll_x0);
        win_ll_y0 = opj_uint_subs(win_ll_y0, tr_ll_y0);
        win_ll_x1 = opj_uint_subs(win_ll_x1, tr_ll_x0);
        win_ll_y1 = opj_uint_subs(win_ll_y1, tr_ll_y0);
        win_hl_x0 = opj_uint_subs(win_hl_x0, tr_hl_x0);
        win_hl_x1 = opj_uint_subs(win_hl_x1, tr_hl_x0);
        win_lh_y0 = opj_uint_subs(win_lh_y0, tr_lh_y0);
        win_lh_y1 = opj_uint_subs(win_lh_y1, tr_lh_y0);

        opj_dwt_segment_grow(filter_width, (OPJ_UINT32)h.sn, &win_ll_x0, &win_ll_x1);
        opj_dwt_segment_grow(filter_width, (OPJ_UINT32)h.dn, &win_hl_x0, &win_hl_x1);

        opj_dwt_segment_grow(filter_width, (OPJ_UINT32)v.sn, &win_ll_y0, &win_ll_y1);
        opj_dwt_segment_grow(filter_width, (OPJ_UINT32)v.dn, &win_lh_y0, &win_lh_y1);

        /* Compute the tile-resolution-based coordinates for the window of interest */
        if (h.cas == 0) {
            win_tr_x0 = opj_uint_min(2 * win_ll_x0, 2 * win_hl_x0 + 1);
            win_tr_x1 = opj_uint_min(opj_uint_max(2 * win_ll_x1, 2 * win_hl_x1 + 1), rw);
        } else {
            win_tr_x0 = opj_uint_min(2 * win_hl_x0, 2 * win_ll_x0 + 1);
            win_tr_x1 = opj_uint_min(opj_uint_max(2 * win_hl_x1, 2 * win_ll_x1 + 1), rw);
        }

        if (v.cas == 0) {
            win_tr_y0 = opj_uint_min(2 * win_ll_y0, 2 * win_lh_y0 + 1);
            win_tr_y1 = opj_uint_min(opj_uint_max(2 * win_ll_y1, 2 * win_lh_y1 + 1), rh);
        } else {
            win_tr_y0 = opj_uint_min(2 * win_lh_y0, 2 * win_ll_y0 + 1);
            win_tr_y1 = opj_uint_min(opj_uint_max(2 * win_lh_y1, 2 * win_ll_y1 + 1), rh);
        }

        h.win_l_x0 = win_ll_x0;
        h.win_l_x1 = win_ll_x1;
        h.win_h_x0 = win_hl_x0;
        h.win_h_x1 = win_hl_x1;
        for (j = 0; j + (NB_ELTS_V8 - 1) < rh; j += NB_ELTS_V8) {
            if ((j + (NB_ELTS_V8 - 1) >= win_ll_y0 && j < win_ll_y1) ||
                    (j + (NB_ELTS_V8 - 1) >= win_lh_y0 + (OPJ_UINT32)v.sn &&
                     j < win_lh_y1 + (OPJ_UINT32)v.sn)) {
                opj_v8dwt_interleave_partial_h(&h, sa, j, opj_uint_min(NB_ELTS_V8, rh - j));
                opj_v8dwt_decode(&h);
                if (!opj_sparse_array_int32_write(sa,
                                                  win_tr_x0, j,
                                                  win_tr_x1, j + NB_ELTS_V8,
                                                  (OPJ_INT32*)&h.wavelet[win_tr_x0].f[0],
                                                  NB_ELTS_V8, 1, OPJ_TRUE)) {
                    /* FIXME event manager error callback */
                    opj_sparse_array_int32_free(sa);
                    opj_aligned_free(h.wavelet);
                    return OPJ_FALSE;
                }
            }
        }

        if (j < rh &&
                ((j + (NB_ELTS_V8 - 1) >= win_ll_y0 && j < win_ll_y1) ||
                 (j + (NB_ELTS_V8 - 1) >= win_lh_y0 + (OPJ_UINT32)v.sn &&
                  j < win_lh_y1 + (OPJ_UINT32)v.sn))) {
            opj_v8dwt_interleave_partial_h(&h, sa, j, rh - j);
            opj_v8dwt_decode(&h);
            if (!opj_sparse_array_int32_write(sa,
                                              win_tr_x0, j,
                                              win_tr_x1, rh,
                                              (OPJ_INT32*)&h.wavelet[win_tr_x0].f[0],
                                              NB_ELTS_V8, 1, OPJ_TRUE)) {
                /* FIXME event manager error callback */
                opj_sparse_array_int32_free(sa);
                opj_aligned_free(h.wavelet);
                return OPJ_FALSE;
            }
        }

        v.win_l_x0 = win_ll_y0;
        v.win_l_x1 = win_ll_y1;
        v.win_h_x0 = win_lh_y0;
        v.win_h_x1 = win_lh_y1;
        for (j = win_tr_x0; j < win_tr_x1; j += NB_ELTS_V8) {
            OPJ_UINT32 nb_elts = opj_uint_min(NB_ELTS_V8, win_tr_x1 - j);

            opj_v8dwt_interleave_partial_v(&v, sa, j, nb_elts);
            opj_v8dwt_decode(&v);

            if (!opj_sparse_array_int32_write(sa,
                                              j, win_tr_y0,
                                              j + nb_elts, win_tr_y1,
                                              (OPJ_INT32*)&h.wavelet[win_tr_y0].f[0],
                                              1, NB_ELTS_V8, OPJ_TRUE)) {
                /* FIXME event manager error callback */
                opj_sparse_array_int32_free(sa);
                opj_aligned_free(h.wavelet);
                return OPJ_FALSE;
            }
        }
    }

    {
        OPJ_BOOL ret = opj_sparse_array_int32_read(sa,
                       tr_max->win_x0 - (OPJ_UINT32)tr_max->x0,
                       tr_max->win_y0 - (OPJ_UINT32)tr_max->y0,
                       tr_max->win_x1 - (OPJ_UINT32)tr_max->x0,
                       tr_max->win_y1 - (OPJ_UINT32)tr_max->y0,
                       tilec->data_win,
                       1, tr_max->win_x1 - tr_max->win_x0,
                       OPJ_TRUE);
        assert(ret);
        OPJ_UNUSED(ret);
    }
    opj_sparse_array_int32_free(sa);

    opj_aligned_free(h.wavelet);
    return OPJ_TRUE;
}


/* A full-height window can use the parallel tile transform on a narrower
 * coefficient plane. Align the left edge to the LL grid so that all levels
 * retain their original even phase. Each 9/7 synthesis step can extend
 * support by four samples, hence a halo of four LL samples on either side
 * covers every step (4 + 8 + ... + 4*2^(levels-1)). */
OPJ_BOOL opj_dwt_init_strip_97(opj_tcd_tilecomp_t *tilec)
{
    OPJ_UINT32 numres = tilec->minimum_num_resolutions;
    /* The four-sample LL halo must fit in 32 bits. */
    if (numres < 2 || numres > 30 || tilec->x0 != 0 || tilec->y0 != 0 ||
            tilec->win_y0 != 0 || tilec->win_y1 != (OPJ_UINT32)tilec->y1) {
        return OPJ_FALSE;
    }
    const opj_tcd_resolution_t *top = &tilec->resolutions[numres - 1];
    OPJ_UINT32 levels = numres - 1;
    const OPJ_UINT32 scale = 1U << levels;
    const OPJ_UINT32 halo = 4U * scale;
    OPJ_UINT32 left = opj_uint_subs(top->win_x0, halo) & ~(scale - 1);
    OPJ_UINT32 right = opj_uint_min((OPJ_UINT32)top->x1, opj_uint_adds(top->win_x1, halo));
    OPJ_UINT32 width = right - left, height = (OPJ_UINT32)top->y1;
    OPJ_UINT32 count = top->win_x1 - top->win_x0;
    OPJ_SIZE_T bytes;

    /* Keep sparse decoding if the padding costs more than the crop. */
    if (!height || !count || width - count > count ||
            width > SIZE_MAX / sizeof(OPJ_INT32) / height) {
        return OPJ_FALSE;
    }
    bytes = (OPJ_SIZE_T)width * height * sizeof(OPJ_INT32);
    tilec->data_win = opj_image_data_alloc(bytes);
    if (!tilec->data_win) {
        return OPJ_FALSE;
    }
    memset(tilec->data_win, 0, bytes);
    tilec->strip_left = left;
    tilec->strip_width = width;
    return OPJ_TRUE;
}

static OPJ_BOOL opj_dwt_decode_strip_97(opj_tcd_t *p_tcd,
                                        opj_tcd_tilecomp_t *tilec, OPJ_UINT32 numres)
{
    const opj_tcd_resolution_t *top = &tilec->resolutions[numres - 1];
    OPJ_UINT32 levels = numres - 1;
    OPJ_UINT32 left = tilec->strip_left, width = tilec->strip_width;
    OPJ_UINT32 height = (OPJ_UINT32)top->y1;
    OPJ_UINT32 count = top->win_x1 - top->win_x0;
    opj_tcd_resolution_t res[OPJ_J2K_MAXRLVLS];
    opj_tcd_tilecomp_t strip = *tilec;
    OPJ_BOOL ok;
    strip.data = tilec->data_win;

    strip.resolutions = res;
    strip.minimum_num_resolutions = numres;
    for (OPJ_UINT32 r = 0; r < numres; ++r) {
        const opj_tcd_resolution_t *src = &tilec->resolutions[r];
        res[r].x0 = res[r].y0 = 0;
        res[r].x1 = (OPJ_INT32)opj_uint_ceildivpow2(width, levels - r);
        res[r].y1 = src->y1;
    }
    opj_dwt_gray8_t g8;
    const OPJ_BOOL pack = opj_dwt_prepare_gray8(p_tcd, tilec, numres, &g8);
    if (pack) {
        g8.x0 = top->win_x0 - left;
        g8.stride = count;
    }
    ok = opj_dwt_decode_tile_97(p_tcd->thread_pool, &strip, width, numres,
                                pack ? &g8 : NULL, &p_tcd->gray8_done);
    if (ok && !p_tcd->gray8_done) {
        /* Compact in place for the ordinary MCT and DC shift passes. */
        for (OPJ_UINT32 j = 0; j < height; ++j) {
            memmove(tilec->data_win + (OPJ_SIZE_T)j * count,
                    strip.data + (OPJ_SIZE_T)j * width + (top->win_x0 - left),
                    count * sizeof(OPJ_INT32));
        }
    }
    return ok;
}

#ifdef HVC_DWT97_FUSED_2D_GRAY8
/* One dimension of the area that a resolution needs, given the area of its
 * samples that must be right. A false edge spoils the four samples next to it
 * in each level. The finest plane also covers the false edges of the others
 * without data, whose output is exactly the LL band of the next one. */
static void opj_dwt97_plane_range(OPJ_UINT32 *x0, OPJ_UINT32 *x1, OPJ_UINT32 size,
                                  OPJ_UINT32 levels)
{
    *x0 = opj_uint_subs(*x0, 4U << levels) & ~((1U << levels) - 1U);
    *x1 = opj_uint_min(opj_uint_adds(*x1, 4U << levels), size);
}
#endif

/* Whether planes[i] is the LL band of the next plane, and shares its memory.
 * The last plane with data is planes[top - depth]. */
static OPJ_BOOL opj_dwt97_plane_nested(const opj_dwt97_strips_t *s, OPJ_UINT32 i)
{
    const opj_dwt97_plane_t *const p = &s->planes[i];
    return i + s->depth < s->top && p->x0 == p[1].x0 / 2U && p->y0 == p[1].y0 / 2U &&
           p->x1 == opj_uint_ceildivpow2(p[1].x1, 1U) &&
           p->y1 == opj_uint_ceildivpow2(p[1].y1, 1U);
}

#ifdef HVC_DWT97_FUSED_2D_GRAY8
/* Whether the coefficients of a level can stay in the code-blocks. */
static OPJ_BOOL opj_dwt97_bands_fit(opj_dwt97_bands_t *b, const opj_tccp_t *tccp,
                                    const opj_tcd_resolution_t *res, OPJ_UINT32 resno)
{
    OPJ_UINT32 i;
    if (!tccp->prcw[resno] || !tccp->prch[resno]) {
        return OPJ_FALSE;
    }
    b->block_w = opj_uint_min(tccp->cblkw, tccp->prcw[resno] - 1U);
    b->block_h = opj_uint_min(tccp->cblkh, tccp->prch[resno] - 1U);
    if (b->block_w < 4U || (1U << b->block_h) > OPJ_DWT97_UNIT_ROWS) {
        return OPJ_FALSE;
    }
    for (i = 0; i < 3U; ++i) {
        /* With its midpoint bit, a coefficient then fits in 16 bits. */
        if (res->bands[i].numbps > 14) {
            return OPJ_FALSE;
        }
        b->step[i] = 0.5f * res->bands[i].stepsize;
    }
    return OPJ_TRUE;
}

static void opj_dwt97_bands_place(opj_dwt97_bands_t *b, const opj_dwt97_plane_t *plane)
{
    const OPJ_UINT32 right = opj_uint_ceildivpow2(plane->x1, 1U);
    const OPJ_UINT32 below = opj_uint_ceildivpow2(plane->y1, 1U);
    b->left = plane->x0 / 2U;
    b->above = plane->y0 / 2U;
    b->blocks_w = ((right - 1U) >> b->block_w) - (b->left >> b->block_w) + 1U;
    b->blocks_h = ((below - 1U) >> b->block_h) - (b->above >> b->block_h) + 1U;
}
#endif

OPJ_BOOL opj_dwt97_strips_init(const opj_tcd_t *p_tcd,
                               const opj_tcd_tilecomp_t *tilec, opj_dwt97_strips_t *s)
{
#ifdef HVC_DWT97_FUSED_2D_GRAY8
    const OPJ_UINT32 top = tilec->minimum_num_resolutions - 1U;
    const opj_tccp_t *tccp = p_tcd->tcp->tccps;
    const opj_tcd_resolution_t *res;
    OPJ_UINT32 i, w, h, levels;

    memset(s, 0, sizeof(*s));
    if (tilec->minimum_num_resolutions < 3U || tilec->x0 || tilec->y0) {
        return OPJ_FALSE;
    }
    res = &tilec->resolutions[top];
    if (tccp->roishift ||
            (tccp->cblksty & J2K_CCP_CBLKSTY_HT) ||
            res->win_x0 >= res->win_x1 || res->win_y0 >= res->win_y1 ||
            !opj_dwt_prepare_gray8(p_tcd, tilec, top + 1U, &s->gray8)) {
        return OPJ_FALSE;
    }
    s->top = top;
    s->planes[top].x0 = res->win_x0;
    s->planes[top].y0 = res->win_y0;
    s->planes[top].x1 = res->win_x1;
    s->planes[top].y1 = res->win_y1;
    s->whole = p_tcd->whole_tile_decoding;
    /* More levels widen a window. With threads they also move work from the time
     * when Tier-1 still runs to the last strips. */
    levels = !s->whole ? 2U :
             opj_thread_pool_get_thread_count(p_tcd->thread_pool) > 0 ? 3U : OPJ_DWT97_LEVELS;
    levels = opj_uint_min(top, levels);
    while (s->depth < levels &&
            opj_dwt97_bands_fit(&s->bands[s->depth], tccp, res - s->depth, top - s->depth)) {
        ++s->depth;
    }
    opj_dwt97_plane_range(&s->planes[top].x0, &s->planes[top].x1, (OPJ_UINT32)res->x1, s->depth);
    opj_dwt97_plane_range(&s->planes[top].y0, &s->planes[top].y1, (OPJ_UINT32)res->y1, s->depth);
    w = s->planes[top].x1 - s->planes[top].x0;
    h = s->planes[top].y1 - s->planes[top].y0;
    while (s->depth && opj_uint_min(w, h) >> (s->depth - 1U) < 16U) {
        --s->depth;
    }
    if (s->depth < 2U) {
        return OPJ_FALSE;
    }
    for (i = top; i-- > 0U;) {
        opj_dwt97_plane_t *p = &s->planes[i];
        p->x0 = p[1].x0 / 2U;
        p->y0 = p[1].y0 / 2U;
        p->x1 = opj_uint_ceildivpow2(p[1].x1, 1U);
        p->y1 = opj_uint_ceildivpow2(p[1].y1, 1U);
        if (i + s->depth > top) {
            continue;
        }
        if (i) {
            opj_dwt97_plane_range(&p->x0, &p->x1, (OPJ_UINT32)tilec->resolutions[i].x1, 1U);
            opj_dwt97_plane_range(&p->y0, &p->y1, (OPJ_UINT32)tilec->resolutions[i].y1, 1U);
        }
        if (opj_dwt97_plane_nested(s, i)) {
            p->stride = p[1].stride;
        } else {
            p->stride = (OPJ_UINT32)HVC_DWT97_ROW_STRIDE(p->x1 - p->x0);
            if (p->y1 - p->y0 > SIZE_MAX / 4U / sizeof(OPJ_FLOAT32) / p->stride) {
                return OPJ_FALSE;
            }
            s->plane_samples += (OPJ_SIZE_T)(p->y1 - p->y0) * p->stride;
        }
    }
    for (i = 0; i < s->depth; ++i) {
        opj_dwt97_bands_place(&s->bands[i], &s->planes[top - i]);
    }

    s->gray8.x0 = res->win_x0 - s->planes[top].x0;
    s->gray8.y0 = res->win_y0 - s->planes[top].y0;
    s->gray8.y1 = res->win_y1 - s->planes[top].y0;
    s->gray8.stride = res->win_x1 - res->win_x0;
    {
        const OPJ_SIZE_T samples = opj_dwt97_passes_samples(s->depth, w);
        if (!samples) {
            return OPJ_FALSE;
        }
        s->scratch_size = HVC_DWT97_PASSES_SIZE + samples * sizeof(OPJ_FLOAT32);
    }
    s->num_units = (opj_uint_ceildivpow2(s->planes[top].y1, 1U) - 1U) / OPJ_DWT97_UNIT_ROWS -
                   s->bands[0].above / OPJ_DWT97_UNIT_ROWS + 1U;
    return OPJ_TRUE;
#else
    (void)p_tcd;
    (void)tilec;
    (void)s;
    return OPJ_FALSE;
#endif
}

void opj_dwt97_strips_bind(opj_dwt97_strips_t *s, OPJ_FLOAT32 *data)
{
    OPJ_UINT32 i;
    if (!s->whole) {
        memset(data, 0, s->plane_samples * sizeof(*data));
    }
    for (i = s->top - s->depth + 1U; i-- > 0U;) {
        opj_dwt97_plane_t *p = &s->planes[i];
        if (opj_dwt97_plane_nested(s, i)) {
            p->data = p[1].data;
        } else {
            p->data = data;
            data += (OPJ_SIZE_T)(p->y1 - p->y0) * p->stride;
        }
    }
}

OPJ_UINT32 opj_dwt97_strips_unit(const opj_dwt97_strips_t *s, OPJ_INT32 y)
{
    const OPJ_UINT32 unit = opj_uint_subs((OPJ_UINT32)y / OPJ_DWT97_UNIT_ROWS,
                                          s->bands[0].above / OPJ_DWT97_UNIT_ROWS);
    return opj_uint_min(unit, s->num_units - 1U);
}

void opj_dwt97_strips_unit_rows(const opj_dwt97_strips_t *s, OPJ_UINT32 unit,
                                OPJ_UINT32 *first, OPJ_UINT32 *end)
{
    const opj_dwt97_bands_t *const b = &s->bands[0];
    const OPJ_UINT32 rows = OPJ_DWT97_UNIT_ROWS >> b->block_h;
    const OPJ_UINT32 skipped = (b->above >> b->block_h) % rows;
    *first = unit ? unit * rows - skipped : 0U;
    *end = opj_uint_min((unit + 1U) * rows - skipped, b->blocks_h);
}

opj_dwt97_block_t *opj_dwt97_strips_block(const opj_dwt97_strips_t *s, OPJ_UINT32 resno,
        const opj_tcd_band_t *band, const opj_tcd_cblk_dec_t *cblk)
{
    const opj_dwt97_bands_t *const b = &s->bands[s->top - resno];
    const OPJ_UINT32 x = ((OPJ_UINT32)cblk->x0 >> b->block_w) - (b->left >> b->block_w);
    const OPJ_UINT32 y = ((OPJ_UINT32)cblk->y0 >> b->block_h) - (b->above >> b->block_h);
    /* Those left of the window or above it wrap around. */
    if (x >= b->blocks_w || y >= b->blocks_h) {
        return NULL;
    }
    return b->blocks + ((band->bandno - 1U) * (OPJ_SIZE_T)b->blocks_h + y) * b->blocks_w + x;
}

/* Where a band of planes[resno] starts, on the band's grid. */
static INLINE OPJ_UINT32 opj_dwt97_band_start(OPJ_UINT32 plane, OPJ_UINT32 resno)
{
    return resno ? plane / 2U : plane;  /* planes start at even samples */
}

void opj_dwt97_strips_store(const opj_dwt97_strips_t *s, OPJ_UINT32 resno,
                            const opj_tcd_band_t *band,
                            const opj_tcd_cblk_dec_t *cblk, const OPJ_INT32 *data)
{
    const opj_dwt97_plane_t *const p = &s->planes[resno];
    const OPJ_BOOL high_x = band->bandno & 1U, high_y = band->bandno >> 1;
    const OPJ_UINT32 bx = opj_dwt97_band_start(p->x0, resno);
    const OPJ_UINT32 by = opj_dwt97_band_start(p->y0, resno);
    const OPJ_UINT32 w = p->x1 - p->x0, h = p->y1 - p->y0;
    /* The size of the band in the plane, and of the low band. */
    const OPJ_UINT32 low_w = resno ? (w + 1U) / 2U : w, low_h = resno ? (h + 1U) / 2U : h;
    const OPJ_UINT32 x0 = opj_uint_max((OPJ_UINT32)cblk->x0, bx);
    const OPJ_UINT32 y0 = opj_uint_max((OPJ_UINT32)cblk->y0, by);
    const OPJ_UINT32 x1 = opj_uint_min((OPJ_UINT32)cblk->x1, bx + (high_x ? w - low_w : low_w));
    const OPJ_UINT32 y1 = opj_uint_min((OPJ_UINT32)cblk->y1, by + (high_y ? h - low_h : low_h));
    const OPJ_UINT32 cblk_w = (OPJ_UINT32)(cblk->x1 - cblk->x0);
    OPJ_FLOAT32 *OPJ_RESTRICT out;
    OPJ_FLOAT32 step;
    OPJ_UINT32 n, i, y;

    if (x0 >= x1 || y0 >= y1) {
        return;
    }
    n = x1 - x0;
    if (data) {
        data += (y0 - (OPJ_UINT32)cblk->y0) * cblk_w + (x0 - (OPJ_UINT32)cblk->x0);
    }
    step = 0.5f * band->stepsize;
    out = p->data + (OPJ_SIZE_T)(y0 - by + (high_y ? low_h : 0U)) * p->stride +
          (x0 - bx) + (high_x ? low_w : 0U);
    for (y = y0; y < y1; ++y, out += p->stride) {
        if (!data) {
            memset(out, 0, n * sizeof(*out));
            continue;
        }
        for (i = 0; i < n; ++i) {
            out[i] = (OPJ_FLOAT32)data[i] * step;
        }
        data += cblk_w;
    }
}

OPJ_BOOL opj_dwt97_strips_coarse(const opj_dwt97_strips_t *s)
{
    OPJ_UINT32 i, y;
    for (i = 0; i + s->depth <= s->top; ++i) {
        const opj_dwt97_plane_t *const p = &s->planes[i];
        const OPJ_UINT32 x0 = p[1].x0 / 2U, y0 = p[1].y0 / 2U;
        const OPJ_UINT32 y1 = opj_uint_ceildivpow2(p[1].y1, 1U);
        if (i) {
            opj_tcd_resolution_t res[2];
            opj_tcd_tilecomp_t tilec;
            memset(res, 0, sizeof(res));
            memset(&tilec, 0, sizeof(tilec));
            res[1].x1 = (OPJ_INT32)(p->x1 - p->x0);
            res[1].y1 = (OPJ_INT32)(p->y1 - p->y0);
            res[0].x1 = (res[1].x1 + 1) / 2;
            res[0].y1 = (res[1].y1 + 1) / 2;
            tilec.resolutions = res;
            tilec.data = (OPJ_INT32 *)p->data;
            if (!opj_dwt_decode_tile_97(NULL, &tilec, p->stride, 2U, NULL, NULL)) {
                return OPJ_FALSE;
            }
        }
        if (i + s->depth == s->top || opj_dwt97_plane_nested(s, i)) {
            continue;
        }
        for (y = y0; y < y1; ++y) {
            memcpy(p[1].data + (OPJ_SIZE_T)(y - y0) * p[1].stride,
                   p->data + (OPJ_SIZE_T)(y - p->y0) * p->stride + (x0 - p->x0),
                   (opj_uint_ceildivpow2(p[1].x1, 1U) - x0) * sizeof(OPJ_FLOAT32));
        }
    }
    return OPJ_TRUE;
}

#ifdef HVC_DWT97_FUSED_2D_GRAY8
/* The first row pair of a strip. The strips start 8 pairs before their unit,
 * so that the filters need no rows of the next one. opj_dwt97_decode_band
 * resumes only at pair 5 or later and stops only two pairs before the end. */
static OPJ_UINT32 opj_dwt97_strip_start(const opj_dwt97_strips_t *s, OPJ_UINT32 strip)
{
    const opj_dwt97_plane_t *const p = &s->planes[s->top];
    const OPJ_UINT32 pairs = (p->y1 - p->y0) / 2U, above = p->y0 / 2U;
    const OPJ_UINT32 start = opj_uint_subs((above / OPJ_DWT97_UNIT_ROWS + strip) *
                                           OPJ_DWT97_UNIT_ROWS, above + 8U);
    if (strip >= s->num_units || start + 2U > pairs) {
        return pairs;
    }
    return start < 8U ? 0U : start;
}
#endif

void opj_dwt97_strips_decode(const opj_dwt97_strips_t *s, void *scratch,
                             OPJ_UINT32 strip, OPJ_BOOL resume)
{
#ifdef HVC_DWT97_FUSED_2D_GRAY8
    const opj_dwt97_plane_t *const p = &s->planes[s->top], *const low = p - s->depth;
    const opj_dwt97_bands_t *const last = &s->bands[s->depth - 1U];
    const OPJ_UINT32 w = p->x1 - p->x0, h = p->y1 - p->y0;
    const OPJ_UINT32 first = strip ? opj_dwt97_strip_start(s, strip) : 0U;
    const OPJ_UINT32 end = opj_dwt97_strip_start(s, strip + 1U);
    opj_dwt97_pass_t *const passes = (opj_dwt97_pass_t *)scratch;
    if (first >= end) {
        return;
    }
    if (!resume || !first) {
        opj_dwt97_passes_init(passes, s->depth,
                              low->data + (OPJ_SIZE_T)(last->above - low->y0) * low->stride +
                              (last->left - low->x0), low->stride, w, h, s->bands, &s->gray8,
                              (OPJ_FLOAT32 *)((OPJ_BYTE *)scratch + HVC_DWT97_PASSES_SIZE));
        opj_dwt97_passes_start(passes, first);
    }
    opj_dwt97_decode_band(passes, end, end == h / 2U);
#else
    (void)s;
    (void)scratch;
    (void)strip;
    (void)resume;
#endif
}

OPJ_BOOL opj_dwt_decode_real(opj_tcd_t *p_tcd,
                             opj_tcd_tilecomp_t* OPJ_RESTRICT tilec,
                             OPJ_UINT32 numres)
{
    if (p_tcd->whole_tile_decoding) {
        opj_dwt_gray8_t g8;
        const opj_dwt_gray8_t *gray8_out =
            opj_dwt_prepare_gray8(p_tcd, tilec, numres, &g8) ? &g8 : NULL;
        const opj_tcd_resolution_t *top =
            &tilec->resolutions[tilec->minimum_num_resolutions - 1];
        return opj_dwt_decode_tile_97(p_tcd->thread_pool, tilec,
                                      (OPJ_UINT32)(top->x1 - top->x0), numres,
                                      gray8_out, &p_tcd->gray8_done);
    }
    if (tilec->strip_width) {
        return opj_dwt_decode_strip_97(p_tcd, tilec, numres);
    }
    return opj_dwt_decode_partial_97(tilec, numres);
}
