"""The game's cutscene cameras, fades and sounds, for the 3DS client.

  py -3.12 tools/cutscenes3ds.py <game folder> --out <folder>

An event script starts a cutscene with opcode 0x45: a schedule, by its
four letters, from file 30704 + n (n past 300 is 25937 more, past 600
39643 more), where n is the script's operand. In that file each
schedule is a chunk of type 0x07 and each camera path one of type 0x06.
Opcodes 0x62, 0x9F, 0xBB, 0xC5, 0xCD, 0xD0 and 0xD5 start a schedule
the same way from their own files (SETS' from the second), mostly of
effects, of which the viewer plays the sounds and fades.

A schedule (from +0x10): where its commands start, two words, and how
long it runs in ticks. Its commands are in 4-byte units, each a kind
and a length (in units): 0x01 starts it, 0x04 plays a chunk for the
ticks in its +6 (16 bits), by the chunk's four letters at +8 (here,
those of camera paths), 0x00 ends it. The paths play one after another.

A command's +4 (16 bits) is how long after its start the next one
starts. Kinds 0x0F, 0x51 and 0x72 fade the screen: over the ticks in
their +6 it goes to the colour at +8 (red, green, blue, then 0x80),
where 0x80 is the picture as it is, 0 black and 0xFF white. A fade
holds until the next. File 200's schedules are the events' own fades:
fai1 and fai2 fade in, fao1 and fao2 out to black, fdil to white.

Kinds 0x0A, 0x57 and 0x60 play a sound: the chunk named at +8 is one of
type 0x3D that starts "SeSep" and names a sound effect by number (32
bits at +8 in it: tools/audio3ds.py's se/<number>.spw), as a model's do
(tools/sounds3ds.py). A 0x04 that names another schedule plays its
sounds too, from when it starts.

A camera path: how many keys at +0x10, then 0x30 bytes a key from +0x20:
where the camera is (3 floats), its focal length (in pixels of a screen
480 high: the field of view is 2 atan(240 / it)), where it looks (3
floats), one not used, and when the key is, from 0 at the path's start
to 1 at its end.

  <out>/zones/cut<k>.bin   k is n, plus 1000 times the opcode's place
                           in SETS; "XC3T0004", the schedules (32 bits), then
                           each: its four letters, its paths, its fades
                           and its sounds (32 bits each), then each
                           path: its ticks and keys (16 bits each), then
                           each key: x, y, z, look x, y, z, when and
                           focal length (floats);
                           then each fade: its start and ticks (16 bits
                           each) and its colour (4 bytes);
                           then each sound: its start (16 bits), 16 of
                           0, and its number (32 bits)

Made from your own game files. Keep them on your own console.
"""
import argparse
import os
import struct
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import xidat  # noqa: E402  pylint: disable=wrong-import-position
import xifiles  # noqa: E402  pylint: disable=wrong-import-position

# each opcode's first file, 0x45's first (event.c's CUT_SET is the place)
SETS = (30704, 5012, 51183, 56685, 67355, 70435, 70691, 102449)
SCHEDULE, CAMERA, SOUND = 0x07, 0x06, 0x3D
PLAY, RUN, END = 0x04, 0x03, 0x00
FADES = (0x0F, 0x51, 0x72)
SOUNDS = (0x0A, 0x57, 0x60)
MOST = 1000
# how deep schedules played by schedules are followed for their sounds
DEPTH = 4


def file_of(which, n):
    """The file of SETS[which]'s schedule number n."""
    if which == 0 and n >= 600:
        n += 39643
    elif which == 0 and n >= 300:
        n += 25937
    return SETS[which] + n


def camera_path(b):
    """A camera chunk's keys: (eye, at, when, focal length)."""
    if len(b) < 0x14:
        return []
    count = struct.unpack_from('<I', b, 0x10)[0]
    keys = []
    for k in range(count):
        at = 0x20 + 0x30 * k
        if at + 0x30 > len(b):
            break
        v = struct.unpack_from('<12f', b, at)
        keys.append((v[0:3], v[4:7], v[8], v[3]))
    return keys


def schedule_paths(b):
    """A schedule's camera paths, in order: (four letters, ticks)."""
    return schedule(b)[0]


def schedule(b):
    """A schedule's camera paths, its fades (start, ticks, colour) and
    what it plays at its start (start, four letters): chunks for 0x04,
    sounds for SOUNDS, as (start, kind, four letters)."""
    if len(b) < 0x20:
        return [], [], []
    at = struct.unpack_from('<I', b, 0x10)[0]
    paths, fades, plays, now = [], [], [], 0
    while 0 <= at < len(b) - 4:
        kind, units = b[at], b[at + 1]
        if kind == END or units == 0:
            break
        if at + 12 <= len(b):
            after, ticks = struct.unpack_from('<2H', b, at + 4)
            if kind in SOUNDS or kind in (PLAY, RUN):
                plays.append((now, kind, bytes(b[at + 8:at + 12])))
            if kind == PLAY:
                paths.append((bytes(b[at + 8:at + 12]), ticks))
            elif kind in FADES:
                fades.append((min(now, 0xFFFF), ticks,
                              bytes(b[at + 8:at + 12])))
            now += after
        at += 4 * units
    return paths, fades, plays


def sounds_of(schedules, sounds, name, start=0, depth=0):
    """(start, number) of the sounds a schedule plays, and those of the
    schedules it plays."""
    out = []
    if depth > DEPTH or name not in schedules:
        return out
    for at, kind, what in schedules[name][2]:
        if kind in SOUNDS and what in sounds:
            out.append((min(start + at, 0xFFFF), sounds[what]))
        elif kind in (PLAY, RUN) and what in schedules and what != name:
            out += sounds_of(schedules, sounds, what, start + at, depth + 1)
    return out


def cutscenes(data):
    """Each schedule's paths, with the camera paths' keys, its fades and
    its sounds."""
    schedules, paths, sounds = {}, {}, {}
    for at, name, kind, size in xidat.chunks(data):
        body = data[at + 16:at + size]
        key = name.encode('latin-1')[:4]
        if kind == SCHEDULE:
            schedules[key] = schedule(body)
        elif kind == CAMERA:
            paths[key] = camera_path(body)
        elif kind == SOUND and body[:5] == b'SeSep' and len(body) >= 12:
            sounds[key] = struct.unpack_from('<I', body, 8)[0]
    out = {}
    for name, (plays, fades, _) in schedules.items():
        found = [(ticks, paths[p]) for p, ticks in plays
                 if p in paths and paths[p]]
        heard = sorted(sounds_of(schedules, sounds, name))
        if found or fades or heard:
            out[name] = (found, fades, heard)
    return out


def write(path, found):
    body = bytearray(b'XC3T0004' + struct.pack('<I', len(found)))
    for name in sorted(found):
        plays, fades, heard = found[name]
        body += name.ljust(4, b'\0')[:4]
        body += struct.pack('<3I', len(plays), len(fades), len(heard))
        for ticks, keys in plays:
            body += struct.pack('<2H', ticks, len(keys))
            for eye, look, when, focal in keys:
                body += struct.pack('<8f', *eye, *look, when, focal)
        for start, ticks, colour in fades:
            body += struct.pack('<2H', start, ticks) + colour
        for start, number in heard:
            body += struct.pack('<2HI', start, 0, number)
    with open(path, 'wb') as f:
        f.write(body)


def main():
    ap = argparse.ArgumentParser(
        description=__doc__.split('\n', maxsplit=1)[0])
    ap.add_argument('game')
    ap.add_argument('--out', required=True)
    args = ap.parse_args()
    files = xifiles.Files(args.game)
    out = os.path.join(args.out, 'zones')
    os.makedirs(out, exist_ok=True)
    made = scenes = 0
    for which in range(len(SETS)):
        for n in range(MOST):
            path = files.path(file_of(which, n))
            if not path or not os.path.exists(path):
                continue
            with open(path, 'rb') as f:
                found = cutscenes(f.read())
            if not found:
                continue
            write(os.path.join(out, f'cut{which * MOST + n}.bin'), found)
            made += 1
            scenes += len(found)
    print(f'{scenes} cutscenes in {made} files, in {out}')


if __name__ == '__main__':
    main()
