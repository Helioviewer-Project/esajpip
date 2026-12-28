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

#ifndef OPJ_DWT_H
#define OPJ_DWT_H
/**
@file dwt.h
@brief Implementation of a discrete wavelet transform (DWT)

The functions in DWT.C have for goal to realize forward and inverse discret wavelet
transform with filter 5-3 (reversible) and filter 9-7 (irreversible). The functions in
DWT.C are used by some function in TCD.C.
*/

/** @defgroup DWT DWT - Implementation of a discrete wavelet transform */
/*@{*/


/** @name Exported functions */
/*@{*/
/* ----------------------------------------------------------------------- */
/**
Forward 5-3 wavelet transform in 2-D.
Apply a reversible DWT transform to a component of an image.
@param p_tcd TCD handle
@param tilec Tile component information (current tile)
*/
OPJ_BOOL opj_dwt_encode(opj_tcd_t *p_tcd,
                        opj_tcd_tilecomp_t * tilec);

/**
Inverse 5-3 wavelet transform in 2-D.
Apply a reversible inverse DWT transform to a component of an image.
@param p_tcd TCD handle
@param tilec Tile component information (current tile)
@param numres Number of resolution levels to decode
*/
OPJ_BOOL opj_dwt_decode(opj_tcd_t *p_tcd,
                        opj_tcd_tilecomp_t* tilec,
                        OPJ_UINT32 numres);

/**
Get the norm of a wavelet function of a subband at a specified level for the reversible 5-3 DWT.
@param level Level of the wavelet function
@param orient Band of the wavelet function
@return Returns the norm of the wavelet function
*/
OPJ_FLOAT64 opj_dwt_getnorm(OPJ_UINT32 level, OPJ_UINT32 orient);
/**
Forward 9-7 wavelet transform in 2-D.
Apply an irreversible DWT transform to a component of an image.
@param p_tcd TCD handle
@param tilec Tile component information (current tile)
*/
OPJ_BOOL opj_dwt_encode_real(opj_tcd_t *p_tcd,
                             opj_tcd_tilecomp_t * tilec);
/**
Inverse 9-7 wavelet transform in 2-D.
Apply an irreversible inverse DWT transform to a component of an image.
@param p_tcd TCD handle
@param tilec Tile component information (current tile)
@param numres Number of resolution levels to decode
*/
OPJ_BOOL opj_dwt_decode_real(opj_tcd_t *p_tcd,
                             opj_tcd_tilecomp_t* OPJ_RESTRICT tilec,
                             OPJ_UINT32 numres);

/**
Get the norm of a wavelet function of a subband at a specified level for the irreversible 9-7 DWT
@param level Level of the wavelet function
@param orient Band of the wavelet function
@return Returns the norm of the 9-7 wavelet
*/
OPJ_FLOAT64 opj_dwt_getnorm_real(OPJ_UINT32 level, OPJ_UINT32 orient);

OPJ_BOOL opj_dwt_init_strip_97(opj_tcd_tilecomp_t *tilec);

/* How the last wavelet pass packs its samples to bytes. */
typedef struct {
    OPJ_BYTE *out;                  /* row y0, column x0 */
    OPJ_SIZE_T stride;              /* also the number of columns */
    OPJ_UINT32 x0, y0, y1;
    OPJ_INT32 lo, hi, add;
    OPJ_UINT32 shr;
} opj_dwt_gray8_t;

/* The area of a resolution that a 9/7 window needs, on the resolution's grid.
 * data holds it as the wavelet transform does: first the low band, then the
 * high band, in both directions. */
typedef struct {
    OPJ_UINT32 x0, y0, x1, y1;
    OPJ_FLOAT32 *data;
    OPJ_UINT32 stride;
} opj_dwt97_plane_t;

/* The coefficients of a code-block, before dequantization. All are zero if data
 * is NULL. */
typedef struct {
    const void *data;               /* rows of stride samples */
    OPJ_UINT16 stride;
    OPJ_BYTE wide;                  /* samples of 16 bits instead of 8 */
    OPJ_BYTE owner;                 /* for Tier-1 */
} opj_dwt97_block_t;

/* The bands HL, LH and HH of a level. blocks has blocks_h rows of blocks_w for
 * each. */
typedef struct {
    OPJ_UINT32 left, above;         /* where the window starts in the bands */
    opj_dwt97_block_t *blocks;
    OPJ_UINT32 block_w, block_h;    /* log2 of the size of a code-block */
    OPJ_UINT32 blocks_w, blocks_h;  /* number of them that a band can have */
    OPJ_FLOAT32 step[3];
} opj_dwt97_bands_t;

#define OPJ_DWT97_LEVELS 4U

/* A gray window, or a whole tile, whose finest 9/7 levels are reconstructed in
 * strips of rows as Tier-1 completes them. */
typedef struct {
    OPJ_UINT32 top;                 /* the finest decoded resolution */
    OPJ_UINT32 depth;               /* number of those levels, at least 2 */
    opj_dwt_gray8_t gray8;
    /* Those of the finest levels have no data. */
    opj_dwt97_plane_t planes[OPJ_J2K_MAXRLVLS];
    OPJ_SIZE_T plane_samples;       /* in all planes */
    OPJ_BOOL whole;                 /* every block of the planes is decoded */
    OPJ_SIZE_T scratch_size;        /* bytes that each concurrent strip needs */
    OPJ_UINT32 num_units;           /* in the window */
    opj_dwt97_bands_t bands[OPJ_DWT97_LEVELS];  /* the finest level first */
} opj_dwt97_strips_t;

/* A unit is this many rows of the finest bands. */
#define OPJ_DWT97_UNIT_ROWS 64U
#define OPJ_DWT97_BLOCKS(b) (3U * (OPJ_SIZE_T)(b)->blocks_w * (b)->blocks_h)

/* Returns OPJ_FALSE if the tile component needs the ordinary transform. The
 * caller provides the blocks of the finest levels, all zero, and plane_samples samples
 * through opj_dwt97_strips_bind. */
OPJ_BOOL opj_dwt97_strips_init(const opj_tcd_t *p_tcd,
                               const opj_tcd_tilecomp_t *tilec, opj_dwt97_strips_t *s);
void opj_dwt97_strips_bind(opj_dwt97_strips_t *s, OPJ_FLOAT32 *data);
/* The unit of a row of a finest band. */
OPJ_UINT32 opj_dwt97_strips_unit(const opj_dwt97_strips_t *s, OPJ_INT32 y);
/* The entry of a code-block of the finest levels, or NULL if the window does
 * not need it. */
opj_dwt97_block_t *opj_dwt97_strips_block(const opj_dwt97_strips_t *s, OPJ_UINT32 resno,
        const opj_tcd_band_t *band, const opj_tcd_cblk_dec_t *cblk);
/* The rows of blocks in a unit, for each of the finest bands. */
void opj_dwt97_strips_unit_rows(const opj_dwt97_strips_t *s, OPJ_UINT32 unit,
                                OPJ_UINT32 *first, OPJ_UINT32 *end);
/* Stores the coefficients of a code-block of the levels below, or zeros if data
 * is NULL. */
void opj_dwt97_strips_store(const opj_dwt97_strips_t *s, OPJ_UINT32 resno,
                            const opj_tcd_band_t *band,
                            const opj_tcd_cblk_dec_t *cblk, const OPJ_INT32 *data);
/* Reconstructs the levels below the finest ones on the calling thread. */
OPJ_BOOL opj_dwt97_strips_coarse(const opj_dwt97_strips_t *s);
/* Writes the output rows of a strip. There are as many strips as units. Each
 * one needs the coarser levels and the blocks of its own unit and of the
 * previous one. If the scratch memory was last used for the preceding strip,
 * the transform just continues. */
void opj_dwt97_strips_decode(const opj_dwt97_strips_t *s, void *scratch,
                             OPJ_UINT32 strip, OPJ_BOOL resume);
/**
Explicit calculation of the Quantization Stepsizes
@param tccp Tile-component coding parameters
@param prec Precint analyzed
*/
void opj_dwt_calc_explicit_stepsizes(opj_tccp_t * tccp, OPJ_UINT32 prec);
/* ----------------------------------------------------------------------- */
/*@}*/

/*@}*/

#endif /* OPJ_DWT_H */
