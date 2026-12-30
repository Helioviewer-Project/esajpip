#!/usr/bin/env python3
"""Independent byte-level cases for the standards review's confirmed defects."""

import struct
import subprocess
import sys
from pathlib import Path

walk, merge, transcode = sys.argv[1:4]
repo, work = map(Path, sys.argv[4:6])
work.mkdir(parents=True, exist_ok=True)
failures = []
checks = 0


def box(kind, payload):
    return struct.pack('>I4s', len(payload) + 8, kind) + payload


def boxes(data):
    pos = 0
    while pos < len(data):
        size, kind = struct.unpack_from('>I4s', data, pos)
        assert size >= 8 and pos + size <= len(data)
        yield kind, data[pos + 8:pos + size]
        pos += size


def change_box(data, kind, payload):
    return b''.join(box(t, payload if t == kind else p) for t, p in boxes(data))


def payload(data, kind):
    return next(p for t, p in boxes(data) if t == kind)


def run(command):
    return subprocess.run(command, capture_output=True, text=True, timeout=30)


def check(ok, message):
    global checks
    checks += 1
    if not ok:
        failures.append(message)


def read(name, data, reason=None, flags=()):
    path = work / name
    path.write_bytes(data)
    result = run([walk, *flags, str(path)])
    check(result.returncode == (1 if reason else 0) and
          (reason is None or reason in result.stdout + result.stderr),
          f'{name}: expected {reason or "accepted"}, got {result.stdout}{result.stderr}')
    return path


base = (repo / 'tests/vectors/j2k/jp2.jp2').read_bytes()
# Header inspection treats JPX-only bodies as opaque in a JP2 container.
read('opaque-header-extension.jp2', base + box(b'asoc', b'x'), flags=('-H',))

cs = payload(base, b'jp2c')
sot = cs.index(b'\xff\x90')
part = cs[sot:-2]

# B.11 and Table A.5: all tiles must be represented and addressable.
for name, xsiz, ysiz, xtsiz, ytsiz, reason in (
        ('missing-horizontal-tile.jp2', 8, 4, 4, 4, 'codestream.tile-count'),
        ('missing-vertical-tile.jp2', 4, 8, 4, 4, 'codestream.tile-count'),
        ('65536-tiles.jp2', 256, 256, 1, 1, 'siz.tile-count'),
        ('huge-grid.jp2', 0xffffffff, 0xffffffff, 1, 1, 'siz.tile-count')):
    changed = bytearray(cs)
    struct.pack_into('>II', changed, 8, xsiz, ysiz)
    struct.pack_into('>II', changed, 24, xtsiz, ytsiz)
    ihdr = bytearray(payload(payload(base, b'jp2h'), b'ihdr'))
    struct.pack_into('>II', ihdr, 0, ysiz, xsiz)
    header = change_box(payload(base, b'jp2h'), b'ihdr', ihdr)
    candidate = change_box(change_box(base, b'jp2h', header), b'jp2c', changed)
    read(name, candidate, reason)
    if name == 'missing-horizontal-tile.jp2':
        second = bytearray(part)
        struct.pack_into('>H', second, 4, 1)
        complete = bytes(changed[:sot]) + part + second + b'\xff\xd9'
        read('complete-two-tiles.jp2', change_box(candidate, b'jp2c', complete))
        repeated = bytes(changed[:sot]) + part + part + b'\xff\xd9'
        read('repeated-tile-is-not-coverage.jp2', change_box(candidate, b'jp2c', repeated),
             'sot.tpsot-sequence')

# A.7.1--A.7.5: gaps are allowed, duplicates are not. The bytes after Z
# remain unchanged; the payload lengths and packed-header coverage are exact.
psot = len(part)
for z in (1, 7, 255):
    tlm = b'\xff\x55' + struct.pack('>HBBH', 6, z, 0, psot)
    plm = b'\xff\x57' + struct.pack('>HBB', 5, z, 1) + b'\x01'
    for marker, segment, reason in (('tlm', tlm, 'tlm.index'),
                                     ('plm', plm, 'plm.index')):
        read(f'{marker}-gap-{z}.j2k', cs[:sot] + segment + cs[sot:])
        read(f'{marker}-duplicate-{z}.j2k', cs[:sot] + segment * 2 + cs[sot:], reason)
    changed = bytearray(cs)
    changed[cs.index(b'\xff\x58') + 4] = z
    read(f'plt-gap-{z}.j2k', changed)
    read(f'plt-profile-{z}.jp2', change_box(base, b'jp2c', changed),
         'plt.zplt-sequence', ('-P',))

# With a packed empty header, the tile data are empty and its PLT length zero.
packed_part = bytearray(part[:-1])
plt = packed_part.index(b'\xff\x58')
packed_part[plt + 5] = 0
struct.pack_into('>I', packed_part, 6, len(packed_part))
ppm = b'\xff\x60\x00\x08\xff\x00\x00\x00\x01\x00'
read('ppm-gap-255.j2k', cs[:sot] + ppm + packed_part + b'\xff\xd9')
read('ppm-duplicate.j2k', cs[:sot] + ppm * 2 + packed_part + b'\xff\xd9', 'ppm.index')
ppt = b'\xff\x61\x00\x04\xff\x00'
ppt_part = packed_part[:-2] + ppt + b'\xff\x93'
ppt_part = bytearray(ppt_part)
struct.pack_into('>I', ppt_part, 6, len(ppt_part))
read('ppt-gap-255.j2k', cs[:sot] + ppt_part + b'\xff\xd9')
duplicate = bytearray(ppt_part[:-2] + ppt + b'\xff\x93')
struct.pack_into('>I', duplicate, 6, len(duplicate))
read('ppt-duplicate.j2k', cs[:sot] + duplicate + b'\xff\xd9', 'ppt.index')

# Main-header series are traversed by index, despite physical permutation
# and a large gap. Explicit TLM tile IDs distinguish the two entries.
two_main = bytearray(cs[:sot])
struct.pack_into('>I', two_main, 8, 8)
second_part = bytearray(part)
struct.pack_into('>H', second_part, 4, 1)
tlm_low = b'\xff\x55' + struct.pack('>HBBBH', 7, 1, 0x10, 0, len(part))
tlm_high = b'\xff\x55' + struct.pack('>HBBBH', 7, 255, 0x10, 1, len(part))
read('tlm-permuted-gap.j2k', two_main + tlm_high + tlm_low + part + second_part + b'\xff\xd9')
ppm_low = b'\xff\x60\x00\x08\x01\x00\x00\x00\x01\x00'
packed_second = bytearray(packed_part)
struct.pack_into('>H', packed_second, 4, 1)
read('ppm-permuted-gap.j2k', two_main + ppm + ppm_low + packed_part + packed_second + b'\xff\xd9')
plm_low = b'\xff\x57\x00\x04\x01\x01'
plm_high = b'\xff\x57\x00\x04\xff\x01'
read('plm-permuted-gap.j2k', cs[:sot] + plm_high + plm_low + cs[sot:])


# Raw codestreams, a row of tiles `width` samples of the components wide: one
# packet for each layer and component, without precincts or levels. Each
# reads the same by default and with -p.
def segment(code, body):
    return struct.pack('>HH', code, len(body) + 2) + body


def siz(tiles=1, components=1, sampling=1, width=1):
    width *= sampling
    return b'\xff\x4f' + segment(0xff51, struct.pack(
        '>HIIIIIIIIH', 0, tiles * width, 1, 0, 0, width, 1, 0, 0, components) +
        bytes((7, sampling, 1)) * components)


def cod(layers=1, scod=0, progression=0, mct=0):
    return segment(0xff52, struct.pack('>BBHB5B', scod, progression, layers, mct, 0, 0, 0, 0, 1))


def plt(*lengths, z=0):
    return segment(0xff58, bytes((z, *lengths)))


def tile_part(header=b'', data=b'', tile=0, index=0, count=0):
    return (b'\xff\x90' + struct.pack('>HHIBB', 10, tile, 14 + len(header) + len(data), index, count) +
            header + b'\xff\x93' + data)


def standard(name, main, parts, reason=None):
    data = main + segment(0xff5c, b'\x40\x40') + b''.join(parts) + b'\xff\xd9'
    for mode in ((), ('-p',)):
        read(name + '.j2k', data, reason, mode)


# B.11: the tile may be cut anywhere, in its last SOP too, with nothing of
# the tile after it.
sop = b'\xff\x91\x00\x04\x00\x01'
whole = b'\xff\x91\x00\x04\x00\x00\x00'
two_sops = siz() + cod(layers=2, scod=2)
for cut in range(1, 7):
    data = whole + sop[:cut]
    standard(f'sop-cut-{cut}', two_sops, [tile_part(data=data)])
    standard(f'sop-cut-{cut}-plt', two_sops, [tile_part(plt(7, cut), data)])
    if cut < 6:
        standard(f'sop-cut-{cut}-outside', two_sops, [tile_part(plt(1), data)])
        standard(f'sop-cut-{cut}-outside-extra', siz() + cod(scod=2), [tile_part(plt(1), data)],
                 'plt.coverage' if cut == 1 else 'sop.sequence')
        standard(f'sop-cut-{cut}-then-data', siz() + cod(layers=3, scod=2),
                 [tile_part(data=data), tile_part(data=b'\0', index=1)],
                 'codestream.marker-in-data' if cut == 1 else 'sop.length')
    standard(f'sop-cut-{cut}-then-empty', siz() + cod(layers=3, scod=2),
             [tile_part(data=data), tile_part(index=1)])
standard('sop-cut-other-tile', siz(tiles=2) + cod(layers=2, scod=2),
         [tile_part(data=whole + sop[:3]), tile_part(data=whole + sop[:4], tile=1)])
standard('sop-cut-unsignalled', siz() + cod(layers=2), [tile_part(data=b'\0' + sop[:2])],
         'codestream.sop-unsignalled')
standard('sop-cut-length', two_sops, [tile_part(data=whole + b'\xff\x91\x01')], 'sop.length')
standard('sop-cut-no-eph', siz() + cod(layers=2, scod=6), [tile_part(data=whole + sop[:3])],
         'codestream.eph-missing')
standard('sop-cut-eph', siz() + cod(layers=2, scod=6), [tile_part(data=whole + b'\xff\x92' + sop[:3])])
standard('sop-cut-eph-outside', siz() + cod(layers=2, scod=6),
         [tile_part(plt(3), data=whole + b'\xff\x92' + sop[:3])])
standard('sop-cut-plt-position', two_sops, [tile_part(plt(8, 1), data=whole + sop[:2])],
         'sop.position')

# A.7.3, A.1.3: the PLT entries are in the order of the Zplt, wherever the
# segments are, and with packed headers a packet without a body has length 0.
# -p accepts all of it, and also zeros after the last packet of a tile-part.
ppt = segment(0xff61, b'\0\0\xc0\x10')
for name, layers, header, data, reason, padded in (
        ('order', 2, plt(1, z=1) + plt(1), b'\0\0', None, None),
        ('order-duplicate', 2, plt(1, z=1) + plt(1, z=1), b'\0\0', 'plt.zplt-index', 'plt.zplt-index'),
        ('packed-first', 2, ppt + plt(0, 1), b'\1', None, None),
        ('packed-after-plt', 2, plt(0, 1) + ppt, b'\1', None, None),
        ('packed-last', 2, ppt + plt(1, 0), b'\1', None, None),
        ('packed-count', 2, ppt + plt(0, 0, 1), b'\1', 'plt.packet-count', 'plt.packet-count'),
        ('packed-padding', 2, ppt + plt(0, 1, 0), b'\1', 'plt.packet-count', None),
        ('packed-order', 2, ppt + plt(1, 0, z=1) + plt(0), b'\1', 'plt.packet-count', None),
        ('padding', 2, plt(1, 1, 0), b'\0\0', 'plt.zero-length', None),
        ('padding-order', 2, plt(0, z=1) + plt(1), b'\0', 'plt.zero-length', None),
        ('padding-first', 2, plt(1, z=1) + plt(0), b'\0', 'plt.zero-length', 'plt.padding-position'),
        ('padding-middle', 2, plt(1, 0, 1), b'\0\0', 'plt.zero-length', 'plt.padding-position')):
    data = siz() + cod(layers) + segment(0xff5c, b'\x40\x40') + tile_part(header, data) + b'\xff\xd9'
    read(f'plt-{name}.j2k', data, reason)
    read(f'plt-{name}.j2k', data, padded, ('-p',))

# A.6.1, A.6.6: a tile's COD and POC override the main header's, whose
# values count only for the tiles without them.
def poc(layers=1, order=0, components=1):
    return segment(0xff5f, struct.pack('>BBHBBB', 0, 0, layers, 33, components, order))


on, off = cod(mct=1), cod()
uneven = siz(components=3)[:-2] + b'\x02\x01'
for name, header, main, parts, reason in (
        ('one', siz(), on, (off,), None),
        ('one-taken', siz(), on, (b'',), 'siz.mct-components'),
        ('one-tile', siz(), off, (on,), 'siz.mct-components'),
        ('two', siz(tiles=2), on, (off, off), None),
        ('two-first', siz(tiles=2), on, (off, b''), 'siz.mct-components'),
        ('two-second', siz(tiles=2), on, (b'', off), 'siz.mct-components'),
        ('geometry', uneven, on, (off,), None),
        ('geometry-taken', uneven, on, (b'',), 'siz.mct-geometry')):
    components = header[4 + 2 + 34 + 1]
    standard(f'mct-{name}', header + main,
             [tile_part(p, b'\0' * components, tile=i) for i, p in enumerate(parts)], reason)
for order in (0, 2, 3):
    bad = 'poc.progression-sampling' if order else None
    for name, main, parts, reason in (
            ('tile', poc(order=order), (poc(),), None),
            ('taken', poc(order=order), (b'',), bad),
            ('of-tile', poc(), (poc(order=order),), bad),
            ('first', poc(order=order), (poc(), b''), bad),
            ('second', poc(order=order), (b'', poc()), bad),
            ('both', poc(order=order), (poc(), poc()), None)):
        standard(f'poc-sampling-{order}-{name}', siz(tiles=len(parts), sampling=3) + cod() + main,
                 [tile_part(p, b'\0', tile=i) for i, p in enumerate(parts)], reason)
# A.6.6: a tile's POC comes before the packets of its progression. What is
# known of the packets before it: the PLT's, the EPH markers, Nsop, or one in
# each tile-part with data.
def eph(n):
    return b'\0\xff\x92' * n


late = 'poc.before-packets'
for name, coding, parts, reason in (
        ('plt', {}, ((plt(1, 1), b'\0\0', 1), (b'', b'', 3)), late),
        ('plt-covered', {}, ((plt(1), b'\0', 1), (plt(1, 1), b'\0\0', 3)), None),
        ('data', {}, ((b'', b'\0', 1), (b'', b'\0', None), (b'', b'\0', 3)), late),
        ('data-covered', {}, ((b'', b'\0', 2), (b'', b'\0', None), (b'', b'\0', 3)), None),
        ('empty', {}, ((b'', b'', 1), (b'', b'', None), (b'', b'\0', 3)), None),
        ('third', {}, ((b'', b'\0', 1), (b'', b'\0', 2), (b'', b'\0', None), (b'', b'\0', 3)), late),
        ('eph', {'scod': 4}, ((b'', eph(2), 1), (b'', eph(1), 3)), late),
        ('eph-body', {'scod': 4}, ((b'', eph(1) + b'\0', 1), (b'', b'', 3)), None),
        ('eph-cut', {'scod': 6}, ((b'', whole + b'\xff\x92' + sop + b'\0', 1), (b'', b'', 3)), late),
        ('eph-covered', {'scod': 4}, ((b'', eph(2), 2), (b'', eph(1), 3)), None),
        ('sop', {'scod': 2}, ((b'', b'\0' + sop + b'\0', 1), (b'', b'', 3)), late),
        ('sop-covered', {'scod': 2}, ((b'', b'\0' + sop + b'\0', 2), (b'', b'\0', 3)), None),
        ('packed', {}, ((ppt + plt(0, 1), b'\1', 1), (b'', b'', 3)), late)):
    made = [tile_part(header + (b'' if last is None else poc(last)), data, index=i)
            for i, (header, data, last) in enumerate(parts)]
    standard(f'poc-late-{name}', siz() + cod(layers=3, **coding), made, reason)
    # The same with a tile that comes between the parts of the first.
    other = tile_part(poc(3), eph(3) if coding else b'\0', tile=1)
    if coding != {'scod': 2}:
        standard(f'poc-late-{name}-tiles', siz(tiles=2) + cod(layers=3, **coding),
                 made[:1] + [other] + made[1:], reason)
# Changes over components, a main POC that the tile's replace, a COD of the
# tile with two precincts, and a COC of the tile with three.
two = siz(components=2)
standard('poc-late-component', two + cod(), [tile_part(poc() + plt(1, 1), b'\0\0'),
         tile_part(poc(components=2), index=1)], late)
standard('poc-late-component-covered', two + cod(), [tile_part(poc() + plt(1), b'\0'),
         tile_part(poc(components=2), b'\0', index=1)])
standard('poc-late-main', siz() + cod(layers=2) + poc(2), [tile_part(poc() + plt(1, 1), b'\0\0'),
         tile_part(poc(2), index=1)], late)
standard('poc-main', siz() + cod(layers=2) + poc(2), [tile_part(plt(1), b'\0'),
         tile_part(plt(1), b'\0', index=1)])
halves = segment(0xff52, b'\1\0\0\2\0\0\0\0\0\1\xf1')
thirds = segment(0xff53, b'\1\1\0\0\0\0\1\xf1')
for name, tile, header, count in (('precincts', siz(width=4), halves, 2),
                                  ('coc', siz(width=6, components=2), thirds, 4)):
    components = 1 if name == 'precincts' else 2
    for extra, reason in ((0, None), (1, late)):
        n = count + extra
        standard(f'poc-late-{name}-{n}', tile + cod(layers=2),
                 [tile_part(header + poc(components=components) + plt(*[1] * n), b'\0' * n),
                  tile_part(poc(2, components=components), index=1)], reason)
# A.7.5: a tile's packet headers are in PPT or in the data, not in both. A
# PPT may be in an earlier tile-part than the bodies of its packets.
for name, parts, reason in (
        ('late', ((b'', b'\0'), (ppt, b'')), 'ppt.packet-headers'),
        ('late-empty', ((b'', b'\0'), (b'', b''), (ppt, b'')), 'ppt.packet-headers'),
        ('second', ((b'', b''), (ppt, b'\1')), None),
        ('first', ((ppt, b''), (b'', b'\1')), None),
        ('both', ((ppt, b'\1'), (ppt, b'\1')), None)):
    made = [tile_part(header, data, index=i) for i, (header, data) in enumerate(parts)]
    standard(f'ppt-{name}', siz() + cod(layers=2), made, reason)
    standard(f'ppt-{name}-tiles', siz(tiles=2) + cod(layers=2),
             made[:1] + [tile_part(data=b'\0', tile=1)] + made[1:], reason)
# A.7.2: the PLM lists the packets of every tile-part, no more than the tile
# has (B.11: fewer when the last are dropped) and the same as a PLT, but that
# either may leave the SOP markers out.
def plm(*runs, z=0):
    return segment(0xff57, bytes((z,)) + b''.join(bytes((len(r), *r)) for r in runs))


rest = segment(0xff57, b'\1\1')     # goes on with the run of Zplm 0
for name, coding, header, parts, reason in (
        ('two', {}, plm((1, 1)), ((b'', b'\0\0'),), None),
        ('one', {}, plm((1,)), ((b'', b'\0'),), None),
        ('three', {}, plm((1, 1, 1)), ((b'', b'\0' * 3),), 'plm.packet-count'),
        ('parts', {}, plm((1,), (1,)), ((b'', b'\0'),) * 2, None),
        ('parts-empty', {}, plm((1,), (), (1,)), ((b'', b'\0'), (b'', b''), (b'', b'\0')), None),
        ('parts-three', {}, plm((1,), (1, 1)), ((b'', b'\0'), (b'', b'\0\0')), 'plm.packet-count'),
        ('series', {}, rest + segment(0xff57, b'\0\2\1'), ((b'', b'\0\0'),), None),
        ('series-three', {}, rest + segment(0xff57, b'\0\3\1\1'), ((b'', b'\0' * 3),),
         'plm.packet-count'),
        ('series-plt', {}, rest + segment(0xff57, b'\0\2\2'), ((plt(2, 1), b'\0' * 3),), None),
        ('series-order', {}, rest + segment(0xff57, b'\0\2\2'), ((plt(1, 2), b'\0' * 3),), 'plm.plt'),
        ('plt', {}, plm((1, 2)), ((plt(2, z=1) + plt(1), b'\0' * 3),), None),
        ('plt-order', {}, plm((1, 2)), ((plt(1, z=1) + plt(2), b'\0' * 3),), 'plm.plt'),
        ('plt-fewer', {}, plm((3,)), ((plt(1, 2), b'\0' * 3),), 'plm.plt'),
        ('plt-more', {}, plm((1, 2)), ((plt(3), b'\0' * 3),), 'plm.plt'),
        ('plt-one-part', {}, plm((1,), (2,)), ((b'', b'\0'), (plt(2), b'\0\0')), None),
        ('plt-second', {}, plm((1,), (1, 1)), ((plt(1), b'\0'), (plt(2), b'\0\0')),
         'plm.packet-count'),
        ('packed', {}, plm((0, 1)), ((ppt, b'\1'),), None),
        ('packed-three', {}, plm((0, 0, 1)), ((ppt, b'\1'),), 'plm.packet-count'),
        ('packed-plt', {}, plm((0, 1)), ((ppt + plt(0, 1), b'\1'),), None),
        ('packed-plt-order', {}, plm((0, 1)), ((ppt + plt(1, 0), b'\1'),), 'plm.plt'),
        ('packed-plt-fewer', {}, plm((0, 1)), ((ppt + plt(1), b'\1'),), 'plm.plt'),
        ('sop', {'scod': 2}, plm((7, 7)), ((b'', whole + sop + b'\0'),), None),
        ('sop-outside', {'scod': 2}, plm((1, 1)), ((b'', whole + sop + b'\0'),), None),
        ('sop-position', {'scod': 2}, plm((8, 6)), ((b'', whole + sop + b'\0'),), 'sop.position'),
        ('sop-outside-position', {'scod': 2}, plm((2, 1)), ((b'', whole + sop + b'\0\0'),),
         'sop.position'),
        ('sop-first', {'scod': 2}, plm((1, 1)), ((plt(7, 1), whole + b'\0'),), None),
        ('sop-first-plt', {'scod': 2}, plm((7, 1)), ((plt(1, 1), whole + b'\0'),), None),
        ('sop-first-moved', {'scod': 2}, plm((1, 2)), ((plt(8, 1), whole + b'\0\0'),), 'plm.plt'),
        ('sop-first-moved-plt', {'scod': 2}, plm((8, 1)), ((plt(1, 2), whole + b'\0\0'),), 'plm.plt'),
        ('sop-first-one', {'scod': 2}, plm((8,)), ((plt(1, 1), whole + b'\0'),), 'plm.plt'),
        ('eph', {'scod': 4}, plm((3, 3)), ((b'', eph(2)),), None),
        ('eph-position', {'scod': 4}, plm((2, 4)), ((b'', eph(2)),), 'codestream.eph-missing'),
        ('eph-repeated', {'scod': 4}, plm((6,)), ((b'', eph(2)),), 'codestream.eph-repeated')):
    main = cod(layers=2, **coding)
    made = [tile_part(h, data, index=i) for i, (h, data) in enumerate(parts)]
    standard(f'plm-{name}', siz() + main + header, made, reason)
for cut in range(1, 6):
    data = whole + sop[:cut]
    for name, lengths, header, reason in (
            ('', (7, cut), b'', None), ('-plt', (7, cut), plt(1), None),
            ('-outside-plt', (1,), plt(7, cut), None), ('-both', (7, cut), plt(7, cut), None),
            ('-moved', (6, cut + 1), plt(1), 'plm.plt'), ('-one', (7 + cut,), plt(1), 'plm.plt')):
        standard(f'plm-sop-cut-{cut}{name}', two_sops + plm(lengths),
                 [tile_part(header, data)],
                 reason)
# A whole SOP has a packet, and that a length.
data = whole + sop
for name, lengths, header, reason in (('', (7, 6), b'', None), ('-outside', (1,), b'', 'plm.coverage'),
                                      ('-plt', (7, 6), plt(1), 'plt.coverage'),
                                      ('-outside-plt', (1,), plt(7, 6), 'plm.plt')):
    standard(f'plm-sop-whole{name}', two_sops + plm(lengths), [tile_part(header, data)], reason)
# Two tiles whose tile-parts alternate: each counts its own packets.
for name, runs, reason in (('', ((1,), (1, 1), (1,)), None),
                           ('-three', ((1, 1), (1,), (1,)), 'plm.packet-count')):
    standard(f'plm-tiles{name}', siz(tiles=2) + cod(layers=2) + plm(*runs),
             [tile_part(data=b'\0' * len(r), tile=i % 2, index=i // 2) for i, r in enumerate(runs)],
             reason)
# -p: zeros of the PLT after its last packet are no packets.
for name, header, data, lengths, reason in (
        ('padding', plt(1, 1, 0), b'\0\0', (1, 1), None),
        ('padding-order', plt(2, 1, 0), b'\0' * 3, (1, 2), 'plm.plt'),
        ('padding-fewer', plt(1, 0), b'\0', (1, 1), 'plm.coverage'),
        ('packed-padding', ppt + plt(0, 1, 0), b'\1', (0, 1), None),
        ('packed-padding-both', ppt + plt(1, 0, 0), b'\1', (1, 0), None)):
    data = siz() + cod(layers=2) + plm(lengths) + segment(0xff5c, b'\x40\x40') + tile_part(header, data)
    read(f'plm-{name}.j2k', data + b'\xff\xd9', reason, ('-p',))
# The header checks read a JP2 file's MCT the same way.
mct_cs = bytearray(cs)
mct_cs[cs.index(b'\xff\x52') + 8] = 1
turned_off = part[:12] + cs[cs.index(b'\xff\x52'):cs.index(b'\xff\x5c')] + part[12:]
turned_off = turned_off[:6] + struct.pack('>I', len(turned_off)) + turned_off[10:]
for flags in ((), ('-H',)):
    read('mct-jp2.jp2', change_box(base, b'jp2c', bytes(mct_cs[:sot]) + turned_off + b'\xff\xd9'),
         flags=flags)
    read('mct-jp2-taken.jp2', change_box(base, b'jp2c', bytes(mct_cs)), 'siz.mct-components', flags)

# I.5.3.6: complete channel and color coverage, not merely N entries.
rgb = bytearray((repo / 'tests/transcode/fixtures/input/synthetic_rgb_129x129_CPRL_SOP_EPH.jp2').read_bytes())
rgb[rgb.index(b'\xff\x52') + 8] = 0  # no MCT requiring RGB channel order
header = payload(rgb, b'jp2h')
for name, definitions, reason in (
        ('cdef-missing-channels.jp2', [(0, 0, 3)], 'cdef.complete'),
        ('cdef-missing-color.jp2', [(0, 0, 3), (1, 65535, 65535), (2, 0, 1)], 'cdef.complete'),
        ('cdef-duplicate-count.jp2', [(0, 0, 3)] * 3, 'cdef.complete'),
        ('cdef-complete.jp2', [(0, 0, 3), (1, 0, 1), (2, 0, 2)], None),
        ('cdef-complete-with-duplicate.jp2', [(0, 0, 3), (1, 0, 1), (2, 0, 2), (0, 0, 3)], None)):
    definitions = struct.pack('>H', len(definitions)) + b''.join(struct.pack('>HHH', *e) for e in definitions)
    read(name, change_box(rgb, b'jp2h', header + box(b'cdef', definitions)), reason, ('-H',))

# With CMAP, completeness is measured in mapped channels, not NC.
palette = box(b'pclr', b'\x00\x01\x04' + b'\x07' * 4 + b'\x00' * 4)
channel_map = box(b'cmap', b''.join(struct.pack('>HBB', 0, 1, c) for c in range(4)))
for count in (3, 4):
    entries = [(0, 0, 1)] + [(c, 65535, 65535) for c in range(1, count)]
    cdef = box(b'cdef', struct.pack('>H', count) + b''.join(struct.pack('>HHH', *e) for e in entries))
    mapped = change_box(base, b'jp2h', payload(base, b'jp2h') + palette + channel_map + cdef)
    read(f'cdef-palette-{count}.jp2', mapped, 'cdef.complete' if count == 3 else None, ('-H',))

# Tools ignore input MinV/PREC/APPROX, then emit conforming values. Their
# output is identical to the same transformation of the canonical input.
canonical = work / 'canonical.jp2'
canonical.write_bytes(base)
modified = bytearray(base)
ftyp = modified.index(b'ftyp') + 4
struct.pack_into('>I', modified, ftyp + 4, 0xffffffff)
colr = modified.index(b'colr') + 4
modified[colr + 1:colr + 3] = b'\xff\xff'
ignored = read('ignored-input-fields.jp2', modified, 'file.ftyp-minor', ('-H',))
for name, exe, suffix in (('merge', merge, '.jpx'), ('transcode', transcode, '.jp2')):
    outputs = []
    for source in (canonical, ignored):
        out = work / (source.stem + '-' + name + suffix)
        args = [exe, '-i', str(source), '-o', str(out)] if name == 'merge' else [exe, str(source), str(out)]
        result = run(args)
        check(result.returncode == 0, f'{name} {source.name}: {result.stdout}{result.stderr}')
        if result.returncode == 0:
            read(out.name, out.read_bytes(), flags=('-H',))
            outputs.append(out.read_bytes())
    check(len(outputs) == 2 and outputs[0] == outputs[1], f'{name}: ignored fields changed output')
check(ignored.read_bytes() == modified, 'tool mutated input')

for failure in failures:
    print('FAIL:', failure)
print(f'{checks} checks, {len(failures)} failures')
sys.exit(bool(failures))
