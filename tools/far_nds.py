"""Thins a zone's map for the far half of the DS's view (tools/mesh_nds.py).

A far copy of the map is drawn past map3d.c's FAR_FROM. Edges are
collapsed, one corner onto another, the cheapest first, as long as the
surfaces stay within TOLERANCE of where they were. Every triangle left
is one of the map's, with moved corners, so it stays in its group, and
what each cell sees (tools/pvs_nds.py) holds for both copies.

A near group can be beside a far one. So a corner that several groups share
only moves onto one that they all share: the border between them stays
where it was, within BORDER.
"""
import heapq

import numpy as np

# how far a surface may move (yalms): two pixels at FAR_FROM, less further
TOLERANCE = 0.15
# and where groups meet, as the other may be a near one (yalms): a pixel
BORDER = 0.07
# a loose part no longer than this is left out (yalms): small props go
# first, so a crowded view still has room for its walls
SPECK = 2.0
# corners this near are one (yalms)
WELD = 0.004
# how far a texture may slide on its face, a share of its repeat
SLIDE = 0.04
# how far a corner's light may change, of 31
LIGHT = 5.0
# a face may not turn further than this (cosine)
TURN = 0.5


def _cross(a, b):
    return (a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2],
            a[0] * b[1] - a[1] * b[0])


def _minus(u, w):
    return (u[0] - w[0], u[1] - w[1], u[2] - w[2])


def _dot(a, b):
    return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]


class _Map:
    """Welded triangles, each with its corners' texture places and light."""

    def __init__(self, corners, attrs, kind, group):
        grid = np.rint(corners.reshape(-1, 3) / WELD).astype(np.int64)
        _, first, index = np.unique(grid, axis=0, return_index=True,
                                    return_inverse=True)
        self.points = [tuple(p) for p in
                       corners.reshape(-1, 3)[first].tolist()]
        self.faces = index.reshape(-1, 3).tolist()
        self.attrs = [[tuple(c) for c in f] for f in attrs.tolist()]
        self.kind = kind.tolist()
        self.group = group.tolist()
        self.alive = [len(set(f)) == 3 for f in self.faces]
        self.of = [set() for _ in self.points]
        for i, face in enumerate(self.faces):
            if self.alive[i]:
                for p in face:
                    self.of[p].add(i)
        self.shared = [frozenset(self.group[i] for i in of)
                       for of in self.of]
        # the planes each corner must stay near: its own faces', and one
        # standing on each outline it is on
        self.planes = [set() for _ in self.points]
        edges = {}
        for i, face in enumerate(self.faces):
            if not self.alive[i]:
                continue
            normal = self.unit(face)
            if normal is None:
                continue
            for p in face:
                self.planes[p].add(self.through(normal, face[0]))
            for k in range(3):
                a, b = face[k], face[(k + 1) % 3]
                edges.setdefault((min(a, b), max(a, b)), []).append(i)
        self.edges = edges
        for ends, faces in edges.items():
            if len(faces) == 2 and not self.outline(ends, faces):
                continue
            along = _minus(self.points[ends[1]], self.points[ends[0]])
            for i in faces[:2]:
                side = _cross(along, self.unit(self.faces[i]))
                length = _dot(side, side) ** 0.5
                if length > 1e-9:
                    at = self.through(tuple(s / length for s in side), ends[0])
                    self.planes[ends[0]].add(at)
                    self.planes[ends[1]].add(at)

    def through(self, normal, p):
        """The plane through corner p, rounded, so like ones are one."""
        n = tuple(round(v, 3) for v in normal)
        return n + (round(_dot(n, self.points[p]), 2),)

    def unit(self, face):
        a, b, c = (self.points[p] for p in face)
        n = _cross(_minus(b, a), _minus(c, a))
        length = _dot(n, n) ** 0.5
        return tuple(v / length for v in n) if length > 1e-9 else None

    def outline(self, ends, faces):
        """Whether two faces meet in another material, group or texture
        place along an edge."""
        one, two = faces
        if (self.kind[one] != self.kind[two] or
                self.group[one] != self.group[two]):
            return True
        for p in ends:
            a = self.attrs[one][self.faces[one].index(p)]
            b = self.attrs[two][self.faces[two].index(p)]
            for x, y in zip(a[:2], b[:2]):
                d = x - y
                if abs(d - round(d)) > SLIDE:
                    return True
        return False

    def drop(self, i):
        self.alive[i] = False
        for p in self.faces[i]:
            self.of[p].discard(i)

    def drop_specks(self):
        seen = [not a for a in self.alive]
        for start in range(len(self.faces)):
            if seen[start]:
                continue
            seen[start] = True
            todo, part = [start], []
            while todo:
                i = todo.pop()
                part.append(i)
                for p in self.faces[i]:
                    for j in self.of[p]:
                        if not seen[j]:
                            seen[j] = True
                            todo.append(j)
            pts = [self.points[p] for i in part for p in self.faces[i]]
            if max(max(v) - min(v) for v in zip(*pts)) < SPECK:
                for i in part:
                    self.drop(i)

    def mapped(self, i, point):
        """What face i's texture and light run on to at point."""
        a, b, c = (self.points[p] for p in self.faces[i])
        e, f, d = _minus(b, a), _minus(c, a), _minus(point, a)
        ee, ef, ff = _dot(e, e), _dot(e, f), _dot(f, f)
        de, df = _dot(d, e), _dot(d, f)
        area = ee * ff - ef * ef
        at = self.attrs[i]
        if area < 1e-12:
            return at[0]
        s = (ff * de - ef * df) / area
        t = (ee * df - ef * de) / area
        return tuple(x + s * (y - x) + t * (z - x) for x, y, z in zip(*at))

    def cost(self, u, v):
        """How far collapsing u onto v moves a surface (yalms), and the
        faces left's new corner, or None where it may not."""
        if not self.shared[u] <= self.shared[v]:
            return None
        to = self.points[v]
        far = 0.0
        most = BORDER if len(self.shared[u]) > 1 else TOLERANCE
        for a, b, c, d in self.planes[u]:
            off = abs(a * to[0] + b * to[1] + c * to[2] - d)
            if off > most:
                return None
            far = max(far, off)
        new = {}
        gone = [i for i in self.of[u] if v in self.faces[i]]
        for i in self.of[u]:
            face = self.faces[i]
            if v in face:
                continue
            old = self.unit(face)
            now = self.unit([v if p == u else p for p in face])
            if old is None or now is None or _dot(old, now) < TURN:
                return None
            got = self.mapped(i, to)
            # on a patch that reaches v, its own corner there
            for j in gone:
                if self.kind[j] == self.kind[i]:
                    at = self.attrs[j][self.faces[j].index(v)]
                    if max(abs(at[0] - got[0]), abs(at[1] - got[1])) <= SLIDE:
                        if max(abs(x - y) for x, y in
                               zip(at[2:], got[2:])) > LIGHT:
                            return None
                        got = at
                        break
            else:
                if any(not -LIGHT <= x <= 31 + LIGHT for x in got[2:]):
                    return None
            new[i] = got[:2] + tuple(min(max(x, 0.0), 31.0) for x in got[2:])
        return far, new

    def reduce(self):
        heap, stamp = [], [0] * len(self.points)

        def push(u, v):
            got = self.cost(u, v)
            if got:
                d = _minus(self.points[u], self.points[v])
                heapq.heappush(heap, (got[0] + 1e-3 * _dot(d, d) ** 0.5, u, v,
                                      stamp[u], stamp[v]))

        for a, b in self.edges:
            push(a, b)
            push(b, a)
        while heap:
            _, u, v, su, sv = heapq.heappop(heap)
            if stamp[u] != su or stamp[v] != sv:
                continue
            got = self.cost(u, v)
            if not got:
                continue
            for i in [i for i in self.of[u] if v in self.faces[i]]:
                self.drop(i)
            for i in list(self.of[u]):
                face = self.faces[i]
                self.attrs[i][face.index(u)] = got[1][i]
                face[face.index(u)] = v
                self.of[v].add(i)
            self.of[u] = set()
            self.planes[v] |= self.planes[u]
            stamp[u] += 1
            stamp[v] += 1
            for p in {p for i in self.of[v] for p in self.faces[i]} - {v}:
                push(v, p)
                push(p, v)


def thinned(corners, attrs, kind, group):
    """The triangles of the far copy: which of the map's each is, its
    corners and their attributes. corners is (n, 3, 3) yalms, attrs (n, 3,
    5), texture place and light (0 to 31), kind what may not be mixed
    (texture and alpha) and group each triangle's group."""
    m = _Map(corners, attrs, kind, group)
    m.drop_specks()
    m.reduce()
    left = np.array([i for i, a in enumerate(m.alive) if a], dtype=int)
    points = np.array([[m.points[p] for p in m.faces[i]] for i in left])
    attrs = np.array([m.attrs[i] for i in left])
    return left, points.reshape((-1, 3, 3)), attrs.reshape((-1, 3, 5))
