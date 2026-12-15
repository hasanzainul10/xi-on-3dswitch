"""Contact sheets of the furniture models before and after thinning.

Usage: furniture_preview_nds.py <game folder> --out <folder>
      [--image <FFXiMain>] [--least N] [item ...]

Each model is drawn as the DS would show it, PIXELS to a yalm with its
own small textures, then enlarged to fill its cell: the game's on the
left, tools/furniture_nds.py's on the right, with the item's number and
both triangle counts. The heaviest come first. --least leaves out models
with fewer triangles, and naming items draws only those.
"""
import argparse
import os
import sys

import numpy as np
from PIL import Image, ImageDraw

import collision3ds
import furniture3ds
import furniture_nds
import mesh_nds
import thin_nds
import xifiles

# pixels a yalm at the camera's usual distance, as the sprites are drawn
PIXELS = 16
CELL = 200
COLUMNS, ROWS = 4, 6
LABEL = 12
YAW, PITCH = np.radians(35), np.radians(30)
BACKGROUND = (96, 96, 112)


def view(points):
    """Game points (y down) as screen x, y and depth, from above and to
    one side."""
    x, y, z = points[..., 0], -points[..., 1], points[..., 2]
    x, z = (x * np.cos(YAW) - z * np.sin(YAW),
            x * np.sin(YAW) + z * np.cos(YAW))
    y, z = (y * np.cos(PITCH) - z * np.sin(PITCH),
            y * np.sin(PITCH) + z * np.cos(PITCH))
    return np.stack([x, -y, z], axis=-1)


def texels_of(tex):
    _, data, w, h = tex
    px = np.frombuffer(data, '<u2').reshape(h, w)
    rgb = np.stack([px >> s & 31 for s in (0, 5, 10)], axis=-1)
    return rgb / 31.0, px >> 15 > 0


def draw(tris, textures, low, size):
    """The model on size (w, h) pixels, low being the screen point of the
    first."""
    w, h = size
    img = np.full((h, w, 3), BACKGROUND, np.float64) / 255
    near = np.full((h, w), -np.inf)
    for name, t in tris.items():
        tex = textures.get(name)
        texels = texels_of(tex) if tex else None
        light = np.clip(mesh_nds.lifted(t[..., [8, 7, 6]]) / 128, 0, 1)
        screen = view(t[..., :3])
        for k in range(len(t)):
            p = screen[k, :, :2] * PIXELS - low
            (ax, ay), (bx, by), (cx, cy) = p
            area = (bx - ax) * (cy - ay) - (cx - ax) * (by - ay)
            if abs(area) < 1e-9:
                continue
            x0, y0 = np.clip(np.floor(p.min(axis=0)), 0, (w - 1, h - 1))
            x1, y1 = np.clip(np.ceil(p.max(axis=0)), 0, (w - 1, h - 1))
            gx, gy = np.meshgrid(np.arange(x0, x1 + 1) + 0.5,
                                 np.arange(y0, y1 + 1) + 0.5)
            b = ((gx - ax) * (cy - ay) - (cx - ax) * (gy - ay)) / area
            c = ((bx - ax) * (gy - ay) - (gx - ax) * (by - ay)) / area
            a = 1 - b - c
            weights = np.stack([a, b, c], axis=-1)
            inside = (weights >= -1e-6).all(axis=-1)
            depth = weights @ screen[k, :, 2]
            rows = (gy - 0.5).astype(int)
            cols = (gx - 0.5).astype(int)
            colour = weights @ light[k]
            shows = inside & (depth > near[rows, cols])
            if texels:
                th, tw = texels[1].shape
                uv = weights @ t[k, :, 10:12]
                u = np.floor(uv[..., 0] * tw).astype(int) % tw
                v = np.floor(uv[..., 1] * th).astype(int) % th
                shows &= texels[1][v, u]
                colour = colour * texels[0][v, u]
            img[rows[shows], cols[shows]] = np.clip(colour[shows], 0, 1)
            near[rows[shows], cols[shows]] = depth[shows]
    return Image.fromarray((img * 255).astype(np.uint8))


def cell(item, before, after, textures):
    every = np.concatenate([view(t[..., :3]).reshape(-1, 3)
                            for t in before.values()])[:, :2] * PIXELS
    low = np.floor(every.min(axis=0)) - 1
    size = (np.ceil(every.max(axis=0)) + 1 - low).astype(int)
    scale = min(4.0, CELL / size.max())
    out = Image.new('RGB', (CELL * 2 + 4, CELL + LABEL), (32, 32, 32))
    for i, tris in enumerate((before, after)):
        small = draw(tris, textures, low, tuple(size))
        shown = small.resize(tuple(np.maximum(size * scale, 1).astype(int)),
                             Image.Resampling.NEAREST)
        out.paste(shown, (i * (CELL + 4), LABEL))
    counts = [sum(len(t) for t in m.values()) for m in (before, after)]
    ImageDraw.Draw(out).text(
        (2, 0), f'{item}: {counts[0]} -> {counts[1]} triangles, '
        f'{thin_nds.longest_side(before):.1f} yalms', fill=(255, 255, 255))
    return out


def main():
    ap = argparse.ArgumentParser(
        description=__doc__.split('\n', maxsplit=1)[0])
    ap.add_argument('game')
    ap.add_argument('items', nargs='*', type=int)
    ap.add_argument('--out', required=True)
    ap.add_argument('--image', default=xifiles.IMAGE)
    ap.add_argument('--least', type=int, default=0)
    args = ap.parse_args()
    with open(args.image, 'rb') as f:
        keys = collision3ds.key_table(f.read())
    files = xifiles.Files(args.game)
    models, seen = [], set()
    for item in args.items or sorted(furniture3ds.records(files)):
        data = furniture_nds.model_data(files, item)
        if data is None or data in seen:
            continue
        seen.add(data)
        read = furniture_nds.parse(data, keys)
        if read and sum(len(t) for t in read[0].values()) >= args.least:
            models.append((item, *read))
    models.sort(key=lambda m: -sum(len(t) for t in m[1].values()))
    os.makedirs(args.out, exist_ok=True)
    each = COLUMNS * ROWS
    for page in range(0, len(models), each):
        sheet = Image.new('RGB', (COLUMNS * (CELL * 2 + 12),
                                  ROWS * (CELL + LABEL + 6)))
        for n, (item, tris, textures) in enumerate(models[page:page + each]):
            thinned = thin_nds.thin(tris, furniture_nds.target_of(item, tris))
            sheet.paste(cell(item, tris, thinned, textures),
                        (n % COLUMNS * (CELL * 2 + 12),
                         n // COLUMNS * (CELL + LABEL + 6)))
        sheet.save(os.path.join(args.out, f'sheet{page // each:02}.png'))
    print(f'{len(models)} models on {(len(models) + each - 1) // each} sheets')


if __name__ == '__main__':
    sys.exit(main())
