"""The Mog House's furniture, for the 3DS client, from the game's files.

  py -3.12 tools/furniture3ds.py <game folder> --out <folder>

The client (FFXiMain, build 30251227_0) keeps what it knows of each piece
of furniture in file 32922, a chunk of type 0x59 named "furn": 1,024
records of 8 bytes from +8 of its data, one an item. A record is a flag
byte (1: it hangs on a wall, 2: other pieces stand on it, 4: it stands
on such a piece, 8: a gardening pot), a byte, the item's number (16
bits), its width and depth in cells (8 bits each) and its height in
hundredths (16 bits). The client finds an item's record by its number,
less 0xC00 from 0xE00 on (0x101d1940).

An item's model is in file 32927 + its number under 0x100, 51183 + it
under 0x200, and 59227 + it from 0xE00 to 0xFFF (0x101cb560). The file
holds the model's textures (type 0x20) and its mesh (type 0x2E), which
is scrambled as the zone's (tools/collision3ds.py), by another rule
(0x1016e790): from byte 8 to the size in its first 24 bits, each byte is
xor'd with a key from the same table, which moves on as it goes. Then
the mesh has its name at +0x10, at +0x20 how many parts (32 bits), its
box (6 floats) and where each part starts (32 bits each). A part has
how many pieces (32 bits), its box and a word, then each piece: its
texture's 16-character name, how many vertices and a flag word (16 bits
each), the vertices (x, y, z, a normal, RGBA bytes and u, v: 36 bytes),
how many indices (32 bits) and the indices of a triangle strip (16 bits
each), up to the next 4 bytes. A few pieces are skinned models, as a
character's; those are not written yet.

Where a piece stands (0x101cc4f0): a cell is 0.6 across. Its column and
row less the floor's middle (10 and 12 downstairs, 10 and 13 upstairs),
times 0.6, plus half its width and depth (0.3 a cell) is its middle;
its level times 0.1 is how high it stands (the game's up is -y). It
turns by its rotation times a quarter turn, and turned by 1 or 3 its
width and depth swap. A piece that hangs on a wall goes on one of the
floor's wall places instead (0x101cb5f0): 5 downstairs (room 289 has
its own 5) and 92 upstairs, each a point and how far it turns (a byte
of quarter turns, from 0x68 bytes before the points).

  <out>/furniture.pak
    "XF3F0002", the items (32 bits), and the wall places downstairs, in
    room 289 and upstairs (32 bits each); each floor's middle column and
    row (2 floats each); each wall place: x, y, z (floats) and its turn
    (32 bits); each item by number: its number (16 bits), flags, width,
    depth (8 bits each), 1 when its model is skinned (8 bits), height
    (16 bits), 32 bits of nothing, where its model starts and its size
    (32 bits each; 0 for none); then the models: textures and batches
    (32 bits each), each texture as tools/zone3ds.py writes one (format,
    width, height, levels and size, 32 bits each, then the texels, up
    to the next 4 bytes), and each batch: its texture (~0 for none),
    flags (1: alpha tested), vertices and indices (32 bits each), its
    origin, scale and texture scale and offset (8 floats), then the
    vertices (16 bytes each, as a zone pack's) and indices, up to the
    next 4 bytes

Made from your own game files. Keep them on your own console.
"""
import argparse
import os
import struct
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import char3ds  # noqa: E402  pylint: disable=wrong-import-position
import collision3ds  # noqa: E402  pylint: disable=wrong-import-position
import xidat  # noqa: E402  pylint: disable=wrong-import-position
import xifiles  # noqa: E402  pylint: disable=wrong-import-position
import zone3ds  # noqa: E402  pylint: disable=wrong-import-position

TABLE_FILE = 32922
TABLE_TYPE, MESH_TYPE, SKELETON_TYPE = 0x59, 0x2E, 0x29
RECORDS = 1024
MAGIC = b'XF3F0002'
NO_TEXTURE = 0xFFFFFFFF
ALPHA_TESTED = 1
# The floors' middles (column, row): 1F's x, y, z, then 2F's
MIDDLE_SIG = struct.pack('<8f', 10, 0, 12, 1, 10, 0, 13, 1)
# The first wall place downstairs
WALL_SIG = struct.pack('<4f', 6.5, -3.0, 4.55, 1.0)
WALLS = (5, 5, 92)
WALL_TURNS = 0x68
UPSTAIRS_TURNS = 8
ENTRY = struct.Struct('<H4BH4xII')
ENTRY_START = 12


def model_file(item):
    """The file of an item's model, or None (0x101cb560)."""
    if item < 0x100:
        return 32927 + item
    if item < 0x200:
        return 51183 + item
    if 0xE00 <= item < 0x1000:
        return 59227 + item
    return None


def records(files):
    """Each item's (flags, width, depth, height), by its number."""
    with open(files.path(TABLE_FILE), 'rb') as f:
        data = f.read()
    for at, _, typ, _ in xidat.chunks(data):
        if typ != TABLE_TYPE:
            continue
        out = {}
        for k in range(RECORDS):
            flags, _, item, width, depth, height = struct.unpack_from(
                '<BBHBBH', data, at + 16 + 8 + 8 * k)
            if item and model_file(item):
                out[item] = (flags, width, depth, height)
        return out
    raise SystemExit(f'no furniture table in file {TABLE_FILE}')


def walls(image):
    """The floors' middles and each wall place (x, y, z, turn)."""
    at = image.find(MIDDLE_SIG)
    if at < 0:
        raise SystemExit('no floor middles in the client image')
    middles = struct.unpack_from('<4f', image, at)[0::2] + \
        struct.unpack_from('<4f', image, at + 16)[0::2]
    at = image.find(WALL_SIG)
    if at < 0:
        raise SystemExit('no wall places in the client image')
    places = []
    turns = (image[at - WALL_TURNS:at - WALL_TURNS + WALLS[0]] * 2 +
             image[at - WALL_TURNS + UPSTAIRS_TURNS:
                   at - WALL_TURNS + UPSTAIRS_TURNS + WALLS[2]])
    for k in range(sum(WALLS)):
        x, y, z, _ = struct.unpack_from('<4f', image, at + 16 * k)
        places.append((x, y, z, turns[k]))
    return middles, places


def unscramble(block, keys):
    """A mesh chunk's data as the client reads it (0x1016e790)."""
    b = bytearray(block)
    if len(b) < 8 or b[3] < 5:
        return b
    end = min(struct.unpack_from('<I', b, 0)[0] & 0xFFFFFF, len(b))
    key, step = keys[b[5] ^ 0xF0], 0
    for at in range(8, end):
        low = key & 0xFF
        step += 1
        key += step
        b[at] ^= (((low << 8) | low) >> (key & 7)) & 0xFF
        step += 1
        key += step
    return b


def pieces(mesh):
    """Each piece: (texture name, flags, vertices, strip indices)."""
    parts = struct.unpack_from('<I', mesh, 0x20)[0]
    out = []
    for start in struct.unpack_from(f'<{parts}I', mesh, 0x3C):
        count = struct.unpack_from('<I', mesh, start)[0]
        at = start + 0x20
        for _ in range(count):
            name = mesh[at:at + 16].decode('latin-1')
            nverts, flags = struct.unpack_from('<HH', mesh, at + 16)
            at += 20
            verts = [struct.unpack_from('<6f4B2f', mesh, at + 36 * k)
                     for k in range(nverts)]
            at += 36 * nverts
            nindices = struct.unpack_from('<I', mesh, at)[0]
            strip = struct.unpack_from(f'<{nindices}H', mesh, at + 4)
            at = (at + 4 + 2 * nindices + 3) & ~3
            out.append((name, flags, verts, strip))
    return out


def model(data, keys, name=None, plain_first=False):
    """An item's model, as furniture.pak has it, or None.

    The file's first mesh, or the one of that four-letter name. With
    plain_first, a piece whose flags are 0 is opaque whatever its
    texture's alpha says (the alpha only cuts out the pieces after it).
    """
    found = [(at, size) for at, chunk, typ, size in xidat.chunks(data)
             if typ == MESH_TYPE and
             (name is None or chunk.rstrip('\0') == name)]
    if not found:
        return None
    at, size = found[0]
    mesh = unscramble(data[at + 16:at + size], keys)
    textures = char3ds.find_textures([data])
    names, texels, batches = {}, bytearray(), bytearray()
    nbatches = 0
    for name, pflags, verts, strip in pieces(mesh):
        if name in textures and name not in names:
            fmt, w, h, levels, tex = zone3ds.convert_texture(
                *textures[name])
            names[name] = (len(names), fmt)
            texels += struct.pack('<5I', fmt, w, h, levels, len(tex)) + tex
            texels += bytes(-len(texels) % 4)
        batch = zone3ds.Batch()
        for i in range(len(strip) - 2):
            a, b, c = strip[i:i + 3]
            if a == b or b == c or a == c or max(a, b, c) >= len(verts):
                continue
            tri = (a, b, c) if i % 2 == 0 else (b, a, c)
            batch.add(tuple(((verts[k][0], verts[k][1], verts[k][2]),
                             verts[k][10], verts[k][11],
                             verts[k][6:10]) for k in tri))
        if not batch.tris:
            continue
        tex, fmt = names.get(name, (NO_TEXTURE, 0))
        vb, ib, org, scale, uvs, uvo = batch.pack()
        cut = fmt and not (plain_first and not pflags)
        batches += struct.pack('<4I8f', tex, ALPHA_TESTED if cut else 0,
                               len(batch.verts), len(ib) // 2, *org, scale,
                               *uvs, *uvo)
        batches += vb + ib + bytes(-len(ib) % 4)
        nbatches += 1
    if not nbatches:
        return None
    return struct.pack('<2I', len(names), nbatches) + texels + batches


def write(files, image, out):
    keys = collision3ds.key_table(image)
    table = records(files)
    middles, places = walls(image)
    index, blobs = bytearray(), bytearray()
    counts = {'models': 0, 'skinned': 0, 'none': 0}
    for item in sorted(table):
        flags, width, depth, height = table[item]
        path = files.path(model_file(item))
        blob, skinned = None, 0
        if path:
            with open(path, 'rb') as f:
                data = f.read()
            skinned = int(any(typ == SKELETON_TYPE
                              for _, _, typ, _ in xidat.chunks(data)))
            blob = None if skinned else model(data, keys)
        kind = 'models' if blob else 'skinned' if skinned else 'none'
        counts[kind] += 1
        index += ENTRY.pack(item, flags, width, depth, skinned, height,
                            len(blobs) if blob else 0,
                            len(blob) if blob else 0)
        if blob:
            blobs += blob
    head = bytearray(MAGIC + struct.pack('<4I', len(table), *WALLS))
    head += struct.pack('<4f', *middles)
    for x, y, z, turn in places:
        head += struct.pack('<3fI', x, y, z, turn)
    base = len(head) + len(index)
    for k in range(len(table)):
        at = ENTRY.size * k + ENTRY_START
        start, size = struct.unpack_from('<II', index, at)
        if size:
            struct.pack_into('<I', index, at, base + start)
    with open(os.path.join(out, 'furniture.pak'), 'wb') as f:
        f.write(head + index + blobs)
    return counts, len(head) + len(index) + len(blobs)


def main():
    ap = argparse.ArgumentParser(
        description=__doc__.split('\n', maxsplit=1)[0])
    ap.add_argument('game')
    ap.add_argument('--out', required=True)
    ap.add_argument('--image', default=xifiles.IMAGE)
    args = ap.parse_args()
    os.makedirs(args.out, exist_ok=True)
    with open(args.image, 'rb') as f:
        image = f.read()
    counts, size = write(xifiles.Files(args.game), image, args.out)
    models, skinned, none = counts['models'], counts['skinned'], counts['none']
    print(f'furniture.pak: {models} models, {skinned} skinned (not '
          f'written), {none} with none; '
          f'{size / 1e6:.1f} MB')


if __name__ == '__main__':
    main()
