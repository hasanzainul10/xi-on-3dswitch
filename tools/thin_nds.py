"""Thins a model's triangles to a number the DS can draw.

Close corners are joined, specks are left out, and then the edge whose
loss changes the shape least is collapsed, one at a time (quadric error
metrics). Open edges and texture seams weigh more, so outlines stay. A
collapse moves one corner onto another, so every corner left is one of the
model's. A moved corner takes the texture place the other end has on the
same patch, or else one inside its own face's, and a collapse that drags
the texture costs more.

Triangles come and go as tools/furniture_nds.py has them: texture name to
an array (triangles, 3 corners, 12): x, y, z, a normal (not used), b, g,
r, a, u, v.
"""
import heapq

import numpy as np

# corners this near are one (yalms): a quarter of a DS pixel
WELD = 0.015
# a loose part shorter than this is not seen (yalms)
SPECK = 0.09
# what moving an open edge or a texture seam costs beside a face
OPEN_WEIGHT, SEAM_WEIGHT = 4.0, 2.0
# two faces this near flat to each other are one surface (cosine)
SURFACE = 0.9
# texture places this near are the same
SAME_PLACE = 0.08
# what dragging a face's texture by its whole width costs beside moving the
# face a yalm
DRAG = 0.05
# a model of many loose parts needs more triangles than its size says: the
# count is doubled, up to MOST, while less than KEPT of its surface is left
KEPT, MOST = 0.6, 300
# a face turned further than this (cosine) is folded over, and costs as
# if it had moved this many times as far
TURN, FOLD = 0.2, 4.0
# A whole room is one model of many loose parts. There, moving a corner
# costs as much as moving it the same share of its part's size this many
# yalms across, so a table leg is not lost before a wall loses a corner.
PART_SIZE = 1.0


def cross(a, b):
    return (a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2],
            a[0] * b[1] - a[1] * b[0])


def minus(a, b):
    return (a[0] - b[0], a[1] - b[1], a[2] - b[2])


def dot(a, b):
    return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]


def plane(normal, point, weight):
    """A plane's quadric, its ten distinct terms, or None."""
    length = dot(normal, normal) ** 0.5
    if length < 1e-12:
        return None
    a, b, c = (n / length for n in normal)
    d = -(a * point[0] + b * point[1] + c * point[2])
    return tuple(weight * t for t in (
        a * a, a * b, a * c, a * d, b * b, b * c, b * d, c * c, c * d, d * d))


def error(q, p):
    x, y, z = p
    return (q[0] * x * x + 2 * q[1] * x * y + 2 * q[2] * x * z +
            2 * q[3] * x + q[4] * y * y + 2 * q[5] * y * z + 2 * q[6] * y +
            q[7] * z * z + 2 * q[8] * z + q[9])


class Mesh:
    """Welded triangles: corner positions shared, the rest each face's."""

    def __init__(self, tris, by_part=False):
        self.by_part = by_part
        names = list(tris)
        every = np.concatenate([tris[n] for n in names])
        grid = np.rint(every[..., :3].reshape(-1, 3) / WELD).astype(np.int64)
        _, first, index = np.unique(grid, axis=0, return_index=True,
                                    return_inverse=True)
        self.points = [tuple(p) for p in
                       every[..., :3].reshape(-1, 3)[first].tolist()]
        index = index.reshape(-1, 3).tolist()
        attrs = every[..., [10, 11, 6, 7, 8]].tolist()
        self.names = names
        tex = [i for i, n in enumerate(names) for _ in tris[n]]
        self.faces, self.attrs, self.tex = [], [], []
        seen = set()
        for face, attr, t in zip(index, attrs, tex):
            # the back of a face is a copy, a layer laid on it is not
            key = (frozenset((p, round(a[0], 3), round(a[1], 3))
                             for p, a in zip(face, attr)), t)
            if len(set(face)) < 3 or key in seen:
                continue
            seen.add(key)
            self.faces.append(face)
            self.attrs.append([tuple(a) for a in attr])
            self.tex.append(t)
        self.alive = [True] * len(self.faces)
        self.count = len(self.faces)
        self.of = [set() for _ in self.points]
        for i, face in enumerate(self.faces):
            for p in face:
                self.of[p].add(i)
        # each face's geometry (shape()), until a collapse changes it
        self.shapes = {}

    def normal(self, face):
        a, b, c = (self.points[p] for p in face)
        return cross(minus(b, a), minus(c, a))

    def shape(self, i):
        """Face i's normal, its length, and what mapped() needs of it:
        its first corner, two sides, their dot products, the area term,
        and each attribute's values at the corners, least and most.
        Corners never move, so this holds until the face changes."""
        got = self.shapes.get(i)
        if got is None:
            a, b, c = (self.points[p] for p in self.faces[i])
            e = (b[0] - a[0], b[1] - a[1], b[2] - a[2])
            f = (c[0] - a[0], c[1] - a[1], c[2] - a[2])
            n = cross(e, f)
            ee = e[0] * e[0] + e[1] * e[1] + e[2] * e[2]
            ef = e[0] * f[0] + e[1] * f[1] + e[2] * f[2]
            ff = f[0] * f[0] + f[1] * f[1] + f[2] * f[2]
            cols = tuple(zip(*self.attrs[i]))
            got = (n, (n[0] * n[0] + n[1] * n[1] + n[2] * n[2]) ** 0.5,
                   a, e, f, ee, ef, ff, ee * ff - ef * ef, cols,
                   tuple(min(own) for own in cols),
                   tuple(max(own) for own in cols))
            self.shapes[i] = got
        return got

    def drop(self, i):
        self.alive[i] = False
        self.count -= 1
        for p in self.faces[i]:
            self.of[p].discard(i)

    def parts(self):
        """The faces of each loose part."""
        seen = [False] * len(self.faces)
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
            yield part

    def drop_specks(self):
        small = []
        for part in self.parts():
            pts = np.array([self.points[p] for i in part
                            for p in self.faces[i]])
            if np.ptp(pts, axis=0).max() < SPECK:
                small += part
        if len(small) < self.count:
            for i in small:
                self.drop(i)

    def edges(self):
        out = {}
        for i, face in enumerate(self.faces):
            if not self.alive[i]:
                continue
            for k in range(3):
                a, b = face[k], face[(k + 1) % 3]
                out.setdefault((min(a, b), max(a, b)), []).append(i)
        return out

    def seam(self, ends, faces):
        """Whether an edge's faces differ in texture along it, or are flat
        to each other and their texture turns there."""
        sides = set()
        for i in faces:
            face = self.faces[i]
            sides.add((self.tex[i],) + tuple(
                tuple(round(v, 3) for v in self.attrs[i][face.index(p)][:2])
                for p in ends))
        if len(sides) > 1:
            return True
        if len(faces) != 2:
            return False
        one, two = faces
        n, m = self.shape(one)[0], self.shape(two)[0]
        if abs(dot(n, m)) < SURFACE * (dot(n, n) * dot(m, m)) ** 0.5:
            return False
        for k, p in enumerate(self.faces[two]):
            if p not in ends:
                run_on = self.mapped(one, self.points[p])
                return max(abs(run_on[0] - self.attrs[two][k][0]),
                           abs(run_on[1] - self.attrs[two][k][1])) > SAME_PLACE
        return False

    def mapped(self, i, point):
        """The attributes face i's run on to at point."""
        _, _, a, e, f, ee, ef, ff, area, cols, _, _ = self.shape(i)
        if area < 1e-12:
            return self.attrs[i][0]
        d = (point[0] - a[0], point[1] - a[1], point[2] - a[2])
        de = d[0] * e[0] + d[1] * e[1] + d[2] * e[2]
        df = d[0] * f[0] + d[1] * f[1] + d[2] * f[2]
        s = (ff * de - ef * df) / area
        t = (ee * df - ef * de) / area
        return [x + s * (y - x) + t * (z - x) for x, y, z in cols]

    def quadrics(self):
        q = [(0.0,) * 10 for _ in self.points]

        def add(points, more):
            if more:
                for p in points:
                    q[p] = tuple(x + y for x, y in zip(q[p], more))

        for i, face in enumerate(self.faces):
            if self.alive[i]:
                n, length = self.shape(i)[:2]
                add(face, plane(n, self.points[face[0]], length / 2))
        for ends, faces in self.edges().items():
            if len(faces) == 1:
                weight = OPEN_WEIGHT
            elif self.seam(ends, faces):
                weight = SEAM_WEIGHT
            else:
                continue
            a, b = (self.points[p] for p in ends)
            along = minus(b, a)
            for i in faces:
                add(ends, plane(cross(along, self.shape(i)[0]), a,
                                weight * dot(along, along)))
        if self.by_part:
            for part in self.parts():
                corners = {p for i in part for p in self.faces[i]}
                size = np.ptp([self.points[p] for p in corners], axis=0).max()
                scale = (PART_SIZE / max(size, SPECK)) ** 2
                for p in corners:
                    q[p] = tuple(scale * x for x in q[p])
        return q

    def moved(self, u, v):
        """The corner attributes the faces left would have with u moved
        onto v, and what dragging their textures costs."""
        across = {}
        for i in self.of[u]:
            face = self.faces[i]
            if v in face:
                from_u = self.attrs[i][face.index(u)]
                across[self.tex[i], from_u[:2]] = self.attrs[i][face.index(v)]
        out, cost = {}, 0.0
        for i in self.of[u]:
            face = self.faces[i]
            if v in face:
                continue
            run_on = self.mapped(i, self.points[v])
            to = across.get((self.tex[i], self.attrs[i][face.index(u)][:2]))
            if to is None:
                # no further than the face's own corners, so that nothing
                # else in the texture shows
                lo, hi = self.shape(i)[10:]
                to = tuple(min(max(x, low), high)
                           for x, low, high in zip(run_on, lo, hi))
            out[i] = to
            off = min(1.0, max(abs(to[0] - run_on[0]), abs(to[1] - run_on[1])))
            cost += self.shape(i)[1] / 2 * off * off
        return out, DRAG * cost

    def pulls(self, u, v):
        """What collapsing u onto v costs beside its quadric: the area of
        the faces it would fold over (by more than TURN), and moved(u,
        v)'s cost. One pass, each sum adding in moved()'s order."""
        shapes, faces, attrs, tex = (self.shapes, self.faces, self.attrs,
                                     self.tex)
        point = self.points[v]
        mine, across = [], {}
        for i in self.of[u]:
            face = faces[i]
            if v in face:
                at = attrs[i]
                across[tex[i], at[face.index(u)][:2]] = at[face.index(v)]
            else:
                mine.append(i)
        total = cost = 0.0
        points = self.points
        for i in mine:
            face = faces[i]
            sh = shapes.get(i) or self.shape(i)
            old, was = sh[0], sh[1]
            a, b, c = (points[v if p == u else p] for p in face)
            new = cross((b[0] - a[0], b[1] - a[1], b[2] - a[2]),
                        (c[0] - a[0], c[1] - a[1], c[2] - a[2]))
            if (old[0] * new[0] + old[1] * new[1] + old[2] * new[2] <
                    TURN * was * (new[0] * new[0] + new[1] * new[1] +
                                  new[2] * new[2]) ** 0.5):
                total += was / 2
            # mapped(i, point)
            a, e, f, ee, ef, ff, area, cols = sh[2:10]
            if area < 1e-12:
                run_on = attrs[i][0]
            else:
                d = (point[0] - a[0], point[1] - a[1], point[2] - a[2])
                de = d[0] * e[0] + d[1] * e[1] + d[2] * e[2]
                df = d[0] * f[0] + d[1] * f[1] + d[2] * f[2]
                s = (ff * de - ef * df) / area
                t = (ee * df - ef * de) / area
                run_on = [x + s * (y - x) + t * (z - x) for x, y, z in cols]
            to = across.get((tex[i], attrs[i][face.index(u)][:2]))
            if to is None:
                to = [min(max(x, low), high)
                      for x, low, high in zip(run_on, sh[10], sh[11])]
            off = min(1.0, max(abs(to[0] - run_on[0]), abs(to[1] - run_on[1])))
            cost += was / 2 * off * off
        return total, DRAG * cost

    def collapse(self, u, v):
        attrs = self.moved(u, v)[0]
        for i in [i for i in self.of[u] if v in self.faces[i]]:
            self.drop(i)
        for i in list(self.of[u]):
            face = self.faces[i]
            self.attrs[i][face.index(u)] = attrs[i]
            face[face.index(u)] = v
            self.of[v].add(i)
            self.shapes.pop(i, None)
        self.of[u] = set()

    def reduce(self, target):
        """Collapses the cheapest edges until target faces are left."""
        q = self.quadrics()
        heap = []
        stamp = [0] * len(self.points)

        def push(a, b):
            both = tuple(x + y for x, y in zip(q[a], q[b]))
            d = minus(self.points[a], self.points[b])
            length = dot(d, d)

            def cost(u, v):
                # among equals, the shorter edge
                fold, drag = self.pulls(u, v)
                return (error(both, self.points[v]) + 1e-6 * length +
                        FOLD * fold * length + drag)

            to_b, to_a = cost(a, b), cost(b, a)
            u, v = (a, b) if to_b <= to_a else (b, a)
            heapq.heappush(heap,
                           (min(to_a, to_b), u, v, stamp[u], stamp[v]))

        for a, b in self.edges():
            push(a, b)
        while self.count > target and heap:
            _, u, v, su, sv = heapq.heappop(heap)
            if stamp[u] != su or stamp[v] != sv:
                continue
            self.collapse(u, v)
            q[v] = tuple(x + y for x, y in zip(q[u], q[v]))
            stamp[u] += 1
            stamp[v] += 1
            near = {p for i in self.of[v] for p in self.faces[i]} - {v}
            for p in near:
                push(v, p)

    def triangles(self):
        out = {}
        for i, attrs in enumerate(self.attrs):
            if not self.alive[i]:
                continue
            out.setdefault(self.names[self.tex[i]], []).append([
                list(self.points[p]) + [0, 0, 0] +
                [a[2], a[3], a[4], 255, a[0], a[1]]
                for p, a in zip(self.faces[i], attrs)])
        return {n: np.array(t, np.float64) for n, t in out.items()}


def longest_side(tris):
    every = np.concatenate([t[..., :3].reshape(-1, 3) for t in tris.values()])
    return float(np.ptp(every, axis=0).max())


def surface(tris):
    every = np.concatenate(list(tris.values()))[..., :3]
    return np.linalg.norm(
        np.cross(every[:, 1] - every[:, 0], every[:, 2] - every[:, 0]),
        axis=1).sum() / 2


def thin(tris, target, by_part=False, kept=KEPT):
    """tris thinned to target triangles, or to more where less than kept
    of the surface would be left. by_part weighs each loose part by its
    size, for rooms (PART_SIZE)."""
    whole = surface(tris)
    while True:
        mesh = Mesh(tris, by_part)
        mesh.drop_specks()
        mesh.reduce(target)
        out = mesh.triangles()
        if target >= MOST or (out and surface(out) >= kept * whole):
            return out
        target = min(MOST, target * 2)
