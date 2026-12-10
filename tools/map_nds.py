"""Draws a zone as a 2D map for the NDS port, from the sprites' camera.

  py -3.12 tools/map_nds.py <zone dump.xizd> <navmesh.nav> --out <folder>
      [--npcs <npc_list.sql> --zone N] [--scale 16] [--cut 2.5]
      [--around X,Z --size W H] [--preview 4]

The map is the zone's own geometry (a dump made by tools/zonedump3ds.py)
drawn with the fixed camera of tools/sprite_nds.py: turned 45 degrees,
looking down 30, 16 pixels a yalm. A sprite drawn at a place on the map
therefore stands where the game puts it.

Roofs, arches and upper walls would hide the streets from this camera,
so each pixel more than --cut yalms above the floor under it is left
out. The floor is LandSandBoat's navmesh (the polygons a character walks
on, https://github.com/LandSandBoat/xiNavmeshes): for a pixel, the
lowest walkable level in the same square yalm. Squares
within 2 of a walkable one take its levels, so a wall beside a street is
cut at the street's height. Farther squares keep all they have: a
building one cannot enter keeps its roof.

A navmesh also covers places no one reaches: roof tops, and planes under
the zone. With --npcs, only the pieces one of the zone's NPCs stands on
count.

What the cut takes away is kept as roofs. Roof pixels that touch are one
roof, numbered across the map. The client draws a roof over the map
unless the player stands under it, so a shop shows its roof from the
street and its inside to someone in it. An upper walkway is a roof too:
it hides for someone under it and stays for someone on it.

A roof also takes the front walls of what it covers, as a dollhouse is
cut open: a map pixel that hides a floor under the roof (seen from the
camera) goes into the roof, and the map keeps the floor behind it. The
floor under each roof is where its pixels stand over, in the world. So
someone under a roof sees the room's floor and back walls, and the
walls nearer the camera go with the roof.

Each pixel also keeps its depth along the camera, in yalms. The client
hides the parts of a sprite that are behind the map there: a pillar in
front of a character covers it.

The map is cut into chunks of --chunk pixels a side, and only chunks
near a walkable place are kept. In <out>/chunks, for each chunk
<col>_<row>:

  .png            its colours
  .depth.png      its depths, 16 bits: 0 where nothing is drawn, else
                  1 + (depth - near) * 64, near being the chunk's in
                  map.json
  .roof.png       its roofs' colours (RGBA), when it has roofs
  .roof.depth.png their depths, as .depth.png, from the chunk's roof_near
  .roof.id.png    which roof each pixel is, 16 bits, 0 for none

and in <out>:

  map.png         the whole map without roofs, small (--preview pixels
                  a yalm)
  map_roofs.png   the same with every roof
  map.json        the camera, scale, where pixel (0, 0) is, how many
                  roofs, the chunks and their near depths

Made from your own game files. Keep the maps on your own card.
"""
import argparse
import json
import math
import multiprocessing
import os
import re
import struct
import sys

import numpy as np
import scipy.ndimage
import scipy.sparse
import scipy.sparse.csgraph
from PIL import Image

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import sprite_nds  # noqa: E402  pylint: disable=wrong-import-position
import zone3ds  # noqa: E402  pylint: disable=wrong-import-position

# a dump's vertex: x, y, z, three unused floats, BGRA, u, v
VERTEX = 36
# Detour's navmesh file (tools/walkgrid3ds.py describes it)
NAV_MAGIC = ord('M') << 24 | ord('S') << 16 | ord('E') << 8 | ord('T')
NAV_HEAD, TILE_HEAD, MESH_HEAD, POLY_BYTES = 40, 8, 100, 32
POLY_DISABLED, POLY_OFFMESH = 0x10, 1
# how many walkable levels a square yalm keeps, and how far (squares) a
# square with none looks for the nearest that has some. Past that
# nothing is cut: a building one cannot enter keeps its roof.
LEVELS = 6
REACH = 2
# levels closer than this (yalms) are one
SAME_LEVEL = 1.0
# an NPC this close (yalms, on each axis) to a navmesh triangle stands
# on its piece
NPC_REACH = 3.0
# how far (yalms) past a walkable place the map goes
MARGIN = 6
DEPTH_STEPS = 64
SKY = (0, 0, 0)
# materials, as tools/zone3ds.py's material(): alpha tested, blended
ALPHA_TEST, BLENDED = 1, 2
# the alpha test passes over this, as the 3DS viewer's
ALPHA_REF = 0x60
# a pixel is roof where the whole zone's differs from the cut one's by
# this depth (yalms) or colour (summed over r, g, b)
ROOF_DEPTH = 0.05
ROOF_COLOUR = 12
# roof pieces this many pixels apart are one roof, and a roof smaller
# than ROOF_MIN pixels stays in the map
ROOF_GAP = 3
ROOF_MIN = 400
# a floor is what lies this near (yalms) a walkable level; something
# this much nearer the camera than the floor behind it hides that floor
FLOOR_BAND = 0.25
HIDES_FLOOR = 0.3
# a wall no taller than the cut hides floor no farther behind it than
# this; farther is a drop seen over an edge, which stays
HIDES_AT_MOST = 6.0
# a floor pixel this dark (r + g + b) is taken for one not drawn
FLOOR_SEEN = 24


def read_dump(path):
    """The near models' triangles: corners (n, 3, 3), uv (n, 3, 2),
    vertex colours (n, 3, 4), texture (n), material (n), and the raw
    textures.
    """
    with open(path, 'rb') as f:
        r = zone3ds.Reader(f.read())
    if r.take(8) != b'XIZD0002':
        raise SystemExit(f'{path}: not a zone dump (XIZD0002)')
    r.f32(16)
    ninst, nvb, ntex = r.u32(3)
    textures = []
    for _ in range(ntex):
        fmt, w, h, n = r.u32(4)
        textures.append((fmt, w, h, r.take(n)))
    vbs = []
    for _ in range(nvb):
        raw = r.take(r.u32())
        floats = np.frombuffer(raw, np.float32).reshape(-1, VERTEX // 4)
        rgba = np.frombuffer(raw, np.uint8).reshape(-1, VERTEX)[:, 24:28]
        vbs.append((floats[:, :3].astype(np.float64),
                    floats[:, 7:9].astype(np.float64),
                    rgba[:, [2, 1, 0, 3]].astype(np.float64)))
    corners, uvs, colours, texs, mats = [], [], [], [], []
    for _ in range(ninst):
        world = np.array(r.f32(16)).reshape(4, 4)
        iflags, nnear, nfar = r.u32(3)
        subs = [r.u32(5) for _ in range(nnear + nfar)][:nnear]
        for vb, tex, prim, count, sflags in subs:
            pos, uv, rgb = vbs[vb]
            idx = np.array([i for tri in zone3ds.triangles(prim, count)
                            for i in tri], np.int64).reshape(-1, 3)
            if idx.size == 0:
                continue
            placed = np.c_[pos, np.ones(len(pos))] @ world
            corners.append(placed[idx][..., :3])
            uvs.append(uv[idx])
            colours.append(rgb[idx])
            texs.append(np.full(len(idx), tex, np.int64))
            mats.append(np.full(len(idx), zone3ds.material(iflags, sflags),
                                np.int64))
    return (np.concatenate(corners), np.concatenate(uvs),
            np.concatenate(colours), np.concatenate(texs),
            np.concatenate(mats), textures)


def read_nav(path):
    """The navmesh's walkable triangles (n, 3, 3), in the game's space:
    Detour's x, y, z is the game's x, -y, -z.
    """
    with open(path, 'rb') as f:
        d = f.read()
    magic, _, ntiles = struct.unpack_from('<3i', d, 0)
    if magic != NAV_MAGIC:
        raise SystemExit(f'{path}: not a navmesh')
    out = []
    at = NAV_HEAD
    for _ in range(ntiles):
        _, size = struct.unpack_from('<Ii', d, at)
        at += TILE_HEAD
        if size <= 0:
            continue
        tile = d[at:at + size]
        at += size
        npolys, nverts = struct.unpack_from('<2i', tile, 24)
        verts = np.array(struct.unpack_from(f'<{3 * nverts}f', tile,
                                            MESH_HEAD)).reshape(-1, 3)
        verts *= (1, -1, -1)
        base = MESH_HEAD + 12 * nverts
        for p in range(npolys):
            o = base + POLY_BYTES * p
            corners = struct.unpack_from('<6H', tile, o + 4)
            flags, count, kind = struct.unpack_from('<HBB', tile, o + 28)
            if flags & POLY_DISABLED or kind >> 6 == POLY_OFFMESH:
                continue
            for k in range(1, count - 1):
                out.append(verts[[corners[0], corners[k], corners[k + 1]]])
    return np.array(out)


NPC_ROW = re.compile(r"INSERT INTO `npc_list` VALUES \((\d+),'[^']*',"
                     r"'[^']*',\d+,([-\d.]+),([-\d.]+),([-\d.]+),")


def npc_places(sql, zone):
    """Where the zone's NPCs stand (n, 3), from LandSandBoat's
    npc_list.sql. An NPC's id is 0x1000000 + zone * 0x1000 + its number.
    """
    out = []
    with open(sql, encoding='utf-8', errors='replace') as f:
        for line in f:
            m = NPC_ROW.match(line)
            if not m or int(m.group(1)) >> 12 != 0x1000 + zone:
                continue
            p = [float(m.group(i)) for i in (2, 3, 4)]
            if any(p):
                out.append(p)
    return np.array(out)


def reached(nav, places):
    """The navmesh's pieces that someone stands on. Triangles that share
    a corner are one piece.
    """
    corners = np.round(nav.reshape(-1, 3), 1)
    _, ids = np.unique(corners, axis=0, return_inverse=True)
    n = len(nav)
    touch = scipy.sparse.coo_matrix(
        (np.ones(3 * n), (np.repeat(np.arange(n), 3), ids.ravel()))).tocsr()
    _, piece = scipy.sparse.csgraph.connected_components(
        touch @ touch.T, directed=False)
    middles = nav.mean(axis=1)
    keep = set()
    for p in places:
        near = (np.abs(middles - p) < NPC_REACH).all(axis=1)
        keep.update(piece[near].tolist())
    return nav[np.isin(piece, list(keep))]


class Floors:
    """Each square yalm's walkable levels (the game's y), up to LEVELS,
    NaN where there are fewer.
    """

    def __init__(self, nav):
        xz = nav[..., [0, 2]].reshape(-1, 2)
        self.x0, self.z0 = np.floor(xz.min(axis=0)) - REACH
        across, down = (np.ceil(xz.max(axis=0)) -
                        (self.x0, self.z0)).astype(int) + REACH + 1
        self.levels = np.full((down, across, LEVELS), np.nan)
        for tri in nav:
            self.fill(tri)
        self.walkable = ~np.isnan(self.levels[..., 0])
        self.share()
        self.spread()

    def add(self, row, col, h):
        slot = self.levels[row, col]
        if np.any(np.abs(slot - h) < SAME_LEVEL):
            return
        free = np.nonzero(np.isnan(slot))[0]
        if len(free):
            slot[free[0]] = h

    def fill(self, tri):
        """Puts a triangle's height in each square it covers a quarter
        of: a thin polygon can miss a square's middle.
        """
        x, y, z = tri[:, 0] - self.x0, tri[:, 1], tri[:, 2] - self.z0
        c0, c1 = int(math.floor(x.min())), int(math.ceil(x.max()))
        r0, r1 = int(math.floor(z.min())), int(math.ceil(z.max()))
        gx, gz = np.meshgrid(np.arange(c0 * 2, c1 * 2) / 2 + 0.25,
                             np.arange(r0 * 2, r1 * 2) / 2 + 0.25)
        area = (x[1] - x[0]) * (z[2] - z[0]) - (x[2] - x[0]) * (z[1] - z[0])
        if abs(area) < 1e-9:
            return
        w0 = ((x[1] - gx) * (z[2] - gz) - (x[2] - gx) * (z[1] - gz)) / area
        w1 = ((x[2] - gx) * (z[0] - gz) - (x[0] - gx) * (z[2] - gz)) / area
        w2 = 1 - w0 - w1
        inside = (w0 >= -1e-6) & (w1 >= -1e-6) & (w2 >= -1e-6)
        heights = w0 * y[0] + w1 * y[1] + w2 * y[2]
        for (row, col), h in zip(np.argwhere(inside), heights[inside]):
            self.add(r0 + row // 2, c0 + col // 2, h)

    def share(self):
        """Each walkable square takes its neighbours' levels too, so a
        level one square misses is still there.
        """
        before = self.levels.copy()
        for row, col in np.argwhere(self.walkable):
            for dy, dx in ((1, 0), (-1, 0), (0, 1), (0, -1)):
                r, c = row + dy, col + dx
                if not (0 <= r < before.shape[0] and
                        0 <= c < before.shape[1]):
                    continue
                for h in before[r, c]:
                    if not np.isnan(h):
                        self.add(row, col, h)

    def spread(self):
        """Squares with no level take the nearest square's, ring by
        ring, up to REACH squares away.
        """
        empty = np.isnan(self.levels[..., 0])
        for _ in range(REACH):
            if not empty.any():
                break
            grown = self.levels.copy()
            for dy, dx in ((1, 0), (-1, 0), (0, 1), (0, -1)):
                moved = np.roll(self.levels, (dy, dx), axis=(0, 1))
                take = empty & np.isnan(grown[..., 0]) & \
                    ~np.isnan(moved[..., 0])
                grown[take] = moved[take]
            empty = np.isnan(grown[..., 0])
            self.levels = grown

    def height_over(self, x, y, z):
        """How far (yalms) points are above the lowest level in their
        square; 0 where there is none.
        """
        col = np.clip((x - self.x0).astype(int), 0, self.levels.shape[1] - 1)
        row = np.clip((z - self.z0).astype(int), 0, self.levels.shape[0] - 1)
        lv = self.levels[row, col]
        # the game's y grows downward: the lowest level has the greatest y
        floor = np.where(np.isnan(lv), -np.inf, lv).max(axis=-1)
        return np.where(np.isfinite(floor), floor - y, 0.0)

    def on_level(self, x, y, z):
        """Whether points lie on one of their square's levels."""
        col = np.clip((x - self.x0).astype(int), 0, self.levels.shape[1] - 1)
        row = np.clip((z - self.z0).astype(int), 0, self.levels.shape[0] - 1)
        near = np.abs(self.levels[row, col] - y[..., None]) <= FLOOR_BAND
        return near.any(axis=-1)


class Textures:
    """The dump's textures, decoded when first used, with mip levels."""

    def __init__(self, raw):
        self.raw, self.cache = raw, {}

    def __getitem__(self, i):
        if i not in self.cache:
            self.cache[i] = self.decode(i)
        return self.cache[i]

    def decode(self, i):
        if not 0 <= i < len(self.raw):
            return None
        fmt, w, h, data = self.raw[i]
        if fmt in (zone3ds.DXT1, zone3ds.DXT2, zone3ds.DXT3, zone3ds.DXT4,
                   zone3ds.DXT5):
            px = zone3ds.decode_dxt(fmt, w, h, data)
        else:
            px = zone3ds.decode_plain(fmt, w, h, data)
        if px is None:
            return None
        levels = [np.array(px, np.float64)]
        while min(levels[-1].shape[:2]) > 1:
            a = levels[-1]
            h2, w2 = a.shape[0] // 2, a.shape[1] // 2
            levels.append(a[:h2 * 2, :w2 * 2].reshape(h2, 2, w2, 2, 4)
                          .mean(axis=(1, 3)))
        return levels


class Scene:
    """The zone's triangles on the map's pixels, in LAYERS layers that
    each keep the pixels masks() picks.
    """

    LAYERS = 3

    def __init__(self, zone, floors, args):
        self.corners, self.uv, self.colours, self.tex, self.mat, raw = zone
        self.textures = Textures(raw)
        # unlit triangles: the game's invisible floors and black backs
        # of walls, which only put holes in the map
        self.unlit = self.colours[..., :3].max(axis=(1, 2)) == 0
        self.floors = floors
        self.cut = args.cut
        self.basis = sprite_nds.camera_basis(args.pitch, args.turn)
        right, up, forward = self.basis
        self.scale = args.scale
        self.sx = self.corners @ right * args.scale
        self.sy = -(self.corners @ up) * args.scale
        self.depth = self.corners @ forward

    def draw(self, x0, y0, w, h, k):
        """The pixels from (x0, y0), w by h, drawn k times as fine and
        shrunk, three times: with the cut, whole, and the floors alone.
        Each is colours (h, w, 3) and depths (h, w), inf where nothing
        is.
        """
        fw, fh = w * k, h * k
        sx = (self.sx - x0) * k
        sy = (self.sy - y0) * k
        keep = ((sx.max(1) > 0) & (sx.min(1) < fw) &
                (sy.max(1) > 0) & (sy.min(1) < fh) & ~self.unlit)
        layers = []
        for _ in range(self.LAYERS):
            colour = np.zeros((fh, fw, 3))
            colour[:] = SKY
            layers.append((colour, np.full((fh, fw), np.inf)))
        blended = (self.mat & BLENDED) != 0
        for t in np.nonzero(keep & ~blended)[0]:
            self.triangle(t, sx[t], sy[t], layers)
        # blended ones after, far to near, over what is there
        late = np.nonzero(keep & blended)[0]
        for t in late[np.argsort(-self.depth[late].mean(axis=1))]:
            self.triangle(t, sx[t], sy[t], layers)
        return [(colour.reshape(h, k, w, k, 3).mean(axis=(1, 3)),
                 zbuf.reshape(h, k, w, k).min(axis=(1, 3)))
                for colour, zbuf in layers]

    def masks(self, inside, place):
        """Which of a triangle's pixels each layer keeps: the cut one,
        the whole one and the floors' one.
        """
        low = self.floors.height_over(place[..., 0], place[..., 1],
                                      place[..., 2]) <= self.cut
        flat = self.floors.on_level(place[..., 0], place[..., 1],
                                    place[..., 2])
        return inside & low, inside, inside & flat

    def triangle(self, t, x, y, layers):
        """Draws a triangle into each layer."""
        fh, fw = layers[0][1].shape
        x0, x1 = max(int(x.min()), 0), min(int(x.max()) + 1, fw)
        y0, y1 = max(int(y.min()), 0), min(int(y.max()) + 1, fh)
        if x0 >= x1 or y0 >= y1:
            return
        area = (x[1] - x[0]) * (y[2] - y[0]) - (x[2] - x[0]) * (y[1] - y[0])
        if abs(area) < 1e-9:
            return
        gx, gy = np.meshgrid(np.arange(x0, x1) + 0.5, np.arange(y0, y1) + 0.5)
        w0 = ((x[1] - gx) * (y[2] - gy) - (x[2] - gx) * (y[1] - gy)) / area
        w1 = ((x[2] - gx) * (y[0] - gy) - (x[0] - gx) * (y[2] - gy)) / area
        w2 = 1 - w0 - w1
        inside = (w0 >= 0) & (w1 >= 0) & (w2 >= 0)
        z = self.depth[t]
        zz = w0 * z[0] + w1 * z[1] + w2 * z[2]
        inside &= np.any([zz < zbuf[y0:y1, x0:x1] for _, zbuf in layers],
                         axis=0)
        if not inside.any():
            return
        rgb, alpha = self.texels(t, w0, w1, w2, abs(area))
        if self.mat[t] & ALPHA_TEST:
            inside &= alpha > ALPHA_REF
        if not inside.any():
            return
        p = self.corners[t]
        place = (w0[..., None] * p[0] + w1[..., None] * p[1] +
                 w2[..., None] * p[2])
        c = self.colours[t]
        vert = (w0[..., None] * c[0] + w1[..., None] * c[1] +
                w2[..., None] * c[2])
        # as the game, vertex colours light up to twice the texture
        out = np.clip(rgb * vert[..., :3] / 128.0, 0, 255)
        # ground layers: the texture's alpha times the vertex's, four
        # times over, as the 3DS viewer
        a = np.clip(alpha * vert[..., 3] * 4 / 255 ** 2, 0, 1)[..., None]
        for (colour, zbuf), mask in zip(layers, self.masks(inside, place)):
            sub = zbuf[y0:y1, x0:x1]
            mask = mask & (zz < sub)
            dest = colour[y0:y1, x0:x1]
            if self.mat[t] & BLENDED:
                dest[mask] = (dest * (1 - a) + out * a)[mask]
                continue
            sub[mask] = zz[mask]
            dest[mask] = out[mask]

    def texels(self, t, w0, w1, w2, area):
        levels = self.textures[int(self.tex[t])]
        uv = self.uv[t]
        if levels is None:
            return np.full(w0.shape + (3,), 128.0), np.full(w0.shape, 255)
        th, tw = levels[0].shape[:2]
        uv_area = abs((uv[1, 0] - uv[0, 0]) * (uv[2, 1] - uv[0, 1]) -
                      (uv[2, 0] - uv[0, 0]) * (uv[1, 1] - uv[0, 1])) * tw * th
        level = int(min(max(0.5 * math.log2(max(uv_area / area, 1e-9)), 0),
                        len(levels) - 1))
        tex = levels[level]
        th, tw = tex.shape[:2]
        u = w0 * uv[0, 0] + w1 * uv[1, 0] + w2 * uv[2, 0]
        v = w0 * uv[0, 1] + w1 * uv[1, 1] + w2 * uv[2, 1]
        px = tex[np.floor(v * th).astype(int) % th,
                 np.floor(u * tw).astype(int) % tw]
        return px[..., :3], px[..., 3]


def walk_pixels(floors, basis, scale):
    """Where on the map each walkable square's levels are, (n, 2)."""
    rows, cols = np.nonzero(floors.walkable)
    lv = floors.levels[rows, cols]
    pts = []
    for i in range(LEVELS):
        ok = ~np.isnan(lv[:, i])
        p = np.c_[cols[ok] + floors.x0 + 0.5, lv[ok, i],
                  rows[ok] + floors.z0 + 0.5]
        pts.append(p)
    p = np.concatenate(pts)
    right, up, _ = basis
    return np.c_[p @ right * scale, -(p @ up) * scale]


def chunks_near(pixels, chunk, margin):
    """The chunks (col, row) within margin pixels of a walkable place,
    and the map's pixel (0, 0).
    """
    origin = np.floor(pixels.min(axis=0) - margin)
    cells = set()
    for dx in (-margin, 0, margin):
        for dy in (-margin, 0, margin):
            at = ((pixels + (dx, dy) - origin) // chunk).astype(int)
            cells.update((int(c), int(r)) for c, r in at)
    return sorted(cells), origin


def parse_args(argv=None):
    ap = argparse.ArgumentParser(
        description=__doc__.split('\n', maxsplit=1)[0])
    ap.add_argument('dump')
    ap.add_argument('nav')
    ap.add_argument('--npcs', help="LandSandBoat's npc_list.sql: keep the "
                    'navmesh pieces an NPC stands on')
    ap.add_argument('--zone', type=int, help='the zone number, for --npcs')
    ap.add_argument('--out', required=True)
    ap.add_argument('--scale', type=float, default=16.0,
                    help='pixels a yalm, as the sprites')
    ap.add_argument('--pitch', type=float, default=30.0)
    ap.add_argument('--turn', type=float, default=45.0)
    ap.add_argument('--cut', type=float, default=2.5,
                    help='yalms above the floor past which nothing shows')
    ap.add_argument('--chunk', type=int, default=256)
    ap.add_argument('--supersample', type=int, default=2)
    ap.add_argument('--around', help='only the chunks around x,z')
    ap.add_argument('--size', type=int, nargs=2, default=(2, 2),
                    metavar=('COLS', 'ROWS'),
                    help='how many chunks --around takes')
    ap.add_argument('--preview', type=float, default=4.0,
                    help='map.png\'s pixels a yalm')
    ap.add_argument('--jobs', type=int, default=os.cpu_count(),
                    help='chunks drawn at once')
    return ap.parse_args(argv)


def depth_image(depth):
    """Depths as 16 bits, and the nearest depth."""
    seen = np.isfinite(depth)
    if not seen.any():
        return np.zeros(depth.shape, np.uint16), 0.0
    near = float(depth[seen].min())
    steps = np.clip((depth - near) * DEPTH_STEPS + 1, 1, 65535)
    return np.where(seen, steps, 0).astype(np.uint16), near


# each worker's scene, made once
WORKER = {}


def floors_of(args):
    nav = read_nav(args.nav)
    if args.npcs:
        nav = reached(nav, npc_places(args.npcs, args.zone))
    return Floors(nav)


def start_worker(args):
    floors = floors_of(args)
    WORKER['scene'] = Scene(read_dump(args.dump), floors, args)
    WORKER['args'] = args


def draw_chunk(job):
    """Draws and saves one chunk: its cut map and its roof (what the
    cut took away). Returns its map.json entry and its roof's pixels.
    """
    col, row, origin = job
    args, scene = WORKER['args'], WORKER['scene']
    x0 = origin[0] + col * args.chunk
    y0 = origin[1] + row * args.chunk
    (img, depth), (whole, whole_depth), (floor, floor_depth) = scene.draw(
        x0, y0, args.chunk, args.chunk, args.supersample)
    roof = np.isfinite(whole_depth) & (
        (np.abs(whole_depth - np.where(np.isfinite(depth), depth, 1e9)) >
         ROOF_DEPTH) | (np.abs(whole - img).sum(axis=-1) > ROOF_COLOUR))
    stem = os.path.join(args.out, 'chunks', f'{col}_{row}')
    Image.fromarray(img.astype(np.uint8), 'RGB').save(stem + '.png')
    steps, near = depth_image(depth)
    Image.fromarray(steps).save(stem + '.depth.png')
    entry = {'col': col, 'row': row, 'near': round(near, 4)}
    np.savez_compressed(stem + '.floor.npz', colour=floor.astype(np.uint8),
                        depth=floor_depth.astype(np.float32))
    if roof.any():
        rgba = np.zeros(roof.shape + (4,), np.uint8)
        rgba[..., :3] = whole.astype(np.uint8)
        rgba[..., 3] = roof * 255
        Image.fromarray(rgba, 'RGBA').save(stem + '.roof.png')
        steps, entry['roof_near'] = depth_image(
            np.where(roof, whole_depth, np.inf))
        Image.fromarray(steps).save(stem + '.roof.depth.png')
    return entry, roof


def group_roofs(args, cells, roofs, entries):
    """Numbers each roof: pixels the cut took away that touch, across
    chunks, are one roof. Saves <col>_<row>.roof.id.png (16 bits, 0 for
    none). A roof under ROOF_MIN pixels goes back into the map. Returns
    how many roofs.
    """
    c0 = min(c for c, _ in cells)
    r0 = min(r for _, r in cells)
    cols = max(c for c, _ in cells) - c0 + 1
    rows = max(r for _, r in cells) - r0 + 1
    n = args.chunk
    whole = np.zeros((rows * n, cols * n), bool)
    for (col, row), roof in zip(cells, roofs):
        whole[(row - r0) * n:(row - r0 + 1) * n,
              (col - c0) * n:(col - c0 + 1) * n] = roof
    # small gaps (a beam, a pixel the cut kept) do not split a roof
    joined = scipy.ndimage.binary_closing(whole, iterations=ROOF_GAP)
    labels, _ = scipy.ndimage.label(joined)
    labels = np.where(whole, labels, 0)
    sizes = np.bincount(labels.ravel())
    sizes[0] = 0
    big = sizes >= ROOF_MIN
    # the roofs kept, numbered from 1
    number = np.zeros(len(sizes), np.uint16)
    number[big] = np.arange(1, big.sum() + 1)
    for (col, row), roof, entry in zip(cells, roofs, entries):
        if not roof.any():
            continue
        ids = labels[(row - r0) * n:(row - r0 + 1) * n,
                     (col - c0) * n:(col - c0 + 1) * n]
        stem = os.path.join(args.out, 'chunks', f'{col}_{row}')
        small = roof & ~big[ids]
        if small.any():
            keep_in_map(stem, entry, small)
        if (roof & big[ids]).any():
            Image.fromarray(number[ids]).save(stem + '.roof.id.png')
        else:
            for end in ('.roof.png', '.roof.depth.png'):
                os.remove(stem + end)
            del entry['roof_near']
    return int(big.sum())


def depths_of(path, near):
    steps = np.array(Image.open(path)).astype(np.float64)
    return np.where(steps > 0, near + (steps - 1) / DEPTH_STEPS, np.inf)


def keep_in_map(stem, entry, where):
    """Puts a chunk's roof pixels at where back into its map."""
    roof = np.array(Image.open(stem + '.roof.png'))
    img = np.array(Image.open(stem + '.png'))
    img[where] = roof[where, :3]
    Image.fromarray(img).save(stem + '.png')
    depth = depths_of(stem + '.depth.png', entry['near'])
    depth[where] = depths_of(stem + '.roof.depth.png',
                             entry['roof_near'])[where]
    steps, entry['near'] = depth_image(depth)
    Image.fromarray(steps).save(stem + '.depth.png')
    roof[where, 3] = 0
    Image.fromarray(roof).save(stem + '.roof.png')


def roof_over(args, basis, origin, entries):
    """For each floor square under a roof, the roof most of whose pixels
    stand over it: (x0, z0, grid of roof numbers, 0 for none).
    """
    keys, ids = [], []
    for e in entries:
        stem = os.path.join(args.out, 'chunks', f"{e['col']}_{e['row']}")
        if not os.path.exists(stem + '.roof.id.png'):
            continue
        number = np.array(Image.open(stem + '.roof.id.png'))
        depth = depths_of(stem + '.roof.depth.png', e['roof_near'])
        rows, cols = np.nonzero(number)
        p = places(args, basis, origin, e, rows, cols, depth[rows, cols])
        keys.append(np.floor(p[:, [0, 2]]).astype(np.int64))
        ids.append(number[rows, cols])
    if not keys:
        return 0, 0, np.zeros((1, 1), np.uint16)
    keys, ids = np.concatenate(keys), np.concatenate(ids)
    x0, z0 = keys.min(axis=0)
    w, h = keys.max(axis=0) - (x0, z0) + 1
    votes = {}
    for (x, z), n in zip(keys - (x0, z0), ids):
        votes.setdefault((x, z), {}).setdefault(int(n), 0)
        votes[(x, z)][int(n)] += 1
    grid = np.zeros((h, w), np.uint16)
    for (x, z), count in votes.items():
        grid[z, x] = max(count, key=count.get)
    return x0, z0, grid


def places(args, basis, origin, entry, rows, cols, depth):
    """The world places (n, 3) a chunk's pixels at their depths show:
    the camera has no perspective, so a pixel and its depth are one.
    """
    right, up, forward = basis
    sx = origin[0] + entry['col'] * args.chunk + cols + 0.5
    sy = origin[1] + entry['row'] * args.chunk + rows + 0.5
    return (np.outer(sx / args.scale, right) -
            np.outer(sy / args.scale, up) + np.outer(depth, forward))


def front_walls(args, basis, origin, entries):
    """Moves each map pixel that hides a floor under a roof into that
    roof, and puts the floor behind it in the map. Returns how many
    pixels moved.
    """
    x0, z0, grid = roof_over(args, basis, origin, entries)
    moved = 0
    for e in entries:
        stem = os.path.join(args.out, 'chunks', f"{e['col']}_{e['row']}")
        floor = np.load(stem + '.floor.npz')
        floor_rgb, floor_depth = floor['colour'], floor['depth']
        floor.close()
        os.remove(stem + '.floor.npz')
        depth = depths_of(stem + '.depth.png', e['near'])
        # a floor drawn black (an edge the floors' layer misses) would
        # leave a hole, so its wall stays
        hides = (np.isfinite(floor_depth) & np.isfinite(depth) &
                 (depth < floor_depth - HIDES_FLOOR) &
                 (depth > floor_depth - HIDES_AT_MOST) &
                 (floor_rgb.astype(int).sum(axis=-1) > FLOOR_SEEN))
        rows, cols = np.nonzero(hides)
        if not len(rows):
            continue
        p = places(args, basis, origin, e, rows, cols,
                   floor_depth[rows, cols])
        gx = np.floor(p[:, 0]).astype(np.int64) - x0
        gz = np.floor(p[:, 2]).astype(np.int64) - z0
        ok = (gx >= 0) & (gz >= 0) & (gx < grid.shape[1]) & \
            (gz < grid.shape[0])
        roof_of = np.zeros(len(rows), np.uint16)
        roof_of[ok] = grid[gz[ok], gx[ok]]
        n = args.chunk
        if os.path.exists(stem + '.roof.id.png'):
            number = np.array(Image.open(stem + '.roof.id.png'))
            rgba = np.array(Image.open(stem + '.roof.png'))
            roof_depth = depths_of(stem + '.roof.depth.png',
                                   e['roof_near'])
        else:
            number = np.zeros((n, n), np.uint16)
            rgba = np.zeros((n, n, 4), np.uint8)
            roof_depth = np.full((n, n), np.inf)
        # a pixel the roof already has for another roof stays as it is
        take = (roof_of > 0) & ((number[rows, cols] == 0) |
                                (number[rows, cols] == roof_of))
        rows, cols, roof_of = rows[take], cols[take], roof_of[take]
        if not len(rows):
            continue
        img = np.array(Image.open(stem + '.png'))
        empty = number[rows, cols] == 0
        er, ec = rows[empty], cols[empty]
        rgba[er, ec, :3] = img[er, ec]
        rgba[er, ec, 3] = 255
        roof_depth[er, ec] = depth[er, ec]
        number[rows, cols] = roof_of
        img[rows, cols] = floor_rgb[rows, cols]
        depth[rows, cols] = floor_depth[rows, cols]
        Image.fromarray(img).save(stem + '.png')
        steps, e['near'] = depth_image(depth)
        Image.fromarray(steps).save(stem + '.depth.png')
        Image.fromarray(rgba, 'RGBA').save(stem + '.roof.png')
        Image.fromarray(number).save(stem + '.roof.id.png')
        steps, e['roof_near'] = depth_image(roof_depth)
        Image.fromarray(steps).save(stem + '.roof.depth.png')
        moved += len(rows)
    return moved


def around(args, chunk_of):
    """The chunks --size around --around."""
    x, z = (float(v) for v in args.around.split(','))
    col, row = chunk_of(x, z)
    cw, ch = args.size
    return [(col + i - cw // 2, row + j - ch // 2)
            for j in range(ch) for i in range(cw)]


def main():
    args = parse_args()
    floors = floors_of(args)
    basis = sprite_nds.camera_basis(args.pitch, args.turn)
    right, up, _ = basis
    pixels = walk_pixels(floors, basis, args.scale)
    cells, origin = chunks_near(pixels, args.chunk,
                                int(MARGIN * args.scale))
    if args.around:
        def chunk_of(x, z):
            rows, cols = np.nonzero(floors.walkable)
            near = np.argmin((cols + floors.x0 - x) ** 2 +
                             (rows + floors.z0 - z) ** 2)
            p = np.array([x, np.nanmin(floors.levels[rows[near],
                                                     cols[near]]), z])
            return (int((p @ right * args.scale - origin[0]) // args.chunk),
                    int((-(p @ up) * args.scale - origin[1]) // args.chunk))
        cells = around(args, chunk_of)
    os.makedirs(os.path.join(args.out, 'chunks'), exist_ok=True)
    jobs = [(col, row, tuple(origin)) for col, row in cells]
    entries, roofs = [], []
    with multiprocessing.Pool(args.jobs, start_worker, (args,)) as pool:
        for i, (entry, roof) in enumerate(pool.imap(draw_chunk, jobs)):
            entries.append(entry)
            roofs.append(roof)
            print(f'chunk {i + 1}/{len(jobs)}', flush=True)
    count = group_roofs(args, cells, roofs, entries)
    walls = front_walls(args, basis, origin, entries)
    write_map(args, basis, origin, entries, count)
    print(f'{args.out}: {len(entries)} chunks, {count} roofs, '
          f'{walls} front wall pixels')


def write_map(args, basis, origin, entries, roofs):
    """map.json, and map.png from the chunks drawn."""
    right, up, forward = basis
    info = {'scale': args.scale, 'pitch': args.pitch, 'turn': args.turn,
            'cut': args.cut, 'chunk': args.chunk,
            'right': list(right), 'up': list(up), 'forward': list(forward),
            'origin': list(origin), 'depth_steps': DEPTH_STEPS,
            'roofs': roofs, 'chunks': entries}
    with open(os.path.join(args.out, 'map.json'), 'w',
              encoding='utf-8') as f:
        json.dump(info, f, indent=1)
    cols = [e['col'] for e in entries]
    rows = [e['row'] for e in entries]
    c0, r0 = min(cols), min(rows)
    size = round(args.chunk * args.preview / args.scale)
    bare = Image.new('RGB', ((max(cols) - c0 + 1) * size,
                             (max(rows) - r0 + 1) * size), SKY)
    roofed = bare.copy()
    for e in entries:
        stem = os.path.join(args.out, 'chunks', f"{e['col']}_{e['row']}")
        at = ((e['col'] - c0) * size, (e['row'] - r0) * size)
        img = Image.open(stem + '.png')
        bare.paste(img.resize((size, size), Image.BOX), at)
        if 'roof_near' in e:
            img = img.convert('RGBA')
            img.alpha_composite(Image.open(stem + '.roof.png'))
        roofed.paste(img.convert('RGB').resize((size, size), Image.BOX), at)
    bare.save(os.path.join(args.out, 'map.png'))
    roofed.save(os.path.join(args.out, 'map_roofs.png'))


if __name__ == '__main__':
    sys.exit(main())
