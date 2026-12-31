"""Draws a zone's plants on the DS as flat cut-outs.

A tree or a potted plant has hundreds of leaf triangles, cut out by
their texture's alpha. Thinning eats the leaves, so each such model is
drawn here once, from the front and from the side, into a texture of
its own. On the DS it is two upright quads crossed through its middle,
one for each view: two polygons in place of hundreds. A plant that is
flat to begin with, such as ivy on a wall, gets one quad.

tools/map_nds.py's read_dump() places the quads at each copy, and adds
the textures after the dump's.
"""
import time

import numpy as np

import map_nds
import props_nds
import zone3ds

# a plant with fewer triangles than this is left as it is
LEAST = 100
# texels a yalm in the texture made; mesh_nds.py halves them
TEXELS_A_YALM = 16
TEXTURE_SMALLEST, TEXTURE_LARGEST = 16, 256
# samples a texel on each side, for soft edges
SAMPLES = 2
# a plant thinner than this share of its width is flat: one quad
FLAT = 0.25
# a texel shows where at least this share of it is covered
COVERED = 0.4
# a plant must stand at least this share of its width tall: crossed
# quads through ivy along a pergola vanish from below
UPRIGHT = 0.5
# and fill at least this share of its pictures, or it is a few vines
FILLED = 0.2
# vertex colour that leaves a texture as it is (mesh_nds.lifted())
PLAIN = 128


def side(yalms):
    """A texture side for yalms: a power of two, within the limits."""
    want = max(yalms * TEXELS_A_YALM, 1)
    n = TEXTURE_SMALLEST
    while n * 2 <= min(want * 1.5, TEXTURE_LARGEST):
        n *= 2
    return n


def sample(img, uv):
    """img's texels at uv (n, 2), wrapped, nearest."""
    h, w = img.shape[:2]
    x = np.floor(uv[:, 0] % 1 * w).astype(int) % w
    y = np.floor(uv[:, 1] % 1 * h).astype(int) % h
    return img[y, x]


def render(parts, textures, across, up, depth, lo, hi, size):
    """The model drawn looking down axis depth, axis across to the right
    and up (the game's y, top first) down the picture: RGBA (h, w, 4)."""
    w, h = size
    sw, sh = w * SAMPLES, h * SAMPLES
    colour = np.zeros((sh, sw, 3))
    shown = np.zeros((sh, sw), bool)
    near = np.full((sh, sw), np.inf)
    span = np.maximum(hi - lo, 1e-6)
    for pos, uv, rgb, tex, cut in parts:
        img = textures[tex][0] if textures[tex] else None
        for t in range(len(pos)):
            x = (pos[t, :, across] - lo[across]) / span[across] * sw
            y = (pos[t, :, up] - lo[up]) / span[up] * sh
            z = pos[t, :, depth]
            x0, x1 = int(max(np.floor(x.min()), 0)), int(
                min(np.ceil(x.max()), sw))
            y0, y1 = int(max(np.floor(y.min()), 0)), int(
                min(np.ceil(y.max()), sh))
            if x0 >= x1 or y0 >= y1:
                continue
            area = (x[1] - x[0]) * (y[2] - y[0]) - (x[2] - x[0]) * (
                y[1] - y[0])
            if abs(area) < 1e-9:
                continue
            px, py = np.meshgrid(np.arange(x0, x1) + 0.5,
                                 np.arange(y0, y1) + 0.5)
            b1 = ((px - x[0]) * (y[2] - y[0]) -
                  (x[2] - x[0]) * (py - y[0])) / area
            b2 = ((x[1] - x[0]) * (py - y[0]) -
                  (px - x[0]) * (y[1] - y[0])) / area
            b0 = 1 - b1 - b2
            inside = (b0 >= 0) & (b1 >= 0) & (b2 >= 0)
            if not inside.any():
                continue
            b = np.stack([b0[inside], b1[inside], b2[inside]], axis=1)
            zz = b @ z
            iy, ix = np.nonzero(inside)
            iy, ix = iy + y0, ix + x0
            col = b @ rgb[t, :, :3]
            if img is not None:
                texel = sample(img, b @ uv[t])
                col = texel[:, :3] * col / PLAIN
                keep = texel[:, 3] > map_nds.ALPHA_REF if cut else \
                    np.ones(len(zz), bool)
            else:
                keep = np.ones(len(zz), bool)
            keep &= zz < near[iy, ix]
            iy, ix = iy[keep], ix[keep]
            near[iy, ix] = zz[keep]
            colour[iy, ix] = col[keep]
            shown[iy, ix] = True
    cover = shown.reshape((h, SAMPLES, w, SAMPLES)).mean(axis=(1, 3))
    total = (colour * shown[..., None]).reshape(
        (h, SAMPLES, w, SAMPLES, 3)).sum(axis=(1, 3))
    count = shown.reshape((h, SAMPLES, w, SAMPLES)).sum(axis=(1, 3))
    rgb = total / np.maximum(count, 1)[..., None]
    if count.any():
        # the hidden texels take the shown ones' mean, so the DS's
        # compression and filtering find no dark fringe
        rgb[count == 0] = rgb[count > 0].mean(axis=0)
    alpha = np.where(cover >= COVERED, 255, 0)
    return np.concatenate([np.clip(rgb, 0, 255), alpha[..., None]],
                          axis=2).astype(np.uint8)


def bgra(img):
    """RGBA (h, w, 4) as the dump's format 21 bytes."""
    return img[..., [2, 1, 0, 3]].tobytes()


def quad(lo, hi, across, up, depth):
    """Two triangles filling the box's middle across depth, and their
    texture coordinates."""
    mid = (lo[depth] + hi[depth]) / 2
    corners = []
    for a, u in ((lo[across], 0.0), (hi[across], 1.0)):
        for b, v in ((lo[up], 0.0), (hi[up], 1.0)):
            p = np.zeros(3)
            p[across], p[up], p[depth] = a, b, mid
            corners.append((p, (u, v)))
    order = ((0, 1, 3), (0, 3, 2))
    pos = np.array([[corners[i][0] for i in tri] for tri in order])
    uv = np.array([[corners[i][1] for i in tri] for tri in order])
    return pos, uv


def plants(path):
    """The plants of the dump at path: their quads by near subs, as
    read_dump() takes them, and the textures to add after the dump's."""
    started = time.time()
    vbs, insts = props_nds.read(path)
    raw = read_textures(path)
    textures = map_nds.Textures(raw)
    models = {}
    for world, iflags, subs in insts:
        if subs:
            models.setdefault(subs, []).append((world, iflags))
    out, extra = {}, []
    before = 0
    for subs, copies in models.items():
        if not all(f & 1 for _, f in copies) or any(
                zone3ds.material(f, s[4]) & map_nds.BLENDED
                for _, f in copies for s in subs):
            continue
        mesh = props_nds.local(vbs, subs)
        count = sum(len(p[0]) for p in mesh)
        if count < LEAST:
            continue
        mine = [i for i, (p, s) in enumerate(zip(mesh, subs))
                if len(p[0]) and 0 <= s[1] < len(raw)]
        parts = [mesh[i] + (subs[i][1], True) for i in mine]
        if not parts:
            continue
        every = np.concatenate([p[0].reshape(-1, 3) for p in parts])
        lo, hi = every.min(axis=0), every.max(axis=0)
        span = hi - lo
        if span[1] < UPRIGHT * max(span[0], span[2]):
            continue
        scale = max(np.linalg.norm(w[:3, :3], axis=1).mean()
                    for w, _ in copies)
        # x and z lie flat, y is up
        if min(span[0], span[2]) < FLAT * max(span[0], span[2]):
            views = [(0, 2) if span[2] < span[0] else (2, 0)]
        else:
            views = [(0, 2), (2, 0)]
        quads, imgs = [], []
        for across, depth in views:
            size = (side(span[across] * scale), side(span[1] * scale))
            imgs.append(render(parts, textures, across, 1, depth, lo, hi,
                               size))
            pos, uv = quad(lo, hi, across, 1, depth)
            rgb = np.full((2, 3, 4), PLAIN, np.float64)
            rgb[..., 3] = 255
            quads.append((pos, uv, rgb, len(raw) + len(extra) + len(quads)))
        if min((img[..., 3] > 0).mean() for img in imgs) < FILLED:
            continue
        extra += [(21, img.shape[1], img.shape[0], bgra(img))
                  for img in imgs]
        # the quads go in the first textured sub's place: its material is
        # the cut-out they are drawn with
        first = mine[0]
        empty = (np.zeros((0, 3, 3)), np.zeros((0, 3, 2)),
                 np.zeros((0, 3, 4)), -1)
        given = [empty] * len(subs)
        given[first] = tuple(
            np.concatenate([q[i] for q in quads]) for i in range(3)) + (
                [q[3] for q in quads for _ in range(2)],)
        out[subs] = given
        before += count * len(copies)
    print(f'plants: {len(out)} models as cut-outs, {before} triangles '
          f'left out, {len(extra)} textures, {time.time() - started:.0f} s',
          flush=True)
    return out, extra


def read_textures(path):
    """The dump's textures as read_dump() gives them."""
    with open(path, 'rb') as f:
        r = zone3ds.Reader(f.read())
    r.take(8)
    r.f32(16)
    _, _, ntex = r.u32(3)
    out = []
    for _ in range(ntex):
        fmt, w, h, n = r.u32(4)
        out.append((fmt, w, h, r.take(n)))
    return out
