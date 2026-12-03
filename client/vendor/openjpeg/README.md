# Vendored OpenJPEG

The JPEG 2000 library of [OpenJPEG](https://www.openjpeg.org/) 2.5.4,
released in September 2025: the decoder the client uses. It is kept here so
that the client, and its WebAssembly build, do not depend on whichever
OpenJPEG version a system packages.

- Source: <https://github.com/uclouvain/openjpeg>, tag `v2.5.4`, commit
  `6c4a29b00211eb0430fa0e5e890f1ce5c80f409f`.
- The 22 `.c` and 29 `.h` files are those of `src/lib/openjp2/` that upstream
  builds into `libopenjp2` without its JPIP option. The local callback fix below
  changes `openjpeg.c`; decoder performance changes are listed below.
- `opj_config.h` and `opj_config_private.h` are not upstream files: upstream
  generates them with CMake. They are written by hand here.
  The private configuration selects the Windows CRT aligned allocator on
  Windows and `posix_memalign` elsewhere. `opj_malloc.c` includes `<malloc.h>`
  for the Windows allocator declarations.
- `LICENSE` is from the upstream root. OpenJPEG is distributed under the
  2-clause BSD license.

The `esajpip_client_wasm` target compiles it for WebAssembly or native decoding
tests. The core `esajpip_client` target does not depend on it.
`opj_clock.c` is not compiled: the library does not call it, and it does not
build for WebAssembly.

## Decoder optimizations

Local changes touch `dwt.c`, `ht_dec.c`, `mct.c`, `mqc.c`, `mqc.h`,
`mqc_inl.h`, `openjpeg.c`, `opj_includes.h`, `sparse_array.c`, `t1.c`, `t2.c`, `tcd.c`, `tcd.h`,
`tgt.c`, and `thread.c` and add `wasm-dwt-simd.h`, `neon-dwt-simd.h`,
`simd_128.h`, and `decoder_header.h`.
`decoder_header.h` declares the scalar main-header coding accessor implemented
in `openjpeg.c`, avoiding a diagnostic codestream-info allocation.
`t1_cache.c` owns the bounded Tier-1 cache.
`decoder_workspace.c` owns its lifetime, the persistent thread pool, and up to
64 MiB of reusable aligned coefficient buffers. Its opaque local interface in
`decoder_workspace.h` keeps private codec and tile access inside OpenJPEG.
`tcd.c` splits the DC shift, rounding and clamping of decoded samples into row
bands on the decoder's thread pool and rounds irreversible samples with
WebAssembly SIMD, SSE2 or NEON, with the same results as `lrintf`.
It also splits reversible and irreversible MCT decoding across row bands on the
thread pool and processes only the decoded resolution width/height when
`resno_decoded` matches across components with equal row strides (custom MCT
still processes full `l_samples`). `mct.c` uses unaligned SSE/SSE2 loads and
stores in the inverse MCT kernels (allowing unaligned row/band offsets) and adds
AArch64 NEON and WebAssembly SIMD128 kernels alongside them while preserving
exact floating-point operation order.
For a supported whole-tile grayscale decode, the `gray8`, `gray8_compno`, and
`gray8_done` fields in `tcd.h` select caller-owned byte output. When irreversible
9/7 DWT reaches the final resolution level with `mct == 0`, 8-to-16-bit
precision, supported DC shift, `numres > 1`, even horizontal and vertical
origins (`h.cas == 0`, `v.cas == 0`), and `rw >= 12`, `rh >= 12`, `dwt.c` runs
a fused 2D horizontal+vertical pass across row bands (reading `tilec->data`
read-only, warming interior bands from a 4-row vertical halo, and packing 4-pair
batches directly into `gray8` with IEEE-754 round-to-nearest-even) without
writing intermediate horizontal floats back to the tile buffer or taking an
H-to-V thread barrier, and sets `gray8_done` so `opj_tcd_dc_level_shift_decode`
skips that component; reversible 5/3 DWT runs an analogous integer fused 2D
horizontal+vertical pass (`rw >= 2`, `rh >= 2`, 1-row vertical halo) and sets
`gray8_done`. Otherwise the DC shift packs that selected plane directly using
NEON, SSE2, or WebAssembly SIMD128 (for both reversible and irreversible
8-to-16-bit samples), bypassing integer writeback.
The buffer must remain writable through decode completion; see
`opj_decoder_gray8_output` in `decoder_workspace.h` for the lifetime contract.
For whole-tile reversible 5/3 transforms, `dwt.c` adds 128-bit SIMD horizontal
lifting (`opj_idwt53_h_cas0_to` on NEON, WebAssembly SIMD128, and SSE2),
wide-strip vertical lifting (`opj_idwt53_v_cas0_wide`, up to 64 columns per
pass to avoid power-of-two stride TLB/cache-line thrashing), a single
pre-allocated per-tile scratch buffer sliced across up to `num_workers + 1`
threads, and a 64K-sample minimum work threshold before dispatching worker jobs
(avoiding thread-pool overhead on small levels and multi-tile images).
`neon-dwt-simd.h` maps the DWT's SSE kernels to AArch64 NEON, as
`wasm-dwt-simd.h` does for WebAssembly; `simd_128.h` shares the 128-bit
SIMD helpers across `dwt.c`, `tcd.c`, `mct.c`, `t1.c`, and `sparse_array.c`;
and `dwt.c` transposes four rows at a time with SSE or NEON as it does with
WebAssembly SIMD.
For whole-tile irreversible 9/7 transforms with even origin (`cas == 0`,
dimension `>= 12`), `dwt.c` runs single-pass register-pipelined horizontal (4
rows with SIMD transpose, or 1 row scalar) and in-place vertical (32-column
strips with a 4-row L1 state window) lifting, keeping all four lifting steps in
registers/L1 without multi-pass sweeps over the full wavelet buffer.
For odd origins (`cas == 1`), vertical lifting still uses the 4-strip path and
`opj_v8dwt_interleave_h` uses unaligned 4x4 SIMD transposes regardless of
pointer alignment.
All paths preserve scalar tails and exact IEEE-754 floating-point operation
order; compile without fast-math or fused multiply-add (`-ffp-contract=off`).
For partial/region 9/7 decoding, `opj_v8dwt_interleave_partial_h` batches
multi-row reads into two sparse-array calls and `sparse_array.c` adds
power-of-two block coordinate shifts, literal 4- and 8-element copy/zero fast
paths, full-block uninitialized allocation when overwritten wholesale, and
portable 4x4 SIMD transpose paths (SSE2, NEON, WebAssembly SIMD128) for
column-major reads and writes.
`tgt.c` allocates each tag tree and its initial nodes together. Larger replacement
node arrays use separate allocations, with ordinary resize and destruction.
The decoder creates absent trees only when a packet header is nonempty. Existing
trees are still reset and resized for each tile; the encoder creates them eagerly.
`mqc.c`, `mqc.h` and `mqc_inl.h` use packed decoder states, single-shift `clz`
renormalization, and a 64-bit reservoir; PTERM checks reconcile buffered input
through `opj_mqc_dec_unread`.
`t1.c` caches the zero-coding orientation LUT across Tier-1 passes, uses the
branchless MQ path for uniform run-length decoding, adds a 4-column bulk-MPS
fast path for `T1_CTXNO_AGG` in cleanup passes when four consecutive columns
have zero flags and no renormalization is needed, runs single-threaded
codeblock decode jobs from the stack without per-block heap allocation,
dispatches multi-threaded Tier-1 decoding via a per-component descriptor array
and atomic work-stealing across up to `num_workers + 1` worker jobs (workers
claim the next codeblock in increasing resolution order, starting at resolution
0), avoids redundant `t1->data` zero-fills when reusing cached or
region-allocated buffers, fast-paths empty codeblocks (`opj_t1_cblk_is_empty`
skips allocation and sparse-array insertion during partial decoding, and zeroes
tile rectangles directly during whole-tile decoding without Tier-1 buffer clears
or dequantization), and vectorizes partial-decode 9/7 dequantization with NEON
and WebAssembly SIMD128 alongside SSE2. `ht_dec.c` adds a 4-byte fast path in
`frwd_read` when no unstuffing is pending and no byte is `0xFF`.
`thread.c` embeds job payloads directly inside queue nodes, tracks waiting
workers through an intrusive pool-level list (eliminating the pool's secondary
job and wait-node allocations; Win32 condition variables still use their own
internal wait list), and lets the coordinator run queued jobs while waiting or
under queue backpressure. Tier-1 isolates compressed input whenever any worker
exists, because the coordinator and that worker can decode adjacent blocks
together.
`t2.c` keeps its packet-header bit reader on the stack and defers tag trees
until a nonempty packet needs them.
The workspace binds its pool to a raw J2K decoder and drains and restores the
original pool before codec destruction. It stays active on the coordinator
through image and codec destruction so cached coefficient buffers are returned
to the workspace. Calls on one workspace must be serialized. Without an active
workspace, image allocation uses the ordinary aligned allocator.

## Updating

Keep local changes documented here. `openjpeg.c` uses exact-type callbacks
for the raw J2K decoder calls reached by `hvc_openjpeg_decode`: setup, header
read, codestream information, resolution/region selection, decode, end and destroy.
The J2K encoder setup, start, encode and end calls used by `client_image` have
the same adapters.
Each adapter converts the opaque handle through an ordinary C call instead
of calling a typed function through an incompatible function pointer. The
original dispatch triggers Clang function-type UBSan even on valid inputs.
JP2 and unused codec operations retain upstream dispatch and are not covered
by this fix. No sanitizer checks are disabled.

To change version, replace the files wholesale from a release tag, reapply or
retire the callback and decoder changes after testing, refresh `LICENSE`, and update the version in
the two configuration headers and the version, date and commit above. To check
a copy against an upstream checkout:

```sh
for f in client/vendor/openjpeg/*.[ch]; do
    case $f in */opj_config*.h|*/wasm-dwt-simd.h|*/neon-dwt-simd.h|*/simd_128.h|*/decoder_header.h|*/decoder_workspace.[ch]|*/t1_cache.[ch]) continue;; esac
    cmp $f /path/to/openjpeg/src/lib/openjp2/$(basename $f)
done
```

`NOTICES` preserves the leading copyright and license comments from the vendored
C sources and headers, together with `LICENSE`. Update it when updating the vendor
sources. The WASM web output includes it as `OpenJPEG-NOTICES.txt`.
