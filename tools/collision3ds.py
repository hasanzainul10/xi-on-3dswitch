"""Each zone's collision mesh, for the 3DS client to walk on.

  py -3.12 tools/collision3ds.py <game folder> --out <folder> [--zones N...]
      [--image <FFXiMain>] [--jobs N]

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
import multiprocessing
import os
import struct
import sys

import numpy as np

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import freemem  # noqa: E402  pylint: disable=wrong-import-position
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
# one worker's memory at its peak: zone 35, the largest, took 752 MB
WORKER_MB = 800
KIND_SHIFT = 4
MAP_SHIFT = 8


def key_table(image):
    at = image.find(KEY_SIG)
    if at < 0:
        raise SystemExit('no collision key table in the client image')
    return image[at:at + 256]


def unscramble(block, keys):
    b = np.frombuffer(bytearray(block), np.uint8)
    if len(b) < 0x20 or b[3] < 0x1B:
        return b.tobytes()
    end = min(struct.unpack_from('<I', b, 0)[0] & 0xFFFFFF, len(b))
    key, step, at = keys[b[7] ^ 0xFF], 0, 8
    while at < end:
        run = ((key >> 4) & 7) + 16
        if key & 1 and at + run < end:
            b[at:at + run] ^= 0xFF
        step += 1
        key += step
        at += run
    nodes = struct.unpack_from('<I', b, 4)[0] & 0xFFFFFF
    for i in range(nodes):
        at = 0x20 + i * 0x64
        if at >= len(b):
            break
        b[at:at + 16] ^= 0x55
    return b.tobytes()


def word(b, at):
    return struct.unpack_from('<I', b, at)[0] if 0 <= at <= len(b) - 4 \
        else 0


def mesh_triangles(b, transform, mesh):
    """A placed mesh's triangles in the world: their corners (n, 3, 3)
    and flag words (n)."""
    m = struct.unpack_from('<16f', b, transform)
    verts, norms, tris, count, flags = struct.unpack_from('<IIIhh', b, mesh)
    w = word(b, transform + 0xA4)
    on_map = (((w >> 26) & 3) << 3 | (w >> 3) & 7) << MAP_SHIFT
    nverts = (norms - verts) // 12
    if nverts <= 0 or count <= 0:
        return None
    v = np.frombuffer(b, '<f4', nverts * 3, verts).reshape(-1, 3)
    x, y, z = (v[:, k].astype(np.float64) for k in range(3))
    # The sums run in this order, in doubles, so each corner comes out
    # the same to the bit as the 3DS build has always written it.
    points = np.stack([m[0] * x + m[4] * y + m[8] * z + m[12],
                       m[1] * x + m[5] * y + m[9] * z + m[13],
                       m[2] * x + m[6] * y + m[10] * z + m[14]], axis=1)
    w = np.frombuffer(b, '<u2', count * 4, tris).reshape(-1, 4)
    idx = (w[:, :3] & 0x3FFF).astype(np.intp)
    w = w[idx.max(axis=1) < nverts]
    idx = idx[idx.max(axis=1) < nverts]
    out = np.zeros(len(w), np.uint16) | on_map
    if flags & 1:
        out |= np.where(w[:, 2] & 0x4000, CAMERA_SEES_THROUGH, 0).astype(
            np.uint16)
    for k in range(4):
        out |= (w[:, k] >> 15) << (k + KIND_SHIFT)
    return points[idx], out


def triangles(b):
    """Every collision triangle of an unscrambled ZoneDef, once: their
    corners (n, 3, 3) and flag words (n)."""
    none = np.empty((0, 3, 3)), np.empty(0, np.uint16)
    at = 8
    while at < 0x20 and not word(b, at):
        at += 4
    head = word(b, at)
    if not 0 < head < len(b):
        return none
    start, end = word(b, head + 0x0C), word(b, head + 0x10)
    if not 0 < start < end <= len(b):
        return none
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
            got = mesh_triangles(b, *pair)
            if got is not None:
                out.append(got)
    if not out:
        return none
    pts = np.concatenate([p for p, _ in out])
    flags = np.concatenate([f for _, f in out])
    near = (np.abs(pts) < FAR).all(axis=(1, 2))
    return pts[near], flags[near]


def write(path, pts, flags):
    """Writes the .col file of triangles' corners pts (n, 3, 3) and flag
    words. The numbers match a plain Python loop's to the bit: Python's
    // and round() work on floats as numpy's floor_divide and rint do."""
    xs, zs = pts[:, :, 0], pts[:, :, 2]
    x0 = math.floor(float(xs.min()) / CELL) * CELL
    z0 = math.floor(float(zs.min()) / CELL) * CELL
    across = int((float(xs.max()) - x0) // CELL) + 1
    down = int((float(zs.max()) - z0) // CELL) + 1
    cx = ((xs - x0) // CELL).astype(np.int64)
    cz = ((zs - z0) // CELL).astype(np.int64)
    x_lo, z_lo = cx.min(axis=1), cz.min(axis=1)
    wide = cx.max(axis=1) - x_lo + 1
    many = wide * (cz.max(axis=1) - z_lo + 1)
    # one entry per triangle and cell its box covers, a triangle's
    # cells row by row; a stable sort by cell keeps each cell's
    # triangles in their order
    tri = np.repeat(np.arange(len(pts)), many)
    j = np.arange(len(tri)) - np.repeat(np.cumsum(many) - many, many)
    cell = (z_lo[tri] + j // wide[tri]) * across + x_lo[tri] + j % wide[tri]
    order = np.argsort(cell, kind='stable')
    tri, cell = tri[order], cell[order]
    ncells = across * down
    counts = np.bincount(cell, minlength=ncells)
    used = np.flatnonzero(counts)
    firsts = np.cumsum(counts) - counts
    bases = np.minimum.reduceat(pts[tri, :, 1].min(axis=1), firsts[used])
    base = np.zeros(ncells)
    base[used] = bases
    corner = np.stack([x0 + (cell % across) * CELL, base[cell],
                       z0 + (cell // across) * CELL], axis=1)
    q = np.rint((pts[tri] - corner[:, None, :]) * UNIT)
    rec = np.empty(len(tri), np.dtype([('q', '<i2', 9), ('f', '<u2')]))
    rec['q'] = np.clip(q, -32768, 32767).reshape(-1, 9)
    rec['f'] = flags[tri]
    head = MAGIC + struct.pack('<3f2HI', x0, z0, CELL, across, down,
                               len(pts))
    sizes = np.where(counts > 0, 4 + rec.itemsize * counts, 0)
    index = np.empty((ncells, 2), '<u4')
    index[:, 0] = len(head) + 8 * ncells + np.cumsum(sizes) - sizes
    index[:, 1] = counts
    rec = rec.tobytes()
    bases = bases.astype('<f4')
    body = []
    for n, k in enumerate(used):
        a = firsts[k] * 20
        body += [bases[n].tobytes(), rec[a:a + counts[k] * 20]]
    with open(path, 'wb') as f:
        f.write(head + index.tobytes() + b''.join(body))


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


def build(job):
    """Writes one zone's or room's .col file: (its name, triangles,
    bytes), or None if it has none."""
    name, path, dst, keys = job
    if not path or not os.path.exists(path):
        return None
    with open(path, 'rb') as f:
        data = f.read()
    got = [triangles(unscramble(data[at + 16:at + size], keys))
           for at, _, kind, size in xidat.chunks(data) if kind == 0x1C]
    if not got:
        return None
    pts = np.concatenate([p for p, _ in got])
    if pts.size == 0:
        return None
    write(dst, pts, np.concatenate([f for _, f in got]))
    return name, len(pts), os.path.getsize(dst)


def main():
    ap = argparse.ArgumentParser(
        description=__doc__.split('\n', maxsplit=1)[0])
    ap.add_argument('game')
    ap.add_argument('--out', required=True)
    ap.add_argument('--zones', nargs='*', type=int, default=[])
    ap.add_argument('--image', default=xifiles.IMAGE,
                    help='the unpacked FFXiMain, for the key table')
    ap.add_argument('--jobs', type=int,
                    help='zones made at once (default: as many as the '
                    'free memory holds, up to the CPU threads)')
    args = ap.parse_args()
    files = xifiles.Files(args.game)
    with open(args.image, 'rb') as f:
        keys = key_table(f.read())
    out = os.path.join(args.out, 'zones')
    os.makedirs(out, exist_ok=True)
    todo = [(f'zone {z}', zone_file(files, z), f'{z}.col')
            for z in args.zones or [*range(ZONES), *SCENE_AREAS]]
    if not args.zones:
        todo += [(f'Mog House room {r}', files.path(f), f'mh{r}.col')
                 for r, f in sorted(ROOM_FILES.items())]
    jobs = [(name, path, os.path.join(out, dst), keys)
            for name, path, dst in todo]
    total = 0
    workers = args.jobs or freemem.jobs(WORKER_MB)
    with multiprocessing.Pool(max(1, min(workers, len(jobs)))) as pool:
        # in order, so the log reads as one process's would
        for done in pool.imap(build, jobs):
            if done:
                name, count, size = done
                total += size
                print(f'{name}: {count} triangles, {size / 1e6:.1f} MB',
                      flush=True)
    print(f'{total / 1e6:.1f} MB in {out}')


if __name__ == '__main__':
    main()
