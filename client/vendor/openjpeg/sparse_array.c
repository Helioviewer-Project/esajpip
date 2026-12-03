/*
 * The copyright in this software is being made available under the 2-clauses
 * BSD License, included below. This software may be subject to other third
 * party and contributor rights, including patent rights, and no such rights
 * are granted under this license.
 *
 * Copyright (c) 2017, IntoPix SA <contact@intopix.com>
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

#if defined(__wasm_simd128__)
#include <wasm_simd128.h>
#elif defined(__aarch64__)
#include <arm_neon.h>
#elif defined(__SSE2__)
#include <emmintrin.h>
#endif

#include "opj_includes.h"

#if defined(__wasm_simd128__) || defined(__aarch64__) || defined(__SSE2__)
#define OPJ_SA_TRANSPOSE4
static INLINE void opj_sa_transpose4_i32(const OPJ_INT32* src, OPJ_SIZE_T ss,
        OPJ_INT32* dst, OPJ_SIZE_T ds)
{
#if defined(__wasm_simd128__)
    v128_t a = wasm_v128_load(src), b = wasm_v128_load(src + ss);
    v128_t c = wasm_v128_load(src + 2 * ss), d = wasm_v128_load(src + 3 * ss);
    v128_t ab0 = wasm_i32x4_shuffle(a, b, 0, 4, 1, 5);
    v128_t ab1 = wasm_i32x4_shuffle(a, b, 2, 6, 3, 7);
    v128_t cd0 = wasm_i32x4_shuffle(c, d, 0, 4, 1, 5);
    v128_t cd1 = wasm_i32x4_shuffle(c, d, 2, 6, 3, 7);
    wasm_v128_store(dst, wasm_i32x4_shuffle(ab0, cd0, 0, 1, 4, 5));
    wasm_v128_store(dst + ds, wasm_i32x4_shuffle(ab0, cd0, 2, 3, 6, 7));
    wasm_v128_store(dst + 2 * ds, wasm_i32x4_shuffle(ab1, cd1, 0, 1, 4, 5));
    wasm_v128_store(dst + 3 * ds, wasm_i32x4_shuffle(ab1, cd1, 2, 3, 6, 7));
#elif defined(__aarch64__)
    int32x4_t a = vld1q_s32(src), b = vld1q_s32(src + ss);
    int32x4_t c = vld1q_s32(src + 2 * ss), d = vld1q_s32(src + 3 * ss);
    int32x4_t ab0 = vzip1q_s32(a, b), ab1 = vzip2q_s32(a, b);
    int32x4_t cd0 = vzip1q_s32(c, d), cd1 = vzip2q_s32(c, d);
    vst1q_s32(dst, vcombine_s32(vget_low_s32(ab0), vget_low_s32(cd0)));
    vst1q_s32(dst + ds, vcombine_s32(vget_high_s32(ab0), vget_high_s32(cd0)));
    vst1q_s32(dst + 2 * ds, vcombine_s32(vget_low_s32(ab1), vget_low_s32(cd1)));
    vst1q_s32(dst + 3 * ds, vcombine_s32(vget_high_s32(ab1), vget_high_s32(cd1)));
#elif defined(__SSE2__)
    __m128i a = _mm_loadu_si128((const __m128i*)src);
    __m128i b = _mm_loadu_si128((const __m128i*)(src + ss));
    __m128i c = _mm_loadu_si128((const __m128i*)(src + 2 * ss));
    __m128i d = _mm_loadu_si128((const __m128i*)(src + 3 * ss));
    __m128i ab0 = _mm_unpacklo_epi32(a, b), ab1 = _mm_unpackhi_epi32(a, b);
    __m128i cd0 = _mm_unpacklo_epi32(c, d), cd1 = _mm_unpackhi_epi32(c, d);
    _mm_storeu_si128((__m128i*)dst, _mm_unpacklo_epi64(ab0, cd0));
    _mm_storeu_si128((__m128i*)(dst + ds), _mm_unpackhi_epi64(ab0, cd0));
    _mm_storeu_si128((__m128i*)(dst + 2 * ds), _mm_unpacklo_epi64(ab1, cd1));
    _mm_storeu_si128((__m128i*)(dst + 3 * ds), _mm_unpackhi_epi64(ab1, cd1));
#endif
}
#endif

static OPJ_UINT32 opj_sa_pow2_shift(OPJ_UINT32 v)
{
    OPJ_UINT32 s = 0;
    if (v == 0 || (v & (v - 1U)) != 0) {
        return 32U; /* not a power of 2 */
    }
    while ((v >> s) > 1U) {
        ++s;
    }
    return s;
}

struct opj_sparse_array_int32 {
    OPJ_UINT32 width;
    OPJ_UINT32 height;
    OPJ_UINT32 block_width;
    OPJ_UINT32 block_height;
    OPJ_UINT32 block_width_shift;
    OPJ_UINT32 block_height_shift;
    OPJ_UINT32 block_count_hor;
    OPJ_UINT32 block_count_ver;
    OPJ_INT32** data_blocks;
};

opj_sparse_array_int32_t* opj_sparse_array_int32_create(OPJ_UINT32 width,
        OPJ_UINT32 height,
        OPJ_UINT32 block_width,
        OPJ_UINT32 block_height)
{
    opj_sparse_array_int32_t* sa;

    if (width == 0 || height == 0 || block_width == 0 || block_height == 0) {
        return NULL;
    }
    if (block_width > ((OPJ_UINT32)~0U) / block_height / sizeof(OPJ_INT32)) {
        return NULL;
    }

    sa = (opj_sparse_array_int32_t*) opj_calloc(1,
            sizeof(opj_sparse_array_int32_t));
    sa->width = width;
    sa->height = height;
    sa->block_width = block_width;
    sa->block_height = block_height;
    sa->block_width_shift = opj_sa_pow2_shift(block_width);
    sa->block_height_shift = opj_sa_pow2_shift(block_height);
    sa->block_count_hor = opj_uint_ceildiv(width, block_width);
    sa->block_count_ver = opj_uint_ceildiv(height, block_height);
    if (sa->block_count_hor > ((OPJ_UINT32)~0U) / sa->block_count_ver) {
        opj_free(sa);
        return NULL;
    }
    sa->data_blocks = (OPJ_INT32**) opj_calloc(sizeof(OPJ_INT32*),
                      (size_t) sa->block_count_hor * sa->block_count_ver);
    if (sa->data_blocks == NULL) {
        opj_free(sa);
        return NULL;
    }

    return sa;
}

void opj_sparse_array_int32_free(opj_sparse_array_int32_t* sa)
{
    if (sa) {
        OPJ_UINT32 i;
        for (i = 0; i < sa->block_count_hor * sa->block_count_ver; i++) {
            if (sa->data_blocks[i]) {
                opj_free(sa->data_blocks[i]);
            }
        }
        opj_free(sa->data_blocks);
        opj_free(sa);
    }
}

OPJ_BOOL opj_sparse_array_is_region_valid(const opj_sparse_array_int32_t* sa,
        OPJ_UINT32 x0,
        OPJ_UINT32 y0,
        OPJ_UINT32 x1,
        OPJ_UINT32 y1)
{
    return !(x0 >= sa->width || x1 <= x0 || x1 > sa->width ||
             y0 >= sa->height || y1 <= y0 || y1 > sa->height);
}

static OPJ_BOOL opj_sparse_array_int32_read_or_write(
    const opj_sparse_array_int32_t* sa,
    OPJ_UINT32 x0,
    OPJ_UINT32 y0,
    OPJ_UINT32 x1,
    OPJ_UINT32 y1,
    OPJ_INT32* buf,
    OPJ_UINT32 buf_col_stride,
    OPJ_UINT32 buf_line_stride,
    OPJ_BOOL forgiving,
    OPJ_BOOL is_read_op)
{
    OPJ_UINT32 y, block_y;
    OPJ_UINT32 y_incr = 0;
    const OPJ_UINT32 block_width = sa->block_width;
    const OPJ_UINT32 block_height = sa->block_height;
    const OPJ_UINT32 bw_shift = sa->block_width_shift;
    const OPJ_UINT32 bh_shift = sa->block_height_shift;
    const OPJ_UINT32 x0_block = bw_shift < 32U ? (x0 >> bw_shift) : (x0 / block_width);
    const OPJ_UINT32 x0_rem = bw_shift < 32U ? (x0 & (block_width - 1U)) : (x0 % block_width);
    const OPJ_UINT32 y0_rem = bh_shift < 32U ? (y0 & (block_height - 1U)) : (y0 % block_height);

    if (!opj_sparse_array_is_region_valid(sa, x0, y0, x1, y1)) {
        return forgiving;
    }

    block_y = bh_shift < 32U ? (y0 >> bh_shift) : (y0 / block_height);
    for (y = y0; y < y1; block_y ++, y += y_incr) {
        OPJ_UINT32 x, block_x;
        OPJ_UINT32 x_incr = 0;
        OPJ_UINT32 block_y_offset;
        y_incr = (y == y0) ? block_height - y0_rem : block_height;
        block_y_offset = block_height - y_incr;
        y_incr = opj_uint_min(y_incr, y1 - y);
        block_x = x0_block;
        for (x = x0; x < x1; block_x ++, x += x_incr) {
            OPJ_UINT32 j;
            OPJ_UINT32 block_x_offset;
            OPJ_INT32* src_block;
            x_incr = (x == x0) ? block_width - x0_rem : block_width;
            block_x_offset = block_width - x_incr;
            x_incr = opj_uint_min(x_incr, x1 - x);
            src_block = sa->data_blocks[block_y * sa->block_count_hor + block_x];
            if (is_read_op) {
                if (src_block == NULL) {
                    OPJ_INT32* dest_ptr = buf + (y - y0) * (OPJ_SIZE_T)buf_line_stride +
                                          (x - x0) * (OPJ_SIZE_T)buf_col_stride;
                    if (buf_col_stride == 1) {
                        if (x_incr == 8U) {
                            for (j = 0; j < y_incr; j++) {
                                memset(dest_ptr, 0, 8U * sizeof(OPJ_INT32));
                                dest_ptr += buf_line_stride;
                            }
                        } else if (x_incr == 4U) {
                            for (j = 0; j < y_incr; j++) {
                                memset(dest_ptr, 0, 4U * sizeof(OPJ_INT32));
                                dest_ptr += buf_line_stride;
                            }
                        } else {
                            for (j = 0; j < y_incr; j++) {
                                memset(dest_ptr, 0, sizeof(OPJ_INT32) * x_incr);
                                dest_ptr += buf_line_stride;
                            }
                        }
                    } else if (buf_line_stride == 1U) {
                        OPJ_UINT32 k;
                        if (y_incr == 8U) {
                            for (k = 0; k < x_incr; k++) {
                                memset(dest_ptr + (OPJ_SIZE_T)k * buf_col_stride, 0,
                                       8U * sizeof(OPJ_INT32));
                            }
                        } else {
                            for (k = 0; k < x_incr; k++) {
                                memset(dest_ptr + (OPJ_SIZE_T)k * buf_col_stride, 0,
                                       sizeof(OPJ_INT32) * y_incr);
                            }
                        }
                    } else {
                        for (j = 0; j < y_incr; j++) {
                            OPJ_UINT32 k;
                            for (k = 0; k < x_incr; k++) {
                                dest_ptr[k * buf_col_stride] = 0;
                            }
                            dest_ptr += buf_line_stride;
                        }
                    }
                } else {
                    const OPJ_INT32* OPJ_RESTRICT src_ptr = src_block + block_y_offset *
                                                            (OPJ_SIZE_T)block_width + block_x_offset;
                    OPJ_INT32* OPJ_RESTRICT dest_ptr = buf + (y - y0) * (OPJ_SIZE_T)buf_line_stride
                                                       +
                                                       (x - x0) * (OPJ_SIZE_T)buf_col_stride;
                    if (buf_col_stride == 1) {
                        if (x_incr == 8U) {
                            for (j = 0; j < y_incr; j++) {
                                memcpy(dest_ptr, src_ptr, 8U * sizeof(OPJ_INT32));
                                dest_ptr += buf_line_stride;
                                src_ptr += block_width;
                            }
                        } else if (x_incr == 4U) {
                            for (j = 0; j < y_incr; j++) {
                                memcpy(dest_ptr, src_ptr, 4U * sizeof(OPJ_INT32));
                                dest_ptr += buf_line_stride;
                                src_ptr += block_width;
                            }
                        } else {
                            for (j = 0; j < y_incr; j++) {
                                memcpy(dest_ptr, src_ptr, sizeof(OPJ_INT32) * x_incr);
                                dest_ptr += buf_line_stride;
                                src_ptr += block_width;
                            }
                        }
                    } else {
                        if (x_incr == 1) {
                            for (j = 0; j < y_incr; j++) {
                                *dest_ptr = *src_ptr;
                                dest_ptr += buf_line_stride;
                                src_ptr += block_width;
                            }
                        } else if (y_incr == 1 && buf_col_stride == 2) {
                            OPJ_UINT32 k;
                            for (k = 0; k < (x_incr & ~3U); k += 4) {
                                dest_ptr[k * 2U] = src_ptr[k];
                                dest_ptr[(k + 1) * 2U] = src_ptr[k + 1];
                                dest_ptr[(k + 2) * 2U] = src_ptr[k + 2];
                                dest_ptr[(k + 3) * 2U] = src_ptr[k + 3];
                            }
                            for (; k < x_incr; k++) {
                                dest_ptr[k * 2U] = src_ptr[k];
                            }
                        } else if (buf_line_stride == 1U && buf_col_stride >= 4U &&
                                   y_incr >= 4U && x_incr >= 4U) {
                            /* Column-major destination (e.g. 9/7 partial horizontal interleave):
                             * transpose 4x4 tiles with SIMD to keep loads and stores contiguous. */
                            OPJ_UINT32 jj = 0;
#ifdef OPJ_SA_TRANSPOSE4
                            for (; jj + 4U <= y_incr; jj += 4U) {
                                OPJ_UINT32 k = 0;
                                const OPJ_INT32* srow = src_ptr + (OPJ_SIZE_T)jj * block_width;
                                OPJ_INT32* drow = dest_ptr + jj;
                                for (; k + 4U <= x_incr; k += 4U) {
                                    opj_sa_transpose4_i32(srow + k, block_width,
                                                          drow + (OPJ_SIZE_T)k * buf_col_stride,
                                                          buf_col_stride);
                                }
                                for (; k < x_incr; k++) {
                                    OPJ_INT32* dk = drow + (OPJ_SIZE_T)k * buf_col_stride;
                                    dk[0] = srow[k];
                                    dk[1] = srow[block_width + k];
                                    dk[2] = srow[2 * (OPJ_SIZE_T)block_width + k];
                                    dk[3] = srow[3 * (OPJ_SIZE_T)block_width + k];
                                }
                            }
#endif
                            for (; jj < y_incr; jj++) {
                                OPJ_UINT32 k;
                                const OPJ_INT32* srow = src_ptr + (OPJ_SIZE_T)jj * block_width;
                                OPJ_INT32* drow = dest_ptr + jj;
                                for (k = 0; k < x_incr; k++) {
                                    drow[(OPJ_SIZE_T)k * buf_col_stride] = srow[k];
                                }
                            }
                        } else if (x_incr >= 8 && buf_col_stride == 8) {
                            for (j = 0; j < y_incr; j++) {
                                OPJ_UINT32 k;
                                for (k = 0; k < (x_incr & ~3U); k += 4) {
                                    dest_ptr[k * 8U] = src_ptr[k];
                                    dest_ptr[(k + 1) * 8U] = src_ptr[k + 1];
                                    dest_ptr[(k + 2) * 8U] = src_ptr[k + 2];
                                    dest_ptr[(k + 3) * 8U] = src_ptr[k + 3];
                                }
                                for (; k < x_incr; k++) {
                                    dest_ptr[k * 8U] = src_ptr[k];
                                }
                                dest_ptr += buf_line_stride;
                                src_ptr += block_width;
                            }
                        } else {
                            /* General case */
                            for (j = 0; j < y_incr; j++) {
                                OPJ_UINT32 k;
                                for (k = 0; k < x_incr; k++) {
                                    dest_ptr[k * buf_col_stride] = src_ptr[k];
                                }
                                dest_ptr += buf_line_stride;
                                src_ptr += block_width;
                            }
                        }
                    }
                }
            } else {
                if (src_block == NULL) {
                    const size_t block_bytes = (size_t) sa->block_width * sa->block_height *
                                               sizeof(OPJ_INT32);
                    if (x_incr == block_width && y_incr == block_height) {
                        /* Full block overwrite: skip zero-initialization. */
                        src_block = (OPJ_INT32*) opj_malloc(block_bytes);
                    } else {
                        src_block = (OPJ_INT32*) opj_calloc(1, block_bytes);
                    }
                    if (src_block == NULL) {
                        return OPJ_FALSE;
                    }
                    sa->data_blocks[block_y * sa->block_count_hor + block_x] = src_block;
                }

                {
                    OPJ_INT32* OPJ_RESTRICT dest_ptr = src_block + block_y_offset *
                                                       (OPJ_SIZE_T)block_width + block_x_offset;
                    const OPJ_INT32* OPJ_RESTRICT src_ptr = buf + (y - y0) *
                                                            (OPJ_SIZE_T)buf_line_stride + (x - x0) * (OPJ_SIZE_T)buf_col_stride;
                    if (buf_col_stride == 1) {
                        if (x_incr == 8U) {
                            for (j = 0; j < y_incr; j++) {
                                memcpy(dest_ptr, src_ptr, 8U * sizeof(OPJ_INT32));
                                dest_ptr += block_width;
                                src_ptr += buf_line_stride;
                            }
                        } else if (x_incr == 4U) {
                            for (j = 0; j < y_incr; j++) {
                                memcpy(dest_ptr, src_ptr, 4U * sizeof(OPJ_INT32));
                                dest_ptr += block_width;
                                src_ptr += buf_line_stride;
                            }
                        } else {
                            for (j = 0; j < y_incr; j++) {
                                memcpy(dest_ptr, src_ptr, sizeof(OPJ_INT32) * x_incr);
                                dest_ptr += block_width;
                                src_ptr += buf_line_stride;
                            }
                        }
                    } else if (x_incr == 1) {
                        for (j = 0; j < y_incr; j++) {
                            *dest_ptr = *src_ptr;
                            src_ptr += buf_line_stride;
                            dest_ptr += block_width;
                        }
                    } else if (buf_line_stride == 1U && y_incr >= 4U && x_incr >= 4U) {
                        /* Column-major source (e.g. 9/7 partial horizontal writeback):
                         * transpose 4x4 tiles with SIMD to keep loads and stores contiguous. */
                        OPJ_UINT32 jj = 0;
#ifdef OPJ_SA_TRANSPOSE4
                        for (; jj + 4U <= y_incr; jj += 4U) {
                            OPJ_UINT32 k = 0;
                            const OPJ_INT32* srow = src_ptr + jj;
                            OPJ_INT32* drow = dest_ptr + (OPJ_SIZE_T)jj * block_width;
                            for (; k + 4U <= x_incr; k += 4U) {
                                opj_sa_transpose4_i32(srow + (OPJ_SIZE_T)k * buf_col_stride,
                                                      buf_col_stride, drow + k, block_width);
                            }
                            for (; k < x_incr; k++) {
                                const OPJ_INT32* sk = srow + (OPJ_SIZE_T)k * buf_col_stride;
                                drow[k] = sk[0];
                                drow[block_width + k] = sk[1];
                                drow[2 * (OPJ_SIZE_T)block_width + k] = sk[2];
                                drow[3 * (OPJ_SIZE_T)block_width + k] = sk[3];
                            }
                        }
#endif
                        for (; jj < y_incr; jj++) {
                            OPJ_UINT32 k;
                            const OPJ_INT32* srow = src_ptr + jj;
                            OPJ_INT32* drow = dest_ptr + (OPJ_SIZE_T)jj * block_width;
                            for (k = 0; k < x_incr; k++) {
                                drow[k] = srow[(OPJ_SIZE_T)k * buf_col_stride];
                            }
                        }
                    } else if (x_incr >= 8 && buf_col_stride == 8) {
                        for (j = 0; j < y_incr; j++) {
                            OPJ_UINT32 k;
                            for (k = 0; k < (x_incr & ~3U); k += 4) {
                                dest_ptr[k] = src_ptr[k * 8U];
                                dest_ptr[k + 1] = src_ptr[(k + 1) * 8U];
                                dest_ptr[k + 2] = src_ptr[(k + 2) * 8U];
                                dest_ptr[k + 3] = src_ptr[(k + 3) * 8U];
                            }
                            for (; k < x_incr; k++) {
                                dest_ptr[k] = src_ptr[k * 8U];
                            }
                            src_ptr += buf_line_stride;
                            dest_ptr += block_width;
                        }
                    } else {
                        /* General case */
                        for (j = 0; j < y_incr; j++) {
                            OPJ_UINT32 k;
                            for (k = 0; k < x_incr; k++) {
                                dest_ptr[k] = src_ptr[k * buf_col_stride];
                            }
                            src_ptr += buf_line_stride;
                            dest_ptr += block_width;
                        }
                    }
                }
            }
        }
    }

    return OPJ_TRUE;
}

OPJ_BOOL opj_sparse_array_int32_read(const opj_sparse_array_int32_t* sa,
                                     OPJ_UINT32 x0,
                                     OPJ_UINT32 y0,
                                     OPJ_UINT32 x1,
                                     OPJ_UINT32 y1,
                                     OPJ_INT32* dest,
                                     OPJ_UINT32 dest_col_stride,
                                     OPJ_UINT32 dest_line_stride,
                                     OPJ_BOOL forgiving)
{
    return opj_sparse_array_int32_read_or_write(
               (opj_sparse_array_int32_t*)sa, x0, y0, x1, y1,
               dest,
               dest_col_stride,
               dest_line_stride,
               forgiving,
               OPJ_TRUE);
}

OPJ_BOOL opj_sparse_array_int32_write(opj_sparse_array_int32_t* sa,
                                      OPJ_UINT32 x0,
                                      OPJ_UINT32 y0,
                                      OPJ_UINT32 x1,
                                      OPJ_UINT32 y1,
                                      const OPJ_INT32* src,
                                      OPJ_UINT32 src_col_stride,
                                      OPJ_UINT32 src_line_stride,
                                      OPJ_BOOL forgiving)
{
    return opj_sparse_array_int32_read_or_write(sa, x0, y0, x1, y1,
            (OPJ_INT32*)src,
            src_col_stride,
            src_line_stride,
            forgiving,
            OPJ_FALSE);
}
