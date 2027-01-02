"""Each zone's own sky (stars, clouds, sun, moon) for the 3DS client.

  py -3.12 tools/skydome3ds.py <game folder> --out <folder> [--zones N...]

A zone file draws its sky with particle generators, as it does its rain
(tools/weather3ds.py, whose words are used here). They are in each
weather's folder in "weat", in folders of their own ("star", "moon",
"suny" ...), make one particle each and last as long as the weather (a
life of 0). What sets them apart, in FFXiMain:

  - The low 4 bits of a generator's first byte say what it hangs on
    (0x1003be10): 14 the sun (0x1003c590), 15 the moon (0x1003c555).
    Those are drawn along the camera's own axes, so always square to it.
    The others kept here follow the camera in the world's axes.
  - With 1 in the first byte of command 0x01 a quad faces the camera.
    With 3 in the 3 bits from 0x40, a mesh's x axis points at the camera
    (0x10045190): the sun's glow and the moon's halo are bowls, and this
    puts us inside them.
  - 0x30 is the order it is drawn in, the highest first: stars, clouds,
    then the sun and the moon.
  - 0x45, each tick, shows the moon's phase, a frame of its quad.
  - 0x4E, each tick, sets its colour by the weekday (8 colours, 0x80
    whole), and 0x4F multiplies it by the moon's phase's (12). Each
    blends from the day before's in a day's first hour (0x1004ddb6,
    0x1004dbeb).
  - 0x4B marks a piece of the lens flare (0x1004e93a): 2 floats and a
    colour.

The sun and the moon go round the camera once a day, across from each
other (0x1003c590). A generator with any other command is left out, as
what it does is not read yet: comets and auroras among them.

  <out>/zones/<zone>.dome   "XD3S0001", how many textures, curves, mesh
    pieces and generators (16 bits each), then the textures, curves and
    pieces as a .wx has them (a quad is a piece too), a texture's format
    also 2, RGBA8; then each generator (GEN_FORMAT): its weather's
    folder (4 characters), its first piece and how many (16 bits each);
    what it hangs on (0 the camera, 1 the sun, 2 the moon), how it
    turns (0 along those axes, 1 facing the camera, 2 its x axis at the
    camera), its blend (0 added, 1 blended, 2 darkening),
    whether its frame is the moon's phase, whether it has colours by the
    weekday and by the phase, whether it is a flare's piece and 0 (a byte
    each); its curves (255 for none: 0, its alpha, red, green and blue by
    the time of day) and 3 of 0; its order, where it is, its turn, its
    turn a tick, its size and how far its texture moves a tick (floats);
    its colour; its frames and its grid's columns (16 bits each) and a
    cell's width and height (floats); the weekdays' and the phases'
    colours; its flare's floats and colour

Made from your own game files. Keep them on your own console.
"""
import argparse
import math
import multiprocessing
import os
import struct
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import sky3ds  # noqa: E402  pylint: disable=wrong-import-position
import ui3ds  # noqa: E402  pylint: disable=wrong-import-position
import weather3ds as wx  # noqa: E402  pylint: disable=wrong-import-position
import xidat  # noqa: E402  pylint: disable=wrong-import-position
import xifiles  # noqa: E402  pylint: disable=wrong-import-position
import zone3ds  # noqa: E402  pylint: disable=wrong-import-position

MAGIC = b'XD3S0001'
# the client's weathers (zone_main.c's g_weather_folder)
WEATHERS = ('fine', 'suny', 'clod', 'mist', 'dryw', 'heat', 'rain', 'squl',
            'dust', 'sand', 'wind', 'stom', 'snow', 'bliz', 'thdr', 'bolt',
            'aura', 'ligt', 'fogd', 'dark')
HANGS_ON = {0: 0, 14: 1, 15: 2}
FACES_CAMERA = 1
AIMS_MASK, AIMS_AT_CAMERA = 0x1C0, 0xC0
AXES, FACES, AIMS = 0, 1, 2
# the chunk of a mesh whose triangles share no corners
PARTICLE_MESH = 0x1F
# what a generator's shape is, in command 0x01, and whether it is a quad:
# a mesh, a quad and a piece of the lens flare
SHAPE_KIND = 0x1D
SHAPES = {0x0B: False, 0x0E: True, 0x39: True}
# texture coordinates above this are in texels
MOST_REPEATS = 4.0
WEEKDAYS, PHASES = 8, 12
MADE = {0x01, 0x09, 0x0B, 0x0F, 0x16, 0x1D, 0x1E, 0x30, 0x4B, 0x50, 0x60,
        0x61, 0x62, 0x63}
TICK = {0x00, 0x05, 0x0D, 0x0E, 0x27, 0x28, 0x3C, 0x3D, 0x3E, 0x3F, 0x45,
        0x4E, 0x4F, 0x50}
# the largest side a texture keeps, and the largest kept at 32 bits
SIDE, FINE_SIDE = 256, 128
RGBA8 = 2
GEN_FORMAT = '<4s2H8B5B3x15f4s2H2f32s48s2f4s'


def generator(b):
    """A sky generator's settings as a dict, or None when it is not one
    or holds a command not read here."""
    hangs = HANGS_ON.get(b[0] & 0xF)
    offs = [o for o in struct.unpack_from('<7I', b, 0x70)
            if 0x80 <= o < len(b)] if len(b) >= 0x90 else []
    if hangs is None or not offs:
        return None
    g = {'hangs': hangs, 'life': None, 'faces': 0, 'order': 0.0,
         'at': (0.0,) * 3, 'turn': (0.0,) * 3, 'rate': (0.0,) * 3,
         'size': (1.0,) * 3, 'scroll': [0.0, 0.0], 'blend': 0,
         'colour': b'\x80\x80\x80\x80', 'weekday': b'', 'phase': b'',
         'phased': 0, 'flare': None, 'uses': set(), 'frame': wx.IN_ZONE}
    begun = ticking = False
    for op, arg in wx.commands(b, min(offs), len(b)):
        begun = begun or op == 0x01
        if not begun:
            continue
        if op in (0x00, 0x0E):
            ticking = True
        elif op not in (TICK if ticking else MADE):
            return None
        elif ticking:
            if op == 0x45:
                g['phased'] = 1
            elif op == 0x4E:
                g['weekday'] = bytes(arg[4:4 + 4 * WEEKDAYS])
            elif op == 0x4F:
                g['phase'] = bytes(arg[4:4 + 4 * PHASES])
            else:
                wx.tick_op(g, op, arg)
        elif op == 0x01 and g['life'] is None and len(arg) >= 0x22:
            wx.made_op(g, op, arg)
            aims = struct.unpack_from('<I', arg)[0] & AIMS_MASK
            g['faces'] = (FACES if arg[0] & FACES_CAMERA else
                          AIMS if aims == AIMS_AT_CAMERA else AXES)
            if arg[SHAPE_KIND] not in SHAPES:
                return None
            g['flat'] = SHAPES[arg[SHAPE_KIND]]
        elif op == 0x30 and wx.floats(arg, 1):
            g['order'] = wx.floats(arg, 1)[0]
        elif op == 0x4B and len(arg) >= 12:
            g['flare'] = (*wx.floats(arg, 2), bytes(arg[8:12]))
        elif op != 0x01 and not wx.made_op(g, op, arg):
            return None
    for name, op in (('fades', 0x3F), ('red', 0x3C), ('green', 0x3D),
                     ('blue', 0x3E)):
        if op not in g['uses']:
            g.pop(name, None)
    if 0x05 not in g['uses']:
        g['rate'] = (0.0,) * 3
    if g['life'] != 0 or (not hangs and g['frame'] != wx.WORLD_AXES):
        return None
    return g


def quad_shape(b):
    """A quad's first frame as a mesh's pieces, and its frames' grid."""
    got = wx.quad(b)
    if not got:
        return None
    start = wx.quad_frames(b)[0]
    verts = []
    for k in range(6):
        x, y, z, colour, u, v = struct.unpack_from('<3f4s2f', b,
                                                   start + 24 * k)
        verts.append((x, y, z, 0.0, 0.0, 0.0, *colour, u, v))
    # zone 43's moon has no texture coordinates
    if not all(math.isfinite(f) for v in verts for f in v):
        return None
    return [(got[0], verts, [(0, 1, 2), (3, 4, 5)])], got[2]


def in_shares(pieces, grid, rows):
    """A quad and its grid with texture coordinates as shares of its
    picture. A moon's are in texels."""
    name, verts, tris = pieces[0]
    if max(v[10] for v in verts) <= MOST_REPEATS:
        return pieces, grid
    w, h = len(rows[0]), len(rows)
    verts = [(*v[:10], v[10] / w, v[11] / h) for v in verts]
    return [(name, verts, tris)], (*grid[:2], grid[2] / w, grid[3] / h)


def particle_mesh(b):
    """A particle mesh (chunk 0x1F) as a mesh's pieces: its triangles'
    corners, one after the other, in one texture."""
    tris = struct.unpack_from('<H', b, 6)[0]
    if not tris or len(b) < 0x1E + 3 * 36 * tris:
        return []
    verts = [struct.unpack_from('<6f4B2f', b, 0x1E + 36 * k)
             for k in range(3 * tris)]
    return [(b[0x16:0x1E].decode('latin-1').strip().lower(), verts,
             [(k, k + 1, k + 2) for k in range(0, 3 * tris, 3)])]


def shape(kind, b, keys):
    if kind == wx.QUAD:
        return quad_shape(b)
    pieces = (particle_mesh(b) if kind == PARTICLE_MESH else
              wx.mesh_pieces(b, keys))
    return (pieces, (1, 1, 0.0, 0.0)) if pieces else None


def nearest(found, path, name):
    """What a folder, or the nearest one around it, calls by this name;
    path () is file 0's."""
    for n in range(len(path), -1, -1):
        if (path[:n], name) in found:
            return found[(path[:n], name)]
    return None


def chunks(data, keys, top):
    """What the folder named top holds: shapes by (folders, (name, whether
    a quad)), curves by (folders, name), texture rows by name and
    generators with their folders."""
    path, shapes, curves, images, gens = [], {}, {}, {}, []
    for at, name, kind, size in xidat.chunks(data):
        if kind == wx.FOLDER:
            path.append(name.strip('\0'))
        elif kind == wx.END:
            if path:
                path.pop()
        if top not in path:
            continue
        where = tuple(path[path.index(top) + 1:])
        b = data[at + 16:at + size]
        if kind in (wx.QUAD, wx.MESH, PARTICLE_MESH):
            got = shape(kind, b, keys)
            if got:
                named = (name, kind == wx.QUAD)
                shapes.setdefault((where, named), got)
        elif kind == wx.CURVE_CHUNK:
            curves.setdefault((where, name), wx.curve(b))
        elif kind == wx.IMAGE:
            got = ui3ds.image_pixels(data, at)
            if got and got[1]:
                images.setdefault(got[0], got[1])
        elif kind == wx.GENERATOR and where and where[0] in WEATHERS:
            g = generator(b)
            if g:
                g['where'] = where
                gens.append(g)
    return shapes, curves, images, gens


def dome(data, common, keys):
    """The zone file's sky: its generators, each with its pieces, grid and
    curves, and the images they use. common: file 0's shapes, curves and
    images (chunks())."""
    shapes, curves, images, gens = chunks(data, keys, wx.WEATHER)
    out, used = [], {}
    for g in gens:
        named = (g['quad'], g['flat'])
        got = (nearest(shapes, g['where'], named) or
               common[0].get(((), named)))
        bound = {c: nearest(curves, g['where'], g[c]) or
                 common[1].get(((), g[c]))
                 for c in wx.CURVES if g.get(c)}
        if not got or None in bound.values():
            continue
        names = {p[0] for p in got[0] if p[0]}
        rows = {n: images.get(n) or common[2].get(n) for n in names}
        if None in rows.values():
            continue
        used.update(rows)
        g['pieces'], g['grid'] = got
        if g['flat'] and got[0][0][0]:
            g['pieces'], g['grid'] = in_shares(*got, rows[got[0][0][0]])
        g['curves'] = bound
        out.append(g)
    return out, used


def rgba8(rows):
    """Rows as PICA200 RGBA8 texels, tiled as zone3ds.tile() does."""
    h, w = len(rows), len(rows[0])
    out = bytearray(w * h * 4)
    for y, row in enumerate(rows):
        yb = h - 1 - y
        for x, p in enumerate(row):
            at = (((yb // 8) * (w // 8) + x // 8) * 64 +
                  zone3ds.morton(x, yb))
            out[4 * at:4 * at + 4] = bytes(p[::-1])
    return bytes(out)


def texture(rows):
    """A texture's head and texels. Glows fade too smoothly for 16 bits,
    so the smaller ones keep all 32."""
    while len(rows) > SIDE or len(rows[0]) > SIDE:
        rows = zone3ds.halve(rows)
    if 8 <= len(rows) <= FINE_SIDE and 8 <= len(rows[0]) <= FINE_SIDE:
        got = RGBA8, len(rows[0]), len(rows), rgba8(rows)
    else:
        got = ui3ds.texture(rows)
    return struct.pack('<4I', *got[:3], len(got[3])) + got[3]


def write(path, gens, images):
    names = sorted(images)
    curves, pieces, records = [], [], b''
    for g in gens:
        ids = []
        for c in wx.CURVES:
            keys = g['curves'].get(c)
            if keys is not None and keys not in curves:
                curves.append(keys)
            ids.append(wx.NONE if keys is None else curves.index(keys))
        packed = [wx.pack_piece(names.index(p[0]) if p[0]
                                else wx.UNTEXTURED, p[1], p[2])
                  for p in g['pieces']]
        first = next((i for i in range(len(pieces) - len(packed) + 1)
                      if pieces[i:i + len(packed)] == packed), len(pieces))
        if first == len(pieces):
            pieces += packed
        flare = g['flare'] or (0.0, 0.0, bytes(4))
        records += struct.pack(
            GEN_FORMAT, g['where'][0].encode('latin-1'), first, len(packed),
            g['hangs'], g['faces'], g['blend'], g['phased'],
            int(bool(g['weekday'])), int(bool(g['phase'])),
            int(g['flare'] is not None), 0, *ids, g['order'], *g['at'],
            *g['turn'], *g['rate'], *g['size'], *g['scroll'], g['colour'],
            *g['grid'], g['weekday'], g['phase'], *flare)
    data = MAGIC + struct.pack('<4H', len(names), len(curves), len(pieces),
                               len(gens))
    data += b''.join(texture(images[n]) for n in names)
    data += b''.join(wx.pack_curve(k) for k in curves)
    data += b''.join(pieces) + records
    with open(path, 'wb') as f:
        f.write(data)
    return len(data)


STATE = {}


def begin(game, image):
    """A worker's start: what every zone needs."""
    STATE['files'] = xifiles.Files(game)
    with open(image, 'rb') as f:
        STATE['keys'] = wx.key_tables(f.read())
    with open(STATE['files'].path(wx.COMMON), 'rb') as f:
        shapes, curves, images, _ = chunks(f.read(), STATE['keys'],
                                           wx.SHARED)
    STATE['common'] = (
        {((), k[1]): v for k, v in shapes.items()},
        {((), k[1]): v for k, v in curves.items()}, images)


def convert(job):
    """Makes one zone's file: what it holds in a line, or None."""
    zone, target = job
    path = sky3ds.zone_file(STATE['files'], zone)
    if not path or not os.path.exists(path):
        return None
    with open(path, 'rb') as f:
        gens, images = dome(f.read(), STATE['common'], STATE['keys'])
    if not gens:
        if os.path.exists(target):
            os.remove(target)
        return None
    size = write(target, gens, images)
    weathers = sorted({g['where'][0] for g in gens}, key=WEATHERS.index)
    return (f'zone {zone}: {len(gens)} pieces of sky, {len(images)} '
            f'textures, {size // 1024} KB, ' + ' '.join(weathers))


def main():
    ap = argparse.ArgumentParser(
        description=__doc__.split('\n', maxsplit=1)[0])
    ap.add_argument('game')
    ap.add_argument('--out', required=True)
    ap.add_argument('--zones', nargs='*', type=int, default=[])
    ap.add_argument('--image', default=xifiles.IMAGE)
    ap.add_argument('--jobs', type=int,
                    default=max(1, (os.cpu_count() or 2) // 2))
    args = ap.parse_args()
    out = os.path.join(args.out, 'zones')
    os.makedirs(out, exist_ok=True)
    jobs = [(z, os.path.join(out, f'{z}.dome'))
            for z in args.zones or [*range(wx.ZONES), *wx.SCENE_AREAS]]
    made = 0
    with multiprocessing.Pool(min(args.jobs, len(jobs)), begin,
                              (args.game, args.image)) as pool:
        for line in pool.imap(convert, jobs):
            if line:
                made += 1
                print(line)
    print(f'{made} zones in {out}')


if __name__ == '__main__':
    main()
