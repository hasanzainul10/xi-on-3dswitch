"""Makes a zone's 3D map for the DS: mesh.bin, its triangles in world
tiles, for a camera behind the player with perspective (map3d.c).

Usage: mesh_nds.py <zone.xizd> <zone.nav> --out <dir>
      [--npcs <npc_list.sql> --places <places.tsv> --zone N]
      [--game <game folder> --image <FFXiMain>] [--far [--keep-sights]]
      [--sights <folder>]

The camera turns and tilts freely, so every lit triangle is kept. Two
that make a flat quad are sent as one, which the DS counts as one
polygon (quads()), and polygons side by side as strips, which share
their vertices (strips()). They go into world tiles of TILE_YALMS square
by their middle, and by height in bands of BAND_YALMS. A tile's list is
a group for each CELL_YALMS cube its triangles' middles are in, each
with its box, so the client sends only those in view. Triangles of no
size are left out; the rest show both sides, and fade into the fog
(POLYGON_ATTR).

Most of a town's triangles in the camera's view are hidden behind
walls and houses, and the DS cannot tell which. So for each walkable
cell the groups it can see are worked out on the GPU (tools/pvs_nds.py),
and the client sends only those.

Small props are thinned (tools/props_nds.py) unless --whole-props is
given, and plants are drawn as flat cut-outs (tools/impostor_nds.py)
unless --whole-plants is.

With --game, the zone's door leaves and lifts are left out, so they can
move, and go to <out>/doors.bin (tools/doors_nds.py).

With --far, each list has a second copy of fewer triangles for where it is
far from the camera (tools/far_nds.py). --keep-sights takes what each cell
sees, the slowest part, from the <out>/mesh.bin there is, if its lists are
these. --sights names a folder of tables of what cells see: one made
for this zone's very inputs, on any PC, is used in place of working it
out, and one worked out is added there (tools/pvs_nds.py).

<out>/mesh.bin, little-endian:
  "XN3D", version (u16, 12, or 13 with far copies), the cells' side
  (u16, yalms, pvs_nds.CELL_YALMS; 0 in older files, meaning 8), how many
  textures (u16), the scale (u16, pixels a yalm, 8.8 fixed), the
  textures' bytes (u32), a place to stand (3 x s32, 1/256 yalm: the
  walkable square nearest the middle of them), 0 (u16), TILE_YALMS
  (u16), then the textures: the bytes of texture memory's three slots
  that are used and of the colour pairs (4 x u32), then each slot's from
  its start and the pairs
  (tools/tex4x4_nds.py), then
    how many lists (u32), where they start (u32, from the file's
    start), how many cells (u32), where they start (u32)
  then for each list, by tile row (z) then column (x):
    the tile's column and row (s16 each), its middle's height (s32,
    1/16 yalm, the game's y), where its list starts past the lists'
    table (u32), its bytes packed (u32) and unpacked (u32), then 0 (u32)
    in version 12, and in 13 the same three of its far copy, which has
    the list's groups in their order, some empty, at a cost of 0
  then the lists, LZ11 (tools/lz11.py). Unpacked, a list is how many
  groups it has (u32), then each group: 0xFFFF (u16), its cost, the more
  of its polygons and a third of its vertices (u16), its box (6 x s16:
  least x, y, z then most, 1/16 yalm from the tile's middle), then its
  own list: its length in words (u32) then the words. Then for each
  walkable cell, by row (z),
  column (x) and floor:
    its column and row (s16 each, pvs_nds.CELL_YALMS yalms), its floor
    (s16, 1/16 yalm, the game's y), 0 (u16), where what it sees starts
    past the cells' table (u32), its bytes packed (u32) and unpacked
    (u32)
  then what each sees, LZ11: the lists it sees groups of, each its
  number (u16), 0 (u16) and a bit for each of its groups (2 x u64,
  groups 0 to 63 then 64 to 127).

A list's vertices are in yalms from its tile's middle, VERTEX_UNIT to a
yalm (VTX_16).
"""
import argparse
import multiprocessing
import os
import struct
import sys
import time

import numpy as np

import doors_nds
import far_nds
import impostor_nds
import lz11
import map_nds
import props_nds
import pvs_nds
import tex4x4_nds
import xifiles

# the sizes textures had as direct colour in banks A to C, which none
# goes below compressed
TEXTURE_BYTES = 384 * 1024
TEXTURE_SMALLEST, TEXTURE_LARGEST = 8, 256
# a texture shrinks by this much first, then the largest halve until
# they all fit
TEXTURE_SHRINK = 2
# pixels a yalm, as the sprites are drawn
SCALE = 16
# a list's entry in mesh.bin, and with its far copy
ENTRY, ENTRY_FAR = 24, 32
# world tiles, the height bands they are split into, and the cubes a
# list's groups are (yalms)
TILE_YALMS = 16
BAND_YALMS = 32
CELL_YALMS = 4
# a list's groups at most: a tile's cubes in a band, as the bands and
# cubes line up
GROUPS_MOST = 128
assert BAND_YALMS % CELL_YALMS == 0 and \
    (TILE_YALMS // CELL_YALMS) ** 2 * (BAND_YALMS // CELL_YALMS) <= \
    GROUPS_MOST
# tile_lists starts a worker for each this many tiles, up to PVS_WORKERS
# (tools/pvs_nds.py): a worker gets a copy of the whole zone
TILES_A_WORKER = 64
# a tile_list process's kept, params and sizes (share_lists)
SHARED = {}
# VTX_16: 4.12 fixed, 8 yalms a unit: 512 a yalm
VERTEX_UNIT = 512
# the darkest a vertex is lit, a share of as the texture is
LEAST_LIGHT = 0.4
VERTEX_MOST = 32767
# TEXCOORD: 12.4 fixed texels
TEXEL_UNIT = 16
TEXCOORD_MOST = 32767

COLOR, TEXCOORD, VTX_16 = 0x20, 0x22, 0x23
POLYGON_ATTR, TEXIMAGE_PARAM, BEGIN_VTXS = 0x29, 0x2A, 0x40
# BEGIN_VTXS's parameter
TRIANGLES, QUADS, TRIANGLE_STRIP, QUAD_STRIP = 0, 1, 2, 3
# each command's parameter words, by its id
PARAMS = np.zeros(256, np.int64)
PARAMS[[COLOR, TEXCOORD, VTX_16, POLYGON_ATTR, TEXIMAGE_PARAM,
        BEGIN_VTXS]] = [1, 1, 2, 1, 1, 1]
# both sides shown, as the game's are seen from either, polygons through
# the far plane clipped, not dropped, and fogged
ATTR_SIDES = 3 << 6 | 1 << 12 | 1 << 13 | 1 << 15
OPAQUE_ID, BLENDED_ID = 1, 2
# two triangles are one quad when the fourth corner is this near the
# first's plane (1/VERTEX_UNIT yalm), and its texture and colour this
# near what the first's run on to there (texels, and 31sts)
FLAT = 8
TEXEL_SLACK = 1.0
COLOUR_SLACK = 2
# a triangle smaller than this draws nothing (square yalms): the game
# joins its strips with triangles of no size
LEAST_AREA = 1e-6


def parse_args(argv=None):
    ap = argparse.ArgumentParser(
        description=__doc__.split('\n', maxsplit=1)[0])
    ap.add_argument('dump')
    ap.add_argument('nav')
    ap.add_argument('--out', required=True)
    ap.add_argument('--npcs', help='as tools/map_nds.py')
    ap.add_argument('--places', help='as tools/map_nds.py')
    ap.add_argument('--zone', type=int)
    ap.add_argument('--game', help='the game folder, for the doors')
    ap.add_argument('--image', default=xifiles.IMAGE,
                    help='the unpacked FFXiMain, for the doors')
    ap.add_argument('--far', action='store_true',
                    help='add the copies drawn far from the camera')
    ap.add_argument('--keep-sights', action='store_true',
                    help='keep what the cells see from the old mesh.bin')
    ap.add_argument('--sights',
                    help="a folder of what the cells see (pvs_nds.py's "
                    'tables): used when it has this zone, added to when not')
    ap.add_argument('--whole-props', action='store_true',
                    help='keep small props whole (tools/props_nds.py)')
    ap.add_argument('--whole-plants', action='store_true',
                    help='keep plants whole (tools/impostor_nds.py)')
    return ap.parse_args(argv)


def ds_sizes(raw, areas=None):
    """Each texture's DS width and height, shrunk until they all fit:
    the one with the least of the screen (areas, pixels) to each of its
    texels halves first."""
    sizes = []
    for fmt_w_h_data in raw:
        _, w, h, _ = fmt_w_h_data
        sizes.append([min(max(w // TEXTURE_SHRINK, TEXTURE_SMALLEST),
                          TEXTURE_LARGEST),
                      min(max(h // TEXTURE_SHRINK, TEXTURE_SMALLEST),
                          TEXTURE_LARGEST)])
    areas = areas if areas is not None else [1.0] * len(sizes)

    def use(i):
        w, h = sizes[i]
        return areas[i] / (w * h) if w * h > 64 else float('inf')

    while sum(w * h * 2 for w, h in sizes) > TEXTURE_BYTES:
        big = min(range(len(sizes)), key=use)
        axis = 0 if sizes[big][0] >= sizes[big][1] else 1
        sizes[big][axis] //= 2
    return sizes


def shrink(img, w, h):
    """img (h0, w0, 4) averaged down to (h, w, 4)."""
    h0, w0 = img.shape[:2]
    return img.reshape(h, h0 // h, w, w0 // w, 4).mean(axis=(1, 3))


def bgr555(rgb, shows):
    c = np.clip(np.rint(rgb / 255 * 31), 0, 31).astype(np.uint16)
    return c[..., 0] | c[..., 1] << 5 | c[..., 2] << 10 | (
        shows.astype(np.uint16) << 15)


def texel_density(raw, uv, tex, area):
    """Each texture's texels, at full size, for each screen pixel where
    it is used most (the middle, by screen), from its triangles' texture
    coordinates uv, textures tex and screen areas area."""
    u, v = uv[..., 0], uv[..., 1]
    share = np.abs((u[:, 1] - u[:, 0]) * (v[:, 2] - v[:, 0]) -
                   (u[:, 2] - u[:, 0]) * (v[:, 1] - v[:, 0])) / 2
    out = []
    for i, (_, w, h, _) in enumerate(raw):
        mine = (tex == i) & (area > 0)
        if not mine.any():
            out.append(0.0)
            continue
        d = share[mine] * w * h / area[mine]
        order = np.argsort(d)
        weight = np.cumsum(area[mine][order])
        out.append(float(d[order][np.searchsorted(weight,
                                                   weight[-1] / 2)]))
    return out


def pack_textures(raw, mats_of, areas, density):
    """The textures' section of mesh.bin, each one's TEXIMAGE_PARAM (0
    for one the DS cannot show) and size: compressed (tools/tex4x4_nds.py)
    where that draws them better than direct colour does. areas are the
    screen pixels each texture covers, density its texels for each
    (texel_density())."""
    # a blended layer's texels carry its soft edges: left opaque, the
    # layer shows as a whole box
    cut_of = {i: bool(m & (map_nds.ALPHA_TEST | map_nds.BLENDED))
              for i, m in mats_of.items()}
    section, params, sizes, line = tex4x4_nds.pack(
        map_nds.Textures(raw), raw, cut_of, (areas, density),
        ds_sizes(raw, areas),
        (shrink, bgr555, map_nds.ALPHA_REF))
    print(line, flush=True)
    return section, params, sizes

def pack(cmds, params):
    """Packed commands: four command bytes a word, then their
    parameters. cmds is each command's id, params their parameter
    words, in order."""
    cmds = np.asarray(cmds, np.uint32)
    counts = PARAMS[cmds]
    group = np.arange(len(cmds)) // 4
    ngroups = int(group[-1]) + 1 if len(cmds) else 0
    head = np.zeros(ngroups, np.uint32)
    np.bitwise_or.at(head, group, cmds << (8 * (np.arange(len(cmds)) % 4)))
    per_group = np.bincount(group, weights=counts,
                            minlength=ngroups).astype(np.int64)
    head_at = np.arange(ngroups) + np.cumsum(per_group) - per_group
    before = np.cumsum(counts) - counts
    first = before[group * 4]
    starts = head_at[group] + 1 + before - first
    out = np.zeros(ngroups + int(counts.sum()), np.uint32)
    out[head_at] = head
    owner = np.repeat(np.arange(len(cmds)), counts)
    out[starts[owner] + np.arange(len(owner)) - before[owner]] = params
    return out


def texcoords(uvs, w, h):
    """Each corner's TEXCOORD word: 12.4 texels, each triangle moved by
    whole repeats so its least is in the first."""
    u = uvs[..., 0] * (w * TEXEL_UNIT)[:, None]
    v = uvs[..., 1] * (h * TEXEL_UNIT)[:, None]
    u -= (np.floor(u.min(axis=1) / (w * TEXEL_UNIT)) * w * TEXEL_UNIT)[:, None]
    v -= (np.floor(v.min(axis=1) / (h * TEXEL_UNIT)) * h * TEXEL_UNIT)[:, None]
    u = np.clip(np.rint(u), -TEXCOORD_MOST, TEXCOORD_MOST).astype(np.int64)
    v = np.clip(np.rint(v), -TEXCOORD_MOST, TEXCOORD_MOST).astype(np.int64)
    return (v & 0xFFFF) << 16 | u & 0xFFFF


def channels(colours):
    """15-bit colours' red, green and blue, along a new last axis."""
    return np.stack([colours >> shift & 31 for shift in (0, 5, 10)], axis=-1)


def quad_of(a, b, place, uvs, rgb, size):
    """The quad triangles a and b make, or None: its corners in order, as
    (triangle, corner) each, turning as a's do, and the whole repeats that
    move b's texture coordinates onto a's."""
    at = {tuple(p): i for i, p in enumerate(place[a])}
    shared = [(at[tuple(p)], j) for j, p in enumerate(place[b])
              if tuple(p) in at]
    if len(shared) != 2 or shared[0][0] == shared[1][0]:
        return None
    (i0, j0), (i1, j1) = shared
    i2, j2 = 3 - i0 - i1, 3 - j0 - j1
    off = np.rint(uvs[b, j0] - uvs[a, i0])
    for i, j in shared:
        if (np.abs((uvs[b, j] - off - uvs[a, i]) * size).max() >
                TEXEL_SLACK / 2 or
                np.abs(rgb[a, i] - rgb[b, j]).max() > COLOUR_SLACK // 2):
            return None
    # b's far corner as s and t along a's sides from a's far corner
    sides = (place[a, [i0, i1]] - place[a, i2]).astype(float)
    far = (place[b, j2] - place[a, i2]).astype(float)
    normal = np.cross(sides[0], sides[1])
    length = np.linalg.norm(normal)
    if not length or abs(far @ normal) > FLAT * length:
        return None
    s, t = np.linalg.lstsq(sides.T, far, rcond=None)[0]
    # convex: across the shared edge, between a's sides
    if min(s, t) <= 1e-3 or s + t <= 1 + 1e-3:
        return None
    for values, got, slack in (
            (uvs[a] * size, (uvs[b, j2] - off) * size, TEXEL_SLACK),
            (rgb[a], rgb[b, j2], COLOUR_SLACK)):
        run_on = values[i2] + s * (values[i0] - values[i2]) + \
            t * (values[i1] - values[i2])
        if np.abs(run_on - got).max() > slack:
            return None
    ring = ((a, i2), (a, i0), (b, j2), (a, i1))
    if (i0 - i2) % 3 != 1:
        ring = ring[:1] + ring[:0:-1]
    return ring, off


def quads(place, uvs, rgb, size):
    """Pairs a texture's triangles into flat quads, those with the longest
    shared edge first. The quads (quad_of()) and the triangles left."""
    edges = {}
    for i, tri in enumerate(place.tolist()):
        for k in range(3):
            ends = tuple(sorted((tuple(tri[k]), tuple(tri[(k + 1) % 3]))))
            edges.setdefault(ends, []).append(i)
    used = np.zeros(len(place), bool)
    out = []
    for ends, tris in sorted(edges.items(), key=lambda e: -sum(
            (p - q) ** 2 for p, q in zip(*e[0]))):
        for n, a in enumerate(tris):
            for b in tris[n + 1:]:
                if used[a] or used[b]:
                    continue
                quad = quad_of(a, b, place, uvs, rgb, size)
                if quad:
                    used[a] = used[b] = True
                    out.append(quad)
    return out, np.flatnonzero(~used)


def match(a, b, size):
    """The texels of whole repeats that corner b's texture is past a's,
    where the two look the same, else None. A corner is (place, colour,
    texels, (triangle, corner))."""
    if a[0] != b[0] or any(
            abs(p - q) > COLOUR_SLACK // 2 for p, q in zip(a[1], b[1])):
        return None
    past = tuple(round((q - p) / s) * s for p, q, s in zip(a[2], b[2], size))
    if any(abs(q - d - p) > TEXEL_SLACK / 2
           for p, q, d in zip(a[2], b[2], past)):
        return None
    return past


def added(ring, a, b, turn, size):
    """The corners polygon ring adds to a strip that ends a, b, their
    texture moved on to the strip's, or None where it has not that side.
    turn is 1 where ring goes from a to b, -1 from b to a."""
    n = len(ring)
    for i in range(n):
        past = match(a, ring[i], size)
        if past is None:
            continue
        j = (i + turn) % n
        if match(b, ring[j], size) != past:
            continue
        rest = [ring[(i - turn) % n]]
        if n == 4:
            rest.append(ring[(j + turn) % n])
        return [(p, c, (t[0] - past[0], t[1] - past[1]), of)
                for p, c, t, of in rest]
    return None


def strips(rings, size):
    """Joins polygons of one shape, each its corners in order, into
    strips, starting at those with the fewest neighbours. Each strip's
    corners in the order sent, and how many polygons it is.

    Every polygon keeps the way its corners turn: where two surfaces lie
    on each other, the DS draws by which side faces the camera."""
    sides = [[frozenset((r[k - 1][0], r[k][0])) for k in range(len(r))]
             for r in rings]
    edges = {}
    for i, ring_sides in enumerate(sides):
        for side in ring_sides:
            edges.setdefault(side, []).append(i)
    # a strip's texture coordinates all come from one start
    reach = [TEXCOORD_MOST / TEXEL_UNIT - s for s in size]

    def walk(strip, taken):
        while True:
            a, b = strip[-2], strip[-1]
            # every second triangle of a strip is read backwards
            turn = -1 if len(rings[0]) == 3 and len(strip) % 2 else 1
            for j in edges.get(frozenset((a[0], b[0])), ()):
                if j in taken:
                    continue
                more = added(rings[j], a, b, turn, size)
                if more and all(
                        max(v) - min(v) <= r for v, r in zip(
                            zip(*(c[2] for c in strip + more)), reach)):
                    strip += more
                    taken.add(j)
                    break
            else:
                return

    used, out = set(), []
    for i in sorted(range(len(rings)),
                    key=lambda i: sum(len(edges[s]) for s in sides[i])):
        if i in used:
            continue
        ring, best, most = rings[i], [], set()
        order = (0, 1, 3, 2) if len(ring) == 4 else (0, 1, 2)
        for k in range(len(ring)):
            strip = [ring[(k + n) % len(ring)] for n in order]
            taken = used | {i}
            walk(strip, taken)
            # a strip of an odd number of triangles turns over reversed
            if len(ring) == 4 or not len(strip) % 2:
                strip.reverse()
                walk(strip, taken)
            if len(taken) > len(most):
                best, most = strip, taken
        out.append((best, len(most - used)))
        used = most
    return out


def batches(place, uvs, rgb, size):
    """A texture's triangles as (BEGIN_VTXS's shape, triangles, corners,
    texture coordinates), the last three a row for each run of vertices
    whose texture coordinates start in one repeat."""
    def corner(i, k, off=0):
        return (tuple(place[i, k].tolist()), tuple(rgb[i, k].tolist()),
                tuple(((uvs[i, k] - off) * size).tolist()), (int(i), k))

    pairs, single = quads(place, uvs, rgb, size)
    # the third corner is the second triangle's
    quad_rings = [[corner(i, k, off if n == 2 else 0)
                   for n, (i, k) in enumerate(c)] for c, off in pairs]
    tri_rings = [[corner(i, k) for k in range(3)] for i in single]
    out = []
    for rings, alone_shape, strip_shape in (
            (quad_rings, QUADS, QUAD_STRIP),
            (tri_rings, TRIANGLES, TRIANGLE_STRIP)):
        alone, joined = [], []
        for strip, n in strips(rings, size.tolist()):
            if n > 1:
                joined.append((strip_shape, [strip]))
            else:
                # a quad's strip order crosses its last two corners
                alone.append(strip[:2] + strip[:1:-1])
        if alone:
            out.append((alone_shape, alone))
        out += joined
    return [(shape,
             np.array([[c[3][0] for c in row] for row in rows]),
             np.array([[c[3][1] for c in row] for row in rows]),
             np.array([[c[2] for c in row] for row in rows]) / size)
            for shape, rows in out]


def vertices(col, tc, xy, z, colour):
    """The commands and parameter words of corners in order: their
    colours, texture coordinates and places. colour is the one set
    before them."""
    change = np.ones(len(col), bool)
    change[1:] = col[1:] != col[:-1]
    change[0] = col[0] != colour
    per = 2 + change
    at = np.cumsum(per) - per
    cmds = np.empty(int(per.sum()), np.int64)
    cmds[at[change]] = COLOR
    cmds[at + change] = TEXCOORD
    cmds[at + change + 1] = VTX_16
    nparam = 3 + change
    pat = np.cumsum(nparam) - nparam
    words = np.empty(int(nparam.sum()), np.int64)
    words[pat[change]] = col[change]
    words[pat + change] = tc
    words[pat + change + 1] = xy
    words[pat + change + 2] = z
    return cmds, words


def chunk_list(tris, place, uvs, colours, alphas, texs, params, sizes):
    """One chunk's commands, a group a texture: the opaque first, then
    the blended, the most opaque of a texture first. Its cost and its
    list."""
    order = np.lexsort((-alphas, texs, alphas < 31))
    alphas, texs = alphas[order], texs[order]
    place, uvs, colours = place[order], uvs[order], colours[order]
    known = (texs >= 0) & (texs < len(params))
    t = np.where(known, texs, -1)
    attr = (ATTR_SIDES | alphas << 16 |
            np.where(alphas == 31, OPAQUE_ID, BLENDED_ID) << 24)
    sizes = np.array(list(sizes) + [(8, 8)], np.int64)
    size = sizes[t]
    xy = (place[..., 1] & 0xFFFF) << 16 | place[..., 0] & 0xFFFF
    z = place[..., 2] & 0xFFFF
    rgb = channels(colours)
    param_of = np.array(list(params) + [0], np.int64)
    new = np.ones(len(t), bool)
    new[1:] = (attr[1:] != attr[:-1]) | (t[1:] != t[:-1])
    starts = list(np.flatnonzero(new)) + [len(t)]
    cmds, words, last_attr, colour, sent, polys = [], [], None, -1, 0, 0
    for a, b in zip(starts[:-1], starts[1:]):
        if attr[a] != last_attr:
            cmds.append(np.array([POLYGON_ATTR]))
            words.append(np.array([attr[a]]))
            last_attr = attr[a]
        cmds.append(np.array([TEXIMAGE_PARAM]))
        words.append(np.array([param_of[t[a]]]))
        for shape, who, corner, uv in batches(place[a:b], uvs[a:b],
                                              rgb[a:b], size[a]):
            n = len(who)
            tc = texcoords(uv, np.full(n, size[a, 0]), np.full(n, size[a, 1]))
            who = a + who
            col = colours[who, corner].reshape(-1)
            c, p = vertices(col, tc.reshape(-1), xy[who, corner].reshape(-1),
                            z[who, corner].reshape(-1), colour)
            colour = col[-1]
            sent += len(col)
            polys += {
                TRIANGLES: len(col) // 3,
                QUADS: len(col) // 4,
                TRIANGLE_STRIP: len(col) - 2,
                QUAD_STRIP: len(col) // 2 - 1,
            }[shape]
            cmds += [np.array([BEGIN_VTXS]), c]
            words += [np.array([shape]), p]
    out = pack(np.concatenate(cmds), np.concatenate(words))
    return max(polys, (sent + 2) // 3), (struct.pack('<I', len(out)) +
                                         out.astype('<u4').tobytes())


def start_place(floors):
    """A place to stand: the walkable square nearest the middle of all
    of them, on its lowest floor, in 1/256 yalm."""
    rows, cols = np.nonzero(floors.walkable)
    if not len(rows):
        return (0, 0, 0)
    mid_r, mid_c = rows.mean(), cols.mean()
    k = int(np.argmin((rows - mid_r) ** 2 + (cols - mid_c) ** 2))
    row, col = rows[k], cols[k]
    levels = floors.levels[row, col]
    y = float(np.nanmax(levels))
    return (int((col + floors.x0 + 0.5) * 256), int(y * 256),
            int((row + floors.z0 + 0.5) * 256))




def lifted(rgb):
    """Vertex colours no darker than LEAST_LIGHT of as they are: the
    game's shadows under roofs are near black, and the DS shows them bare
    when the camera comes in under the roof. The hue stays."""
    most = rgb.max(axis=-1, keepdims=True)
    floor = LEAST_LIGHT * 128
    grey = np.full_like(rgb, floor)
    scaled = rgb * (floor / np.maximum(most, 1e-9))
    return np.where(most >= floor, rgb, np.where(most > 0, scaled, grey))


def tile_lists(kept, params, sizes):
    """The lists: (column, row, height, packed list, its unpacked size)
    each, and each triangle's list and group in it, as list * 32 + group
    (-1 for one too far from its tile to be kept)."""
    corners = kept[0]
    mid = corners.mean(axis=1)
    col = np.floor(mid[:, 0] / TILE_YALMS).astype(int)
    row = np.floor(mid[:, 2] / TILE_YALMS).astype(int)
    band = np.floor(mid[:, 1] / BAND_YALMS).astype(int)
    cells = {}
    for i, key in enumerate(zip(row, col, band)):
        cells.setdefault(key, []).append(i)
    jobs, dropped = [], 0
    for (r, c, _), tris in sorted(cells.items()):
        # a stray vertex far outside the zone has no tile the file can name
        if not (-32768 <= c < 32768 and -32768 <= r < 32768):
            dropped += len(tris)
            continue
        jobs.append((r, c, np.array(tris)))
    out = []
    where = np.full(len(corners), -1, np.int64)
    workers = min(int(os.environ.get('PVS_WORKERS', os.cpu_count() or 1)),
                  max(1, len(jobs) // TILES_A_WORKER))
    if workers <= 1:
        share_lists(kept, params, sizes)
        made = map(tile_list, jobs)
    else:
        pool = multiprocessing.Pool(workers, share_lists,
                                    (kept, params, sizes))
        made = pool.imap(tile_list, jobs, chunksize=4)
    for item, groups, lost in made:
        for g, t in enumerate(groups):
            where[t] = len(out) * GROUPS_MOST + g
        out.append(item)
        dropped += lost
    if workers > 1:
        pool.close()
        pool.join()
    return out, dropped, where


def share_lists(kept, params, sizes):
    """What tile_list reads, set once a process."""
    SHARED['lists'] = kept, params, sizes


def tile_list(job):
    """One tile's list for tile_lists: its entry, each group's triangles
    and how many triangles were too far to keep."""
    r, c, tris = job
    kept, params, sizes = SHARED['lists']
    corners = kept[0]
    mid = corners[tris].mean(axis=1)
    # as mesh.bin keeps it, so the vertices sit where the DS puts them
    height = round(float(np.median(mid[:, 1])) * 16) / 16
    centre = np.array([(c + 0.5) * TILE_YALMS, height,
                       (r + 0.5) * TILE_YALMS])
    place = np.rint((corners[tris] - centre) * VERTEX_UNIT).astype(int)
    fits = np.abs(place).max(axis=(1, 2)) <= VERTEX_MOST
    tris, place = tris[fits], place[fits]
    cell = np.floor(mid[fits] / CELL_YALMS).astype(int)
    groups, members = [], []
    if len(tris):
        # np.unique sorts the cells as sorted() sorts their tuples
        _, which = np.unique(cell, axis=0, return_inverse=True)
        which = which.reshape(-1)
        for g in range(which.max() + 1):
            mine = which == g
            t = tris[mine]
            members.append(t)
            groups.append(group_of(t, place[mine], corners[t] - centre,
                                   kept[1:], params, sizes))
    data = struct.pack('<I', len(groups)) + b''.join(groups)
    return ((c, r, int(round(height * 16)), lz11.compress(data), len(data)),
            members, int((~fits).sum()))


def group_of(tris, place, rel, kept, params, sizes):
    """A list's group as mesh.bin has it, its triangles at place
    (VERTEX_UNIT) and rel (yalms) from the tile's middle."""
    uv, colours, tex, alpha31 = kept
    lo = np.floor(rel.min(axis=(0, 1)) * 16) - 1
    hi = np.ceil(rel.max(axis=(0, 1)) * 16) + 1
    cost, words = chunk_list(tris, place, uv[tris], colours[tris],
                             alpha31[tris], tex[tris], params, sizes)
    return struct.pack('<HH6h', 0xFFFF, min(cost, 0xFFFF),
                       *(int(v) for v in lo), *(int(v) for v in hi)) + words


def far_lists(kept, lists, where, params, sizes):
    """Each list's far copy, packed, and its unpacked size. A group none
    of whose triangles are left is empty."""
    corners, uv, colours, tex, alpha31 = kept
    ok = np.flatnonzero(where >= 0)
    left, at, attrs = far_nds.thinned(
        corners[ok], np.concatenate([uv, channels(colours)], axis=2)[ok],
        (tex * 32 + alpha31)[ok], where[ok])
    ids = ok[left]
    rgb = np.clip(np.rint(attrs[..., 2:]), 0, 31).astype(int)
    look = (attrs[..., :2], rgb[..., 0] | rgb[..., 1] << 5 | rgb[..., 2] << 10,
            tex[ids], alpha31[ids])
    group = where[ids]
    order = np.argsort(group, kind='stable')
    out = []
    for n, (c, r, height, _, _) in enumerate(lists):
        centre = np.array([(c + 0.5) * TILE_YALMS, height / 16,
                           (r + 0.5) * TILE_YALMS])
        first = n * GROUPS_MOST
        groups = []
        # a list can be empty: every triangle of it too far from the tile
        last = where[where // GROUPS_MOST == n].max(initial=first - 1)
        for g in range(first, int(last) + 1):
            a, b = np.searchsorted(group[order], [g, g + 1])
            tris = order[a:b]
            rel = at[tris] - centre
            place = np.rint(rel * VERTEX_UNIT).astype(int)
            fits = np.abs(place).max(axis=(1, 2), initial=0) <= VERTEX_MOST
            tris, rel, place = tris[fits], rel[fits], place[fits]
            groups.append(
                group_of(tris, place, rel, look, params, sizes)
                if len(tris) else struct.pack('<HH6hI', 0xFFFF, 0, *[0] * 6, 0))
        data = struct.pack('<I', len(groups)) + b''.join(groups)
        out.append((lz11.compress(data), len(data)))
    print(f'far copies: {len(ids)} of {len(ok)} triangles, '
          f'{sum(len(p) for p, _ in out) >> 10} KB', flush=True)
    return out


def kept_sights(path, lists):
    """What each cell sees, from an old mesh.bin, as cell_sights() gives
    it, or None if its lists are not these."""
    try:
        with open(path, 'rb') as f:
            data = f.read()
    except OSError:
        return None
    if data[:4] != b'XN3D' or struct.unpack_from('<H', data, 4)[0] not in (
            12, 13):
        return None
    if struct.unpack_from('<H', data, 6)[0] != pvs_nds.CELL_YALMS:
        return None
    size = ENTRY if data[4] == 12 else ENTRY_FAR
    at = 32 + struct.unpack_from('<I', data, 12)[0]
    count, lists_at, ncells, cells_at = struct.unpack_from('<4I', data, at)
    if count != len(lists):
        return None
    for n, (c, r, height, packed, whole) in enumerate(lists):
        c0, r0, h0, start, length, whole0 = struct.unpack_from(
            '<2hiIII', data, lists_at + n * size)
        start += lists_at + count * size
        if (c, r, height, whole) != (c0, r0, h0, whole0) or \
                lz11.decompress(packed) != lz11.decompress(
                    data[start:start + length]):
            return None
    out = []
    for n in range(ncells):
        x, z, level, _, start, length, whole = struct.unpack_from(
            '<3hHIII', data, cells_at + n * 20)
        start += cells_at + ncells * 20
        seen = lz11.decompress(data[start:start + length]) if whole else b''
        masks = [(k, lo | hi << 64) for k, _, lo, hi in
                 struct.iter_unpack('<HHQQ', seen)]
        out.append(((x, z, level / 16), masks))
    return out


def leaf_lists(moving, owner, keep, kept, params, sizes):
    """doors.bin's entry for each moving leaf, and which triangles are
    left for the map. A leaf too big for its vertices stays in the map."""
    corners, uv, colours, tex, alpha31 = kept
    still = keep.copy()
    out = []
    for leaf in moving:
        mine = np.flatnonzero(keep & np.isin(owner, leaf.instances))
        if not mine.size:
            continue
        rel = corners[mine] - np.array(leaf.hinge)
        place = np.rint(rel * VERTEX_UNIT).astype(int)
        if np.abs(place).max() > VERTEX_MOST:
            continue
        still[mine] = False
        cost, words = chunk_list(mine, place, uv[mine], colours[mine],
                                 alpha31[mine], tex[mine], params, sizes)
        reach = int(np.ceil(np.linalg.norm(rel, axis=2).max() * 16))
        out.append((leaf, reach, cost, words))
    return out, still


def cell_sights(corners, mat, where, floors, tables=None, name='zone'):
    """Each walkable cell's (column, row, level) and what it sees: its
    lists' numbers with a bit for each of their groups it sees, as
    pvs_nds.seen_groups() finds them, with its tables when given."""
    started = time.time()
    see = (mat & (map_nds.BLENDED | map_nds.ALPHA_TEST)) != 0
    ok = where >= 0
    cells = pvs_nds.cells_of(floors)
    seen = pvs_nds.seen_groups(
        corners[ok], where[ok], see[ok], cells,
        lambda n, of: print(f'cell {n} of {of}', flush=True), tables, name)
    out = []
    for cell, groups in zip(cells, seen):
        masks = {}
        for g in groups:
            masks[int(g) // GROUPS_MOST] = masks.get(
                int(g) // GROUPS_MOST, 0) | 1 << int(g) % GROUPS_MOST
        out.append((cell, sorted(masks.items())))
    sent = [len(m) for _, m in out]
    print(f'{len(cells)} cells, {np.mean(sent) if sent else 0:.0f} lists '
          f'each, {time.time() - started:.0f} s', flush=True)
    return out


def stage(name, since):
    """Prints how long a stage of main() took. Returns the time now."""
    now = time.time()
    print(f'stage {name}: {now - since:.1f} s', flush=True)
    return now


def main(argv=None):
    args = parse_args(argv)
    since = time.time()
    owner = []
    models = {} if args.whole_props else props_nds.thinned(args.dump)
    extra = []
    if not args.whole_plants:
        plants, extra = impostor_nds.plants(args.dump)
        models.update(plants)
    corners, uv, col, tex, mat, raw = map_nds.read_dump(args.dump, owner,
                                                        models, extra)
    owner = np.concatenate(owner)
    area = np.linalg.norm(np.cross(corners[:, 1] - corners[:, 0],
                                   corners[:, 2] - corners[:, 0]),
                          axis=1) / 2
    # black triangles are the game's backs of walls and floors it does
    # not draw, unless textured: those are floors in deep shadow, which
    # lifted() lights
    textured = (tex >= 0) & (tex < len(raw))
    lit = ((col[..., :3].max(axis=(1, 2)) > 0) | textured) & \
        (area > LEAST_AREA)
    corners, uv, col, tex, mat, owner = (
        a[lit] for a in (corners, uv, col, tex, mat, owner))
    floors = map_nds.floors_of(args)
    since = stage('read', since)
    blended = (mat & map_nds.BLENDED) != 0
    # a blended ground layer shows as much as its vertices' alpha, four
    # times over, as the game's
    alpha = np.where(blended, np.clip(col[..., 3].mean(axis=1) * 4 / 255,
                                      0, 1), 1.0)
    alpha31 = np.rint(alpha * 31).astype(int)
    keep = alpha31 > 0
    print(f'{len(corners)} triangles lit, {int(keep.sum())} kept',
          flush=True)
    # a texture drawn blended and not blended gets a copy for the blended:
    # only that one is cut out by its texels' alpha (pack_textures())
    valid = (tex >= 0) & (tex < len(raw))
    for t in sorted(set(tex[blended & valid].tolist()) &
                    set(tex[~blended & valid].tolist())):
        raw.append(raw[t])
        tex[blended & (tex == t)] = len(raw) - 1
    # a texture is cut out only where most of its triangles are alpha
    # tested: the game draws the others opaque, whatever its alpha says
    mats_of, cutting, total = {}, {}, {}
    for t, m in zip(tex[keep], mat[keep]):
        t, m = int(t), int(m)
        mats_of[t] = mats_of.get(t, 0) | (m & ~map_nds.ALPHA_TEST)
        total[t] = total.get(t, 0) + 1
        cutting[t] = cutting.get(t, 0) + (m & map_nds.ALPHA_TEST)
    for t, n in cutting.items():
        if n * 2 > total[t]:
            mats_of[t] |= map_nds.ALPHA_TEST
    # the screen each texture covers, at SCALE pixels a yalm
    c = corners[keep]
    area = np.linalg.norm(np.cross(c[:, 1] - c[:, 0], c[:, 2] - c[:, 0]),
                          axis=1) / 2 * SCALE * SCALE
    areas = np.zeros(len(raw))
    t = tex[keep]
    ok = (t >= 0) & (t < len(raw))
    np.add.at(areas, t[ok], area[ok])
    blob, params, sizes = pack_textures(
        raw, mats_of, list(areas), texel_density(raw, uv[keep], t, area))
    since = stage('textures', since)
    # vertex colours light textures up to twice over, 128 for as they are;
    # the DS's 31 leaves them as they are. Untextured triangles are the
    # game's dark fill under walkways: they stay as dark as they are.
    textured = ((tex >= 0) & (tex < len(raw)))[:, None, None]
    rgb = np.where(textured, lifted(col[..., :3]), col[..., :3])
    col5 = np.clip(np.rint(rgb / 128 * 31), 0, 31).astype(int)
    colours = col5[..., 0] | col5[..., 1] << 5 | col5[..., 2] << 10
    moving = []
    if args.game and args.zone is not None:
        moving = doors_nds.find(args.game, args.image, args.zone, args.dump)
    since = stage('doors', since)
    kept = (corners, uv, colours, tex, alpha31)
    leaves, still = leaf_lists(moving, owner, keep, kept, params, sizes)
    lists, dropped, where = tile_lists(tuple(a[still] for a in kept), params,
                                       sizes)
    packed = sum(len(item[3]) for item in lists)
    print(f'{len(lists)} lists, {packed >> 10} KB, '
          f'{dropped} too far from their tile', flush=True)
    since = stage('lists', since)
    cells = None
    if args.keep_sights:
        cells = kept_sights(os.path.join(args.out, 'mesh.bin'), lists)
        print('sights kept' if cells else 'sights not kept: other lists',
              flush=True)
    if not cells:
        name = os.path.splitext(os.path.basename(args.dump))[0]
        cells = cell_sights(corners[still], mat[still], where, floors,
                            args.sights, name)
    since = stage('sights', since)
    far = None
    if args.far:
        far = far_lists(tuple(a[still] for a in kept), lists, where, params,
                        sizes)
        since = stage('far', since)
    write_mesh(args.out, (SCALE, len(sizes), blob, start_place(floors)),
               lists, cells, far)
    doors_nds.write(args.out, leaves)
    stage('write', since)


def write_mesh(out, head_parts, lists, cells, far=None):
    scale, ntex, blob, start = head_parts
    head = struct.pack('<4sHHHHI3iHH', b'XN3D', 13 if far else 12,
                       pvs_nds.CELL_YALMS, ntex,
                       fixed8(scale), len(blob), *start, 0, TILE_YALMS)
    rows, bodies, at = [], [], 0
    for n, (c, r, height, packed, whole) in enumerate(lists):
        row = struct.pack('<2hiIII', c, r, height, at, len(packed), whole)
        bodies.append(packed)
        at += len(packed)
        if far:
            row += struct.pack('<III', at, len(far[n][0]), far[n][1])
            bodies.append(far[n][0])
            at += len(far[n][0])
        else:
            row += bytes(4)
        rows.append(row)
    # the cells by row, column and level, and what each sees
    cells = sorted(cells, key=lambda cs: (cs[0][1], cs[0][0], cs[0][2]))
    sights, places, sat = [], [], 0
    for (x, z, level), masks in cells:
        data = b''.join(struct.pack('<HHQQ', k, 0, m & (1 << 64) - 1,
                                    m >> 64) for k, m in masks)
        packed = lz11.compress(data) if data else b''
        places.append(struct.pack('<3hHIII', x, z, int(round(level * 16)),
                                  0, sat, len(packed), len(data)))
        sights.append(packed)
        sat += len(packed)
    lists_at = len(head) + len(blob) + 16
    cells_at = lists_at + sum(len(row) for row in rows) + at
    table = struct.pack('<4I', len(lists), lists_at, len(cells), cells_at)
    os.makedirs(out, exist_ok=True)
    with open(os.path.join(out, 'mesh.bin'), 'wb') as f:
        f.write(head + blob + table + b''.join(rows) + b''.join(bodies) +
                b''.join(places) + b''.join(sights))
    size = os.path.getsize(os.path.join(out, 'mesh.bin'))
    print(f'{out}/mesh.bin: textures {len(blob) >> 10} KB, sights '
          f'{sat >> 10} KB, {size >> 10} KB in all', flush=True)


def fixed8(v):
    return int(round(v * 256))


if __name__ == '__main__':
    sys.exit(main())
