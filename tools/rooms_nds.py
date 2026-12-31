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

Last, a room takes the covered squares just past its edge that no room
has, wall or not: the corners of a round wall, whose middles the wall
cuts off. Its doors are the ways from its squares to squares outside it.

Each room is then drawn on its own, from the map's camera: its floor,
what stands on it, and its walls up to ROOM_CUT yalms over its floor.
Its front walls are cut down to RIM, as a dollhouse is opened: a pixel
at the room's edge goes when looking past it, along the camera, lands on
the room's floor. Back walls stay whole. Nothing outside the room and
RING squares round it is drawn. Front walls beside a door, from SPAN to
DOOR yalms from its middle, stay whole as posts, so a door keeps its
shape and the way through it stays open.

Rooms are tuned by hand in tools/rooms/<zone>.json, keyed by a room's
middle square "x,z" (the mean of its squares, rounded; within 3 squares
counts): "drop": true leaves a room out, "cut" and "rim" (yalms)
change its heights, and "join": ["x,z", ...] makes the rooms there part
of it (a hall and its wings). "hide": [[x0, z0, x1, z1], ...] leaves
what stands in those boxes (yalms) out of its picture.

In <out>:

  rooms_found.json  the rooms as found, before tools/rooms/<zone>.json
  rooms.json        each room's level, squares, bounding box in squares,
                    doors (the middles of its ways out, in yalms),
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
import scipy.spatial
from PIL import Image, ImageDraw

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import gpu_map  # noqa: E402  pylint: disable=wrong-import-position
import gpu_raster  # noqa: E402  pylint: disable=wrong-import-position
import map_nds  # noqa: E402  pylint: disable=wrong-import-position

# the game's y grows downward: up is -y
COVER_LOW = 2.0
COVER_HIGH = 10.0
CHEST = 1.0
# walls between squares are looked for at knee and head height: a way
# open at either is a way
KNEE = 0.8
HEAD = 1.6
# how many squares a room grows into the covered squares round it
GROW = 2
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
SPAN = 0.5
DOOR = 1.5
# the navmesh can float over the floor it stands for: the floor is
# looked for this far (yalms) under it
BELOW = 2.0
# outside the room's floor, nothing more than this (yalms) under it
OUTSIDE_BELOW = 0.3
# walls this far (squares) past the floor's edge are the room's
WALLS_OUT = 1.5
# a triangle is flat when its normal is this near to up, and a wall
# when this far from it
FLAT = 0.95
UPRIGHT = 0.3
# how much the room's outline is smoothed (squares)
SMOOTH = 1.0
# the cut walls' tops, this deep (yalms), are lit this much more
CAP = 0.12
CAP_LIGHT = 1.35
# the colour of what is cut through and hollow, in a room with no wall
# tops
SOLID = (34, 33, 36)
# a loose piece smaller than this share of the room's largest goes
PIECE = 0.02
# gaps this many pixels wide count as closed
GAP = 4
# a vertex colour darker than this (its brightest channel) is lit by
# the room's lamps in the game
DARK = 32
# how much of the room's usual light the darkest corners take
LIFT = 0.6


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


def covered_of(floors, walls, cells, gpu):
    """Which cells are covered: on the GPU, all at once, when gpu."""
    if gpu:
        grid = gpu_map.covered(walls.tris, floors.levels,
                               (floors.x0, floors.z0), COVER_LOW,
                               COVER_HIGH)
        rows, cols, ks = (cells[:, i].astype(int) for i in range(3))
        return grid[rows, cols, ks]
    covered = np.zeros(len(cells), bool)
    for i, (row, col, _, h) in enumerate(cells):
        x, z = middle(floors, row, col)
        covered[i] = hits(walls.near(x, z, 0),
                          np.array([[x, h - COVER_LOW, z]]),
                          np.array([[x, h - COVER_HIGH, z]]))[0]
    return covered


def look(floors, walls, cells, segments=None):
    """Which cells are covered, and which enclosed. segments
    (gpu_map.Segments) tests on the GPU, None on the CPU.
    """
    covered = covered_of(floors, walls, cells, segments is not None)
    enclosed = np.zeros(len(cells), bool)
    half = np.sqrt(0.5)
    dirs = np.array([(1, 0), (0, 1), (-1, 0), (0, -1),
                     (half, half), (-half, half), (-half, -half),
                     (half, -half)])
    ways = np.c_[dirs[:, 0], np.zeros(8), dirs[:, 1]] * WALLS_REACH
    inside = np.nonzero(covered)[0]
    starts = np.c_[floors.x0 + cells[inside, 1] + 0.5,
                   cells[inside, 3] - CHEST,
                   floors.z0 + cells[inside, 0] + 0.5]
    if segments is not None:
        a = np.repeat(starts, 8, axis=0)
        b = a + np.tile(ways, (len(inside), 1))
        count = segments.hits(a, b).reshape(-1, 8).sum(axis=1)
        enclosed[inside] = count >= WALLS_AROUND
        return covered, enclosed
    for i, a in zip(inside, starts):
        tris = walls.near(a[0], a[2], WALLS_REACH)
        a = np.tile(a, (8, 1))
        enclosed[i] = hits(tris, a, a + ways).sum() >= WALLS_AROUND
    return covered, enclosed


def passable(floors, walls, cells, i, j):
    """Whether one can walk from cell i to its neighbour j: no wall
    between them at knee or at head height. A lintel over a doorway
    stops only the one, a counter only the other.
    """
    r, c, _, h = cells[i]
    r2, c2, _, h2 = cells[j]
    x0, z0 = middle(floors, int(r), int(c))
    x1, z1 = middle(floors, int(r2), int(c2))
    tris = walls.near(x0, z0, 1)
    for up in (KNEE, HEAD):
        if not hits(tris, np.array([[x0, h - up, z0]]),
                    np.array([[x1, h2 - up, z1]]))[0]:
            return True
    return False


def links_of(floors, walls, cells, covered, segments=None):
    """The ways (i, j) from each covered cell to its neighbours on one
    level, covered or not. segments as look()'s.
    """
    index = {(int(r), int(c), int(k)): i
             for i, (r, c, k, _) in enumerate(cells)}
    pairs = []
    for i in np.nonzero(covered)[0]:
        r, c = int(cells[i, 0]), int(cells[i, 1])
        for dr, dc in ((1, 0), (0, 1), (-1, 0), (0, -1)):
            for k in range(map_nds.LEVELS):
                j = index.get((r + dr, c + dc, k))
                if (j is not None and
                        abs(cells[j, 3] - cells[i, 3]) <
                        map_nds.SAME_LEVEL):
                    pairs.append((i, j))
    pairs = np.array(pairs, np.int64).reshape(-1, 2)
    if segments is None:
        keep = [passable(floors, walls, cells, i, j) for i, j in pairs]
        return pairs[np.array(keep, bool)] if len(pairs) else pairs
    i, j = pairs[:, 0], pairs[:, 1]
    # a wall at both heights blocks the way
    blocked = np.ones(len(pairs), bool)
    for up in (KNEE, HEAD):
        a = np.c_[floors.x0 + cells[i, 1] + 0.5, cells[i, 3] - up,
                  floors.z0 + cells[i, 0] + 0.5]
        b = np.c_[floors.x0 + cells[j, 1] + 0.5, cells[j, 3] - up,
                  floors.z0 + cells[j, 0] + 0.5]
        blocked &= segments.hits(a, b)
    return pairs[~blocked]


def join(floors, walls, cells, covered, enclosed, segments=None):
    """Groups the cells that are covered and enclosed into rooms:
    neighbours on one level with no wall between them. Each room then
    grows GROW steps into covered cells it opens onto: a nook, or the
    squares by a wall that miss the enclosed test. Returns each cell's
    room, -1 for none, and the links.
    """
    inside = covered & enclosed
    links = links_of(floors, walls, cells, covered, segments)
    n = len(cells)
    both = inside[links[:, 0]] & inside[links[:, 1]]
    graph = scipy.sparse.coo_matrix(
        (np.ones(both.sum()), (links[both, 0], links[both, 1])),
        shape=(n, n))
    _, label = scipy.sparse.csgraph.connected_components(graph,
                                                         directed=False)
    label = np.where(inside, label, -1)
    # each cell's ways out of the inside, and its sides that are not a
    # way into it
    out = inside[links[:, 0]] & ~inside[links[:, 1]]
    opens = np.bincount(links[out, 0], minlength=n)
    edge = 4 - np.bincount(links[both, 0], minlength=n)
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
    room = grow(room, links[covered[links[:, 1]]])
    return take_edge(floors, cells, covered, room), links


def take_edge(floors, cells, covered, room):
    """Gives each room the covered cells beside it, on its level, that
    no room has, through walls too.
    """
    index = {(int(r), int(c), int(k)): i
             for i, (r, c, k, _) in enumerate(cells)}
    out = room.copy()
    for i in np.nonzero(room >= 0)[0]:
        r, c = int(cells[i, 0]), int(cells[i, 1])
        for dr, dc in ((1, 0), (0, 1), (-1, 0), (0, -1)):
            for k in range(map_nds.LEVELS):
                j = index.get((r + dr, c + dc, k))
                if (j is not None and covered[j] and out[j] < 0 and
                        abs(cells[j, 3] - cells[i, 3]) <
                        map_nds.SAME_LEVEL):
                    out[j] = room[i]
    return out


def grow(room, links):
    """Lets each room take, GROW steps out along links, the cells no
    room has.
    """
    for _ in range(GROW):
        take = (room[links[:, 0]] >= 0) & (room[links[:, 1]] < 0)
        room[links[take, 1]] = room[links[take, 0]]
    return room


def find_rooms(tris, floors, gpu=False):
    """The zone's rooms: a list of dicts with each room's level (the
    game's y, its median), squares [(x, z)...] and box [x0, z0, x1, z1]
    in whole yalms.
    """
    walls = Walls(tris)
    cells = cells_of(floors)
    segments = gpu_map.Segments(tris, BUCKET) if gpu else None
    covered, enclosed = look(floors, walls, cells, segments)
    room, links = join(floors, walls, cells, covered, enclosed, segments)
    way = links[room[links[:, 1]] != room[links[:, 0]]]
    rooms = []
    for n in range(room.max() + 1 if len(room) else 0):
        mine = cells[room == n]
        xs = (floors.x0 + mine[:, 1]).astype(int)
        zs = (floors.z0 + mine[:, 0]).astype(int)
        ends = way[room[way[:, 0]] == n]
        doors = [middle(floors, (cells[i, 0] + cells[j, 0]) / 2,
                        (cells[i, 1] + cells[j, 1]) / 2) for i, j in ends]
        rooms.append({'level': float(np.median(mine[:, 3])),
                      'squares': [[int(x), int(z)] for x, z in zip(xs, zs)],
                      'doors': [[round(float(x), 1), round(float(z), 1)]
                                for x, z in doors],
                      'box': [int(xs.min()), int(zs.min()),
                              int(xs.max()) + 1, int(zs.max()) + 1]})
    print(f'{len(cells)} squares, {covered.sum()} covered, '
          f'{(covered & enclosed).sum()} enclosed, {len(rooms)} rooms')
    return rooms


def middle_of(room):
    return np.round(np.mean(room['squares'], axis=0)).astype(int)


def tune(rooms, path):
    """Applies tools/rooms/<zone>.json to the rooms, and leaves out
    those it drops.
    """
    if not os.path.exists(path):
        return rooms
    with open(path, encoding='utf-8') as f:
        wanted = json.load(f)

    def room_at(key):
        at = np.array([int(v) for v in key.split(',')])
        for room in rooms:
            if np.abs(at - middle_of(room)).max() <= 3:
                return room
        return None

    for key, change in wanted.items():
        room = room_at(key)
        if room is None:
            print(f'{path}: no room at {key}')
            continue
        room.update({k: v for k, v in change.items()
                     if k in ('drop', 'cut', 'rim', 'hide')})
        for other in map(room_at, change.get('join', [])):
            if other is not None and other is not room:
                merge(room, other)
    kept = [r for r in rooms if not r.get('drop')]
    print(f'{path}: {len(rooms) - len(kept)} rooms left out')
    return kept


def merge(room, other):
    """Makes other part of room. Doors between the two go."""
    squares = room['squares'] + other['squares']
    mine = set(map(tuple, squares))

    def between(door):
        x, z = door
        sides = [(int(np.floor(x + dx)), int(np.floor(z + dz)))
                 for dx, dz in ((-0.5, 0), (0.5, 0), (0, -0.5), (0, 0.5))
                 if (x + dx) % 1 and (z + dz) % 1]
        return all(side in mine for side in sides)

    doors = [d for d in room.get('doors', []) + other.get('doors', [])
             if not between(d)]
    room.update(squares=squares, doors=list(map(list, {tuple(d)
                                                      for d in doors})))
    xs, zs = np.array(squares).T
    room['box'] = [int(xs.min()), int(zs.min()), int(xs.max()) + 1,
                   int(zs.max()) + 1]
    other['drop'] = True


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
    """A room's squares as a smooth field: how far (squares) a place is
    inside the room's edge, less than 0 outside it. Tests on it give
    straight and round edges, not the squares' stair steps. Also each
    square's floor height (outside the room, the nearest square's).
    """

    cval = -RING - 2

    def __init__(self, room, floors):
        sq = np.array(room['squares'])
        self.x0, self.z0 = sq.min(axis=0) - RING - 2
        w, h = sq.max(axis=0) - (self.x0, self.z0) + RING + 3
        floor = np.zeros((h, w), bool)
        floor[sq[:, 1] - self.z0, sq[:, 0] - self.x0] = True
        # what the room walks round (a counter, a back room) is in it
        floor = scipy.ndimage.binary_fill_holes(floor)
        inside = scipy.ndimage.distance_transform_edt(floor)
        outside = scipy.ndimage.distance_transform_edt(~floor)
        self.field = scipy.ndimage.gaussian_filter(inside - outside,
                                                   SMOOTH)
        self.level = np.full((h, w), room['level'])
        for x, z in sq:
            lv = floors.levels[z - int(floors.z0), x - int(floors.x0)]
            lv = lv[~np.isnan(lv)]
            if len(lv):
                self.level[z - self.z0, x - self.x0] = \
                    lv[np.argmin(np.abs(lv - room['level']))]
        _, (rows, cols) = scipy.ndimage.distance_transform_edt(
            ~floor, return_indices=True)
        self.level = self.level[rows, cols]

    def level_at(self, x, z):
        col = np.clip(np.floor(x - self.x0).astype(int), 0,
                      self.level.shape[1] - 1)
        row = np.clip(np.floor(z - self.z0).astype(int), 0,
                      self.level.shape[0] - 1)
        return self.level[row, col]

    def inside(self, x, z):
        """How far inside the edge places are, between squares' middles
        as a straight line.
        """
        return scipy.ndimage.map_coordinates(
            self.field, [z - self.z0 - 0.5, x - self.x0 - 0.5], order=1,
            mode='constant', cval=self.cval)


class RoomScene(map_nds.Scene):
    """One room's triangles, drawn as a dollhouse: see the module's
    docstring. The second layer holds the tops of the walls the cut
    and the rim leave, which draw_room() lights as caps.
    """

    LAYERS = 2

    def __init__(self, zone, floors, args, room):
        super().__init__(zone, floors, args)
        # inside, the game lights dark corners with the room's lamps:
        # they take part of the room's usual light
        rgb = self.colours[..., :3]
        dark = rgb.max(axis=-1) < DARK
        if (~dark).any():
            rgb[:] = np.maximum(rgb, LIFT * np.median(rgb[~dark], axis=0))
            self.unlit[:] = False
        edge1 = self.corners[:, 1] - self.corners[:, 0]
        edge2 = self.corners[:, 2] - self.corners[:, 0]
        normal = np.cross(edge1, edge2)
        size = np.linalg.norm(normal, axis=1)
        self.upright = np.abs(normal[:, 1]) < UPRIGHT * size
        self.flat = np.abs(normal[:, 1]) > FLAT * size
        self.now = 0
        self.cut = room.get('cut', ROOM_CUT)
        self.rim = room.get('rim', RIM)
        self.foot = Footprint(room, floors)
        self.hide = room.get('hide', [])
        doors = np.array(room.get('doors', []), float).reshape(-1, 2)
        self.door_points = doors
        self.doors = scipy.spatial.cKDTree(doors) if len(doors) else None

    def triangle(self, t, x, y, layers):
        self.now = t
        super().triangle(t, x, y, layers)

    def masks(self, inside, place):
        x, y, z = place[..., 0], place[..., 1], place[..., 2]
        above = self.foot.level_at(x, z) - y
        depth = self.foot.inside(x, z)
        # past the floor's edge only walls and their flat tops, and not
        # below the floor: a sloped roof or a beam there is outside
        if self.upright[self.now]:
            near = (depth > -WALLS_OUT) & (above >= -OUTSIDE_BELOW)
        elif self.flat[self.now]:
            near = (depth > -1) & ((depth > 0) | (above >= -OUTSIDE_BELOW))
        else:
            near = depth > 0
        keep = inside & near & (above <= self.cut) & (above >= -BELOW)
        for x0, z0, x1, z1 in self.hide:
            keep &= ~((x >= x0) & (x < x1) & (z >= z0) & (z < z1))
        forward = self.basis[2]
        t = above / forward[1]
        hides = self.foot.inside(x + t * forward[0], z + t * forward[2]) > 0
        if self.doors is not None:
            gap, _ = self.doors.query(np.stack([x, z], -1),
                                      distance_upper_bound=DOOR)
            hides &= ~((gap >= SPAN) & np.isfinite(gap))
        front = (depth < 1) & hides & (above > self.rim)
        keep &= ~front
        top = np.where((depth < 1) & hides, self.rim, self.cut)
        return keep, keep & (above > top - CAP)


def draw_room(zone, floors, info, room, supersample, gpu=None):
    """Draws a room, on the GPU when gpu is a dict for gpu_map's shared
    state. Returns its picture (RGBA), depths (as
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
    colour, depth, cap = fine(scene, left, top, w, h, supersample, gpu)
    seen = np.isfinite(depth)
    # pieces cut loose from the room go
    pieces, count = scipy.ndimage.label(seen)
    if count:
        sizes = np.bincount(pieces.ravel())
        sizes[0] = 0
        seen &= sizes[pieces] >= PIECE * sizes.max()
    # what the room closes round, or nearly (GAP pixels), where nothing
    # was drawn (inside a hollow wall, a crack) is solid: it shows as
    # cut through, the colour of the room's wall tops
    closed = scipy.ndimage.binary_closing(seen, iterations=GAP)
    solid = scipy.ndimage.binary_fill_holes(closed) & ~seen
    depth = np.where(seen, depth, np.inf)
    depth = np.where(solid, scipy.ndimage.grey_erosion(
        np.where(seen, depth, 1e9), size=5), depth)
    tops = cap & seen
    colour[solid] = np.median(colour[tops], axis=0) if tops.any() else SOLID
    cap |= solid
    seen |= solid
    colour = np.where(cap[..., None], colour * CAP_LIGHT, colour)
    rgba = np.zeros((h, w, 4), np.uint8)
    rgba[..., :3] = np.clip(colour, 0, 255).astype(np.uint8)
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


def fine(scene, left, top, w, h, k, gpu=None):
    """Draws k times as fine and shrinks, a pixel taking the colour of
    the fine pixels drawn in it, not the sky's. A pixel is drawn where
    half its fine ones are, and is a cap where half its drawn ones are.
    Returns colours (h, w, 3), depths (inf where nothing is) and caps.
    A room with more doors than the GPU's program holds is drawn here.
    """
    if gpu is not None and (~scene.unlit).any() and \
            gpu_map.room_fits(scene.hide, scene.door_points):
        drawn = gpu_map.MapScene(scene, k, (
            map_nds.ALPHA_TEST, map_nds.BLENDED, map_nds.ALPHA_REF,
            map_nds.SKY, RoomScene.LAYERS), gpu)
        drawn.room(scene.foot, (scene.cut, scene.rim, CAP, WALLS_OUT,
                                OUTSIDE_BELOW, BELOW, scene.hide,
                                scene.door_points, DOOR, SPAN))
        (colour, depth), (_, cap_depth) = drawn.draw_fine(left, top, w, h)
        drawn.release()
    else:
        scene.sx, scene.sy = scene.sx * k, scene.sy * k
        (colour, depth), (_, cap_depth) = scene.draw(left * k, top * k,
                                                     w * k, h * k, 1)
        scene.sx, scene.sy = scene.sx / k, scene.sy / k
    seen = np.isfinite(depth)
    cap = seen & (cap_depth <= depth + 1e-6)

    def blocks(a):
        return a.reshape(h, k, w, k, *a.shape[2:])

    count = blocks(seen).sum(axis=(1, 3))
    total = (blocks(colour) * blocks(seen)[..., None]).sum(axis=(1, 3))
    colour = total / np.maximum(count, 1)[..., None]
    near = blocks(np.where(seen, depth, np.inf)).min(axis=(1, 3))
    drawn = count * 2 >= k * k
    caps = blocks(cap).sum(axis=(1, 3)) * 2 >= np.maximum(count, 1)
    return colour, np.where(drawn, near, np.inf), drawn & caps


def draw_rooms(args, rooms, floors):
    """Draws every room into <out>/rooms, and the contact sheet."""
    with open(os.path.join(args.map, 'map.json'), encoding='utf-8') as f:
        info = json.load(f)
    zone = map_nds.read_dump(args.dump)
    gpu = {} if not args.cpu and gpu_raster.available() else None
    folder = os.path.join(args.out, 'rooms')
    os.makedirs(folder, exist_ok=True)
    pictures = []
    for n, room in enumerate(rooms):
        if args.room and n + 1 != args.room:
            continue
        rgba, steps, at, near = draw_room(zone, floors, info, room,
                                          args.supersample, gpu)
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
    p.add_argument('--places')
    p.add_argument('--zone', type=int)
    p.add_argument('--map', help='a map folder from tools/map_nds.py')
    p.add_argument('--out', required=True)
    p.add_argument('--again', action='store_true',
                   help="use <out>/rooms_found.json's rooms, not find "
                   'them')
    p.add_argument('--room', type=int, help='draw only room N')
    p.add_argument('--supersample', type=int, default=2)
    p.add_argument('--cpu', action='store_true',
                   help='find and draw rooms on the CPU even when the GPU can')
    return p.parse_args(argv)


def main():
    args = parse_args()
    floors = map_nds.floors_of(args)
    found = os.path.join(args.out, 'rooms_found.json')
    if args.again:
        with open(found, encoding='utf-8') as f:
            rooms = json.load(f)
    else:
        tris, _, _, _, mats, _ = map_nds.read_dump(args.dump)
        rooms = find_rooms(tris[mats != map_nds.BLENDED], floors,
                           not args.cpu and gpu_raster.available() and
                           gpu_map.computes())
        os.makedirs(args.out, exist_ok=True)
        with open(found, 'w', encoding='utf-8') as f:
            json.dump(rooms, f)
    if args.zone is not None:
        rooms = tune(rooms, os.path.join(os.path.dirname(
            os.path.abspath(__file__)), 'rooms', f'{args.zone}.json'))
    os.makedirs(args.out, exist_ok=True)
    if args.map:
        preview(rooms, args.map, os.path.join(args.out, 'rooms.png'))
        draw_rooms(args, rooms, floors)
    with open(os.path.join(args.out, 'rooms.json'), 'w',
              encoding='utf-8') as f:
        json.dump(rooms, f)
    for n, r in enumerate(rooms):
        print(f"room {n + 1}: {len(r['squares'])} squares at "
              f"{r['level']:.1f}, box {r['box']}")


if __name__ == '__main__':
    sys.exit(main())
