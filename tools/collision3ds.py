"""Each zone's collision mesh, for the 3DS client to walk on.

  py -3.12 tools/collision3ds.py <game folder> --out <folder> [--zones N...]
      [--image <FFXiMain>]

The game does not walk on the zone's drawn model. Its zone file (100 +
the zone, or 83635 + the zone from 256) has a ZoneDef chunk (type 0x1C) holding
an invisible triangle mesh, and the client moves a sphere for the body
against it: standing on what is under it, stopped by what it runs into.

The chunk is scrambled: from byte 8, runs of 16 to 23 bytes are xor'd
with 0xFF or left, as a key from a table in the client steps through
them (the table is found by its first bytes in the client image), and
the first 16 bytes of each of the nodes after +0x20 (0x64 bytes each)
are xor'd with 0x55.

Then, as LandSandBoat's navmesh builder and xi-tools read it: the first
non-zero word from +8 points at the collision's head, whose words at
+0x0C and +0x10 bound the lists a grid of cells points at, one after
another, read here in turn (some zones' grids, Port Jeuno's, point
elsewhere). A list ends in a zero: a word of where it is, then pairs of
a transform (16 floats, column-major, to world) and a
mesh. A mesh is where its vertices are (3 floats each), its normals and
its triangles, the triangles' count (16 bits) and flags (16 bits, 1:
the camera sees through its walls). The transform's word at +0xA4
holds which of the zone's maps the mesh is on: bits 3-5, and 26-27 above
them (the client's map reads it there). A triangle is four 16-bit words: its
three vertices in their low 14 bits, then its normal; bit 0x4000 of its
third word is the game's wall bit. The top bits of the four words are
the surface's kind, the fourth's highest (FFXiMain 0x101684be): 9 is
water, where the client lets us fish.

Written for the 3DS, in cells CELL units square:

  <out>/zones/<zone>.col
    "XC3C0002", x and z of the first cell's corner (floats), CELL
    (float), cells across and down (16 bits each), the triangles in all
    (32 bits); then each cell, row by row: where its triangles start
    (32 bits, from the file's start) and how many (32 bits); then each
    cell's triangles: the cell's height (float) and then its triangles,
    nine 16-bit numbers (x, y, z three times, in 1/32 units from the
    cell's corner and height) and a 16-bit flag word (1: the camera
    sees through it; bits 4-7: the surface's kind; bits 8-12: the
    zone's map it is on)

A triangle goes in each cell its box covers.

  <out>/zones/mh<room>.col, the same, for each Mog House room (the model
  the zone-in names, as tools/zonedump3ds.py dumps it). Its file is not
  the zone rule's. ROOM_FILES is each room's, found by matching each
  file's mesh with the room's dumped pack.

Made from your own game files. Keep them on your own console.
"""
import argparse
import math
import os
import struct
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import xidat  # noqa: E402  pylint: disable=wrong-import-position
import xifiles  # noqa: E402  pylint: disable=wrong-import-position

KEY_SIG = bytes([0xE2, 0xE5, 0x06, 0xA9, 0xED, 0x26, 0xF4, 0x42,
                 0x15, 0xF4, 0x81, 0x7F])
CELL = 16.0
UNIT = 32.0
MAGIC = b'XC3C0002'
# no zone reaches this far (yalms): a mesh placed farther, as one of
# Ceizak Battlegrounds' is, millions away, is left out
FAR = 8192
ZONES = 300
# areas only an event scene uses; their file is at 100 + the number
SCENE_AREAS = (541,)
# The Mog House rooms' files: 100 + the room for the towns' rooms
ROOM_FILES = {room: 100 + room for room in
              (199, 214, 219, 256, 257, 258, 288, 289, 290, 291, 292)}
ROOM_FILES.update({615: 83806, 616: 83807, 617: 83808, 618: 83809,
                   745: 83936})
CAMERA_SEES_THROUGH = 1
KIND_SHIFT = 4
MAP_SHIFT = 8


def key_table(image):
    at = image.find(KEY_SIG)
    if at < 0:
        raise SystemExit('no collision key table in the client image')
    return image[at:at + 256]


def unscramble(block, keys):
    b = bytearray(block)
    if len(b) < 0x20 or b[3] < 0x1B:
        return b
    end = min(struct.unpack_from('<I', b, 0)[0] & 0xFFFFFF, len(b))
    key, step, at = keys[b[7] ^ 0xFF], 0, 8
    while at < end:
        run = ((key >> 4) & 7) + 16
        if key & 1 and at + run < end:
            for i in range(at, at + run):
                b[i] ^= 0xFF
        step += 1
        key += step
        at += run
    nodes = struct.unpack_from('<I', b, 4)[0] & 0xFFFFFF
    for i in range(nodes):
        for j in range(16):
            if 0x20 + i * 0x64 + j < len(b):
                b[0x20 + i * 0x64 + j] ^= 0x55
    return b


def word(b, at):
    return struct.unpack_from('<I', b, at)[0] if 0 <= at <= len(b) - 4 \
        else 0


def mesh_triangles(b, transform, mesh):
    """A placed mesh's triangles in the world: ((p0, p1, p2), flags)."""
    m = struct.unpack_from('<16f', b, transform)
    verts, norms, tris, count, flags = struct.unpack_from('<IIIhh', b, mesh)
    w = word(b, transform + 0xA4)
    on_map = (((w >> 26) & 3) << 3 | (w >> 3) & 7) << MAP_SHIFT
    nverts = (norms - verts) // 12
    if nverts <= 0 or count <= 0:
        return []
    points = []
    for i in range(nverts):
        x, y, z = struct.unpack_from('<3f', b, verts + 12 * i)
        points.append((m[0] * x + m[4] * y + m[8] * z + m[12],
                       m[1] * x + m[5] * y + m[9] * z + m[13],
                       m[2] * x + m[6] * y + m[10] * z + m[14]))
    out = []
    for i in range(count):
        w = struct.unpack_from('<4H', b, tris + 8 * i)
        idx = [v & 0x3FFF for v in w[:3]]
        if max(idx) >= nverts:
            continue
        see_through = flags & 1 and w[2] & 0x4000
        kind = sum((w[k] >> 15) << k for k in range(4))
        out.append((tuple(points[k] for k in idx),
                    (CAMERA_SEES_THROUGH if see_through else 0) |
                    kind << KIND_SHIFT | on_map))
    return out


def triangles(b):
    """Every collision triangle of an unscrambled ZoneDef, once."""
    at = 8
    while at < 0x20 and not word(b, at):
        at += 4
    head = word(b, at)
    if not 0 < head < len(b):
        return []
    start, end = word(b, head + 0x0C), word(b, head + 0x10)
    if not 0 < start < end <= len(b):
        return []
    placed, out, at = set(), [], start
    while at < end:
        entry = []
        while at < end and word(b, at):
            entry.append(word(b, at))
            at += 4
        at += 4
        for k in range(1, len(entry) - 1, 2):
            pair = (entry[k], entry[k + 1])
            if pair in placed or not all(0 < v < len(b) for v in pair):
                continue
            placed.add(pair)
            out += mesh_triangles(b, *pair)
    return [t for t in out
            if all(abs(v) < FAR for point in t[0] for v in point)]


def write(path, tris):
    xs = [p[0] for t, _ in tris for p in t]
    zs = [p[2] for t, _ in tris for p in t]
    x0, z0 = math.floor(min(xs) / CELL) * CELL, \
        math.floor(min(zs) / CELL) * CELL
    across = int((max(xs) - x0) // CELL) + 1
    down = int((max(zs) - z0) // CELL) + 1
    cells = [[] for _ in range(across * down)]
    for t, flags in tris:
        cx = [int((p[0] - x0) // CELL) for p in t]
        cz = [int((p[2] - z0) // CELL) for p in t]
        for z in range(min(cz), max(cz) + 1):
            for x in range(min(cx), max(cx) + 1):
                cells[z * across + x].append((t, flags))
    head = MAGIC + struct.pack('<3f2HI', x0, z0, CELL, across, down,
                               len(tris))
    index, body = bytearray(), bytearray()
    start = len(head) + 8 * len(cells)
    for k, cell in enumerate(cells):
        index += struct.pack('<2I', start + len(body), len(cell))
        if not cell:
            continue
        cx, cz = x0 + (k % across) * CELL, z0 + (k // across) * CELL
        base = min(p[1] for t, _ in cell for p in t)
        body += struct.pack('<f', base)
        for t, flags in cell:
            q = []
            for p in t:
                q += [round((p[0] - cx) * UNIT), round((p[1] - base) * UNIT),
                      round((p[2] - cz) * UNIT)]
            q = [max(-32768, min(32767, v)) for v in q]
            body += struct.pack('<9hH', *q, flags)
    with open(path, 'wb') as f:
        f.write(head + index + body)


def zone_file(files, zone):
    """The zone's DAT: 83635 + zone from zone 256 on, else 100 + zone.

    The scene-only areas (541) have no table entry; their file is at
    100 + zone on installs that keep it there.
    """
    if zone >= 256:
        path = files.path(83635 + zone)
        if path and os.path.exists(path):
            return path
    return files.path(100 + zone)


def main():
    ap = argparse.ArgumentParser(
        description=__doc__.split('\n', maxsplit=1)[0])
    ap.add_argument('game')
    ap.add_argument('--out', required=True)
    ap.add_argument('--zones', nargs='*', type=int, default=[])
    ap.add_argument('--image', default=xifiles.IMAGE,
                    help='the unpacked FFXiMain, for the key table')
    args = ap.parse_args()
    files = xifiles.Files(args.game)
    with open(args.image, 'rb') as f:
        keys = key_table(f.read())
    out = os.path.join(args.out, 'zones')
    os.makedirs(out, exist_ok=True)
    total = 0
    todo = [(f'zone {z}', zone_file(files, z), f'{z}.col')
            for z in args.zones or [*range(ZONES), *SCENE_AREAS]]
    if not args.zones:
        todo += [(f'Mog House room {r}', files.path(f), f'mh{r}.col')
                 for r, f in sorted(ROOM_FILES.items())]
    for name, path, dst in todo:
        if not path or not os.path.exists(path):
            continue
        with open(path, 'rb') as f:
            data = f.read()
        tris = []
        for at, _, kind, size in xidat.chunks(data):
            if kind == 0x1C:
                tris += triangles(unscramble(data[at + 16:at + size], keys))
        if not tris:
            continue
        dst = os.path.join(out, dst)
        write(dst, tris)
        total += os.path.getsize(dst)
        print(f'{name}: {len(tris)} triangles, '
              f'{os.path.getsize(dst) / 1e6:.1f} MB')
    print(f'{total / 1e6:.1f} MB in {out}')


if __name__ == '__main__':
    main()
