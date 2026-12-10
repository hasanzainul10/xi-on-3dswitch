"""Finds a zone's rooms for the NDS map: the places that are indoors.

  py -3.12 tools/rooms_nds.py <zone dump.xizd> <navmesh.nav> \\
      --npcs <npc_list.sql> --zone N --map <map folder> --out <folder>

The DS client shows the room the player is in as its own small map, as
tactics games do. This finds those rooms in the world, not on the
screen, so a room is the same wherever it is seen from.

A walkable square yalm (from tools/map_nds.py's Floors) is covered when
the zone's geometry is over it, between COVER_LOW and COVER_HIGH yalms
above its floor. It is enclosed when at least WALLS_AROUND of 8 rays at
chest height hit something within WALLS_REACH, the rule the client's
move_enclosed() uses. Squares that are both, and touch on the same level
with no wall between them, are one room. Each floor of a tower is a room
of its own.

A room's edge is mostly wall, with a door or two. Where more than
OPEN_MOST of its edge opens onto squares outside it, it is a covered
street or an arch, not a room. Rooms smaller than ROOM_MIN squares are
left out too.

Each room is then drawn on its own, from the map's camera: its floor,
what stands on it, and its walls up to ROOM_CUT yalms over its floor.
Its front walls are cut down to RIM, as a dollhouse is opened: a pixel
at the room's edge goes when looking past it, along the camera, lands on
the room's floor. Back walls stay whole. Nothing outside the room and
RING squares round it is drawn.

In <out>:

  rooms.json        each room's level, squares, bounding box in squares,
                    and its picture's place on the map (map pixels),
                    size and near depth
  rooms.png         the map with each room's squares tinted and numbered
  rooms_sheet.png   every room's picture
  rooms/<n>.png     room n's picture (RGBA, see-through where nothing is)
  rooms/<n>.depth.png  its depths, as tools/map_nds.py's chunks

Made from your own game files. Keep the output on your own machine.
"""
import argparse
import json
import os
import sys

import numpy as np
import scipy.ndimage
import scipy.sparse
import scipy.sparse.csgraph
from PIL import Image, ImageDraw

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import map_nds  # noqa: E402  pylint: disable=wrong-import-position

# the game's y grows downward: up is -y
COVER_LOW = 2.0
COVER_HIGH = 10.0
CHEST = 1.0
# walls are looked for at head height between squares, so a counter
# does not split a shop
HEAD = 1.6
WALLS_REACH = 12.0
WALLS_AROUND = 6
ROOM_MIN = 20
OPEN_MOST = 0.25
# triangles are sorted into buckets this many yalms a side
BUCKET = 4.0
# a room's picture: what is no higher than ROOM_CUT over its floor, and
# no farther than RING squares from it; its front walls up to RIM
ROOM_CUT = 3.0
RING = 2
RIM = 0.5
# the navmesh can float over the floor it stands for: the floor is
# looked for this far (yalms) under it
BELOW = 2.0
# a vertex colour darker than this (its brightest channel) is lit by
# the room's lamps in the game
DARK = 32


class Walls:
    """The zone's triangles, sorted into square buckets, for segment
    tests.
    """

    def __init__(self, tris):
        self.tris = tris
        lo = np.floor(tris[..., [0, 2]].min(axis=1) / BUCKET).astype(int)
        hi = np.floor(tris[..., [0, 2]].max(axis=1) / BUCKET).astype(int)
        self.buckets = {}
        for i, (a, b) in enumerate(zip(lo, hi)):
            for bx in range(a[0], b[0] + 1):
                for bz in range(a[1], b[1] + 1):
                    self.buckets.setdefault((bx, bz), []).append(i)

    def near(self, x, z, reach):
        """The triangles in the buckets within reach of (x, z)."""
        out = []
        for bx in range(int(np.floor((x - reach) / BUCKET)),
                        int(np.floor((x + reach) / BUCKET)) + 1):
            for bz in range(int(np.floor((z - reach) / BUCKET)),
                            int(np.floor((z + reach) / BUCKET)) + 1):
                out.extend(self.buckets.get((bx, bz), ()))
        return self.tris[np.unique(np.array(out, np.int64))]


def hits(tris, a, b):
    """For segments a -> b (m, 3), whether each crosses any of tris."""
    if len(tris) == 0:
        return np.zeros(len(a), bool)
    v0 = tris[:, 0]
    e1 = tris[:, 1] - v0
    e2 = tris[:, 2] - v0
    d = (b - a)[:, None, :]
    p = np.cross(d, e2[None])
    det = (e1[None] * p).sum(-1)
    ok = np.abs(det) > 1e-9
    inv = np.where(ok, 1 / np.where(ok, det, 1), 0)
    s = a[:, None, :] - v0[None]
    u = (s * p).sum(-1) * inv
    q = np.cross(s, e1[None])
    v = (d * q).sum(-1) * inv
    t = (e2[None] * q).sum(-1) * inv
    hit = ok & (u >= 0) & (v >= 0) & (u + v <= 1) & (t > 0) & (t < 1)
    return hit.any(axis=1)


def cells_of(floors):
    """Every walkable square's levels: rows (n, 4) of row, col, level
    index and the level's height.
    """
    out = []
    for row, col in np.argwhere(floors.walkable):
        for k, h in enumerate(floors.levels[row, col]):
            if not np.isnan(h):
                out.append((row, col, k, h))
    return np.array(out)


def middle(floors, row, col):
    return (floors.x0 + col + 0.5, floors.z0 + row + 0.5)


def look(floors, walls, cells):
    """Which cells are covered, and which enclosed."""
    covered = np.zeros(len(cells), bool)
    enclosed = np.zeros(len(cells), bool)
    half = np.sqrt(0.5)
    dirs = np.array([(1, 0), (0, 1), (-1, 0), (0, -1),
                     (half, half), (-half, half), (-half, -half),
                     (half, -half)])
    for i, (row, col, _, h) in enumerate(cells):
        x, z = middle(floors, row, col)
        up = hits(walls.near(x, z, 0), np.array([[x, h - COVER_LOW, z]]),
                  np.array([[x, h - COVER_HIGH, z]]))
        covered[i] = up[0]
        if not covered[i]:
            continue
        tris = walls.near(x, z, WALLS_REACH)
        a = np.tile([x, h - CHEST, z], (8, 1))
        b = a + np.c_[dirs[:, 0], np.zeros(8), dirs[:, 1]] * WALLS_REACH
        enclosed[i] = hits(tris, a, b).sum() >= WALLS_AROUND
    return covered, enclosed


def join(floors, walls, cells, inside):
    """Groups the inside cells into rooms: neighbours on one level with
    no wall between them. Returns each cell's room, -1 for none.
    """
    index = {(int(r), int(c), int(k)): i
             for i, (r, c, k, _) in enumerate(cells)}
    links, opens = [], np.zeros(len(cells))
    for i in np.nonzero(inside)[0]:
        r, c, _, h = cells[i]
        r, c = int(r), int(c)
        for dr, dc in ((1, 0), (0, 1), (-1, 0), (0, -1)):
            for k in range(map_nds.LEVELS):
                j = index.get((r + dr, c + dc, k))
                if j is None or abs(cells[j, 3] - h) >= map_nds.SAME_LEVEL:
                    continue
                x0, z0 = middle(floors, r, c)
                x1, z1 = middle(floors, r + dr, c + dc)
                a = np.array([[x0, h - HEAD, z0]])
                b = np.array([[x1, cells[j, 3] - HEAD, z1]])
                if hits(walls.near(x0, z0, 1), a, b)[0]:
                    continue
                if inside[j]:
                    links.append((i, j))
                else:
                    opens[i] += 1
    n = len(cells)
    links = np.array(links, np.int64).reshape(-1, 2)
    graph = scipy.sparse.coo_matrix(
        (np.ones(len(links)), (links[:, 0], links[:, 1])), shape=(n, n))
    _, label = scipy.sparse.csgraph.connected_components(graph,
                                                         directed=False)
    label = np.where(inside, label, -1)
    # each cell's sides that are not a way into its own room
    edge = 4 - np.bincount(links[:, 0], minlength=n)
    room = np.full(n, -1)
    count = 0
    for lab in np.unique(label[label >= 0]):
        mine = label == lab
        if mine.sum() < ROOM_MIN:
            continue
        if opens[mine].sum() > OPEN_MOST * max(edge[mine].sum(), 1):
            continue
        room[mine] = count
        count += 1
    return room


def find_rooms(tris, floors):
    """The zone's rooms: a list of dicts with each room's level (the
    game's y, its median), squares [(x, z)...] and box [x0, z0, x1, z1]
    in whole yalms.
    """
    walls = Walls(tris)
    cells = cells_of(floors)
    covered, enclosed = look(floors, walls, cells)
    room = join(floors, walls, cells, covered & enclosed)
    rooms = []
    for n in range(room.max() + 1 if len(room) else 0):
        mine = cells[room == n]
        xs = (floors.x0 + mine[:, 1]).astype(int)
        zs = (floors.z0 + mine[:, 0]).astype(int)
        rooms.append({'level': float(np.median(mine[:, 3])),
                      'squares': [[int(x), int(z)] for x, z in zip(xs, zs)],
                      'box': [int(xs.min()), int(zs.min()),
                              int(xs.max()) + 1, int(zs.max()) + 1]})
    print(f'{len(cells)} squares, {covered.sum()} covered, '
          f'{(covered & enclosed).sum()} enclosed, {len(rooms)} rooms')
    return rooms


def preview(rooms, folder, path):
    """The map's map_roofs.png with each room's squares drawn over it."""
    with open(os.path.join(folder, 'map.json'), encoding='utf-8') as f:
        info = json.load(f)
    img = Image.open(os.path.join(folder, 'map.png')).convert('RGBA')
    c0 = min(e['col'] for e in info['chunks'])
    r0 = min(e['row'] for e in info['chunks'])
    cols = max(e['col'] for e in info['chunks']) - c0 + 1
    per = img.width / (cols * info['chunk'])
    img = img.resize((img.width * 2, img.height * 2), Image.NEAREST)
    per *= 2
    right, up = np.array(info['right']), np.array(info['up'])
    scale = info['scale']

    def at(p):
        x = p @ right * scale - info['origin'][0] - c0 * info['chunk']
        y = -(p @ up) * scale - info['origin'][1] - r0 * info['chunk']
        return x * per, y * per

    over = Image.new('RGBA', img.size)
    draw = ImageDraw.Draw(over)
    rng = np.random.default_rng(1)
    for n, r in enumerate(rooms):
        colour = tuple(int(v) for v in rng.integers(80, 255, 3))
        for x, z in r['squares']:
            quad = [at(np.array([x + dx, r['level'], z + dz]))
                    for dx, dz in ((0, 0), (1, 0), (1, 1), (0, 1))]
            draw.polygon(quad, fill=colour + (110,))
        mx, mz = np.mean(r['squares'], axis=0) + 0.5
        draw.text(at(np.array([mx, r['level'], mz])), str(n + 1),
                  fill=(255, 255, 255, 255), stroke_width=2,
                  stroke_fill=(0, 0, 0, 255))
    img.alpha_composite(over)
    img.convert('RGB').save(path)


class Footprint:
    """A room's squares as grids: its floor, the floor less its edge,
    the floor with RING squares round it, and each square's floor
    height (outside the room, the nearest square's).
    """

    def __init__(self, room, floors):
        sq = np.array(room['squares'])
        self.x0, self.z0 = sq.min(axis=0) - RING - 1
        w, h = sq.max(axis=0) - (self.x0, self.z0) + RING + 2
        self.floor = np.zeros((h, w), bool)
        self.floor[sq[:, 1] - self.z0, sq[:, 0] - self.x0] = True
        self.inner = scipy.ndimage.binary_erosion(self.floor)
        self.near = scipy.ndimage.binary_dilation(self.floor,
                                                  iterations=RING)
        self.level = np.full((h, w), room['level'])
        for x, z in sq:
            lv = floors.levels[z - int(floors.z0), x - int(floors.x0)]
            lv = lv[~np.isnan(lv)]
            if len(lv):
                self.level[z - self.z0, x - self.x0] = \
                    lv[np.argmin(np.abs(lv - room['level']))]
        _, (rows, cols) = scipy.ndimage.distance_transform_edt(
            ~self.floor, return_indices=True)
        self.level = self.level[rows, cols]

    def level_at(self, x, z):
        col = np.clip(np.floor(x - self.x0).astype(int), 0,
                      self.level.shape[1] - 1)
        row = np.clip(np.floor(z - self.z0).astype(int), 0,
                      self.level.shape[0] - 1)
        return self.level[row, col]

    def at(self, grid, x, z):
        col = np.floor(x - self.x0).astype(int)
        row = np.floor(z - self.z0).astype(int)
        ok = ((col >= 0) & (row >= 0) & (col < grid.shape[1]) &
              (row < grid.shape[0]))
        return ok & grid[np.where(ok, row, 0), np.where(ok, col, 0)]


class RoomScene(map_nds.Scene):
    """One room's triangles, drawn as a dollhouse: see the module's
    docstring.
    """

    LAYERS = 1

    def __init__(self, zone, floors, args, room):
        super().__init__(zone, floors, args)
        # inside, the game lights dark corners with the room's lamps:
        # they take the room's usual light instead
        rgb = self.colours[..., :3]
        dark = rgb.max(axis=-1) < DARK
        if (~dark).any():
            rgb[dark] = np.median(rgb[~dark], axis=0)
            self.unlit[:] = False
        self.cut = room.get('cut', ROOM_CUT)
        self.rim = room.get('rim', RIM)
        self.foot = Footprint(room, floors)

    def masks(self, inside, place):
        x, y, z = place[..., 0], place[..., 1], place[..., 2]
        above = self.foot.level_at(x, z) - y
        keep = (inside & self.foot.at(self.foot.near, x, z) &
                (above <= self.cut) & (above >= -BELOW))
        forward = self.basis[2]
        t = above / forward[1]
        hides = self.foot.at(self.foot.floor, x + t * forward[0],
                             z + t * forward[2])
        front = (~self.foot.at(self.foot.inner, x, z) & hides &
                 (above > self.rim))
        return (keep & ~front,)


def draw_room(zone, floors, info, room, supersample):
    """Draws a room. Returns its picture (RGBA), depths (as
    tools/map_nds.py's chunks), its place on the map and its near depth.
    """
    view = argparse.Namespace(scale=info['scale'], pitch=info['pitch'],
                              turn=info['turn'], cut=ROOM_CUT)
    x0, z0, x1, z1 = room['box']
    x0, z0, x1, z1 = x0 - RING - 1, z0 - RING - 1, x1 + RING + 1, z1 + RING + 1
    xz = zone[0][..., [0, 2]]
    near = ((xz[..., 0].max(1) >= x0) & (xz[..., 0].min(1) <= x1) &
            (xz[..., 1].max(1) >= z0) & (xz[..., 1].min(1) <= z1))
    part = tuple(a[near] for a in zone[:5]) + (zone[5],)
    scene = RoomScene(part, floors, view, room)
    lv = room['level']
    box = np.array([[x, lv - dy, z] for x in (x0, x1) for z in (z0, z1)
                    for dy in (-1.0, scene.cut)])
    right, up, _ = scene.basis
    sx = box @ right * info['scale']
    sy = -(box @ up) * info['scale']
    left, top = int(np.floor(sx.min())), int(np.floor(sy.min()))
    w, h = int(np.ceil(sx.max())) - left, int(np.ceil(sy.max())) - top
    (colour, depth), = scene.draw(left, top, w, h, supersample)
    seen = np.isfinite(depth)
    rgba = np.zeros((h, w, 4), np.uint8)
    rgba[..., :3] = colour.astype(np.uint8)
    rgba[..., 3] = seen * 255
    ys, xs = np.nonzero(seen)
    if len(xs):
        crop = (xs.min(), ys.min(), xs.max() + 1, ys.max() + 1)
    else:
        crop = (0, 0, 1, 1)
    rgba = rgba[crop[1]:crop[3], crop[0]:crop[2]]
    steps, near_depth = map_nds.depth_image(
        depth[crop[1]:crop[3], crop[0]:crop[2]])
    at = [left + int(crop[0]) - int(info['origin'][0]),
          top + int(crop[1]) - int(info['origin'][1])]
    return rgba, steps, at, near_depth


def draw_rooms(args, rooms, floors):
    """Draws every room into <out>/rooms, and the contact sheet."""
    with open(os.path.join(args.map, 'map.json'), encoding='utf-8') as f:
        info = json.load(f)
    zone = map_nds.read_dump(args.dump)
    folder = os.path.join(args.out, 'rooms')
    os.makedirs(folder, exist_ok=True)
    pictures = []
    for n, room in enumerate(rooms):
        if args.room and n + 1 != args.room:
            continue
        rgba, steps, at, near = draw_room(zone, floors, info, room,
                                          args.supersample)
        Image.fromarray(rgba, 'RGBA').save(os.path.join(folder,
                                                        f'{n + 1}.png'))
        Image.fromarray(steps).save(os.path.join(folder,
                                                 f'{n + 1}.depth.png'))
        room.update(at=at, size=[rgba.shape[1], rgba.shape[0]],
                    near=round(near, 4))
        pictures.append((n + 1, rgba))
        print(f'room {n + 1}: {rgba.shape[1]} x {rgba.shape[0]} pixels',
              flush=True)
    sheet(pictures, os.path.join(args.out, 'rooms_sheet.png'))


def sheet(pictures, path):
    """The rooms' pictures side by side on grey, numbered."""
    if not pictures:
        return
    per_row = 4
    cell_w = max(p.shape[1] for _, p in pictures) + 8
    cell_h = max(p.shape[0] for _, p in pictures) + 24
    rows = -(-len(pictures) // per_row)
    out = Image.new('RGB', (cell_w * min(per_row, len(pictures)),
                            cell_h * rows), (40, 40, 48))
    draw = ImageDraw.Draw(out)
    for i, (n, rgba) in enumerate(pictures):
        x, y = (i % per_row) * cell_w + 4, (i // per_row) * cell_h + 20
        img = Image.fromarray(rgba, 'RGBA')
        out.paste(img, (x, y), img)
        draw.text((x, y - 16), f'room {n}', fill=(255, 255, 255))
    out.save(path)


def parse_args(argv=None):
    p = argparse.ArgumentParser(description=__doc__.split('\n')[0])
    p.add_argument('dump')
    p.add_argument('nav')
    p.add_argument('--npcs')
    p.add_argument('--zone', type=int)
    p.add_argument('--map', help='a map folder from tools/map_nds.py')
    p.add_argument('--out', required=True)
    p.add_argument('--again', action='store_true',
                   help="use <out>/rooms.json's rooms, not find them")
    p.add_argument('--room', type=int, help='draw only room N')
    p.add_argument('--supersample', type=int, default=2)
    return p.parse_args(argv)


def main():
    args = parse_args()
    nav = map_nds.read_nav(args.nav)
    if args.npcs:
        nav = map_nds.reached(nav, map_nds.npc_places(args.npcs, args.zone))
    floors = map_nds.Floors(nav)
    found = os.path.join(args.out, 'rooms.json')
    if args.again:
        with open(found, encoding='utf-8') as f:
            rooms = json.load(f)
    else:
        tris, _, _, _, mats, _ = map_nds.read_dump(args.dump)
        rooms = find_rooms(tris[mats != map_nds.BLENDED], floors)
    os.makedirs(args.out, exist_ok=True)
    if args.map:
        preview(rooms, args.map, os.path.join(args.out, 'rooms.png'))
        draw_rooms(args, rooms, floors)
    with open(found, 'w', encoding='utf-8') as f:
        json.dump(rooms, f)
    for n, r in enumerate(rooms):
        print(f"room {n + 1}: {len(r['squares'])} squares at "
              f"{r['level']:.1f}, box {r['box']}")


if __name__ == '__main__':
    sys.exit(main())
