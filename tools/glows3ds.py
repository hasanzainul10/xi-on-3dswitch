"""Each zone's lamps, torches and fires (their glows and flames), for the
3DS client.

  py -3.12 tools/glows3ds.py <game folder> --out <folder> [--zones N...]

They are particle generators, as the weather's and the water's are
(tools/weather3ds.py, whose words are used here), in the folders of the
zone's effects (inside "effe") named in GLOWS. Only a generator that
starts by itself (0x1000 at +0x68) is read: the others wait for an event
or for a parent.

Lamps use more commands than the weather does. As a particle is made:

  0x01  its first word also says how it is turned (FFXiMain 0x10045d40):
        with bit 0 it faces the camera; else with bit 14 it stands
        upright, its x along the camera's; else it is fixed in the zone.
        Bits 6-8, 13, 16 and 17 are other ways, not read. Bit 9 is the
        order of its turn: about x, y, then z, or without it z, y, x
        (0x10044e2e). The byte at +0x1D is what it draws: a sprite or
        mesh (0x0B) or a sheet of frames (0x0E); 0x47 is a light on the
        walls, not drawn here
  0x08  its velocity has the way it starts from its middle, times the
        float
  0x0C  how fast it turns, up to these angles more or less at random
  0x10  its size, up to these 3 floats more at random; 0x11 the same
        share of one float on all three
  0x13  how much it grows, up to these 3 floats more or less at random
  0x30  how much nearer than it is it counts as, so that a glow is not
        hidden in its own lamp (0x100460a0): unless bit 22 or 27 of 0x01
        is set, its depth is times 0.1 / (0.1 - 0.03 f (1 - z / 32)^2)
        within 32 units
  0x3B  its turn has these angles more for each particle its generator
        made before it

and each tick:

  0x06  its turning gains these angles, 0x09 its growth these 3 floats
  0x48  it fades by its distance: nothing up to the first float, whole
        from the second to the third, nothing from the fourth
  0x53  it is hidden while its middle is: left to the depth test
  0x59  its turn about z is its depth times the first float, plus the
        second
  0x5A  its size is 3 floats, plus the fifth times how much deeper it is
        than the fourth

A generator with any other command is left out.

A sprite (chunk type 0x1F): how many textures it has (a byte at +4) and
how many triangles (16 bits at +6), from +0x0E its textures' names (16
characters each), then three vertices for each triangle, as a mesh's.

A shape, texture or curve is the folder's own, or in "effe" itself, or
file 0's, or another folder's when only one has that name.

Most lamps of a zone are the same but for where they stand, so a look is
kept once and each lamp is a spot with its look.

  <out>/zones/<zone>.glow   "XG3L0001", how many textures, curves, mesh
    pieces, looks and spots, and 3 of 0 (16 bits each); the textures,
    curves and mesh pieces as in a .wx; each look (LOOK_FORMAT): a
    .wx's generator, then how it is turned (0 fixed, 1 upright, 2 to the
    camera), its turn's order and 2 of 0 (a byte each); its size's
    random part (3 floats) and the one shared by all three; its growth's
    and its turning's random parts; its turn for each made; how fast its
    growth and its turning gain (3 floats each); its velocity outward;
    how much nearer it counts as; its near fade's distances; its turn by
    depth (2 floats) and its size by depth (5 floats); then each spot:
    where it is (3 floats), its look and 0 (16 bits each)

Made from your own game files. Keep them on your own console.
"""
import argparse
import math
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

MAGIC = b'XG3L0001'
# lamps, torches, candles and fires, by their folders' starts
GLOWS = ('ligh', 'ligt', 'ramp', 'lamp', 'lmp', 'rmp', 'fire', 'fir', 'h_li',
         'myli', 'hi0', 'cand', 'tou')
SPRITE = 0x1F
SELF_START = 0x1000
SPRITES, SHEET = 0x0B, 0x0E
FIXED, UPRIGHT, FACING = 0, 1, 2
# 0x01's first word: what is read, and what leaves a generator out
FACES, STANDS, ORDER = 1, 1 << 14, 1 << 9
UNREAD = 0x1C0 | 1 << 13 | 1 << 16 | 1 << 17 | 1 << 2 | 1 << 26 | 1 << 25
NO_PULL = 1 << 22 | 1 << 27
# the commands with floats alone: their name here and how many
MADE = {0x08: ('out', 1), 0x0C: ('rate_more', 3), 0x10: ('size_more', 3),
        0x11: ('size_all', 1), 0x13: ('grow_more', 3), 0x30: ('pull', 1),
        0x3B: ('each', 3)}
TICK = {0x06: ('rate_gain', 3), 0x09: ('grow_gain', 3), 0x48: ('near', 4),
        0x59: ('roll', 2), 0x5A: ('deep', 5)}
HIDDEN = 0x53
EXTRA = (('size_more', 3), ('size_all', 1), ('grow_more', 3),
         ('rate_more', 3), ('each', 3), ('grow_gain', 3), ('rate_gain', 3),
         ('out', 1), ('pull', 1), ('near', 2), ('roll', 2), ('deep', 5))
LOOK_FORMAT = wx.GEN_FORMAT + '4B30f'


def split(b):
    """A generator's commands: (as made, each tick)."""
    offs = [o for o in struct.unpack_from('<7I', b, 0x70)
            if 0x80 <= o < len(b)]
    made, tick, now = [], [], None
    for op, arg in wx.commands(b, min(offs, default=len(b)), len(b)):
        if op == 0x01 and now is None:
            now = made
        if now is None:
            continue
        if op in (0x00, 0x0E):
            now = tick
        else:
            now.append((op, arg))
    return made, tick


def look(b):
    """A generator's settings as weather3ds.generator() has them and the
    lamps' own (EXTRA), or None when it is not read."""
    if len(b) < 0x90 or not struct.unpack_from('<I', b, 0x68)[0] & SELF_START:
        return None
    made, tick = split(b)
    if not made or len(made[0][1]) < 0x22:
        return None
    flags, draws = struct.unpack_from('<I', made[0][1])[0], made[0][1][0x1D]
    if flags & UNREAD or draws not in (SPRITES, SHEET):
        return None
    more, plain = {}, bytearray(b)
    for ops, table in ((made, MADE), (tick, TICK)):
        for op, arg in ops:
            if op in table:
                name, n = table[op]
                more[name] = wx.floats(arg, n) or (0.0,) * n
    # the rest is read as the weather's: the lamps' own taken out
    blank(plain)
    g = wx.generator(bytes(plain), True)
    if not g:
        return None
    if 0x05 not in g['uses']:
        more.pop('rate_more', None)
        more.pop('rate_gain', None)
    if 0x08 not in g['uses']:
        more.pop('grow_more', None)
        more.pop('grow_gain', None)
    if flags & NO_PULL:
        more.pop('pull', None)
    if 'near' in more:
        a, whole, g_from, gone = more['near']
        g['fade'] = (g_from, gone)
        more['near'] = (a, whole)
    g['sheet'] = draws == SHEET
    g['face'] = (FACING if flags & FACES else UPRIGHT if flags & STANDS
                 else FIXED)
    g['order'] = int(bool(flags & ORDER))
    g['more'] = more
    return g


def blank(b):
    """Makes the lamps' own commands 0x0D's bookkeeping, in place."""
    at = min((o for o in struct.unpack_from('<7I', b, 0x70)
              if 0x80 <= o < len(b)), default=len(b))
    begun = ticking = False
    while at + 4 <= len(b):
        word = struct.unpack_from('<I', b, at)[0]
        op, units = word & 0xff, (word >> 8) & 0x1f
        begun = begun or op == 0x01
        if not units:
            ticking = ticking or begun
            at += 4
            continue
        if begun and op in (0x00, 0x0E):
            ticking = True
        elif begun and (op in TICK or op == HIDDEN if ticking
                        else op in MADE and op != 0x30):
            b[at] = 0x0D
        at += 4 * units


def as_quad(verts):
    """A sprite of two plain triangles as quad() gives a frame, or None
    when it is not a rectangle with its texture straight on it."""
    xs, ys = sorted({v[0] for v in verts}), sorted({v[1] for v in verts})
    if len(xs) != 2 or len(ys) != 2 or any(v[2] for v in verts) or any(
            v[6:10] != (128,) * 4 for v in verts):
        return None
    at = {(v[0], v[1]): v[10:12] for v in verts}
    if len(at) != 4:
        return None
    lo, hi = at[xs[0], ys[0]], at[xs[1], ys[1]]
    if at[xs[1], ys[0]] != (hi[0], lo[1]) or (
            at[xs[0], ys[1]] != (lo[0], hi[1])):
        return None
    return xs[0], ys[0], *lo, xs[1], ys[1], *hi


def sprite(b):
    """A sprite's shape: a quad as quad() gives it, or one piece as
    mesh() does; None when it is not one."""
    if len(b) < 0x1E or b[4] > 1:
        return None
    n, at = struct.unpack_from('<H', b, 6)[0], 0x0E + 16 * b[4]
    if not n or len(b) < at + 108 * n:
        return None
    name = b[0x16:0x1E].decode('latin-1').strip().lower() if b[4] else ''
    verts = [struct.unpack_from('<6f4B2f', b, at + 36 * k)
             for k in range(3 * n)]
    if not all(map(math.isfinite, (x for v in verts for x in v))):
        return None
    flat = as_quad(verts) if n == 2 and name else None
    if flat:
        return name, flat, (1, 1, 0.0, 0.0)
    return [(name, verts, [(3 * k, 3 * k + 1, 3 * k + 2)
                           for k in range(n)])]


def mesh(b, keys):
    """A mesh's shape as weather3ds.mesh() gives it, a blank texture's
    name as none."""
    got = wx.mesh(b, keys)
    if isinstance(got, list):
        got = [(p[0].strip('\0 '), *p[1:]) for p in got]
    return got


class Shapes:
    """The shapes, textures and curves of a file's effects, by folder."""

    def __init__(self, data, keys):
        self.sheets, self.sprites = {}, {}
        self.images, self.curves, self.found = {}, {}, []
        path = []
        for at, name, kind, size in xidat.chunks(data):
            if kind == wx.FOLDER:
                path.append(name.strip('\0'))
                continue
            if kind == wx.END:
                if path:
                    path.pop()
                continue
            if wx.EFFECTS not in path:
                continue
            inside = path[path.index(wx.EFFECTS) + 1:]
            folder = inside[0] if inside else ''
            b = data[at + 16:at + size]
            if kind == wx.QUAD:
                self.sheets.setdefault((folder, name), wx.quad(b))
            elif kind == SPRITE:
                self.sprites.setdefault((folder, name), sprite(b))
            elif kind == wx.MESH and (not folder or
                                      folder.startswith(GLOWS)):
                self.sprites.setdefault((folder, name), mesh(b, keys))
            elif kind == wx.CURVE_CHUNK:
                self.curves[(folder, name)] = wx.curve(b)
            elif kind == wx.IMAGE:
                got = ui3ds.image_pixels(data, at)
                if got and got[1]:
                    self.images.setdefault(got[0], got[1])
            elif kind == wx.GENERATOR and folder.startswith(GLOWS):
                self.found.append((folder, b))

    def shape(self, folder, name, sheet):
        """The shape a generator of the folder draws, or None."""
        kinds = ((self.sheets, self.sprites) if sheet else
                 (self.sprites, self.sheets))
        return next(filter(None, (own(k, folder, name) for k in kinds)),
                    None)


def own(table, folder, name):
    """The folder's own of that name, or "effe"'s own, or the only one."""
    got = table.get((folder, name)) or table.get(('', name))
    if got:
        return got
    rest = [v for k, v in table.items() if k[1] == name and v]
    return rest[0] if len(rest) == 1 else None


def glows(data, common, keys):
    """The zone file's lamps read here: (looks, spots, {texture: rows},
    curves, how many there are)."""
    zone = Shapes(data, keys)
    looks, spots, used, bound, known = [], [], {}, {}, {}
    for folder, b in zone.found:
        g = look(b)
        if not g:
            continue
        shape = (zone.shape(folder, g['quad'], g['sheet']) or
                 common.shape('', g['quad'], g['sheet']))
        if not shape:
            continue
        names = ([shape[0]] if isinstance(shape, tuple) else
                 [p[0] for p in shape if p[0]])
        rows = {n: zone.images.get(n) or common.images.get(n) for n in names}
        keys_of = {c: own(zone.curves, folder, g[c]) for c in wx.CURVES
                   if g.get(c)}
        if not all(rows.values()) or None in keys_of.values():
            continue
        used.update(rows)
        g['shape'], g['curves'] = shape, {}
        for c, k in keys_of.items():
            k = tuple(k)
            g['curves'][c] = bound.setdefault(k, len(bound))
        key = (id(shape), repr(sorted(
            (k, sorted(v) if isinstance(v, set) else v)
            for k, v in g.items() if k not in ('at', 'shape', 'quad') and
            k not in wx.CURVES)))
        if key not in known:
            known[key] = len(looks)
            looks.append(g)
        spots.append((g['at'], known[key]))
    return looks, spots, used, list(bound), len(zone.found)


def write(path, looks, spots, images, curves, side):
    """The zone's .glow; side: its textures' widest and tallest."""
    names = sorted(images)
    body, pieces, placed, records = b'', [], {}, b''
    for name in names:
        rows = images[name]
        while len(rows) > side or len(rows[0]) > side:
            rows = zone3ds.resize(rows, max(1, len(rows[0]) // 2),
                                  max(1, len(rows) // 2))
        fmt, w, h, texels = ui3ds.texture(rows)
        body += struct.pack('<4I', fmt, w, h, len(texels)) + texels
    for keys in curves:
        body += wx.pack_curve(keys)
    for g in looks:
        shape = g['shape']
        if isinstance(shape, tuple):
            tex, first, count = names.index(shape[0]), wx.NONE, 0
            corners, frames = shape[1], shape[2]
        else:
            if id(shape) not in placed:
                placed[id(shape)] = len(pieces)
                pieces += [wx.pack_piece(names.index(p[0]) if p[0]
                                         else wx.UNTEXTURED, p[1], p[2])
                           for p in shape]
            tex, first, count = 0, placed[id(shape)], len(shape)
            corners, frames = (0.0,) * 8, (1, 1, 0.0, 0.0)
        extra = []
        for name, n in EXTRA:
            extra += g['more'].get(name, (0.0,) * n)
        records += struct.pack(
            LOOK_FORMAT, wx.ZONE.encode('latin-1'), tex, first, count,
            wx.IN_ZONE, 0, g['blend'], g['lit'], g['pick'], 0,
            *(g['curves'].get(c, wx.NONE) for c in wx.CURVES), 0, 0,
            g['count'], g['wait'], g['rnd'], g['life'], *corners, 0.0, 0.0,
            0.0, *g['vel'], *g['acc'], *g['ball'], *g['stretch'],
            *g['size'], *g['grow'], g['colour'], *frames, *g['fade'],
            g['damp'], *g['turn'], *g['spin'], *g['rate'], *g['scroll'],
            g['face'], g['order'], 0, 0, *extra)
    if max(len(names), len(curves), len(pieces)) >= wx.NONE:
        raise SystemExit(f'{path}: too many textures, curves or pieces')
    data = MAGIC + struct.pack('<8H', len(names), len(curves), len(pieces),
                               len(looks), len(spots), 0, 0, 0)
    data += body + b''.join(pieces) + records
    for at, k in spots:
        data += struct.pack('<3f2H', *at, k, 0)
    with open(path, 'wb') as f:
        f.write(data)
    return len(data)


def main():
    ap = argparse.ArgumentParser(
        description=__doc__.split('\n', maxsplit=1)[0])
    ap.add_argument('game')
    ap.add_argument('--out', required=True)
    ap.add_argument('--zones', nargs='*', type=int, default=[])
    ap.add_argument('--image', default=xifiles.IMAGE)
    args = ap.parse_args()
    files = xifiles.Files(args.game)
    out = os.path.join(args.out, 'zones')
    os.makedirs(out, exist_ok=True)
    made = 0
    with open(args.image, 'rb') as f:
        keys = wx.key_tables(f.read())
    with open(files.path(wx.COMMON), 'rb') as f:
        common = Shapes(f.read(), keys)
    for zone in args.zones or [*range(wx.ZONES), *wx.SCENE_AREAS]:
        path = sky3ds.zone_file(files, zone)
        if not path or not os.path.exists(path):
            continue
        with open(path, 'rb') as f:
            looks, spots, images, curves, there = glows(f.read(), common,
                                                        keys)
        target = os.path.join(out, f'{zone}.glow')
        if not spots:
            if os.path.exists(target):
                os.remove(target)
            continue
        size = write(target, looks, spots, images, curves, wx.SIDE)
        made += 1
        print(f'zone {zone}: {len(spots)} of {there}, {len(looks)} looks, '
              f'{len(images)} textures, {len(curves)} curves, {size} bytes')
    print(f'{made} zones in {out}')


if __name__ == '__main__':
    main()
