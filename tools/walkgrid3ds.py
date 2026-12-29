"""Where one can walk in each zone, as a grid for the 3DS's Wayfinder.

  py -3.12 tools/walkgrid3ds.py <xiNavmeshes checkout> <LandSandBoat
      checkout> --out <folder> [--zones N...] [--jobs N]

LandSandBoat's navmeshes (https://github.com/LandSandBoat/xiNavmeshes,
GPL-2.0) are Recast/Detour meshes of the polygons a character can walk
on, one file a zone, named as the zone (sql/zone_settings.sql). Detour
is right-handed and Y-up: a point x, y, z there is x, -y, -z in the game.

A navmesh file is "MSET" (as an int), its version, how many tiles, the
mesh's parameters (7 words), then each tile: its reference and bytes (a
word each) and the tile: a "DNAV" header (100 bytes: 15 words, of which
the 7th and 8th are its polygons and vertices, then 10 floats), its
vertices (3 floats each), then its polygons (32 bytes each: a word, 6
vertices, 6 neighbours and the flags, 16 bits each, the vertex count and
the area and kind, a byte each). A polygon of kind 1 links two places
off the mesh, and flag 0x10 is a disabled one: neither is walked on. A
neighbour is 0 for a wall, the polygon's number and 1, or 0x8000 and a
side of the tile, where the next tile's polygons go on.

A grid of CELL-unit squares is laid over the polygons. A square has a
floor for each polygon its middle is in, so a bridge and the road under
it are two. A floor links to one in the eight squares round it when the
straight line between their middles stays on the mesh: a wall between
them, or a cliff, leaves them apart.

Parts of the mesh joined to nothing (the tops of cliffs and roofs) are
left out, but for the largest part and those with an NPC or a zone line.

  <out>/walk/<zone>.wg  "XW3G0002", x and z of the first square's
      corner (floats), CELL (float), squares across and down (16 bits
      each), the floors and the runs (32 bits each); each row's first
      run (32 bits), row by row from the least z, and the runs' count;
      the runs, each a stretch of floors in squares side by side: its
      first square and how many (16 bits each), a square's second floor
      in a run of its own; each floor's height in HEIGHT units, its low
      8 bits; each floor's links, a bit a direction (WAYS); then how
      many places (32 bits) have floors of more than one height round
      them, and each one's x, y, z (floats). A link goes to the floor
      nearest in height in the square it names.

Made from LandSandBoat's navmeshes. Keep it on your own card.
"""
import argparse
import bisect
import concurrent.futures
import math
import os
import re
import struct
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import wayfinder3ds  # noqa: E402  pylint: disable=wrong-import-position

MAGIC = b'XW3G0002'
CELL = 2.0
HEIGHT = 0.25
# The meshes' corners lie on a grid of half units. The squares are set off
# it, so that no line between middles runs along a polygon's side or over
# its corner, where a rounding could call the way shut.
OFF = (0.23, 0.37)
SET_MAGIC = ord('M') << 24 | ord('S') << 16 | ord('E') << 8 | ord('T')
SET_HEAD = 40
TILE_HEAD = 8
MESH_HEAD = 100
POLY_BYTES = 32
POLY_DISABLED = 0x10
POLY_OFFMESH = 1
WALL, TILE = -1, -2
# the directions of a floor's links, as platforms/3ds/waygrid.c's; the
# one back is the next or the one before
WAYS = ((1, 0), (-1, 0), (0, 1), (0, -1), (1, 1), (-1, -1), (1, -1), (-1, 1))
# how far apart in height two tiles' edges may be and still join
JOIN = 1.2
# how far a place may be from the floor it stands on
NEAR, NEAR_UP = 3, 4.0


class Mesh:
    """A navmesh file's walkable polygons, in the game's coordinates:
    each one's corners (x, y, z) and what is past each of its sides."""

    def __init__(self, path):
        self.corners = []
        # past a side: a polygon, WALL, or TILE - its row of openings
        self.past = []
        # the tiles' sides, each (side, the line of tiles it is on), and
        # the polygons' sides on them
        self.openings = []
        self.edges = {}
        with open(path, 'rb') as f:
            d = f.read()
        magic, _, ntiles = struct.unpack_from('<3i', d, 0)
        at = SET_HEAD
        for _ in range(ntiles if magic == SET_MAGIC else 0):
            _, size = struct.unpack_from('<Ii', d, at)
            at += TILE_HEAD
            if size > 0:
                self._tile(d[at:at + size])
                at += size
        for rows in self.edges.values():
            rows.sort()

    def _tile(self, tile):
        tx, tz = struct.unpack_from('<2i', tile, 8)
        npolys, nverts = struct.unpack_from('<2i', tile, 24)
        opening = len(self.openings)
        # sides 0 and 4 are the tile's far and near x, 2 and 6 its z
        self.openings += [(0, tx + 1), (2, tz + 1), (4, tx), (6, tz)]
        verts = struct.unpack_from(f'<{3 * nverts}f', tile, MESH_HEAD)
        base = MESH_HEAD + 12 * nverts
        rows, number = [], {}
        for p in range(npolys):
            row = struct.unpack_from('<4x13H2B', tile, base + POLY_BYTES * p)
            if row[12] & POLY_DISABLED or row[14] >> 6 == POLY_OFFMESH:
                continue
            number[p] = len(self.corners) + len(rows)
            rows.append(row)
        for row in rows:
            count = row[13]
            self.corners.append([(verts[3 * v], -verts[3 * v + 1],
                                  -verts[3 * v + 2]) for v in row[:count]])
            past = []
            for i, v in enumerate(row[6:6 + count]):
                if v & 0x8000:
                    k = opening + (v & 7) // 2
                    past.append(TILE - k)
                    self._edge(self.openings[k], len(self.corners) - 1, i)
                else:
                    past.append(number.get(v - 1, WALL) if v else WALL)
            self.past.append(past)

    def _edge(self, opening, poly, i):
        c = self.corners[poly]
        a, b = c[i], c[(i + 1) % len(c)]
        along = 2 if opening[0] % 4 == 0 else 0
        if a[along] > b[along]:
            a, b = b, a
        self.edges.setdefault(opening, []).append(
            (a[along], b[along], a[1], b[1], poly))

    def next_tile(self, opening, x, y, z):
        """The polygon past a tile's side at x, y, z, or WALL."""
        side, line = self.openings[opening]
        at = z if side % 4 == 0 else x
        rows = self.edges.get((side ^ 4, line), ())
        best, off = WALL, JOIN
        for a, b, ya, yb, poly in rows[:bisect.bisect(rows, (at + 0.01,))]:
            if b < at - 0.01:
                continue
            h = ya + (yb - ya) * (at - a) / (b - a) if b > a else ya
            if abs(h - y) < off:
                best, off = poly, abs(h - y)
        return best

    def height(self, poly, x, z):
        """The polygon's height over x, z."""
        c = self.corners[poly]
        ax, ay, az = c[0]
        for (bx, by, bz), (cx, cy, cz) in zip(c[1:], c[2:]):
            d = (bz - cz) * (ax - cx) + (cx - bx) * (az - cz)
            if abs(d) < 1e-9:
                continue
            u = ((bz - cz) * (x - cx) + (cx - bx) * (z - cz)) / d
            v = ((cz - az) * (x - cx) + (ax - cx) * (z - cz)) / d
            if u >= -1e-4 and v >= -1e-4 and u + v <= 1.0001:
                return u * ay + v * by + (1 - u - v) * cy
        return min(c, key=lambda p: math.hypot(p[0] - x, p[2] - z))[1]

    def walk(self, poly, x, z, tx, tz):
        """The polygon at tx, tz come to in a straight line from x, z in
        poly, or WALL when the line leaves the mesh."""
        dx, dz = tx - x, tz - z
        gone = 0.0
        for _ in range(64):
            c = self.corners[poly]
            side, out = 0, 1.0
            ax, _, az = c[-1]
            for i, (bx, _, bz) in enumerate(c):
                ex, ez = bx - ax, bz - az
                det = dx * ez - dz * ex
                if abs(det) > 1e-9:
                    t = ((ax - x) * ez - (az - z) * ex) / det
                    u = ((ax - x) * dz - (az - z) * dx) / det
                    if gone + 1e-5 < t < out and -0.001 <= u <= 1.001:
                        # the side from the corner before to this one
                        side, out = i - 1, t
                ax, az = bx, bz
            if out == 1.0:
                return poly
            past = self.past[poly][side]
            if past <= TILE:
                hx, hz = x + dx * out, z + dz * out
                past = self.next_tile(TILE - past, hx,
                                      self.height(poly, hx, hz), hz)
            if past == WALL:
                return WALL
            poly, gone = past, out
        return WALL


def apart(a, b):
    """How far apart two heights of 8 bits are."""
    return abs((a - b + 128) % 256 - 128)


class Grid:
    """The floors of a mesh over squares of CELL units, and their links."""

    def __init__(self, mesh):
        points = [p for c in mesh.corners for p in c]
        self.x0 = min(p[0] for p in points) - OFF[0]
        self.z0 = min(p[2] for p in points) - OFF[1]
        self.across = int((max(p[0] for p in points) - self.x0) / CELL) + 1
        self.down = int((max(p[2] for p in points) - self.z0) / CELL) + 1
        # each floor: its square (row * across + column), polygon, height
        self.floors = []
        self.over = {}  # a square's floors
        self._fill(mesh)
        self.links = [{} for _ in self.floors]  # a way to a floor
        self._join(mesh)

    def middle(self, square):
        """x and z of a square's middle."""
        row, col = divmod(square, self.across)
        return self.x0 + (col + 0.5) * CELL, self.z0 + (row + 0.5) * CELL

    def _fill(self, mesh):
        for poly, c in enumerate(mesh.corners):
            zs = [p[2] for p in c]
            lo = max(0, int((min(zs) - self.z0) / CELL))
            hi = min(self.down - 1, int((max(zs) - self.z0) / CELL))
            for row in range(lo, hi + 1):
                z = self.z0 + (row + 0.5) * CELL
                # the polygon's span along x at this row's middle
                span = []
                for (ax, _, az), (bx, _, bz) in zip(c, c[1:] + c[:1]):
                    if (az <= z) != (bz <= z):
                        span.append(ax + (z - az) * (bx - ax) / (bz - az))
                if len(span) < 2:
                    continue
                first = math.ceil((min(span) - self.x0) / CELL - 0.5)
                last = math.floor((max(span) - self.x0) / CELL - 0.5)
                for col in range(max(0, first),
                                 min(self.across - 1, last) + 1):
                    x = self.x0 + (col + 0.5) * CELL
                    square = row * self.across + col
                    self.over.setdefault(square, []).append(len(self.floors))
                    self.floors.append((square, poly,
                                        mesh.height(poly, x, z)))

    def _join(self, mesh):
        low = [round(y / HEIGHT) & 0xFF for _, _, y in self.floors]
        for floor, (square, poly, _) in enumerate(self.floors):
            col = square % self.across
            x, z = self.middle(square)
            for way in range(0, len(WAYS), 2):
                dx, dz = WAYS[way]
                there = self.over.get(square + dz * self.across + dx)
                if not there or not 0 <= col + dx < self.across:
                    continue
                tx, tz = x + dx * CELL, z + dz * CELL
                to = self._come_to(mesh, poly, (x, z, tx, tz), there)
                if to is None:
                    # a line over a polygon's very corner may be missed
                    # from one end
                    to = next((f for f in there if self._come_to(
                        mesh, self.floors[f][1], (tx, tz, x, z),
                        (floor,)) is not None), None)
                # the viewer takes the floor nearest in height
                if to is None or any(
                        apart(low[f], low[floor]) <= apart(low[to], low[floor])
                        for f in there if f != to) or any(
                            apart(low[f], low[to]) <= apart(low[floor], low[to])
                            for f in self.over[square] if f != floor):
                    continue
                self.links[floor][way] = to
                self.links[to][way + 1] = floor

    def _come_to(self, mesh, poly, line, floors):
        """The one of floors a line from poly ends on, or None."""
        for f in floors:
            if self.floors[f][1] == poly:
                return f
        end = mesh.walk(poly, *line)
        return next((f for f in floors if self.floors[f][1] == end), None)

    def parts(self):
        """The floors in sets joined to each other."""
        seen = [False] * len(self.floors)
        for start in range(len(self.floors)):
            if seen[start]:
                continue
            seen[start] = True
            part = [start]
            for floor in part:
                for to in self.links[floor].values():
                    if not seen[to]:
                        seen[to] = True
                        part.append(to)
            yield part

    def near(self, x, z):
        """The floors round a place."""
        col = math.floor((x - self.x0) / CELL)
        row = math.floor((z - self.z0) / CELL)
        for r in range(row - NEAR, row + NEAR + 1):
            for c in range(max(0, col - NEAR),
                           min(self.across, col + NEAR + 1)):
                yield from self.over.get(r * self.across + c, ())

    def kept(self, places):
        """The floors of the largest part and of those with a place."""
        used = {f for x, y, z in places for f in self.near(x, z)
                if abs(self.floors[f][2] - y) <= NEAR_UP}
        parts = list(self.parts())
        largest = max(parts, key=len)
        return [f for part in parts
                if part is largest or not used.isdisjoint(part)
                for f in part]

    def layered(self, places, floors):
        """The places with floors of more than one height round them."""
        floors = set(floors)
        for x, y, z in places:
            ys = [self.floors[f][2] for f in self.near(x, z) if f in floors]
            if ys and max(ys) - min(ys) > NEAR_UP:
                yield x, y, z

    def blob(self, floors, places):
        """The file, of these floors and places."""
        rows = [[] for _ in range(self.down)]
        for f in floors:
            row, col = divmod(self.floors[f][0], self.across)
            rows[row].append((col, f))
        first, runs, order = [], [], []
        for row in rows:
            first.append(len(runs))
            row.sort()
            # each time round, the first floor left of each square
            while row:
                rest, last = [], None
                for col, f in row:
                    if col == last:
                        rest.append((col, f))
                        continue
                    if last is None or col != last + 1:
                        runs.append([col, 0])
                    runs[-1][1] += 1
                    order.append(f)
                    last = col
                row = rest
        first.append(len(runs))
        stands = sorted(set(self.layered(places, floors)))
        return b''.join((
            MAGIC, struct.pack('<3f2H2I', self.x0, self.z0, CELL,
                               self.across, self.down, len(order),
                               len(runs)),
            struct.pack(f'<{len(first)}I', *first),
            b''.join(struct.pack('<2H', *r) for r in runs),
            bytes(round(self.floors[f][2] / HEIGHT) & 0xFF for f in order),
            bytes(sum(1 << way for way in self.links[f]) for f in order),
            struct.pack('<I', len(stands)),
            b''.join(struct.pack('<3f', *p) for p in stands)))


def nav_files(navmeshes, lsb):
    """Each zone's number to its navmesh file, by the zone's name."""
    ids = wayfinder3ds.zone_ids(lsb)
    out = {}
    for name in os.listdir(navmeshes):
        if not name.endswith('.nav'):
            continue
        stem = name[:-4]
        key = re.sub(r'[^a-z0-9]', '', stem.lower())
        number = int(stem) if stem.isdigit() else next(
            (v for k, v in ids.items()
             if re.sub(r'[^a-z0-9]', '', k) == key), None)
        if number is not None:
            out[number] = os.path.join(navmeshes, name)
    return out


def places(lsb):
    """Each zone's places one can be at, as (x, y, z): its NPCs and both
    ends of the zone lines."""
    ids = wayfinder3ds.zone_ids(lsb)
    out = {}

    def add(zone, at):
        pos = wayfinder3ds.floats(at)[:3]
        if zone is not None and len(pos) == 3 and any(pos):
            out.setdefault(zone, []).append(tuple(pos))

    folder = os.path.join(lsb, 'data', 'zones')
    for name in sorted(os.listdir(folder)):
        zone = ids.get(name.lower())
        npcs = os.path.join(folder, name, 'npcs.yaml')
        if os.path.exists(npcs):
            with open(npcs, encoding='utf-8') as f:
                for m in re.finditer(r'\bat:\s*\[([^\]]*)\]', f.read()):
                    add(zone, m.group(1))
        lines = os.path.join(folder, name, 'zone.yaml')
        if os.path.exists(lines):
            with open(lines, encoding='utf-8') as f:
                text = f.read().partition('zonelines:')[2]
            for m in re.finditer(r'from:\s*\[([^\]]*)\]\s*to:\s*(\w+)\s*'
                                 r'at:\s*\[([^\]]*)\]', text):
                add(zone, m.group(1))
                add(ids.get(m.group(2).lower()), m.group(3))
    return out


def convert(zone, path, stands, out):
    """Writes a zone's grid. What it made, as text, and its bytes."""
    mesh = Mesh(path)
    if not mesh.corners:
        return f'zone {zone}: no polygons', 0
    grid = Grid(mesh)
    if not grid.floors:
        return f'zone {zone}: no floors', 0
    floors = grid.kept(stands)
    blob = grid.blob(floors, stands)
    with open(out, 'wb') as f:
        f.write(blob)
    return (f'zone {zone}: {len(mesh.corners)} polygons, {grid.across} x '
            f'{grid.down}, {len(floors)} of {len(grid.floors)} floors, '
            f'{len(blob) // 1024} KB'), len(blob)


def main():
    ap = argparse.ArgumentParser(
        description=__doc__.split('\n', maxsplit=1)[0])
    ap.add_argument('navmeshes')
    ap.add_argument('lsb')
    ap.add_argument('--out', required=True)
    ap.add_argument('--zones', type=int, nargs='*')
    ap.add_argument('--jobs', type=int, default=os.cpu_count() or 1,
                    help='zones made at once')
    args = ap.parse_args()
    files = nav_files(args.navmeshes, args.lsb)
    stands = places(args.lsb)
    folder = os.path.join(args.out, 'walk')
    os.makedirs(folder, exist_ok=True)
    total = 0
    # the largest first, so that none is left running alone at the end
    todo = sorted((z for z in args.zones or files if z in files),
                  key=lambda z: -os.path.getsize(files[z]))
    with concurrent.futures.ProcessPoolExecutor(max(1, args.jobs)) as pool:
        made = [pool.submit(convert, z, files[z], stands.get(z, []),
                            os.path.join(folder, f'{z}.wg')) for z in todo]
        for job in concurrent.futures.as_completed(made):
            text, size = job.result()
            total += size
            print(text, flush=True)
    for zone in set(args.zones or ()) - set(files):
        print(f'zone {zone}: no navmesh')
    print(f'{total // 1024} KB in all')


if __name__ == '__main__':
    main()
