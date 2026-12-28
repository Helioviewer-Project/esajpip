/* Pixel conversion on lossless codestreams with known sample values. */
#include "hvc_openjpeg.h"
#define OPJ_SKIP_POISON
#include "simd_128.h"
#include "opj_includes.h"
#include "t1_cache.h"
#include "decoder_header.h"
#include "decoder_workspace.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
    uint8_t *data;
    size_t at, size, capacity;
} output;

static OPJ_SIZE_T write_bytes(void *bytes, OPJ_SIZE_T size, void *user) {
    output *out = user;
    if (size > out->capacity - out->at) return (OPJ_SIZE_T)-1;
    memcpy(out->data + out->at, bytes, size);
    out->at += size;
    if (out->at > out->size) out->size = out->at;
    return size;
}

static OPJ_BOOL seek_bytes(OPJ_OFF_T at, void *user) {
    output *out = user;
    if (at < 0 || (uint64_t)at > out->capacity) return OPJ_FALSE;
    out->at = (size_t)at;
    return OPJ_TRUE;
}

static OPJ_OFF_T skip_bytes(OPJ_OFF_T count, void *user) {
    output *out = user;
    if (count < 0 || (uint64_t)count > out->capacity - out->at) return -1;
    out->at += (size_t)count;
    return count;
}

static void check(int ok, const char *why) {
    if (!ok) {
        fprintf(stderr, "%s\n", why);
        exit(1);
    }
}

static const int worker_counts[] = {0, 1, 4, 8};

/* Context outputs are borrowed; keep fresh-decoder references separately. */
static void verify_reuse(const output *encoded, const uint8_t *full, const hv_render *render, size_t components) {
    for (size_t worker_case = 0; worker_case < sizeof worker_counts / sizeof *worker_counts; worker_case++) {
        int threads = worker_counts[worker_case];
        if (threads && !opj_has_thread_support()) continue;
        hvc_decoder *decoder = hvc_decoder_create(threads);
        check(decoder != NULL, "context allocation");
        hvc_image image, reference;
        char error[256] = {0};
        for (int reduce = 2; reduce >= 0; --reduce) {
            check(hvc_openjpeg_decode(encoded->data, encoded->size, reduce,
                render, &reference, error, sizeof error) == 0, error);
            for (int repeat = 0; repeat < 2; ++repeat) {
                check(hvc_openjpeg_decode_context(decoder, encoded->data, encoded->size,
                    reduce, render, &image, error, sizeof error) == 0, error);
                check(image.width == reference.width && image.height == reference.height &&
                    memcmp(image.pixels, reference.pixels, image.width * image.height * components) == 0,
                    "context pixels differ from fresh decoding");
            }
            free(reference.pixels);
        }
        check(hvc_decoder_codeblock_stat(decoder, 1) > 0, "codeblock reuse did not run");
        check(hvc_decoder_codeblock_stat(decoder, 0) <= 8u * 1024 * 1024, "codeblock budget");
        check(hvc_decoder_retained(decoder) <= 72u * 1024 * 1024 + 768, "workspace budget");
        const uint32_t region[4] = {1, 3, 11, 13};
        check(hvc_openjpeg_decode_region(decoder, encoded->data, encoded->size, 0,
            render, region, &image, error, sizeof error) == 0, error);
        check(image.width == 10 && image.height == 10 && image.x == 1 && image.y == 3 &&
            image.grid_width == 16 && image.grid_height == 16, "crop geometry");
        for (unsigned y = 0; y < image.height; ++y)
            check(memcmp(image.pixels + y * image.width * components, full + ((y + 3) * 16 + 1) * components, 10 * components) == 0,
                "crop pixels differ from whole image");
        const uint32_t bad[4] = {0, 0, 17, 16};
        check(hvc_openjpeg_decode_region(decoder, encoded->data, encoded->size, 0,
            render, bad, &image, error, sizeof error) == -1, "invalid crop accepted");
        check(hvc_openjpeg_decode_context(decoder, encoded->data, 3, 0,
            render, &image, error, sizeof error) == -1, "truncated input accepted");
        check(hvc_openjpeg_decode_context(decoder, encoded->data, encoded->size, 0,
            render, &image, error, sizeof error) == 0, error);
        check(image.width == 16 && image.height == 16 && memcmp(image.pixels, full, 256 * components) == 0,
            "whole-frame recovery retained region or damaged pixels");
        hvc_decoder_destroy(decoder);
    }
}

static OPJ_SIZE_T read_bytes(void *bytes, OPJ_SIZE_T size, void *user) {
    output *in = user;
    if (in->at == in->size) return (OPJ_SIZE_T)-1;
    if (size > in->size - in->at) size = in->size - in->at;
    memcpy(bytes, in->data + in->at, size);
    in->at += size;
    return size;
}

static opj_image_t *read_header(output *in, opj_codec_t *codec, opj_stream_t *stream, unsigned layers) {
    opj_image_t *image = NULL;
    opj_dparameters_t parameters;
    check(codec != NULL && stream != NULL, "header decoder allocation");
    in->at = 0;
    opj_set_default_decoder_parameters(&parameters);
    parameters.cp_layer = layers;
    opj_stream_set_user_data(stream, in, NULL);
    opj_stream_set_user_data_length(stream, in->size);
    opj_stream_set_read_function(stream, read_bytes);
    opj_stream_set_seek_function(stream, seek_bytes);
    opj_stream_set_skip_function(stream, skip_bytes);
    check(opj_setup_decoder(codec, &parameters) && opj_read_header(stream, codec, &image), "read encoded header");
    return image;
}

static void verify_header(const output *encoded, OPJ_UINT32 components, const OPJ_UINT32 *expected_resolutions,
                          OPJ_UINT32 expected_layers) {
    output in = *encoded;
    opj_codec_t *codec = opj_create_decompress(OPJ_CODEC_J2K);
    opj_stream_t *stream = opj_stream_create(8192, OPJ_TRUE);
    opj_image_t *image = read_header(&in, codec, stream, 0);
    for (OPJ_UINT32 c = 0; c < components; c++) {
        OPJ_UINT32 resolutions = 0, layers = 0;
        check(opj_decoder_get_coding_parameters(codec, c, &resolutions, &layers) &&
              resolutions == (expected_resolutions ? expected_resolutions[c] : 3) && layers == expected_layers,
              "main-header coding parameters differ from COD/COC settings");
    }
    OPJ_UINT32 resolutions = 123, layers = 456;
    check(!opj_decoder_get_coding_parameters(codec, components, &resolutions, &layers) &&
          resolutions == 123 && layers == 456, "missing header component changed outputs");
    opj_image_destroy(image);
    opj_stream_destroy(stream);
    opj_destroy_codec(codec);
}

static void encode_samples(opj_image_t *input, output *out, opj_cparameters_t *parameters) {
    opj_codec_t *codec = opj_create_compress(OPJ_CODEC_J2K);
    opj_stream_t *stream = opj_stream_create(8192, OPJ_FALSE);
    check(codec != NULL && stream != NULL, "encoder allocation");
    opj_stream_set_user_data(stream, out, NULL);
    opj_stream_set_write_function(stream, write_bytes);
    opj_stream_set_seek_function(stream, seek_bytes);
    opj_stream_set_skip_function(stream, skip_bytes);
    const char *options[] = {"PLT=YES", NULL};
    check(opj_setup_encoder(codec, parameters, input) &&
          opj_encoder_set_extra_options(codec, options) && opj_start_compress(codec, input, stream) &&
          opj_encode(codec, stream) && opj_end_compress(codec, stream), "encode known samples");
    opj_stream_destroy(stream);
    opj_destroy_codec(codec);
    OPJ_UINT32 expected_res[4];
    for (OPJ_UINT32 c = 0; c < input->numcomps && c < 4; ++c) {
        expected_res[c] = (OPJ_UINT32)parameters->numresolution;
    }
    verify_header(out, input->numcomps, input->numcomps <= 4 ? expected_res : NULL,
                  (OPJ_UINT32)parameters->tcp_numlayers);
}

static void encode_mct(opj_image_t *input, output *out, int irreversible, int mct) {
    opj_cparameters_t parameters;
    opj_set_default_encoder_parameters(&parameters);
    parameters.numresolution = (input->x1 < 4 || input->y1 < 4) ? 2 : 3;
    parameters.tcp_numlayers = 1;
    parameters.cp_disto_alloc = 1;
    parameters.irreversible = irreversible;
    parameters.tcp_mct = (input->numcomps == 3 && mct) ? 1 : 0;
    encode_samples(input, out, &parameters);
}

static void encode(opj_image_t *input, output *out, int irreversible) {
    encode_mct(input, out, irreversible, 0);
}

/* opj_decode retains the single tile for subsequent area requests. Switch
 * between full-height strips, sparse windows and the entire tile. */
static void verify_areas(output in, unsigned layers, int packed) {
    opj_codec_t *codec = opj_create_decompress(OPJ_CODEC_J2K);
    opj_stream_t *stream = opj_stream_create(8192, OPJ_TRUE);
    opj_image_t *image = read_header(&in, codec, stream, layers);
    unsigned w = image->x1, h = image->y1;
    const unsigned areas[][4] = {
        {320, 0, 492, h}, {5, 1, 120, h - 2}, {64, 0, 232, h},
        {255, 0, 256, h}, {w - 1, 0, w, h}, {0, 0, w, h}
    };
    output copy = in;
    opj_codec_t *fresh = opj_create_decompress(OPJ_CODEC_J2K);
    opj_stream_t *source = opj_stream_create(8192, OPJ_TRUE);
    opj_image_t *ref = read_header(&copy, fresh, source, layers);
    check(opj_decode(fresh, source, ref), "reference area decode");
    uint8_t *gray = malloc((size_t)w * h);
    check(gray != NULL, "area output allocation");
    for (unsigned i = 0; i < sizeof areas / sizeof areas[0]; i++) {
        const unsigned *a = areas[i];
        unsigned width = a[2] - a[0], height = a[3] - a[1];
        check(opj_set_decode_area(codec, image, a[0], a[1], a[2], a[3]), "repeated area setup");
        size_t size = packed ? opj_decoder_gray8_size(codec, image, 0, 0) : 0;
        check(size == (packed ? width * height : 0), "repeated gray8 size");
        opj_decoder_gray8_output(codec, 0, size ? gray : NULL);
        check(opj_decode(codec, stream, image), "repeated area decode");
        check(image->comps[0].w == width && image->comps[0].h == height, "repeated area size");
        for (unsigned y = 0; y < height; y++) {
            const OPJ_INT32 *row = ref->comps[0].data + (y + a[1]) * w + a[0];
            if (size) {
                for (unsigned x = 0; x < width; x++)
                    check(gray[y * width + x] == row[x], "repeated gray8 pixels");
            } else {
                check(!memcmp(image->comps[0].data + y * width, row, width * sizeof(*row)),
                      "repeated area pixels");
            }
        }
    }
    free(gray);
    opj_image_destroy(ref);
    opj_stream_destroy(source);
    opj_destroy_codec(fresh);
    opj_image_destroy(image);
    opj_stream_destroy(stream);
    opj_destroy_codec(codec);
}

/* At the third decomposition, x1=492 maps to high-band sample 61.
 * Synthesis still needs sample 64 in the next codeblock. */
static void verify_irreversible_boundary(void) {
    output out = {malloc(1 << 20), 0, 0, 1 << 20};
    opj_image_cmptparm_t component = {0};
    component.dx = component.dy = 1;
    component.w = 600;
    component.h = 512;
    component.prec = 8;
    opj_image_t *input = opj_image_create(1, &component, OPJ_CLRSPC_GRAY);
    check(out.data && input, "boundary image");
    input->x1 = component.w;
    input->y1 = component.h;
    uint32_t seed = 2;
    for (unsigned i = 0; i < component.w * component.h; i++) {
        seed = seed * 1103515245u + 12345u;
        input->comps[0].data[i] = (int)((seed >> 16) & 255u);
    }
    opj_cparameters_t parameters;
    opj_set_default_encoder_parameters(&parameters);
    parameters.numresolution = 4;
    parameters.irreversible = 1;
    parameters.tcp_numlayers = 1;
    parameters.cp_disto_alloc = 1;
    encode_samples(input, &out, &parameters);
    opj_image_destroy(input);
    verify_areas(out, 0, 0);
    verify_areas(out, 0, 1);
    free(out.data);
}

/* Packed gray windows are reconstructed from their own part of each level, in
 * strips. They must match the whole image from the ordinary transform, next to
 * the edges, across code-block rows and when most blocks are empty. */
static void verify_gray_windows(void) {
    static const struct { unsigned w, h, precinct, block_w, block_h, bits, layers, empty; } cases[] = {
        {700, 590, 0, 64, 64, 8, 1, 0}, {521, 643, 128, 64, 64, 12, 3, 0},
        {640, 640, 64, 32, 32, 8, 2, 1}, {611, 487, 0, 128, 16, 16, 1, 0}
    };
    for (size_t i = 0; i < sizeof cases / sizeof *cases; ++i) {
        const unsigned w = cases[i].w, h = cases[i].h;
        output out = {malloc(4u << 20), 0, 0, 4u << 20};
        opj_image_cmptparm_t component = {0};
        component.dx = component.dy = 1;
        component.w = w;
        component.h = h;
        component.prec = cases[i].bits;
        opj_image_t *input = opj_image_create(1, &component, OPJ_CLRSPC_GRAY);
        check(out.data && input, "gray window image");
        input->x1 = w;
        input->y1 = h;
        uint32_t seed = 5;
        for (unsigned k = 0; k < w * h; k++) {
            const unsigned x = k % w, y = k / w;
            seed = seed * 1103515245u + 12345u;
            input->comps[0].data[k] = cases[i].empty && (x < w / 2 || y > h / 4) ? 1 << (cases[i].bits - 1) :
                                      (int)((seed >> 12) & ((1u << cases[i].bits) - 1u));
        }
        opj_cparameters_t parameters;
        opj_set_default_encoder_parameters(&parameters);
        parameters.numresolution = 6;
        parameters.irreversible = 1;
        parameters.prog_order = OPJ_RPCL;
        parameters.cblockw_init = (int)cases[i].block_w;
        parameters.cblockh_init = (int)cases[i].block_h;
        parameters.tcp_numlayers = (int)cases[i].layers;
        parameters.cp_disto_alloc = 1;
        for (unsigned l = 0; l < cases[i].layers; ++l)
            parameters.tcp_rates[l] = (float)(4 * (cases[i].layers - l));
        if (cases[i].precinct) {
            parameters.csty = 1;
            parameters.res_spec = parameters.numresolution;
            for (int l = 0; l < parameters.res_spec; ++l)
                parameters.prcw_init[l] = parameters.prch_init[l] = (int)cases[i].precinct;
        }
        encode_samples(input, &out, &parameters);
        opj_image_destroy(input);

        const uint32_t regions[][4] = {
            {0, 0, w, h}, {0, 0, 200, 150}, {w - 199, h - 171, w, h}, {131, 77, 452, 398},
            {250, 0, 290, h}, {0, 241, w, 283}, {3, 5, w - 2, h - 1}, {17, h - 64, 400, h - 1},
            {100, 480, 140, 484}
        };
        for (size_t t = 0; t < sizeof worker_counts / sizeof *worker_counts; ++t) {
            if (worker_counts[t] && !opj_has_thread_support()) continue;
            hvc_decoder *decoder = hvc_decoder_create(worker_counts[t]);
            check(decoder != NULL, "gray window decoder");
            for (int reduce = 0; reduce < 4; ++reduce) {
                hvc_image whole, crop;
                char error[256] = {0};
                check(!hvc_openjpeg_decode(out.data, out.size, reduce, NULL, &whole, error, sizeof error), error);
                for (size_t k = 0; k < sizeof regions / sizeof *regions; ++k) {
                    check(!hvc_openjpeg_decode_region(decoder, out.data, out.size, reduce, NULL,
                          regions[k], &crop, error, sizeof error), error);
                    for (unsigned y = 0; y < crop.height; y++)
                        check(!memcmp(crop.pixels + y * crop.width,
                              whole.pixels + (y + crop.y) * whole.width + crop.x, crop.width),
                              "gray window pixels");
                }
                free(whole.pixels);
            }
            hvc_decoder_destroy(decoder);
        }
        free(out.data);
    }
}

#ifdef OPJ_SIMD_128
/* Clipping, ties to even, large positive overflow and an unaligned store. */
static void verify_centered_gray8(void) {
    const float samples[16] = {
        -1e20f, -129.0f, -128.0f, -127.5f, -126.5f, -1.5f, -0.5f, 0.0f,
        0.5f, 1.5f, 2.5f, 125.5f, 126.5f, 127.0f, 128.0f, 1e20f
    };
    const uint8_t expected[16] = {
        0, 0, 0, 0, 2, 126, 128, 128, 128, 130, 130, 254, 254, 255, 255, 255
    };
    uint8_t out[18] = {0};
    opj_simd_store_centered_u8x16(out + 1,
        opj_simd_f32_load(samples), opj_simd_f32_load(samples + 4),
        opj_simd_f32_load(samples + 8), opj_simd_f32_load(samples + 12));
    check(out[0] == 0 && out[17] == 0 && !memcmp(out + 1, expected, sizeof expected),
          "centered gray8 packing");
}
#endif

/* A single empty LL packet. The 1x1 image has no detail subbands
 * with samples, so both advertised resolutions give the same gray. */
static void verify_tiny_levels(void) {
    static const uint8_t bytes[] = {
        0xff, 0x4f, 0xff, 0x51, 0, 41, 0, 0,
        0, 0, 0, 1, 0, 0, 0, 1, 0, 0, 0, 0, 0, 0, 0, 0,
        0, 0, 0, 1, 0, 0, 0, 1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1, 7, 1, 1,
        0xff, 0x52, 0, 12, 0, OPJ_RPCL, 0, 1, 0, 1, 4, 4, 0, 1,
        0xff, 0x5c, 0, 7, 64, 64, 72, 72, 80,
        0xff, 0x90, 0, 10, 0, 0, 0, 0, 0, 15, 0, 1, 0xff, 0x93, 0, 0xff, 0xd9
    };
    hvc_decoder *decoder = hvc_decoder_create(0);
    check(decoder != NULL, "tiny decoder");
    for (int reduce = 0; reduce < 2; ++reduce) {
        char error[256] = {0};
        hvc_image image;
        check(!hvc_openjpeg_decode_context(decoder, bytes, sizeof bytes, reduce, NULL,
              &image, error, sizeof error), error);
        check(image.width == 1 && image.height == 1 && image.pixels[0] == 128, "tiny gray level");
    }
    hvc_decoder_destroy(decoder);
}

/* A right-hand window skips several precincts before reaching its own.
 * A whole-level decode reads every precinct at the requested resolutions. */
static void verify_plt_window(void) {
    uint8_t bytes[65536];
    output out = {bytes, 0, 0, sizeof bytes};
    opj_image_cmptparm_t component = {0};
    component.dx = component.dy = 1;
    component.w = 512;
    component.h = 96;
    component.prec = 8;
    opj_image_t *input = opj_image_create(1, &component, OPJ_CLRSPC_GRAY);
    check(input != NULL, "PLT image");
    input->x1 = component.w;
    input->y1 = component.h;
    for (unsigned i = 0; i < component.w * component.h; i++)
        input->comps[0].data[i] = (int)((i * 13 + i / 37) & 255);
    opj_cparameters_t parameters;
    opj_set_default_encoder_parameters(&parameters);
    /* Multiple rows leave gaps between retained precincts. Each second
     * layer must reuse the first layer's codeblocks and tag trees. */
    parameters.tcp_numlayers = 2;
    parameters.tcp_rates[0] = 4;
    parameters.cp_disto_alloc = 1;
    parameters.prog_order = OPJ_RPCL;
    parameters.csty = 1;
    parameters.numresolution = parameters.res_spec = 3;
    for (int i = 0; i < 3; i++)
        parameters.prcw_init[i] = parameters.prch_init[i] = 32;
    encode_samples(input, &out, &parameters);
    opj_image_destroy(input);

    size_t sot = 2;
    while (sot + 4 < out.size && bytes[sot + 1] != 0x90)
        sot += 2 + (size_t)bytes[sot + 2] * 256 + bytes[sot + 3];
    size_t plt = sot + 12;
    check(plt + 5 < out.size && bytes[plt + 1] == 0x58, "PLT marker");
    size_t end = plt + 2 + (size_t)bytes[plt + 2] * 256 + bytes[plt + 3];
    check(end + 2 < out.size && bytes[end + 1] == 0x93 && out.size + 2 <= sizeof bytes,
          "PLT end");
    /* Some solar encoders pad the table with zero entries. */
    memmove(bytes + end + 2, bytes + end, out.size - end);
    bytes[end] = bytes[end + 1] = 0;
    out.size += 2;
    opj_write_bytes(bytes + plt + 2, (OPJ_UINT32)(end - plt), 2);
    opj_write_bytes(bytes + sot + 6, (OPJ_UINT32)(out.size - 2 - sot), 4);

    verify_areas(out, 1, 0);
    verify_areas(out, 1, 1);
    verify_areas(out, 0, 0);
    verify_areas(out, 0, 1);
    const uint32_t region[4] = {384, 0, 512, component.h};
    hvc_decoder *decoder = hvc_decoder_create(opj_has_thread_support() ? 3 : 0);
    check(decoder != NULL, "PLT decoder");
    char error[256] = {0};
    for (int reduce = 0; reduce < 3; reduce++) {
        hvc_image whole, crop;
        check(hvc_openjpeg_decode(bytes, out.size, reduce, NULL, &whole, error, sizeof error) == 0, error);
        for (int invalid = 0; invalid <= 1; invalid++) {
            /* A wrong total must fall back before the first jump. */
            bytes[plt + 5] ^= (uint8_t)invalid;
            check(hvc_openjpeg_decode_region(decoder, bytes, out.size, reduce, NULL,
                region, &crop, error, sizeof error) == 0, error);
            bytes[plt + 5] ^= (uint8_t)invalid;
            check(crop.width == (128u >> reduce) && crop.height == whole.height, "PLT crop size");
            for (unsigned y = 0; y < crop.height; y++)
                check(!memcmp(crop.pixels + y * crop.width,
                      whole.pixels + y * whole.width + (384u >> reduce), crop.width), "PLT crop pixels");
        }
        free(whole.pixels);
    }
    hvc_image truncated;
    check(hvc_openjpeg_decode_region(decoder, bytes, out.size / 2, 0, NULL,
          region, &truncated, error, sizeof error) != 0, "truncated grayscale crop");

    /* An unsupported ROI shift fails in Tier-1, including the coarse
     * blocks submitted while parsing the final resolution. */
    const uint8_t rgn[] = {0xff, 0x5e, 0, 5, 0, 0, 30};
    check(out.size + sizeof rgn <= sizeof bytes, "RGN capacity");
    memmove(bytes + sot + sizeof rgn, bytes + sot, out.size - sot);
    memcpy(bytes + sot, rgn, sizeof rgn);
    error[0] = 0;
    check(hvc_openjpeg_decode_context(decoder, bytes, out.size + sizeof rgn, 0, NULL,
          &truncated, error, sizeof error) != 0 && error[0], "unsupported RPCL bit plane");
    if (opj_has_thread_support())
        check(strstr(error, "Tier-1") != NULL, "lost early Tier-1 error");
    memmove(bytes + sot, bytes + sot + sizeof rgn, out.size - sot);

    /* Cut the final packet inside a complete tile-part. A threaded RPCL
     * decode has already dispatched the preceding resolutions. Drain them
     * before freeing the packet data and reusing the workspace. */
    size_t cut = out.size - 4;
    uint8_t saved[2];
    memcpy(saved, bytes + cut, 2);
    memcpy(bytes + cut, bytes + out.size - 2, 2);
    opj_write_bytes(bytes + sot + 6, (OPJ_UINT32)(cut - sot), 4);
    check(hvc_openjpeg_decode_context(decoder, bytes, cut + 2, 0, NULL,
          &truncated, error, sizeof error) != 0, "short final RPCL packet");
    memcpy(bytes + cut, saved, 2);
    opj_write_bytes(bytes + sot + 6, (OPJ_UINT32)(out.size - 2 - sot), 4);
    hvc_image restored;
    check(hvc_openjpeg_decode_context(decoder, bytes, out.size, 0, NULL,
          &restored, error, sizeof error) == 0, error);
    for (unsigned i = 0; i < component.w * component.h; i++)
        check(restored.pixels[i] == ((i * 13 + i / 37) & 255), "RPCL decode after failure");

    /* An incomplete progression ends before the requested resolution.
     * The packed gray8 buffer must not expose pixels from the last decode. */
    const uint8_t poc[] = {0xff, 0x5f, 0, 9, 0, 0, 0, 2, 2, 1, OPJ_RPCL};
    check(out.size + sizeof poc <= sizeof bytes, "POC capacity");
    memmove(bytes + sot + sizeof poc, bytes + sot, out.size - sot);
    memcpy(bytes + sot, poc, sizeof poc);
    hvc_image incomplete;
    check(hvc_openjpeg_decode_context(decoder, bytes, out.size + sizeof poc, 0, NULL,
          &incomplete, error, sizeof error) != 0, "missing gray8 resolution");
    check(hvc_openjpeg_decode(bytes, out.size + sizeof poc, 0, NULL,
          &incomplete, error, sizeof error) != 0, "missing unpacked resolution");
    hv_render indexed = {0};
    indexed.channel_count = 1;
    check(hvc_openjpeg_decode_context(decoder, bytes, out.size + sizeof poc, 0, &indexed,
          &incomplete, error, sizeof error) != 0, "missing palette resolution");
    memmove(bytes + sot, bytes + sot + sizeof poc, out.size - sot);

    /* With a correct total but a bad first length, the first packet is
     * read before any jumps. Fall back and parse the remaining headers,
     * including the finer resolution beyond the requested level. */
    size_t first = plt + 5;
    while (first < end && bytes[first] >= 128)
        ++first;
    check(first < end - 1 && bytes[first] < 127 && bytes[end - 1] > 1, "first PLT length");
    ++bytes[first];
    --bytes[end - 1];
    const uint32_t left[4] = {0, 0, 128, component.h};
    hvc_image fallback, reference;
    check(hvc_openjpeg_decode_region(decoder, bytes, out.size, 1, NULL,
          left, &fallback, error, sizeof error) == 0, error);
    --bytes[first];
    ++bytes[end - 1];
    check(hvc_openjpeg_decode(bytes, out.size, 1, NULL, &reference, error, sizeof error) == 0, error);
    check(fallback.width == 64 && fallback.height == reference.height, "PLT fallback size");
    for (unsigned y = 0; y < fallback.height; y++)
        check(!memcmp(fallback.pixels + y * fallback.width,
              reference.pixels + y * reference.width, fallback.width), "PLT fallback pixels");
    free(reference.pixels);

    /* Keep the same total but misreport the last two requested packets.
     * Their headers must still be checked after skipping earlier precincts. */
    check(end >= plt + 9 && bytes[end - 2] >= 128 && bytes[end - 3] < 127 &&
          bytes[end - 1] > 0, "PLT fixture lengths");
    ++bytes[end - 3];
    --bytes[end - 1];
    hvc_image rejected;
    check(hvc_openjpeg_decode_region(decoder, bytes, out.size, 0, NULL,
          region, &rejected, error, sizeof error) != 0 &&
          strstr(error, "Packet length disagrees with PLT"), "inconsistent PLT after a jump");
    hvc_decoder_destroy(decoder);
}

static void verify_empty_prefix_layers(const output *encoded) {
    uint8_t bytes[8192];
    memcpy(bytes, encoded->data, encoded->size);
    size_t sot = 2;
    while (sot + 4 <= encoded->size && !(bytes[sot] == 0xff && bytes[sot + 1] == 0x90)) {
        size_t length = (size_t)bytes[sot + 2] * 256 + bytes[sot + 3];
        check(length >= 2 && length <= encoded->size - sot - 2, "prefix-layer marker length");
        if (bytes[sot + 1] == 0x52) {
            bytes[sot + 5] = OPJ_RPCL;
            bytes[sot + 6] = 0;
            bytes[sot + 7] = 4;
        }
        sot += length + 2;
    }
    check(sot + 14 <= encoded->size, "prefix-layer tile header");
    size_t at = sot + 12, lengths[3] = {0}, packets = 0;
    while (at + 4 <= encoded->size && !(bytes[at] == 0xff && bytes[at + 1] == 0x93)) {
        size_t length = (size_t)bytes[at + 2] * 256 + bytes[at + 3];
        check(bytes[at + 1] == 0x58 && length >= 3 && length <= encoded->size - at - 2,
              "prefix-layer packet lengths");
        size_t value = 0;
        for (size_t i = at + 5; i < at + 2 + length; ++i) {
            value = value * 128 + (bytes[i] & 127);
            if (!(bytes[i] & 128)) {
                check(packets < 3, "prefix-layer packet count");
                lengths[packets++] = value;
                value = 0;
            }
        }
        at += length + 2;
    }
    check(packets == 3 && at + 2 <= encoded->size, "prefix-layer resolution packets");
    at += 2;
    size_t size = sot + 12;
    bytes[size++] = 0xff;
    bytes[size++] = 0x93;
    for (unsigned packet = 0; packet < 3; ++packet) {
        check(lengths[packet] <= encoded->size - at && size + 3 + lengths[packet] + 2 <= sizeof bytes,
              "prefix-layer packet size");
        memset(bytes + size, 0, 3);
        size += 3;
        memcpy(bytes + size, encoded->data + at, lengths[packet]);
        size += lengths[packet];
        at += lengths[packet];
    }
    check(at + 2 == encoded->size, "prefix-layer packet coverage");
    size_t tile_length = size - sot;
    for (unsigned i = 0; i < 4; ++i) bytes[sot + 6 + i] = (uint8_t)(tile_length >> (24 - 8 * i));
    bytes[size++] = 0xff;
    bytes[size++] = 0xd9;
    hvc_decoder *decoder = hvc_decoder_create(0);
    check(decoder != NULL, "prefix-layer decoder allocation");
    for (int reduce = 2; reduce >= 0; --reduce) {
        hvc_image reference, image;
        char error[256] = {0};
        check(hvc_openjpeg_decode(encoded->data, encoded->size, reduce, NULL, &reference,
                                 error, sizeof error) == 0, error);
        check(hvc_openjpeg_decode_context(decoder, bytes, size, reduce, NULL, &image,
                                         error, sizeof error) == 0, error);
        check(image.width == reference.width && image.height == reference.height &&
              memcmp(image.pixels, reference.pixels, (size_t)image.width * image.height) == 0,
              "empty initial layers changed resolution pixels");
        free(reference.pixels);
    }
    hvc_decoder_destroy(decoder);
}

static void verify(unsigned bits, int signed_samples) {
    uint8_t bytes[8192];
    output out = {bytes, 0, 0, sizeof bytes};
    opj_image_cmptparm_t component = {0};
    component.dx = component.dy = 1;
    component.w = component.h = 16;
    component.prec = bits;
    component.sgnd = (OPJ_UINT32)signed_samples;
    opj_image_t *input = opj_image_create(1, &component, OPJ_CLRSPC_GRAY);
    check(input != NULL, "image allocation");
    input->x1 = input->y1 = 16;
    unsigned max = (1u << bits) - 1;
    for (unsigned i = 0; i < 256; i++)
        input->comps[0].data[i] = (int)(i * max / 255) - (signed_samples ? (1 << (bits - 1)) : 0);

    encode(input, &out, 0);
    opj_image_destroy(input);
    if (bits == 8 && !signed_samples) verify_empty_prefix_layers(&out);

    hvc_image image;
    char error[256];
    check(hvc_openjpeg_decode(out.data, out.size, 0, NULL, &image, error, sizeof error) == 0,
          error);
    check(image.width == 16 && image.height == 16 && image.components == 1, "decoded dimensions");
    for (unsigned i = 0; i < 256; i++) {
        unsigned value = i * max / 255;
        unsigned expected = bits > 8 ? value >> (bits - 8) : value << (8 - bits);
        check(image.pixels[i] == expected, "sample scaling differs");
    }
    verify_reuse(&out, image.pixels, NULL, 1);
    free(image.pixels);

    hv_render render = {.channel_count = 1, .channel = {{0, 0}}};
    int result = hvc_openjpeg_decode(out.data, out.size, 0, &render, &image, error, sizeof error);
    if (signed_samples || bits > 8) {
        check(result == -1 && image.pixels == NULL && strstr(error, "palette indices") != NULL,
              "unsupported palette index representation accepted");
    } else {
        check(result == 0, error);
        for (unsigned i = 0; i < 256; i++)
            check(image.pixels[i] == i * max / 255, "palette index changed");
        verify_reuse(&out, image.pixels, &render, 1);
        free(image.pixels);
    }
}

/* Only the displayed plane needs unit sampling; an unused plane may differ. */
static void verify_unused_subsampling(void) {
    uint8_t bytes[8192];
    output out = {bytes, 0, 0, sizeof bytes};
    opj_image_cmptparm_t components[2] = {{0}};
    for (int c = 0; c < 2; c++) {
        components[c].dx = c ? 2 : 1;
        components[c].dy = 1;
        components[c].w = c ? 8 : 16;
        components[c].h = 16;
        components[c].prec = 8;
    }
    opj_image_t *input = opj_image_create(2, components, OPJ_CLRSPC_GRAY);
    check(input != NULL, "subsampled image allocation");
    input->x1 = input->y1 = 16;
    for (int c = 0; c < 2; c++)
        for (unsigned i = 0; i < components[c].w * components[c].h; i++)
            input->comps[c].data[i] = (i * 3 + c) % 256;
    encode(input, &out, 0);
    opj_image_destroy(input);
    hv_render render = {.channel_count = 1, .channel = {{0, -1}}};
    hvc_decoder *decoder = hvc_decoder_create(0);
    check(decoder != NULL, "subsampled decoder allocation");
    char error[256] = {0};
    for (int use_render = 0; use_render < 2; use_render++) {
        const hv_render *selected = use_render ? &render : NULL;
        for (int reduce = 0; reduce < 3; reduce++) {
            hvc_image full, part;
            check(hvc_openjpeg_decode(out.data, out.size, reduce, selected, &full, error, sizeof error) == 0, error);
            unsigned scale = 1u << reduce;
            const uint32_t regions[][4] = {{0, 0, 8, 8}, {4, 4, 12, 12}, {8, 8, 16, 16}};
            for (unsigned r = 0; r < sizeof regions / sizeof *regions; r++) {
                check(hvc_openjpeg_decode_region(decoder, out.data, out.size, reduce,
                    selected, regions[r], &part, error, sizeof error) == 0, error);
                check(part.width == 8 / scale && part.height == 8 / scale &&
                      part.x == regions[r][0] / scale && part.y == regions[r][1] / scale,
                      "unused subsampling crop geometry");
                for (unsigned y = 0; y < part.height; y++)
                    check(memcmp(part.pixels + y * part.width,
                        full.pixels + (part.y + y) * full.width + part.x, part.width) == 0,
                        "unused subsampling crop pixels");
            }
            free(full.pixels);
        }
    }
    render.channel[0].component = 1;
    hvc_image rejected;
    const uint32_t region[4] = {0, 0, 8, 8};
    check(hvc_openjpeg_decode_region(decoder, out.data, out.size, 0,
        &render, region, &rejected, error, sizeof error) == -1,
        "subsampled selected plane accepted");
    /* No render selection: the default output must obey the crop guard too. */
    input = opj_image_create(1, &components[1], OPJ_CLRSPC_GRAY);
    check(input != NULL, "default subsampled image allocation");
    input->x1 = input->y1 = 16;
    memset(input->comps[0].data, 0, 8 * 16 * sizeof *input->comps[0].data);
    out.at = out.size = 0;
    encode(input, &out, 0);
    opj_image_destroy(input);
    check(hvc_openjpeg_decode_region(decoder, out.data, out.size, 0,
        NULL, region, &rejected, error, sizeof error) == -1,
        "subsampled default plane accepted");
    hvc_decoder_destroy(decoder);
}

static void verify_channels(void) {
    uint8_t bytes[8192];
    output out = {bytes, 0, 0, sizeof bytes};
    opj_image_cmptparm_t components[3] = {{0}};
    for (int c = 0; c < 3; c++) {
        components[c].dx = components[c].dy = 1;
        components[c].w = components[c].h = 16;
        components[c].prec = 8;
    }
    opj_image_t *input = opj_image_create(3, components, OPJ_CLRSPC_SRGB);
    check(input != NULL, "color image allocation");
    input->x1 = input->y1 = 16;
    for (int c = 0; c < 3; c++)
        for (unsigned i = 0; i < 256; i++)
            input->comps[c].data[i] = (i + 37 * c) % 256;
    encode(input, &out, 0);
    opj_image_destroy(input);

    /* A main-header COC overrides COD for component 1 only. No pixel decode
     * of this header-only variant: its original packets still encode 3 levels. */
    uint8_t coc_bytes[sizeof bytes + 11];
    const uint8_t coc[] = {0xff, 0x53, 0, 9, 1, 0, 1, 4, 4, 0, 1};
    size_t sot = 0;
    while (sot + 1 < out.size && !(bytes[sot] == 0xff && bytes[sot + 1] == 0x90)) sot++;
    check(sot + 1 < out.size, "encoded SOT marker");
    memcpy(coc_bytes, bytes, sot);
    memcpy(coc_bytes + sot, coc, sizeof coc);
    memcpy(coc_bytes + sot + sizeof coc, bytes + sot, out.size - sot);
    output with_coc = {coc_bytes, 0, out.size + sizeof coc, sizeof coc_bytes};
    const OPJ_UINT32 resolutions[] = {3, 2, 3};
    verify_header(&with_coc, 3, resolutions, 1);

    hvc_image image;
    char error[256];
    hv_render render = {.channel_count = 3, .channel = {{2, -1}, {0, -1}, {1, -1}}};
    check(hvc_openjpeg_decode(out.data, out.size, 0, &render, &image, error, sizeof error) == 0, error);
    check(image.components == 3, "mapped RGB channel count");
    for (unsigned i = 0; i < 256; i++)
        for (int c = 0; c < 3; c++)
            check(image.pixels[i * 3 + c] == (i + 37 * render.channel[c].component) % 256,
                  "display channels do not follow their selected components");
    verify_reuse(&out, image.pixels, &render, 3);
    free(image.pixels);

    render.channel_count = 1;
    for (int column = -1; column <= 0; column++) {
        render.channel[0].palette_column = column;
        check(hvc_openjpeg_decode(out.data, out.size, 0, &render, &image, error, sizeof error) == 0, error);
        check(image.components == 1, "selected gray/index plane count");
        for (unsigned i = 0; i < 256; i++)
            check(image.pixels[i] == (i + 74) % 256, "wrong gray/index component");
        verify_reuse(&out, image.pixels, &render, 1);
        free(image.pixels);
    }
    render.channel[0].component = 3;
    check(hvc_openjpeg_decode(out.data, out.size, 0, &render, &image, error, sizeof error) == -1 &&
          image.pixels == NULL && strstr(error, "does not exist"), "missing selected component accepted");
}

static int cache_transfer(opj_t1_slot *slot, const opj_tcd_cblk_dec_t *block, OPJ_UINT32 style,
                          OPJ_INT32 *pixels, OPJ_BOOL store) {
    if (store) return opj_t1_cache_store(slot, block, 0, 0, style, pixels) != NULL;
    const void *packed = opj_t1_cache_find(slot, block, 0, 0, style);
    if (packed) opj_t1_unpack(block, packed, pixels);
    return packed != NULL;
}

static void verify_codeblock_cache(void) {
    opj_t1_cache *cache = opj_t1_cache_create();
    check(cache != NULL, "codeblock cache allocation");
    OPJ_BYTE bytes[] = {0x55, 0x66};
    opj_tcd_seg_data_chunk_t chunk = {bytes, sizeof bytes};
    opj_tcd_cblk_dec_t block = {0};
    block.x1 = block.y1 = 2;
    block.numbps = 1;
    block.Mb = 1;
    block.numchunks = 1;
    block.chunks = &chunk;
    opj_t1_slot *slot = opj_t1_cache_claim(cache, 0, OPJ_TRUE, &block, 0, 0);
    OPJ_INT32 pixels[] = {11, 22, 33, 44};
    check(cache_transfer(slot, &block, J2K_CCP_CBLKSTY_HT, pixels, OPJ_TRUE), "cache insert");
    block.Mb = 31;
    memset(pixels, 0, sizeof pixels);
    check(!cache_transfer(slot, &block, J2K_CCP_CBLKSTY_HT, pixels, OPJ_FALSE) && pixels[0] == 0,
          "cache hit bypassed HT bit-plane validation");
    block.Mb = 1;
    check(cache_transfer(slot, &block, J2K_CCP_CBLKSTY_HT, pixels, OPJ_FALSE) &&
          pixels[0] == 11 && pixels[3] == 44, "unchanged codeblock was not reused");
    for (unsigned bits = 6; bits <= 14; bits += 8) {
        block.numbps = bits;
        int limit = (1 << (bits + 1)) - 1;
        OPJ_INT32 expected[] = {-limit, -1, 0, limit};
        check(cache_transfer(slot, &block, 0, expected, OPJ_TRUE), "cache replace");
        check(cache_transfer(slot, &block, 0, pixels, OPJ_FALSE) &&
              !memcmp(expected, pixels, sizeof pixels), "packed coefficient range");
        bytes[0] ^= 1;
        check(!cache_transfer(slot, &block, 0, pixels, OPJ_FALSE),
              "changed bytes reused a cached block");
    }
    opj_t1_cache_begin(cache);
    slot = opj_t1_cache_claim(cache, 0, OPJ_FALSE, &block, 0, 0);
    check(slot && opj_t1_cache_claim(cache, 1, OPJ_FALSE, &block, 0, 0) != slot,
          "concurrent crop jobs share a slot");
    opj_t1_cache_begin(cache);
    check(opj_t1_cache_claim(cache, 1, OPJ_FALSE, &block, 0, 0) == slot,
          "overlapping crop lost its slot");
    opj_t1_cache_destroy(cache);
}

/* Wide images and odd origins must have the same geometry and pixels in
 * whole-frame and region decodes, across reductions and worker counts. */
static void verify_wide_rows(void) {
    enum { width = 33000, height = 20 };
    output out = {malloc(1 << 20), 0, 0, 1 << 20};
    check(out.data != NULL, "wide output allocation");
    for (unsigned x0 = 0; x0 <= 2; x0++) {
        opj_image_cmptparm_t component = {0};
        component.dx = component.dy = 1;
        component.x0 = x0;
        component.w = width + x0;
        component.h = height;
        component.prec = 8;
        opj_image_t *input = opj_image_create(1, &component, OPJ_CLRSPC_GRAY);
        check(input != NULL, "wide image allocation");
        input->x0 = x0;
        input->x1 = x0 + component.w;
        input->y1 = height;
        uint32_t seed = 1;
        for (unsigned i = 0; i < component.w * height; i++) {
            seed = seed * 1103515245u + 12345u;
            input->comps[0].data[i] = (int)((i % component.w) / 64 + (seed >> 26)) & 255;
        }
        out.at = out.size = 0;
        encode(input, &out, 1);
        opj_image_destroy(input);

        /* Whole rows, so that both row ends are compared. */
        const uint32_t region[4] = {0, 4, component.w, height - 4};
        for (size_t worker_case = 0; worker_case < sizeof worker_counts / sizeof *worker_counts; worker_case++) {
            int threads = worker_counts[worker_case];
            if (threads && !opj_has_thread_support()) continue;
            /* Context outputs are borrowed, so each decode gets its own. */
            hvc_decoder *whole = hvc_decoder_create(threads), *decoder = hvc_decoder_create(threads);
            check(whole != NULL && decoder != NULL, "wide decoder allocation");
            char error[256] = {0};
            for (int reduce = 0; reduce <= 2; reduce++) {
                hvc_image full, part;
                check(hvc_openjpeg_decode_context(whole, out.data, out.size, reduce, NULL, &full,
                    error, sizeof error) == 0, error);
                check(hvc_openjpeg_decode_region(decoder, out.data, out.size, reduce, NULL,
                    region, &part, error, sizeof error) == 0, error);
                check(part.x + part.width <= full.width && part.y + part.height <= full.height,
                    "wide region geometry");
                for (unsigned y = 0; y < part.height; y++)
                    if (memcmp(part.pixels + y * part.width,
                        full.pixels + (part.y + y) * full.width + part.x, part.width) != 0) {
                        fprintf(stderr, "wide rows differ: workers=%d reduce=%d width=%u row=%u\n",
                                threads, reduce, full.width, y);
                        exit(1);
                    }
            }
            hvc_decoder_destroy(whole);
            hvc_decoder_destroy(decoder);
        }
    }
    free(out.data);
}

static uint8_t *read_fixture(const char *path, long *size) {
    FILE *file = fopen(path, "rb");
    check(file != NULL && !fseek(file, 0, SEEK_END), path);
    *size = ftell(file);
    check(*size > 0 && !fseek(file, 0, SEEK_SET), path);
    uint8_t *bytes = malloc((size_t)*size);
    check(bytes && fread(bytes, 1, (size_t)*size, file) == (size_t)*size, path);
    fclose(file);
    return bytes;
}

/* Optional raw codestreams let the same sanitizer binary exercise HTJ2K,
 * which the built-in encoder cannot generate. */
static void verify_fixture_crops(const char *path) {
    long size;
    uint8_t *bytes = read_fixture(path, &size);
    hvc_decoder *decoder = hvc_decoder_create(opj_has_thread_support() ? 3 : 0);
    check(decoder != NULL, "fixture decoder");
    char error[256] = {0};
    for (int reduce = 0; reduce < 3; reduce++) {
        hvc_image whole, crop;
        check(!hvc_openjpeg_decode(bytes, (size_t)size, reduce, NULL, &whole, error, sizeof error), error);
        const uint32_t w = whole.full_width, h = whole.full_height;
        for (unsigned top = 0; top <= 1 && top < whole.height; ++top) {
            const uint32_t region[] = {w / 5, top, w - w / 5, h};
            check(!hvc_openjpeg_decode_region(decoder, bytes, (size_t)size, reduce, NULL,
                  region, &crop, error, sizeof error), error);
            check(crop.components == whole.components && crop.x + crop.width <= whole.width &&
                  crop.y + crop.height <= whole.height, "fixture crop geometry");
            size_t row = (size_t)crop.width * crop.components;
            for (unsigned y = 0; y < crop.height; y++)
                check(!memcmp(crop.pixels + y * row, whole.pixels +
                      ((size_t)(y + crop.y) * whole.width + crop.x) * crop.components, row), path);
        }
        free(whole.pixels);
        if (reduce + 1 == whole.resolutions) break;
    }
    hvc_decoder_destroy(decoder);
    free(bytes);
}

/* A real 4096x4096 9/7 frame, where the Tier-1 cache budget, the strip count
 * of the vertical pass and the worker count matter: every worker count and
 * every repeat, with cache hits, must give the pixels of a fresh decode. */
static void verify_large_frame(void) {
    long size;
    uint8_t *bytes = read_fixture(AIA, &size);
    /* The codestream box of the JP2 file. */
    long at = 0;
    while (at + 8 <= size && memcmp(bytes + at + 4, "jp2c", 4) != 0)
        at += (long)((uint32_t)bytes[at] << 24 | bytes[at + 1] << 16 | bytes[at + 2] << 8 | bytes[at + 3]);
    check(at + 8 <= size, "codestream box");
    const uint8_t *codestream = bytes + at + 8;
    size_t length = (size_t)(size - at - 8);

    char error[256] = {0};
    hvc_image reference[2];
    for (int reduce = 0; reduce <= 1; reduce++)
        check(hvc_openjpeg_decode(codestream, length, reduce, NULL, &reference[reduce],
            error, sizeof error) == 0, error);
    for (size_t worker_case = 0; worker_case < sizeof worker_counts / sizeof *worker_counts; worker_case++) {
        int threads = worker_counts[worker_case];
        if (threads && !opj_has_thread_support()) continue;
        hvc_decoder *decoder = hvc_decoder_create(threads);
        check(decoder != NULL, "large decoder allocation");
        static const int reduces[] = {1, 0, 0, 1};
        for (int i = 0; i < 4; i++) {
            const hvc_image *expected = &reference[reduces[i]];
            hvc_image image;
            check(hvc_openjpeg_decode_context(decoder, codestream, length, reduces[i], NULL, &image,
                error, sizeof error) == 0, error);
            check(image.width == expected->width && image.height == expected->height &&
                memcmp(image.pixels, expected->pixels, (size_t)image.width * image.height) == 0,
                "large frame differs between worker counts or with cached blocks");
        }
        check(hvc_decoder_codeblock_stat(decoder, 1) > 0, "large frame reused no blocks");
        check(hvc_decoder_codeblock_stat(decoder, 0) <= OPJ_T1_CACHE_BUDGET,
              "large frame exceeded codeblock budget");
        size_t hits = hvc_decoder_codeblock_stat(decoder, 1);
        size_t retained = hvc_decoder_retained(decoder);
        check(hvc_decoder_swap_codeblocks(decoder) &&
              hvc_decoder_codeblock_stat(decoder, 1) == 0 &&
              hvc_decoder_retained(decoder) > retained, "second block cache");
        check(hvc_decoder_swap_codeblocks(decoder) &&
              hvc_decoder_codeblock_stat(decoder, 1) == hits, "restored block cache");
        hvc_decoder_destroy(decoder);
    }
    free(reference[0].pixels);
    free(reference[1].pixels);
    free(bytes);
}

/* One lossless code-block per image. Exercise every combination of
 * partial 8-column groups and 4-row stripes, including complete groups. */
static void verify_group_edges(void) {
    static const int modes[] = {0, J2K_CCP_CBLKSTY_VSC, J2K_CCP_CBLKSTY_LAZY,
                                J2K_CCP_CBLKSTY_VSC | J2K_CCP_CBLKSTY_LAZY};
    uint8_t bytes[8192], expected[40 * 36];
    for (unsigned w = 33; w <= 40; ++w) {
        for (unsigned h = 33; h <= 36; ++h) {
            opj_image_cmptparm_t parm = {0};
            parm.dx = parm.dy = 1;
            parm.w = w;
            parm.h = h;
            parm.prec = 8;
            for (size_t m = 0; m < sizeof modes / sizeof modes[0]; ++m) {
                opj_image_t *input = opj_image_create(1, &parm, OPJ_CLRSPC_GRAY);
                check(input != NULL, "group edge allocation");
                input->x1 = w;
                input->y1 = h;
                for (unsigned i = 0; i < w * h; ++i) {
                    expected[i] = i % w < 16 && i % 53 ? 128 : (uint8_t)(i * 73u);
                    input->comps[0].data[i] = expected[i];
                }
                opj_cparameters_t parameters;
                opj_set_default_encoder_parameters(&parameters);
                parameters.numresolution = 1;
                parameters.tcp_numlayers = 1;
                parameters.cp_disto_alloc = 1;
                parameters.mode = modes[m];
                output out = {bytes, 0, 0, sizeof bytes};
                encode_samples(input, &out, &parameters);
                opj_image_destroy(input);
                char error[256] = {0};
                hvc_image got;
                check(hvc_openjpeg_decode(out.data, out.size, 0, NULL, &got,
                    error, sizeof error) == 0, error);
                check(got.width == w && got.height == h && got.components == 1 &&
                      memcmp(got.pixels, expected, w * h) == 0, "lossless group edge");
                free(got.pixels);
            }
        }
    }
}

static void verify_tag_tree_growth(void) {
    opj_event_mgr_t manager = {0};
    opj_tgt_tree_t *encoder = opj_tgt_create(1, 1, &manager);
    opj_tgt_tree_t *decoder = opj_tgt_create(1, 1, &manager);
    static const unsigned shapes[][2] = {{1, 1}, {17, 19}, {2, 2}, {33, 35}, {3, 1}, {33, 35}};
    check(encoder && decoder, "tag-tree allocation");
    for (size_t shape = 0; shape < sizeof shapes / sizeof shapes[0]; ++shape) {
        unsigned count = shapes[shape][0] * shapes[shape][1];
        encoder = opj_tgt_init(encoder, shapes[shape][0], shapes[shape][1], &manager);
        decoder = opj_tgt_init(decoder, shapes[shape][0], shapes[shape][1], &manager);
        check(encoder && decoder, "tag-tree resize");
        unsigned char buffer[65536];
        opj_bio_t *writer = opj_bio_create(), *reader = opj_bio_create();
        check(writer && reader, "tag-tree bitstream allocation");
        for (unsigned leaf = 0; leaf < count; ++leaf)
            opj_tgt_setvalue(encoder, leaf, (OPJ_INT32)(leaf % 7));
        opj_bio_init_enc(writer, buffer, sizeof buffer);
        for (int threshold = 1; threshold <= 8; ++threshold)
            for (unsigned leaf = 0; leaf < count; ++leaf)
                opj_tgt_encode(writer, encoder, leaf, threshold);
        check(opj_bio_flush(writer), "tag-tree bitstream flush");
        opj_bio_init_dec(reader, buffer, opj_bio_numbytes(writer));
        for (int threshold = 1; threshold <= 8; ++threshold)
            for (unsigned leaf = 0; leaf < count; ++leaf)
                check(opj_tgt_decode(reader, decoder, leaf, threshold) == (leaf % 7 < (unsigned)threshold),
                      "tag-tree values changed after growth or shrink");
        opj_bio_destroy(reader);
        opj_bio_destroy(writer);
    }
    opj_tgt_destroy(encoder);
    opj_tgt_destroy(decoder);
}

/* Use a caller-owned buffer with nonaligned edges and guard bytes. */
static void verify_strip_target(hvc_decoder *decoder, const output *encoded,
                                const hvc_image *ref, unsigned w, unsigned h, unsigned reduce) {
    const uint32_t region[4] = {w / 5 + 1, 0, w - w / 6, h};
    const unsigned mask = (1u << reduce) - 1u;
    const unsigned x0 = (region[0] + mask) >> reduce;
    const unsigned width = ((region[2] + mask) >> reduce) - x0;
    const size_t size = (size_t)width * ref->height;
    uint8_t *target = malloc(size + 2);
    check(target && size, "strip target allocation");
    target[0] = 23;
    target[size + 1] = 67;
    hvc_image crop;
    char error[256] = {0};
    hvc_decoder_output(decoder, target + 1, size, 0);
    check(hvc_openjpeg_decode_region(decoder, encoded->data, encoded->size, (int)reduce,
          NULL, region, &crop, error, sizeof error) == 0, error);
    check(crop.pixels == target + 1 && crop.x == x0 && crop.y == 0 &&
          crop.width == width && crop.height == ref->height, "strip target geometry");
    check(target[0] == 23 && target[size + 1] == 67, "strip target overrun");
    for (unsigned y = 0; y < crop.height; y++)
        check(!memcmp(crop.pixels + (size_t)y * width,
              ref->pixels + (size_t)y * ref->width + x0, width), "strip target samples");
    free(target);
}

/* Odd/even 9/7 shapes (both grayscale fused gray8 and 3-component RGB/RGBA
 * with MCT), multi-job DWT/MCT thresholds, 12/16-bit signed & unsigned gray8,
 * and sparse/empty codeblocks must match across reductions, boundary-touching
 * regions, RGBA packing, and worker counts. */
static void verify_irreversible_shapes(void) {
    static const unsigned shapes[][2] = {{13, 15}, {37, 29}, {71, 67}, {133, 48}};
    output out = {malloc(2u << 20), 0, 0, 2u << 20};
    check(out.data != NULL, "irreversible test output allocation");
    for (size_t si = 0; si < sizeof shapes / sizeof shapes[0]; ++si) {
        const unsigned w = shapes[si][0], h = shapes[si][1];
        for (unsigned comps = 1; comps <= 3; comps += 2) {
            opj_image_cmptparm_t parms[3];
            memset(parms, 0, sizeof parms);
            for (unsigned c = 0; c < comps; ++c) {
                parms[c].dx = parms[c].dy = 1;
                parms[c].w = w;
                parms[c].h = h;
                parms[c].prec = 8;
            }
            opj_image_t *input = opj_image_create(comps, parms,
                comps == 1 ? OPJ_CLRSPC_GRAY : OPJ_CLRSPC_SRGB);
            check(input != NULL, "irreversible image allocation");
            input->x1 = w;
            input->y1 = h;
            uint32_t seed = (uint32_t)(si * 97u + comps * 13u + 1u);
            for (unsigned c = 0; c < comps; ++c) {
                for (unsigned i = 0; i < w * h; ++i) {
                    seed = seed * 1103515245u + 12345u;
                    input->comps[c].data[i] = (int)((seed >> 16) & 255u);
                }
            }
            out.at = out.size = 0;
            encode_mct(input, &out, 1, comps == 3);
            opj_image_destroy(input);

            const uint32_t regions[][4] = {
                {3, 2, w - 2, h - 3},
                {0, 0, w - 1, h - 1},
                {1, 1, w, h},
                {0, 0, w - 3, h},
                {w / 4, 0, w - w / 4, h},
                {w / 3, 0, w, h},
            };
            char error[256] = {0};
            for (int reduce = 0; reduce <= 2; ++reduce) {
                hvc_image ref;
                check(hvc_openjpeg_decode(out.data, out.size, reduce, NULL, &ref,
                    error, sizeof error) == 0, error);
                for (size_t wi = 0; wi < sizeof worker_counts / sizeof *worker_counts; ++wi) {
                    int threads = worker_counts[wi];
                    if (threads && !opj_has_thread_support()) continue;
                    hvc_decoder *dec = hvc_decoder_create(threads);
                    check(dec != NULL, "irreversible decoder allocation");
                    if (comps == 1) verify_strip_target(dec, &out, &ref, w, h, (unsigned)reduce);
                    hvc_image got, part;
                    check(hvc_openjpeg_decode_context(dec, out.data, out.size, reduce,
                        NULL, &got, error, sizeof error) == 0, error);
                    check(got.width == ref.width && got.height == ref.height &&
                        got.components == (int)comps &&
                        memcmp(got.pixels, ref.pixels,
                               (size_t)got.width * got.height * comps) == 0,
                        "irreversible whole-frame pixels differ");
                    if (comps == 3) {
                        size_t rgba_size = (size_t)ref.width * ref.height * 4u;
                        uint8_t *rgba = malloc(rgba_size);
                        check(rgba != NULL, "rgba buffer allocation");
                        hvc_decoder_output(dec, rgba, rgba_size, 1);
                        check(hvc_openjpeg_decode_context(dec, out.data, out.size, reduce,
                            NULL, &got, error, sizeof error) == 0, error);
                        for (size_t p = 0; p < (size_t)ref.width * ref.height; ++p) {
                            check(rgba[p * 4 + 0] == ref.pixels[p * 3 + 0] &&
                                  rgba[p * 4 + 1] == ref.pixels[p * 3 + 1] &&
                                  rgba[p * 4 + 2] == ref.pixels[p * 3 + 2] &&
                                  rgba[p * 4 + 3] == 255u,
                                  "irreversible RGBA pixels differ from RGB");
                        }
                        free(rgba);
                        hvc_decoder_output(dec, NULL, 0, 0);
                    }
                    for (size_t ri = 0; ri < sizeof regions / sizeof *regions; ++ri) {
                        check(hvc_openjpeg_decode_region(dec, out.data, out.size, reduce,
                            NULL, regions[ri], &part, error, sizeof error) == 0, error);
                        for (unsigned y = 0; y < part.height; ++y) {
                            check(memcmp(part.pixels + (size_t)y * part.width * comps,
                                         ref.pixels + ((size_t)(part.y + y) * ref.width + part.x) * comps,
                                         (size_t)part.width * comps) == 0,
                                  "irreversible region pixels differ from whole frame");
                        }
                    }
                    hvc_decoder_destroy(dec);
                }
                free(ref.pixels);
            }
        }
    }

    /* Odd-stride RGB with MCT enabled above the 131,072-sample MCT band-split
     * threshold (513x257 = 131,841 samples): exercises unaligned row/band
     * starts on both reversible 5/3 and irreversible 9/7, at r=0 and r=1. */
    for (int irrev = 0; irrev <= 1; ++irrev) {
        const unsigned w = 513, h = 257;
        opj_image_cmptparm_t parms[3];
        memset(parms, 0, sizeof parms);
        for (unsigned c = 0; c < 3; ++c) {
            parms[c].dx = parms[c].dy = 1;
            parms[c].w = w;
            parms[c].h = h;
            parms[c].prec = 8;
        }
        opj_image_t *input = opj_image_create(3, parms, OPJ_CLRSPC_SRGB);
        check(input != NULL, "odd-stride MCT image allocation");
        input->x1 = w;
        input->y1 = h;
        uint32_t seed = (uint32_t)(irrev * 53u + 7u);
        for (unsigned c = 0; c < 3; ++c) {
            for (unsigned i = 0; i < w * h; ++i) {
                seed = seed * 1103515245u + 12345u;
                input->comps[c].data[i] = (int)((seed >> 16) & 255u);
            }
        }
        out.at = out.size = 0;
        encode_mct(input, &out, irrev, 1);
        opj_image_destroy(input);

        char error[256] = {0};
        for (int reduce = 0; reduce <= 1; ++reduce) {
            hvc_image ref;
            check(hvc_openjpeg_decode(out.data, out.size, reduce, NULL, &ref,
                error, sizeof error) == 0, error);
            for (size_t wi = 0; wi < sizeof worker_counts / sizeof *worker_counts; ++wi) {
                int threads = worker_counts[wi];
                if (threads && !opj_has_thread_support()) continue;
                hvc_decoder *dec = hvc_decoder_create(threads);
                check(dec != NULL, "odd-stride MCT decoder allocation");
                hvc_image got;
                check(hvc_openjpeg_decode_context(dec, out.data, out.size, reduce,
                    NULL, &got, error, sizeof error) == 0, error);
                check(got.width == ref.width && got.height == ref.height &&
                    got.components == 3 &&
                    memcmp(got.pixels, ref.pixels,
                           (size_t)got.width * got.height * 3u) == 0,
                    "odd-stride MCT pixels differ across worker counts");
                hvc_decoder_destroy(dec);
            }
            free(ref.pixels);
        }
    }

    /* Multi-job fused 2D gray8 (both reversible 5/3 and irreversible 9/7):
     * odd/even heights above the 512x512 DWT threshold (513x513, 513x514),
     * wide-short shape (10500x26 -> dn=13, exercises max_jobs clamp, odd p0,
     * and band tails regardless of CPU count), 24x24 (16-SIMD + 8-scalar tail
     * split), small SIMD/tail boundaries (2x2..18x18 for 5/3), 12/16-bit signed
     * & unsigned fused gray8, and flat/sparse empty codeblocks in whole-tile
     * and region decode. */
    {
        enum { RANDOM_SAMPLES, ONE_POINT, MIXED_DENSITY, HORIZONTAL_BANDS };
        static const struct { unsigned w, h, prec, sgnd, pattern; int rev_only; } gcases[] = {
            {513, 513, 8, 0, RANDOM_SAMPLES, 0},
            {513, 514, 8, 0, RANDOM_SAMPLES, 0},
            /* The coarser 9/7 pass starts at 64x64. Exercise both sides,
             * odd ring tails and unequal worker bands across a short strip. */
            {126, 129, 8, 0, RANDOM_SAMPLES, 0},
            {127, 127, 8, 0, RANDOM_SAMPLES, 0},
            {131, 135, 16, 1, RANDOM_SAMPLES, 0},
            {1029, 515, 8, 0, RANDOM_SAMPLES, 0},
            {2051, 131, 8, 0, RANDOM_SAMPLES, 0},
            {10500, 26, 8, 0, RANDOM_SAMPLES, 0},
            {24, 24, 8, 0, RANDOM_SAMPLES, 0},
            {69, 65, 12, 0, RANDOM_SAMPLES, 0},
            {69, 65, 12, 1, RANDOM_SAMPLES, 0},
            {69, 65, 16, 0, RANDOM_SAMPLES, 0},
            {69, 65, 16, 1, RANDOM_SAMPLES, 0},
            {129, 129, 8, 0, ONE_POINT, 0},
            {2, 2, 8, 0, RANDOM_SAMPLES, 1},
            {3, 3, 8, 0, RANDOM_SAMPLES, 1},
            {9, 9, 8, 0, RANDOM_SAMPLES, 1},
            {10, 10, 8, 0, RANDOM_SAMPLES, 1},
            {17, 17, 8, 0, RANDOM_SAMPLES, 1},
            {18, 18, 8, 0, RANDOM_SAMPLES, 1},
            {65, 65, 8, 0, RANDOM_SAMPLES, 1},
            /* Lossless MQ refinement with partial groups in both axes.
             * The finest subbands end in widths/heights 66, 67, 69 and 70. */
            {133, 139, 8, 0, RANDOM_SAMPLES, 1},
            {139, 133, 8, 0, RANDOM_SAMPLES, 1},
            /* Sparse and dense 64x64 detail blocks plus partial stripes. */
            {391, 263, 8, 0, MIXED_DENSITY, 1},
            /* Full 64x64 detail blocks with empty stripes between bands. */
            {128, 128, 8, 0, HORIZONTAL_BANDS, 1},
        };
        for (int irrev = 0; irrev <= 1; ++irrev) {
            for (size_t gi = 0; gi < sizeof gcases / sizeof gcases[0]; ++gi) {
                if (irrev && gcases[gi].rev_only) continue;
                const unsigned w = gcases[gi].w, h = gcases[gi].h;
                const unsigned prec = gcases[gi].prec, sgnd = gcases[gi].sgnd;
                opj_image_cmptparm_t parm;
                memset(&parm, 0, sizeof parm);
                parm.dx = parm.dy = 1;
                parm.w = w;
                parm.h = h;
                parm.prec = prec;
                parm.sgnd = sgnd;
                opj_image_t *input = opj_image_create(1, &parm, OPJ_CLRSPC_GRAY);
                check(input != NULL, "gray8 edge case allocation");
                input->x1 = w;
                input->y1 = h;
                uint32_t seed = (uint32_t)(gi * 131u + 17u + (unsigned)irrev * 7u);
                const int lo = sgnd ? -(1 << (prec - 1u)) : 0;
                const unsigned mask = (1u << prec) - 1u;
                for (unsigned i = 0; i < w * h; ++i) {
                    if (gcases[gi].pattern == ONE_POINT) {
                        input->comps[0].data[i] = (i == 0) ? 200 : 0;
                    } else if (gcases[gi].pattern == HORIZONTAL_BANDS) {
                        unsigned y = i / w;
                        input->comps[0].data[i] = (y == 0 || y == 7 || y == 8 || y == 127)
                            ? (int)((i * 73u + y) & 255u) : 128;
                    } else if (gcases[gi].pattern == MIXED_DENSITY && i % w < 192) {
                        input->comps[0].data[i] = i % 251 == 0 ? 255 : i % 197 == 0 ? 0 : 128;
                    } else {
                        seed = seed * 1103515245u + 12345u;
                        input->comps[0].data[i] = lo + (int)((seed >> 8) & mask);
                    }
                }
                uint8_t *expected_rev = NULL;
                if (!irrev) {
                    expected_rev = malloc((size_t)w * h);
                    check(expected_rev != NULL, "reversible expected buffer");
                    for (unsigned i = 0; i < w * h; ++i) {
                        expected_rev[i] = (uint8_t)((unsigned)(input->comps[0].data[i] - lo) >> (prec - 8u));
                    }
                }
                out.at = out.size = 0;
                encode_mct(input, &out, irrev, 0);
                opj_image_destroy(input);

                const uint32_t full_edge[4] = {w > 1 ? 1u : 0u, h > 1 ? 1u : 0u, w, h};
                char error[256] = {0};
                hvc_image ref;
                check(hvc_openjpeg_decode(out.data, out.size, 0, NULL, &ref,
                    error, sizeof error) == 0, error);
                if (expected_rev) {
                    check(ref.width == w && ref.height == h && ref.components == 1 &&
                        memcmp(ref.pixels, expected_rev, (size_t)w * h) == 0,
                        "reversible 5/3 fused gray8 does not match lossless source");
                }
                for (size_t wi = 0; wi < sizeof worker_counts / sizeof *worker_counts; ++wi) {
                    int threads = worker_counts[wi];
                    if (threads && !opj_has_thread_support()) continue;
                    hvc_decoder *dec = hvc_decoder_create(threads);
                    check(dec != NULL, "gray8 edge decoder allocation");
                    if (irrev) verify_strip_target(dec, &out, &ref, w, h, 0);
                    hvc_image got, part;
                    check(hvc_openjpeg_decode_context(dec, out.data, out.size, 0,
                        NULL, &got, error, sizeof error) == 0, error);
                    check(got.width == ref.width && got.height == ref.height &&
                        got.components == 1 &&
                        memcmp(got.pixels, ref.pixels, (size_t)w * h) == 0,
                        "gray8 edge whole-frame pixels differ");
                    check(hvc_openjpeg_decode_region(dec, out.data, out.size, 0,
                        NULL, full_edge, &part, error, sizeof error) == 0, error);
                    for (unsigned y = 0; y < part.height; ++y) {
                        check(memcmp(part.pixels + (size_t)y * part.width,
                                     ref.pixels + (size_t)(part.y + y) * ref.width + part.x,
                                     part.width) == 0,
                              "gray8 edge region pixels differ from fused gray8");
                    }
                    hvc_decoder_destroy(dec);
                }
                free(expected_rev);
                free(ref.pixels);
            }
        }
    }

    /* Direct 30-bit signed 5/3 DWT test: exercises top and bottom symmetric
     * edges on both narrow (8-col) and wide (64-col) SIMD vertical strips with
     * |d| == 2^30 - 1 (1073741823), which wraps if computed as (2*d + 2) >> 2. */
    {
        static const struct { unsigned w, h; } dwt30[] = {
            {64, 2}, {64, 3}, {8, 2}, {8, 3}
        };
        for (size_t di = 0; di < sizeof dwt30 / sizeof dwt30[0]; ++di) {
            const unsigned w = dwt30[di].w, h = dwt30[di].h;
            const unsigned sn_v = (h + 1u) / 2u;
            OPJ_INT32 data[64 * 3];
            opj_tcd_resolution_t res[2];
            opj_tcd_tilecomp_t tilec;
            opj_tcd_tile_t tile;
            opj_tcd_image_t tcd_image;
            opj_tcp_t tcp;
            opj_tccp_t tccp;
            opj_image_comp_t img_comp;
            opj_image_t img;
            opj_tcd_t tcd;

            memset(data, 0, sizeof data);
            memset(res, 0, sizeof res);
            memset(&tilec, 0, sizeof tilec);
            memset(&tile, 0, sizeof tile);
            memset(&tcd_image, 0, sizeof tcd_image);
            memset(&tcp, 0, sizeof tcp);
            memset(&tccp, 0, sizeof tccp);
            memset(&img_comp, 0, sizeof img_comp);
            memset(&img, 0, sizeof img);
            memset(&tcd, 0, sizeof tcd);

            /* Subband LL/HL = 0, LH (row sn_v, even cols) = 1073741823 -> after
             * horizontal 5/3, odd vertical row is all 1073741823. */
            for (unsigned x = 0; x < w / 2u; ++x) {
                data[sn_v * w + x] = 1073741823;
            }
            res[0].x1 = (OPJ_INT32)(w / 2u);
            res[0].y1 = (OPJ_INT32)sn_v;
            res[1].x1 = (OPJ_INT32)w;
            res[1].y1 = (OPJ_INT32)h;
            tilec.resolutions = res;
            tilec.numresolutions = 2;
            tilec.minimum_num_resolutions = 2;
            tilec.data = data;
            tilec.data_size = sizeof data;
            tile.comps = &tilec;
            tile.numcomps = 1;
            tcd_image.tiles = &tile;
            tccp.qmfbid = 1;
            tcp.tccps = &tccp;
            img_comp.prec = 30;
            img_comp.sgnd = 1;
            img.comps = &img_comp;
            img.numcomps = 1;
            tcd.tcd_image = &tcd_image;
            tcd.tcp = &tcp;
            tcd.image = &img;
            tcd.whole_tile_decoding = OPJ_TRUE;
            tcd.thread_pool = opj_thread_pool_create(0);
            check(tcd.thread_pool != NULL, "30-bit 5/3 thread pool");
            check(opj_dwt_decode(&tcd, &tilec, 2U), "30-bit 5/3 opj_dwt_decode");
            opj_thread_pool_destroy(tcd.thread_pool);
            for (unsigned x = 0; x < w; ++x) {
                check(data[x] == -536870912 && data[w + x] == 536870911 &&
                      (h < 3u || data[2u * w + x] == -536870912),
                      "30-bit signed 5/3 symmetric edge sample corrupted");
            }
        }
    }
    free(out.data);
}

/* The last 9/7 pass takes whole rows of a multiple of 16 samples in chunks and
 * skips empty code-blocks. Windows take the general path and must agree. */
static void verify_irreversible_chunks(void) {
    static const unsigned widths[] = {144, 160, 256, 272, 400};
    const unsigned h = 86;
    output out = {malloc(1u << 20), 0, 0, 1u << 20};
    check(out.data != NULL, "chunk test output allocation");
    for (size_t wi = 0; wi < sizeof widths / sizeof *widths; ++wi) {
        const unsigned w = widths[wi];
        for (unsigned block = 16; block <= 64; block *= 2) {
            opj_image_cmptparm_t parm = {0};
            parm.dx = parm.dy = 1;
            parm.w = w;
            parm.h = h;
            parm.prec = 8;
            opj_image_t *input = opj_image_create(1, &parm, OPJ_CLRSPC_GRAY);
            check(input != NULL, "chunk test image allocation");
            input->x1 = w;
            input->y1 = h;
            uint32_t seed = w + block;
            for (unsigned i = 0; i < w * h; ++i) {
                const unsigned x = i % w, y = i / w;
                seed = seed * 1103515245u + 12345u;
                /* Noise, vertical and horizontal stripes, and flat parts. */
                input->comps[0].data[i] = (x / 48 + y / 40) % 4 == 0 ? (int)(seed >> 16 & 255) :
                    (x / 48 + y / 40) % 4 == 1 ? (int)(x & 1) * 255 :
                    (x / 48 + y / 40) % 4 == 2 ? (int)(y & 1) * 255 : 128;
            }
            opj_cparameters_t parameters;
            opj_set_default_encoder_parameters(&parameters);
            parameters.numresolution = 3;
            parameters.tcp_numlayers = 1;
            parameters.cp_disto_alloc = 1;
            parameters.irreversible = 1;
            parameters.cblockw_init = parameters.cblockh_init = (int)block;
            out.at = out.size = 0;
            encode_samples(input, &out, &parameters);
            opj_image_destroy(input);
            for (size_t t = 0; t < sizeof worker_counts / sizeof *worker_counts; ++t) {
                if (worker_counts[t] && !opj_has_thread_support()) continue;
                const uint32_t regions[][4] = {{0, 0, w - 16, h}, {16, 0, w, h}};
                char error[256] = {0};
                hvc_decoder *decoder = hvc_decoder_create(worker_counts[t]);
                check(decoder != NULL, "chunk test decoder allocation");
                for (size_t ri = 0; ri < sizeof regions / sizeof *regions; ++ri) {
                    hvc_image whole, part;
                    check(hvc_openjpeg_decode_region(decoder, out.data, out.size, 0, NULL,
                        regions[ri], &part, error, sizeof error) == 0, error);
                    const size_t size = (size_t)part.width * part.height;
                    uint8_t *expected = malloc(size);
                    check(expected && part.width == w - 16 && part.height == h, "chunk test window");
                    memcpy(expected, part.pixels, size);
                    check(hvc_openjpeg_decode_context(decoder, out.data, out.size, 0, NULL,
                        &whole, error, sizeof error) == 0, error);
                    for (unsigned y = 0; y < h; ++y) {
                        check(!memcmp(whole.pixels + (size_t)y * w + regions[ri][0],
                                      expected + (size_t)y * (w - 16), w - 16),
                              "chunked rows differ from a window");
                    }
                    free(expected);
                }
                hvc_decoder_destroy(decoder);
            }
        }
    }
    free(out.data);
}

int main(int argc, char **argv) {
    for (int i = 1; i < argc; ++i) verify_fixture_crops(argv[i]);
    verify_tag_tree_growth();
    verify_group_edges();
    verify_tiny_levels();
    verify_plt_window();
    verify_irreversible_boundary();
    verify_gray_windows();
    check(!hvc_decoder_create(9), "worker limit");
    verify_codeblock_cache();
    verify(1, 0);
    verify(4, 0);
    verify(8, 0);
    verify(10, 0);
    verify(8, 1);
    verify_channels();
    verify_unused_subsampling();
    verify_wide_rows();
    verify_irreversible_shapes();
    verify_irreversible_chunks();
#ifdef OPJ_SIMD_128
    verify_centered_gray8();
#endif
    verify_large_frame();
    return 0;
}
