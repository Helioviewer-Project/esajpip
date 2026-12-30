#!/bin/sh
# Regenerates j2k_wire/ from spec/ with the spec/asn1c Blood emitter.
# With --check it fails if the committed package differs from the output.
# ASN1C names an already built compiler.

set -eu

check=0
case "$#:${1:-}" in
    0:) ;;
    1:--check) check=1 ;;
    *) echo "usage: $0 [--check]" >&2; exit 2 ;;
esac

here=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
spec=$here/../spec
out=$here/j2k_wire

pdus=BoxHeader,FtypHeader,Brand,Ihdr,BitDepth,ColrHeader,PclrCounts
pdus=$pdus,CmapEntry,CdefCount,CdefEntry,Resolution
pdus=$pdus,RreqHeader,RreqStandardFeature,RreqVendorFeature,FeatureCount
pdus=$pdus,NlstEntry,UuidCount,UuidId,CrefType
pdus=$pdus,DataReferenceCount,UrlHeader,FragmentCount,Fragment
pdus=$pdus,MarkerCode,MainMarkerCode-Profile,TileMarkerCode-Profile
pdus=$pdus,SegmentLength,SizFixed,SizFixed-Profile,Component,CodSegment
pdus=$pdus,QcdSegment,Rcom,SotSegment,Zplt,Iplt

temporary=$(mktemp -d "${TMPDIR:-/tmp}/j2k-wire.XXXXXX")
trap 'rm -rf "$temporary"' EXIT
trap 'exit 1' HUP INT TERM

asn1c=${ASN1C:-}
if [ -z "$asn1c" ]; then
    asn1c=$temporary/asn1c
    (cd "$spec/asn1c" && blood build asn1c.main -o "$asn1c") > "$temporary/log" 2>&1 ||
        { cat "$temporary/log" >&2; exit 1; }
fi

stage=$temporary/j2k_wire
mkdir -p "$stage/src"
"$asn1c" emit-blood "$spec" "$stage" "$pdus"
sed 's/^const /priv const /' "$spec/harness/acn_maps.blood" > "$stage/src/acn_maps.blood"

if [ "$check" = 1 ]; then
    diff -ru "$out" "$stage" || {
        echo "$out is out of date; run $0" >&2
        exit 1
    }
    exit 0
fi

rm -rf "$out"
cp -R "$stage" "$out"
