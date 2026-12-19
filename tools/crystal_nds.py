"""Draws the stand-in for a home point crystal: m/65535.bin.

The client shows this sprite for every entity named "Home Point". The
real crystal is a world model, not a character, so the game's data has
no model to draw. This is a turning blue diamond in the sprite format
of tools/monster_nds.py: one motion, "idl", of FRAMES pictures, the
same in all five facings.
"""
import argparse
import math
import os
import struct
import sys

import numpy as np

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import lz11  # noqa: E402  pylint: disable=wrong-import-position

MODEL = 65535
SIZE = 64
FRAMES = 8
FACINGS = 5
FEET = 56
CYCLE_MS = 2400
HEIGHT = 36
WIDTH = 15
FLOAT = 8
# index 0 is see-through; then the diamond's shades, dark to light
SHADES = ((8, 14, 26), (10, 20, 31), (16, 26, 31), (26, 31, 31))


def diamond(turn):
    """One picture's colour indexes, the diamond turned by turn."""
    idx = np.zeros((SIZE, SIZE), np.uint8)
    half = max(2.0, WIDTH * abs(math.cos(turn)))
    mid = FEET - FLOAT - HEIGHT / 2
    for y in range(SIZE):
        reach = 1 - abs(y - mid) / (HEIGHT / 2)
        if reach <= 0:
            continue
        span = half * reach
        for x in range(SIZE):
            d = (x - SIZE / 2 + 0.5) / max(span, 0.5)
            if abs(d) > 1:
                continue
            if abs(d) > 0.85 or reach < 0.08:
                idx[y, x] = 1
            elif d < -0.2 * math.cos(turn):
                idx[y, x] = 2
            elif d < 0.3:
                idx[y, x] = 3
            else:
                idx[y, x] = 4
    return idx


def build():
    """The file's bytes."""
    pal = [0] * 16
    for i, (r, g, b) in enumerate(SHADES):
        pal[i + 1] = r | g << 5 | b << 10
    pictures = []
    for f in range(FRAMES):
        idx = diamond(2 * math.pi * f / FRAMES)
        data = lz11.compress((idx[:, 0::2] | idx[:, 1::2] << 4).tobytes())
        pictures += [data] * FACINGS
    out = b'XNS3' + struct.pack('<4B16H', 1, 1, FEET, 0, *pal)
    out += struct.pack('<4sBxH', b'idl', FRAMES, CYCLE_MS)
    at = len(out) + 4 * (len(pictures) + 1)
    for p in pictures:
        out += struct.pack('<I', at)
        at += len(p)
    out += struct.pack('<I', at)
    return out + b''.join(pictures)


def main():
    ap = argparse.ArgumentParser(description=__doc__.split('\n')[0])
    ap.add_argument('out', help='the data folder, as on the card')
    args = ap.parse_args()
    os.makedirs(os.path.join(args.out, 'm'), exist_ok=True)
    path = os.path.join(args.out, 'm', f'{MODEL}.bin')
    with open(path, 'wb') as f:
        f.write(build())
    print('wrote', path)


if __name__ == '__main__':
    main()
