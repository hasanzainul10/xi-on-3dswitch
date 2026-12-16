"""Spell, ability and hit effects for the NDS client, from the 3DS's.

  py -3.12 tools/vfx_nds.py <spells folder> <out folder> [--jobs N]
      [--only N ...] [--sheet <png>]

The sounds are those recorded with each (the spells folder's
sounds.bin, tools/fxrec3ds.py).

The effects are the 3DS client's recordings of the PC client's drawing
(tools/fxrec3ds.py's spells/<n>.rfx, n the action's animation): frames
of textured, coloured triangles, each batch with its blending and its
place: the target, or a step on the line from the caster to it, turned
as the line runs or to face the camera.

The DS has no 3D to spare, so each frame is drawn here from the sprites'
camera (tools/sprite_nds.py), SIZE times the game's size as effects are
small on its screen, with the caster to the left of the target. A
frame's batches are drawn apart by their step on the line, so the
client can place each step between where the caster and target stand.
What a step draws becomes two layers, as the DS can only add light:

  glow  the light the effect adds, and the bright part of what it
        blends: the client adds it to the map (sprites blended EVA 16,
        EVB 16)
  dark  the dark part of what it blends (smoke, shadow): drawn as it
        is, every other pixel left out where it is half covered

Each layer has 16 colours for the whole effect (0 see-through), and is
cut into 64 x 64 cells, the DS's largest sprite. Frames recorded 20 a
second are kept 10 a second.

  <out>/fx/<n>.xfx, little-endian:
    "XFX1", frames a second (u8, a pad byte), the frames (u16), the glow's
    16 colours and the dark's (BGR555 each), its sounds (u16, 2 pad
    bytes) and each: milliseconds after it starts and the effect (u32
    each, tools/sfx_nds.py's se), then where each frame's record starts
    (u32, from the file's start) and where the last ends.
    A frame's record: its cells (u16, 2 pad bytes), then each cell: its
    step on the line (u8: 0 the caster, 20 the target), its layer (u8:
    0 glow, 1 dark), 2 pad bytes, its top left from the step's place
    (s16 x, s16 y, pixels, the caster to the left), where its picture
    starts and how long it is (u32 each). A picture is LZ11 of 64 x 64
    4-bit colour indexes, rows top first, two pixels a byte, the left
    one low.

tools/cardpack_nds.py packs fx/ into fx.pak. The triangle loop runs in
C (tools/vfx_fast.c, by tools/cbuild.py) when a compiler is there.

--sheet draws the first effects' frames, glow over grey and dark beside
it, to check them.

Made from your own game files. Keep them on your own device.
"""
import argparse
import concurrent.futures
import ctypes
import glob
import math
import os
import struct
import sys

import numpy as np
from PIL import Image

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import cbuild  # noqa: E402  pylint: disable=wrong-import-position
import lz11  # noqa: E402  pylint: disable=wrong-import-position
import sprite_nds  # noqa: E402  pylint: disable=wrong-import-position

ATEST, ADDED, BLENDED, ALPHA_4X, ON_LINE, FACES_CAMERA = 1, 2, 4, 8, 16, 32
LINE_STEPS = 20
# times the game's size effects are drawn at
SIZE = 1.5
# the canvas a step is drawn on, its place on it, and how many times
# finer it is drawn before it is shrunk
CANVAS, ANCHOR, FINE = 320, (160, 220), 2
CELL = 64
# the faintest light kept, a blended colour counted as bright from this
# brightness, and the cover a dark pixel needs, and is whole from
FAINT, BRIGHT = 0.04, 0.45
HALF, WHOLE = 0.25, 0.75
LUM = np.array([0.299, 0.587, 0.114])


def morton(x, y):
    """The PICA200's order of texels in an 8 x 8 tile."""
    return ((x & 1) | (y & 1) << 1 | (x & 2) << 1 | (y & 2) << 2 |
            (x & 4) << 2 | (y & 4) << 3)


def untile(fmt, w, h, data):
    """A 3DS texture's top level (RGBA4 with fmt, else RGB565, tiled as
    tools/zone3ds.py tiles it) as (h, w, 4) floats, rows top first.
    """
    ys, xs = np.mgrid[:h, :w]
    yb = h - 1 - ys
    at = ((yb // 8) * (w // 8) + xs // 8) * 64 + morton(xs, yb)
    t = np.frombuffer(data, '<u2', w * h)[at].astype(np.uint32)
    out = np.ones((h, w, 4), np.float32)
    if fmt:
        for i, shift in enumerate((12, 8, 4, 0)):
            out[..., i] = (t >> shift & 15) / 15
    else:
        out[..., 0] = (t >> 11 & 31) / 31
        out[..., 1] = (t >> 5 & 63) / 63
        out[..., 2] = (t & 31) / 31
    return np.ascontiguousarray(out)


VERTEX = np.dtype([('p', '<i2', 3), ('pad', '<i2'), ('uv', '<i2', 2),
                   ('c', 'u1', 4)])


def read_rfx(path):
    """An effect's textures, frames a second, and frames: each a list of
    batches (texture, flags, places, uv, colours, triangles).
    """
    with open(path, 'rb') as f:
        d = f.read()
    if d[:1] == b'\x11':
        d = lz11.decompress(d)
    if d[:8] != b'XR3F0001':
        return None
    n = struct.unpack_from('<I', d, 8)[0]
    at = 12
    textures = []
    for _ in range(n):
        fmt, w, h, _, size = struct.unpack_from('<5I', d, at)
        at += 20
        textures.append(untile(fmt, w, h, d[at:at + w * h * 2]))
        at += size
    fps, nframes, _ = struct.unpack_from('<3I', d, at)
    at += 12
    frames = []
    for _ in range(nframes):
        nb = struct.unpack_from('<I', d, at)[0]
        at += 4
        batches = []
        for _ in range(nb):
            tex, flags, nv, ni = struct.unpack_from('<4I', d, at)
            org = np.array(struct.unpack_from('<3f', d, at + 16))
            scale, us, vs, uo, vo = struct.unpack_from('<5f', d, at + 28)
            vb = np.frombuffer(d, VERTEX, nv, at + 48)
            ib = np.frombuffer(d, '<u2', ni, at + 48 + 16 * nv)
            at += 48 + 16 * nv + 2 * ni + (-(2 * ni)) % 4
            batches.append((tex, flags,
                            vb['p'].astype(np.float64) * scale + org,
                            vb['uv'].astype(np.float64) *
                            (us, vs) + (uo, vo),
                            vb['c'].astype(np.float32) / 255,
                            np.ascontiguousarray(ib, np.uint16)))
        frames.append(batches)
    return textures, fps, frames


def step_of(flags):
    """A batch's step on the line: the target when it is not on it."""
    return (flags >> 8) & 0xFF if flags & ON_LINE else LINE_STEPS


def turned(places, flags, basis):
    """A batch's places about its step, turned as the client shows them:
    the line running to the right on the screen, or facing the camera.
    """
    if not flags & ON_LINE:
        return places
    right, _, forward = basis
    run = forward if flags & FACES_CAMERA else right
    a = -math.atan2(run[2], run[0])
    c, s = math.cos(a), math.sin(a)
    x = places[:, 0] * c + places[:, 2] * s
    z = -places[:, 0] * s + places[:, 2] * c
    return np.stack([x, places[:, 1], z], 1)


def fast():
    """tools/vfx_fast.c's draw_batch, or None without a compiler."""
    lib = cbuild.load('vfx_fast')
    if lib and not lib.draw_batch.argtypes:
        p, i = ctypes.c_void_p, ctypes.c_int
        lib.draw_batch.argtypes = [p, p, p, i, i, p, p, p, p, p, i, p, i, i,
                                   i]
    return lib


def draw_step(batches, textures, basis, px):
    """A step's batches drawn: its glow (h, w, 3) and its blended colour
    and cover, at FINE times the size.
    """
    size = CANVAS * FINE
    glow = np.zeros((size, size, 3), np.float32)
    rgb = np.zeros((size, size, 3), np.float32)
    cover = np.zeros((size, size), np.float32)
    right, up, _ = basis
    lib = fast()
    for tex, flags, places, uv, col, idx in batches:
        p = turned(places, flags, basis)
        x = (ANCHOR[0] * FINE + p @ right * px * FINE).astype(np.float32)
        y = (ANCHOR[1] * FINE - p @ up * px * FINE).astype(np.float32)
        t = textures[tex] if tex < len(textures) else None
        if lib is None:
            raise SystemExit('tools/vfx_nds.py needs a C compiler '
                             '(tools/cbuild.py)')
        lib.draw_batch(glow.ctypes.data, rgb.ctypes.data, cover.ctypes.data,
                       size, size, x.ctypes.data, y.ctypes.data,
                       np.ascontiguousarray(uv, np.float32).ctypes.data,
                       np.ascontiguousarray(col).ctypes.data, idx.ctypes.data,
                       len(idx) // 3,
                       t.ctypes.data if t is not None else None,
                       t.shape[1] if t is not None else 0,
                       t.shape[0] if t is not None else 0, flags)
    return glow, rgb, cover


def shrink(a):
    """An array FINE times the size, averaged down."""
    h, w = a.shape[0] // FINE, a.shape[1] // FINE
    return a.reshape(h, FINE, w, FINE, *a.shape[2:]).mean(axis=(1, 3))


def layers(glow, rgb, cover):
    """A step's glow and dark layers, each RGB (h, w, 3) 0 to 1 and where
    it is drawn (h, w).
    """
    glow, rgb, cover = shrink(glow), shrink(rgb), shrink(cover)
    colour = rgb / np.maximum(cover, 1e-6)[..., None]
    bright = colour @ LUM >= BRIGHT
    glow = glow + np.where(bright[..., None], rgb, 0)
    lit = np.clip(glow, 0, 1)
    glow_on = lit.max(axis=-1) > FAINT
    ys, xs = np.mgrid[:cover.shape[0], :cover.shape[1]]
    dark_on = ~bright & ((cover >= WHOLE) |
                         ((cover >= HALF) & ((xs + ys) % 2 == 0)))
    return (lit, glow_on), (np.clip(colour, 0, 1), dark_on)


def median_cut(pixels, count):
    """At most count colours (n, 3) of pixels (m, 3), 0 to 1."""
    strip = Image.fromarray((pixels * 255).astype(np.uint8).reshape(1, -1, 3))
    q = strip.quantize(count, method=Image.Quantize.MEDIANCUT)
    return np.array(q.getpalette(), np.float64).reshape(-1, 3)[:count] / 255


def palette(pixels):
    """Up to 15 colours for an effect's layer (n, 3) and the index of
    each pixel's nearest, 1 to 15.

    A median cut alone spends every colour on the many dim pixels and
    averages the few bright ones into grey, so the brightest pixels get
    colours of their own.
    """
    if pixels.size == 0:
        return np.zeros((0, 3)), np.zeros(0, np.uint8)
    bright = pixels @ LUM >= BRIGHT
    if bright.sum() < 8 or (~bright).sum() < 8:
        pal = median_cut(pixels, 15)
    else:
        pal = np.concatenate([median_cut(pixels[bright], 7),
                              median_cut(pixels[~bright], 8)])
    d = ((pixels[:, None, :] - pal[None]) ** 2).sum(-1)
    return pal, d.argmin(-1).astype(np.uint8) + 1


def bgr555(pal):
    """16 colours as the DS's, entry 0 unused."""
    out = [0] * 16
    for i, (r, g, b) in enumerate(pal[:15]):
        out[i + 1] = (int(r * 31 + 0.5) | int(g * 31 + 0.5) << 5 |
                      int(b * 31 + 0.5) << 10)
    return out


def cells_of(idx, on):
    """A layer's indexes (h, w) cut into 64 x 64 cells where it is drawn:
    (x, y of the cell's top left on the canvas, its 64 x 64 indexes).
    """
    ys, xs = np.nonzero(on)
    if ys.size == 0:
        return []
    out = []
    for cy in range(ys.min(), ys.max() + 1, CELL):
        for cx in range(xs.min(), xs.max() + 1, CELL):
            cell = np.zeros((CELL, CELL), np.uint8)
            part = idx[cy:cy + CELL, cx:cx + CELL]
            cell[:part.shape[0], :part.shape[1]] = part
            if cell.any():
                out.append((cx, cy, cell))
    return out


def read_sounds(path):
    """Each animation's recorded sounds: {number: [(ms, effect)]}."""
    out = {}
    if not os.path.exists(path):
        return out
    with open(path, 'rb') as f:
        d = f.read()
    if d[:8] != b'XS3S0001':
        return out
    at = 12
    for _ in range(struct.unpack_from('<I', d, 8)[0]):
        number, many = struct.unpack_from('<2H', d, at)
        at += 4
        out[number] = [struct.unpack_from('<2I', d, at + 8 * k)
                       for k in range(many)]
        at += 8 * many
    return out


def convert(job):
    """One effect into an .xfx: its number and what was written."""
    path, out, sounds = job
    number = int(os.path.basename(path)[:-4])
    read = read_rfx(path)
    if read is None:
        return number, 'not a recording'
    textures, fps, frames = read
    keep = 2 if fps >= 20 else 1
    frames = frames[::keep]
    fps = max(1, fps // keep)
    basis = sprite_nds.camera_basis(sprite_nds.parse_args(
        ['x', '--race', '1', '--look', '0,0,0,0,0,0,0,0,0']).pitch, 45.0)
    px = sprite_nds.parse_args(['x', '--race', '1', '--look',
                                '0,0,0,0,0,0,0,0,0']).scale * SIZE
    drawn = []
    for batches in frames:
        steps = {}
        for b in batches:
            steps.setdefault(step_of(b[1]), []).append(b)
        drawn.append([(s, layers(*draw_step(bs, textures, basis, px)))
                      for s, bs in sorted(steps.items())])
    pals = []
    for layer in (0, 1):
        pixels = [img[on] for frame in drawn for _, ls in frame
                  for img, on in [ls[layer]]]
        pixels = np.concatenate(pixels) if pixels else np.zeros((0, 3))
        pal, _ = palette(pixels)
        pals.append(pal)
    records = []
    for frame in drawn:
        cells = []
        for s, ls in frame:
            for layer in (0, 1):
                img, on = ls[layer]
                pal = pals[layer]
                if not on.any() or pal.size == 0:
                    continue
                d = ((img[..., None, :] - pal[None, None]) ** 2).sum(-1)
                idx = np.where(on, d.argmin(-1) + 1, 0).astype(np.uint8)
                for cx, cy, cell in cells_of(idx, on):
                    packed = (cell[:, 0::2] | cell[:, 1::2] << 4).tobytes()
                    cells.append((s, layer, cx - ANCHOR[0], cy - ANCHOR[1],
                                  lz11.compress(packed)))
        records.append(cells)
    if not any(records):
        return number, 'draws nothing'
    head = b'XFX1' + struct.pack('<BxH', fps, len(records))
    head += struct.pack('<16H', *bgr555(pals[0]))
    head += struct.pack('<16H', *bgr555(pals[1]))
    heard = sounds.get(number, [])
    head += struct.pack('<H2x', len(heard))
    for ms, se in heard:
        head += struct.pack('<2I', ms, se)
    at = len(head) + 4 * (len(records) + 1)
    bodies, starts = [], []
    for cells in records:
        starts.append(at)
        at += 4 + 16 * len(cells)
        bodies.append(cells)
    starts.append(at)
    data_at = at
    blob = bytearray(head + struct.pack(f'<{len(starts)}I', *starts))
    data = bytearray()
    for cells in bodies:
        blob += struct.pack('<H2x', len(cells))
        for s, layer, dx, dy, pic in cells:
            blob += struct.pack('<2B2x2h2I', s, layer, dx, dy,
                                data_at + len(data), len(pic))
            data += pic
    blob += data
    with open(os.path.join(out, 'fx', f'{number}.xfx'), 'wb') as f:
        f.write(blob)
    return number, f'{len(records)} frames, {len(blob)} bytes'


def sheet(path, out_png, frames_shown=6):
    """An effect's frames, decoded from its .xfx: glow over grey, dark."""
    with open(path, 'rb') as f:
        d = f.read()
    nframes = struct.unpack_from('<H', d, 6)[0]
    pals = [struct.unpack_from('<16H', d, 8 + 32 * k) for k in (0, 1)]
    heard = struct.unpack_from('<H', d, 72)[0]
    starts = struct.unpack_from(f'<{nframes + 1}I', d, 76 + 8 * heard)
    picks = np.linspace(0, nframes - 1, min(frames_shown, nframes)).astype(int)
    size = (CANVAS, CANVAS)
    img = Image.new('RGB', (len(picks) * size[0], 2 * size[1]), (60, 60, 60))
    for col, k in enumerate(picks):
        at = starts[k]
        n = struct.unpack_from('<H', d, at)[0]
        for c in range(n):
            s, layer, dx, dy, start, length = struct.unpack_from(
                '<2B2x2h2I', d, at + 4 + 16 * c)
            raw = lz11.decompress(d[start:start + length])
            idx = np.frombuffer(raw, np.uint8)
            cell = np.empty((CELL, CELL), np.uint8)
            cell[:, 0::2] = (idx & 15).reshape(CELL, CELL // 2)
            cell[:, 1::2] = (idx >> 4).reshape(CELL, CELL // 2)
            x0 = col * size[0] + ANCHOR[0] + dx + (s - LINE_STEPS) * 3
            y0 = layer * size[1] + ANCHOR[1] + dy
            for y, x in zip(*np.nonzero(cell)):
                v = pals[layer][cell[y, x]]
                rgb = ((v & 31) * 8, (v >> 5 & 31) * 8, (v >> 10 & 31) * 8)
                if 0 <= x0 + x < img.width and 0 <= y0 + y < img.height:
                    img.putpixel((x0 + x, y0 + y), rgb)
    img.save(out_png)


def main():
    ap = argparse.ArgumentParser(
        description=__doc__.split('\n', maxsplit=1)[0])
    ap.add_argument('spells')
    ap.add_argument('out')
    ap.add_argument('--jobs', type=int, default=os.cpu_count())
    ap.add_argument('--only', type=int, nargs='*')
    ap.add_argument('--sheet')
    args = ap.parse_args()
    paths = sorted(glob.glob(os.path.join(args.spells, '*.rfx')))
    if args.only:
        paths = [p for p in paths
                 if int(os.path.basename(p)[:-4]) in args.only]
    os.makedirs(os.path.join(args.out, 'fx'), exist_ok=True)
    sounds = read_sounds(os.path.join(args.spells, 'sounds.bin'))
    fast()
    with concurrent.futures.ProcessPoolExecutor(args.jobs) as pool:
        for i, (number, what) in enumerate(pool.map(
                convert, [(p, args.out, sounds) for p in paths])):
            print(f'{i + 1}/{len(paths)}: effect {number}: {what}',
                  flush=True)
    if args.sheet and paths:
        first = int(os.path.basename(paths[0])[:-4])
        sheet(os.path.join(args.out, 'fx', f'{first}.xfx'), args.sheet)


if __name__ == '__main__':
    sys.exit(main())
