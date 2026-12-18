"""The airships and ferries for the DS, from the game's files.

Usage: ships_nds.py <game folder> --out <folder> [--image <FFXiMain>]

Which ship an entity is, and how its routes run, is as tools/ships3ds.py
says; the routes are packed the same way, for platforms/3ds/ship.c. The
hulls are thinned to what the DS can draw (tools/thin_nds.py) and packed
as tools/furniture_nds.py packs a model. A hull keeps its most used
textures. The rest of it is drawn in each texture's mean colour, in one
list, as the DS has little texture memory to spare beside a town's.

<out>/ships.bin, little-endian:
  "XNSH", how many ships (u32), then each ship by its number: where its
  routes start and their size, where its model starts and its size, and
  how far the model reaches from its origin (1/16 yalm) and how many of
  its lists are the near hull (u32 each; sizes 0 for none). The lists
  past those are the hull thinned further, for a ship farther off; both
  use the same textures. Ships that look alike share one model.
"""
import argparse
import os
import struct
import sys

import numpy as np

import char3ds
import collision3ds
import furniture3ds
import furniture_nds
import ships3ds
import thin_nds
import xifiles

MAGIC = b'XNSH'
ENTRY = struct.Struct('<6I')
# what a hull keeps of the DS's 2048 triangles a frame
TRIANGLES = 400
# and the hull drawn past NEAR yalms (platforms/nds/source/ships.c), which
# may lose more of its surface: an airship's small parts, half of it
MID_TRIANGLES, MID_KEPT = 150, 0.5
# the textured lists a hull keeps: 2 KB of texture memory each
TEXTURES = 6
# the vertex colours' columns, red first (furniture_nds.pack)
RGB = [8, 7, 6]


def mean_colour(texels):
    """A packed texture's mean colour, red first, 0 to 1."""
    v = np.frombuffer(texels, '<u2')
    v = v[v >> 15 == 1]
    if v.size == 0:
        return np.ones(3)
    rgb = np.stack([v & 31, v >> 5 & 31, v >> 10 & 31], axis=-1)
    return rgb.mean(axis=0) / 31


def coloured(tris, textures, kept):
    """tris with the textures past kept drawn in their mean colour, in one
    list."""
    out = {n: tris[n] for n in kept if n in tris}
    rest = []
    for name, t in tris.items():
        if name in kept:
            continue
        t = np.array(t)
        if name in textures:
            t[..., RGB] *= mean_colour(textures[name][1])
        rest.append(t)
    if rest:
        out['\0plain'] = np.concatenate(rest)
    return out


def hull(data, keys):
    """A ship's model as furniture_nds.pack() packs one, its reach and
    how many of its lists are the near hull; None for one with no hull."""
    found = {}
    for at, name, typ, size in furniture3ds.xidat.chunks(data):
        if typ == furniture3ds.MESH_TYPE:
            found.setdefault(name.rstrip('\0'), (at, size))
    pick = next((found[n] for n in ships3ds.MESHES if n in found), None)
    if not pick:
        return None
    at, size = pick
    mesh = furniture3ds.unscramble(data[at + 16:at + size], keys)
    tris = furniture_nds.triangles_of(mesh)
    if not tris:
        return None
    mid = thin_nds.thin(tris, MID_TRIANGLES, kept=MID_KEPT)
    tris = thin_nds.thin(tris, TRIANGLES)
    known = char3ds.find_textures([data])
    textures = {}
    for name in tris:
        if name in known:
            tex = furniture_nds.texture(*known[name])
            if tex:
                textures[name] = tex
    by_use = sorted(tris, key=lambda n: -thin_nds.surface({n: tris[n]}))
    kept = [n for n in by_use if n in textures][:TEXTURES]
    near = coloured(tris, textures, kept)
    far = coloured(mid, textures, kept)
    out = dict(near)
    out.update({'\1' + n: t for n, t in far.items()})
    known = {n: textures[n] for n in kept}
    known.update({'\1' + n: textures[n] for n in kept})
    model, reach = furniture_nds.pack(out, known)
    return model, reach, len(near)


def write(files, image, out):
    keys = collision3ds.key_table(image)
    blobs, entries, stored = bytearray(), [], {}
    base = len(MAGIC) + 4 + ENTRY.size * ships3ds.SHIPS
    for k in range(ships3ds.SHIPS):
        path = files.path(ships3ds.FIRST_FILE + k)
        route = model = None
        if path:
            with open(path, 'rb') as f:
                data = f.read()
            route = ships3ds.routes(data)
        if route is None:
            entries.append((0, 0, 0, 0, 0, 0))
            continue
        made = hull(data, keys)
        if made is None:
            entries.append((0, 0, 0, 0, 0, 0))
            continue
        model, reach, near = made
        route_at = base + len(blobs)
        blobs += route
        if model not in stored:
            stored[model] = base + len(blobs)
            blobs += model + bytes(-len(model) % 4)
        entries.append((route_at, len(route), stored[model], len(model),
                        reach, near))
        print(f'ship {k}: {len(model) >> 10} KB, reaches '
              f'{reach / 16:.1f} yalms')
    head = MAGIC + struct.pack('<I', ships3ds.SHIPS)
    head += b''.join(ENTRY.pack(*e) for e in entries)
    with open(os.path.join(out, 'ships.bin'), 'wb') as f:
        f.write(head + blobs)
    print(f'{sum(1 for e in entries if e[1])} ships, {len(stored)} models, '
          f'{(len(head) + len(blobs)) >> 10} KB')


def main():
    ap = argparse.ArgumentParser(
        description=__doc__.split('\n', maxsplit=1)[0])
    ap.add_argument('game')
    ap.add_argument('--out', required=True)
    ap.add_argument('--image', default=xifiles.IMAGE)
    args = ap.parse_args()
    with open(args.image, 'rb') as f:
        image = f.read()
    os.makedirs(args.out, exist_ok=True)
    write(xifiles.Files(args.game), image, args.out)


if __name__ == '__main__':
    sys.exit(main())
