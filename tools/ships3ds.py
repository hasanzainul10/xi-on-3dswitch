"""The airships and ferries, for the 3DS client, from the game's files.

  py -3.12 tools/ships3ds.py <game folder> --out <folder>

A ship is an entity of SubKind 4 in 0x00E (FFXiMain 30251227_0,
0x1009ca43). Its name is a number, not text: the client keeps the 32
bits at +0x34, and the ship's model is file 31004 + that number
(0x100c4110). The entity's status picks what the ship does: status 18 to
25 plays the model's schedule seq0 to seq7 (the names at 0x1032b42c,
from 0x10097890). Port Jeuno's one ship entity is its four airships, one
schedule each way. The schedule starts when the trip does: 0x00E's
TransportTimestamp at +0x38, in Earth seconds. When the ship is seen ten
seconds or more after that, the client runs its schedule on to now
(0x100c4480); before, from its start.

A schedule (chunk type 0x07; tools/cutscenes3ds.py reads them too) moves
the ship with command 0x27 (0x1005c800): along the path its +8 names,
for the ticks in its +6 (60 a second). Its flags word at +0x10 says how:
bit 0 puts the ship at the path's point (always so here), bits 1 and 2
turn it to face where it goes, with the angle at +0x18 added (bit 1
alone also tips it up or down as it climbs), and bit 3 runs the path
from its first point to its last; without bit 3 it runs from the last
to the first. +0x14 eases the run (0x100558e0): 1 starts fast, 2 starts
slow, 4 starts and ends slow; 3 is as the client has it, which is not
smooth. A ship that is not turned keeps the heading it had.

A path (chunk type 0x3E) is a count at +0, then from +0x10 each point:
x, y, z and a word, 16 bytes. The client runs a Catmull-Rom spline
through the points (0x100633c0), spaced by the length of each step, and
the 3DS client does the same (platforms/3ds/ship.c).

The model is the file's mesh "fune" ("_fun" for the small airships seen
over the fields), as tools/furniture3ds.py writes a piece of furniture.

  <out>/ships.pak
    "XS3S0001", how many ships (32 bits), then each ship by its number:
    where it starts and its size (32 bits each; 0 for none). A ship:
    how many paths (32 bits), and for each schedule seq0 to seq7 how
    many moves and its ticks (32 bits each); each path: how many points
    (32 bits) and its points (x, y, z: floats); each schedule's moves:
    when it starts and how many ticks it runs (32 bits each), its path,
    flags and easing (8 bits each, then 8 of nothing) and its angle
    (float); then the model.

Made from your own game files. Keep them on your own console.
"""
import argparse
import os
import struct
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import collision3ds  # noqa: E402  pylint: disable=wrong-import-position
import furniture3ds  # noqa: E402  pylint: disable=wrong-import-position
import xidat  # noqa: E402  pylint: disable=wrong-import-position
import xifiles  # noqa: E402  pylint: disable=wrong-import-position

FIRST_FILE = 31004
SHIPS = 0x16
SCHEDULES = 8
SCHEDULE, PATH = 0x07, 0x3E
DRIVE, END = 0x27, 0x00
MESHES = ('fune', '_fun')
MAGIC = b'XS3S0001'
MOVE = struct.Struct('<II4Bf')


def paths_of(data):
    """{four letters: [(x, y, z), ...]} of the file's paths."""
    out = {}
    for at, name, typ, size in xidat.chunks(data):
        if typ != PATH:
            continue
        b = data[at + 16:at + size]
        count = struct.unpack_from('<I', b, 0)[0]
        if count < 2 or 0x10 + 16 * count > len(b):
            continue
        out[name] = [struct.unpack_from('<3f', b, 0x10 + 16 * k)
                     for k in range(count)]
    return out


def moves_of(b):
    """A schedule's ticks and its moves: (start, ticks, path name, flags,
    easing, angle)."""
    if len(b) < 0x20:
        return 0, []
    at, _, _, ticks = struct.unpack_from('<4I', b, 0x10)
    moves, now = [], 0
    while 0 <= at < len(b) - 4:
        kind, units = b[at], b[at + 1]
        if kind == END or units == 0:
            break
        after, run = struct.unpack_from('<2H', b, at + 4)
        if kind == DRIVE and at + 0x1C <= len(b):
            name = b[at + 8:at + 12].decode('latin-1')
            flags, easing, angle = struct.unpack_from('<IIf', b, at + 0x10)
            moves.append((now, run, name, flags, easing, angle))
        now += after
        at += 4 * units
    return ticks, moves


def routes(data):
    """A ship's paths and schedules as ships.pak has them, or None when
    it has no moves."""
    paths = paths_of(data)
    names = sorted(paths)
    schedules = [(0, [])] * SCHEDULES
    for at, name, typ, size in xidat.chunks(data):
        if typ == SCHEDULE and name[:3] == 'seq' and name[3].isdigit():
            k = int(name[3])
            if k < SCHEDULES:
                ticks, moves = moves_of(data[at + 16:at + size])
                schedules[k] = (ticks, [m for m in moves if m[2] in paths])
    if not any(moves for _, moves in schedules):
        return None
    out = bytearray(struct.pack('<I', len(names)))
    for ticks, moves in schedules:
        out += struct.pack('<2I', len(moves), ticks)
    for name in names:
        out += struct.pack('<I', len(paths[name]))
        for point in paths[name]:
            out += struct.pack('<3f', *point)
    for _, moves in schedules:
        for start, run, name, flags, easing, angle in moves:
            out += MOVE.pack(start, run, names.index(name), flags & 0xFF,
                             min(easing, 0xFF), 0, angle)
    return bytes(out)


def ship(data, keys):
    """A ship's part of ships.pak, or None when it has no moves."""
    route = routes(data)
    if route is None:
        return None
    mesh = None
    for name in MESHES:
        mesh = furniture3ds.model(data, keys, name, True)
        if mesh:
            break
    if not mesh:
        return None
    return route + mesh


def write(files, image, out):
    keys = collision3ds.key_table(image)
    blobs = []
    for k in range(SHIPS):
        path = files.path(FIRST_FILE + k)
        blob = None
        if path:
            with open(path, 'rb') as f:
                blob = ship(f.read(), keys)
        blobs.append(blob)
    head = bytearray(MAGIC + struct.pack('<I', SHIPS))
    at = len(head) + 8 * SHIPS
    body = bytearray()
    for blob in blobs:
        head += struct.pack('<2I', at + len(body) if blob else 0,
                            len(blob) if blob else 0)
        if blob:
            body += blob + bytes(-len(blob) % 4)
    with open(os.path.join(out, 'ships.pak'), 'wb') as f:
        f.write(head + body)
    return sum(1 for b in blobs if b), len(head) + len(body)


def main():
    ap = argparse.ArgumentParser(
        description=__doc__.split('\n', maxsplit=1)[0])
    ap.add_argument('game')
    ap.add_argument('--out', required=True)
    ap.add_argument('--image', default=xifiles.IMAGE)
    args = ap.parse_args()
    os.makedirs(args.out, exist_ok=True)
    with open(args.image, 'rb') as f:
        image = f.read()
    ships, size = write(xifiles.Files(args.game), image, args.out)
    print(f'ships.pak: {ships} ships, {size / 1e6:.1f} MB')


if __name__ == '__main__':
    main()
