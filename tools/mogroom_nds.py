"""Makes the DS's Mog House rooms: maps/mh<room>/mesh.bin from the room
dumps (tools/zonedump3ds.py's mh<room>.xizd), and each room's collision
and door beside them.

Usage: mogroom_nds.py <dumps> <3DS data folder> --out <folder>
      [--rooms N ...] [--jobs N]

A room has no navmesh and is small, so its mesh.bin has no walkable
cells: the client draws every list round the camera. The ceiling, the
roof and the street past the door are left out to save polygons, and
blended layers the game barely shows are left out too. The collision
(zones/mh<room>.col, tools/collision3ds.py) and the doors
(zones/mhdoors.bin, tools/lines3ds.py) are the 3DS's as they are.
"""
import argparse
import contextlib
import glob
import io
import multiprocessing
import os
import re
import shutil
import struct
import sys

import numpy as np

import freemem
import map_nds
import mesh_nds
import thin_nds

DOORS = 'mhdoors.bin'
DOOR = struct.Struct('<HH3ff')
# every room's ceiling is about 5 yalms up; walls end there
ROOF = 4.8
# the door's own frame stands this far out
PAST_DOOR = 0.3
# The DS draws 2048 polygons. Part of a room is always off the screen, so
# this leaves about 700 for the furniture and the characters.
ROOM_TRIS = 1500
# how near the floor, in yalms, a triangle counts as lying on it
FLAT = 0.02
# one room's worker at its peak, with some over (the step took 906 MB)
WORKER_MB = 1024
# places in a triangle, as weights of its corners
SAMPLES = np.array([[1, 0, 0], [0, 1, 0], [0, 0, 1], [1 / 3] * 3,
                    [0.5, 0.5, 0], [0, 0.5, 0.5], [0.5, 0, 0.5]])


def door_places(path):
    """Each room's door (x, y, z) from mhdoors.bin."""
    with open(path, 'rb') as f:
        data = f.read()
    if data[:8] != b'XD3M0001':
        raise SystemExit(f'{path}: not the doors')
    out = {}
    for k in range(struct.unpack_from('<I', data, 8)[0]):
        room, _, x, y, z, _ = DOOR.unpack_from(data, 12 + DOOR.size * k)
        out[room] = (x, y, z)
    return out


def put(path, folder):
    """Copies path into folder, unless that is where it is."""
    to = os.path.join(folder, os.path.basename(path))
    if not (os.path.exists(to) and os.path.samefile(path, to)):
        shutil.copy(path, to)


def faint(uv, col, tex, mat, raw):
    """Which blended triangles the game shows less than half of.

    The game shows a blended layer as its texture's alpha times its
    vertices', four times over. The DS draws a whole triangle at one alpha,
    so a layer whose texture is mostly see-through, as the sheen on a
    carpet, would cover the carpet in a solid colour.
    """
    out = np.zeros(len(tex), bool)
    textures = map_nds.Textures(raw)
    for i in np.flatnonzero((mat & map_nds.BLENDED) != 0):
        levels = textures[int(tex[i])]
        if levels is None:
            continue
        px = levels[0]
        h, w = px.shape[:2]
        # the corners, the middle and the middles of the sides
        at = SAMPLES @ uv[i]
        x = np.floor(at[:, 0] % 1 * w).astype(int) % w
        y = np.floor(at[:, 1] % 1 * h).astype(int) % h
        vert = SAMPLES @ col[i, :, 3]
        shown = np.clip(px[y, x, 3] * vert * 4 / 255 ** 2, 0, 1)
        out[i] = shown.mean() < 0.5
    return out


def thinned(corners, uv, col, tex, mat):
    """The room's triangles thinned by tools/thin_nds.py to ROOM_TRIS.

    Blended triangles stay as they are, as thinning drops their alpha.
    """
    blended = (mat & map_nds.BLENDED) != 0
    groups = {}
    for i in np.flatnonzero(~blended):
        groups.setdefault((int(tex[i]), int(mat[i])), []).append(i)
    tris = {}
    for key, idx in groups.items():
        t = np.zeros((len(idx), 3, 12))
        t[..., :3] = corners[idx]
        t[..., 6:10] = col[idx]
        t[..., 10:12] = uv[idx]
        tris[key] = t
    out = thin_nds.thin(tris, max(ROOM_TRIS - int(blended.sum()), 1),
                        by_part=True)
    parts = [(corners[blended], uv[blended], col[blended], tex[blended],
              mat[blended])]
    for (t, m), a in out.items():
        parts.append((a[..., :3], a[..., 10:12], a[..., 6:10],
                      np.full(len(a), t), np.full(len(a), m)))
    return tuple(np.concatenate(p) for p in zip(*parts))


def room_only(read, door):
    """read_dump without the ceiling, the roof and what is past the door,
    and thinned to the DS's budget.

    The DS's camera stays inside, so these only cost polygons. A room's
    floor is at y 0 with y up negative, and its door is on the z axis.
    """
    side = float(np.sign(door[2]))

    def read_room(path, owner):
        corners, uv, col, tex, mat, raw = read(path, owner)
        mid = corners.mean(axis=1)
        keep = mid[:, 1] > -ROOF
        if side:
            keep &= mid[:, 2] * side < abs(door[2]) + PAST_DOOR
        # what mesh_nds.py would drop: black backs and slivers
        area = np.linalg.norm(np.cross(corners[:, 1] - corners[:, 0],
                                       corners[:, 2] - corners[:, 0]),
                              axis=1) / 2
        textured = (tex >= 0) & (tex < len(raw))
        keep &= (col[..., :3].max(axis=(1, 2)) > 0) | textured
        keep &= area > mesh_nds.LEAST_AREA
        keep &= ~faint(uv, col, tex, mat, raw)
        # Plain triangles flat on the floor are lighting the DS cannot
        # show. It draws them white, fighting the carpet for depth.
        keep &= textured | (np.abs(mid[:, 1]) >= FLAT)
        print(f'{int((~keep).sum())} triangles of roof, outside, backs, '
              f'faint layers and floor light cut, {int(keep.sum())} left',
              flush=True)
        room = thinned(corners[keep], uv[keep], col[keep], tex[keep],
                       mat[keep])
        owner[:] = [np.zeros(len(room[0]), int)]
        print(f'thinned to {len(room[0])}', flush=True)
        return room + (raw,)
    return read_room


def convert(dump, out, start):
    """One room's mesh.bin, by mesh_nds.py without floors or sights."""
    keep = (map_nds.floors_of, mesh_nds.start_place, mesh_nds.cell_sights,
            map_nds.read_dump)
    map_nds.floors_of = lambda args: None
    mesh_nds.start_place = lambda floors: tuple(int(v * 256) for v in start)
    mesh_nds.cell_sights = lambda *args: []
    map_nds.read_dump = room_only(map_nds.read_dump, start)
    try:
        mesh_nds.main([dump, '-', '--out', out])
    finally:
        (map_nds.floors_of, mesh_nds.start_place, mesh_nds.cell_sights,
         map_nds.read_dump) = keep


def make(job):
    """Makes one room in a worker: its log, printed by the caller so that
    the rooms' logs do not mix."""
    dump, room, start, args, zones = job
    log = io.StringIO()
    with contextlib.redirect_stdout(log):
        convert(dump, os.path.join(args.out, 'maps', f'mh{room}'), start)
        col = os.path.join(zones, f'mh{room}.col')
        if os.path.exists(col):
            put(col, os.path.join(args.out, 'zones'))
        else:
            print(f'mh{room}: no collision')
    return log.getvalue()


def main():
    ap = argparse.ArgumentParser(
        description=__doc__.split('\n', maxsplit=1)[0])
    ap.add_argument('dumps')
    ap.add_argument('data', help="the 3DS client's data folder")
    ap.add_argument('--out', required=True)
    ap.add_argument('--rooms', type=int, nargs='*')
    ap.add_argument('--jobs', type=int,
                    help='rooms made at once (default: as many as the free '
                    'memory holds, up to the CPU threads)')
    args = ap.parse_args()
    dumps = sorted(glob.glob(os.path.join(args.dumps, 'mh*.xizd')))
    if not dumps:
        raise SystemExit(f'no mh<room>.xizd in {args.dumps}')
    zones = os.path.join(args.data, 'zones')
    doors = door_places(os.path.join(zones, DOORS))
    out_zones = os.path.join(args.out, 'zones')
    os.makedirs(out_zones, exist_ok=True)
    put(os.path.join(zones, DOORS), out_zones)
    jobs = []
    for dump in dumps:
        room = int(re.search(r'mh(\d+)\.xizd$', dump).group(1))
        if not args.rooms or room in args.rooms:
            jobs.append((dump, room, doors.get(room, (0, 0, 0)), args,
                         zones))
    workers = args.jobs or freemem.jobs(WORKER_MB)
    with multiprocessing.Pool(max(1, min(workers, len(jobs) or 1))) as pool:
        for log in pool.imap(make, jobs):
            print(log, end='', flush=True)


if __name__ == '__main__':
    sys.exit(main())
