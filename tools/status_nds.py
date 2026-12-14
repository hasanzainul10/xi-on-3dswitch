"""The game's status effect icons, for the DS client's top screen.

  py -3.12 tools/status_nds.py <game folder> --out <folder>

The DS has no sprite palette to spare, so each icon of file 87 (see
tools/status3ds.py) is halved to 16 by 16 and drawn in the HUD's colours.

  <out>/effect_icons.bin  "XNI1", a u32 count, then 128 bytes an effect by
                          its number: a 16 by 16 sprite's four 4-bit tiles

Made from your own game files. Keep it on your own console.
"""
import argparse
import os
import struct
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import status3ds  # noqa: E402  pylint: disable=wrong-import-position
import xifiles  # noqa: E402  pylint: disable=wrong-import-position

# hud.c's palette as 5-bit colours, without clear (0) and the panel's (15)
COLOURS = [(31, 31, 31), (18, 18, 20), (31, 27, 14), (29, 9, 7),
           (13, 27, 13), (9, 17, 31), (12, 24, 29), (4, 4, 6), (22, 12, 29),
           (31, 30, 8), (17, 27, 31), (31, 18, 7), (17, 28, 18),
           (31, 17, 22)]


def nearest(pixel):
    """A pixel's palette entry, 0 where it is mostly clear."""
    if pixel[3] < 128:
        return 0
    rgb = [c >> 3 for c in pixel[:3]]
    far = [sum((a - b)**2 for a, b in zip(rgb, c)) for c in COLOURS]
    return 1 + far.index(min(far))


def tiles(rows):
    """A 16 by 16 picture as four 4-bit tiles."""
    out = bytearray()
    for tile in range(4):
        x0, y0 = tile % 2 * 8, tile // 2 * 8
        for y in range(y0, y0 + 8):
            for x in range(x0, x0 + 8, 2):
                out.append(nearest(rows[y][x]) | nearest(rows[y][x + 1]) << 4)
    return bytes(out)


def main():
    ap = argparse.ArgumentParser(
        description=__doc__.split('\n', maxsplit=1)[0])
    ap.add_argument('game')
    ap.add_argument('--out', required=True)
    args = ap.parse_args()
    path = xifiles.Files(args.game).path(status3ds.ICON_FILE)
    if not path:
        raise SystemExit(f'no file {status3ds.ICON_FILE} in {args.game}')
    with open(path, 'rb') as f:
        data = f.read()
    size = status3ds.RECORD
    count = len(data) // size
    os.makedirs(args.out, exist_ok=True)
    out = os.path.join(args.out, 'effect_icons.bin')
    with open(out, 'wb') as f:
        f.write(b'XNI1' + struct.pack('<I', count))
        for k in range(count):
            record = data[k * size:(k + 1) * size]
            f.write(tiles(status3ds.halve(status3ds.icon_rows(record))))
    print(f'{count} icons in {out}')


if __name__ == '__main__':
    main()
