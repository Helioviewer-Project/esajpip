/* crossfield.h — the cross-field rules listed at the end of each .asn1,
 * implemented once as a template (crossfield_impl.h) and instantiated for
 * both struct families the generator emits: the layer-1 types
 * (Jp2Family, TopBox, Codestream, ...) and the layer-2 types of a .jpx
 * (JpxFile_Profile, TopBox_Profile, Codestream_Profile, ...). A .jp2 at
 * layer 2 (Jp2File_Profile) has its own checker in crossfield.c, which
 * reuses the template's Codestream_Profile checker.
 *
 * Each checker returns NULL when every rule of the requested layer holds,
 * otherwise a short rule name (the same names the manifest uses). The two
 * layers share their common structural rules, while the profile adds server
 * restrictions and explicitly omits documented standard rules that esajpip
 * does not enforce. Layer 1 alone checks what layer 2 keeps opaque: the
 * JP2 header boxes and the box tree below the boxes the server walks
 * (crossfield.c), and it reads a JP2 file with T.800's boxes only
 * (Jp2File).
 */
#ifndef J2K_HARNESS_CROSSFIELD_H
#define J2K_HARNESS_CROSSFIELD_H

#include "jp2-boxes.h"       /* generated: adjust to the emitted header names */
#include "j2k-codestream.h"
#include "j2k-headers.h"
#include "jpeg2000/hv_rules.h"         /* ../../jpeg2000: the rules shared with the reader */

typedef enum { CF_STANDARD = 1, CF_PROFILE = 2 } cf_layer;
typedef enum { CF_JP2 = 1, CF_JPX = 2 } cf_kind;

/* SIZ as the rules see it (hv_rules.h), pointing into a decoded Siz (both
 * families: Siz_Profile is Siz). */
static inline hv_siz cf_siz_view(const Siz *s) {
    hv_siz v = { &s->fixed, s->components.arr, (size_t) s->components.nCount };
    return v;
}

/* Layer 1: a JPX file, decoded as Jp2Family, or a JP2 file, decoded as
 * Jp2File (the standard layer tells them apart by the ftyp brand:
 * hv_ftyp_is_jpx), each with the file's bytes, which the box tree rules
 * read (hv_rule_box_tree). */
const char *cf_check_jpx(const Jp2Family *file, const unsigned char *data, size_t len);
const char *cf_check_jp2(const Jp2File *file, const unsigned char *data, size_t len);

/* The multiple component transform of a codestream's main COD, 0 where the
 * CODs of its tiles all turn it off (-1 without a COD). */
int cf_mct(const Codestream *cs);

/* Layer-2 struct families. */
const char *cf_check_jp2_profile(const Jp2File_Profile *file);
const char *cf_check_jpx_profile(const JpxFile_Profile *file);

#endif
