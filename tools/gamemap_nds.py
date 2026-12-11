"""The game's zone maps, for the DS client's Map tab.

  py -3.12 tools/gamemap_nds.py <game folder> --out <folder>

The maps are tools/maps3ds.py's: the client's table of them (in
FFXiMain's data) and their 512 square images in the game's files. The
DS shows a map on its bottom screen as an 8-bit bitmap, so each image is
halved to 256 square and given a palette of its own:

  <out>/gmap/maps.bin   as maps3ds.py's maps/maps.bin ("XM3M0001")
  <out>/gmap/<zone>_<number>.bin   "XNGM", width and height (16 bits
      each), 256 colours (BGR555, 16 bits each), then the pixels a
      byte each, row by row, LZ11 (tools/lz11.py)

A place's pixel is half of what maps3ds.py says for the 512 image.

Made from your own game files. Keep them on your own console.
"""
import argparse
import os
import struct
import sys

from PIL import Image

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import lz11  # noqa: E402  pylint: disable=wrong-import-position
import maps3ds  # noqa: E402  pylint: disable=wrong-import-position
import ui3ds  # noqa: E402  pylint: disable=wrong-import-position
import xidat  # noqa: E402  pylint: disable=wrong-import-position
import xifiles  # noqa: E402  pylint: disable=wrong-import-position

SIDE = 256


def map_image(path):
    """A map file's image, as an RGB PIL image, or None."""
    with open(path, 'rb') as f:
        d = f.read()
    for at, _, kind, _ in xidat.chunks(d):
        if kind != maps3ds.IMAGE:
            continue
        _, rows = ui3ds.image_pixels(d, at)
        if rows is None:
            return None
        img = Image.new('RGB', (len(rows[0]), len(rows)))
        img.putdata([(r, g, b) for row in rows for r, g, b, _ in row])
        return img
    return None


def ds_map(img):
    """img halved, in 256 colours, as the DS's file."""
    small = img.resize((SIDE, SIDE), Image.Resampling.BOX)
    pal = small.quantize(256, method=Image.Quantize.MEDIANCUT)
    rgb = pal.getpalette()[:256 * 3]
    rgb += [0] * (256 * 3 - len(rgb))
    colours = b''.join(
        struct.pack('<H', (rgb[i] >> 3) | (rgb[i + 1] >> 3) << 5 |
                    (rgb[i + 2] >> 3) << 10)
        for i in range(0, 256 * 3, 3))
    return (b'XNGM' + struct.pack('<2H', SIDE, SIDE) + colours +
            lz11.compress(pal.tobytes()))


def main():
    ap = argparse.ArgumentParser(
        description=__doc__.split('\n', maxsplit=1)[0])
    ap.add_argument('game')
    ap.add_argument('--out', required=True)
    ap.add_argument('--image', default=xifiles.IMAGE,
                    help="the unpacked FFXiMain.dll (generated/)")
    args = ap.parse_args()
    with open(args.image, 'rb') as f:
        maps = maps3ds.read_table(f.read())
    files = xifiles.Files(args.game)
    out = os.path.join(args.out, 'gmap')
    os.makedirs(out, exist_ok=True)
    table, made, size = bytearray(), set(), 0
    for m in maps:
        key = (m['zone'], m['number'])
        if key in made:
            continue
        path = files.path(m['file'])
        img = map_image(path) if path and os.path.exists(path) else None
        if not img:
            continue
        data = ds_map(img)
        with open(os.path.join(out, f'{key[0]}_{key[1]}.bin'), 'wb') as f:
            f.write(data)
        made.add(key)
        size += len(data)
        table += struct.pack('<2H2B2h', m['zone'], m['item'], m['number'],
                             m['scale'], m['ox'], m['oy'])
    with open(os.path.join(out, 'maps.bin'), 'wb') as f:
        f.write(b'XM3M0001' + struct.pack('<I', len(made)) + table)
    print(f'{len(made)} maps, {size / 1e6:.1f} MB in {out}')


if __name__ == '__main__':
    main()
