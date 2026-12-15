"""Makes the DS's Mog House rooms: maps/mh<room>/mesh.bin from the room
dumps (tools/zonedump3ds.py's mh<room>.xizd), and each room's collision
and door beside them.

Usage: mogroom_nds.py <dumps> <3DS data folder> --out <folder>
      [--rooms N ...]

A room has no navmesh and is small, so its mesh.bin has no walkable
cells: the client draws every list round the camera. The collision
(zones/mh<room>.col, tools/collision3ds.py) and the doors
(zones/mhdoors.bin, tools/lines3ds.py) are the 3DS's as they are.
"""
import argparse
import glob
import os
import re
import shutil
import struct
import sys

import map_nds
import mesh_nds

DOORS = 'mhdoors.bin'
DOOR = struct.Struct('<HH3ff')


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


def convert(dump, out, start):
    """One room's mesh.bin, by mesh_nds.py without floors or sights."""
    keep = map_nds.floors_of, mesh_nds.start_place, mesh_nds.cell_sights
    map_nds.floors_of = lambda args: None
    mesh_nds.start_place = lambda floors: tuple(int(v * 256) for v in start)
    mesh_nds.cell_sights = lambda *args: []
    try:
        mesh_nds.main([dump, '-', '--out', out])
    finally:
        map_nds.floors_of, mesh_nds.start_place, mesh_nds.cell_sights = keep


def main():
    ap = argparse.ArgumentParser(
        description=__doc__.split('\n', maxsplit=1)[0])
    ap.add_argument('dumps')
    ap.add_argument('data', help="the 3DS client's data folder")
    ap.add_argument('--out', required=True)
    ap.add_argument('--rooms', type=int, nargs='*')
    args = ap.parse_args()
    dumps = sorted(glob.glob(os.path.join(args.dumps, 'mh*.xizd')))
    if not dumps:
        raise SystemExit(f'no mh<room>.xizd in {args.dumps}')
    zones = os.path.join(args.data, 'zones')
    doors = door_places(os.path.join(zones, DOORS))
    out_zones = os.path.join(args.out, 'zones')
    os.makedirs(out_zones, exist_ok=True)
    put(os.path.join(zones, DOORS), out_zones)
    for dump in dumps:
        room = int(re.search(r'mh(\d+)\.xizd$', dump).group(1))
        if args.rooms and room not in args.rooms:
            continue
        convert(dump, os.path.join(args.out, 'maps', f'mh{room}'),
                doors.get(room, (0, 0, 0)))
        col = os.path.join(zones, f'mh{room}.col')
        if os.path.exists(col):
            put(col, out_zones)
        else:
            print(f'mh{room}: no collision')


if __name__ == '__main__':
    sys.exit(main())
