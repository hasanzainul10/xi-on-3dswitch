"""The Mog House's furniture for the DS, from the game's files.

Usage: furniture_nds.py <game folder> --out <folder> [--image <FFXiMain>]

What the game keeps of each piece, and where it stands, is as
tools/furniture3ds.py says. The models become GPU display lists and
small direct colour textures.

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
import os
import struct
import sys

import numpy as np

import char3ds
import collision3ds
import furniture3ds
import mesh_nds
import xifiles
import zone3ds

MAGIC = b'XNF1'
ENTRY = struct.Struct('<H4BHII')
ENTRY_START = 8
NO_TEXTURE = 0xFFFFFFFF
# a texture's longest side: 2 KB each
TEXTURE_SIDE = 32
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
    texels = mesh_nds.bgr555(small[..., :3], small[..., 3] >= 128)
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


def model(data, keys):
    """An item's model as furniture.bin has it and how far it reaches, or
    None."""
    found = [(at, size) for at, _, typ, size in furniture3ds.xidat.chunks(data)
             if typ == furniture3ds.MESH_TYPE]
    if not found:
        return None
    at, size = found[0]
    mesh = furniture3ds.unscramble(data[at + 16:at + size], keys)
    known = char3ds.find_textures([data])
    textures, lists, reach = [], [], 0.0
    for name, tris in triangles_of(mesh).items():
        tex = texture(*known[name]) if name in known else None
        # vertex: x, y, z, a normal, b, g, r, a, u, v
        corners, uv = tris[..., :3], tris[..., 10:12]
        light = mesh_nds.lifted(tris[..., [8, 7, 6]])
        col5 = np.clip(np.rint(light / 128 * 31), 0, 31).astype(int)
        colours = col5[..., 0] | col5[..., 1] << 5 | col5[..., 2] << 10
        place = np.rint(corners * mesh_nds.VERTEX_UNIT).astype(int)
        place = np.clip(place, -mesh_nds.VERTEX_MOST, mesh_nds.VERTEX_MOST)
        n = len(tris)
        cost, words = mesh_nds.chunk_list(
            np.arange(n), place, uv, colours, np.full(n, 31),
            np.full(n, 0 if tex else -1), [tex[0]] if tex else [],
            [(tex[2], tex[3])] if tex else [])
        index = NO_TEXTURE
        if tex:
            index = len(textures)
            textures.append(tex[:2])
        lists.append(struct.pack('<3I', index, cost, len(words)) + words)
        reach = max(reach, float(np.linalg.norm(corners, axis=2).max()))
    if not lists:
        return None
    out = bytearray(struct.pack('<2I', len(textures), len(lists)))
    for param, texels in textures:
        out += struct.pack('<2I', param, len(texels)) + texels
        out += bytes(-len(out) % 4)
    return bytes(out) + b''.join(lists), int(np.ceil(reach * 16)) + 1


def write(files, image, out):
    keys = collision3ds.key_table(image)
    table = furniture3ds.records(files)
    middles, places = furniture3ds.walls(image)
    index, blobs = [], bytearray()
    count = 0
    for item in sorted(table):
        flags, width, depth, _ = table[item]
        path = files.path(furniture3ds.model_file(item))
        made = None
        if path:
            with open(path, 'rb') as f:
                data = f.read()
            # skinned models are not read, as furniture3ds.py
            if not any(typ == furniture3ds.SKELETON_TYPE
                       for _, _, typ, _ in furniture3ds.xidat.chunks(data)):
                made = model(data, keys)
        blob, reach = made if made else (b'', 0)
        index.append([item, flags, width, depth, reach, len(blobs),
                      len(blob)])
        blobs += blob
        count += bool(blob)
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
    print(f'{count} models of {len(table)} items, '
          f'{(base + len(blobs)) >> 10} KB')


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
