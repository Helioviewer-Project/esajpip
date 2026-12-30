#!/bin/sh
# Regenerates generated/ from the model in spec/: only the reader/writer
# types (the `pdus` list below) and what they depend on. A type the reader or
# writer needs must be added to `pdus`. The modules are those of spec/modules,
# in its order.
#
# By default this runs the Blood compiler in spec/asn1c/ (requires `blood` in
# PATH, or set ASN1C to a prebuilt asn1c binary). Pass --asn1scc (or set
# ASN1SCC) to run the upstream asn1scc oracle via Docker or .NET 10 instead.
#
# With --check it only compares: it fails if generated/ is not what the
# compiler makes of the model.

set -eu

check=0
backend=blood
if [ -n "${ASN1SCC:-}" ] || [ -n "${ASN1SCC_IMAGE:-}" ]; then
    backend=asn1scc
fi

for arg in "$@"; do
    case "$arg" in
        --check) check=1 ;;
        --blood) backend=blood ;;
        --asn1scc) backend=asn1scc ;;
        *) echo "usage: $0 [--check] [--blood | --asn1scc]" >&2; exit 2 ;;
    esac
done

repo=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
image=${ASN1SCC_IMAGE:-esajpip-asn1scc}
out=$repo/jpeg2000/generated
pdus=BoxHeader,MarkerCode,SegmentLength,SotSegment
pdus=$pdus,CodSegment,QcdSegment,SizFixed,Component,Zplt,Iplt,Rcom
# The bodies hv_rules.c reads one element at a time.
pdus=$pdus,Qcd,ComponentIndex,ComponentIndex-Wide,CocStyle,RgnStyle,PocChange,PocChange-Wide
pdus=$pdus,TlmHeader,Ttlm,Ttlm-Wide,Ptlm,Ptlm-Wide,Zplm,Zppm,Zppt,CrgEntry
# The served profile (layer 2) types the reader checks decoded values against.
pdus=$pdus,SizFixed-Profile,MainMarkerCode-Profile,TileMarkerCode-Profile
# JPX boxes.
pdus=$pdus,DataReferenceCount,UrlHeader,FragmentCount,Fragment
pdus=$pdus,RreqHeader,RreqStandardFeature,RreqVendorFeature,FeatureCount,NlstEntry
# The box tree rules (hv_rule_box_tree).
pdus=$pdus,UuidCount,UuidId,CrefType
# File Type box.
pdus=$pdus,FtypHeader,Brand
# JP2 header boxes, one box or entry at a time.
pdus=$pdus,Ihdr,BitDepth,ColrHeader,PclrCounts,CmapEntry,CdefCount,CdefEntry,Resolution
models=$(sed -e 's/#.*//' -e '/^[[:space:]]*$/d' "$repo/spec/modules")

temporary=$(mktemp -d "${TMPDIR:-/tmp}/hv-generated.XXXXXX")
trap 'rm -rf "$temporary"' EXIT
trap 'exit 1' HUP INT TERM

if [ "$backend" = blood ]; then
    if [ -n "${ASN1C:-}" ]; then
        asn1c_bin=$ASN1C
    else
        asn1c_bin=$temporary/asn1c
        (cd "$repo/spec/asn1c" && blood build asn1c.main -o "$asn1c_bin") > "$temporary/asn1c.log" 2>&1 ||
            { cat "$temporary/asn1c.log" >&2; exit 1; }
    fi
    "$asn1c_bin" emit-c "$repo/spec" "$temporary" "$pdus" > "$temporary/emit.log" 2>&1 ||
        { cat "$temporary/emit.log" >&2; exit 1; }
else
    files=
    for m in $models; do
        files="$files spec/$m.asn1 spec/$m.acn"
    done

    if [ -n "${ASN1SCC:-}" ]; then
        (cd "$repo" && $ASN1SCC -c -ACN --acn-v2 --field-prefix AUTO \
            -icdPdus "$pdus" -o "$temporary" $files) > "$temporary/asn1scc.log" 2>&1 ||
            { cat "$temporary/asn1scc.log" >&2; exit 1; }
    else
        docker run --rm -v "$repo:/project:ro" -v "$temporary:/output" -w /project \
            "$image" -c -ACN --acn-v2 --field-prefix AUTO -icdPdus "$pdus" \
            -o /output $files > "$temporary/asn1scc.log" 2>&1 ||
            { cat "$temporary/asn1scc.log" >&2; exit 1; }
    fi
fi

if [ "$check" = 1 ]; then
    mkdir "$temporary/generated"
    cp "$temporary"/*.[ch] "$temporary/generated"/
    if ! diff -r "$out" "$temporary/generated" > "$temporary/diff"; then
        echo "jpeg2000/generated differs from the model; run jpeg2000/generate.sh:" >&2
        head -40 "$temporary/diff" >&2
        exit 1
    fi
    echo "generated: jpeg2000/generated is up to date"
    exit 0
fi

mkdir -p "$out"
for f in "$out"/*.[ch]; do
    [ -e "$f" ] || continue
    [ -e "$temporary/$(basename "$f")" ] || rm -f "$f"
done
cp "$temporary"/*.[ch] "$out"/
echo "generated: $(ls "$out" | wc -l | tr -d ' ') files in jpeg2000/generated"
