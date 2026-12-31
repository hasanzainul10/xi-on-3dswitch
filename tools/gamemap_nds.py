"""The game's zone maps, for the DS client's Map tab.

  py -3.12 tools/gamemap_nds.py <game folder> --out <folder>
      [--hd <folder>] [--jobs N]

The maps are tools/maps3ds.py's: the client's table of them (in
FFXiMain's data) and their 512 square images in the game's files. --hd
is a folder of larger ones laid out as the game's (ROM/17/101.DAT), used
where it has a map: Remapster's 1024 pack
(https://github.com/AkadenTK/remapster_maps, CC BY-SA 4.0).

  <out>/gmap/maps.bin   as maps3ds.py's maps/maps.bin ("XM3M0001")
  <out>/gmap/<zone>_<number>.bin   "XNG2", the number of sizes (16
      bits), 256 colours from +8 (BGR555, 16 bits each), and from +1024
      the map 256 square, 512 square and, from a larger image, 1024
      square. Each is in tiles 64 square, row by row, a byte a pixel.
  <out>/gmap/credits.txt   whose maps the larger ones are

The tiles are not compressed: the paper's grain leaves 5% to win, and
the DS reads only those on its screen.

Made from your own game files. Keep them on your own console.
"""
import argparse
import multiprocessing
import os
import struct
import sys

import numpy as np
from PIL import Image

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import maps3ds  # noqa: E402  pylint: disable=wrong-import-position
import ui3ds  # noqa: E402  pylint: disable=wrong-import-position
import xidat  # noqa: E402  pylint: disable=wrong-import-position
import xifiles  # noqa: E402  pylint: disable=wrong-import-position
import zone3ds  # noqa: E402  pylint: disable=wrong-import-position

TILE = 64
# where a file's tiles start: whole sectors, which the card reads fastest
HEAD = 1024
CREDITS = """The maps with three sizes are made from Remapster's:
https://github.com/AkadenTK/remapster_maps
Licence: CC BY-SA 4.0, https://creativecommons.org/licenses/by-sa/4.0/
Changes: made smaller, 256 colours, cut into tiles.
"""


def map_rgb(d, at):
    """The RGB pixels of image chunk at, as ui3ds.image_pixels reads
    them, as an (h, w, 3) array; None for what it reads only slowly
    (data that stops short) or not at all."""
    p = at + 16
    w, h = struct.unpack_from('<ii', d, p + 21)
    bpp, = struct.unpack_from('<H', d, p + 31)
    src = p + 57
    fourcc = d[src:src + 4][::-1].decode('latin-1')
    if w <= 0 or h <= 0:
        return None
    if fourcc in ('DXT1', 'DXT3', 'DXT5'):
        fmt = struct.unpack('<I', fourcc.encode('latin-1'))[0]
        return zone3ds.dxt_array(fmt, w, h, d[src + 12:])[..., :3]
    if bpp == 8:
        bmp = d[p] == 0xB1
        if bmp:
            src += 4
        if len(d) < src + 1024 + w * h:
            return None
        pal = np.frombuffer(d, np.uint8, 1024, src).reshape(256, 4)
        idx = np.frombuffer(d, np.uint8, w * h, src + 1024).reshape(h, w)
        rgb = pal[idx][..., 2::-1]
        return rgb[::-1] if bmp else rgb
    if bpp == 32 and len(d) >= src + w * h * 4:
        s = np.frombuffer(d, np.uint8, w * h * 4, src).reshape(h, w, 4)
        return s[..., 2::-1]
    return None


def map_image(path):
    """A map file's image, as an RGB PIL image, or None."""
    with open(path, 'rb') as f:
        d = f.read()
    for at, _, kind, _ in xidat.chunks(d):
        if kind != maps3ds.IMAGE:
            continue
        rgb = map_rgb(d, at)
        if rgb is not None:
            return Image.fromarray(np.ascontiguousarray(rgb), 'RGB')
        _, rows = ui3ds.image_pixels(d, at)
        if rows is None:
            return None
        img = Image.new('RGB', (len(rows[0]), len(rows)))
        img.putdata([(r, g, b) for row in rows for r, g, b, _ in row])
        return img
    return None


def ds_map(img):
    """img in 256 colours at each size, as the DS's file."""
    sides = [256, 512, 1024] if min(img.size) >= 1024 else [256, 512]
    sizes = [img if img.size == (side, side) else
             img.resize((side, side), Image.Resampling.LANCZOS)
             for side in sides]
    pal = sizes[-1].quantize(256, method=Image.Quantize.MEDIANCUT)
    rgb = pal.getpalette()[:256 * 3]
    rgb += [0] * (256 * 3 - len(rgb))
    colours = b''.join(
        struct.pack('<H', (rgb[i] >> 3) | (rgb[i + 1] >> 3) << 5 |
                    (rgb[i + 2] >> 3) << 10)
        for i in range(0, 256 * 3, 3))
    out = [(b'XNG2' + struct.pack('<2H', len(sides), 0) +
            colours).ljust(HEAD, b'\0')]
    for side, size in zip(sides, sizes):
        px = np.asarray(size.quantize(palette=pal,
                                      dither=Image.Dither.NONE))
        n = side // TILE
        out.append(px.reshape(n, TILE, n, TILE).swapaxes(1, 2).tobytes())
    return b''.join(out)


def make(job):
    """Writes a map's file from the first of its table entries whose
    file has an image: (that entry's place in the list, the file's
    size), or None."""
    entries, dst = job
    for k, path in enumerate(entries):
        img = map_image(path) if path and os.path.exists(path) else None
        if img:
            data = ds_map(img)
            with open(dst, 'wb') as f:
                f.write(data)
            return k, len(data)
    return None


def main():
    ap = argparse.ArgumentParser(
        description=__doc__.split('\n', maxsplit=1)[0])
    ap.add_argument('game')
    ap.add_argument('--out', required=True)
    ap.add_argument('--hd', help='a folder of larger maps, in the '
                    'folders the game has them in')
    ap.add_argument('--image', default=xifiles.IMAGE,
                    help="the unpacked FFXiMain.dll (generated/)")
    ap.add_argument('--jobs', type=int, default=os.cpu_count() or 1,
                    help='maps made at once (default: the CPU threads)')
    args = ap.parse_args()
    with open(args.image, 'rb') as f:
        maps = maps3ds.read_table(f.read())
    files = xifiles.Files(args.game)
    out = os.path.join(args.out, 'gmap')
    os.makedirs(out, exist_ok=True)
    # each map's table entries, in the order the table has them
    keys = {}
    for i, m in enumerate(maps):
        keys.setdefault((m['zone'], m['number']), []).append((i, m))
    larger = {}
    for folder, _, names in os.walk(args.hd or ''):
        for name in names:
            path = os.path.join(folder, name)
            larger[os.path.relpath(path, args.hd).lower()] = path

    def best(m):
        path = files.path(m['file'])
        if not path:
            return path
        return larger.get(os.path.relpath(path, args.game).lower(), path)

    todo = [([best(m) for _, m in ms],
             os.path.join(out, f'{zone}_{number}.bin'))
            for (zone, number), ms in keys.items()]
    found, size = [], 0
    with multiprocessing.Pool(max(1, min(args.jobs, len(todo)))) as pool:
        results = list(pool.imap(make, todo))
    for ms, got in zip(keys.values(), results):
        if got:
            found.append(ms[got[0]])
            size += got[1]
    # in the table's order of the entries the maps were made from
    table = b''.join(
        struct.pack('<2H2B2h', m['zone'], m['item'], m['number'],
                    m['scale'], m['ox'], m['oy']) for _, m in sorted(
                        found, key=lambda found: found[0]))
    made = len(found)
    with open(os.path.join(out, 'maps.bin'), 'wb') as f:
        f.write(b'XM3M0001' + struct.pack('<I', made) + table)
    hd = sum(todo[i][0][got[0]] in larger.values()
             for i, got in enumerate(results) if got)
    if hd:
        with open(os.path.join(out, 'credits.txt'), 'w',
                  encoding='utf-8') as f:
            f.write(CREDITS)
    print(f'{made} maps ({hd} from {args.hd}), {size / 1e6:.1f} MB in {out}')


if __name__ == '__main__':
    main()
