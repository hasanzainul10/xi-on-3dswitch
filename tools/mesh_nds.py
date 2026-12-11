"""Makes a zone's 3D map for the DS: the triangles the map's camera sees,
as ready display lists, and its textures shrunk to fit the DS.

  py -3.12 tools/mesh_nds.py <zone dump .xizd> <navmesh .nav> <map.json>
      --out <dir> [--npcs <npc_list.sql> --places <places.tsv> --zone N]

With --cut, it leaves out what is more than the map's cut above the
floor under it, as the 2D map's rooms do, and clips a triangle across
that height at it. Without, roofs are kept, as the 2D map's roof layer
shows them.

The map's camera (tools/map_nds.py) is orthographic and never turns, so
whether a triangle shows does not change as it pans. The zone is drawn
once from that camera, a tile at a time on the GPU, and only the
triangles that cover a pixel are kept. That leaves a few hundred in a
screen where the zone has thousands.

The triangles go into the map's 256 x 256 pixel chunks by their middle,
each chunk a list of the DS geometry engine's packed commands that the
client sends with glCallList().

<out>/mesh.bin, little-endian:
  "XN3D", version (u16, 1), how many chunks (u16), how many textures
  (u16), 0 (u16), the textures' bytes (u32), then the textures, each a
  DS direct colour picture (BGR555 with the top bit set where the texel
  shows) one after another from texture memory's start, then for each
  chunk, by row then column:
    column, row (s16 each), its middle's depth (s32, pixels along the
    camera's forward), where its list starts past the chunks' table
    (u32), its bytes packed (u32) and unpacked (u32)
  then the lists, LZ11 (tools/lz11.py). Unpacked, a list is its length
  in words (u32), then the words.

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
# texture memory: banks A to D
TEXTURE_BYTES = 512 * 1024
TEXTURE_SMALLEST, TEXTURE_LARGEST = 8, 256
# a texture shrinks by this much first, then the largest halve until
# they all fit
TEXTURE_SHRINK = 2
CHUNK = 256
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
PARAMS = {COLOR: 1, TEXCOORD: 1, VTX_16: 2, POLYGON_ATTR: 1,
          TEXIMAGE_PARAM: 1, BEGIN_VTXS: 1}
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
    ap.add_argument('--cut', action='store_true',
                    help="leave out what is over the map's cut")
    return ap.parse_args(argv)


def clip_low(points, heights, cut):
    """The polygon of a triangle's corners points (3, k), each a place
    and what goes with it, that is at most cut above the floor, as
    Sutherland and Hodgman clip it."""
    out = []
    for i in range(3):
        a, b = points[i], points[(i + 1) % 3]
        ha, hb = heights[i], heights[(i + 1) % 3]
        if ha <= cut:
            out.append(a)
        if (ha <= cut) != (hb <= cut):
            t = (cut - ha) / (hb - ha)
            out.append(a + (b - a) * t)
    return out


def cut_triangles(zone, floors, cut):
    """The zone's triangles with what is above the cut left out."""
    corners, uv, col, tex, mat = zone
    heights = floors.height_over(corners[..., 0], corners[..., 1],
                                 corners[..., 2])
    low = heights <= cut
    whole = low.all(axis=1)
    across = low.any(axis=1) & ~whole
    keep = [arr[whole] for arr in zone]
    added = [[] for _ in zone]
    for i in np.flatnonzero(across):
        points = np.concatenate([corners[i], uv[i], col[i]], axis=1)
        poly = clip_low(points, heights[i], cut)
        for k in range(1, len(poly) - 1):
            tri = np.array([poly[0], poly[k], poly[k + 1]])
            added[0].append(tri[:, :3])
            added[1].append(tri[:, 3:5])
            added[2].append(tri[:, 5:9])
            added[3].append(tex[i])
            added[4].append(mat[i])
    if added[0]:
        keep = [np.concatenate([k, np.array(a)]) for k, a in zip(keep, added)]
    return keep


def basis_of(info):
    return (np.array(info['right']), np.array(info['up']),
            np.array(info['forward']))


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
    for name, v in (('right', right), ('up', up), ('forward', forward)):
        prog[name].value = tuple(float(a) for a in v)
    prog['px'].value = px
    prog['depths'].value = (float(z.min() - 1), float(z.max() + 1))
    prog['size'].value = (TILE, TILE)
    prog['base'].value = 0
    ids = ctx.texture((TILE, TILE), 1, dtype='u4')
    fbo = ctx.framebuffer([ids], ctx.depth_texture((TILE, TILE)))
    groups = [np.flatnonzero(~blended), np.flatnonzero(blended)]
    arrays = []
    for order in groups:
        vbo = ctx.buffer(corners[order].astype('f4').tobytes())
        arrays.append(ctx.vertex_array(prog, [(vbo, '3f', 'place')]))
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
                seen[order[np.unique(got[got > 0]) - 1]] = True
            fbo.depth_mask = True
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


def pack(cmds):
    """Packed commands: four command bytes a word, then their
    parameters."""
    words = []
    for i in range(0, len(cmds), 4):
        group = cmds[i:i + 4]
        head = 0
        for k, (cmd, _) in enumerate(group):
            head |= cmd << (8 * k)
        words.append(head)
        for _, params in group:
            words.extend(params)
    return words


def chunk_list(tris, place, uvs, colours, alphas, texs, params, sizes):
    """One chunk's commands, a group a texture."""
    cmds = []
    attr = texture = colour = None
    order = sorted(range(len(tris)), key=lambda i: (alphas[i] < 31,
                                                    texs[i], -alphas[i]))
    for i in order:
        a = alphas[i]
        want = (ATTR_SIDES | a << 16 |
                (OPAQUE_ID if a == 31 else BLENDED_ID) << 24)
        t = int(texs[i]) if 0 <= texs[i] < len(params) else -1
        if want != attr or t != texture:
            if want != attr:
                cmds.append((POLYGON_ATTR, [want]))
            cmds.append((TEXIMAGE_PARAM, [params[t] if t >= 0 else 0]))
            cmds.append((BEGIN_VTXS, [0]))
            attr, texture = want, t
        w, h = sizes[t] if t >= 0 else (8, 8)
        u = uvs[i][:, 0] * w * TEXEL_UNIT
        v = uvs[i][:, 1] * h * TEXEL_UNIT
        u -= np.floor(u.min() / (w * TEXEL_UNIT)) * w * TEXEL_UNIT
        v -= np.floor(v.min() / (h * TEXEL_UNIT)) * h * TEXEL_UNIT
        u = np.clip(np.rint(u), -TEXCOORD_MOST, TEXCOORD_MOST).astype(int)
        v = np.clip(np.rint(v), -TEXCOORD_MOST, TEXCOORD_MOST).astype(int)
        for k in range(3):
            c = colours[i][k]
            if c != colour:
                cmds.append((COLOR, [c]))
                colour = c
            cmds.append((TEXCOORD, [(v[k] & 0xFFFF) << 16 | u[k] & 0xFFFF]))
            x, y, z = place[i][k]
            cmds.append((VTX_16, [(y & 0xFFFF) << 16 | x & 0xFFFF,
                                  z & 0xFFFF]))
    words = pack(cmds)
    return struct.pack(f'<I{len(words)}I', len(words), *words)


def main(argv=None):
    args = parse_args(argv)
    with open(args.map, encoding='utf-8') as f:
        info = json.load(f)
    basis = basis_of(info)
    scale = info['scale']
    corners, uv, col, tex, mat, raw = map_nds.read_dump(args.dump)
    lit = col[..., :3].max(axis=(1, 2)) > 0
    total = int(lit.sum())
    zone = (corners[lit], uv[lit], col[lit], tex[lit], mat[lit])
    if args.cut:
        zone = cut_triangles(zone, map_nds.floors_of(args), info['cut'])
    corners, uv, col, tex, mat = zone
    blended = (mat & map_nds.BLENDED) != 0
    seen = seen_triangles(corners, blended, basis, scale)
    # a blended ground layer shows as much as its vertices' alpha, four
    # times over, as the game's
    alpha = np.where(blended, np.clip(col[..., 3].mean(axis=1) * 4 / 255,
                                      0, 1), 1.0)
    alpha31 = np.rint(alpha * 31).astype(int)
    keep = seen & (alpha31 > 0)
    print(f'{total} triangles, {len(corners)} after the cut, '
          f'{int(seen.sum())} seen, '
          f'{int(keep.sum())} kept', flush=True)
    corners, uv, col, tex, mat, alpha31 = (corners[keep], uv[keep],
                                           col[keep], tex[keep], mat[keep],
                                           alpha31[keep])
    mats_of = {}
    for t, m in zip(tex, mat):
        mats_of[int(t)] = mats_of.get(int(t), 0) | int(m)
    right, up, forward = basis
    sx = corners @ right * scale
    sy = -(corners @ up) * scale
    area = np.abs((sx[:, 1] - sx[:, 0]) * (sy[:, 2] - sy[:, 0]) -
                  (sx[:, 2] - sx[:, 0]) * (sy[:, 1] - sy[:, 0])) / 2
    areas = [float(area[tex == i].sum()) for i in range(len(raw))]
    blob, params, sizes = pack_textures(raw, mats_of, areas)
    print(f'textures: {", ".join(f"{w}x{h}" for w, h in sizes)}', flush=True)
    origin = info['origin']
    sx = corners @ right * scale - origin[0]
    sy = -(corners @ up) * scale - origin[1]
    sz = corners @ forward * scale
    # vertex colours light textures up to twice over, 128 for as they are;
    # the DS's 31 leaves them as they are
    col5 = np.clip(np.rint(col[..., :3] / 128 * 31), 0, 31).astype(int)
    colours = col5[..., 0] | col5[..., 1] << 5 | col5[..., 2] << 10
    mid_x, mid_y = sx.mean(axis=1), sy.mean(axis=1)
    cell_col = np.floor(mid_x / CHUNK).astype(int)
    cell_row = np.floor(mid_y / CHUNK).astype(int)
    cells = {}
    band = np.floor(sz.mean(axis=1) / DEPTH_BAND).astype(int)
    for i, key in enumerate(zip(cell_row, cell_col, band)):
        cells.setdefault(key, []).append(i)
    table, lists, dropped = [], [], 0
    for (row, column, _), tris in sorted(cells.items()):
        tris = np.array(tris)
        depth = int(np.median(sz[tris]))
        place = np.stack([(sx[tris] - column * CHUNK - CHUNK // 2),
                          (sy[tris] - row * CHUNK - CHUNK // 2),
                          (sz[tris] - depth)], axis=-1) * VERTEX_UNIT
        place = np.rint(place).astype(int)
        fits = np.abs(place).max(axis=(1, 2)) <= VERTEX_MOST
        dropped += int((~fits).sum())
        tris, place = tris[fits], place[fits]
        data = chunk_list(tris, place, uv[tris], colours[tris],
                          alpha31[tris], tex[tris], params, sizes)
        packed = lz11.compress(data)
        table.append((column, row, depth, len(packed), len(data)))
        lists.append(packed)
    os.makedirs(args.out, exist_ok=True)
    head = struct.pack('<4sHHHHI', b'XN3D', 1, len(table), len(sizes), 0,
                       len(blob))
    rows, at = [], 0
    for (column, row, depth, n, unpacked), _ in zip(table, lists):
        rows.append(struct.pack('<2hiIII', column, row, depth, at, n,
                                unpacked))
        at += n
    with open(os.path.join(args.out, 'mesh.bin'), 'wb') as f:
        f.write(head + blob + b''.join(rows) + b''.join(lists))
    unpacked = sum(t[4] for t in table)
    print(f'{len(table)} chunks, textures {len(blob) >> 10} KB, lists '
          f'{at >> 10} KB packed, {unpacked >> 10} KB whole, '
          f'{dropped} too far from their chunk', flush=True)


if __name__ == '__main__':
    sys.exit(main())
