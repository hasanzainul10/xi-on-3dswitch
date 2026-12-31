"""The Mog House's furniture for the DS, from the game's files.

Usage: furniture_nds.py <game folder> --out <folder> [--image <FFXiMain>]
    [--jobs N]

What the game keeps of each piece, and where it stands, is as
tools/furniture3ds.py says. The models are thinned to what the DS can
draw (tools/thin_nds.py) and become GPU display lists and small direct
colour textures. Items with the same model share one copy of it.

<out>/furniture.bin, little-endian:
  "XNF1", the items, the wall places downstairs, in room 289 and
  upstairs (u32 each), each floor's middle column and row (2 floats
  each), each wall place (x, y, z floats, its turn u32), then each item
  by number: its number (u16), flags, width, depth (u8), 0 (u8), how far
  its model reaches from its origin (u16, 1/16 yalm), where its model
  starts and its size (u32 each; size 0 for none). A model: how many
  textures and lists (u32), each texture's TEXIMAGE_PARAM (address 0)
  and bytes (u32) then its texels, padded to 4, then each list's texture
  (u32, ~0 for none), its cost (u32), its bytes (u32) and the list as
  tools/mesh_nds.py packs one. A textured list's fourth word is its
  TEXIMAGE_PARAM, for the client to add the texture's address to.
"""
import argparse
import multiprocessing
import os
import struct
import sys

import numpy as np

import char3ds
import collision3ds
import furniture3ds
import map_nds
import mesh_nds
import thin_nds
import xifiles
import zone3ds

MAGIC = b'XNF1'
ENTRY = struct.Struct('<H4BHII')
ENTRY_START = 8
NO_TEXTURE = 0xFFFFFFFF
# a texture's longest side: 2 KB each
TEXTURE_SIDE = 32
# the triangles a model keeps, by its longest side up to so many yalms
TARGETS = ((1.0, 60), (2.5, 120), (float('inf'), 250))
# pieces that stop reading at their size's count: the statues' figures, a
# shell's markings, a banner's emblem and a console's shape
BY_HAND = dict.fromkeys(range(3719, 3729), 200)
BY_HAND.update({182: 240, 453: 300, 3634: 300})
DXT = (zone3ds.DXT1, zone3ds.DXT2, zone3ds.DXT3, zone3ds.DXT4,
       zone3ds.DXT5)


def power_of_two(n):
    p = 8
    while p * 2 <= min(n, TEXTURE_SIDE):
        p *= 2
    return p


def texture(fmt, w, h, data):
    """A game texture as (TEXIMAGE_PARAM, texels, width, height), or
    None for one not read."""
    if fmt in DXT:
        px = zone3ds.dxt_array(fmt, w, h, data)
    else:
        px = zone3ds.decode_plain(fmt, w, h, data)
    if px is None:
        return None
    px = np.asarray(px, np.float64)
    h0, w0 = px.shape[:2]
    tw, th = power_of_two(w0), power_of_two(h0)
    rows = np.arange(th * 4) * h0 // (th * 4)
    cols = np.arange(tw * 4) * w0 // (tw * 4)
    small = mesh_nds.shrink(px[rows][:, cols], tw, th)
    # the game's opaque is 128, dithered either side of it
    texels = mesh_nds.bgr555(small[..., :3],
                             small[..., 3] > map_nds.ALPHA_REF)
    size_s = tw.bit_length() - 4
    size_t = th.bit_length() - 4
    # repeated both ways, direct colour
    param = 3 << 16 | size_s << 20 | size_t << 23 | 7 << 26
    return param, texels.astype('<u2').tobytes(), tw, th


def triangles_of(mesh):
    """Each texture name's triangles: corners, uv and colours."""
    out = {}
    for name, _, verts, strip in furniture3ds.pieces(mesh):
        tris = out.setdefault(name, [])
        for i in range(len(strip) - 2):
            a, b, c = strip[i:i + 3]
            if a == b or b == c or a == c or max(a, b, c) >= len(verts):
                continue
            if i % 2:
                a, b = b, a
            tris.append([verts[a], verts[b], verts[c]])
    return {name: np.array(t, np.float64) for name, t in out.items() if t}


def parse(data, keys):
    """An item's model as its triangles (triangles_of()) and its textures
    by name, or None."""
    found = [(at, size) for at, _, typ, size in furniture3ds.xidat.chunks(data)
             if typ == furniture3ds.MESH_TYPE]
    if not found:
        return None
    at, size = found[0]
    mesh = furniture3ds.unscramble(data[at + 16:at + size], keys)
    tris = triangles_of(mesh)
    if not tris:
        return None
    known = char3ds.find_textures([data])
    textures = {name: texture(*known[name]) for name in tris if name in known}
    return tris, textures


def target_of(item, tris):
    if item in BY_HAND:
        return BY_HAND[item]
    side = thin_nds.longest_side(tris)
    return next(n for most, n in TARGETS if side <= most)


def pack(tris, known):
    """A model as furniture.bin has it, and how far it reaches."""
    textures, used, lists, reach = [], [], [], 0.0
    for name, corners_of in tris.items():
        tex = known.get(name)
        # vertex: x, y, z, a normal, b, g, r, a, u, v
        corners, uv = corners_of[..., :3], corners_of[..., 10:12]
        light = mesh_nds.lifted(corners_of[..., [8, 7, 6]])
        col5 = np.clip(np.rint(light / 128 * 31), 0, 31).astype(int)
        colours = col5[..., 0] | col5[..., 1] << 5 | col5[..., 2] << 10
        place = np.rint(corners * mesh_nds.VERTEX_UNIT).astype(int)
        place = np.clip(place, -mesh_nds.VERTEX_MOST, mesh_nds.VERTEX_MOST)
        n = len(corners_of)
        cost, words = mesh_nds.chunk_list(
            np.arange(n), place, uv, colours, np.full(n, 31),
            np.full(n, 0 if tex else -1), [tex[0]] if tex else [],
            [(tex[2], tex[3])] if tex else [])
        index = NO_TEXTURE
        if tex:
            # lists given one texture object share its copy
            index = next((i for i, t in enumerate(used) if t is tex),
                         len(textures))
            if index == len(textures):
                used.append(tex)
                textures.append(tex[:2])
        lists.append(struct.pack('<3I', index, cost, len(words)) + words)
        reach = max(reach, float(np.linalg.norm(corners, axis=2).max()))
    out = bytearray(struct.pack('<2I', len(textures), len(lists)))
    for param, texels in textures:
        out += struct.pack('<2I', param, len(texels)) + texels
        out += bytes(-len(out) % 4)
    return bytes(out) + b''.join(lists), int(np.ceil(reach * 16)) + 1


def model_data(files, item):
    """An item's model file, or None for one with no still model."""
    path = files.path(furniture3ds.model_file(item))
    if not path:
        return None
    with open(path, 'rb') as f:
        data = f.read()
    # skinned models are not read, as furniture3ds.py
    if any(typ == furniture3ds.SKELETON_TYPE
           for _, _, typ, _ in furniture3ds.xidat.chunks(data)):
        return None
    return data


def model(job):
    """A distinct model's (blob, reach) as pack() gives them: (b'', 0) for
    one with nothing read."""
    data, item, keys = job
    read = parse(data, keys)
    if not read:
        return b'', 0
    tris = thin_nds.thin(read[0], target_of(item, read[0]))
    return pack(tris, read[1])


def write(files, image, out, jobs):
    keys = collision3ds.key_table(image)
    table = furniture3ds.records(files)
    middles, places = furniture3ds.walls(image)
    # each item's model file, and each distinct model's first item; items
    # with the same file share a model unless one is thinned by hand
    datas, first = {}, {}
    for item in sorted(table):
        data = model_data(files, item)
        datas[item] = data
        if data is not None:
            first.setdefault((data, BY_HAND.get(item)), item)
    with multiprocessing.Pool(max(1, min(jobs, len(first)))) as pool:
        models = dict(zip(first, pool.map(
            model, [(key[0], item, keys) for key, item in first.items()],
            chunksize=1)))
    index, blobs = [], bytearray()
    # each model file's and each packed model's place in blobs
    made, stored = {}, {}
    count = 0
    for item in sorted(table):
        flags, width, depth, _ = table[item]
        data = datas[item]
        if data is None:
            index.append([item, flags, width, depth, 0, 0, 0])
            continue
        key = data, BY_HAND.get(item)
        if key not in made:
            blob, reach = models[key]
            if blob not in stored:
                stored[blob] = len(blobs)
                blobs += blob
            made[key] = reach, stored[blob], len(blob)
        index.append([item, flags, width, depth, *made[key]])
        count += bool(made[key][2])
    head = bytearray(MAGIC + struct.pack('<4I', len(table),
                                         *furniture3ds.WALLS))
    head += struct.pack('<4f', *middles)
    for x, y, z, turn in places:
        head += struct.pack('<3fI', x, y, z, turn)
    base = len(head) + ENTRY.size * len(index)
    entries = b''.join(
        ENTRY.pack(item, flags, width, depth, 0, reach,
                   base + start if size else 0, size)
        for item, flags, width, depth, reach, start, size in index)
    with open(os.path.join(out, 'furniture.bin'), 'wb') as f:
        f.write(head + entries + blobs)
    print(f'{count} models of {len(table)} items, {len(stored)} stored, '
          f'{(base + len(blobs)) >> 10} KB')


def main():
    ap = argparse.ArgumentParser(
        description=__doc__.split('\n', maxsplit=1)[0])
    ap.add_argument('game')
    ap.add_argument('--out', required=True)
    ap.add_argument('--image', default=xifiles.IMAGE)
    ap.add_argument('--jobs', type=int, default=os.cpu_count() or 1,
                    help='models thinned at once (default: the CPU threads)')
    args = ap.parse_args()
    with open(args.image, 'rb') as f:
        image = f.read()
    os.makedirs(args.out, exist_ok=True)
    write(xifiles.Files(args.game), image, args.out, args.jobs)


if __name__ == '__main__':
    sys.exit(main())
