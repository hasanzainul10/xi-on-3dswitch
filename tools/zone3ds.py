"""Converts a zone dump (host/zone_dump.c) into a pack for the 3DS viewer.

  py -3.12 tools/zone3ds.py <zone_XXXXXXXX.xizd> <out.xz3> [--cell 32]
                            [--game <folder> --zone N]

The pack is what platforms/3ds/zone_main.c draws. It holds:
  - textures, decoded from D3D formats, with mip levels, tiled for the
    PICA200 (RGB565, or RGBA4 when a texture has alpha)
  - the zone's triangles in world space, in square cells on the ground
    plane. Each cell has two lists of batches: the near models' and the
    far models'. A model with no far version is in both, once: a cell's
    batches are the near models' alone, then those in both, then the
    far models' alone, so that each list is a run of them. A batch is
    one texture and material, with shared vertices and 16-bit indices.
  - where the game's camera was
  - with --game and --zone, the zone's doors: each leaf of a door the
    server opens and shuts, apart from the cells, to be turned on its
    hinge. The zone file's object list (its 0x1C chunk, unscrambled as
    tools/collision3ds.py does) names a door's leaves: an object whose
    4 letters at +52 start with "_" is one, where its +16 (x, y, z)
    says, which matches the smallest instance there. Of a door's two
    leaves (one tag), the one reaching the other way from its hinge
    turns the other way (leaf_turns).

Packs are made from your own game files. Keep them on your own console.

Pack layout, little-endian:
  "XZ3P0002", cam[3], fwd[3], up[3] (floats), ntex, ncell, nbatch,
  where the texture data starts, where the geometry starts, its bytes,
  then
  each texture: format (0 RGB565, 1 RGBA4), width, height, levels,
    offset, bytes
  each cell: min[3], max[3] (floats), the near list's first batch and
    count, the far list's
  each batch: texture (~0 none), flags (1 alpha test, 2 blended,
    4 clamped), vertices, indices, vertex offset, index offset, then
    floats: origin[3], position scale, uv scale[2], uv offset[2]
  "XZ3P0003" goes on: after the batches, the doors' leaves: how many,
    then each one's tag (4 letters), hinge (x, y, z), which way it
    turns (1 or -1), its first batch and how many (batches no cell
    lists, whose geometry is the last, together). A lift (its tag
    starts with "@") is kept the same way: the middle of its platform
    where it rests, and in place of the turn how far up or down its
    other floor is.
  then the texture data and the geometry. A vertex is 16 bytes: x, y, z
  and an unused fourth, then u, v, as 16-bit integers (origin plus scale
  times them), then RGBA bytes. Offsets are from the start of their
  data.
"""
import argparse
import math
import os
import struct
import sys

import numpy as np

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))

DXT1, DXT2, DXT3, DXT4, DXT5 = (struct.unpack('<I', s)[0] for s in (
    b'DXT1', b'DXT2', b'DXT3', b'DXT4', b'DXT5'))
D3DPT_TRIANGLELIST, D3DPT_TRIANGLESTRIP = 4, 5
MAX_TEX = 256


class Reader:
    """Little-endian reads from a bytes object."""

    def __init__(self, data):
        self.data, self.at = data, 0

    def take(self, n):
        b = self.data[self.at:self.at + n]
        self.at += n
        return b

    def u32(self, n=1):
        v = struct.unpack_from(f'<{n}I', self.data, self.at)
        self.at += 4 * n
        return v if n > 1 else v[0]

    def f32(self, n):
        v = struct.unpack_from(f'<{n}f', self.data, self.at)
        self.at += 4 * n
        return v


# --- textures ---------------------------------------------------------------

def rgb565(c):
    r, g, b = (c >> 11) & 31, (c >> 5) & 63, c & 31
    return (r * 255 + 15) // 31, (g * 255 + 31) // 63, (b * 255 + 15) // 31


def dxt_colors(c0, c1, four):
    a, b = rgb565(c0), rgb565(c1)
    if four or c0 > c1:
        return [a + (255,), b + (255,),
                tuple((2 * x + y) // 3 for x, y in zip(a, b)) + (255,),
                tuple((x + 2 * y) // 3 for x, y in zip(a, b)) + (255,)]
    return [a + (255,), b + (255,),
            tuple((x + y) // 2 for x, y in zip(a, b)) + (255,), (0, 0, 0, 0)]


def dxt5_alphas(a0, a1):
    if a0 > a1:
        return [a0, a1] + [((7 - i) * a0 + i * a1) // 7 for i in range(1, 7)]
    return ([a0, a1] + [((5 - i) * a0 + i * a1) // 5 for i in range(1, 5)]
            + [0, 255])


def decode_dxt(fmt, w, h, data):
    """RGBA rows, top first."""
    return [[tuple(p) for p in row] for row in dxt_array(fmt, w, h,
                                                         data).tolist()]


def expand565(c):
    """rgb565() on an array: (..., 3) channels."""
    r, g, b = (c >> 11) & 31, (c >> 5) & 63, c & 31
    return np.stack([(r * 255 + 15) // 31, (g * 255 + 31) // 63,
                     (b * 255 + 15) // 31], -1)


def dxt_array(fmt, w, h, data):
    """decode_dxt's pixels as an (h, w, 4) uint8 array, all blocks at
    once. Blocks the data stops short of stay opaque black."""
    bw, bh = max(1, (w + 3) // 4), max(1, (h + 3) // 4)
    size = 8 if fmt == DXT1 else 16
    count = bw * bh
    have = min(len(data) // size, count)
    blk = np.zeros((count, size), np.uint8)
    blk[:have] = np.frombuffer(bytes(data[:have * size]),
                               np.uint8).reshape(-1, size)
    tail = blk[:, -8:].copy()
    c0 = tail[:, 0:2].view('<u2')[:, 0].astype(np.int64)
    c1 = tail[:, 2:4].view('<u2')[:, 0].astype(np.int64)
    idx = tail[:, 4:8].view('<u4')[:, 0].astype(np.int64)
    a, b = expand565(c0), expand565(c1)
    four = (c0 > c1) | (fmt != DXT1)
    pal = np.zeros((count, 4, 4), np.int64)
    pal[:, 0, :3], pal[:, 1, :3] = a, b
    pal[:, :2, 3] = 255
    pal[:, 2, :3] = np.where(four[:, None], (2 * a + b) // 3, (a + b) // 2)
    pal[:, 3, :3] = np.where(four[:, None], (a + 2 * b) // 3, 0)
    pal[:, 2, 3] = 255
    pal[:, 3, 3] = np.where(four, 255, 0)
    shift = 2 * np.arange(16)
    pick = (idx[:, None] >> shift) & 3
    px = np.take_along_axis(pal, pick[..., None], axis=1)
    if fmt in (DXT2, DXT3, DXT4, DXT5):
        head = np.zeros((count, 8), np.uint8)
        head[:, :8] = blk[:, :8]
        bits = head.view('<u8')[:, 0].astype(np.uint64)
        if fmt in (DXT2, DXT3):
            alpha = ((bits[:, None] >> (4 * np.arange(16, dtype=np.uint64)))
                     & np.uint64(15)).astype(np.int64) * 17
        else:
            a0 = blk[:, 0].astype(np.int64)[:, None]
            a1 = blk[:, 1].astype(np.int64)[:, None]
            i = np.arange(1, 7)
            seven = np.concatenate([a0, a1, ((7 - i) * a0 + i * a1) // 7], 1)
            i = np.arange(1, 5)
            five = np.concatenate([a0, a1, ((5 - i) * a0 + i * a1) // 5,
                                   np.zeros_like(a0), np.full_like(a0, 255)],
                                  1)
            table = np.where(a0 > a1, seven, five)
            code = ((bits >> np.uint64(16))[:, None] >>
                    (3 * np.arange(16, dtype=np.uint64))) & np.uint64(7)
            alpha = np.take_along_axis(table, code.astype(np.int64), axis=1)
        px[..., 3] = alpha
    px[have:] = (0, 0, 0, 255)
    out = px.reshape(bh, bw, 4, 4, 4).transpose(0, 2, 1, 3, 4)
    return out.reshape(bh * 4, bw * 4, 4)[:h, :w].astype(np.uint8)


def decode_plain(fmt, w, h, data):
    """RGBA rows, top first, for the uncompressed formats; None if unknown."""
    bpp = {21: 4, 22: 4, 23: 2, 24: 2, 25: 2, 26: 2}.get(fmt)
    if not bpp or len(data) < w * h * bpp:
        return None
    px = []
    for y in range(h):
        row = []
        for x in range(w):
            at = (y * w + x) * bpp
            if bpp == 4:
                b, g, r, a = data[at:at + 4]
                row.append((r, g, b, 255 if fmt == 22 else a))
                continue
            c = data[at] | data[at + 1] << 8
            if fmt == 23:
                row.append(rgb565(c) + (255,))
            elif fmt == 26:
                row.append(tuple(((c >> s) & 15) * 17 for s in (8, 4, 0, 12)))
            else:
                r, g, b = ((c >> 10) & 31, (c >> 5) & 31, c & 31)
                a = 255 if fmt == 24 or c & 0x8000 else 0
                row.append((r * 255 // 31, g * 255 // 31, b * 255 // 31, a))
        px.append(row)
    return px


def morton(x, y):
    """The PICA200's order of texels within an 8x8 tile."""
    return ((x & 1) | (y & 1) << 1 | (x & 2) << 1 | (y & 2) << 2 |
            (x & 4) << 2 | (y & 4) << 3)


def tile(px, alpha):
    """Rows (top first) as PICA200 16-bit texels, RGBA4 or RGB565.

    The rows go into 8x8 tiles bottom row first, and D3D's v is used as
    it is: the PICA200 then shows the image the way up the game does.
    """
    h, w = len(px), len(px[0])
    out = bytearray(w * h * 2)
    for ty in range(h):
        src = px[ty]
        yb = h - 1 - ty
        for tx in range(w):
            r, g, b, a = src[tx]
            if alpha:
                v = (r >> 4) << 12 | (g >> 4) << 8 | (b >> 4) << 4 | a >> 4
            else:
                v = (r >> 3) << 11 | (g >> 2) << 5 | b >> 3
            at = ((yb // 8) * (w // 8) + tx // 8) * 64 + morton(tx, yb)
            struct.pack_into('<H', out, at * 2, v)
    return bytes(out)


def resize(px, w, h):
    """Nearest texels at another size (for textures under 8 texels)."""
    sh, sw = len(px), len(px[0])
    return [[px[(y * sh) // h][(x * sw) // w] for x in range(w)]
            for y in range(h)]


def halve(px):
    """A box filter to half the size, in each direction that is over 1."""
    h, w = len(px), len(px[0])
    nw, nh = max(1, w // 2), max(1, h // 2)
    out = []
    for y in range(nh):
        row = []
        for x in range(nw):
            s = [px[min(h - 1, 2 * y + dy)][min(w - 1, 2 * x + dx)]
                 for dy in (0, 1) for dx in (0, 1)]
            row.append(tuple((sum(p[c] for p in s) + 2) // 4
                             for c in range(4)))
        out.append(row)
    return out


def convert_texture(fmt, w, h, data):
    """A texture's format, size, mip levels and tiled texels.

    The top level is at most MAX_TEX wide and tall, and the levels go down
    until the smaller side is 8, as citro3d's C3D_TexInitMipmap lays them
    out.
    """
    if fmt in (DXT1, DXT2, DXT3, DXT4, DXT5):
        px = decode_dxt(fmt, w, h, data)
    else:
        px = decode_plain(fmt, w, h, data)
    if px is None:
        px = [[(128, 128, 128, 255)] * max(w, 1) for _ in range(max(h, 1))]
    while len(px[0]) > MAX_TEX or len(px) > MAX_TEX:
        px = halve(px)
    if len(px[0]) < 8 or len(px) < 8:
        px = resize(px, max(8, len(px[0])), max(8, len(px)))
    alpha = any(p[3] < 250 for row in px for p in row)
    w, h = len(px[0]), len(px)
    levels, out = 0, bytearray()
    while True:
        out += tile(px, alpha)
        levels += 1
        if min(len(px[0]), len(px)) <= 8:
            break
        px = halve(px)
    return (1 if alpha else 0), w, h, levels, bytes(out)


# --- geometry ---------------------------------------------------------------

def transform(m, x, y, z):
    """D3D row vectors: p * M."""
    return (x * m[0] + y * m[4] + z * m[8] + m[12],
            x * m[1] + y * m[5] + z * m[9] + m[13],
            x * m[2] + y * m[6] + z * m[10] + m[14])


def triangles(prim, count):
    """Vertex indices of a list's or a strip's triangles."""
    if prim == D3DPT_TRIANGLELIST:
        for i in range(count):
            yield 3 * i, 3 * i + 1, 3 * i + 2
    else:
        for i in range(count):
            yield (i, i + 1, i + 2) if i % 2 == 0 else (i + 1, i, i + 2)


def camera(view):
    """Position, forward and up in the world, from a D3D view matrix."""
    right = (view[0], view[4], view[8])
    up = (view[1], view[5], view[9])
    fwd = (view[2], view[6], view[10])
    t = (view[12], view[13], view[14])
    pos = tuple(-(t[0] * right[i] + t[1] * up[i] + t[2] * fwd[i])
                for i in range(3))
    return pos, fwd, up


def quantize(x, origin, scale):
    return max(-32767, min(32767, round((x - origin) / scale)))


def step_over(need):
    """The power of two at or over need."""
    return 2.0 ** math.ceil(math.log2(max(need, 1e-6)))


def cell_grids(boxes):
    """Each cell's (org, scale), shared by its batches.

    The 3DS draws each batch with its own transform. Where two batches
    meet, their edges round apart by a fraction of a pixel, and the sky
    shows through the gap as a flickering dot. Batches that share a
    transform round the same, so a cell's batches share one. The step
    is a power of two and each origin a whole number of steps, so cells
    of the same step put a vertex at the same place. Most cells take the
    zone's usual step; a cell too large for it takes a larger one.
    """
    need = {c: max(h - l for l, h in zip(*box)) / 2 / 32000
            for c, box in boxes.items()}
    usual = step_over(sorted(need.values())[len(need) // 2]) if need else 1
    grids = {}
    for c, (lo, hi) in boxes.items():
        scale = max(usual, step_over(need[c]))
        grids[c] = ([round((a + b) / 2 / scale) * scale
                     for a, b in zip(lo, hi)], scale)
    return grids


class Batch:
    """Triangles of one cell, texture and material, with shared vertices."""

    def __init__(self):
        self.index = {}
        self.verts = []
        self.tris = []

    def full(self):
        return len(self.verts) > 65535 - 3

    def add(self, tri):
        ids = []
        for v in tri:
            i = self.index.get(v)
            if i is None:
                i = self.index[v] = len(self.verts)
                self.verts.append(v)
            ids.append(i)
        self.tris.append(ids)

    def pack(self, grid=None):
        """Vertex and index bytes, and the quantization: org, scale, uv.
        grid: the cell's (org, scale), shared by its batches, or None for
        the batch's own."""
        if grid:
            org, scale = grid
        else:
            lo = [min(v[0][i] for v in self.verts) for i in range(3)]
            hi = [max(v[0][i] for v in self.verts) for i in range(3)]
            org = [(a + b) / 2 for a, b in zip(lo, hi)]
            scale = max(max(b - a for a, b in zip(lo, hi)) / 2 / 32767, 1e-6)
        ulo = [min(v[i + 1] for v in self.verts) for i in range(2)]
        uhi = [max(v[i + 1] for v in self.verts) for i in range(2)]
        uvo = [(a + b) / 2 for a, b in zip(ulo, uhi)]
        uvs = [max((b - a) / 2 / 32767, 1e-6) for a, b in zip(ulo, uhi)]
        vb = bytearray()
        for p, u, v, c in self.verts:
            vb += struct.pack('<3h2x2h4B',
                              *(quantize(p[i], org[i], scale)
                                for i in range(3)),
                              quantize(u, uvo[0], uvs[0]),
                              quantize(v, uvo[1], uvs[1]), *c)
        ib = struct.pack(f'<{3 * len(self.tris)}H',
                         *(i for t in self.tris for i in t))
        return bytes(vb), ib, org, scale, uvs, uvo


def read_dump(data):
    r = Reader(data)
    if r.take(8) != b'XIZD0002':
        raise SystemExit('not a zone dump (XIZD0002): dump the zone again')
    view = r.f32(16)
    ninst, nvb, ntex = r.u32(3)
    textures = []
    for _ in range(ntex):
        fmt, w, h, n = r.u32(4)
        textures.append(convert_texture(fmt, w, h, r.take(n)))
    vbs = []
    for _ in range(nvb):
        n = r.u32()
        vbs.append(r.take(n))
    instances = []
    for _ in range(ninst):
        world = r.f32(16)
        flags, nnear, nfar = r.u32(3)
        subs = [r.u32(5) for _ in range(nnear + nfar)]
        instances.append((world, flags, subs[:nnear], subs[nnear:]))
    return view, textures, vbs, instances


def material(iflags, sflags):
    return ((1 if iflags & 1 else 0) |
            (2 if sflags & 1 or iflags & 8 else 0) |
            (4 if iflags & 2 else 0))


def vertices(data, world, tri):
    out = []
    for i in tri:
        x, y, z = struct.unpack_from('<3f', data, i * 36)
        b, g, r, a = data[i * 36 + 24:i * 36 + 28]
        u, v = struct.unpack_from('<2f', data, i * 36 + 28)
        out.append((transform(world, x, y, z), u, v, (r, g, b, a)))
    return tuple(out)


# the batches of a cell: the near models' alone, the models with no far
# version (in both lists), and the far models' alone
NEAR, BOTH, FAR = 0, 1, 2


class Zone:
    """Batches by (cell, part) and (texture, material), and cell boxes."""

    def __init__(self, cell_size):
        self.cell_size = cell_size
        self.lists = {}
        self.boxes = {}

    def add(self, part, key, verts):
        p = [v[0] for v in verts]
        if p[0] == p[1] or p[1] == p[2] or p[0] == p[2]:
            return 0
        cell = (int(sum(q[0] for q in p) / 3 // self.cell_size),
                int(sum(q[2] for q in p) / 3 // self.cell_size))
        runs = self.lists.setdefault((cell, part), {}).setdefault(key, [])
        if not runs or runs[-1].full():
            runs.append(Batch())
        runs[-1].add(verts)
        lo, hi = self.boxes.get(cell, ([1e30] * 3, [-1e30] * 3))
        self.boxes[cell] = ([min(lo[i], *(q[i] for q in p)) for i in range(3)],
                            [max(hi[i], *(q[i] for q in p)) for i in range(3)])
        return 1

    def gather(self, instances, vbs):
        """Every instance's models: its near and far ones, or its only one
        once for both lists. The triangles near and far."""
        tris = [0, 0, 0]
        for world, iflags, near_subs, far_subs in instances:
            if far_subs:
                parts = ((NEAR, near_subs), (FAR, far_subs))
            else:
                parts = ((BOTH, near_subs),)
            for part, subs in parts:
                for vb, tex, prim, count, sflags in subs:
                    key = (tex, material(iflags, sflags))
                    for tri in triangles(prim, count):
                        tris[part] += self.add(
                            part, key, vertices(vbs[vb], world, tri))
        return tris[NEAR] + tris[BOTH], tris[BOTH] + tris[FAR]


NODE, NODE_SIZE, TAG, PLACE = 0x20, 0x64, 52, 16
NEAR_ENOUGH = 0.1


def door_leaves(game, zone_number):
    """(tag, x, y, z, turn) of each leaf of the zone's doors."""
    # pylint: disable=import-outside-toplevel
    import collision3ds
    import xidat
    import xifiles
    files = xifiles.Files(game)
    path = collision3ds.zone_file(files, zone_number)
    if not path or not os.path.exists(path):
        return []
    with open(path, 'rb') as f:
        data = f.read()
    with open(xifiles.IMAGE, 'rb') as f:
        keys = collision3ds.key_table(f.read())
    leaves = []
    for at, _, kind, size in xidat.chunks(data):
        if kind != 0x1C:
            continue
        b = collision3ds.unscramble(data[at + 16:at + size], keys)
        nodes = struct.unpack_from('<I', b, 4)[0] & 0xFFFFFF
        for i in range(nodes):
            n = b[NODE + i * NODE_SIZE:NODE + (i + 1) * NODE_SIZE]
            if len(n) < NODE_SIZE or n[TAG:TAG + 1] not in (b'_', b'@'):
                continue
            name = n[:16].split(b'\0')[0].strip()
            x, y, z = struct.unpack_from('<3f', n, PLACE)
            lift = n[TAG:TAG + 1] == b'@'
            leaves.append((bytes(n[TAG:TAG + 4]), x, y, z,
                           0.0 if lift else
                           -1.0 if name.endswith(b'-r') else 1.0))
    return leaves


def leaf_of(world, leaves):
    for k, (_, x, y, z, _) in enumerate(leaves):
        if (abs(world[12] - x) < NEAR_ENOUGH and
                abs(world[13] - y) < NEAR_ENOUGH and
                abs(world[14] - z) < NEAR_ENOUGH):
            return k
    return -1


def leaf_batches(instance, vbs):
    """A leaf's near model, in batches by texture and material."""
    world, iflags, near_subs, _ = instance
    keyed = {}
    for vb, tex, prim, count, sflags in near_subs:
        key = (tex, material(iflags, sflags))
        runs = keyed.setdefault(key, [])
        for tri in triangles(prim, count):
            verts = vertices(vbs[vb], world, tri)
            p = [v[0] for v in verts]
            if p[0] == p[1] or p[1] == p[2] or p[0] == p[2]:
                continue
            if not runs or runs[-1].full():
                runs.append(Batch())
            runs[-1].add(verts)
    return keyed


# Each zone's lifts, as LandSandBoat's data/zones/<zone>/npcs.yaml has
# them: the platform's x and z, its lower and upper doors' heights (the
# floors; up is -y), and whether it is "reversed", its up motion taking it
# down. A sixth number is the trip itself, where the doors' heights do
# not give it. Palborough Mines' lift rests at 0.85 (its node, and the
# collision mesh's floor in the shaft), and the landing at its other end
# is the collision mesh's floor at -32.0 beside the shaft. The doors'
# heights would stop it 10.6 units short of that.
LIFTS = {
    237: [(-56.0, 12.0, 0.0, -12.098, False),
          (-56.0, -12.0, 0.0, -12.098, False)],
    9: [(300.0, -60.0, 30.0, -2.0, True),
        (140.0, -340.0, 46.0, 13.5, True),
        (260.0, 300.0, 46.0, 14.0, True),
        (270.0, 350.0, 14.074, -1.925, True),
        (210.0, 290.0, 14.074, -1.925, True),
        (310.0, 290.0, 14.074, -1.925, True),
        (250.0, 250.0, 14.074, -1.925, True),
        (-340.0, -220.0, 46.0, -2.3, True),
        (-20.0, 20.0, 30.0, -2.15, True),
        (-340.0, 340.0, 46.0, -2.2, True),
        (-300.0, 340.0, 46.0, -2.2, True)],
    141: [(3.938, 98.0, -43.051, -55.284, True)],
    143: [(179.03, 62.612, -14.194, -36.407, True, -32.85)],
    149: [(24.305, -146.155, -4.457, -11.387, True)],
}
# a lift's doors stand this far up from its platform, which is its origin
LIFT_FLOOR = -2.0
LIFT_NEAR = 3.0


def lift_entry(zone, x, y, z):
    """A lift's tag, floor and trip as the pack keeps them, or None.

    The floor kept is its platform's, its origin, where it rests in the
    dump; the trip is how far its other door is from the one it rests by
    (the door nearest LIFT_FLOOR above it), unless LIFTS gives it; the
    tag "@up" or "@dn" says
    which way its up motion (status 10) takes it.
    """
    for lx, lz, lower, upper, reversed_, *trip in LIFTS.get(zone, ()):
        if abs(lx - x) > LIFT_NEAR or abs(lz - z) > LIFT_NEAR:
            continue
        rest = min((lower, upper), key=lambda f: abs(f - (y + LIFT_FLOOR)))
        other = upper if rest == lower else lower
        tag = (b'@dn' if reversed_ else b'@up') + bytes(1)
        return tag, y, trip[0] if trip else other - rest
    return None


def leaf_turns(doors, leaves):
    """Which way each leaf turns, so that a door's leaves open together.

    The leaves of one door (one tag) reach from their hinges toward each
    other. The game marks the second by its name, by a mirrored scale or
    by a half turn, so its geometry is what tells: a leaf reaching the
    other way from the door's first turns the other way.
    """
    reach, turns, first = {}, {}, {}
    for k, keyed in doors.items():
        sx = sz = n = 0.0
        for runs in keyed.values():
            for b in runs:
                for v in b.verts:
                    sx += v[0][0]
                    sz += v[0][2]
                    n += 1
        _, x, _, z, _ = leaves[k]
        reach[k] = (sx / n - x, sz / n - z) if n else (0.0, 0.0)
    for k in sorted(doors):
        tag, turn = leaves[k][0], leaves[k][4]
        if tag[:1] == b'@':
            continue
        if tag not in first:
            first[tag] = k
            turns[k] = turn
            continue
        ref = first[tag]
        dot = reach[k][0] * reach[ref][0] + reach[k][1] * reach[ref][1]
        turns[k] = turns[ref] if dot >= 0 else -turns[ref]
    return turns


def sides(keyed):
    """The sides of a leaf's box: x, y, z."""
    p = [v[0] for runs in keyed.values() for b in runs for v in b.verts]
    if not p:
        return (0.0, 0.0, 0.0)
    return tuple(max(v[i] for v in p) - min(v[i] for v in p)
                 for i in range(3))


def leaf_size(keyed):
    """The longest side of a leaf's box."""
    return max(sides(keyed))


def flat(keyed):
    """Whether a piece is a platform: no taller than half its width."""
    x, y, z = sides(keyed)
    return y <= max(x, z) / 2


def leaf_instances(instances, vbs, leaves):
    """Each leaf's instances: (size, index, batches) of each.

    A room piece can have its origin where a leaf's node is. Of the
    instances there, the smallest is the leaf. A lift is every flat one
    there (Palborough Mines' is a cage and a floor apart), as a shaft's
    walls can stand there too.
    """
    found = {}
    for i, inst in enumerate(instances):
        k = leaf_of(inst[0], leaves)
        if k >= 0:
            keyed = leaf_batches(inst, vbs)
            found.setdefault(k, []).append((leaf_size(keyed), i, keyed))
    for k, matches in found.items():
        lift = [m for m in matches if flat(m[2])]
        if leaves[k][0][:1] != b'@' or not lift:
            found[k] = [min(matches, key=lambda m: m[:2])]
        else:
            found[k] = lift
    return found


def pick_leaves(instances, vbs, leaves):
    """Each leaf's batches, and the instances left for the zone."""
    doors, taken = {}, set()
    for k, matches in leaf_instances(instances, vbs, leaves).items():
        doors[k] = {}
        for _, i, keyed in matches:
            for key, runs in keyed.items():
                doors[k].setdefault(key, []).extend(runs)
            taken.add(i)
    return doors, [inst for i, inst in enumerate(instances)
                   if i not in taken]


def middle(keyed):
    """The x and z of the middle of a lift's box."""
    p = [v[0] for runs in keyed.values() for b in runs for v in b.verts]
    return ((min(v[0] for v in p) + max(v[0] for v in p)) / 2,
            (min(v[2] for v in p) + max(v[2] for v in p)) / 2)


def convert(dump, out, cell_size, leaves=(), zone_number=None):
    view, textures, vbs, instances = read_dump(dump)
    zone = Zone(cell_size)
    doors = {}
    if leaves:
        doors, instances = pick_leaves(instances, vbs, leaves)
    near_tris, far_tris = zone.gather(instances, vbs)

    tex_blob, tex_table = bytearray(), []
    for fmt, w, h, levels, data in textures:
        tex_table.append((fmt, w, h, levels, len(tex_blob), len(data)))
        tex_blob += data
        tex_blob += bytes(-len(tex_blob) % 128)
    geo, cell_table, batch_table = bytearray(), [], []
    grids = cell_grids(zone.boxes)
    for cell in sorted(zone.boxes):
        starts = []
        for part in (NEAR, BOTH, FAR):
            starts.append(len(batch_table))
            keyed = zone.lists.get((cell, part), {})
            # opaque first, blended last
            for key in sorted(keyed, key=lambda k: (k[1] & 2, k[0])):
                for b in keyed[key]:
                    vb, ib, org, scale, uvs, uvo = b.pack(grids[cell])
                    voff = len(geo)
                    geo += vb
                    geo += bytes(-len(geo) % 16)
                    ioff = len(geo)
                    geo += ib
                    geo += bytes(-len(geo) % 16)
                    batch_table.append((key[0], key[1], len(b.verts),
                                        len(ib) // 2, voff, ioff,
                                        *org, scale, *uvs, *uvo))
        # in a row: the near list is the first two parts, the far the last
        end = len(batch_table)
        lists = [starts[NEAR], starts[FAR] - starts[NEAR], starts[BOTH],
                 end - starts[BOTH]]
        lo, hi = zone.boxes[cell]
        cell_table.append((lo, hi, lists))
    turns = leaf_turns(doors, leaves)
    door_table = []
    for k in sorted(doors):
        first = len(batch_table)
        for key in sorted(doors[k], key=lambda q: (q[1] & 2, q[0])):
            for b in doors[k][key]:
                vb, ib, org, scale, uvs, uvo = b.pack()
                voff = len(geo)
                geo += vb
                geo += bytes(-len(geo) % 16)
                ioff = len(geo)
                geo += ib
                geo += bytes(-len(geo) % 16)
                batch_table.append((key[0], key[1], len(b.verts),
                                    len(ib) // 2, voff, ioff,
                                    *org, scale, *uvs, *uvo))
        tag, x, y, z, _ = leaves[k]
        if tag[:1] == b'@':
            lift = lift_entry(zone_number, x, y, z)
            if not lift:
                del batch_table[first:]
                continue
            tag, y, turn = lift
            x, z = middle(doors[k])
        else:
            turn = turns[k]
        door_table.append((tag, x, y, z, turn, first,
                           len(batch_table) - first))

    cam, fwd, up = camera(view)
    head = bytearray(b'XZ3P0003' if leaves else b'XZ3P0002')
    head += struct.pack('<9f', *cam, *fwd, *up)
    head += struct.pack('<6I', len(tex_table), len(cell_table),
                        len(batch_table), 0, 0, len(geo))
    for t in tex_table:
        head += struct.pack('<6I', *t)
    for lo, hi, lists in cell_table:
        head += struct.pack('<6f4I', *lo, *hi, *lists)
    for b in batch_table:
        head += struct.pack('<6I8f', *b)
    if leaves:
        head += struct.pack('<I', len(door_table))
        for d in door_table:
            head += struct.pack('<4s4f2I', *d)
    tex_start = len(head) + (-len(head) % 128)
    struct.pack_into('<2I', head, 56, tex_start, tex_start + len(tex_blob))
    with open(out, 'wb') as f:
        f.write(head + bytes(-len(head) % 128))
        f.write(tex_blob)
        f.write(geo)
    print(f'{out}: {near_tris} triangles near, {far_tris} far, '
          f'{len(cell_table)} cells, {len(batch_table)} batches, '
          f'{len(tex_table)} textures ({len(tex_blob) >> 10} KB), '
          f'geometry {len(geo) >> 10} KB, {len(door_table)} door leaves')


def main():
    ap = argparse.ArgumentParser(
        description=__doc__.split('\n', maxsplit=1)[0])
    ap.add_argument('dump')
    ap.add_argument('out')
    ap.add_argument('--cell', type=float, default=32.0,
                    help='cell size on the ground, in game units')
    ap.add_argument('--game', help='the game folder, for the doors')
    ap.add_argument('--zone', type=int, help="the dump's zone")
    a = ap.parse_args()
    leaves = door_leaves(a.game, a.zone) if a.game and a.zone is not None \
        else []
    with open(a.dump, 'rb') as f:
        convert(f.read(), a.out, a.cell, leaves, a.zone)


if __name__ == '__main__':
    sys.exit(main())
