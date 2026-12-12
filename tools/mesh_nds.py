"""Makes a zone's 3D map for the DS: the triangles the map's camera sees,
as ready display lists, and its textures shrunk to fit the DS.

  py -3.12 tools/mesh_nds.py <zone dump .xizd> <navmesh .nav> <map.json>
      --out <dir> [--npcs <npc_list.sql> --places <places.tsv> --zone N]

As the 2D map, it splits the zone at the map's cut above the floor, a
triangle across that height clipped at it: what is over it is roofs.
Each chunk has a list for its ground, what shows once the roofs are
gone, and one for its roofs, so the client can leave them out where the
player is under one.

The map's camera (tools/map_nds.py) is orthographic, and turns only by
whole views: --turns gives each view's turn. Within a view, whether a
triangle shows does not change as the camera pans. The zone is drawn
once from each view, a tile at a time on the GPU, and only the
triangles that cover a pixel are kept for it. That leaves a few hundred
in a screen where the zone has thousands.

A view's triangles go into 256 x 256 pixel chunks of its map by their
middle, each chunk a list of the DS geometry engine's packed commands
that the client sends with glCallList(). Its map's pixel (0, 0) is the
corner of what it shows, as the 2D map's origin is.

<out>/mesh.bin, little-endian:
  "XN3D", version (u16, 6), how many views (u16), how many textures
  (u16), the scale (u16, pixels a yalm, 8.8 fixed), the textures' bytes
  (u32), a place to stand (3 x s32, 1/256 yalm: the walkable square
  nearest the middle of them), 0 (u32), then the textures, each a DS direct colour picture (BGR555
  with the top bit set where the texel shows) one after another from
  texture memory's start, then for each view, VIEW_HEAD bytes:
    its turn (u16, degrees), 0 (u16), the camera's right, up and forward
    (9 x s16, 4.12 fixed), pixel (0, 0)'s place (2 x s32, as the 2D
    map's, whole chunks), how many chunks (u32), where its chunks start
    (u32, from the file's start), how many chunks with roofs (u32),
    where they start (u32), 0 (u16)
  then each view's chunks: for each, by row then column,
    column, row (s16 each), its middle's depth (s32, pixels along the
    camera's forward), where its list starts past the view's chunks
    (u32), its bytes packed (u32) and unpacked (u32), its kind (u32:
    GROUND or ROOF)
  then that view's lists, LZ11 (tools/lz11.py). Unpacked, a list is
  how many pieces it has (u32), then each piece (segments()): its box
  and its own list, its length in words (u32) then the words. Then its
  chunks with roofs, by row then column: first each one's column and
  row (s16 each), then
  each one's least roof depth (s32, pixels), then for each ROOF_CELL
  square cell, row by row, how much deeper than that the nearest roof
  in it is (u16), NO_ROOF where none shows.

A list's vertices are in pixels from its chunk's middle, 16 a pixel
(VTX_16), with depth along the camera's forward. The client places a
chunk with a translation and a scale of 256. A chunk deep enough to
need it has a list for each DEPTH_BAND of depth, one after another in
the table.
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

# the map's camera draws this many pixels a yalm finer when it looks
# for the triangles that show
SUPERSAMPLE = 2
TILE = 4096
# texture memory: banks A to C, as D holds the characters' (npc.c)
TEXTURE_BYTES = 384 * 1024
TEXTURE_SMALLEST, TEXTURE_LARGEST = 8, 256
# a texture shrinks by this much first, then the largest halve until
# they all fit
TEXTURE_SHRINK = 2
CHUNK = 256
# a chunk's list is pieces this many pixels square, sent on their own
SEGMENT = 64
# where roofs show is kept a cell of this many pixels a side, with the
# nearest one's depth
ROOF_CELL = 16
CELLS = CHUNK // ROOF_CELL
NO_ROOF = 0xFFFF
# a list's kind: the ground, or what is over the cut
GROUND, ROOF = 0, 1
# pixels a yalm, as the sprites are drawn
SCALE = 16
# a view's head in mesh.bin, and a chunk's entry
VIEW_HEAD = 48
ENTRY = 24
# a chunk's triangles are split by depth into bands this deep (pixels),
# each with its own middle, so all fit VTX_16
DEPTH_BAND = 1024
# VTX_16: 4.12 fixed, the client scales by 256, so 16 a pixel
VERTEX_UNIT = 16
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
DIRECT_COLOUR = 7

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
    ap.add_argument('--npcs', help='as tools/map_nds.py')
    ap.add_argument('--places', help='as tools/map_nds.py')
    ap.add_argument('--zone', type=int)
    ap.add_argument('--turns', default='45,135,225,315',
                    help="the camera's turns (degrees clockwise from north), "
                    'a view each')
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


def seen_triangles(corners, blended, basis, scale, roof=None):
    """Which triangles cover a pixel, SUPERSAMPLE times as fine. The
    blended ones are looked for over the opaque ones, which they do not
    hide. With roof, which triangles are roofs, also where opaque roofs
    show: ROOF_CELL map pixel cells (column, row, from the map's 0, 0
    without an origin) and the nearest roof's depth in each (pixels
    along the camera's forward)."""
    ctx, _ = gpu_raster.context()
    prog = ctx.program(vertex_shader=VISIBLE_VS, fragment_shader=VISIBLE_FS)
    right, up, forward = basis
    px = scale * SUPERSAMPLE
    step = ROOF_CELL * SUPERSAMPLE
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
    arrays = []
    for order in groups:
        if not len(order):
            arrays.append(None)
            continue
        vbo = ctx.buffer(corners[order].astype('f4').tobytes())
        arrays.append(ctx.vertex_array(prog, [(vbo, '3f', 'place')]))
    seen = np.zeros(len(corners), bool)
    cover = []
    zero = np.zeros(TILE * TILE, np.uint32).tobytes()
    ctx.enable(moderngl.DEPTH_TEST)
    # tiles start on a cell's edge, so cells never cross them
    x0 = np.floor(sx.min() / step) * step
    y0 = np.floor(sy.min() / step) * step
    for ty in np.arange(y0, sy.max(), TILE):
        for tx in np.arange(x0, sx.max(), TILE):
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
                if roof is not None and k == 0:
                    d = np.frombuffer(depth.read(), np.float32)
                    cover.append(roof_depths(got, d, order, roof, (tx, ty),
                                             (near, far, scale)))
            fbo.depth_mask = True
    if roof is None:
        return seen
    if cover:
        cover = tuple(np.concatenate(a) for a in zip(*cover))
    else:
        cover = (np.zeros(0, np.int64),) * 2 + (np.zeros(0),)
    return seen, cover


def roof_depths(got, depth, order, roof, at, depths):
    """The cells of a tile drawn from at where an opaque roof shows, and
    the nearest roof's depth in each, in pixels."""
    near, far, scale = depths
    img = got.reshape(TILE, TILE)[::-1]
    d = depth.reshape(TILE, TILE)[::-1]
    is_roof = np.zeros(img.shape, bool)
    shown = img > 0
    is_roof[shown] = roof[order[img[shown] - 1]]
    step = ROOF_CELL * SUPERSAMPLE
    n = TILE // step
    where = np.where(is_roof, (near + d * (far - near)) * scale, np.inf)
    least = where.reshape(n, step, n, step).min(axis=(1, 3))
    rows, cols = np.nonzero(np.isfinite(least))
    return (cols + int(round(at[0] / step)), rows + int(round(at[1] / step)),
            least[rows, cols])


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


def pack_textures(raw, mats_of, areas):
    """The textures' bytes and each one's TEXIMAGE_PARAM (0 for one the
    DS cannot show)."""
    textures = map_nds.Textures(raw)
    sizes = ds_sizes(raw, areas)
    blob, params = bytearray(), []
    for i, (w, h) in enumerate(sizes):
        levels = textures[i]
        if levels is None:
            params.append(0)
            continue
        img = shrink(levels[0], w, h)
        if mats_of.get(i, 0) & map_nds.ALPHA_TEST:
            shows = img[..., 3] > map_nds.ALPHA_REF
        else:
            shows = np.ones((h, w), bool)
        texels = bgr555(img[..., :3], shows)
        offset = len(blob)
        blob += texels.astype('<u2').tobytes()
        params.append(offset >> 3 | 1 << 16 | 1 << 17 |
                      (w.bit_length() - 4) << 20 |
                      (h.bit_length() - 4) << 23 | DIRECT_COLOUR << 26)
    return bytes(blob), params, sizes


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


def segments(tris, place, attrs, params, sizes):
    """A chunk's list as SEGMENT square pieces, by each triangle's middle,
    so the client sends the geometry engine only those on screen: how
    many (u32), then each one's box (4 x s16: left, top, right, bottom,
    pixels from the chunk's middle) and its list."""
    uv, colours, alpha31, tex = attrs
    mid = place[..., :2].mean(axis=1) / VERTEX_UNIT + CHUNK // 2
    piece = (np.clip(mid[:, 1] // SEGMENT, 0, CHUNK // SEGMENT - 1) *
             (CHUNK // SEGMENT) +
             np.clip(mid[:, 0] // SEGMENT, 0, CHUNK // SEGMENT - 1))
    out = []
    for k in np.unique(piece):
        mine = piece == k
        t, pl = tris[mine], place[mine]
        lo = np.floor(pl[..., :2].min(axis=(0, 1)) / VERTEX_UNIT) - 1
        hi = np.ceil(pl[..., :2].max(axis=(0, 1)) / VERTEX_UNIT) + 1
        out.append(struct.pack('<4h', int(lo[0]), int(lo[1]), int(hi[0]),
                               int(hi[1])) +
                   chunk_list(t, pl, uv[t], colours[t], alpha31[t], tex[t],
                              params, sizes))
    return struct.pack('<I', len(out)) + b''.join(out)


def view_lists(kept, cover, turn, pitch, scale, params, sizes):
    """One view's axes, origin, chunks (column, row, depth, kind, packed
    list, its unpacked size each) and roof cover ({(column, row): bits})."""
    corners, uv, colours, tex, alpha31, kinds = kept
    right, up, forward = sprite_nds.camera_basis(pitch, turn)
    sx = corners @ right * scale
    sy = -(corners @ up) * scale
    origin = (int(np.floor(sx.min() / CHUNK)) * CHUNK,
              int(np.floor(sy.min() / CHUNK)) * CHUNK)
    sx -= origin[0]
    sy -= origin[1]
    sz = corners @ forward * scale
    cell_col = np.floor(sx.mean(axis=1) / CHUNK).astype(int)
    cell_row = np.floor(sy.mean(axis=1) / CHUNK).astype(int)
    band = np.floor(sz.mean(axis=1) / DEPTH_BAND).astype(int)
    cells = {}
    for i, key in enumerate(zip(cell_row, cell_col, band, kinds)):
        cells.setdefault(key, []).append(i)
    chunks, dropped = [], 0
    for (row, column, _, kind), tris in sorted(cells.items()):
        tris = np.array(tris)
        depth = int(np.median(sz[tris]))
        place = np.stack([(sx[tris] - column * CHUNK - CHUNK // 2),
                          (sy[tris] - row * CHUNK - CHUNK // 2),
                          (sz[tris] - depth)], axis=-1) * VERTEX_UNIT
        place = np.rint(place).astype(int)
        fits = np.abs(place).max(axis=(1, 2)) <= VERTEX_MOST
        dropped += int((~fits).sum())
        tris, place = tris[fits], place[fits]
        data = segments(tris, place, (uv, colours, alpha31, tex), params,
                        sizes)
        chunks.append((column, row, depth, int(kind), lz11.compress(data),
                       len(data)))
    roofs = {}
    cx, cy, cd = cover
    rx, ry = cx - origin[0] // ROOF_CELL, cy - origin[1] // ROOF_CELL
    chunk = list(zip((rx // CELLS).tolist(), (ry // CELLS).tolist()))
    for key in set(chunk):
        roofs[key] = []
    for i, key in enumerate(chunk):
        roofs[key].append(i)
    for key, idx in roofs.items():
        idx = np.array(idx)
        base = int(np.floor(cd[idx].min()))
        cells = np.full(CELLS * CELLS, NO_ROOF, np.uint16)
        k = (ry[idx] % CELLS) * CELLS + rx[idx] % CELLS
        cells[k] = np.clip(np.rint(cd[idx] - base), 0, NO_ROOF - 1)
        roofs[key] = (base, cells)
    axes = [fixed12(v) for v in (*right, *up, *forward)]
    return axes, origin, chunks, roofs, dropped


def fixed12(v):
    return max(-32768, min(32767, int(round(v * 4096))))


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


def views_seen(zone, high, alpha31, turns, pitch, scale):
    """For each view, the triangles it keeps and where roofs show. The
    ground is what shows once the roofs are gone, with what shows over
    it; the roofs, what shows of them."""
    corners, _, _, _, mat = zone
    blended = (mat & map_nds.BLENDED) != 0
    low = np.flatnonzero(~high)
    keeps, covers = [], []
    for turn in turns:
        basis = sprite_nds.camera_basis(pitch, turn)
        seen, cover = seen_triangles(corners, blended, basis, scale,
                                     roof=high & ~blended)
        under = np.zeros(len(corners), bool)
        under[low] = seen_triangles(corners[low], blended[low], basis, scale)
        keep = (seen | under) & (alpha31 > 0)
        keep &= ~high | seen
        keeps.append(keep)
        covers.append(cover)
        print(f'turn {turn:g}: {int((keep & ~high).sum())} ground and '
              f'{int((keep & high).sum())} roof triangles, {len(cover[0])} '
              'roof cells', flush=True)
    return keeps, covers


def main(argv=None):
    args = parse_args(argv)
    with open(args.map, encoding='utf-8') as f:
        info = json.load(f)
    # the sprites' scale, whatever the 2D map was drawn at
    scale, pitch = SCALE, info['pitch']
    turns = [float(t) for t in args.turns.split(',')]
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
    keeps, covers = views_seen(zone, high, alpha31, turns, pitch, scale)
    any_view = np.any(keeps, axis=0)
    mats_of = {}
    for t, m in zip(tex[any_view], mat[any_view]):
        mats_of[int(t)] = mats_of.get(int(t), 0) | int(m)
    # the screen each texture covers, over all the views
    areas = np.zeros(len(raw))
    for turn, keep in zip(turns, keeps):
        right, up, _ = sprite_nds.camera_basis(pitch, turn)
        sx = corners[keep] @ right * scale
        sy = -(corners[keep] @ up) * scale
        area = np.abs((sx[:, 1] - sx[:, 0]) * (sy[:, 2] - sy[:, 0]) -
                      (sx[:, 2] - sx[:, 0]) * (sy[:, 1] - sy[:, 0])) / 2
        t = tex[keep]
        ok = (t >= 0) & (t < len(raw))
        np.add.at(areas, t[ok], area[ok])
    blob, params, sizes = pack_textures(raw, mats_of, list(areas))
    print(f'textures: {", ".join(f"{w}x{h}" for w, h in sizes)}', flush=True)
    # vertex colours light textures up to twice over, 128 for as they are;
    # the DS's 31 leaves them as they are
    col5 = np.clip(np.rint(col[..., :3] / 128 * 31), 0, 31).astype(int)
    colours = col5[..., 0] | col5[..., 1] << 5 | col5[..., 2] << 10
    kinds = np.where(high, ROOF, GROUND)
    views = []
    for turn, keep, cover in zip(turns, keeps, covers):
        kept = (corners[keep], uv[keep], colours[keep], tex[keep],
                alpha31[keep], kinds[keep])
        axes, origin, chunks, roofs, dropped = view_lists(
            kept, cover, turn, pitch, scale, params, sizes)
        packed = sum(len(c[4]) for c in chunks)
        print(f'turn {turn:g}: {len(chunks)} chunks, {packed >> 10} KB, '
              f'{len(roofs)} with roofs, {dropped} too far from their '
              'chunk', flush=True)
        views.append((turn, axes, origin, chunks, roofs))
    write_mesh(args.out, scale, blob, len(sizes), views,
               start_place(floors))


def write_mesh(out, scale, blob, ntex, views, start):
    head = struct.pack('<4sHHHHI3i4x', b'XN3D', 6, len(views), ntex,
                       fixed8(scale), len(blob), *start)
    at = len(head) + len(blob) + VIEW_HEAD * len(views)
    view_heads, bodies = [], []
    for turn, axes, origin, chunks, roofs in views:
        rows, lists, offset = [], [], 0
        for column, row, depth, kind, packed, whole in chunks:
            rows.append(struct.pack('<2hiIIII', column, row, depth, offset,
                                    len(packed), whole, kind))
            lists.append(packed)
            offset += len(packed)
        keys = sorted(roofs, key=lambda cr: (cr[1], cr[0]))
        cover = b''.join(struct.pack('<2h', c, r) for c, r in keys)
        cover += b''.join(struct.pack('<i', roofs[k][0]) for k in keys)
        cover += b''.join(roofs[k][1].astype('<u2').tobytes() for k in keys)
        body = b''.join(rows) + b''.join(lists)
        view_heads.append(struct.pack('<HH9h2iIIII', int(round(turn)) % 360,
                                      0, *axes, *origin, len(chunks), at,
                                      len(roofs), at + len(body)) +
                          bytes(2))
        bodies.append(body + cover)
        at += len(body) + len(cover)
    os.makedirs(out, exist_ok=True)
    with open(os.path.join(out, 'mesh.bin'), 'wb') as f:
        f.write(head + blob + b''.join(view_heads) + b''.join(bodies))
    size = os.path.getsize(os.path.join(out, 'mesh.bin'))
    print(f'{out}/mesh.bin: {len(views)} views, textures '
          f'{len(blob) >> 10} KB, {size >> 10} KB in all', flush=True)


def fixed8(v):
    return int(round(v * 256))


if __name__ == '__main__':
    sys.exit(main())
