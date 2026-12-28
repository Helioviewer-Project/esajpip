/* Shared 128-bit SIMD helpers for dwt.c, tcd.c, mct.c, t1.c, and
 * sparse_array.c (WASM SIMD128, AArch64 NEON, and x86 SSE/SSE2).
 * Include before opj_includes.h (or after it under OPJ_SKIP_POISON) so system
 * SIMD headers avoid GCC malloc/free poisoning.
 * opj_simd_f32_clamp_round_i32 preserves each ISA's existing rounding/NaN
 * behavior (SSE2 relies on round-to-nearest MXCSR and clamps NaN to lo; NEON
 * and WASM round NaN to 0; finite wavelet coefficients cannot produce NaN). */
#ifndef HVC_SIMD_128_H
#define HVC_SIMD_128_H

#include <stdint.h>
#include <string.h>

#if defined(__wasm_simd128__)
#include <wasm_simd128.h>
#define OPJ_SIMD_128 1
#define OPJ_SIMD_F32 1
typedef v128_t opj_simd_i32x4_t;
typedef v128_t opj_simd_f32x4_t;
typedef v128_t opj_simd_i16x8_t;
typedef uint32_t opj_simd_shr_t;
#define opj_simd_i32_splat(v)    wasm_i32x4_splat(v)
#define opj_simd_i32_load(p)     wasm_v128_load(p)
#define opj_simd_i32_store(p, v) wasm_v128_store((p), (v))
#define opj_simd_i32_add(a, b)   wasm_i32x4_add((a), (b))
#define opj_simd_i32_sub(a, b)   wasm_i32x4_sub((a), (b))
#define opj_simd_i32_srai(x, n)  wasm_i32x4_shr((x), (n))
#define opj_simd_shr_prep(s)     (s)
#define opj_simd_i32_shr(x, s)   wasm_i32x4_shr((x), (s))
#define opj_simd_i32_to_f32(x)   wasm_f32x4_convert_i32x4(x)
#define opj_simd_f32_splat(v)    wasm_f32x4_splat(v)
#define opj_simd_f32_load(p)     wasm_v128_load(p)
#define opj_simd_f32_store(p, v) wasm_v128_store((p), (v))
#define opj_simd_f32_add(a, b)   wasm_f32x4_add((a), (b))
#define opj_simd_f32_sub(a, b)   wasm_f32x4_sub((a), (b))
#define opj_simd_f32_mul(a, b)   wasm_f32x4_mul((a), (b))
#define opj_simd_f32_ext3(p, c)  wasm_i32x4_shuffle((p), (c), 3, 4, 5, 6)
#define opj_simd_f32_lane3(v)    wasm_f32x4_extract_lane((v), 3)
static inline void opj_simd_f32_store_interleaved2(float *dst,
        opj_simd_f32x4_t a, opj_simd_f32x4_t b)
{
    wasm_v128_store(dst,      wasm_i32x4_shuffle(a, b, 0, 4, 1, 5));
    wasm_v128_store(dst + 4,  wasm_i32x4_shuffle(a, b, 2, 6, 3, 7));
}
static inline opj_simd_f32x4_t opj_simd_s8x4_to_f32x4(const int8_t *p)
{
    return wasm_f32x4_convert_i32x4(wasm_i32x4_extend_low_i16x8(
                                        wasm_i16x8_extend_low_i8x16(wasm_v128_load32_zero(p))));
}
static inline opj_simd_i32x4_t opj_simd_i32_clamp(opj_simd_i32x4_t x,
                                                  opj_simd_i32x4_t lo,
                                                  opj_simd_i32x4_t hi)
{
    return wasm_i32x4_min(wasm_i32x4_max(x, lo), hi);
}
static inline opj_simd_i32x4_t opj_simd_f32_clamp_round_i32(opj_simd_f32x4_t x,
                                                            opj_simd_f32x4_t lo,
                                                            opj_simd_f32x4_t hi)
{
    return wasm_i32x4_trunc_sat_f32x4(
               wasm_f32x4_min(wasm_f32x4_max(wasm_f32x4_nearest(x), lo), hi));
}
static inline opj_simd_i16x8_t opj_simd_pack_centered_i16x8(
        opj_simd_f32x4_t v0, opj_simd_f32x4_t v1)
{
    return wasm_i16x8_narrow_i32x4(
        wasm_i32x4_trunc_sat_f32x4(wasm_f32x4_nearest(v0)),
        wasm_i32x4_trunc_sat_f32x4(wasm_f32x4_nearest(v1)));
}
static inline void opj_simd_store_centered_u8x16_from_i16(uint8_t *dst,
        opj_simd_i16x8_t a, opj_simd_i16x8_t b)
{
    wasm_v128_store(dst, wasm_v128_xor(wasm_i8x16_narrow_i16x8(a, b),
                                        wasm_i8x16_splat(-128)));
}
static inline void opj_simd_store_centered_u8x16(uint8_t *dst,
        opj_simd_f32x4_t v0, opj_simd_f32x4_t v1,
        opj_simd_f32x4_t v2, opj_simd_f32x4_t v3)
{
    opj_simd_store_centered_u8x16_from_i16(dst,
        opj_simd_pack_centered_i16x8(v0, v1),
        opj_simd_pack_centered_i16x8(v2, v3));
}
#define opj_simd_store_u8x16(dst, v0, v1, v2, v3) \
    wasm_v128_store((dst), wasm_u8x16_narrow_i16x8( \
                        wasm_i16x8_narrow_i32x4((v0), (v1)), \
                        wasm_i16x8_narrow_i32x4((v2), (v3))))
#elif defined(__aarch64__) || defined(_M_ARM64)
#if defined(_MSC_VER) && !defined(__clang__)
#include <arm64_neon.h>
#else
#include <arm_neon.h>
#endif
#define OPJ_SIMD_NEON 1
#define OPJ_SIMD_128 1
#define OPJ_SIMD_F32 1
typedef int32x4_t opj_simd_i32x4_t;
typedef float32x4_t opj_simd_f32x4_t;
typedef int16x8_t opj_simd_i16x8_t;
typedef int32x4_t opj_simd_shr_t;
#define opj_simd_i32_splat(v)    vdupq_n_s32(v)
#define opj_simd_i32_load(p)     vld1q_s32(p)
#define opj_simd_i32_store(p, v) vst1q_s32((p), (v))
#define opj_simd_i32_add(a, b)   vaddq_s32((a), (b))
#define opj_simd_i32_sub(a, b)   vsubq_s32((a), (b))
#define opj_simd_i32_srai(x, n)  vshrq_n_s32((x), (n))
#define opj_simd_shr_prep(s)     vdupq_n_s32(-(int32_t)(s))
#define opj_simd_i32_shr(x, s)   vshlq_s32((x), (s))
#define opj_simd_i32_to_f32(x)   vcvtq_f32_s32(x)
#define opj_simd_f32_splat(v)    vdupq_n_f32(v)
#define opj_simd_f32_load(p)     vld1q_f32((const float *)(p))
#define opj_simd_f32_store(p, v) vst1q_f32((float *)(p), (v))
#define opj_simd_f32_add(a, b)   vaddq_f32((a), (b))
#define opj_simd_f32_sub(a, b)   vsubq_f32((a), (b))
#define opj_simd_f32_mul(a, b)   vmulq_f32((a), (b))
#define opj_simd_f32_ext3(p, c)  vextq_f32((p), (c), 3)
#define opj_simd_f32_lane3(v)    vgetq_lane_f32((v), 3)
static inline void opj_simd_f32_store_interleaved2(float *dst,
        opj_simd_f32x4_t a, opj_simd_f32x4_t b)
{
    vst1q_f32(dst,     vzip1q_f32(a, b));
    vst1q_f32(dst + 4, vzip2q_f32(a, b));
}
static inline opj_simd_f32x4_t opj_simd_s8x4_to_f32x4(const int8_t *p)
{
    int32_t v;
    memcpy(&v, p, sizeof(v));
    return vcvtq_f32_s32(vmovl_s16(vget_low_s16(vmovl_s8(vreinterpret_s8_s32(vdup_n_s32(v))))));
}
static inline opj_simd_i32x4_t opj_simd_i32_clamp(opj_simd_i32x4_t x,
                                                  opj_simd_i32x4_t lo,
                                                  opj_simd_i32x4_t hi)
{
    return vminq_s32(vmaxq_s32(x, lo), hi);
}
static inline opj_simd_i32x4_t opj_simd_f32_clamp_round_i32(opj_simd_f32x4_t x,
                                                            opj_simd_f32x4_t lo,
                                                            opj_simd_f32x4_t hi)
{
    return vcvtnq_s32_f32(vminq_f32(vmaxq_f32(x, lo), hi));
}
static inline opj_simd_i16x8_t opj_simd_pack_centered_i16x8(
        opj_simd_f32x4_t v0, opj_simd_f32x4_t v1)
{
    return vqmovn_high_s32(vqmovn_s32(vcvtnq_s32_f32(v0)),
                           vcvtnq_s32_f32(v1));
}
static inline void opj_simd_store_centered_u8x16_from_i16(uint8_t *dst,
        opj_simd_i16x8_t a, opj_simd_i16x8_t b)
{
    const int8x16_t packed = vqmovn_high_s16(vqmovn_s16(a), b);
    vst1q_u8(dst, veorq_u8(vreinterpretq_u8_s8(packed), vdupq_n_u8(128)));
}
static inline void opj_simd_store_centered_u8x16(uint8_t *dst,
        opj_simd_f32x4_t v0, opj_simd_f32x4_t v1,
        opj_simd_f32x4_t v2, opj_simd_f32x4_t v3)
{
    opj_simd_store_centered_u8x16_from_i16(dst,
        opj_simd_pack_centered_i16x8(v0, v1),
        opj_simd_pack_centered_i16x8(v2, v3));
}
#define opj_simd_store_u8x16(dst, v0, v1, v2, v3) \
    vst1q_u8((dst), vcombine_u8( \
                 vqmovun_s16(vcombine_s16(vmovn_s32(v0), vmovn_s32(v1))), \
                 vqmovun_s16(vcombine_s16(vmovn_s32(v2), vmovn_s32(v3)))))
#elif defined(__SSE2__) || defined(_M_X64) || (defined(_M_IX86_FP) && _M_IX86_FP >= 2)
#include <emmintrin.h>
#define OPJ_SIMD_128 1
#define OPJ_SIMD_F32 1
typedef __m128i opj_simd_i32x4_t;
typedef __m128 opj_simd_f32x4_t;
typedef __m128i opj_simd_i16x8_t;
typedef __m128i opj_simd_shr_t;
#define opj_simd_i32_splat(v)    _mm_set1_epi32(v)
#define opj_simd_i32_load(p)     _mm_loadu_si128((const __m128i *)(p))
#define opj_simd_i32_store(p, v) _mm_storeu_si128((__m128i *)(p), (v))
#define opj_simd_i32_add(a, b)   _mm_add_epi32((a), (b))
#define opj_simd_i32_sub(a, b)   _mm_sub_epi32((a), (b))
#define opj_simd_i32_srai(x, n)  _mm_srai_epi32((x), (n))
#define opj_simd_shr_prep(s)     _mm_cvtsi32_si128((int)(s))
#define opj_simd_i32_shr(x, s)   _mm_sra_epi32((x), (s))
#define opj_simd_i32_to_f32(x)   _mm_cvtepi32_ps(x)
#define opj_simd_f32_splat(v)    _mm_set1_ps(v)
#define opj_simd_f32_load(p)     _mm_loadu_ps((const float *)(p))
#define opj_simd_f32_store(p, v) _mm_storeu_ps((float *)(p), (v))
#define opj_simd_f32_add(a, b)   _mm_add_ps((a), (b))
#define opj_simd_f32_sub(a, b)   _mm_sub_ps((a), (b))
#define opj_simd_f32_mul(a, b)   _mm_mul_ps((a), (b))
static inline opj_simd_f32x4_t opj_simd_f32_ext3(opj_simd_f32x4_t p,
                                                 opj_simd_f32x4_t c)
{
    /* [p[3], c[0], c[1], c[2]]: first build [p[3], p[3], c[0], c[0]], then shuffle. */
    return _mm_shuffle_ps(_mm_shuffle_ps(p, c, _MM_SHUFFLE(0, 0, 3, 3)),
                          c, _MM_SHUFFLE(2, 1, 2, 0));
}
static inline float opj_simd_f32_lane3(opj_simd_f32x4_t v)
{
    return _mm_cvtss_f32(_mm_shuffle_ps(v, v, _MM_SHUFFLE(3, 3, 3, 3)));
}
static inline void opj_simd_f32_store_interleaved2(float *dst,
        opj_simd_f32x4_t a, opj_simd_f32x4_t b)
{
    _mm_storeu_ps(dst,     _mm_unpacklo_ps(a, b));
    _mm_storeu_ps(dst + 4, _mm_unpackhi_ps(a, b));
}
static inline opj_simd_f32x4_t opj_simd_s8x4_to_f32x4(const int8_t *p)
{
    int32_t i;
    __m128i v;
    memcpy(&i, p, sizeof(i));
    v = _mm_cvtsi32_si128(i);
    v = _mm_unpacklo_epi8(v, v);
    return _mm_cvtepi32_ps(_mm_srai_epi32(_mm_unpacklo_epi16(v, v), 24));
}
static inline opj_simd_i32x4_t opj_simd_i32_clamp(opj_simd_i32x4_t x,
                                                  opj_simd_i32x4_t lo,
                                                  opj_simd_i32x4_t hi)
{
    __m128i m_lo = _mm_cmpgt_epi32(x, lo);
    __m128i m_hi;
    x = _mm_or_si128(_mm_and_si128(m_lo, x), _mm_andnot_si128(m_lo, lo));
    m_hi = _mm_cmpgt_epi32(hi, x);
    return _mm_or_si128(_mm_and_si128(m_hi, x), _mm_andnot_si128(m_hi, hi));
}
static inline opj_simd_i32x4_t opj_simd_f32_clamp_round_i32(opj_simd_f32x4_t x,
                                                            opj_simd_f32x4_t lo,
                                                            opj_simd_f32x4_t hi)
{
    return _mm_cvtps_epi32(_mm_min_ps(_mm_max_ps(x, lo), hi));
}
static inline opj_simd_i16x8_t opj_simd_pack_centered_i16x8(
        opj_simd_f32x4_t v0, opj_simd_f32x4_t v1)
{
    /* CVTPS2DQ returns INT_MIN on positive overflow. Keep the float
     * clamp for that case and for the existing NaN and MXCSR behavior. */
    const __m128 lo = _mm_set1_ps(-128.0f), hi = _mm_set1_ps(127.0f);
    return _mm_packs_epi32(opj_simd_f32_clamp_round_i32(v0, lo, hi),
                           opj_simd_f32_clamp_round_i32(v1, lo, hi));
}
static inline void opj_simd_store_centered_u8x16_from_i16(uint8_t *dst,
        opj_simd_i16x8_t a, opj_simd_i16x8_t b)
{
    _mm_storeu_si128((__m128i *)dst, _mm_xor_si128(_mm_packs_epi16(a, b),
                                                   _mm_set1_epi8(-128)));
}
static inline void opj_simd_store_centered_u8x16(uint8_t *dst,
        opj_simd_f32x4_t v0, opj_simd_f32x4_t v1,
        opj_simd_f32x4_t v2, opj_simd_f32x4_t v3)
{
    opj_simd_store_centered_u8x16_from_i16(dst,
        opj_simd_pack_centered_i16x8(v0, v1),
        opj_simd_pack_centered_i16x8(v2, v3));
}
#define opj_simd_store_u8x16(dst, v0, v1, v2, v3) \
    _mm_storeu_si128((__m128i *)(dst), \
                     _mm_packus_epi16(_mm_packs_epi32((v0), (v1)), \
                                      _mm_packs_epi32((v2), (v3))))
#elif defined(__SSE__) || (defined(_M_IX86_FP) && _M_IX86_FP >= 1)
#include <xmmintrin.h>
#define OPJ_SIMD_F32 1
typedef __m128 opj_simd_f32x4_t;
#define opj_simd_f32_splat(v)    _mm_set1_ps(v)
#define opj_simd_f32_load(p)     _mm_loadu_ps((const float *)(p))
#define opj_simd_f32_store(p, v) _mm_storeu_ps((float *)(p), (v))
#define opj_simd_f32_add(a, b)   _mm_add_ps((a), (b))
#define opj_simd_f32_sub(a, b)   _mm_sub_ps((a), (b))
#define opj_simd_f32_mul(a, b)   _mm_mul_ps((a), (b))
#endif

#endif /* HVC_SIMD_128_H */
