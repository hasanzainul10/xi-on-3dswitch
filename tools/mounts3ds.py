"""Mounts for the 3DS client, from the game's files.

  py -3.12 tools/mounts3ds.py <game folder> --out <folder>

A rider's mount comes in 0x00D as its number (Flags6, the mount index).
Mount 0, the chocobo, is file CHOCOBO; mount n is file MOUNTS + n. Each
file is a whole model, as tools/model3ds.py makes them, whose idle is
called chi.

A chocobo's rider plays its race's chocobo motions (gear3ds.py's extra
file) where the chocobo stands: they sit the rider on its back. A
chocobo digs with chh (its scheduler chor), kept in its attack's place.

On another mount the rider plays one of seven sets of motions (1hi to
7hi, also in the extra file). The mount file's moun chunk (type 0x45)
has 8 bytes a race: first its turn, then its set. A skeleton (sk2) has
a list of points after the bones, each a bone and an offset from it.
As the PC client places a rider (FFXiMain 0x100c9510 in build
30251227_0), the rider's point SIT goes to the mount's point SEAT +
race - 1, and the rider turns about the upright by its turn byte times
TURN radians (0xff for none). The client does this every frame, with
both as they are posed then.

A model's info chunk (type 0x45) has its sizes in its bytes 10 to 13,
in hundredths. A race's byte 13 picks the mount's size for it, and its
byte 11 is the race's own (FFXiMain 0x100cf3b5). The mount is drawn at
the two times over, and its seat moves with it.

  <out>/mounts.pak  as model.pak, a model a mount, then the rods
  <out>/mounts.bin  "XM3S0003", the count of mounts, then for each mount
                    and race (1 to 8): its set of motions (0 for the
                    chocobo's, 0xff for none), the seat's bone and the
                    sit point's, a zero byte, then floats: the rider's
                    offset from where the mount stands (x, y, z, the
                    mount's own frame, as both start their idles), its
                    turn (radians), the mount's size, and the seat's and
                    the sit point's offsets from their bones (x, y, z)

A fishing rod is a model of its own, which the PC client draws where
its angler stands only while they fish (FFXiMain 0x10090b5a), playing
its motions as the angler plays theirs. Its file is ROD + ROD_BLOCK *
the angler's skeleton group (tools/gear3ds.py's ROD_GROUP) + the rod's
model (the ranged slot's in the Look): the Willow Fishing Rod, 10, is
39349 for a Hume woman. Each has a skeleton named "sao", its idle and
fh0 to fhd. mounts.pak keeps them as mount ROD_FIRST + ROD_BLOCK * group
+ rod: the idle first, fh0 to fhd in ROD_SLOTS' places.

A chair (/sitchair, status SITCHAIR to SITCHAIR + CHAIRS - 1) is a model
too, drawn where its sitter is. Status s's is file CHAIR + s - SITCHAIR
(FFXiMain 0x100d3583: kind 3 of 0x100c51c0, the status less 61). It is
mount CHAIR_FIRST + s - SITCHAIR, with only its idle, as nothing moves.

Mounts are made from your own game files. Keep them on your own console.
"""
import argparse
import os
import struct
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import char3ds  # noqa: E402  pylint: disable=wrong-import-position
import gear3ds  # noqa: E402  pylint: disable=wrong-import-position
import model3ds  # noqa: E402  pylint: disable=wrong-import-position
import xidat  # noqa: E402  pylint: disable=wrong-import-position
import xifiles  # noqa: E402  pylint: disable=wrong-import-position

MOUNTS_COUNT = 38
CHOCOBO, MOUNTS = 39275, 102704
SEAT, SIT = 48, 107
RIDE = 4  # the riders' motions on mounts, as a file from the rod's
NONE = 0xff
TURN = 0.024591723  # FFXiMain's float at 0x10328428: pi / 127.75
# a mount's idle, and the chocobo's digging, as model3ds.py names them
ALIASES = {'chi': 'idl', 'chh': 'at0'}
ROD, ROD_BLOCK, ROD_FIRST, ROD_GROUPS = 39307, 32, 0x400, 7
ROD_SKELETON = 'sao '
# the places of fh0 to fhd: those gear.c plays as they are, away from
# the walk, run, attacks, hit and death it eases and cuts (platforms/3ds
# zone_main.c's g_rod_slot keeps the same)
ROD_SLOTS = (3, 9, 10, 11, 13, 14, 15, 16, 17, 18, 19, 20, 21, 22)
ROD_MOTIONS = tuple(
    'idl' if k == 0 else
    f'fh{ROD_SLOTS.index(k):x}' if k in ROD_SLOTS else None
    for k in range(max(ROD_SLOTS) + 1))
CHAIR, CHAIR_FIRST, SITCHAIR, CHAIRS = 100509, 0x600, 63, 21


def points_of(data):
    """The points after an sk2 chunk's bones: (bone, offset) each."""
    for at, _, typ, _ in xidat.chunks(data):
        if typ != 0x29:
            continue
        base = at + 16
        bones = struct.unpack_from('<H', data, base + 2)[0]
        e = base + 4 + 30 * bones
        count = struct.unpack_from('<H', data, e)[0]
        return [(struct.unpack_from('<H', data, e + 4 + 26 * k)[0],
                 struct.unpack_from('<3f', data, e + 4 + 26 * k + 14))
                for k in range(count)]
    return []


def info_of(data):
    """A model's info chunk's 16 bytes, or None."""
    for at, name, typ, _ in xidat.chunks(data):
        if typ == 0x45 and name == 'info':
            return data[at + 16:at + 16 + 16]
    return None


def moun_of(data):
    """The moun chunk's 16 bytes: each race's turn, then its set; None
    without one."""
    for at, name, typ, _ in xidat.chunks(data):
        if typ == 0x45 and name == 'moun':
            return data[at + 16:at + 16 + 16]
    return None


def posed(data, skel, name):
    """skel's bones' world matrices at the first frame of motion name."""
    m = gear3ds._motion(data, name)  # pylint: disable=protected-access
    return xidat.pose(skel, [m] if m else [], 0, list(char3ds.IDENT),
                      'motion*rest')


def apply(m, v):
    return [v[0] * m[0] + v[1] * m[4] + v[2] * m[8] + m[12],
            v[0] * m[1] + v[1] * m[5] + v[2] * m[9] + m[13],
            v[0] * m[2] + v[1] * m[6] + v[2] * m[10] + m[14]]


def seats(files, client, data):
    """Each race's place on the mount in data: (set, seat, sit, offset,
    turn, size), where seat and sit are (bone, offset) points."""
    none = (NONE, (0, (0.0,) * 3), (0, (0.0,) * 3), (0.0,) * 3, 0.0, 1.0)
    moun, info = moun_of(data), info_of(data)
    if not info:
        return [(0,) + none[1:]] * 8
    if not moun:
        # The chocobo: no seats, the rider's own motions sit them. It is
        # drawn larger for big riders, by its percentage for their size.
        return [(0,) + none[1:5] + (info[10 + info_of(gear3ds.read(
            files.path(client.race_files[race])))[13]] / 100,)
                for race in range(1, 9)]
    skel = gear3ds.skeleton_of(data)
    points = points_of(data)
    mount = posed(data, skel, 'chi0')
    out = []
    for race in range(1, 9):
        s, turn = moun[8 + race - 1], moun[race - 1]
        if not 1 <= s <= 7 or len(points) <= SEAT + race - 1:
            out.append(none)
            continue
        base = gear3ds.read(files.path(client.race_files[race]))
        own = info_of(base)
        size = info[10 + own[13]] / 100 * own[11] / 100
        seat = points[SEAT + race - 1]
        at_seat = [v * size for v in apply(mount[seat[0]], seat[1])]
        sit = points_of(base)[SIT]
        rider = gear3ds.read(files.path(gear3ds.rod_number(race) + RIDE))
        at_sit = apply(posed(rider, gear3ds.skeleton_of(base),
                             f'{s}hi0')[sit[0]], sit[1])
        out.append((s, seat, sit,
                    tuple(at_seat[i] - at_sit[i] for i in range(3)),
                    0.0 if turn == NONE else turn * TURN, size))
    return out


def main():
    ap = argparse.ArgumentParser(
        description=__doc__.split('\n', maxsplit=1)[0])
    ap.add_argument('game')
    ap.add_argument('--out', required=True)
    args = ap.parse_args()
    files = xifiles.Files(args.game)
    client = xifiles.Client()
    made, table = {}, bytearray()
    for mount in range(MOUNTS_COUNT):
        path = files.path(CHOCOBO if mount == 0 else MOUNTS + mount)
        data = gear3ds.read(path) if path and os.path.exists(path) else None
        blob = model3ds.model_blob(data, ALIASES) if data else None
        if blob:
            made[mount] = blob
        for s, seat, sit, off, turn, size in (
                seats(files, client, data) if blob else
                [(NONE, (0, (0.0,) * 3), (0, (0.0,) * 3), (0.0,) * 3, 0.0,
                  1.0)] * 8):
            table += struct.pack('<3Bx11f', s, seat[0], sit[0], *off, turn,
                                 size, *seat[1], *sit[1])
    rods = 0
    for group in range(ROD_GROUPS):
        for rod in range(ROD_BLOCK):
            path = files.path(ROD + ROD_BLOCK * group + rod)
            data = gear3ds.read(path) if path and os.path.exists(path) \
                else None
            if not data or not any(
                    typ == 0x29 and name == ROD_SKELETON
                    for _, name, typ, _ in xidat.chunks(data)):
                continue
            blob = model3ds.model_blob(data, names=ROD_MOTIONS)
            if blob:
                made[ROD_FIRST + ROD_BLOCK * group + rod] = blob
                rods += 1
    chairs = 0
    for chair in range(CHAIRS):
        path = files.path(CHAIR + chair)
        data = gear3ds.read(path) if path and os.path.exists(path) else None
        blob = model3ds.model_blob(data) if data else None
        if blob:
            made[CHAIR_FIRST + chair] = blob
            chairs += 1
    os.makedirs(args.out, exist_ok=True)
    at = 16 + 12 * len(made)
    at += -at % 16
    index, body = bytearray(), bytearray()
    for mount in sorted(made):
        blob = made[mount]
        index += struct.pack('<3I', mount, at + len(body), len(blob))
        body += blob
        body += bytes(-len(body) % 16)
    with open(os.path.join(args.out, 'mounts.pak'), 'wb') as f:
        f.write(b'XMPK0001' + struct.pack('<2I', len(made), 0))
        f.write(index)
        f.write(bytes(at - 16 - len(index)))
        f.write(body)
    with open(os.path.join(args.out, 'mounts.bin'), 'wb') as f:
        f.write(b'XM3S0003' + struct.pack('<I', MOUNTS_COUNT) + table)
    print(f'{len(made) - rods - chairs} mounts of {MOUNTS_COUNT}, '
          f'{rods} rods, {chairs} chairs, {(at + len(body)) // 1024} KB')


if __name__ == '__main__':
    main()
