"""The DS client's window art, from the game's window theme.

  py -3.12 tools/ui_nds.py <game folder> --out <folder> [--theme N]

The DS draws its windows from 8 x 8 tiles, so a theme's window
(ROM/0/14.DAT to 21.DAT, theme 1 to 8) is composed here: its striped
background over the 3DS client's backdrop, with the bevel of its corner
image. platforms/nds/source/frame.h names the tiles.

  <out>/ui.bin   "XNUI", the tile count and 0 (16 bits each), 16 colours
                 (BGR555, 16 bits each), then the tiles, 4 bits a pixel

Made from your own game files. Keep it on your own console.
"""
import argparse
import os
import struct
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import ui3ds  # noqa: E402  pylint: disable=wrong-import-position
import xidat  # noqa: E402  pylint: disable=wrong-import-position

BACKDROP = (0x18, 0x20, 0x3C)
WHITE, GOLD, GREY = (255, 255, 255), (0xFF, 0xD8, 0x70), (0x90, 0x90, 0xA0)
# the 3DS client's lit fill: gold at this alpha over the plain one
LIT_ALPHA = 0x38 / 255
# the window's shade and alpha halfway down it (0x80 is 1.0)
SHADE, ALPHA = 96 / 128, 64 / 128
# the palette's entries, after the backdrop (0) and the three text colours
FILL, LIT_FILL, EDGE_DARK, EDGE_LIGHT = 4, 6, 8, 9


def mix(under, over, alpha):
    return tuple(round(u + (o - u) * alpha) for u, o in zip(under, over))


def theme_art(game, theme):
    """The theme's background and corner images."""
    with open(os.path.join(game, ui3ds.THEMES.format(13 + theme)), 'rb') as f:
        d = f.read()
    images = {}
    for at, _, typ, _ in xidat.chunks(d):
        if typ == ui3ds.IMAGE:
            name, rows = ui3ds.image_pixels(d, at)
            if rows:
                images[name] = rows
    if not {'newtex', 'corner'} <= set(images):
        raise SystemExit('ui.bin: the theme has no newtex and corner')
    return images['newtex'], images['corner']


def colours(background, corner):
    """The 16 colours of the tiles."""
    # the background's stripes: two rows light, two dark
    plain = [mix(BACKDROP, [c * SHADE for c in background[y][0][:3]],
                 ALPHA * background[y][0][3] / 255) for y in (0, 2)]
    lit = [mix(c, GOLD, LIT_ALPHA) for c in plain]
    edges = [corner[4][x][:3] for x in (1, 2)]
    out = [BACKDROP, WHITE, GOLD, GREY, *plain, *lit, *edges]
    return out + [(0, 0, 0)] * (16 - len(out))


def box(corner, fill, column, row):
    """One of a box's nine tiles: its stripes, then the bevel where the
    corner image has it."""
    # the framed square runs from texel 1 to texel 30 of the corner image
    xs = (1, 8, 23)[column]
    ys = (1, 8, 23)[row]
    tile = []
    for y in range(8):
        line = []
        for x in range(8):
            r, _, _, a = corner[ys + y if row != 1 else 8][
                xs + x if column != 1 else 8]
            if a > 128:
                line.append(EDGE_LIGHT if r > 140 else EDGE_DARK)
            else:
                line.append(fill + (y >> 1 & 1))
        tile.append(line)
    return tile


def thin(fill, column, row):
    """A tile of a box with a bevel a pixel wide, clear of the text on its
    top row."""
    tile = [[fill + (y >> 1 & 1)] * 8 for y in range(8)]
    if row == 0:
        tile[0] = [EDGE_LIGHT] * 8
    if row == 2:
        tile[7] = [EDGE_DARK] * 8
    for line in tile:
        if column == 0:
            line[0] = EDGE_LIGHT
        if column == 2:
            line[7] = EDGE_DARK
    return tile


def one_row(fill, column):
    """A tile of a box one row high."""
    return thin(fill, column, 0)[:7] + thin(fill, column, 2)[7:]


def build(game, theme):
    """The bytes of ui.bin, its tiles in frame.h's order."""
    background, corner = theme_art(game, theme)
    tiles = [[[0] * 8 for _ in range(8)]]
    for fill in (FILL, LIT_FILL):
        tiles += [box(corner, fill, c, r) for r in range(3) for c in range(3)]
    for fill in (FILL, LIT_FILL):
        tiles += [one_row(fill, c) for c in range(3)]
    for fill in (FILL, LIT_FILL):
        tiles += [thin(fill, c, r) for r in range(3) for c in range(3)]
    out = bytearray(b'XNUI')
    out += struct.pack('<2H', len(tiles), 0)
    for r, g, b in colours(background, corner):
        out += struct.pack('<H', r >> 3 | (g >> 3) << 5 | (b >> 3) << 10)
    for tile in tiles:
        for line in tile:
            out += bytes(line[x] | line[x + 1] << 4 for x in range(0, 8, 2))
    return bytes(out)


def main():
    ap = argparse.ArgumentParser(
        description=__doc__.split('\n', maxsplit=1)[0])
    ap.add_argument('game')
    ap.add_argument('--out', required=True)
    ap.add_argument('--theme', type=int, default=1, choices=range(1, 9))
    args = ap.parse_args()
    blob = build(args.game, args.theme)
    os.makedirs(args.out, exist_ok=True)
    path = os.path.join(args.out, 'ui.bin')
    with open(path, 'wb') as f:
        f.write(blob)
    print(f'{len(blob)} bytes in {path}')


if __name__ == '__main__':
    main()
