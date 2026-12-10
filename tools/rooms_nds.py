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

In <out>:

  rooms.json   each room's level, squares and bounding box in squares
  rooms.png    the map with each room's squares tinted and numbered

Made from your own game files. Keep the output on your own machine.
"""
import argparse
import json
import os
import sys

import numpy as np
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


def parse_args(argv=None):
    p = argparse.ArgumentParser(description=__doc__.split('\n')[0])
    p.add_argument('dump')
    p.add_argument('nav')
    p.add_argument('--npcs')
    p.add_argument('--zone', type=int)
    p.add_argument('--map', help='a map folder from tools/map_nds.py')
    p.add_argument('--out', required=True)
    return p.parse_args(argv)


def main():
    args = parse_args()
    tris, _, _, _, mats, _ = map_nds.read_dump(args.dump)
    tris = tris[mats != map_nds.BLENDED]
    nav = map_nds.read_nav(args.nav)
    if args.npcs:
        nav = map_nds.reached(nav, map_nds.npc_places(args.npcs, args.zone))
    rooms = find_rooms(tris, map_nds.Floors(nav))
    os.makedirs(args.out, exist_ok=True)
    with open(os.path.join(args.out, 'rooms.json'), 'w',
              encoding='utf-8') as f:
        json.dump(rooms, f)
    if args.map:
        preview(rooms, args.map, os.path.join(args.out, 'rooms.png'))
    for n, r in enumerate(rooms):
        print(f"room {n + 1}: {len(r['squares'])} squares at "
              f"{r['level']:.1f}, box {r['box']}")


if __name__ == '__main__':
    sys.exit(main())
