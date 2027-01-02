"""Each zone's weather particles (rain, snow, dust, lightning, auroras...)
and water (rivers, ponds, waterfalls, the sea's waves), for the 3DS
client.

  py -3.12 tools/weather3ds.py <game folder> --out <folder> [--zones N...]

A zone file keeps each weather's look in a folder inside one named
"weat" (tools/sky3ds.py). Besides the sky's colours, a folder holds
particle generators (chunk type 0x05), the quads (0x21) and meshes
(0x2E) they draw, their textures (0x20) and curves (0x19): (time, value)
pairs, time from 0 to 1.

A generator (FFXiMain 0x1004a3a5, the interpreter 0x1004e6e0):

  +0x64  a random wait, +0x66 a wait (16 bits each): after making its
         particles it waits the wait, plus one, plus up to the random
         wait, in ticks (60 a second)
  +0x68  32 bits: with 0x20000000 set it makes one particle holding
         (its low 9 bits) of them, or one when they are 0 (0x56); else
         its low 9 bits and one more, each on its own (0x1004a560)
  +0x70  where the lists of commands start (32 bits each). They are one
         stream: some start inside another's command, so it is read
         whole, from its first command on

A command is a word, its op (bits 0-7) and its length in words (bits
8-12), then its operands. From 0x01 to the first 0x00 or 0x0E they run
as a particle is made (table 0x1005228c); after, every tick (table
0x1004de4c). Those read here, as made:

  0x01  the quad or mesh, its name at +8, where a particle starts from
        (3 floats at +0x10) and how many ticks it lives (16 bits at
        +0x1E, and up to the 16 bits at +0x20 more, at random:
        0x10051279; 0 for as long as its weather lasts: the sky's own
        clouds and walls, left to the sky). With 4 in its
        first byte the generator follows the camera, its start in the
        world's axes; with 4 in its fourth, it starts in the camera's own
        (x right, y down, z ahead); with neither, the start is a place in
        the zone. With 2 in its fourth it is in the sky, as far as its
        start says
  0x02  its velocity a tick, 0x03 its acceleration (3 floats each).
        Without operands, they move it each tick
  0x06  where it starts: at a random distance up to the first float
        plus the second, at two random angles each up to pi
        (0x10051cb4)
  0x07  the same, then stretched by 3 floats and turned by 2 angles
        (0x10051d63); only those not turned are kept
  0x09  its turn (3 angles). A quad faces the camera: turned a quarter
        about x it lies flat, else only its turn in the screen's plane
        is kept
  0x0A  its turn has up to these angles more, at random (0x1005145a)
  0x0B  how fast it turns (3 angles a tick), with 0x05 each tick
  0x0F  its size (3 floats), 0x16 its colour (red, green, blue,
        alpha; 0x80 whole)
  0x12  how much its size grows a tick (3 floats), with 0x08 each tick
        (0x1004d849)
  0x1E  how it is blended (16 bits; 0x1004667e): 0x48 (the default),
        0x49 and 0x68 add its light, 0x03, 0x44 and 0x64 blend it,
        0x46 and 0x47 darken what is behind
  0x1F  where it starts, as 0x07, with a range of angles about y and
        how many steps they take (0x10051e91); only those without are
        kept
  0x2D  its alpha follows a curve over its life, the curve named at +4
        (0x10050a92 binds it to the colour's fourth byte), as the
        curve's value times 255
  0x3C  makes another generator's particles (0x1004ec1e): none here
  0x60, 0x61, 0x62  bind curves to its red, green and blue, which 0x3C,
        0x3D and 0x3E set each tick, by the time of day (0x10627e74,
        the share of the day gone: 0x1018aed9)
  0x63  binds a curve that 0x3F, each tick, multiplies its alpha by, by
        the time of day
  0x90  its colour is lit by the zone's light (0x1004f3bc)

and each tick:

  0x08  its size grows by 0x12's
  0x27, 0x28  its texture moves across it, by the float a tick (u, v:
        0x1003f5d7)
  0x2C  its velocity is multiplied by the float (0x1004c4db)
  0x2E  it fades with its distance from the camera, whole up to the
        first float, gone at the second (0x1004af2a)
  0x45  it shows a frame of its quad at random (0x1004d9a2)
  0x69  its colour is lit by the zone's light, as 0x90 (0x1004a838)

0x0D, 0x0E, 0x1B, 0x1D, 0x45 (as made, without a parent effect), 0x50,
0x56 and 0x91 are the generator's bookkeeping, and 0x30 the order it is
drawn in among the others. A generator with any other command is left
out, as what it does is not read yet.

A quad: how many frames it has (16 bits at +2), its texture's
16-character name at +8, then from +0x1C each frame: six vertices of 24
bytes (x, y, z, a colour, u, v), two triangles, and 4 bytes between
frames. A particle shows each frame in turn over its life (0x1D,
0x0D). The frames here are cells of a grid on the texture.

A mesh is scrambled twice: as tools/furniture3ds.py unscrambles it,
then, with 0xFFFF in its third 16 bits, each 8 bytes of its first half
swapped with the same of its second as a key says (0x1016f940, the key
table 0x328 bytes after the first). Then it holds pieces as a piece of
furniture does (furniture3ds.pieces()), each its texture (the second 8
characters of its name) and a triangle strip. A mesh that is one flat
square is read as a quad.

A zone's water is drawn by the same generators, in its effects' folders
(inside "effe") named in WATER (rivers "kawa", water "mizu", waterfalls
"taki", the sea's waves "umi", ponds "ike", fountains "funs" ...;
not "sea", whose sea the zone's pack has): they are not a
weather's but the zone's, always (the folder ZONE here), and their
meshes, often without a texture (the water's own colours, lit by the
time of day's curves), last as long as the zone (a life of 0). 0x55, the
water's reflection (a texture named "!sp" and its colour: 0x10051645), is
not drawn.

A quad, mesh or texture not in the zone's file comes from file 0, which
holds the effects every zone shares (its folder "effe"). Generators that
draw the clouds, sun, moon and stars (SKY_DRAWN) are left to the sky
(tools/sky3ds.py), and meshes are kept for lightning, auroras and light
(MESH_WEATHERS) only.

  <out>/zones/<zone>.wx   "XW3W0005", how many textures, curves, mesh
    pieces and generators (16 bits each), then each texture: its format
    (0 RGB565, 1 RGBA4), width, height and texel bytes (32 bits each;
    halved till no side is over SIDE)
    and its texels (tools/ui3ds.py's texture()); each curve: how many
    pairs (32 bits) and CURVE of them (time, value); each mesh piece:
    its texture, how many vertices and indices (16 bits each, then 16
    of 0), where it is and its scale (4 floats), its texture's scale
    and offset (4 floats), its vertices (tools/zone3ds.py's Batch) and
    indices (a triangle list, then 16 of 0 if they are odd); then each
    generator (GEN_FORMAT): its weather's folder (4 characters); its
    texture, first mesh piece (255 for a quad) and how many, its frame
    (0 the zone's, 1 the world's axes about the camera, 2 the camera's),
    whether it is in the sky, its blend (0 added, 1 blended, 2
    darkening), whether it is lit, shows its frames at random and lies
    flat, and its curves (255 for none: alpha, alpha by the time of day,
    red, green, blue) and 2 of 0 (a byte each); how many it makes at
    once, its wait, its random wait and its life (16 bits each); its
    quad's corners (x, y, u, v at the least x and y, then at the most);
    where it starts from, its velocity and acceleration, its random
    distance and the distance added, its start's stretch, its size and
    how much it grows a tick (floats); its colour (4 bytes); its quad's
    frames and the grid's columns (16 bits each) and a cell's width and
    height; its fade's distances and its velocity's factor a tick; its
    turn, how much more at random and how fast it turns; and how fast
    its texture moves (floats)

Made from your own game files. Keep them on your own console.
"""
import argparse
import os
import struct
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import collision3ds  # noqa: E402  pylint: disable=wrong-import-position
import furniture3ds  # noqa: E402  pylint: disable=wrong-import-position
import sky3ds  # noqa: E402  pylint: disable=wrong-import-position
import ui3ds  # noqa: E402  pylint: disable=wrong-import-position
import xidat  # noqa: E402  pylint: disable=wrong-import-position
import xifiles  # noqa: E402  pylint: disable=wrong-import-position
import zone3ds  # noqa: E402  pylint: disable=wrong-import-position

MAGIC = b'XW3W0005'
ZONES = 300
# areas only an event scene uses; their file is at 100 + the number
SCENE_AREAS = (541,)
FOLDER, END, GENERATOR, CURVE_CHUNK, IMAGE, QUAD, MESH = (
    0x01, 0x00, 0x05, 0x19, 0x20, 0x21, 0x2E)
WEATHER = 'weat'
BURST = 0x20000000
FOLLOWS_CAMERA, IN_SKY = 4, 2
IN_ZONE, WORLD_AXES, CAMERA_AXES = 0, 1, 2
# the commands a generator here may hold (see the docstring), as made
# and each tick
KNOWN = {0x01, 0x02, 0x03, 0x06, 0x07, 0x09, 0x0A, 0x0B, 0x0D, 0x0F, 0x12,
         0x16, 0x1B, 0x1D, 0x1E, 0x1F, 0x2D, 0x30, 0x3C, 0x45, 0x50, 0x55,
         0x56, 0x60, 0x61, 0x62, 0x63, 0x90, 0x91}
TICK = {0x00, 0x02, 0x03, 0x05, 0x08, 0x0D, 0x1B, 0x27, 0x28, 0x2C, 0x2E,
        0x3C, 0x3D, 0x3E, 0x3F, 0x45, 0x50, 0x69}
QUARTER = 1.5708
BLENDS = {0x48: 0, 0x49: 0, 0x68: 0, 0x03: 1, 0x44: 1, 0x64: 1, 0x46: 2,
          0x47: 2}
CURVE = 8
NONE = 255
COMMON, SHARED = 0, 'effe'
QUAD_SIZE = 6 * 24
# the second unscrambling's key table, from the first
SWAP_KEYS = 0x328
# the textures of what the sky draws itself (by their names' starts)
SKY_DRAWN = ('clod', 'clo', 'suny', 'fine', 'star', 'moon', 'sun', 'kumo',
             'km', 'ikkm', 'katn')
# the weathers whose meshes are drawn: lightning, auroras and light
MESH_WEATHERS = ('bolt', 'thdr', 'aura', 'ligt')
# the zone's own effects drawn: its water's, by their folders' starts
EFFECTS = 'effe'
WATER = ('mizu', 'miz', 'kawa', 'kaw', 'umi', 'taki', 'ike', 'z_wa', 'funs',
         'wmod', 'suim', 'izum', 'muzu', 'suis', 'hasu', 'hamo', 'nami')
ZONE = '~zon'
# a particle's generator is a byte
MOST = 255
UNTEXTURED = 0xFFFF
# a texture's widest and tallest: larger ones are halved till they fit
SIDE = 128
# the curves a generator binds, in the order written
CURVES = ('alpha', 'fades', 'red', 'green', 'blue')
GEN_FORMAT = '<4s16B4H8f3f3f3f2f3f3f3f4s2H2f3f3f3f3f2f'


def commands(b, start, end):
    """(op, operands) of the commands from start to end."""
    at = start
    while at + 4 <= end:
        word = struct.unpack_from('<I', b, at)[0]
        op, units = word & 0xff, (word >> 8) & 0x1f
        if units == 0:
            at += 4
            continue
        yield op, b[at + 4:at + 4 * units]
        at += 4 * units


def floats(b, n):
    return struct.unpack_from(f'<{n}f', b) if len(b) >= 4 * n else None


def made_op(g, op, arg):
    """Reads a command run as a particle is made into g; False when it
    leaves the generator out."""
    if op == 0x01 and len(arg) >= 0x22:
        life, more = struct.unpack_from('<2h', arg, 0x1E)
        g['life'] = max(0, life + more // 2)
        g['at'] = floats(arg[0x10:], 3)
        g['frame'] = (CAMERA_AXES if arg[3] & FOLLOWS_CAMERA else
                      WORLD_AXES if arg[0] & FOLLOWS_CAMERA else IN_ZONE)
        g['sky'] = int(bool(arg[3] & IN_SKY))
        g['quad'] = arg[8:12].decode('latin-1')
    elif op == 0x06 and floats(arg, 2):
        g['ball'] = floats(arg, 2)
    elif op in (0x07, 0x1F) and floats(arg, 7):
        f = floats(arg, 7)
        if f[5] or f[6] or (op == 0x1F and any(arg[0x1C:0x2C])):
            return False
        g['ball'], g['stretch'] = f[:2], f[2:5]
    elif op == 0x09 and floats(arg, 3):
        g['turn'] = floats(arg, 3)
    elif op == 0x0A and floats(arg, 3):
        g['spin'] = floats(arg, 3)
    elif op == 0x0B and floats(arg, 3):
        g['rate'] = floats(arg, 3)
    elif op == 0x12 and floats(arg, 3):
        g['grow'] = floats(arg, 3)
    elif op == 0x0F and floats(arg, 3):
        g['size'] = floats(arg, 3)
    elif op == 0x16 and len(arg) >= 4:
        g['colour'] = bytes(arg[:4])
    elif op == 0x1E and len(arg) >= 2:
        blend = struct.unpack_from('<H', arg)[0] & 0xff
        if blend not in BLENDS:
            return False
        g['blend'] = BLENDS[blend]
    elif op == 0x3C and any(arg):
        return False
    elif op in (0x2D, 0x63, 0x60, 0x61, 0x62) and len(arg) >= 8:
        g[{0x2D: 'alpha', 0x63: 'fades', 0x60: 'red', 0x61: 'green',
           0x62: 'blue'}[op]] = arg[4:8].decode('latin-1')
    elif op == 0x90:
        g['lit'] = 1
    return True


def tick_op(g, op, arg):
    """Reads a command run each tick into g."""
    if op in (0x05, 0x08, 0x3C, 0x3D, 0x3E, 0x3F):
        g['uses'].add(op)
    elif op in (0x27, 0x28) and floats(arg, 1):
        g['scroll'][op - 0x27] = floats(arg, 1)[0]
    elif op == 0x2C and floats(arg, 1):
        g['damp'] = floats(arg, 1)[0]
    elif op == 0x2E and floats(arg, 2):
        g['fade'] = floats(arg, 2)
    elif op == 0x45:
        g['pick'] = 1
    elif op == 0x69:
        g['lit'] = 1


def generator(b, lasting=False):
    """A generator's settings as a dict, or None when it holds a command
    not read here. lasting: one that lives as long as the zone (life 0)
    is kept."""
    if len(b) < 0x90:
        return None
    rnd, wait = struct.unpack_from('<2H', b, 0x64)
    flags = struct.unpack_from('<I', b, 0x68)[0]
    offs = [o for o in struct.unpack_from('<7I', b, 0x70)
            if 0x80 <= o < len(b)]
    count = flags & 0x1ff
    g = {'count': max(1, count) if flags & BURST else count + 1,
         'wait': wait, 'rnd': rnd, 'life': 0, 'at': (0.0,) * 3,
         'vel': (0.0,) * 3, 'acc': (0.0,) * 3, 'ball': (0.0, 0.0),
         'size': (1.0, 1.0, 1.0), 'colour': b'\x80\x80\x80\x80',
         'quad': None, 'stretch': (1.0, 1.0, 1.0), 'frame': IN_ZONE,
         'sky': 0, 'blend': 0, 'lit': 0, 'pick': 0, 'fade': (0.0, 0.0),
         'damp': 1.0, 'turn': (0.0,) * 3, 'spin': (0.0,) * 3,
         'rate': (0.0,) * 3, 'grow': (0.0,) * 3, 'scroll': [0.0, 0.0],
         'uses': set()}
    begun = ticking = False
    for op, arg in commands(b, min(offs, default=len(b)), len(b)):
        begun = begun or op == 0x01
        if not begun:
            continue
        if op == 0x02 and floats(arg, 3):
            g['vel'] = floats(arg, 3)
        elif op == 0x03 and floats(arg, 3):
            g['acc'] = floats(arg, 3)
        elif op in (0x00, 0x0E):
            ticking = True
        elif ticking and op in TICK:
            tick_op(g, op, arg)
        elif ticking or op not in KNOWN or not made_op(g, op, arg):
            return None
    # a binding counts only with the tick command that uses it
    for name, op in (('fades', 0x3F), ('red', 0x3C), ('green', 0x3D),
                     ('blue', 0x3E)):
        if op not in g['uses']:
            g.pop(name, None)
    for name, op in (('grow', 0x08), ('rate', 0x05)):
        if op not in g['uses']:
            g[name] = (0.0,) * 3
    if not g['quad'] or not g['count'] or not (g['life'] or lasting):
        return None
    return g


def curve(b):
    """A curve's (time, value) pairs, up to the one at time 1."""
    keys = []
    for at in range(0, len(b) - 7, 8):
        keys.append(struct.unpack_from('<2f', b, at))
        if keys[-1][0] >= 1.0 or len(keys) == CURVE:
            break
    return keys


def corners(b, at):
    """A frame's (x, y, u, v) at the least x and y, then at the most."""
    verts = [struct.unpack_from('<3fI2f', b, at + 24 * i) for i in range(6)]
    lo = min(verts, key=lambda v: (v[0], v[1]))
    hi = max(verts, key=lambda v: (v[0], v[1]))
    return (lo[0], lo[1], lo[4], lo[5], hi[0], hi[1], hi[4], hi[5])


def quad_frames(b):
    """Where the vertices of each of a quad's frames start, or [] when the
    chunk is cut short. A frame has a header of 4 bytes (how many quads,
    in its third), 16 bytes longer when byte 4 is set. Empty frames are
    left out."""
    found, at = [], 0x18
    more = 16 if len(b) > 4 and b[4] else 0
    for _ in range(max(1, struct.unpack_from('<H', b, 2)[0])):
        if at + 4 > len(b):
            return []
        quads = b[at + 2]
        if quads:
            found.append(at + 4 + more)
        at += 4 + more + QUAD_SIZE * quads
        if at > len(b):
            return []
    return found


def quad(b):
    """A quad's texture name, its first frame's corners and its frames
    as a grid: (name, corners, (frames, columns, width, height)), or
    None. Frames not in a grid are left out."""
    if len(b) < 0x1C + QUAD_SIZE:
        return None
    starts = quad_frames(b)
    if not starts:
        return None
    name = b[16:24].decode('latin-1').strip().lower()
    first = corners(b, starts[0])
    frames = len(starts)
    if frames < 2:
        return name, first, (1, 1, 0.0, 0.0)
    cells = [corners(b, at)[2:4] for at in starts]
    cols = next((k for k in range(1, frames) if cells[k][1] != cells[0][1]),
                frames)
    w = cells[1][0] - cells[0][0]
    h = cells[cols][1] - cells[0][1] if cols < frames else 0.0
    grid = all(abs(cells[k][0] - cells[0][0] - w * (k % cols)) < 1e-3 and
               abs(cells[k][1] - cells[0][1] - h * (k // cols)) < 1e-3
               for k in range(frames))
    return name, first, (frames, cols, w, h) if grid else (1, 1, 0.0, 0.0)


def unscramble(block, keys):
    """A mesh chunk's data as the client reads it (see the docstring)."""
    b = furniture3ds.unscramble(block, keys[:256])
    if len(b) < 8 or b[6:8] != b'\xff\xff':
        return bytes(b)
    end = struct.unpack_from('<I', b, 0)[0] & 0xFFFFFF
    half = ((end - 8) & ~0xF) // 2
    key = b[5] ^ 0xF0
    turn = keys[256 + key]
    for at in range(8, 8 + half, 8):
        swap = turn & 1
        key += 9
        turn = (turn + key) & 0xFFFFFFFF
        if swap and at + half + 8 <= len(b):
            b[at:at + 8], b[at + half:at + half + 8] = (
                b[at + half:at + half + 8], b[at:at + 8])
    return bytes(b)


def mesh_pieces(b, keys):
    """A mesh's pieces, each (texture, its vertices, triangles)."""
    try:
        parts = furniture3ds.pieces(unscramble(b, keys))
    except struct.error:
        return []
    out = []
    for name, _, verts, strip in parts:
        texture = name[8:16].strip().lower()
        tris = []
        for i in range(len(strip) - 2):
            a, c, d = strip[i:i + 3]
            if a == c or c == d or a == d or max(a, c, d) >= len(verts):
                continue
            tris.append((a, c, d) if i % 2 == 0 else (c, a, d))
        if tris:
            out.append((texture, verts, tris))
    return out


def mesh(b, keys):
    """mesh_pieces(), or a quad as quad() gives it, or None."""
    out = mesh_pieces(b, keys)
    if len(out) == 1 and out[0][0] and len(out[0][1]) == 4 and not any(
            v[2] for v in out[0][1]):
        verts = out[0][1]
        lo = min(verts, key=lambda v: (v[0], v[1]))
        hi = max(verts, key=lambda v: (v[0], v[1]))
        return out[0][0], (lo[0], lo[1], lo[10], lo[11], hi[0], hi[1],
                           hi[10], hi[11]), (1, 1, 0.0, 0.0)
    return out or None


def shared(data, keys):
    """File 0's quads and images: ({name: quad}, {texture: rows})."""
    path, quads, images = [], {}, {}
    for at, name, kind, size in xidat.chunks(data):
        if kind == FOLDER:
            path.append(name.strip('\0'))
        elif kind == END:
            if path:
                path.pop()
        elif path and path[-1] == SHARED and kind == QUAD:
            quads.setdefault(name, quad(data[at + 16:at + size]))
        elif path and path[-1] == SHARED and kind == MESH:
            quads.setdefault(name, mesh(data[at + 16:at + size], keys))
        elif path and path[-1] == SHARED and kind == IMAGE:
            got = ui3ds.image_pixels(data, at)
            if got and got[1]:
                images.setdefault(got[0], got[1])
    return quads, images


def weather(data, common, keys):
    """The zone file's weather generators read here, each with its
    folder and quad or mesh: (generators, {texture: rows}, curves).
    common: file 0's quads and images (shared()); keys: the meshes'
    (key_tables())."""
    path, quads, images, curves, found = [], {}, {}, {}, []
    for at, name, kind, size in xidat.chunks(data):
        if kind == FOLDER:
            path.append(name.strip('\0'))
            continue
        if kind == END:
            if path:
                path.pop()
            continue
        top = (WEATHER if WEATHER in path else EFFECTS if EFFECTS in path
               else None)
        if not top or path.index(top) + 1 >= len(path):
            continue
        folder = path[path.index(top) + 1][:4].ljust(4)
        if top == EFFECTS and not folder.startswith(WATER):
            continue
        b = data[at + 16:at + size]
        if kind == QUAD:
            quads[(folder, name)] = quad(b)
        elif kind == MESH:
            quads.setdefault((folder, name), mesh(b, keys))
        elif kind == CURVE_CHUNK:
            curves[(folder, name)] = curve(b)
        elif kind == IMAGE:
            got = ui3ds.image_pixels(data, at)
            if got and got[1]:
                images.setdefault(got[0], got[1])
        elif kind == GENERATOR:
            g = generator(b, top == EFFECTS)
            if g:
                g['folder'], g['zone'] = folder, top == EFFECTS
                found.append(g)
    out, used, bound = [], {}, {}
    for g in found:
        q = quads.get((g['folder'], g['quad'])) or common[0].get(g['quad'])
        names = ([q[0]] if q and isinstance(q, tuple) else
                 [p[0] for p in q if p[0] or not g['zone']] if q else [])
        for name in names:
            if name not in images and name in common[1]:
                images[name] = common[1][name]
        keys_of = {c: curves.get((g['folder'], g[c])) for c in CURVES
                   if g.get(c)}
        if not q or any(n not in images or n.startswith(SKY_DRAWN)
                        for n in names) or None in keys_of.values():
            continue
        if not isinstance(q, tuple) and not g['zone'] and (
                g['folder'].strip() not in MESH_WEATHERS):
            continue
        g['shape'], g['curves'] = q, {}
        for c, k in keys_of.items():
            g['curves'][c] = bound.setdefault((g['folder'], g[c]),
                                              (len(bound), k))[0]
        for name in names:
            used[name] = images[name]
        if g['zone']:
            g['folder'] = ZONE
        out.append(g)
    return out[:MOST], used, [k for _, k in sorted(bound.values())]


def pack_curve(keys):
    """How many pairs a curve has, then CURVE pairs."""
    flat = [v for k in keys for v in k]
    return struct.pack(f'<I{2 * CURVE}f', len(keys),
                       *(flat + [0.0] * (2 * CURVE - len(flat))))


def pack_piece(tex, verts, tris):
    """A mesh piece as the 3DS draws it (see the docstring)."""
    batch = zone3ds.Batch()
    for t in tris:
        # a vertex's colour is Direct3D's: blue, green, red, alpha
        batch.add(tuple(((verts[k][0], verts[k][1], verts[k][2]),
                         verts[k][10], verts[k][11],
                         (verts[k][8], verts[k][7], verts[k][6], verts[k][9]))
                        for k in t))
    vb, ib, org, scale, uvs, uvo = batch.pack()
    out = struct.pack('<4H8f', tex, len(batch.verts), len(ib) // 2, 0, *org,
                      scale, *uvs, *uvo)
    return out + vb + ib + bytes(-len(ib) % 4)


def write(path, gens, images, curves):
    names = sorted(images)
    body, pieces, placed = b'', [], {}
    for name in names:
        rows = images[name]
        while len(rows) > SIDE or len(rows[0]) > SIDE:
            rows = zone3ds.resize(rows, max(1, len(rows[0]) // 2),
                                  max(1, len(rows) // 2))
        fmt, w, h, texels = ui3ds.texture(rows)
        body += struct.pack('<4I', fmt, w, h, len(texels)) + texels
    for keys in curves:
        body += pack_curve(keys)
    records, written = b'', 0
    for g in gens:
        shape = g['shape']
        if isinstance(shape, tuple):
            tex, first, count = names.index(shape[0]), NONE, 0
            corners_, frames = shape[1], shape[2]
        elif id(shape) not in placed and len(pieces) + len(shape) >= NONE:
            continue
        else:
            if id(shape) not in placed:
                placed[id(shape)] = len(pieces)
                pieces += [pack_piece(names.index(p[0]) if p[0]
                                      else UNTEXTURED, p[1], p[2])
                           for p in shape]
            tex, first, count = 0, placed[id(shape)], len(shape)
            corners_, frames = (0.0,) * 8, (1, 1, 0.0, 0.0)
        ids = [g['curves'].get(c, NONE) for c in CURVES]
        records += struct.pack(
            GEN_FORMAT, g['folder'].encode('latin-1'), tex, first, count,
            g['frame'], g['sky'], g['blend'], g['lit'], g['pick'],
            int(isinstance(shape, tuple) and
                abs(abs(g['turn'][0]) - QUARTER) < 0.01), *ids, 0, 0,
            g['count'], g['wait'], g['rnd'], g['life'], *corners_, *g['at'],
            *g['vel'], *g['acc'], *g['ball'], *g['stretch'], *g['size'],
            *g['grow'], g['colour'], *frames, *g['fade'], g['damp'],
            *g['turn'], *g['spin'], *g['rate'], *g['scroll'])
        written += 1
    with open(path, 'wb') as f:
        f.write(MAGIC + struct.pack('<4H', len(names), len(curves),
                                    len(pieces), written))
        f.write(body + b''.join(pieces) + records)


def key_tables(image):
    """The two tables that unscramble meshes, one after the other."""
    keys = collision3ds.key_table(image)
    at = image.find(keys)
    return keys + image[at + SWAP_KEYS:at + SWAP_KEYS + 256]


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
        keys = key_tables(f.read())
    with open(files.path(COMMON), 'rb') as f:
        common = shared(f.read(), keys)
    for zone in args.zones or [*range(ZONES), *SCENE_AREAS]:
        path = sky3ds.zone_file(files, zone)
        if not path or not os.path.exists(path):
            continue
        with open(path, 'rb') as f:
            gens, images, curves = weather(f.read(), common, keys)
        target = os.path.join(out, f'{zone}.wx')
        if not gens:
            if os.path.exists(target):
                os.remove(target)
            continue
        write(target, gens, images, curves)
        made += 1
        print(f'zone {zone}: ' + ', '.join(
            f"{g['folder'].strip()} {g['count']}/{g['wait'] + 1}" +
            ('' if isinstance(g['shape'], tuple) else ' mesh')
            for g in gens))
    print(f'{made} zones in {out}')


if __name__ == '__main__':
    main()
