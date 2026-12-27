"""The game's music and sound effects, for the 3DS client.

  py -3.12 tools/audio3ds.py <game folder> --out <folder> [--no-se]

The music is in sound*/win/music/data/music<n>.bgw, the effects in
sound*/win/se/se<n / 1000>/se<n>.spw. Both are copied as they are: the
console decodes them itself (platforms/3ds/audio.c), as the game does.

A music file (little-endian) is "BGMStream" and 7 zeros, its size, its
number, its length in ADPCM frames a channel, the frame its loop starts
at, two words whose sum is its rate, where its data starts (32 bits
each), then its volume, flags and channels (a byte each). An effect is
"SeWave" and 2 zeros, its size, its codec (0 ADPCM, 1 16-bit PCM), its
number, its length, its loop's start, the two words of its rate and
where its data starts (host/sewave.h).

  <out>/music/<number>.bgw   each music file, by the number in it
  <out>/se/<number>.spw      each effect, by the number in it

Made from your own game files. Keep them on your own console.
"""
import argparse
import glob
import os
import shutil
import struct

import xifiles


def number_of(path, magic, at):
    with open(path, 'rb') as f:
        head = f.read(at + 4)
    if not head.startswith(magic) or len(head) < at + 4:
        return None
    return struct.unpack_from('<I', head, at)[0]


def matches(game, pattern):
    """The files pattern (inside the game folder) matches, each from the
    first overlay that has it, else from the game."""
    found = {}
    for folder in xifiles.overlays() + [game]:
        for path in glob.glob(os.path.join(folder, pattern)):
            rel = os.path.relpath(path, folder)
            found.setdefault(os.path.normcase(rel), (rel, path))
    return [path for _, path in sorted(found.values())]


def copy_all(paths, magic, at, out, suffix):
    os.makedirs(out, exist_ok=True)
    count = size = 0
    for path in paths:
        number = number_of(path, magic, at)
        if number is None:
            continue
        dst = os.path.join(out, f'{number}{suffix}')
        if not os.path.exists(dst) or \
                os.path.getsize(dst) != os.path.getsize(path):
            shutil.copyfile(path, dst)
        count += 1
        size += os.path.getsize(path)
    return count, size


def main():
    ap = argparse.ArgumentParser(
        description=__doc__.split('\n', maxsplit=1)[0])
    ap.add_argument('game')
    ap.add_argument('--out', required=True)
    ap.add_argument('--no-se', action='store_true',
                    help='the music alone')
    args = ap.parse_args()
    n, size = copy_all(
        matches(args.game, os.path.join('sound*', 'win', 'music', 'data',
                                        '*.bgw')),
        b'BGMStream', 0x14, os.path.join(args.out, 'music'), '.bgw')
    print(f'{n} music files, {size / 1e6:.0f} MB')
    if not args.no_se:
        n, size = copy_all(
            matches(args.game, os.path.join('sound*', 'win', 'se', '*',
                                            '*.spw')),
            b'SeWave', 0x10, os.path.join(args.out, 'se'), '.spw')
        print(f'{n} effects, {size / 1e6:.0f} MB')


if __name__ == '__main__':
    main()
