#!/bin/sh
# check-model.sh: checks the model in spec/ against the code that restates
# it, then generates the complete model with spec/asn1c (Blood, default) or
# the pinned asn1scc Docker oracle (--asn1scc), builds it as strict C11 with
# AddressSanitizer and UndefinedBehaviorSanitizer, and runs the corpus
# harness, which fails on any vector whose label or reason is not the one
# its mutant expects, and then harness/writers.c, which labels the files
# jpeg2000's writer writes from the corpus (hv_rewrite, hv_transcode,
# hv_merge). Last, OpenJPEG's opj_decompress (on the host, or
# OPJ_DECOMPRESS) decodes every standard-valid vector, but those on a limit
# of OpenJPEG's the script lists.
#
#   [ASN1C=path] [OPJ_DECOMPRESS=path] spec/check-model.sh [--blood] [--vectors] [corpus-directory]
#   ASN1SCC_IMAGE=image [OPJ_DECOMPRESS=path] spec/check-model.sh --asn1scc [--vectors] [corpus-directory]
#   spec/check-model.sh --static
#
# The static checks (--static runs only these; they need sh, sed and awk):
#   * each box-type mapping function of harness/mapping.c keeps exactly
#     the TBox values of the CHOICEs it serves, and every `other`
#     alternative is MAPPING_OTHER_BOX, a type no mapping keeps;
#   * jpeg2000/hv_codes.h: every constant is written HV_<NAME> = 0x<hex> (but
#     the sizes listed below), and is the value the model states for the
#     field of that name;
#   * each marker-code value set selects exactly one field of its segment
#     SEQUENCE for every code in it;
#   * the ACN encodings the model restates (profile subtypes, the segment
#     and box wrappers) agree;
#   * SotSegment (jpeg2000-io.asn1) is TilePart's SOT but for Psot;
#   * the parts of Rreq that the reader and writer handle one at a time
#     (jpeg2000-io.asn1) are Rreq's: RreqHeader its ML, FUAM, DCM and NSF,
#     FeatureCount its NSF and NVF, and RreqStandardFeature and
#     RreqVendorFeature its StandardFeature and VendorFeature but for the
#     mask's size (deduced, not ML);
#   * PclrCounts (jpeg2000-io.asn1) is PclrHeader's NE and NPC, NPC
#     bounded as the depths' count;
#   * the profile limits restated in C: the tile-part limit
#     (HV_PROFILE_TILE_PARTS) and the dimension limit of the harness
#     (PROFILE_MAX_DIMENSION, against SizFixed-Profile).
# In --blood mode (default), jpeg2000/generate.sh --blood --check and the
# whole-file corpus both run the same spec/asn1c binary so that
# jpeg2000/generated and the corpus come from one compiler. In --asn1scc
# mode, Docker asn1scc is used as an oracle for the whole-file corpus only
# (jpeg2000/generated is checked in --blood mode). With --vectors, the run
# stops after vectors.c and the duplicate-name check (skipping writers.c and
# opj_decompress).
#
# Assumptions about the layout of the model files: a type assignment starts
# at the beginning of a line with its name, and an ACN type's `{` is on the
# line of its name.

set -eu

repo=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
image=${ASN1SCC_IMAGE:-esajpip-asn1scc}

usage() {
    echo "usage: $0 [--blood | --asn1scc] [--vectors] [corpus-directory]" >&2
    echo "       $0 --static" >&2
    exit 2
}

static=0
vectors_only=0
backend=blood
if [ -n "${ASN1SCC_IMAGE:-}" ]; then
    backend=asn1scc
fi

while [ "$#" -gt 0 ]; do
    case "$1" in
        --static) static=1; shift ;;
        --blood) backend=blood; shift ;;
        --asn1scc) backend=asn1scc; shift ;;
        --vectors) vectors_only=1; shift ;;
        -*) usage ;;
        *) break ;;
    esac
done
if [ "$static" = 1 ]; then
    [ "$#" -eq 0 ] || usage
fi
[ "$#" -le 1 ] || usage

temporary=$(mktemp -d "${TMPDIR:-/tmp}/esajpip-model.XXXXXX")
trap 'rm -rf "$temporary"' EXIT
trap 'exit 1' HUP INT TERM

modules=$(sed -e 's/#.*//' -e '/^[[:space:]]*$/d' "$repo/spec/modules")

fail() {
    echo "$*" >&2
    exit 1
}

# The ACN encoding of a type, on one line, without its name and comments:
# up to the `]` that closes its properties or, where it has children, the
# `}` that closes them.
acn_body() {
    awk -v name="$1" '
        function count(s, c,    t) { t = s; return gsub(c, "", t) }
        !on && ($1 == name || index($1, name "<") == 1) && $0 ~ /[[{<]/ { on = 1; first = 1 }
        on {
            line = $0
            sub(/--.*/, "", line)
            if (first) { sub("^[[:space:]]*" name, "", line); first = 0 }
            text = text " " line
            braces += count(line, "[{]") - count(line, "[}]")
            brackets += count(line, "[[]") - count(line, "[]]")
            if (line ~ /[{]/) opened = 1
            if (line ~ /[]]/) closed = 1
            if ((opened && braces == 0) || (!opened && closed && brackets == 0)) exit
        }
        END {
            gsub(/[[:space:]]+/, " ", text)
            sub(/^ /, "", text)
            sub(/ $/, "", text)
            print text
        }
    ' "$repo"/spec/*.acn
}

# The ASN.1 definition of a type, after `::=`, on one line without comments.
asn1_body() {
    awk -v name="$1" '
        function count(s, c,    t) { t = s; return gsub(c, "", t) }
        !on && $1 == name && $2 == "::=" { on = 1; first = 1 }
        on {
            line = $0
            sub(/--.*/, "", line)
            if (first) { sub("^[[:space:]]*" name "[[:space:]]*::=", "", line); first = 0 }
            text = text " " line
            depth += count(line, "[{(]") - count(line, "[})]")
            if (depth == 0) exit
        }
        END {
            gsub(/[[:space:]]+/, " ", text)
            sub(/^ /, "", text)
            sub(/ $/, "", text)
            print text
        }
    ' "$repo"/spec/*.asn1
}

# The present-when TBox values of a CHOICE's ACN encoding, one per line;
# `other` gives "other <value>".
choice_values() {
    acn_body "$1" | awk '{
        t = $0
        while (match(t, /[A-Za-z0-9]+ \[present-when tbox == [0-9]+/)) {
            m = substr(t, RSTART, RLENGTH)
            t = substr(t, RSTART + RLENGTH)
            split(m, w, " ")
            print (w[1] == "other" ? "other " : "") w[5]
        }
    }'
}

# ---------------------------------------------------------------------------
# Box-type mapping functions (harness/mapping.c) against the CHOICEs they
# serve: a box wrapper's TBox determinant names the function, its `payload`
# field the CHOICE.
# ---------------------------------------------------------------------------
mapping_c=$repo/spec/harness/mapping.c
other=$(sed -n 's/^#define MAPPING_OTHER_BOX \([0-9]*\)u.*/\1/p' "$repo/spec/harness/mapping.h")
abcd=$(( (97 << 24) | (98 << 16) | (99 << 8) | 100 ))
[ "$other" = "$abcd" ] ||
    fail "mapping.h: MAPPING_OTHER_BOX is not 'abcd' ($abcd)"
! grep -q "$other" "$mapping_c" ||
    fail "mapping.c: write MAPPING_OTHER_BOX, not its value"
: > "$temporary/served"
for type in $(sed -n 's/^\([A-Z][A-Za-z0-9-]*\)[[:space:]].*/\1/p' "$repo"/spec/*.acn); do
    function=$(acn_body "$type" |
        sed -n 's/.*mapping-function \([a-z0-9]*boxtype\)\].*/\1/p')
    [ -n "$function" ] || continue
    choice=$(asn1_body "$type" | sed -n 's/.*[{,] payload \([A-Za-z0-9-]*\).*/\1/p')
    [ -n "$choice" ] || fail "no payload CHOICE in $type"
    echo "$function $choice" >> "$temporary/served"
done
for choice in $(sed -n 's/^\([A-Z][A-Za-z0-9-]*\)[[:space:]]*<[A-Za-z-]*:tbox.*/\1/p' \
                    "$repo"/spec/*.acn); do
    grep -q " $choice\$" "$temporary/served" ||
        fail "no box wrapper with a box-type mapping function selects $choice"
    for value in $(choice_values "$choice" | sed -n 's/^other //p'); do
        [ "$value" = "$other" ] || fail "$choice: other is $value, not MAPPING_OTHER_BOX"
    done
done
for function in $(cut -d ' ' -f 1 "$temporary/served" | sort -u); do
    expected=$(for choice in $(sed -n "s/^$function //p" "$temporary/served"); do
                   choice_values "$choice"
               done | grep -v '^other ' | sort -u)
    mapped=$(awk -v f="$function" '
        index($0, "MAPPING_DECODE_NAME(" f ")(") > 0 { on = 1; next }
        on && /^}/ { exit }
        on && match($0, /case [0-9]+u:/) { print substr($0, RSTART + 5, RLENGTH - 7) }
    ' "$mapping_c" | sort -u)
    if [ "$expected" != "$mapped" ]; then
        echo "mapping.c: $function keeps other types than the CHOICEs it serves:" \
            $(sed -n "s/^$function //p" "$temporary/served") >&2
        exit 1
    fi
    ! printf '%s\n' "$mapped" | grep -qx "$other" ||
        fail "mapping.c: $function keeps MAPPING_OTHER_BOX"
done

# ---------------------------------------------------------------------------
# jpeg2000/hv_codes.h against the model: the values the model states for the
# field of the same name (`present-when` values, fixed INTEGER fields and
# marker termination patterns). The C names the model does not state are
# listed in `unmodeled`, the constants that are not codes in `sizes` (and
# HV_FIXED's HV_<type>_BYTES).
# ---------------------------------------------------------------------------
{
    sed -En 's/^[[:space:]]*([A-Za-z][A-Za-z0-9]*)[[:space:]]*\[present-when \(?(code|tbox) == ([0-9]+)[),].*/model \2 \1 \3 \3/p' \
        "$repo"/spec/*.acn
    sed -En 's/^[[:space:]]*([A-Za-z][A-Za-z0-9]*)[[:space:]]+INTEGER \(([0-9]+)\.\.([0-9]+)\).*/model code \1 \2 \3/p' \
        "$repo"/spec/*.asn1
    sed -En "s/^[[:space:]]*([A-Za-z][A-Za-z0-9]*)[[:space:]]*\[.*termination-pattern '(FF[0-9A-F]{2})'H.*/model code \1 0x\2 0x\2/p" \
        "$repo"/spec/*.acn
    sed 's/^/c /' "$repo/jpeg2000/hv_codes.h"
} | awk '
    function number(s,    n, i) {
        if (s !~ /^0x/)
            return s + 0
        n = 0
        for (i = 3; i <= length(s); i++)
            n = n * 16 + index("0123456789abcdef", tolower(substr(s, i, 1))) - 1
        return n
    }
    BEGIN {
        # Model field names that differ from the C name.
        alias["tilePart"] = "sot"; alias["sizCode"] = "siz"
        alias["segments"] = "eoc"  # a codestream ends at EOC
        alias["headers"] = "sod"   # a tile-part header ends at SOD
        # C names the model does not state.
        split("code:sop code:eph code:no_segment_first code:no_segment_last " \
              "tbox:comp tbox:drep tbox:j2cx tbox:ulst tbox:mdat tbox:cref tbox:opct " \
              "tbox:pxfm tbox:copt tbox:gtso tbox:jclx tbox:grp tbox:j2ci tbox:jlxi " \
              "tbox:inst " \
              "brand:jp2 brand:jpx brand:jpxb", u, " ")
        for (i in u)
            unmodeled[u[i]] = 1
        # Constants that are sizes, not codes: these, and HV_FIXED'"'"'s
        # HV_<type>_BYTES, which hv_reader.c checks against the model.
        split("BOX_HEADER BOX_HEADER_XL", s, " ")
        for (i in s)
            sizes[s[i]] = 1
    }
    $1 == "model" && $4 != $5 {
        next                # a range, not a fixed value
    }
    $1 == "model" {
        name = ($3 in alias) ? alias[$3] : tolower($3)
        k = $2 ":" name
        if (index(model[k] " ", " " number($4) " ") == 0)
            model[k] = model[k] " " number($4)
        next
    }
    {
        line = substr($0, 3)
        # Comments, which may span lines, and preprocessor lines.
        code = ""
        while (line != "") {
            if (comment) {
                if ((i = index(line, "*/")) == 0) { line = ""; break }
                line = substr(line, i + 2)
                comment = 0
            }
            if ((i = index(line, "/*")) == 0) { code = code line; break }
            code = code substr(line, 1, i - 1)
            line = substr(line, i + 2)
            comment = 1
        }
        if (code ~ /^[[:space:]]*#/)
            next
        while (match(code, /HV_[A-Za-z0-9_]+/)) {
            name = substr(code, RSTART + 3, RLENGTH - 3)
            code = substr(code, RSTART + RLENGTH)
            if ((name in sizes) || name ~ /_BYTES$/)
                continue
            if (!match(code, /^[[:space:]]*=[[:space:]]*0x[0-9A-Fa-f]+[[:space:]]*([,}]|$)/)) {
                print "hv_codes.h: HV_" name " is not written HV_" name " = 0x<hex>" > "/dev/stderr"
                bad = 1
                continue
            }
            value = substr(code, RSTART, RLENGTH)
            code = substr(code, RSTART + RLENGTH)
            sub(/^[[:space:]]*=[[:space:]]*/, "", value)
            sub(/[[:space:]]*[,}]?$/, "", value)
            kind = "code"
            if (name ~ /^BOX_/) { kind = "tbox"; name = substr(name, 5) }
            else if (name ~ /^BRAND_/) { kind = "brand"; name = substr(name, 7) }
            c[kind ":" tolower(name)] = number(value)
        }
    }
    END {
        for (k in c) {
            if (k in unmodeled) {
                if (k in model) { print "hv_codes.h: " k " is in the model" > "/dev/stderr"; bad = 1 }
                continue
            }
            if (!(k in model)) { print "hv_codes.h: " k " is not in the model" > "/dev/stderr"; bad = 1; continue }
            n = split(model[k], v, " ")
            for (i = 1; i <= n; i++)
                if (v[i] != c[k]) {
                    printf "hv_codes.h: %s is %d, the model has %d\n", k, c[k], v[i] > "/dev/stderr"
                    bad = 1
                }
        }
        for (k in unmodeled)
            if (!(k in c)) { print "check-model.sh: unmodeled " k " is not in hv_codes.h" > "/dev/stderr"; bad = 1 }
        exit bad
    }
' || fail "jpeg2000/hv_codes.h differs from the model"

# ---------------------------------------------------------------------------
# Marker-code value sets: every code of the set selects exactly one field of
# the segment SEQUENCE (present-when `code == N`, a field's range `code >=
# A and code <= B`, or the `other` field's range and exclusions); in a
# SEQUENCE without `other`, no field is for a code outside the set.
# ---------------------------------------------------------------------------
check_markers() {
    { asn1_body "$1"; acn_body "$2"; } | awk -v set="$1" -v sequence="$2" '
        NR == 1 {
            s = $0
            sub(/^[^(]*[(]/, "", s)
            sub(/[)][^)]*$/, "", s)
            n = split(s, alternative, "|")
            for (i = 1; i <= n; i++) {
                a = alternative[i]
                gsub(/[[:space:]]/, "", a)
                if (split(a, range, /\.\./) == 2) {
                    for (code = range[1] + 0; code <= range[2] + 0; code++) value[code] = 1
                } else {
                    value[a + 0] = 1
                }
            }
            next
        }
        {
            t = $0
            while (match(t, /present-when [(]?code == [0-9]+/)) {
                m = substr(t, RSTART, RLENGTH)
                t = substr(t, RSTART + RLENGTH)
                sub(/.*== /, "", m)
                explicit[m + 0]++
            }
            t = $0
            while (match(t, /present-when code >= [0-9]+ and code <= [0-9]+\]/)) {
                r = substr(t, RSTART, RLENGTH)
                t = substr(t, RSTART + RLENGTH)
                split(r, w, " ")
                ranges++
                range_low[ranges] = w[4] + 0
                range_high[ranges] = w[8] + 0
            }
            if (match($0, /code >= [0-9]+ and code <= [0-9]+ and ![(][^)]*[)]/)) {
                o = substr($0, RSTART, RLENGTH)
                split(o, w, " ")
                low = w[3] + 0
                high = w[7] + 0
                sub(/^[^!]*![(]/, "", o)
                while (match(o, /[0-9]+/)) {
                    excluded[substr(o, RSTART, RLENGTH) + 0] = 1
                    o = substr(o, RSTART + RLENGTH)
                }
                other = 1
            }
        }
        END {
            for (c in value) {
                code = c + 0
                selected = c in explicit ? explicit[c] : 0
                for (i = 1; i <= ranges; i++)
                    selected += code >= range_low[i] && code <= range_high[i]
                selected += other && code >= low && code <= high && !(c in excluded)
                if (selected != 1) {
                    printf "%s: code %d selects %d fields of %s\n", set, code, selected,
                           sequence > "/dev/stderr"
                    bad = 1
                }
            }
            for (i = 1; i <= ranges; i++)
                for (code = range_low[i]; code <= range_high[i]; code++)
                    if (!other && !(code in value)) {
                        printf "%s: a field of %s is for code %d, outside %s\n", sequence,
                               sequence, code, set > "/dev/stderr"
                        bad = 1
                    }
            for (c in explicit)
                if (!other && !(c in value)) {
                    printf "%s: a field of %s is for code %d, outside %s\n", sequence,
                           sequence, c + 0, set > "/dev/stderr"
                    bad = 1
                }
            exit bad
        }
    ' || fail "$1 and the fields of $2 disagree"
}
check_markers MainMarkerCode MainSegment
check_markers TileMarkerCode TileSegment
check_markers MainMarkerCode-Profile MainSegment-Profile
check_markers TileMarkerCode-Profile TileSegment-Profile

# ---------------------------------------------------------------------------
# Repeated encodings. ACN is not inherited through WITH COMPONENTS, so each
# profile subtype restates its base type's encoding, and the segment and
# box wrappers restate one layout; each group must agree. The box wrappers
# differ only in the name of their TBox determinant and its mapping
# function.
# ---------------------------------------------------------------------------
wrapper_body() {
    acn_body "$1" | awk '{
        t = $0
        if (match(t, / [A-Za-z0-9]+ BoxType \[/)) {
            d = substr(t, RSTART + 1, RLENGTH - 1)
            sub(/ .*/, "", d)
            gsub(" " d " ", " TYPE ", t)
            gsub("<" d ",", "<TYPE,", t)
        }
        gsub(/mapping-function [a-z0-9]*boxtype\]/, "mapping-function BOXTYPE]", t)
        print t
    }'
}
compare_group() {
    what=$1
    shift
    first=
    for type in "$@"; do
        case $what in
            acn) body=$(acn_body "$type") ;;
            wrapper) body=$(wrapper_body "$type") ;;
            asn1) body=$(asn1_body "$type") ;;
        esac
        [ -n "$body" ] || fail "check-model.sh: no $what definition of $type"
        if [ -z "$first" ]; then
            first=$body
            first_type=$type
        elif [ "$body" != "$first" ]; then
            fail "$what definition of $type differs from that of $first_type"
        fi
    done
}
compare_group acn Siz Siz-Profile
compare_group acn SizFixed SizFixed-Profile
compare_group acn Component Component-Profile
compare_group acn Cod Cod-Profile
compare_group acn Scod Scod-Profile
compare_group acn SizSegment SizSegment-Profile CodSegment CodSegment-Profile QcdSegment \
    PltSegment ComSegment
compare_group acn Codestream Codestream-Profile
compare_group acn TilePart TilePart-Profile
compare_group acn TilePartRest TilePartRest-Profile
compare_group acn MainMarkerCode TileMarkerCode MainMarkerCode-Profile TileMarkerCode-Profile \
    MarkerCode
compare_group acn Jp2Family Jp2File Jp2File-Profile JpxFile-Profile
compare_group acn Superbox Superbox-Profile Association Res Jp2Header
compare_group acn DataReferences DataReferences-Profile
compare_group acn TopPayload TopPayload-Profile
compare_group acn InnerPayload InnerPayload-Profile
compare_group acn DataEntryUrl DataEntryUrl-Profile
compare_group acn FragmentList FragmentList-Profile
compare_group wrapper TopBox InnerBox ResBox CgrpBox Jp2Box Jp2HeaderBox Jp2Box-Profile \
    TopBox-Profile InnerBox-Profile

# SOT: the reader's SotSegment has Psot as a field (0 is "to the EOC"), the
# whole-file TilePart as a determinant with a mapping function, and the
# tile-part after it. The other four fields agree.
tile_part=$(asn1_body TilePart)
sot=$(asn1_body SotSegment)
[ -n "$tile_part" ] && [ -n "$sot" ] ||
    fail "check-model.sh: no asn1 definition of TilePart or SotSegment"
[ "$(printf '%s\n' "$sot" | sed 's/ psot INTEGER ([^)]*),//')" = \
  "$(printf '%s\n' "$tile_part" | sed 's/, rest OCTET STRING (CONTAINING TilePartRest) }$/ }/')" ] ||
    fail "asn1 definition of SotSegment differs from TilePart but for Psot"
tile_part=$(acn_body TilePart)
sot=$(acn_body SotSegment)
[ -n "$tile_part" ] && [ -n "$sot" ] ||
    fail "check-model.sh: no acn definition of TilePart or SotSegment"
[ "$sot" = "$(printf '%s\n' "$tile_part" | sed -e 's/ psot INTEGER \[/ psot [/' \
    -e 's/, mapping-function psot\]/]/' -e 's/, rest \[size psot\] }$/ }/')" ] ||
    fail "acn definition of SotSegment differs from TilePart but for Psot"

# ---------------------------------------------------------------------------
# Rreq in parts (jpeg2000-io.asn1). The whole-file model's features take ML
# as an ACN parameter for the mask; the reader's copies have none, and their
# mask fills what the reader hands them (`size deduced`). Otherwise each
# part is encoded as that part of Rreq.
# ---------------------------------------------------------------------------
compare_feature() {
    whole=$(asn1_body "$1")
    copy=$(asn1_body "$2")
    [ -n "$whole" ] && [ -n "$copy" ] || fail "check-model.sh: no asn1 definition of $1 or $2"
    [ "$whole" = "$copy" ] || fail "asn1 definition of $2 differs from that of $1"
    whole=$(acn_body "$1" | sed -e 's/^<INTEGER:ml> //' -e 's/\[size ml\] }$/[size deduced] }/')
    copy=$(acn_body "$2")
    [ -n "$whole" ] && [ -n "$copy" ] || fail "check-model.sh: no acn definition of $1 or $2"
    [ "$whole" = "$copy" ] ||
        fail "acn definition of $2 differs from that of $1 (but for the mask's size ml)"
}
compare_feature StandardFeature RreqStandardFeature
compare_feature VendorFeature RreqVendorFeature
rreq=$(asn1_body Rreq)
header=$(asn1_body RreqHeader)
[ -n "$rreq" ] && [ -n "$header" ] ||
    fail "check-model.sh: no asn1 definition of Rreq or RreqHeader"
[ "$(printf '%s\n' "$header" | sed 's/, nsf FeatureCount }$//')" = \
  "$(printf '%s\n' "$rreq" | sed 's/, standard .*//')" ] ||
    fail "asn1 definition of RreqHeader differs from the head of Rreq (FUAM, DCM, then NSF)"
count=$(acn_body FeatureCount)
rreq=$(acn_body Rreq)
header=$(acn_body RreqHeader)
[ -n "$count" ] && [ -n "$rreq" ] && [ -n "$header" ] ||
    fail "check-model.sh: no acn definition of FeatureCount, Rreq or RreqHeader"
[ "$(printf '%s\n' "$header" | sed 's/, nsf \[\] }$//')" = \
  "$(printf '%s\n' "$rreq" | sed 's/, nsf .*//')" ] ||
    fail "acn definition of RreqHeader differs from the head of Rreq (ML, FUAM, DCM, then NSF)"
case $rreq in
    *", nsf INTEGER $count, standard "*", nvf INTEGER $count, vendor "*) ;;
    *) fail "acn definition of FeatureCount differs from that of Rreq's NSF or NVF" ;;
esac

# PclrHeader in parts: PclrCounts is its NE and NPC; the depths follow.
pclr=$(asn1_body PclrHeader)
counts=$(asn1_body PclrCounts)
[ -n "$pclr" ] && [ -n "$counts" ] ||
    fail "check-model.sh: no asn1 definition of PclrHeader or PclrCounts"
[ "$counts" = "$(printf '%s\n' "$pclr" |
    sed 's/ depths SEQUENCE (SIZE (\([0-9.]*\))) OF BitDepth }$/ npc INTEGER (\1) }/')" ] ||
    fail "asn1 definition of PclrCounts differs from PclrHeader's NE and depth count"
pclr=$(acn_body PclrHeader)
counts=$(acn_body PclrCounts)
[ -n "$pclr" ] && [ -n "$counts" ] ||
    fail "check-model.sh: no acn definition of PclrHeader or PclrCounts"
[ "$counts" = "$(printf '%s\n' "$pclr" |
    sed -e 's/, npc INTEGER \[/, npc [/' -e 's/, depths \[size npc\] }$/ }/')" ] ||
    fail "acn definition of PclrCounts differs from PclrHeader's NE and NPC"

# ---------------------------------------------------------------------------
# Profile limits restated in C.
# ---------------------------------------------------------------------------
# The tile-part limit: TilePart-Profile and HV_PROFILE_TILE_PARTS.
tile_part=$(asn1_body TilePart-Profile)
tnsot=$(printf '%s\n' "$tile_part" | sed -n 's/.* tnsot INTEGER (0\.\.\([0-9]*\)).*/\1/p')
tpsot=$(printf '%s\n' "$tile_part" | sed -n 's/.* tpsot INTEGER (0\.\.\([0-9]*\)).*/\1/p')
limit=$(sed -n 's/.*HV_PROFILE_TILE_PARTS = \([0-9]*\).*/\1/p' "$repo/jpeg2000/hv_rules.h")
if [ -z "$tnsot" ] || [ -z "$tpsot" ] || [ "$tnsot" != "$limit" ] ||
   [ "$((tpsot + 1))" != "$limit" ]; then
    fail "tile-part limit: TilePart-Profile tpsot 0..$tpsot, tnsot 0..$tnsot;" \
        "HV_PROFILE_TILE_PARTS $limit"
fi
# The dimension limit: SizFixed-Profile and the harness's PROFILE_MAX_DIMENSION.
siz=$(asn1_body SizFixed-Profile)
xsiz=$(printf '%s\n' "$siz" | sed -n 's/.* xsiz (1\.\.\([0-9]*\)).*/\1/p')
ysiz=$(printf '%s\n' "$siz" | sed -n 's/.* ysiz (1\.\.\([0-9]*\)).*/\1/p')
dimension=$(sed -n 's/^#define PROFILE_MAX_DIMENSION \([0-9]*\)u.*/\1/p' \
    "$repo/spec/harness/vectors.c")
if [ -z "$xsiz" ] || [ "$xsiz" != "$ysiz" ] || [ "$xsiz" != "$dimension" ]; then
    fail "dimension limit: SizFixed-Profile xsiz 1..$xsiz, ysiz 1..$ysiz;" \
        "PROFILE_MAX_DIMENSION $dimension"
fi

echo "model: static checks passed"
[ "$static" = 0 ] || exit 0

# ---------------------------------------------------------------------------
# The compiler.
# ---------------------------------------------------------------------------
generated=$temporary/generated
mkdir "$generated"
if [ "$#" -eq 1 ]; then
    corpus=$1
    mkdir -p "$corpus"
    if [ -n "$(ls -A "$corpus")" ]; then
        echo "corpus directory is not empty: $corpus" >&2
        exit 2
    fi
    corpus=$(CDPATH= cd -- "$corpus" && pwd)
else
    corpus=$temporary/corpus
    mkdir "$corpus"
fi

if [ "$backend" = blood ]; then
    if [ -n "${ASN1C:-}" ]; then
        asn1c_bin=$ASN1C
    else
        asn1c_bin=$temporary/asn1c
        (cd "$repo/spec/asn1c" && blood build asn1c.main -o "$asn1c_bin") > "$temporary/asn1c.log" 2>&1 ||
            { cat "$temporary/asn1c.log" >&2; exit 1; }
    fi
    "$asn1c_bin" check "$repo/spec"
    # jpeg2000/generated and experimental/hv_walk_blood/j2k_wire must match this compiler.
    ASN1C=$asn1c_bin sh "$repo/jpeg2000/generate.sh" --blood --check
    if [ -x "$repo/experimental/hv_walk_blood/generate.sh" ] || [ -f "$repo/experimental/hv_walk_blood/generate.sh" ]; then
        ASN1C=$asn1c_bin sh "$repo/experimental/hv_walk_blood/generate.sh" --check
    fi
    "$asn1c_bin" emit-c-all "$repo/spec" "$generated"

    cc -std=c11 -pedantic-errors -Wall -Wextra -Werror \
        -O1 -g -fsanitize=address,undefined -I"$generated" -I"$repo" \
        "$repo/spec/harness/vectors.c" \
        "$repo/spec/harness/label.c" \
        "$repo/spec/harness/crossfield.c" \
        "$repo/spec/harness/mapping.c" \
        "$repo/jpeg2000/hv_rules.c" \
        "$repo/jpeg2000/hv_mapping.c" \
        "$generated"/*.c \
        -o "$temporary/vectors"
    "$temporary/vectors" "$corpus"

    # Also verify the Blood backend (`emit-blood-all`) builds lint-clean and
    # round-trips every valid vector in the generated corpus.
    blood_gen=$temporary/blood-generated
    mkdir "$blood_gen"
    "$asn1c_bin" emit-blood-all "$repo/spec" "$blood_gen"
    cp "$repo/spec/harness/acn_maps.blood" "$blood_gen/src/acn_maps.blood"
    printf '{"affine": ["j2k_wire.BitReader"]}\n' > "$blood_gen/blood-lint.json"
    (cd "$blood_gen" && blood check && blood lint) || fail "emit-blood-all failed check/lint"
    cat > "$blood_gen/src/corpus_verify_tests.blood" <<EOF_BLOOD_TEST
namespace j2k_wire

priv fn be32(b: [u8], off: u64) -> u64 {
    (b[off].to_u64() << 24) | (b[off + 1].to_u64() << 16) | (b[off + 2].to_u64() << 8) | b[off + 3].to_u64()
}

priv fn detect_std_jpx(data: [u8], kind: str) -> bool {
    let ext_jpx = kind == "jpx"
    if data.len() < 12 { return ext_jpx }
    if be32(data, 0) != 12 || be32(data, 4) != 0x6A502020 || be32(data, 8) != 0x0D0A870A { return ext_jpx }
    if data.len() < 20 { return ext_jpx }
    let l1 = be32(data, 12)
    let t1 = be32(data, 16)
    if t1 != 0x66747970 || l1 < 20 || l1 > data.len() - 12 || ((l1 - 8) % 4) != 0 { return ext_jpx }
    be32(data, 20) == 0x6A707820
}

test "emitted Blood codecs round-trip all valid corpus vectors" {
    provide { std.sys.Host } {
        let dir = "$corpus"
        let manifest = std.sys.Fs.read_text(std.path.join(dir, "manifest.tsv"))?
        let lines = manifest.lines()
        let count: u64 = 0
        let rt: u64 = 0
        for idx in 1..lines.len() {
            let line = lines[idx].trim()
            if line.is_empty() { continue }
            let cols = line.split("\t")
            let name = cols[0]
            let kind = cols[1]
            let std_label = cols[2]
            let prof_label = cols[3]
            let data = std.sys.Fs.read(std.path.join(dir, name))?
            if std_label == "valid" {
                let r = BitReader.from_slice(data.view_of())
                if detect_std_jpx(data.view_of(), kind) {
                    let v = Jp2Family_decode(mut r)?
                    let w = BitWriter.with_capacity(data.len())
                    Jp2Family_encode(v, mut w, CheckMode.Check)?
                    let re = BitWriter.into_bytes(move w)
                    let r2 = BitReader.from_slice(re.view_of())
                    assert Jp2Family_decode(mut r2)? == v
                } else {
                    let v = Jp2File_decode(mut r)?
                    let w = BitWriter.with_capacity(data.len())
                    Jp2File_encode(v, mut w, CheckMode.Check)?
                    let re = BitWriter.into_bytes(move w)
                    let r2 = BitReader.from_slice(re.view_of())
                    assert Jp2File_decode(mut r2)? == v
                }
                rt += 1
            }
            if prof_label == "valid" {
                let r = BitReader.from_slice(data.view_of())
                if kind == "jpx" {
                    let v = JpxFile_Profile_decode(mut r)?
                    let w = BitWriter.with_capacity(data.len())
                    JpxFile_Profile_encode(v, mut w, CheckMode.Check)?
                    let re = BitWriter.into_bytes(move w)
                    let r2 = BitReader.from_slice(re.view_of())
                    assert JpxFile_Profile_decode(mut r2)? == v
                } else {
                    let v = Jp2File_Profile_decode(mut r)?
                    let w = BitWriter.with_capacity(data.len())
                    Jp2File_Profile_encode(v, mut w, CheckMode.Check)?
                    let re = BitWriter.into_bytes(move w)
                    let r2 = BitReader.from_slice(re.view_of())
                    assert Jp2File_Profile_decode(mut r2)? == v
                }
                rt += 1
            }
            count += 1
        }
        assert count > 0 && rt > 0
    }
}
EOF_BLOOD_TEST
    (cd "$blood_gen" && blood test) || fail "emit-blood-all corpus verification failed"
    echo "model: emitted Blood package checks, lints, and round-trips corpus cleanly"

    if [ "$vectors_only" = 0 ]; then
        cc -std=c11 -pedantic-errors -Wall -Wextra -Werror \
            -O1 -g -fsanitize=address,undefined -I"$generated" -I"$repo" \
            "$repo/spec/harness/writers.c" \
            "$repo/spec/harness/label.c" \
            "$repo/spec/harness/crossfield.c" \
            "$repo/spec/harness/mapping.c" \
            "$repo/jpeg2000/hv_error.c" \
            "$repo/jpeg2000/hv_geometry.c" "$repo/jpeg2000/hv_mapping.c" \
            "$repo/jpeg2000/hv_reader.c" "$repo/jpeg2000/hv_rewrite.c" \
            "$repo/jpeg2000/hv_rules.c" "$repo/jpeg2000/hv_served.c" \
            "$repo/jpeg2000/hv_writer.c" \
            "$repo/transcode/transcode_file.c" \
            "$repo/transcode/transcode.c" \
            "$repo/transcode/tier2.c" \
            "$repo/merge/merge.c" \
            "$generated"/*.c \
            -o "$temporary/writers"
        "$temporary/writers" "$corpus"
    fi
else
    files=
    for m in $modules; do
        files="$files /project/spec/$m.asn1 /project/spec/$m.acn"
    done
    docker run --rm \
        -v "$repo:/project:ro" \
        -v "$generated:/output" \
        "$image" \
        -c -ACN --acn-v2 --field-prefix AUTO -o /output $files

    docker run --rm --entrypoint sh \
        -v "$repo:/project:ro" \
        -v "$generated:/generated" \
        -v "$corpus:/corpus" \
        -e "VECTORS_ONLY=$vectors_only" \
        "$image" -c '
            set -eu
            cc -std=c11 -pedantic-errors -Wall -Wextra -Werror \
                -O1 -g -fsanitize=address,undefined -I/generated -I/project \
                /project/spec/harness/vectors.c \
                /project/spec/harness/label.c \
                /project/spec/harness/crossfield.c \
                /project/spec/harness/mapping.c \
                /project/jpeg2000/hv_rules.c \
                /project/jpeg2000/hv_mapping.c \
                /generated/*.c \
                -o /tmp/vectors
            /tmp/vectors /corpus
            if [ "$VECTORS_ONLY" = 0 ]; then
                cc -std=c11 -pedantic-errors -Wall -Wextra -Werror \
                    -O1 -g -fsanitize=address,undefined -I/generated -I/project \
                    /project/spec/harness/writers.c \
                    /project/spec/harness/label.c \
                    /project/spec/harness/crossfield.c \
                    /project/spec/harness/mapping.c \
                    /project/jpeg2000/hv_error.c \
                    /project/jpeg2000/hv_geometry.c /project/jpeg2000/hv_mapping.c \
                    /project/jpeg2000/hv_reader.c /project/jpeg2000/hv_rewrite.c \
                    /project/jpeg2000/hv_rules.c /project/jpeg2000/hv_served.c \
                    /project/jpeg2000/hv_writer.c \
                    /project/transcode/transcode_file.c \
                    /project/transcode/transcode.c \
                    /project/transcode/tier2.c \
                    /project/merge/merge.c \
                    /generated/*.c \
                    -o /tmp/writers
                /tmp/writers /corpus
            fi
        '
fi

duplicates=$(cut -f1 "$corpus/manifest.tsv" | sort | uniq -d)
if [ -n "$duplicates" ]; then
    echo "duplicate vector names:" >&2
    echo "$duplicates" >&2
    exit 1
fi

if [ "$vectors_only" = 1 ]; then
    echo "model: generated C compiles cleanly as strict C11"
    echo "model: corpus labels and reasons agree with all mutant expectations"
    if [ "$#" -eq 1 ]; then
        echo "model: corpus retained in $corpus"
    fi
    exit 0
fi

# ---------------------------------------------------------------------------
# OpenJPEG (opj_decompress, or OPJ_DECOMPRESS): every standard-valid vector
# decodes, but those on a limit of OpenJPEG's that the standard does not
# set, each listed by its vectors (name patterns, `|` between them), the
# error OpenJPEG gives and what the standard says. A listed limit that no
# vector reaches is an error too, so the list stays what OpenJPEG does.
# ---------------------------------------------------------------------------
opj=${OPJ_DECOMPRESS:-opj_decompress}
command -v "$opj" > /dev/null 2>&1 ||
    fail "OpenJPEG's opj_decompress not found; set OPJ_DECOMPRESS to it"
# The ppm.index-112 pair has the same empty tile data as the existing
# main.packet-headers-moved-48 control (only Zppm differs). OpenJPEG accepts
# the gap but rejects the empty tile, so both reach the same listed limit.
limits=$(cat << 'EOF_LIMITS'
*rule-siz.xsiz-52.*	Image coordinates above INT_MAX	coordinates to INT_MAX; Xsiz is up to 2^32 - 1 (Table A.9)
*rule-codestream.packet-count-29.*	Integer overflow	fewer than 2^32 packets; T.800 sets no limit
*rule-main.packet-headers-moved-48.*|*rule-tile.packed-headers-91.*|jp2-rule-ppm.index-112.jp2|jpx-embedded-rule-ppm.index-112.jpx|*rule-ppt.packet-headers-192.*	Failed to decode tile	a tile without data, its packet headers in PPM or PPT (A.7.4, A.7.5)
*rule-codestream.eph-153.*|*rule-codestream.eph-160.*|*rule-codestream.eph-165.*	Not enough space for required EPH marker	a tile whose last packet is cut short (B.11)
*rule-sop.length-175.*|*rule-sop.length-176.*|*rule-sop.length-177.*|*rule-sop.length-178.*	segment too long	a tile cut in its last SOP (B.11)
*tile-unknown.*|*tile-ff30.*|*code-*-65392.*	Not sure how that happened|Sot length is less than	an unknown marker segment, or 0xFF30 to 0xFF3F, in a tile-part header, which a decoder skips (A.1, A.1.3)
*jpx.no-jp2h-52.jpx|*jp2h.position-55.jpx	JP2H box missing	a jp2h before the codestreams; T.801 M.11.5 lets a JPX file omit it or place it anywhere at the top level
jpx-embedded-header-jpx.cdef-colour-197.jpx	Need to read a PCLR box before the CMAP box	JP2-only component mapping; T.801 M.11.6 permits direct channel mapping without a palette
jpx-embedded-header-opct.default-cdef-256.jpx	Invalid component index	no compositing layers; T.801 M.11.7 ignores the default cdef of a layer with an opct
jpx-embedded-header-jpch.bpcc-286.jpx|jpx-embedded-header-jpch.bpcc-cdef-290.jpx|jpx-embedded-header-jplh.opct-296.jpx|jpx-embedded-header-opct.chroma-key-305.jpx	Error generating raw or yuv file	decoded, but components of different depths in a raw file; T.800 I.5.3.2 allows them
jpx-linked*.jpx|jpx-graph-*.jpx	Expected a SOC marker	no Fragment Table boxes (T.801 M.11.3)
EOF_LIMITS
)
opj_dir=$temporary/openjpeg
mkdir "$opj_dir"
: > "$opj_dir/used"
opj_failed=0
for name in $(awk -F '\t' 'NR > 1 && $3 == "valid" { print $1 }' "$corpus/manifest.tsv"); do
    cp "$corpus/$name" "$opj_dir/in.jp2"
    if out=$("$opj" -i "$opj_dir/in.jp2" -o "$opj_dir/out.raw" 2>&1) &&
        ! printf '%s\n' "$out" | grep -q 'ERROR'; then
        rm -f "$opj_dir/out.raw"
        continue
    fi
    rm -f "$opj_dir/out.raw"
    error=$(printf '%s\n' "$out" | grep 'ERROR' | tr '\n' ' ')
    listed=
    while IFS='	' read -r patterns messages why; do
        [ -n "$patterns" ] || continue
        matched=
        for pattern in $(printf '%s\n' "$patterns" | tr '|' ' '); do
            case $name in
                $pattern) matched=1 ;;
            esac
        done
        [ -n "$matched" ] || continue
        old_ifs=$IFS
        IFS='|'
        for message in $messages; do
            case $error in
                *"$message"*) listed=$patterns ;;
            esac
        done
        IFS=$old_ifs
        [ -z "$listed" ] || break
    done << EOF_ROWS
$limits
EOF_ROWS
    if [ -n "$listed" ]; then
        echo "$listed" >> "$opj_dir/used"
    else
        echo "OpenJPEG rejects standard-valid $name: $error" >&2
        opj_failed=1
    fi
done
while IFS='	' read -r patterns messages why; do
    [ -n "$patterns" ] || continue
    grep -qxF -- "$patterns" "$opj_dir/used" ||
        { echo "OpenJPEG limit no vector reaches: $patterns ($why)" >&2; opj_failed=1; }
done << EOF_ROWS
$limits
EOF_ROWS
[ "$opj_failed" = 0 ] || exit 1

echo "model: generated C compiles cleanly as strict C11"
echo "model: corpus labels and reasons agree with all mutant expectations"
echo "model: the files lib writes from the corpus have the labels expected"
echo "model: OpenJPEG decodes every standard-valid vector but on its listed limits"
if [ "$#" -eq 1 ]; then
    echo "model: corpus retained in $corpus"
fi
