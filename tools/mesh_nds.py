"""Makes a zone's 3D map for the DS: the triangles the map's camera may
see from any turn, as ready display lists, and its textures shrunk to
fit the DS.

  py -3.12 tools/mesh_nds.py <zone dump .xizd> <navmesh .nav> <map.json>
      --out <dir> [--rooms <rooms.json>] [--indoor]
      [--npcs <npc_list.sql> --places <places.tsv> --zone N]

The camera looks down at the map's pitch and turns freely; under a
roof it comes down to COVER_PITCH and in under the roof. The zone is
drawn on the GPU from SAMPLES turns, 45 degrees apart, at both pitches,
and a triangle is kept with a bit for each turn it covers a pixel from.
The client draws, for its turn, the triangles of the two turns either
side of it.

As the 2D map, it splits the zone at the map's cut above the floor, a
triangle across that height clipped at it: what is over it is roofs.
The camera under a roof leaves those over the player behind it, and
the ground under them shows: a triangle is kept for a turn when it
shows from it with or without the roofs.

The triangles go into world tiles of TILE_YALMS square by their middle,
and by height in bands of BAND_YALMS, ground and roofs apart. A tile's
list is a group for each set of turns its triangles show from, each
with its box, so the client sends only those that show.

The covered squares say where the player is under something, and how
high: a floor and roof height for each yalm square of a room
(tools/rooms_nds.py) or with a roof at most COVER_YALMS over it.
--indoor marks a zone covered all over, a dungeon.

<out>/mesh.bin, little-endian:
  "XN3D", version (u16, 9), the turns sampled (u16), how many textures
  (u16), the scale (u16, pixels a yalm, 8.8 fixed), the textures'
  bytes (u32), a place to stand (3 x s32, 1/256 yalm: the walkable
  square nearest the middle of them), flags (u16: FLAG_INDOOR indoors
  all over, FLAG_COVER_ROW the masks' second row at COVER_PITCH),
  TILE_YALMS (u16), then the textures: the bytes of texture memory's
  three slots that are used and of the colour pairs (4 x u32), then
  each slot's from its start and the pairs (tools/tex4x4_nds.py), then
    how many lists (u32), where they start (u32, from the file's
    start), how many tiles with rooms (u32), where they start (u32)
  then for each list, by tile row (z) then column (x):
    the tile's column and row (s16 each), its middle's height (s32,
    1/16 yalm, the game's y), where its list starts past the lists'
    table (u32), its bytes packed (u32) and unpacked (u32), its kind
    (u32: GROUND or ROOF)
  then the lists, LZ11 (tools/lz11.py). Unpacked, a list is how many
  groups it has (u32), then each group: the turns it shows from (u16,
  a bit each, SAMPLES at the map's pitch and then SAMPLES at
  COVER_PITCH), 0 (u16), its box (6 x s16: least x, y, z then most,
  1/16 yalm from the tile's middle), then its
  own list: its length in words (u32) then the words. Then the tiles
  with covered squares, by row then column: first each one's column and
  row (s16 each), then for each, its yalm squares row by row (z then
  x), each the covered floor there and the lowest roof over it (s16
  each, 1/16 yalm, the game's y), NO_ROOM where there is none.

A list's vertices are in yalms from its tile's middle, VERTEX_UNIT to a
yalm (VTX_16).
"""
import argparse
import json
import os
import struct
import sys

import moderngl
import numpy as np

import gpu_raster
import lz11
import map_nds
import sprite_nds
import tex4x4_nds

# the map's camera draws this many pixels a yalm finer when it looks
# for the triangles that show
SUPERSAMPLE = 2
TILE = 4096
# the sizes textures had as direct colour in banks A to C, which none
# goes below compressed
TEXTURE_BYTES = 384 * 1024
TEXTURE_SMALLEST, TEXTURE_LARGEST = 8, 256
# a texture shrinks by this much first, then the largest halve until
# they all fit
TEXTURE_SHRINK = 2
# a list's kind: the ground, or what is over the cut
GROUND, ROOF = 0, 1
# pixels a yalm, as the sprites are drawn
SCALE = 16
# a list's entry in mesh.bin
ENTRY = 24
# the camera's turns sampled for what shows, from the first
SAMPLES = 8
FIRST_TURN = 45.0
# the camera's pitch under a roof, where it comes down under it: a
# second row of samples, mask bits SAMPLES and on
COVER_PITCH = 15.0
# mesh.bin's flags: indoors all over, and the masks have the second row
FLAG_INDOOR, FLAG_COVER_ROW = 1, 2
# world tiles, and the height bands they are split into (yalms)
TILE_YALMS = 16
BAND_YALMS = 32
# a room square with no room
NO_ROOM = 0x7FFF
# how far over the floor a roof still covers it, yalms
COVER_YALMS = 24
# VTX_16: 4.12 fixed, 8 yalms a unit: 512 a yalm
VERTEX_UNIT = 512
# a list's groups at most: the DS keeps each one's box
GROUPS = 16
# the darkest a vertex is lit, a share of as the texture is
LEAST_LIGHT = 0.4
VERTEX_MOST = 32767
# TEXCOORD: 12.4 fixed texels
TEXEL_UNIT = 16
TEXCOORD_MOST = 32767

COLOR, TEXCOORD, VTX_16 = 0x20, 0x22, 0x23
POLYGON_ATTR, TEXIMAGE_PARAM, BEGIN_VTXS = 0x29, 0x2A, 0x40
# each command's parameter words, by its id
PARAMS = np.zeros(256, np.int64)
PARAMS[[COLOR, TEXCOORD, VTX_16, POLYGON_ATTR, TEXIMAGE_PARAM,
        BEGIN_VTXS]] = [1, 1, 2, 1, 1, 1]
# both sides shown, polygons through the far plane clipped, not dropped
ATTR_SIDES = 3 << 6 | 1 << 13
OPAQUE_ID, BLENDED_ID = 1, 2

VISIBLE_VS = '''
#version 330
in vec3 place;
uniform vec3 right;
uniform vec3 up;
uniform vec3 forward;
uniform vec2 start;
uniform vec2 size;
uniform float px;
uniform vec2 depths;
void main() {
    float sx = dot(place, right) * px - start.x;
    float sy = -dot(place, up) * px - start.y;
    float z = dot(place, forward);
    gl_Position = vec4(sx / size.x * 2.0 - 1.0, 1.0 - sy / size.y * 2.0,
                       (z - depths.x) / (depths.y - depths.x) * 2.0 - 1.0,
                       1.0);
}
'''
VISIBLE_FS = '''
#version 330
uniform int base;
out uint id;
void main() { id = uint(gl_PrimitiveID + base + 1); }
'''


def parse_args(argv=None):
    ap = argparse.ArgumentParser(
        description=__doc__.split('\n', maxsplit=1)[0])
    ap.add_argument('dump')
    ap.add_argument('nav')
    ap.add_argument('map', help="the zone's map.json, from tools/map_nds.py")
    ap.add_argument('--out', required=True)
    ap.add_argument('--rooms', help="the zone's rooms.json, from "
                    'tools/rooms_nds.py')
    ap.add_argument('--indoor', action='store_true',
                    help='the zone is indoors all over: a dungeon')
    ap.add_argument('--npcs', help='as tools/map_nds.py')
    ap.add_argument('--places', help='as tools/map_nds.py')
    ap.add_argument('--zone', type=int)
    return ap.parse_args(argv)

def clip_side(points, heights, cut, low):
    """The polygon of a triangle's corners points (3, k), each a place
    and what goes with it, that is at most cut above the floor (low) or
    over it, as Sutherland and Hodgman clip it."""
    out = []
    for i in range(3):
        a, b = points[i], points[(i + 1) % 3]
        ha, hb = heights[i], heights[(i + 1) % 3]
        if (ha <= cut) == low:
            out.append(a)
        if (ha <= cut) != (hb <= cut):
            t = (cut - ha) / (hb - ha)
            out.append(a + (b - a) * t)
    return out


def split_triangles(zone, floors, cut):
    """The zone's triangles, those across the cut split at it, and which
    of them are over it: roofs."""
    corners, uv, col, tex, mat = zone
    heights = floors.height_over(corners[..., 0], corners[..., 1],
                                 corners[..., 2])
    low = heights <= cut
    whole = low.all(axis=1) | (~low).all(axis=1)
    keep = [arr[whole] for arr in zone]
    high = [(~low[whole]).all(axis=1)]
    added = [[] for _ in zone]
    for i in np.flatnonzero(~whole):
        points = np.concatenate([corners[i], uv[i], col[i]], axis=1)
        for side in (True, False):
            poly = clip_side(points, heights[i], cut, side)
            for k in range(1, len(poly) - 1):
                tri = np.array([poly[0], poly[k], poly[k + 1]])
                added[0].append(tri[:, :3])
                added[1].append(tri[:, 3:5])
                added[2].append(tri[:, 5:9])
                added[3].append(tex[i])
                added[4].append(mat[i])
                high.append(np.array([not side]))
    if added[0]:
        keep = [np.concatenate([k, np.array(a)]) for k, a in zip(keep, added)]
    return keep, np.concatenate(high)


def seen_triangles(corners, blended, basis, scale):
    """Which triangles cover a pixel, SUPERSAMPLE times as fine. The
    blended ones are looked for over the opaque ones, which they do not
    hide."""
    ctx, _ = gpu_raster.context()
    prog = ctx.program(vertex_shader=VISIBLE_VS, fragment_shader=VISIBLE_FS)
    right, up, forward = basis
    px = scale * SUPERSAMPLE
    sx = corners @ right * px
    sy = -(corners @ up) * px
    z = corners @ forward
    near, far = float(z.min() - 1), float(z.max() + 1)
    for name, v in (('right', right), ('up', up), ('forward', forward)):
        prog[name].value = tuple(float(a) for a in v)
    prog['px'].value = px
    prog['depths'].value = (near, far)
    prog['size'].value = (TILE, TILE)
    prog['base'].value = 0
    ids = ctx.texture((TILE, TILE), 1, dtype='u4')
    depth = ctx.depth_texture((TILE, TILE))
    fbo = ctx.framebuffer([ids], depth)
    groups = [np.flatnonzero(~blended), np.flatnonzero(blended)]
    arrays, made = [], [prog, ids, depth, fbo]
    for order in groups:
        if not len(order):
            arrays.append(None)
            continue
        vbo = ctx.buffer(corners[order].astype('f4').tobytes())
        arrays.append(ctx.vertex_array(prog, [(vbo, '3f', 'place')]))
        made += [vbo, arrays[-1]]
    seen = np.zeros(len(corners), bool)
    zero = np.zeros(TILE * TILE, np.uint32).tobytes()
    ctx.enable(moderngl.DEPTH_TEST)
    for ty in np.arange(sy.min(), sy.max(), TILE):
        for tx in np.arange(sx.min(), sx.max(), TILE):
            prog['start'].value = (float(tx), float(ty))
            fbo.use()
            fbo.clear(depth=1.0)
            for k, (order, vao) in enumerate(zip(groups, arrays)):
                if not len(order):
                    continue
                ids.write(zero)
                fbo.depth_mask = k == 0
                vao.render(moderngl.TRIANGLES)
                got = np.frombuffer(ids.read(), np.uint32)
                hit = np.zeros(len(order) + 1, bool)
                hit[got] = True
                seen[order[hit[1:]]] = True
            fbo.depth_mask = True
    # a zone is drawn from many turns: each pass gives back its memory
    for thing in made:
        thing.release()
    return seen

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
    """Each texture's texels, at full size, for each screen pixel of its
    most magnified quarter (by screen), from its triangles' texture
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
                                                   weight[-1] / 4)]))
    return out


def pack_textures(raw, mats_of, areas, density):
    """The textures' section of mesh.bin, each one's TEXIMAGE_PARAM (0
    for one the DS cannot show) and size: compressed (tools/tex4x4_nds.py)
    where that draws them better than direct colour does. areas are the
    screen pixels each texture covers, density its texels for each
    (texel_density())."""
    cut_of = {i: bool(m & map_nds.ALPHA_TEST) for i, m in mats_of.items()}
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


def chunk_list(tris, place, uvs, colours, alphas, texs, params, sizes):
    """One chunk's commands, a group a texture: the opaque first, then
    the blended, the most opaque of a texture first."""
    order = np.lexsort((-alphas, texs, alphas < 31))
    alphas, texs = alphas[order], texs[order]
    place, uvs, colours = place[order], uvs[order], colours[order]
    known = (texs >= 0) & (texs < len(params))
    t = np.where(known, texs, -1)
    attr = (ATTR_SIDES | alphas << 16 |
            np.where(alphas == 31, OPAQUE_ID, BLENDED_ID) << 24)
    sizes = np.array(list(sizes) + [(8, 8)], np.int64)
    w, h = sizes[t, 0], sizes[t, 1]
    tc = texcoords(uvs, w, h)
    xy = (place[..., 1] & 0xFFFF) << 16 | place[..., 0] & 0xFFFF
    z = place[..., 2] & 0xFFFF
    param_of = np.array(list(params) + [0], np.int64)
    new = np.ones(len(t), bool)
    new[1:] = (attr[1:] != attr[:-1]) | (t[1:] != t[:-1])
    starts = list(np.flatnonzero(new)) + [len(t)]
    cmds, words, last_attr, colour = [], [], None, -1
    for a, b in zip(starts[:-1], starts[1:]):
        if attr[a] != last_attr:
            cmds.append(np.array([POLYGON_ATTR]))
            words.append(np.array([attr[a]]))
            last_attr = attr[a]
        cmds.append(np.array([TEXIMAGE_PARAM, BEGIN_VTXS]))
        words.append(np.array([param_of[t[a]], 0]))
        col = colours[a:b].reshape(-1)
        change = np.ones(len(col), bool)
        change[1:] = col[1:] != col[:-1]
        change[0] = col[0] != colour
        colour = col[-1]
        per = 2 + change
        at = np.cumsum(per) - per
        c = np.empty(int(per.sum()), np.int64)
        c[at[change]] = COLOR
        c[at + change] = TEXCOORD
        c[at + change + 1] = VTX_16
        nparam = 3 + change
        pat = np.cumsum(nparam) - nparam
        p = np.empty(int(nparam.sum()), np.int64)
        p[pat[change]] = col[change]
        p[pat + change] = tc[a:b].reshape(-1)
        p[pat + change + 1] = xy[a:b].reshape(-1)
        p[pat + change + 2] = z[a:b].reshape(-1)
        cmds.append(c)
        words.append(p)
    out = pack(np.concatenate(cmds), np.concatenate(words))
    return struct.pack('<I', len(out)) + out.astype('<u4').tobytes()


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


def turn_masks(zone, high, alpha31, pitch, scale):
    """For each triangle, a bit for each sampled turn it is kept for, at
    the map's pitch and then at COVER_PITCH: the ground when it shows
    with or without the roofs, the roofs when they show."""
    corners, _, _, _, mat = zone
    blended = (mat & map_nds.BLENDED) != 0
    low = np.flatnonzero(~high)
    masks = np.zeros(len(corners), np.int64)
    for row, p in enumerate((pitch, COVER_PITCH)):
        for k in range(SAMPLES):
            basis = sprite_nds.camera_basis(
                p, FIRST_TURN + k * 360 / SAMPLES)
            seen = seen_triangles(corners, blended, basis, scale)
            under = np.zeros(len(corners), bool)
            under[low] = seen_triangles(corners[low], blended[low], basis,
                                        scale)
            keep = (seen | under) & (~high | seen) & (alpha31 > 0)
            masks[keep] |= 1 << (row * SAMPLES + k)
            print(f'pitch {p:g} turn {k}: {int(keep.sum())} triangles',
                  flush=True)
    return masks


def merge_masks(masks):
    """The masks with the fewest kinds merged into their unions, at most
    GROUPS of them: a triangle drawn from more turns than it shows from
    costs a little time, one left out a hole."""
    kinds, counts = np.unique(masks, return_counts=True)
    groups = {int(m): int(n) for m, n in zip(kinds, counts)}
    into = {m: m for m in groups}

    def extra(a, b):
        u = a | b
        return (groups[a] * bin(u ^ a).count('1') +
                groups[b] * bin(u ^ b).count('1'))
    while len(groups) > GROUPS:
        small = min(groups, key=groups.get)
        other = min((m for m in groups if m != small),
                    key=lambda m, s=small: extra(s, m))
        union = small | other
        n = groups.pop(small) + groups.pop(other)
        groups[union] = groups.get(union, 0) + n
        for m, to in into.items():
            if to in (small, other):
                into[m] = union
    return np.array([into[int(m)] for m in masks], masks.dtype)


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
    """The lists: (column, row, height, kind, packed list, its unpacked
    size) each."""
    corners, uv, colours, tex, alpha31, kinds, masks = kept
    mid = corners.mean(axis=1)
    col = np.floor(mid[:, 0] / TILE_YALMS).astype(int)
    row = np.floor(mid[:, 2] / TILE_YALMS).astype(int)
    band = np.floor(mid[:, 1] / BAND_YALMS).astype(int)
    cells = {}
    for i, key in enumerate(zip(row, col, band, kinds)):
        cells.setdefault(key, []).append(i)
    out, dropped = [], 0
    for (r, c, _, kind), tris in sorted(cells.items()):
        tris = np.array(tris)
        height = float(np.median(mid[tris, 1]))
        centre = np.array([(c + 0.5) * TILE_YALMS, height,
                           (r + 0.5) * TILE_YALMS])
        place = np.rint((corners[tris] - centre) * VERTEX_UNIT).astype(int)
        fits = np.abs(place).max(axis=(1, 2)) <= VERTEX_MOST
        dropped += int((~fits).sum())
        tris, place = tris[fits], place[fits]
        groups = []
        merged = merge_masks(masks[tris])
        for m in np.unique(merged):
            mine = merged == m
            t, pl = tris[mine], place[mine]
            rel = corners[t] - centre
            lo = np.floor(rel.min(axis=(0, 1)) * 16) - 1
            hi = np.ceil(rel.max(axis=(0, 1)) * 16) + 1
            groups.append(struct.pack('<HH6h', int(m), 0,
                                      *(int(v) for v in lo),
                                      *(int(v) for v in hi)) +
                          chunk_list(t, pl, uv[t], colours[t], alpha31[t],
                                     tex[t], params, sizes))
        data = struct.pack('<I', len(groups)) + b''.join(groups)
        out.append((c, r, int(round(height * 16)), int(kind),
                    lz11.compress(data), len(data)))
    return out, dropped


def cover_floors(tiles, corners, floors):
    """Adds to tiles (as room_floors()) the roofs over their squares:
    each square's floor (a room's, else the lowest walkable level) gets
    the lowest roof at most COVER_YALMS over it, and becomes covered if
    it was not. corners are the roofs' (n, 3, 3). Returns how many
    squares a roof covers."""
    lowest = np.where(np.isnan(floors.levels), -np.inf,
                      floors.levels).max(axis=-1)
    rows, cols = lowest.shape
    roofed = set()
    for tri in corners:
        x0, z0 = np.floor(tri[:, [0, 2]].min(axis=0)).astype(int)
        x1, z1 = np.floor(tri[:, [0, 2]].max(axis=0)).astype(int)
        xs, zs = np.meshgrid(np.arange(x0, x1 + 1), np.arange(z0, z1 + 1))
        (ax, ay, az), (bx, by, bz), (cx, cy, cz) = tri
        det = (bz - cz) * (ax - cx) + (cx - bx) * (az - cz)
        if abs(det) < 1e-9:
            continue
        mx, mz = xs + 0.5, zs + 0.5
        u = ((bz - cz) * (mx - cx) + (cx - bx) * (mz - cz)) / det
        v = ((cz - az) * (mx - cx) + (ax - cx) * (mz - cz)) / det
        w = 1 - u - v
        inside = (u >= 0) & (v >= 0) & (w >= 0)
        y = u * ay + v * by + w * cy
        col = xs - int(floors.x0)
        row = zs - int(floors.z0)
        inside &= (col >= 0) & (col < cols) & (row >= 0) & (row < rows)
        for x, z, yy, c, r in zip(xs[inside], zs[inside], y[inside],
                                  col[inside], row[inside]):
            key = (int(x) // TILE_YALMS, int(z) // TILE_YALMS)
            k = (int(z) % TILE_YALMS * TILE_YALMS + int(x) % TILE_YALMS) * 2
            grid = tiles.get(key)
            floor = lowest[r, c] * 16
            if grid is not None and grid[k] != NO_ROOM:
                floor = grid[k]
            if not np.isfinite(floor) or not 0 < floor - yy * 16 <= \
                    COVER_YALMS * 16:
                continue
            if grid is None:
                grid = tiles[key] = np.full(TILE_YALMS * TILE_YALMS * 2,
                                            NO_ROOM, np.int16)
            grid[k] = int(round(floor))
            roof = int(round(yy * 16))
            # the game's y grows downward: the lowest roof, the greatest y
            if grid[k + 1] == NO_ROOM or roof > grid[k + 1]:
                grid[k + 1] = roof
            roofed.add((int(x), int(z)))
    return len(roofed)


def room_floors(path):
    """The rooms' floors by tile: {(column, row): s16 array of the yalm
    squares, row by row, each its floor and its roof (NO_ROOM where
    none is)}."""
    tiles = {}
    if not path or not os.path.exists(path):
        return tiles
    with open(path, encoding='utf-8') as f:
        rooms = json.load(f)
    for room in rooms:
        level = int(round(room['level'] * 16))
        for x, z in room['squares']:
            key = (x // TILE_YALMS, z // TILE_YALMS)
            grid = tiles.setdefault(
                key, np.full(TILE_YALMS * TILE_YALMS * 2, NO_ROOM, np.int16))
            k = ((z % TILE_YALMS) * TILE_YALMS + x % TILE_YALMS) * 2
            if grid[k] == NO_ROOM:
                grid[k] = level
    return tiles


def main(argv=None):
    args = parse_args(argv)
    with open(args.map, encoding='utf-8') as f:
        info = json.load(f)
    # the sprites' scale, whatever the 2D map was drawn at
    scale, pitch = SCALE, info['pitch']
    corners, uv, col, tex, mat, raw = map_nds.read_dump(args.dump)
    lit = col[..., :3].max(axis=(1, 2)) > 0
    floors = map_nds.floors_of(args)
    zone, high = split_triangles(
        (corners[lit], uv[lit], col[lit], tex[lit], mat[lit]), floors,
        info['cut'])
    corners, uv, col, tex, mat = zone
    blended = (mat & map_nds.BLENDED) != 0
    # a blended ground layer shows as much as its vertices' alpha, four
    # times over, as the game's
    alpha = np.where(blended, np.clip(col[..., 3].mean(axis=1) * 4 / 255,
                                      0, 1), 1.0)
    alpha31 = np.rint(alpha * 31).astype(int)
    print(f'{int(lit.sum())} triangles, {len(corners)} split at the cut',
          flush=True)
    masks = turn_masks(zone, high, alpha31, pitch, scale)
    keep = masks != 0
    mats_of = {}
    for t, m in zip(tex[keep], mat[keep]):
        mats_of[int(t)] = mats_of.get(int(t), 0) | int(m)
    # the screen each texture covers from the first turn
    right, up, _ = sprite_nds.camera_basis(pitch, FIRST_TURN)
    sx = corners[keep] @ right * scale
    sy = -(corners[keep] @ up) * scale
    area = np.abs((sx[:, 1] - sx[:, 0]) * (sy[:, 2] - sy[:, 0]) -
                  (sx[:, 2] - sx[:, 0]) * (sy[:, 1] - sy[:, 0])) / 2
    areas = np.zeros(len(raw))
    t = tex[keep]
    ok = (t >= 0) & (t < len(raw))
    np.add.at(areas, t[ok], area[ok])
    blob, params, sizes = pack_textures(
        raw, mats_of, list(areas),
        texel_density(raw, uv[keep], t, area))
    # vertex colours light textures up to twice over, 128 for as they are;
    # the DS's 31 leaves them as they are
    # untextured triangles are the game's dark fill under walkways: they
    # stay as dark as they are
    textured = ((tex >= 0) & (tex < len(raw)))[:, None, None]
    rgb = np.where(textured, lifted(col[..., :3]), col[..., :3])
    col5 = np.clip(np.rint(rgb / 128 * 31), 0, 31).astype(int)
    colours = col5[..., 0] | col5[..., 1] << 5 | col5[..., 2] << 10
    kinds = np.where(high, ROOF, GROUND)
    lists, dropped = tile_lists(
        (corners[keep], uv[keep], colours[keep], tex[keep], alpha31[keep],
         kinds[keep], masks[keep]), params, sizes)
    rooms = room_floors(args.rooms)
    covered = cover_floors(rooms, corners[keep][kinds[keep] == ROOF],
                           floors)
    packed = sum(len(c[4]) for c in lists)
    print(f'{int(keep.sum())} kept, {len(lists)} lists, {packed >> 10} KB, '
          f'{len(rooms)} tiles covered, {covered} squares under roofs, '
          f'{dropped} too far from their tile',
          flush=True)
    write_mesh(args.out, (scale, len(sizes), blob, start_place(floors),
                          FLAG_COVER_ROW |
                          (FLAG_INDOOR if args.indoor else 0)), lists, rooms)


def write_mesh(out, head_parts, lists, rooms):
    scale, ntex, blob, start, flags = head_parts
    head = struct.pack('<4sHHHHI3iHH', b'XN3D', 9, SAMPLES, ntex,
                       fixed8(scale), len(blob), *start, flags, TILE_YALMS)
    rows, bodies, at = [], [], 0
    for c, r, height, kind, packed, whole in lists:
        rows.append(struct.pack('<2hiIIII', c, r, height, at, len(packed),
                                whole, kind))
        bodies.append(packed)
        at += len(packed)
    keys = sorted(rooms, key=lambda cr: (cr[1], cr[0]))
    room_index = b''.join(struct.pack('<2h', c, r) for c, r in keys)
    room_grids = b''.join(rooms[k].astype('<i2').tobytes() for k in keys)
    lists_at = len(head) + len(blob) + 16
    rooms_at = lists_at + len(rows) * ENTRY + at
    table = struct.pack('<4I', len(lists), lists_at, len(keys), rooms_at)
    os.makedirs(out, exist_ok=True)
    with open(os.path.join(out, 'mesh.bin'), 'wb') as f:
        f.write(head + blob + table + b''.join(rows) + b''.join(bodies) +
                room_index + room_grids)
    size = os.path.getsize(os.path.join(out, 'mesh.bin'))
    print(f'{out}/mesh.bin: textures {len(blob) >> 10} KB, '
          f'{size >> 10} KB in all', flush=True)

def fixed8(v):
    return int(round(v * 256))


if __name__ == '__main__':
    sys.exit(main())
