"""Packs a map from tools/map_nds.py for the NDS client.

  py -3.12 tools/mappack_nds.py <map folder> <out folder>
      [--rooms <rooms folder>]

The DS shows a map as an 8-bit bitmap background, and its roofs as a
second one, so both share one palette of 256 colours. Colour 0 is
"nothing": black in the map, see-through in the roofs. The palette is
cut from every chunk's map and roof pixels together.

<out>/map.bin, little-endian:
  "XNM1", the scale (pixels a yalm, 8.8 fixed), the camera's right, up
  and forward (3 x 3 numbers, 4.12 fixed: s16 each), pixel (0, 0)'s
  place on the map plane (2 x s32, whole pixels), the first chunk's
  column and row, the columns and rows (s16 each), how many roofs (u16),
  then 256 colours (BGR555, u16), then a byte for each chunk, row by
  row: 1 where it is there.

<out>/c<col>_<row>.bin, LZ11 (tools/lz11.py), a chunk of 256 x 256:
  "XNC2", flags (u16: 1 has roofs), how many of the map's roofs it holds
  (u16), its near depth and its roofs' (s32 each, 1/16 yalm), the map
  roof number of each of its roofs (u16 each), then
  map pixels      65536 bytes, colours
  map depths      65536 u16: 1/16 yalms past its near depth, 0xFFFF
                  where nothing is
  and with roofs:
  roof pixels     65536 bytes, 0 where no roof is
  roof numbers    65536 bytes: 0, or 1 + which of its roofs
  roof depths     65536 u16, as the map's from the roof near depth

Depths are stored row by row as each one less the one on its left
(mod 65536; the row's first as it is), which LZ11 packs far better: a
surface's depths change by the same step across it. The client adds
them back up.

With --rooms (from tools/rooms_nds.py), the rooms the client shows in
place of the roofs when the player is in one:

<out>/rooms.bin, little-endian: "XNR1", how many rooms (u16), 0 (u16),
then for each room:
  its squares' box: first x, first z, columns, rows (s16 each, whole
  yalms), its floor (s32, 1/256 yalm, the game's y), its picture's
  place on the map (2 x s32, pixels), the picture's width and height
  (u16 each) and near depth (s32, 1/16 yalm), then a byte for each
  square of the box, row by row: 1 where the room is

<out>/r<n>.bin, LZ11, room n's picture (from 0): "XNP2", then its
pixels (a byte each, 0 where nothing is) and depths (u16 each, as the
chunks', left steps too) row by row. Its width is even.

Depth is along the camera's forward, in yalms: a point p's is p . forward,
as tools/map_nds.py keeps them.
"""
import argparse
import json
import multiprocessing
import os
import struct
import sys

import numpy as np
import scipy.ndimage
from PIL import Image

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import lz11  # noqa: E402  pylint: disable=wrong-import-position

CHUNK = 256
DEPTH_UNIT = 16
NONE = 0xFFFF
# how many pixels of each chunk go into choosing the palette
SAMPLE = 4096


def fixed(v, bits):
    return int(round(v * (1 << bits)))


def load_depth(path, near, steps):
    """A depth PNG of tools/map_nds.py as yalms, inf where nothing is."""
    s = np.array(Image.open(path)).astype(np.float64)
    return np.where(s > 0, near + (s - 1) / steps, np.inf)


def ds_depth(depth):
    """Depths as u16 from their least, in 1/16 yalm; and that least."""
    seen = np.isfinite(depth)
    if not seen.any():
        return np.full(depth.shape, NONE, np.uint16), 0
    near = int(np.floor(depth[seen].min() * DEPTH_UNIT))
    q = np.clip(np.round(depth * DEPTH_UNIT) - near, 0, NONE - 1)
    return np.where(seen, q, NONE).astype(np.uint16), near


def left_steps(depths):
    """Depths (u16, row by row) as each less the one on its left."""
    d = depths.astype(np.int64)
    d[:, 1:] -= depths[:, :-1].astype(np.int64)
    return (d & 0xFFFF).astype('<u2')


def room_pixels(rooms_dir, rooms):
    """Each room's picture as RGBA."""
    return [np.array(Image.open(os.path.join(rooms_dir, 'rooms',
                                             f'{n + 1}.png')))
            for n in range(len(rooms))]


def make_palette(src, entries, pictures=()):
    """255 colours for every chunk's and room's pixels; index 0 stays
    nothing.
    """
    rng = np.random.default_rng(0)
    picked = []
    for rgba in pictures:
        px = rgba.reshape(-1, 4)
        px = px[px[:, 3] > 0, :3]
        if len(px):
            picked.append(px[rng.integers(0, len(px), SAMPLE)])
    for e in entries:
        stem = os.path.join(src, 'chunks', f"{e['col']}_{e['row']}")
        img = np.array(Image.open(stem + '.png').convert('RGB')).reshape(-1, 3)
        picked.append(img[rng.integers(0, len(img), SAMPLE)])
        if 'roof_near' in e:
            roof = np.array(Image.open(stem + '.roof.png')).reshape(-1, 4)
            roof = roof[roof[:, 3] > 0, :3]
            if len(roof):
                picked.append(roof[rng.integers(0, len(roof), SAMPLE)])
    strip = np.concatenate(picked).reshape((1, -1, 3)).astype(np.uint8)
    pal = Image.fromarray(strip).quantize(
        colors=255, method=Image.Quantize.MEDIANCUT)
    colours = np.array(pal.getpalette()[:255 * 3], np.uint8).reshape(-1, 3)
    return np.vstack([[0, 0, 0], colours])


def to_index(rgb, palette):
    """Each pixel's nearest palette colour, 1 to 255."""
    flat = rgb.reshape(-1, 3).astype(np.int32)
    # each colour is looked up once
    key = flat[:, 0] << 16 | flat[:, 1] << 8 | flat[:, 2]
    key, back = np.unique(key, return_inverse=True)
    colours = np.stack([key >> 16, key >> 8 & 255, key & 255], -1)
    pal = palette[1:].astype(np.int32)
    out = np.empty(len(colours), np.uint8)
    for at in range(0, len(colours), 8192):
        part = colours[at:at + 8192]
        d = ((part[:, None, :] - pal[None]) ** 2).sum(axis=-1)
        out[at:at + 8192] = d.argmin(axis=1) + 1
    return out[back.ravel()].reshape(rgb.shape[:2])


def bgr555(colours):
    c = colours.astype(np.int32) >> 3
    return (c[:, 0] | c[:, 1] << 5 | c[:, 2] << 10).astype('<u2')


def pack_chunk(job):
    """One chunk's file."""
    src, out, e, palette, steps = job
    stem = os.path.join(src, 'chunks', f"{e['col']}_{e['row']}")
    rgb = np.array(Image.open(stem + '.png').convert('RGB'))
    depth = load_depth(stem + '.depth.png', e['near'], steps)
    pix = to_index(rgb, palette)
    pix[~np.isfinite(depth)] = 0
    map_depth, near = ds_depth(depth)
    flags, roof_near, ids, extra = 0, 0, [], b''
    if 'roof_near' in e:
        flags = 1
        roof = np.array(Image.open(stem + '.roof.png'))
        number = np.array(Image.open(stem + '.roof.id.png')).astype(np.int64)
        rdepth = load_depth(stem + '.roof.depth.png', e['roof_near'], steps)
        there = (roof[..., 3] > 0) & (number > 0)
        rpix = np.where(there, to_index(roof[..., :3], palette), 0)
        ids = sorted(set(number[there].tolist()))
        local = np.zeros(number.max() + 1, np.uint8)
        local[ids] = np.arange(1, len(ids) + 1)
        rnum = np.where(there, local[number], 0).astype(np.uint8)
        rd, roof_near = ds_depth(np.where(there, rdepth, np.inf))
        extra = (rpix.astype(np.uint8).tobytes() + rnum.tobytes() +
                 left_steps(rd).tobytes())
    head = (b'XNC2' + struct.pack('<HHii', flags, len(ids), near, roof_near) +
            struct.pack(f'<{len(ids)}H', *ids))
    data = (head + pix.astype(np.uint8).tobytes() +
            left_steps(map_depth).tobytes() + extra)
    with open(os.path.join(out, f"c{e['col']}_{e['row']}.bin"), 'wb') as f:
        f.write(lz11.compress(data))
    return e['col'], e['row']


def pack_rooms(rooms_dir, out, palette, steps):
    """rooms.bin and each room's picture."""
    with open(os.path.join(rooms_dir, 'rooms.json'), encoding='utf-8') as f:
        rooms = json.load(f)
    pictures = room_pixels(rooms_dir, rooms)
    table = b''
    for n, (room, rgba) in enumerate(zip(rooms, pictures)):
        sq = np.array(room['squares'])
        x0, z0 = sq.min(axis=0)
        w, h = sq.max(axis=0) - (x0, z0) + 1
        grid = np.zeros((h, w), bool)
        grid[sq[:, 1] - z0, sq[:, 0] - x0] = True
        grid = scipy.ndimage.binary_fill_holes(grid)
        depth = load_depth(os.path.join(rooms_dir, 'rooms',
                                        f'{n + 1}.depth.png'),
                           room['near'], steps)
        pix = to_index(rgba[..., :3], palette)
        pix[rgba[..., 3] == 0] = 0
        pix[~np.isfinite(depth)] = 0
        # an even width keeps the client's depths 2-byte aligned
        if pix.shape[1] & 1:
            pix = np.pad(pix, ((0, 0), (0, 1)))
            depth = np.pad(depth, ((0, 0), (0, 1)), constant_values=np.inf)
        depths, near = ds_depth(depth)
        ph, pw = pix.shape
        table += struct.pack('<4hi2i2Hi', x0, z0, w, h,
                             fixed(room['level'], 8), *room['at'], pw, ph,
                             near) + grid.astype(np.uint8).tobytes()
        data = (b'XNP2' + pix.astype(np.uint8).tobytes() +
                left_steps(depths).tobytes())
        with open(os.path.join(out, f'r{n}.bin'), 'wb') as f:
            f.write(lz11.compress(data))
    with open(os.path.join(out, 'rooms.bin'), 'wb') as f:
        f.write(b'XNR1' + struct.pack('<2H', len(rooms), 0) + table)
    print(f'{len(rooms)} rooms')


def main():
    ap = argparse.ArgumentParser(
        description=__doc__.split('\n', maxsplit=1)[0])
    ap.add_argument('src')
    ap.add_argument('out')
    ap.add_argument('--jobs', type=int, default=os.cpu_count())
    ap.add_argument('--rooms', help='a folder from tools/rooms_nds.py')
    args = ap.parse_args()
    with open(os.path.join(args.src, 'map.json'), encoding='utf-8') as f:
        info = json.load(f)
    entries = info['chunks']
    pictures = []
    if args.rooms:
        with open(os.path.join(args.rooms, 'rooms.json'),
                  encoding='utf-8') as f:
            pictures = room_pixels(args.rooms, json.load(f))
    palette = make_palette(args.src, entries, pictures)
    os.makedirs(args.out, exist_ok=True)
    c0 = min(e['col'] for e in entries)
    r0 = min(e['row'] for e in entries)
    cols = max(e['col'] for e in entries) - c0 + 1
    rows = max(e['row'] for e in entries) - r0 + 1
    there = bytearray(cols * rows)
    for e in entries:
        there[(e['row'] - r0) * cols + e['col'] - c0] = 1
    axes = [fixed(v, 12) for k in ('right', 'up', 'forward') for v in info[k]]
    head = (b'XNM1' + struct.pack('<H', fixed(info['scale'], 8)) +
            struct.pack('<9h', *axes) +
            struct.pack('<2i', *(int(v) for v in info['origin'])) +
            struct.pack('<4hH', c0, r0, cols, rows, info['roofs']))
    if args.rooms:
        pack_rooms(args.rooms, args.out, palette, info['depth_steps'])
    jobs = [(args.src, args.out, e, palette, info['depth_steps'])
            for e in entries]
    with multiprocessing.Pool(args.jobs) as pool:
        for i, _ in enumerate(pool.imap_unordered(pack_chunk, jobs)):
            print(f'chunk {i + 1}/{len(jobs)}', flush=True)
    # last, so a pack that stopped part way has none
    with open(os.path.join(args.out, 'map.bin'), 'wb') as f:
        f.write(head + bgr555(palette).tobytes() + bytes(there))
    total = sum(os.path.getsize(os.path.join(args.out, n))
                for n in os.listdir(args.out))
    print(f'{args.out}: {len(jobs)} chunks, {total >> 10} KB')


if __name__ == '__main__':
    sys.exit(main())
