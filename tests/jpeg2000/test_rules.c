/* Validation boundaries from T.800/T.801 and the served profile. Each
 * failing case has an accepted control and asserts the specific rule.
 * These public-rule tests complement the reader's whole-file corpus. */
#include "jpeg2000/hv_geometry.h"
#include "jpeg2000/hv_rules.h"
#include "jpeg2000/hv_writer.h"

#include <stdio.h>
#include <string.h>

static int failures;
static void check(int ok, const char *what) {
    if (!ok) { printf("FAIL %s\n", what); failures++; }
}
static void rule(const char *got, const char *want, const char *what) {
    if ((got == NULL) != (want == NULL) || (got && strcmp(got, want))) {
        printf("FAIL %s: got %s, expected %s\n", what, got ? got : "valid", want ? want : "valid");
        failures++;
    }
}

/* T.800 A.5.1: origins are inside the image, and the first tile must
 * cover the image origin. Exercise the two axes independently. */
static void siz_boundaries(void) {
    SizFixed f = {0};
    Component components[3] = {{0}};
    hv_siz s = {0};
    Sgcod cod = {0};
    int axis, delta, i, field;
    f.xsiz = f.ysiz = f.xtsiz = f.ytsiz = 8;
    f.csiz = 3;
    s.fixed = &f; s.components = components; s.ncomponents = 3;
    for (i = 0; i < 3; i++) {
        components[i].depthMinus1 = 7;
        components[i].xrsiz = components[i].yrsiz = 1;
    }
    for (axis = 0; axis < 2; axis++) {
        for (delta = -1; delta <= 1; delta++) {
            f.xosiz = axis == 0 ? (uint64_t)(8 + delta) : 0;
            f.yosiz = axis == 1 ? (uint64_t)(8 + delta) : 0;
            rule(hv_rule_siz(&s, NULL, 0), delta < 0 ? NULL : "siz.origin-inside", "image origin");
            f.xosiz = f.yosiz = 4;
            f.xtsiz = axis == 0 ? (uint64_t)(4 + delta) : 8;
            f.ytsiz = axis == 1 ? (uint64_t)(4 + delta) : 8;
            rule(hv_rule_siz(&s, NULL, 0), delta > 0 ? NULL : "siz.tile-covers-origin", "tile end");
            f.xtsiz = f.ytsiz = 8;
            f.xtosiz = axis == 0 ? (uint64_t)(4 + delta) : 0;
            f.ytosiz = axis == 1 ? (uint64_t)(4 + delta) : 0;
            rule(hv_rule_siz(&s, NULL, 0), delta <= 0 ? NULL : "siz.tile-origin", "tile origin");
            f.xtosiz = f.ytosiz = 0;
        }
    }
    f.xosiz = f.yosiz = 0;
    cod.mct = 1;
    rule(hv_rule_siz(&s, &cod, 0), NULL, "matching MCT components");
    for (i = 1; i < 3; i++) for (field = 0; field < 3; field++) {
        components[i].depthMinus1 = field == 0 ? 8 : 7;
        components[i].xrsiz = field == 1 ? 2 : 1;
        components[i].yrsiz = field == 2 ? 2 : 1;
        rule(hv_rule_siz(&s, &cod, 0), "siz.mct-geometry", "one MCT component differs");
        components[i] = components[0];
    }
    for (field = 0; field < 4; field++) {
        f.xosiz = field == 0 || field == 2;
        f.yosiz = field == 1 || field == 3;
        f.xtosiz = field == 2; f.ytosiz = field == 3;
        rule(hv_rule_siz(&s, NULL, 1), "siz.zero-origin", "profile origins");
    }
}

/* T.800:2019 Table A.10: recognized declarations are distinguished from
 * reserved values without claiming to validate unimplemented profiles. */
static void rsiz_boundaries(void) {
    SizFixed f = {0};
    Component component = {0};
    hv_siz siz = {&f, &component, 1};
    static const unsigned supported[] = {0, 1, 2, 0x8000, 0x8100, 0xC000};
    static const unsigned unvalidated[] = {
        3, 4, 5, 6, 7, 0x0100, 0x010B, 0x0200, 0x020B,
        0x0306, 0x0307, 0x0400, 0x0411, 0x0413, 0x0424,
        0x049B, 0x0500, 0x0600, 0x0700, 0x0800, 0x0900, 0x099B, 0x0FFF
    };
    static const unsigned reserved[] = {
        8, 0x00FF, 0x010C, 0x0110, 0x020C, 0x0305, 0x0308,
        0x0421, 0x0434, 0x04AB, 0x040C, 0x0A00, 0x0FFE, 0x1000
    };
    size_t i;
    f.xsiz = f.ysiz = f.xtsiz = f.ytsiz = 8;
    f.csiz = 1;
    component.xrsiz = component.yrsiz = 1;
    for (i = 0; i < sizeof supported / sizeof *supported; i++) {
        f.rsiz = supported[i];
        rule(hv_rule_siz(&siz, NULL, 0), NULL, "implemented Rsiz declaration");
    }
    for (i = 0; i < sizeof unvalidated / sizeof *unvalidated; i++) {
        f.rsiz = unvalidated[i];
        rule(hv_rule_siz(&siz, NULL, 0), "siz.unsupported-profile", "unvalidated Part 1 profile");
        rule(hv_rule_siz(&siz, NULL, 1), NULL, "server preserves unvalidated profile");
    }
    for (i = 0; i < sizeof reserved / sizeof *reserved; i++) {
        f.rsiz = reserved[i];
        rule(hv_rule_siz(&siz, NULL, 0), "siz.rsiz", "reserved Rsiz declaration");
        rule(hv_rule_siz(&siz, NULL, 1), NULL, "server preserves other declarations");
    }
    f.rsiz = 0x4000;
    rule(hv_rule_siz(&siz, NULL, 0), "siz.unsupported-capabilities", "CAP capabilities unvalidated");
    rule(hv_rule_siz(&siz, NULL, 1), NULL, "server preserves CAP signalling");
}

static void plt_boundaries(void) {
    SizFixed f = {0};
    hv_siz s = {0};
    Sgcod cod = {0};
    Spcod sp = {0};
    hv_zplt z = {0};
    unsigned i;
    int delta;
    /* A complete permutation need not arrive in Z order at the standard
     * layer. A duplicate must fail before the final completeness check. */
    for (i = 256; i > 0;) {
        --i;
        rule(hv_rule_zplt(&z, i, 0), NULL, "all PLT indices descending");
    }
    rule(hv_rule_zplt(&z, 255, 0), "plt.zplt-index", "duplicate PLT index");
    for (delta = -1; delta <= 1; delta++) {
        rule(hv_rule_plt_coverage((uint64_t)(20 + delta), 20, 0),
             delta == 0 ? NULL : "plt.coverage", "PLT coverage without SOP");
        rule(hv_rule_plt_coverage((uint64_t)(8 + delta), 20, 12),
             delta == 0 ? NULL : "plt.coverage", "PLT coverage excluding two SOPs");
        rule(hv_rule_plt_coverage((uint64_t)(20 + delta), 20, 12),
             delta == 0 ? NULL : "plt.coverage", "PLT coverage including SOPs");
    }
    s.fixed = &f; f.csiz = 1; f.ysiz = 1; cod.layers = 1;
    sp.precincts.nCount = 1; /* level 0, precincts of one sample */
    for (delta = -1; delta <= 1; delta++) {
        f.xsiz = (uint64_t)(2147483647LL + delta);
        check(hv_rule_packets(&s, &cod, &sp) == (delta > 0 ? 0 : f.xsiz), "packet count limit");
    }
    f.xsiz = 3; f.ysiz = 5; f.csiz = 2; cod.layers = 3;
    sp.levels = 1; sp.precincts.nCount = 2;
    check(hv_rule_packets(&s, &cod, &sp) == 126, "packet count rounds each resolution");
}

/* M.11.3.1: local fragments must be contained in one mdat. The first
 * fragment starts at SOC, allowing the marker to span fragments. */
static void fragment_boundaries(void) {
    uint8_t buf[64] = {0};
    hv_extent mdat[] = {{12, 20}, {28, 36}, {44, 52}};
    size_t i;
    for (i = 0; i < 3; i++) {
        uint64_t start = mdat[i].start, end = mdat[i].end;
        buf[start] = 0xFF; buf[start + 1] = 0x4F;
        rule(hv_rule_fragment_here(mdat, 3, buf, start, 8, 1), NULL, "whole mdat fragment");
        rule(hv_rule_fragment_here(mdat, 3, buf, start, 9, 0), "flst.mdat", "fragment past end");
        rule(hv_rule_fragment_here(mdat, 3, buf, start - 1, 1, 0), "flst.mdat", "fragment before start");
        rule(hv_rule_fragment_here(mdat, 3, buf, end, 0, 0), NULL, "empty fragment at end");
        rule(hv_rule_fragment_here(mdat, 3, buf, end + 1, 0, 0), "flst.mdat", "empty fragment past end");
        rule(hv_rule_fragment_here(mdat, 3, buf, start, 0, 1), "flst.codestream-start", "empty first fragment");
        rule(hv_rule_fragment_here(mdat, 3, buf, start, 1, 1), NULL, "split SOC marker");
        buf[start + 1] = 0;
        rule(hv_rule_fragment_here(mdat, 3, buf, start, 2, 1), "flst.codestream-start", "bad SOC second byte");
        buf[start] = 0;
        rule(hv_rule_fragment_here(mdat, 3, buf, start, 1, 1), "flst.codestream-start", "bad SOC first byte");
        rule(hv_rule_fragment_here(mdat, 3, buf, start, 2, 0), NULL, "later fragment needs no SOC");
    }
    rule(hv_rule_fragment_here(NULL, 0, buf, 12, 1, 1), "flst.mdat", "no mdat");
    rule(hv_rule_fragment_here(mdat, 3, buf, UINT64_MAX, 1, 0), "flst.mdat", "offset beyond file");
    rule(hv_rule_fragment_here(mdat, 3, buf, 12, UINT64_MAX, 0), "flst.mdat", "length beyond file");
}

static void url_boundaries(void) {
    static const uint8_t url[] = "file://a.jp2";
    static const char *bad[] = {"%", "%0", "%00", "%/1", "%:1", "%@1", "%G1", "%`1", "%g1",
                                "%1/", "%1:", "%1@", "%1G", "%1`", "%1g"};
    unsigned i, upper;
    char encoded[4], out[2];
    rule(hv_rule_url(1, 0, url, sizeof url), "url.version-flags", "URL version alone");
    rule(hv_rule_url(0, 1, url, sizeof url), "url.version-flags", "URL flags alone");
    rule(hv_rule_url(0, 0, url, sizeof url), NULL, "URL control");
    for (upper = 0; upper < 2; upper++) for (i = 1; i <= 255; i++) {
        snprintf(encoded, sizeof encoded, upper ? "%%%02X" : "%%%02x", i);
        check(hv_url_path((const uint8_t *)encoded, 3, out, sizeof out) == 0 &&
              (unsigned char)out[0] == i && out[1] == 0, "percent byte and terminator");
        check(hv_url_path((const uint8_t *)encoded, 3, out, 1) == -2, "decoded buffer one short");
        check(hv_url_path((const uint8_t *)encoded, 3, NULL, 0) == 0, "validate without output");
    }
    for (i = 0; i < sizeof bad / sizeof *bad; i++)
        check(hv_url_path((const uint8_t *)bad[i], strlen(bad[i]), out, sizeof out) == -1,
              "invalid percent encoding");
    check(hv_url_path(url, 0, out, 1) == 0 && out[0] == 0, "empty decoded path");
    check(hv_url_path(url, 0, out, 0) == -2, "no room for terminator");
}

/* I.5.3.4: unused high bits in each stored palette value are zero,
 * including signed values. Cross byte boundaries and both entries. */
static void palette_boundaries(void) {
    static const unsigned bits[] = {1, 7, 8, 9, 15, 16, 17, 32, 38};
    static const unsigned widths[] = {1, 1, 1, 2, 2, 2, 3, 4, 5};
    unsigned i, sign, entry;
    for (i = 0; i < sizeof bits / sizeof *bits; i++) for (sign = 0; sign < 2; sign++) {
        hv_header h = {0};
        uint8_t values[10] = {0};
        unsigned width = widths[i], high = bits[i] % 8;
        h.pclr = 1; h.pclr_ne = 2;
        hv_rule_pclr_column(&h, bits[i] - 1 + 128 * sign);
        check(h.pclr_columns == 1 && h.pclr_column_depths[0] == bits[i] - 1 + 128 * sign,
              "palette column recorded");
        for (entry = 0; entry < 2; entry++) {
            memset(values, 0, sizeof values);
            values[entry * width] = high ? (uint8_t)((1u << high) - 1) : 255;
            rule(hv_rule_pclr_end(&h, values, width * 2), NULL, "palette high data bits");
            if (high) {
                values[entry * width] = (uint8_t)(1u << high);
                rule(hv_rule_pclr_end(&h, values, width * 2), "pclr.padding", "first padding bit");
            }
        }
        rule(hv_rule_pclr_end(&h, values, width * 2 - 1), "pclr.entries-length", "short palette");
        rule(hv_rule_pclr_end(&h, values, width * 2 + 1), "pclr.entries-length", "long palette");
    }
}

/* T.801 M.11.7.4: optional CIELab/CIEJab parameters have exact sizes.
 * M.11.7.2 gives APPROX 1..4 for the defined methods. */
static void colour_boundaries(void) {
    static const uint64_t spaces[] = {14, 19, 16, 17, 18, 20, 21, 24};
    uint8_t rest[29] = {0};
    unsigned i, n, approx;
    for (i = 0; i < sizeof spaces / sizeof *spaces; i++) for (n = 0; n <= 29; n++) {
        hv_header h = {0};
        ColrHeader c = {0};
        int valid = n == 0 || (spaces[i] == 14 && n == 28) || (spaces[i] == 19 && n == 24);
        h.jpx = 1; h.colr = 1;
        c.meth = 1; c.approx = 1; c.enumcs = spaces[i];
        rule(hv_rule_colr(&h, &c, rest, n), valid ? NULL : "colr.enumcs-length", "enumerated colour extent");
        if (valid) {
            check(h.baseline_colr && h.approx_colr, "baseline colour classification");
            check(h.colours == (spaces[i] == 16 || spaces[i] == 18 ? 3u : spaces[i] == 17 ? 1u : 0u),
                  "enumerated channel count");
            check(h.rgb == (spaces[i] == 16), "RGB classification");
        }
    }
    for (approx = 0; approx <= 5; approx++) {
        hv_header h = {0};
        ColrHeader c = {0};
        h.jpx = 1; h.colr = 1; c.meth = 3; c.approx = approx;
        rule(hv_rule_colr(&h, &c, rest, 1), approx >= 1 && approx <= 4 ? NULL : "colr.approx", "JPX approximation limits");
    }
    /* Table M.25 with T.800 Table I.10. */
    for (i = 0; i <= 64; i++) {
        hv_header h = {0};
        ColrHeader c = {0};
        int legal = i == 0 || i == 1 || i == 3 || i == 4 || i == 9 || (i >= 11 && i <= 26);
        h.jpx = 1; h.colr = 1; c.meth = 1; c.approx = 1; c.enumcs = i;
        rule(hv_rule_colr(&h, &c, rest, 0), legal ? NULL : "colr.enumcs", "JPX EnumCS");
    }
    /* M.11.7.2, M.11.7.3.3, Table M.28bis; METH 6 is reserved. */
    for (i = 3; i <= 6; i++) for (n = 0; n <= 29; n++) {
        hv_header h = {0};
        ColrHeader c = {0};
        int valid = i == 4 ? n >= 16 : i == 5 ? n == 7 : n > 0;
        h.jpx = 1; h.colr = 1; c.meth = i; c.approx = 1;
        rule(hv_rule_colr(&h, &c, rest, n), valid ? NULL : "colr.methdat-length", "METHDAT extent");
    }
}

/* Tables A.28-A.30: the permitted step-list lengths for 0..32
 * decomposition levels. These are syntax checks, separate from the
 * effective-level relationship still listed in the standards review. */
static void quantization_boundaries(void) {
    SizFixed f = {0};
    Component component = {0};
    hv_siz siz = {0};
    hv_component state = {0};
    hv_segments segments;
    Qcd q = {0};
    uint8_t body[196] = {0};
    unsigned style, n, level;
    f.xsiz = f.ysiz = f.xtsiz = f.ytsiz = 4; f.csiz = 1;
    component.xrsiz = component.yrsiz = 1;
    siz.fixed = &f; siz.components = &component; siz.ncomponents = 1;
    for (style = 0; style < 4; style++) {
        unsigned char valid[195] = {0};
        if (style == 1) valid[2] = 1;
        else if (style < 3)
            for (level = 0; level <= 32; level++) valid[(1 + 3 * level) * (style == 2 ? 2 : 1)] = 1;
        for (n = 1; n <= 194; n++) {
            const char *want = style == 3 ? "qcd.style" : valid[n] ? NULL : "qcd.length";
            hv_segments_init(&segments, &siz, &state, 0);
            q.sqcd = 0xE0 | style; q.spqcd.nCount = (int)n;
            rule(hv_segments_main(&segments, HV_QCD, NULL, &q, NULL, 0), want, "QCD step-list extent");
            memset(&state, 0, sizeof state);
            hv_segments_init(&segments, &siz, &state, 0);
            body[1] = (uint8_t)q.sqcd;
            want = style == 3 ? "qcc.style" : valid[n] ? NULL : "qcc.length";
            rule(hv_segments_main(&segments, HV_QCC, NULL, NULL, body, n + 2), want, "QCC step-list extent");
        }
    }
    q.sqcd = 0; q.spqcd.nCount = 97;
    for (n = 0; n < 97; n++) {
        hv_segments_init(&segments, &siz, &state, 0);
        q.spqcd.arr[n] = 1;
        rule(hv_segments_main(&segments, HV_QCD, NULL, &q, NULL, 0), "qcd.reserved-bits", "reserved bit in each step");
        q.spqcd.arr[n] = 0;
    }
}

static void be32(uint8_t *p, unsigned v) {
    p[0] = (uint8_t)(v >> 24); p[1] = (uint8_t)(v >> 16);
    p[2] = (uint8_t)(v >> 8); p[3] = (uint8_t)v;
}
static const char *icc(const uint8_t *data, size_t size) {
    hv_header h = {0};
    ColrHeader c = {0};
    h.jp2 = 1; h.parent = HV_BOX_JP2H; h.colr = 1; c.meth = 2;
    return hv_rule_colr(&h, &c, data, size);
}
/* Restricted ICC header/tag-directory checks. Tag payload semantics are
 * outside this rule; test extent containment independently of them. */
static void icc_boundaries(void) {
    static const char *tags[] = {"desc", "kTRC", "wtpt", "cprt"};
    uint8_t data[184] = {0};
    unsigned i;
    be32(data, sizeof data);
    memcpy(data + 12, "scnrGRAYXYZ ", 12);
    memcpy(data + 36, "acsp", 4);
    be32(data + 128, 4);
    for (i = 0; i < 4; i++) {
        memcpy(data + 132 + 12 * i, tags[i], 4);
        be32(data + 136 + 12 * i, 180);
        be32(data + 140 + 12 * i, 4);
    }
    rule(icc(data, sizeof data), NULL, "ICC directory exact extent");
    memcpy(data + 12, "prtr", 4);
    rule(icc(data, sizeof data), "colr.icc-class", "ICC output class");
    memcpy(data + 12, "mntr", 4);
    rule(icc(data, sizeof data), NULL, "ICC display class");
    for (i = 0; i < 4; i++) {
        uint8_t *offset = data + 136 + 12 * i, *size = offset + 4;
        be32(offset, 184); be32(size, 0);
        rule(icc(data, sizeof data), NULL, "ICC empty tag at end");
        be32(size, 1);
        rule(icc(data, sizeof data), "colr.icc-tags", "ICC tag past end");
        be32(offset, 185); be32(size, 0);
        rule(icc(data, sizeof data), "colr.icc-tags", "ICC offset past end");
        be32(offset, 180); be32(size, 4);
        memcpy(offset - 4, "xxxx", 4);
        rule(icc(data, sizeof data), "colr.icc-tags", "ICC required tag missing");
        memcpy(offset - 4, tags[i], 4);
    }
    be32(data + 128, 5);
    rule(icc(data, sizeof data), "colr.icc-tags", "ICC directory too large");
    be32(data + 128, 0); be32(data, 132);
    rule(icc(data, 132), "colr.icc-tags", "ICC header minimum still lacks required tags");
    be32(data, 131);
    rule(icc(data, 131), "colr.icc-header", "ICC header one short");
}

static void quant_values(Qcd *q, unsigned style, unsigned coverage) {
    memset(q, 0, sizeof *q);
    q->sqcd = style;
    q->spqcd.nCount = style == 1 ? 2 : (int)((1 + 3 * coverage) * (style == 2 ? 2 : 1));
}

/* A.6.1/A.6.5: component overrides use component 0. Other components
 * exercise the unchanged aggregate, and one-component cases remove the
 * entire aggregate. Run both reversible and scalar-expounded coding. */
static void effective_quantization(void) {
    static const struct {
        int levels, coverage, coc, qcc, tile_cod, tile_qcd, tile_coc, tile_qcc;
        unsigned components;
        int valid;
    } cases[] = {
        {1,0,-1,-1,-1,-1,-1,-1,2,0},
        {1,1,-1,-1,-1,-1,-1,-1,2,1},
        {1,2,-1,-1,-1,-1,-1,-1,2,1},
        {1,1, 2,-1,-1,-1,-1,-1,2,0},
        {1,1,-1, 0,-1,-1,-1,-1,2,0},
        {1,1, 2, 2,-1,-1,-1,-1,2,1},
        {1,0, 2,-1, 0,-1,-1,-1,2,1},
        {1,1, 2, 0,-1, 2,-1,-1,2,1},
        {1,1,-1,-1, 2,-1,-1,-1,2,0},
        {1,1,-1,-1,-1, 0,-1,-1,2,0},
        {1,1,-1,-1, 2, 2,-1,-1,2,1},
        {1,1,-1,-1,-1,-1, 2,-1,2,0},
        {1,1,-1,-1,-1,-1, 2, 2,2,1},
        {1,1,-1,-1,-1,-1,-1, 0,2,0},
        {1,1,-1,-1, 2, 2, 1, 1,2,1},
        {1,1,-1,-1, 2, 2, 3, 2,2,0},
        {1,1,-1,-1, 2, 2, 0, 0,2,1},
        {1,0,-1,-1, 2, 0, 0, 0,1,1},
        {1,0,-1,-1,-1,-1, 0, 0,1,1},
        {1,0,-1,-1,-1,-1, 0, 0,2,0},
        {0,0,-1,-1,-1,-1,32,32,2,1},
    };
    unsigned style;
    size_t i;
    for (style = 0; style <= 2; style++) for (i = 0; i < sizeof cases / sizeof *cases; i++) {
        SizFixed f = {0};
        Component components[2] = {{0}};
        hv_siz siz = {0};
        hv_component states[2] = {{0}};
        hv_segments segments;
        hv_tile_count tile = {0};
        Cod cod = {0};
        Qcd q;
        uint8_t body[196] = {0};
        int stage;
        char what[96];
        f.xsiz = 16; f.ysiz = f.xtsiz = f.ytsiz = 8; f.csiz = cases[i].components;
        components[0].xrsiz = components[0].yrsiz = 1; components[1] = components[0];
        siz.fixed = &f; siz.components = components; siz.ncomponents = cases[i].components;
        hv_segments_init(&segments, &siz, states, 0);
        cod.spcod.transform = style == 0; cod.spcod.levels = (unsigned)cases[i].levels;
        cod.spcod.cbWidthExp = cod.spcod.cbHeightExp = 2; cod.sgcod.layers = 1;
        rule(hv_segments_main(&segments, HV_COD, &cod, NULL, NULL, 0), NULL, "main COD");
        quant_values(&q, style, (unsigned)cases[i].coverage);
        rule(hv_segments_main(&segments, HV_QCD, NULL, &q, NULL, 0), NULL, "main QCD");
        for (stage = 0; stage < 2; stage++) {
            int coc = stage ? cases[i].tile_coc : cases[i].coc;
            int qcc = stage ? cases[i].tile_qcc : cases[i].qcc;
            if (stage) {
                rule(hv_segments_tile_part(&segments, &tile, 0, 0, 100), NULL, "begin tile before overrides");
                if (cases[i].tile_cod >= 0) {
                    cod.spcod.levels = (unsigned)cases[i].tile_cod;
                    rule(hv_segments_tile(&segments, HV_COD, &cod, NULL, NULL, 0), NULL, "tile COD");
                }
                if (cases[i].tile_qcd >= 0) {
                    quant_values(&q, style, (unsigned)cases[i].tile_qcd);
                    rule(hv_segments_tile(&segments, HV_QCD, NULL, &q, NULL, 0), NULL, "tile QCD");
                }
            }
            if (coc >= 0) {
                const uint8_t coc_body[] = {0, 0, (uint8_t)coc, 2, 2, 0, (uint8_t)(style == 0)};
                rule(stage ? hv_segments_tile(&segments, HV_COC, NULL, NULL, coc_body, sizeof coc_body)
                           : hv_segments_main(&segments, HV_COC, NULL, NULL, coc_body, sizeof coc_body), NULL, "COC override");
            }
            if (qcc >= 0) {
                quant_values(&q, style, (unsigned)qcc);
                body[1] = (uint8_t)style;
                memcpy(body + 2, q.spqcd.arr, (size_t)q.spqcd.nCount);
                rule(stage ? hv_segments_tile(&segments, HV_QCC, NULL, NULL, body, (size_t)q.spqcd.nCount + 2)
                           : hv_segments_main(&segments, HV_QCC, NULL, NULL, body, (size_t)q.spqcd.nCount + 2), NULL, "QCC override");
            }
        }
        snprintf(what, sizeof what, "effective quantization case %zu, style %u", i, style);
        rule(hv_segments_data(&segments, body, 0, &(hv_tile_plt){0}),
             style == 1 || cases[i].valid ? NULL : "codestream.quantization-coverage", what);
        if (style == 1 || cases[i].valid) {
            hv_tile_count next = {0};
            int levels = cases[i].coc >= 0 ? cases[i].coc : cases[i].levels;
            int coverage = cases[i].qcc >= 0 ? cases[i].qcc : cases[i].coverage;
            int shortfall = levels > coverage ||
                (cases[i].components > 1 && cases[i].levels > cases[i].coverage);
            rule(hv_segments_tile_part(&segments, &next, 1, 0, 100), NULL, "begin next tile");
            rule(hv_segments_data(&segments, body, 0, &(hv_tile_plt){0}),
                 style != 1 && shortfall ? "codestream.quantization-coverage" : NULL,
                 "previous tile overrides do not leak into the next tile");
        }
    }
}

static void profile1_overrides(void) {
    unsigned override, main_levels, tile_levels;
    for (override = 0; override < 3; override++)
        for (main_levels = 0; main_levels <= 1; main_levels++)
            for (tile_levels = 0; tile_levels <= 1; tile_levels++) {
                SizFixed f = {0};
                Component component = {0};
                hv_siz siz = {0};
                hv_component state = {0};
                hv_segments s;
                hv_tile_count tile = {0};
                Cod cod = {0};
                Qcd q;
                const uint8_t coc[] = {0, 0, (uint8_t)tile_levels, 2, 2, 0, 1};
                unsigned effective = override ? tile_levels : main_levels;
                f.xsiz = f.ysiz = f.xtsiz = f.ytsiz = 256; f.csiz = 1; f.rsiz = 2;
                component.xrsiz = component.yrsiz = 1;
                siz.fixed = &f; siz.components = &component; siz.ncomponents = 1;
                hv_segments_init(&s, &siz, &state, 0);
                cod.sgcod.layers = 1; cod.spcod.transform = 1; cod.spcod.levels = main_levels;
                cod.spcod.cbWidthExp = cod.spcod.cbHeightExp = 2;
                quant_values(&q, 0, 1);
                rule(hv_segments_main(&s, HV_COD, &cod, NULL, NULL, 0), NULL, "Profile 1 main COD");
                rule(hv_segments_main(&s, HV_QCD, NULL, &q, NULL, 0), NULL, "Profile 1 QCD");
                rule(hv_segments_tile_part(&s, &tile, 0, 0, 100), NULL, "Profile 1 allows later overrides");
                if (override == 1) {
                    cod.spcod.levels = tile_levels;
                    rule(hv_segments_tile(&s, HV_COD, &cod, NULL, NULL, 0), NULL, "Profile 1 tile COD");
                } else if (override == 2)
                    rule(hv_segments_tile(&s, HV_COC, NULL, NULL, coc, sizeof coc), NULL, "Profile 1 tile COC");
                rule(hv_segments_data(&s, coc, 0, &(hv_tile_plt){0}), effective ? NULL : "codestream.profile-1",
                     "Profile 1 uses effective LL dimensions");
            }
}

/* The packets of tile `tile` as hv_geometry lays them out: the tile grid of
 * f with n components from k, one COD. */
static uint64_t laid_out(SizFixed f, const Component *k, size_t n, const Cod *cod,
                         uint32_t tile) {
    const hv_geometry_limits limits = {1u << 20, UINT64_MAX, NULL};
    hv_siz siz = {&f, k, n};
    hv_geometry g;
    char error[256] = "";
    uint64_t packets;
    f.csiz = n;
    check(hv_geometry_init(&g, &siz, cod, tile, &limits, error, sizeof error) == 0, error);
    packets = g.nprecincts * cod->sgcod.layers;
    hv_geometry_free(&g);
    return packets;
}

/* The changes of a tile's POC cover every packet of the tile (A.6.6,
 * B.12.3): components 0 to 2 with NL 2 but component 1, whose COC has NL 0,
 * two layers, two tiles whose tile-parts interleave. */
static void poc_coverage_rules(void) {
    static const uint8_t coc[] = {1, 0, 0, 2, 2, 0, 1};
    /* RSpoc, CSpoc, LYEpoc, REpoc, CEpoc, Ppoc */
    static const struct { const char *what; size_t n; uint8_t poc[21]; int covers; } mains[] = {
        {"every packet", 7, {0,0,0,2,3,3,0}, 1},
        {"past every end", 7, {0,0,1,0,33,0,4}, 1},
        {"no last layer", 7, {0,0,0,1,3,3,0}, 0},
        {"no last component", 7, {0,0,0,2,3,2,0}, 0},
        {"no last resolution", 7, {0,0,0,2,2,3,0}, 0},
        {"one component past r = 0 left", 14, {0,0,0,2,1,3,0, 1,0,0,2,3,1,0}, 0},
        {"split by resolution and component", 21, {0,0,0,2,1,3,0, 1,0,0,2,3,1,0, 1,2,0,2,3,3,0}, 1},
        {"split by layer", 14, {0,0,0,1,3,3,0, 0,0,0,2,3,3,1}, 1},
        {"a hole in the last layer", 14, {0,0,0,1,3,3,0, 0,0,0,2,2,3,1}, 0},
    };
    static const uint8_t first[] = {0,0,0,1,3,3,0}, rest[] = {0,0,0,2,3,3,0};
    const hv_tile_plt plt = {0};
    SizFixed f = {0};
    Component k[3] = {{0}};
    hv_siz siz = {&f, k, 3};
    hv_component states[3];
    hv_segments s;
    hv_tile_count tiles[2];
    hv_poc_record records[16];
    Cod cod = {0};
    Qcd q;
    size_t i;
    int form;
    f.xsiz = 16; f.ysiz = f.xtsiz = f.ytsiz = 8; f.csiz = 3;
    for (i = 0; i < 3; i++) k[i].xrsiz = k[i].yrsiz = 1;
    cod.sgcod.layers = 2; cod.spcod.transform = 1; cod.spcod.levels = 2;
    cod.spcod.cbWidthExp = cod.spcod.cbHeightExp = 2;
    quant_values(&q, 0, 2);
#define POC_BEGIN() do { \
        memset(states, 0, sizeof states); memset(tiles, 0, sizeof tiles); \
        hv_segments_init(&s, &siz, states, 0); s.records = records; \
        hv_segments_main(&s, HV_COD, &cod, NULL, NULL, 0); \
        hv_segments_main(&s, HV_QCD, NULL, &q, NULL, 0); \
        hv_segments_main(&s, HV_COC, NULL, NULL, coc, sizeof coc); } while (0)
#define POC_PART(tile, part, body) do { \
        tiles[tile].parts++; \
        rule(hv_segments_tile_part(&s, &tiles[tile], tile, part, 100), NULL, "POC tile-part"); \
        if ((body) != NULL) \
            rule(hv_segments_tile(&s, HV_POC, NULL, NULL, body, 7), NULL, "POC of a tile-part"); \
        rule(hv_segments_data(&s, first, 0, &plt), NULL, "POC tile-part data"); } while (0)
    for (i = 0; i < sizeof mains / sizeof *mains; i++) {
        POC_BEGIN();
        rule(hv_segments_main(&s, HV_POC, NULL, NULL, mains[i].poc, mains[i].n), NULL, "main POC");
        hv_segments_tile_part(&s, &tiles[0], 0, 0, 100);
        rule(hv_segments_data(&s, first, 0, &plt), mains[i].covers ? NULL : "poc.coverage",
             mains[i].what);
        POC_BEGIN();                            /* the same in a tile's header */
        hv_segments_tile_part(&s, &tiles[0], 0, 0, 100);
        rule(hv_segments_tile(&s, HV_POC, NULL, NULL, mains[i].poc, mains[i].n), NULL, "tile POC");
        rule(hv_segments_data(&s, first, 0, &plt), NULL, "a later POC may complete it");
        POC_PART(1, 0, (const uint8_t *)NULL);
        rule(hv_segments_end(&s), mains[i].covers ? NULL : "poc.coverage", mains[i].what);
    }
    /* Tile 0's POC in two tile-parts, then in one, and those of two tiles
     * interleaved, the second completed or not. */
    for (form = 0; form < 4; form++) {
        POC_BEGIN();
        POC_PART(0, 0, first);
        if (form >= 2) POC_PART(1, 0, first);
        if (form != 1) POC_PART(0, 1, rest);
        if (form == 2) POC_PART(1, 1, rest);
        if (form < 2) POC_PART(1, 0, (const uint8_t *)NULL);
        rule(hv_segments_end(&s), form == 0 || form == 2 ? NULL : "poc.coverage",
             "POC over tile-parts");
    }
    /* Three layers in two tiles: tile 0's POCs end at layers 1 and 2, tile
     * 1 has all, in every order of the tile-parts. */
    {
        static const uint8_t one[] = {0,0,0,1,3,3,0}, two[] = {0,0,0,2,3,3,0}, all[] = {0,0,0,3,3,3,0};
        cod.sgcod.layers = 3;
        for (form = 0; form < 6; form++) {
            const uint8_t *last = form < 3 ? two : all;
            POC_BEGIN();
            if (form % 3 == 2) POC_PART(1, 0, all);
            POC_PART(0, 0, one);
            if (form % 3 == 0) POC_PART(1, 0, all);
            POC_PART(0, 1, last);
            if (form % 3 == 1) POC_PART(1, 0, all);
            rule(hv_segments_end(&s), form < 3 ? "poc.coverage" : NULL,
                 "POC coverage in any order of tile-parts");
        }
        cod.sgcod.layers = 2;
    }
    /* What a tile's COD and COC set holds for its POCs at EOC, after
     * another tile's: NL 0 and one layer, component 2 with NL 1. */
    for (form = 0; form < 2; form++) {
        static const uint8_t tile_coc[] = {2, 0, 1, 2, 2, 0, 1}, change[] = {0,0,0,1,1,3,0};
        uint8_t rest_of_2[] = {1,2,0,1,2,3,0};
        Cod tile_cod = cod;
        tile_cod.sgcod.layers = 1; tile_cod.spcod.levels = 0;
        rest_of_2[0] = (uint8_t)(form ? 2 : 1); rest_of_2[4] = (uint8_t)(form ? 3 : 2);
        POC_BEGIN();
        tiles[0].parts++;
        hv_segments_tile_part(&s, &tiles[0], 0, 0, 100);
        rule(hv_segments_tile(&s, HV_COC, NULL, NULL, tile_coc, sizeof tile_coc), NULL, "tile COC");
        rule(hv_segments_tile(&s, HV_POC, NULL, NULL, change, sizeof change), NULL, "tile POC");
        rule(hv_segments_tile(&s, HV_COD, &tile_cod, NULL, NULL, 0), NULL, "tile COD");
        check(hv_segments_records(&s) == 3, "records of a tile with a COC and a POC");
        rule(hv_segments_data(&s, first, 0, &plt), NULL, "tile coding data");
        POC_PART(1, 0, rest);
        POC_PART(0, 1, rest_of_2);
        rule(hv_segments_end(&s), form ? "poc.coverage" : NULL, "POC coverage of the tile's coding");
    }
#undef POC_BEGIN
#undef POC_PART
}

/* 16,384 components, whose POC repeats a change for all but the last, and
 * then has that one or not: the work is one pass over the components. A
 * header of many tiles with no data ends in poc.coverage-limit. */
static void poc_coverage_work(void) {
    enum { COMPONENTS = 16384, CHANGES = 1024 };
    static Component k[COMPONENTS];
    static hv_component states[COMPONENTS];
    static uint8_t poc[9 * (CHANGES + 1)];
    static hv_tile_count tiles[2048];
    const hv_tile_plt plt = {0};
    hv_poc_record records[2];
    SizFixed f = {0};
    hv_siz siz = {&f, k, COMPONENTS};
    hv_segments s;
    Cod cod = {0};
    Qcd q;
    const char *error;
    size_t i;
    int own, complete;
    f.xsiz = 65536; f.ysiz = f.xtsiz = f.ytsiz = 32; f.csiz = COMPONENTS;
    for (i = 0; i < COMPONENTS; i++) k[i].xrsiz = k[i].yrsiz = 1;
    cod.sgcod.layers = 1; cod.spcod.transform = 1; cod.spcod.levels = 0;
    cod.spcod.cbWidthExp = cod.spcod.cbHeightExp = 2;
    quant_values(&q, 0, 0);
    /* RSpoc 0, CSpoc 0, LYEpoc 1, REpoc 33, CEpoc 16,383, LRCP */
    for (i = 0; i <= CHANGES; i++)
        memcpy(poc + 9 * i, "\0\0\0\0\1\41\77\377\0", 9);
    memcpy(poc + 9 * CHANGES, "\0\77\377\0\1\41\100\0\0", 9);     /* 16,383 to 16,384 */
    for (own = 0; own < 2; own++) for (complete = 0; complete < 2; complete++) {
        const char *want = complete ? NULL : "poc.coverage";
        size_t n = 9 * (size_t)(CHANGES + complete);
        memset(states, 0, sizeof states); memset(tiles, 0, sizeof tiles);
        hv_segments_init(&s, &siz, states, 0);
        s.records = records;
        s.grid = 1;                             /* the other tiles are left out */
        hv_segments_main(&s, HV_COD, &cod, NULL, NULL, 0);
        hv_segments_main(&s, HV_QCD, NULL, &q, NULL, 0);
        if (!own) rule(hv_segments_main(&s, HV_POC, NULL, NULL, poc, n), NULL, "large main POC");
        hv_segments_tile_part(&s, &tiles[0], 0, 0, 100);
        if (own) rule(hv_segments_tile(&s, HV_POC, NULL, NULL, poc, n), NULL, "large tile POC");
        rule(hv_segments_data(&s, poc, 0, &plt), own ? NULL : want, "large POC");
        if (own || complete) rule(hv_segments_end(&s), own ? want : NULL, "large POC at EOC");
        check(s.poc_work <= COMPONENTS + sizeof poc, "the work of a large POC");
    }
    /* The last component, which the POC leaves out, has no samples in any
     * tile: every tile needs a pass over the components. */
    f.yosiz = 1;
    k[COMPONENTS - 1].yrsiz = 255;
    for (complete = 0; complete < 2; complete++) {
        const size_t length = complete ? COMPONENTS : 100;  /* a byte a packet, or less */
        memset(states, 0, sizeof states); memset(tiles, 0, sizeof tiles);
        hv_segments_init(&s, &siz, states, 0);
        s.size = 2048 * length;
        hv_segments_main(&s, HV_COD, &cod, NULL, NULL, 0);
        hv_segments_main(&s, HV_QCD, NULL, &q, NULL, 0);
        hv_segments_main(&s, HV_POC, NULL, NULL, poc, 9 * CHANGES);
        for (i = 0, error = NULL; i < 2048 && error == NULL; i++) {
            hv_segments_tile_part(&s, &tiles[i], i, 0, length);
            error = hv_segments_data(&s, poc, 0, &plt);
        }
        rule(error, complete ? NULL : "poc.coverage-limit", "POC of many empty tiles");
    }
}

/* The main header's POC against its definition, change by change: 1 to 9
 * components of NL 2, some with another NL by a main COC or a tile's, tiles
 * with a COD of their own or not, and changes from a generator. */
static void main_poc_covers_all(void) {
    enum { CHANGES = 6, TILES = 4 };
    uint32_t seed = 1;
    unsigned c, i, r, round, covered = 0, uncovered = 0;
#define NEXT(n) ((seed = seed * 1103515245u + 12345u) >> 16) % (n)
    for (round = 0; round < 20000; round++) {
        SizFixed f = {0};
        Component k[9] = {{0}};
        hv_siz siz = {&f, k, 1 + round % 9};
        hv_component states[9] = {{0}};
        hv_segments s;
        hv_tile_count tiles[TILES] = {{0}};
        const hv_tile_plt plt = {0};
        Cod cod = {0};
        Qcd q;
        uint8_t poc[7 * CHANGES], coc[] = {0, 0, 0, 2, 2, 0, 1};
        unsigned n = (unsigned)siz.ncomponents, changes = 1 + NEXT(CHANGES), levels[9], tile;
        f.xsiz = 8 * TILES; f.ysiz = f.xtsiz = f.ytsiz = 8; f.csiz = n;
        for (c = 0; c < n; c++) k[c].xrsiz = k[c].yrsiz = 1;
        cod.sgcod.layers = 3; cod.spcod.transform = 1; cod.spcod.levels = 2;
        cod.spcod.cbWidthExp = cod.spcod.cbHeightExp = 2;
        quant_values(&q, 0, 2);
        for (i = 0; i < changes; i++) {
            uint8_t *p = poc + 7 * i;
            memset(p, 0, 7);
            p[0] = (uint8_t)(NEXT(4) / 3);                          /* RSpoc */
            p[1] = (uint8_t)(NEXT(2) ? 0 : NEXT(n));                /* CSpoc */
            p[3] = (uint8_t)(1 + NEXT(4));                          /* LYEpoc */
            p[4] = (uint8_t)(p[0] + 1 + NEXT(3));                   /* REpoc */
            p[5] = (uint8_t)(NEXT(2) ? 0 : p[1] + 1 + NEXT(n));     /* CEpoc */
        }
        hv_segments_init(&s, &siz, states, 0);
        hv_segments_main(&s, HV_COD, &cod, NULL, NULL, 0);
        hv_segments_main(&s, HV_QCD, NULL, &q, NULL, 0);
        for (c = 0; c < n; c++) levels[c] = 2;
        if (round % 2) {
            coc[0] = (uint8_t)NEXT(n);
            coc[2] = (uint8_t)NEXT(3);
            levels[coc[0]] = coc[2];
            rule(hv_segments_main(&s, HV_COC, NULL, NULL, coc, sizeof coc), NULL, "main COC");
        }
        rule(hv_segments_main(&s, HV_POC, NULL, NULL, poc, 7 * changes), NULL, "generated POC");
        for (tile = 0; tile < TILES; tile++) {
            unsigned own[9], layers = 3;
            int covers = 1;
            const char *error;
            memcpy(own, levels, sizeof own);
            hv_segments_tile_part(&s, &tiles[tile], tile, 0, 100);
            if (tile % 2) {
                Cod other = cod;
                other.sgcod.layers = layers = 1 + NEXT(4);
                other.spcod.levels = NEXT(3);
                for (c = 0; c < n; c++) own[c] = (unsigned)other.spcod.levels;
                rule(hv_segments_tile(&s, HV_COD, &other, NULL, NULL, 0), NULL, "tile COD");
            }
            if (tile / 2) {
                coc[0] = (uint8_t)NEXT(n);
                coc[2] = (uint8_t)NEXT(3);
                own[coc[0]] = coc[2];
                rule(hv_segments_tile(&s, HV_COC, NULL, NULL, coc, sizeof coc), NULL, "tile COC");
            }
            for (c = 0; c < n; c++) for (r = 0; r <= own[c]; r++) {
                int held = 0;
                for (i = 0; i < changes; i++) {
                    const uint8_t *p = poc + 7 * i;
                    held |= p[0] <= r && r < p[4] && p[1] <= c && (p[5] == 0 || c < p[5]) &&
                            p[3] >= layers;
                }
                covers &= held;
            }
            error = hv_segments_data(&s, poc, 0, &plt);
            rule(error, covers ? NULL : "poc.coverage", "main POC by its definition");
            covered += covers != 0;
            uncovered += !covers;
        }
    }
#undef NEXT
    check(covered > 10000 && uncovered > 10000, "generated POCs that cover, and that do not");
}

/* RPCL and PCRL only with power-of-two sampling (B.12.1.3, B.12.1.4), in
 * the main COD, a tile's COD and a POC. */
static void progression_sampling(void) {
    unsigned x, order;
    for (x = 1; x <= 255; x++) for (order = 0; order <= 4; order++) {
        SizFixed f = {0};
        Component k[2] = {{0}};
        hv_siz siz = {&f, k, 2};
        hv_component states[2] = {{0}};
        hv_segments s;
        hv_tile_count tile = {0};
        const hv_tile_plt plt = {0};
        Cod cod = {0};
        Qcd q;
        const uint8_t poc[] = {0, 0, 0, 1, 33, 2, (uint8_t)order};
        const uint8_t lrcp[] = {0, 0, 0, 1, 33, 2, 0};
        int fits = (order != 2 && order != 3) || (x & (x - 1)) == 0, own;
        f.xsiz = f.ysiz = f.xtsiz = f.ytsiz = 300; f.csiz = 2;
        k[0].xrsiz = k[0].yrsiz = k[1].xrsiz = 1; k[1].yrsiz = x;
        cod.sgcod.layers = 1; cod.spcod.transform = 1;
        cod.spcod.cbWidthExp = cod.spcod.cbHeightExp = 2;
        quant_values(&q, 0, 0);
        for (own = 0; own < 2; own++) {         /* in the main COD, the tile's */
            memset(states, 0, sizeof states);
            hv_segments_init(&s, &siz, states, 0);
            cod.sgcod.progression = own ? 0 : order;
            hv_segments_main(&s, HV_COD, &cod, NULL, NULL, 0);
            hv_segments_main(&s, HV_QCD, NULL, &q, NULL, 0);
            hv_segments_tile_part(&s, &tile, 0, 0, 100);
            cod.sgcod.progression = order;
            if (own) hv_segments_tile(&s, HV_COD, &cod, NULL, NULL, 0);
            rule(hv_segments_data(&s, poc, 0, &plt), fits ? NULL : "cod.progression-sampling",
                 "COD progression and sampling");
        }
        /* A main POC, for a tile without one, and with one to LRCP; a
         * tile's own POC. */
        cod.sgcod.progression = 0;
        for (own = 0; own < 3; own++) {
            hv_poc_record records[2];
            const uint8_t *tile_poc = own == 1 ? lrcp : poc;
            memset(states, 0, sizeof states);
            memset(&tile, 0, sizeof tile);
            hv_segments_init(&s, &siz, states, 0);
            s.records = records;
            hv_segments_main(&s, HV_COD, &cod, NULL, NULL, 0);
            hv_segments_main(&s, HV_QCD, NULL, &q, NULL, 0);
            if (own < 2)
                rule(hv_segments_main(&s, HV_POC, NULL, NULL, poc, sizeof poc), NULL,
                     "main POC progression, for the tiles without a POC");
            hv_segments_tile_part(&s, &tile, 0, 0, 100);
            if (own > 0)
                rule(hv_segments_tile(&s, HV_POC, NULL, NULL, tile_poc, sizeof poc),
                     fits || own == 1 ? NULL : "poc.progression-sampling",
                     "tile POC progression and sampling");
            if (own < 2)
                rule(hv_segments_data(&s, poc, 0, &plt),
                     fits || own == 1 ? NULL : "poc.progression-sampling",
                     "main POC progression and sampling");
        }
    }
}

/* No tile lists more packets than its coding lays out (B.6, B.11): the
 * count of hv_segments against hv_geometry's, over tile grids, origins,
 * sampling, precincts, layers, and a COD and COC in the main header and
 * in a tile-part's. */
static void tile_packet_counts(void) {
    static const struct { uint32_t size, origin, tile, tile_origin; } grids[] = {
        {61, 0, 61, 0}, {61, 0, 16, 0}, {61, 7, 23, 5}, {33, 17, 9, 11}, {5, 4, 1, 4},
    };
    static const struct { uint8_t x, y; } sampling[] = {{1, 1}, {2, 1}, {2, 2}, {3, 5}};
    size_t g, v, stage, extra;
    unsigned layers;
    for (g = 0; g < sizeof grids / sizeof *grids; g++)
    for (v = 0; v < sizeof sampling / sizeof *sampling; v++)
    for (stage = 0; stage < 3; stage++)         /* COC: none, main header, tile-part's */
    for (layers = 1; layers <= 3; layers += 2) {
        SizFixed f = {0};
        Component k[2] = {{0}};
        hv_siz siz = {&f, k, 2};
        hv_component states[2] = {{0}};
        Cod cod = {0}, coc = {0};
        Qcd q;
        uint32_t tile, tiles;
        const uint8_t body[] = {1, 1, 1, 2, 2, 0, 1, 0x21, 0x12};     /* NL 1 */
        f.xsiz = f.ysiz = grids[g].size;
        f.xosiz = f.yosiz = grids[g].origin;
        f.xtsiz = f.ytsiz = grids[g].tile;
        f.xtosiz = f.ytosiz = grids[g].tile_origin;
        f.csiz = 2;
        k[0].depthMinus1 = k[1].depthMinus1 = 7;
        k[0].xrsiz = k[0].yrsiz = 1;
        k[1].xrsiz = sampling[v].x;
        k[1].yrsiz = sampling[v].y;
        cod.sgcod.layers = layers;
        cod.spcod.transform = 1;
        cod.spcod.levels = 2;
        cod.spcod.cbWidthExp = cod.spcod.cbHeightExp = 2;
        cod.scod.customPrecincts = 1;
        cod.spcod.precincts.nCount = 3;
        cod.spcod.precincts.arr[0].ppx = 0; cod.spcod.precincts.arr[0].ppy = 2;
        cod.spcod.precincts.arr[1].ppx = 1; cod.spcod.precincts.arr[1].ppy = 3;
        cod.spcod.precincts.arr[2].ppx = 4; cod.spcod.precincts.arr[2].ppy = 2;
        coc = cod;
        coc.spcod.levels = 1;
        coc.spcod.precincts.nCount = 2;
        coc.spcod.precincts.arr[0].ppx = 1; coc.spcod.precincts.arr[0].ppy = 2;
        coc.spcod.precincts.arr[1].ppx = 2; coc.spcod.precincts.arr[1].ppy = 1;
        tiles = hv_rule_tiles(&siz);
        for (extra = 0; extra < 2; extra++) {
            hv_segments s;
            memset(states, 0, sizeof states);
            hv_segments_init(&s, &siz, states, 0);
            quant_values(&q, 0, 2);
            rule(hv_segments_main(&s, HV_COD, &cod, NULL, NULL, 0), NULL, "packets main COD");
            rule(hv_segments_main(&s, HV_QCD, NULL, &q, NULL, 0), NULL, "packets main QCD");
            if (stage == 1)
                rule(hv_segments_main(&s, HV_COC, NULL, NULL, body, sizeof body), NULL,
                     "packets main COC");
            for (tile = 0; tile < tiles; tile++) {
                hv_tile_count count = {0};
                hv_tile_plt plt = {0};
                Cod own = cod;
                rule(hv_segments_tile_part(&s, &count, tile, 0, 100), NULL, "packets tile-part");
                if (tile % 3 == 1) {            /* its own COD */
                    own.sgcod.layers = 2;
                    own.spcod.precincts.arr[0].ppx = 2;
                    rule(hv_segments_tile(&s, HV_COD, &own, NULL, NULL, 0), NULL,
                         "packets tile COD");
                }
                if (stage == 2)
                    rule(hv_segments_tile(&s, HV_COC, NULL, NULL, body, sizeof body), NULL,
                         "packets tile COC");
                coc.sgcod.layers = own.sgcod.layers;
                /* Tile COC over tile COD over main COC over main COD. */
                plt.packets = laid_out(f, &k[0], 1, &own, tile) +
                    laid_out(f, &k[1], 1,
                             stage == 2 || (stage == 1 && tile % 3 != 1) ? &coc : &own, tile) + extra;
                rule(hv_segments_data(&s, body, 0, &plt), extra ? "plt.packet-count" : NULL,
                     extra ? "one entry more than a tile's packets" : "one entry per packet");
            }
        }
    }
}

static void channel_contexts(void) {
    static const uint32_t parents[] = {HV_BOX_JP2H, HV_BOX_JPCH, HV_BOX_JPLH};
    CdefEntry entries[HV_CDEF_PAIRWISE + 1];
    uint64_t scratch[HV_CDEF_PAIRWISE + 1];
    size_t count, i, parent;
    int jp2, kind;
    for (count = 2; count <= HV_CDEF_PAIRWISE + 1; count += HV_CDEF_PAIRWISE - 1)
        for (parent = 0; parent < sizeof parents / sizeof *parents; parent++)
            for (jp2 = 0; jp2 < 2; jp2++) for (kind = 0; kind < 2; kind++) {
                hv_header h;
                hv_header_init(&h, parents[parent], 1);
                /* The JP2 compatibility flag belongs only to jp2h. */
                h.jp2 = jp2 && parent == 0; h.cdef = 1;
                for (i = 0; i < count; i++) {
                    entries[i].cn = i; entries[i].typ = 65535; entries[i].asoc = 65535;
                }
                entries[0].typ = kind ? 1 : 0; entries[0].asoc = 1;
                entries[1].typ = kind ? 2 : 0; entries[1].asoc = 1;
                rule(hv_rule_cdef(&h, entries, count, NULL, scratch),
                     h.jp2 ? (kind ? "cdef.opacity" : "cdef.pairs") : NULL, "CDEF JP2/JPX context");
                check(h.cdef_cn == count - 1 && h.cdef_count == count, "JPX retains channel metadata");
            }
}

/* B.11 and Table A.5: the grid is bounded, independently of which
 * tile-parts a later traversal encounters. */
static void tile_grid_limits(void) {
    SizFixed f = {0};
    Component component = {0};
    hv_siz siz = {0};
    int axis;
    f.csiz = 1;
    component.xrsiz = component.yrsiz = 1;
    siz.fixed = &f; siz.components = &component; siz.ncomponents = 1;
    for (axis = 0; axis < 2; axis++) {
        f.xtsiz = f.ytsiz = 1;
        f.xsiz = axis ? 1 : 65535; f.ysiz = axis ? 65535 : 1;
        rule(hv_rule_siz(&siz, NULL, 0), NULL, "65,535 tiles fit Isot");
        f.xsiz = axis ? 1 : 65536; f.ysiz = axis ? 65536 : 1;
        rule(hv_rule_siz(&siz, NULL, 0), "siz.tile-count", "65,536 tiles do not fit Isot");
    }
    f.xsiz = 255; f.ysiz = 257;
    rule(hv_rule_siz(&siz, NULL, 0), NULL, "65,535 tiles across both axes");
    f.xsiz = f.ysiz = 256;
    rule(hv_rule_siz(&siz, NULL, 0), "siz.tile-count", "65,536 tiles across both axes");
    f.xsiz = f.ysiz = UINT32_MAX;
    rule(hv_rule_siz(&siz, NULL, 0), "siz.tile-count", "largest grid product");
    f.xtsiz = f.ytsiz = UINT32_MAX;
    rule(hv_rule_siz(&siz, NULL, 0), NULL, "largest coordinates in one tile");
}

/* Bound fixed container-information fields before reading their counts. */
static void container_information_lengths(void) {
    for (int kind = 0; kind < 2; kind++) {
        size_t required = kind ? 20 : 8;
        uint8_t fields[21] = {0};
        fields[3] = 1;                 /* M or Ncs. */
        if (kind) fields[11] = 1;       /* One compositing layer, no threads. */
        for (size_t length = required - 1; length <= required + 1; length++) {
            hv_out out;
            hv_box box = {0};
            size_t start, at = 0;
            int ipr = 0;
            hv_out_init(&out);
            int status = hv_begin_box(&out, kind ? HV_BOX_JCLX : HV_BOX_J2CX, 0, &start);
            if (status == 0) status = hv_write_box_header(&out, kind ? HV_BOX_JLXI : HV_BOX_J2CI, length);
            if (status == 0) status = hv_write_bytes(&out, fields, length);
            if (status == 0) status = hv_write_box_header(&out, kind ? HV_BOX_JPLH : HV_BOX_JP2C, 0);
            if (status == 0) status = hv_end_box(&out, start);
            check(status == 0, "container information fixture");
            if (status == 0) {
                box.type = kind ? HV_BOX_JCLX : HV_BOX_J2CX;
                box.payload = 8; box.end = out.size;
                const char *error = hv_rule_box_placed(out.data, &box, 0, &ipr, &at);
                rule(error, length == required ? NULL : kind ? "jlxi.length" : "j2ci.length",
                     "container information length");
                if (error) check(at == 8, "container information error offset");
            }
            hv_out_free(&out);
        }
    }
}

/* A number below n, from a fixed sequence. */
static unsigned draw(uint32_t *seed, unsigned n) {
    *seed = *seed * 1664525u + 1013904223u;
    return (*seed >> 16) % n;
}

/* The opacity channels of a layer against the signs of its codestreams, in
 * any number and at any place, compared with a channel by channel reading;
 * from the layer's own cdef and the default one. */
static void layer_opacity(void) {
    enum { STREAMS = 6, CHANNELS = 200, ROUNDS = 4000 };
    uint32_t seed = 1;
    int round;
    for (round = 0; round < ROUNDS; round++) {
        uint64_t words[STREAMS][HV_CHANNEL_WORDS(CHANNELS)] = {{0}};
        hv_channels streams[STREAMS];
        uint8_t creg[STREAMS * HV_CREG_ENTRY] = {0}, cdef[6 * 4];
        uint8_t is_signed[STREAMS * CHANNELS] = {0};
        hv_header layer, defaults, *with;
        hv_opacity opacity;
        size_t channels = 0, i, entries = 1 + draw(&seed, 4);
        unsigned largest = 0;
        int bad = 0;
        const char *want;
        for (i = 0; i < STREAMS; i++) {
            unsigned kind = draw(&seed, 4), c, count = 1 + draw(&seed, CHANNELS);
            streams[i].count = count;
            streams[i].mixed = kind > 1;
            streams[i].depth = kind == 1 ? 0x87 : 7;
            streams[i].is_signed = kind > 1 ? words[i] : NULL;
            for (c = 0; kind > 1 && c < count; c++)
                if (draw(&seed, 4) == 0) words[i][c / 64] |= (uint64_t)1 << (c % 64);
        }
        hv_header_init(&layer, HV_BOX_JPLH, 1);
        hv_header_init(&defaults, HV_BOX_JP2H, 1);
        for (i = 0; i < STREAMS; i++) {
            unsigned s = draw(&seed, STREAMS), c;
            creg[i * HV_CREG_ENTRY + 1] = (uint8_t)s;
            for (c = 0; c < streams[s].count; c++)
                is_signed[channels++] = streams[s].mixed ? words[s][c / 64] >> (c % 64) & 1
                                                         : streams[s].depth >> 7;
        }
        layer.creg = 1;
        hv_rule_creg_entries(&layer, creg, STREAMS);
        with = draw(&seed, 2) ? &layer : &defaults;
        with->cdef = 1;
        with->cdef_entries = cdef;
        with->cdef_count = entries;
        for (i = 0; i < entries; i++) {
            unsigned past = draw(&seed, 8) == 0, cn = draw(&seed, (unsigned)channels + past), typ = draw(&seed, 3);
            memset(cdef + 6 * i, 0, 6);
            cdef[6 * i] = (uint8_t)(cn >> 8); cdef[6 * i + 1] = (uint8_t)cn;
            cdef[6 * i + 3] = (uint8_t)typ;
            with->opacity |= typ == 1;
            with->premultiplied |= typ == 2;
            if (cn > largest) largest = cn;
            bad |= typ != 0 && cn < channels && is_signed[cn];
        }
        with->cdef_cn = largest;
        want = largest >= channels ? "cdef.channel" : bad ? "cdef.opacity-signed" : NULL;
        hv_rule_opacity(with, &opacity);
        rule(hv_rule_layer_channels(&layer, &defaults, &opacity, streams, STREAMS, 0,
                                    (hv_creg_map){0, 0}), want,
             "opacity channels of a layer");
    }
    {   /* The work of reading signs is bounded, as a verdict of its own. */
        hv_header h;
        hv_channels c;
        uint64_t signs[HV_CHANNEL_WORDS(2)] = {0}, work = 0;
        const uint8_t *kept = (const uint8_t *)(signs + 1);
        const uint8_t depths[2] = {7, 0x87};
        hv_header_init(&h, HV_BOX_JPCH, 1);
        h.ihdr = 1; h.image.nc = 2; h.image.bpc = 255;
        h.bpcc = 1;
        hv_rule_bpcc(&h, depths, 2);
        c = hv_rule_channels(&h, NULL);
        check(c.count == 2 && c.mixed, "two channels of their own signs");
        c.is_signed = signs;
        rule(hv_rule_channel_signs(&h, NULL, &c, &work, 100), NULL, "signs of two channels");
        check(signs[0] == 2 && work == 2, "the second is signed");
        check(kept[0] == 7 && kept[1] == 0x87, "their bit depths");
        work = (1u << 24) + 99;
        rule(hv_rule_channel_signs(&h, NULL, &c, &work, 100), "cdef.sign-limit",
             "signs past the limit");
    }
}

/* The opct of a layer against a channel by channel reading of its
 * codestreams (T.801 M.11.7.6), whose chroma-key values are right but for one
 * change in most rounds. */
static void layer_opct(void) {
    enum { STREAMS = 4, CHANNELS = 70, ROUNDS = 6000, LISTED = 3 };
    uint32_t seed = 3;
    unsigned seen[5] = {0};
    int round;
    for (round = 0; round < ROUNDS; round++) {
        uint64_t words[STREAMS][HV_CHANNEL_WORDS(CHANNELS)] = {{0}}, work = 0;
        hv_channels streams[STREAMS];
        uint8_t depths[STREAMS][CHANNELS], creg[LISTED * HV_CREG_ENTRY] = {0};
        uint8_t all[LISTED * CHANNELS], opct[2 + 5 * LISTED * CHANNELS + 1];
        unsigned listed = 1 + draw(&seed, LISTED), change = draw(&seed, 6), i, c, k, at = 2, at_last = 2;
        unsigned most = draw(&seed, 2) ? 2 : CHANNELS;
        size_t channels = 0, n;
        hv_header layer;
        const char *want = NULL, *names[5] = {NULL, "opct.channels", "opct.opacity-signed",
                                              "opct.length", "opct.padding"};
        for (i = 0; i < STREAMS; i++) {
            hv_header h;
            unsigned count = 1 + draw(&seed, most), alike = draw(&seed, 2);
            for (c = 0; c < count; c++)
                depths[i][c] = alike && c > 0 ? depths[i][0]
                                              : (uint8_t)(draw(&seed, 38) | draw(&seed, 2) << 7);
            hv_header_init(&h, HV_BOX_JPCH, 1);
            h.ihdr = 1; h.image.nc = count; h.image.bpc = alike ? depths[i][0] : 255;
            if (!alike) {
                h.bpcc = 1;
                hv_rule_bpcc(&h, depths[i], count);
            }
            streams[i] = hv_rule_channels(&h, NULL);
            check(streams[i].count == count && streams[i].mixed != (int)alike, "channels of a codestream");
            if (streams[i].mixed) {
                streams[i].is_signed = words[i];
                rule(hv_rule_channel_signs(&h, NULL, &streams[i], &work, 1000), NULL, "their depths");
            }
        }
        for (i = 0; i < listed; i++) {
            unsigned s = draw(&seed, STREAMS);
            creg[i * HV_CREG_ENTRY + 1] = (uint8_t)s;
            for (c = 0; c < streams[s].count; c++) all[channels++] = depths[s][c];
        }
        opct[0] = (uint8_t)draw(&seed, 3);
        n = 1;
        if (opct[0] == 2) {
            opct[1] = (uint8_t)channels;
            for (c = 0; c < channels; c++) {
                unsigned bits = (all[c] & 0x7Fu) + 1, bytes = (bits + 7) / 8;
                uint64_t v = 0;
                for (k = 0; k < bits; k++) v |= (uint64_t)draw(&seed, 2) << k;
                if (all[c] >> 7 && v >> (bits - 1)) v |= ~(uint64_t)0 << bits;
                at_last = at;
                for (k = bytes; k-- > 0; ) opct[at++] = (uint8_t)(v >> (8 * k));
            }
            n = at;
            c = (all[channels - 1] & 0x7Fu) + 1;
            if (change == 1) { opct[1]++; want = names[1]; }
            if (change == 2) { opct[n++] = 0; want = names[3]; }
            if (change == 3) { n--; want = names[3]; }
            if (change == 4 && c % 8 != 0) { opct[at_last] ^= 0x80; want = names[4]; }
            if (n - 2 < opct[1]) continue;      /* the box tree rejects it */
        } else {
            want = channels < 2 ? names[1] : all[channels - 1] >> 7 ? names[2] : NULL;
        }
        hv_header_init(&layer, HV_BOX_JPLH, 1);
        layer.creg = layer.opct = 1;
        hv_rule_creg_entries(&layer, creg, listed);
        hv_rule_opct(&layer, opct, n);
        rule(hv_rule_layer_channels(&layer, NULL, NULL, streams, STREAMS, 0, (hv_creg_map){0, 0}),
             want, "opct of a layer");
        for (i = 0; i < 5; i++) seen[i] += names[i] == want;
    }
    for (round = 0; round < 5; round++) check(seen[round] > 100, "each outcome of an opct");
}

int main(void) {
    container_information_lengths();
    siz_boundaries();
    rsiz_boundaries();
    tile_grid_limits();
    plt_boundaries();
    fragment_boundaries();
    url_boundaries();
    palette_boundaries();
    colour_boundaries();
    quantization_boundaries();
    icc_boundaries();
    effective_quantization();
    profile1_overrides();
    tile_packet_counts();
    progression_sampling();
    poc_coverage_rules();
    poc_coverage_work();
    main_poc_covers_all();
    channel_contexts();
    layer_opacity();
    layer_opct();
    if (!failures) puts("all rule boundaries passed");
    return failures != 0;
}
