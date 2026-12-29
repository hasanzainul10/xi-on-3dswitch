"""Each zone's flocks (gulls and the like), for the 3DS client.

  py -3.12 tools/effects3ds.py <game folder> --out <folder> [--zones N...]

A zone file keeps its ambient effects in folders inside one named
"effe". A flock's folder holds its mesh (a chunk of type 0x25), the
mesh's texture (type 0x20) and the routes it flies (type 0x3E).

A route: how many points (32 bits), 12 bytes not used, then each point:
x, y, z and a 1 (floats), in the zone's coordinates.

A mesh: a 16-bit count of meshes, of frames, of vertices and of corners,
then where its corners' vertex numbers start, its triangles, where its
corners' colours start and where their texture coordinates start (16
bits each); then its texture's 16-character name; then each frame's
vertices (3 floats each) from +0x20. A corner's colour is 4 bytes
(red, green, blue, alpha), its texture coordinates 2 floats; the
vertex numbers are 16 bits each, after a 16-bit word.

  <out>/zones/<zone>.fx   "XF3X0001", the flocks (32 bits), then each:
    its texture (format, width, height, levels, bytes: 32 bits each,
    then the bytes, as tools/zone3ds.py's), its mesh as a zone pack's
    batch (vertices and indices: 32 bits each, origin x, y, z, scale,
    texture scale u, v and offset u, v: floats, then the vertices and
    the 16-bit indices), then its routes (32 bits) and each route's
    points (32 bits) and points (x, y, z floats)

Rings on water: file 0 holds the effects every zone shares, among them
the ring sprite, "asi1": a 1x1 square (chunk type 0x1F) and its texture
(0x20, named "asi0    asi1    "). A zone's "fefs" folder holds the
footstep generators (0x05). The second character of a name is the kind of
ground (collision3ds.py): 8 and 9 are water. i800 lays the square flat,
grows it 0.008 a tick from nothing, spins it slowly, keeps it 72 ticks and
fades it by a curve (0x19, ka01): pairs of when (0 to 1 of its life) and
how opaque (0.5 full), as floats.

  <out>/dust.bin   "XD3D0001", the texture (format, width, height, levels,
                   bytes: 32 bits each, then the bytes), then the curve's
                   points (32 bits) and each point's when and how opaque

Made from your own game files. Keep them on your own console.
"""
import argparse
import os
import struct
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import char3ds  # noqa: E402  pylint: disable=wrong-import-position
import xidat  # noqa: E402  pylint: disable=wrong-import-position
import xifiles  # noqa: E402  pylint: disable=wrong-import-position
import zone3ds  # noqa: E402  pylint: disable=wrong-import-position

MESH, TEXTURE, ROUTE, FOLDER, END = 0x25, 0x20, 0x3E, 0x01, 0x00
EFFECTS = 'effe'
ZONES = 300
# areas only an event scene uses; their file is at 100 + the number
SCENE_AREAS = (541,)


def read_mesh(b):
    """A flock mesh's first frame: (texture name, triangles of corners
    (position, u, v, rgba)), or None."""
    if len(b) < 0x20:
        return None
    _, _, verts, corners, at_index, _, at_colour, at_uv = \
        struct.unpack_from('<8H', b, 0)
    if not verts or not corners or corners % 3 or \
            at_index + 2 + 2 * corners > len(b) or \
            at_uv + 8 * corners > len(b) or \
            at_colour + 4 * corners > len(b) or 0x20 + 12 * verts > len(b):
        return None
    name = b[16:32].decode('latin-1')
    pos = [struct.unpack_from('<3f', b, 0x20 + 12 * i) for i in range(verts)]
    index = struct.unpack_from(f'<{corners}H', b, at_index + 2)
    if max(index) >= verts:
        return None
    out = []
    for c in range(corners):
        u, v = struct.unpack_from('<2f', b, at_uv + 8 * c)
        rgba = tuple(b[at_colour + 4 * c:at_colour + 4 * c + 4])
        out.append((pos[index[c]], u, v, rgba))
    return name, [tuple(out[k:k + 3]) for k in range(0, corners, 3)]


def read_route(b):
    count = struct.unpack_from('<I', b, 0)[0] if len(b) >= 4 else 0
    return [struct.unpack_from('<3f', b, 16 + 16 * k)
            for k in range(count) if 16 + 16 * k + 12 <= len(b)]


def flocks(data):
    """Each effect folder's (mesh, texture name, routes) that has all."""
    textures = char3ds.find_textures([data])
    path, found, cur = [], [], {}
    for at, name, kind, size in xidat.chunks(data):
        body = data[at + 16:at + size]
        if kind == FOLDER:
            path.append(name)
            cur = {'mesh': None, 'routes': []} \
                if len(path) >= 2 and path[-2] == EFFECTS else {}
            if cur:
                found.append(cur)
        elif kind == END:
            if path:
                path.pop()
            cur = {}
        elif cur and kind == MESH and cur['mesh'] is None:
            cur['mesh'] = read_mesh(body)
        elif cur and kind == ROUTE:
            route = read_route(body)
            if len(route) >= 2:
                cur['routes'].append(route)
    out = []
    for f in found:
        if f['mesh'] and f['routes'] and f['mesh'][0] in textures:
            out.append((f['mesh'][1], textures[f['mesh'][0]], f['routes']))
    return out


def write(path, found):
    body = bytearray(b'XF3X0001' + struct.pack('<I', len(found)))
    for tris, texture, routes in found:
        fmt, w, h, levels, texels = zone3ds.convert_texture(*texture)
        body += struct.pack('<5I', fmt, w, h, levels, len(texels)) + texels
        batch = zone3ds.Batch()
        for t in tris:
            batch.add(t)
        vb, ib, org, scale, uvs, uvo = batch.pack()
        body += struct.pack('<2I8f', len(batch.verts), len(ib) // 2, *org,
                            scale, *uvs, *uvo)
        body += vb + ib + bytes(-len(ib) % 4)
        body += struct.pack('<I', len(routes))
        for r in routes:
            body += struct.pack('<I', len(r))
            for p in r:
                body += struct.pack('<3f', *p)
    with open(path, 'wb') as f:
        f.write(body)


COMMON = 0
DUST = 'asi0    asi1    '
DUST_CURVE_ZONE, DUST_CURVE = 249, 'ka01'


def write_dust(files, out):
    """The water ring's texture and fade, from file 0 and Mhaura."""
    with open(files.path(COMMON), 'rb') as f:
        textures = char3ds.find_textures([f.read()])
    if DUST not in textures:
        return False
    curve = []
    with open(zone_file(files, DUST_CURVE_ZONE), 'rb') as f:
        data = f.read()
    for at, name, kind, size in xidat.chunks(data):
        if kind == 0x19 and name == DUST_CURVE:
            body = data[at + 16:at + size]
            v = struct.unpack_from(f'<{len(body) // 4}f', body, 0)
            curve = [(v[k], v[k + 1]) for k in range(0, len(v) - 1, 2)]
            break
    fmt, w, h, levels, texels = zone3ds.convert_texture(*textures[DUST])
    body = b'XD3D0001' + struct.pack('<5I', fmt, w, h, levels, len(texels))
    body += texels + struct.pack('<I', len(curve))
    for when, alpha in curve:
        body += struct.pack('<2f', when, alpha)
    with open(os.path.join(out, 'dust.bin'), 'wb') as f:
        f.write(body)
    return True


def zone_file(files, zone):
    """The zone's DAT: 83800 + zone - 256 from zone 256 on, else 100 + zone.

    Some installs keep the later zones, and the scene-only areas (541),
    at 100 + zone.
    """
    if zone >= 256:
        path = files.path(83800 + zone - 256)
        if path and os.path.exists(path):
            return path
    return files.path(100 + zone)


def main():
    ap = argparse.ArgumentParser(
        description=__doc__.split('\n', maxsplit=1)[0])
    ap.add_argument('game')
    ap.add_argument('--out', required=True)
    ap.add_argument('--zones', nargs='*', type=int, default=[])
    args = ap.parse_args()
    files = xifiles.Files(args.game)
    if write_dust(files, args.out):
        print('water rings written')
    out = os.path.join(args.out, 'zones')
    os.makedirs(out, exist_ok=True)
    made = 0
    for zone in args.zones or [*range(ZONES), *SCENE_AREAS]:
        path = zone_file(files, zone)
        if not path or not os.path.exists(path):
            continue
        with open(path, 'rb') as f:
            found = flocks(f.read())
        if not found:
            continue
        write(os.path.join(out, f'{zone}.fx'), found)
        made += 1
        print(f'zone {zone}: {len(found)} flocks, '
              f'{sum(len(r) for _, _, r in found)} routes')
    print(f'{made} zones with flocks')


if __name__ == '__main__':
    main()
