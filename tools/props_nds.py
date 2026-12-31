"""Thins a zone's small props for the DS, once for each model.

A town has hundreds of copies of a few small props: lanterns, lamps,
barrels, crates. Each has as many triangles as on the PC, though on the
DS it is a few dozen pixels tall. Here each such model is thinned once
by tools/thin_nds.py to a count for its size, and tools/map_nds.py's
read_dump() places the thinned model at each copy.

Props that are cut out by their texture's alpha or blended are left
alone: thinning eats their leaves and edges.
"""
import time

import numpy as np

import map_nds
import thin_nds
import zone3ds

# models longer than this are not props (yalms)
SMALL = 5.0
# triangles kept for a model up to each length (yalms)
TARGETS = ((1.0, 60), (2.0, 100), (3.5, 150), (SMALL, 200))
# but never less than this share of them: thin parts such as a lantern's
# posts have little surface, and go first
LEAST_SHARE = 0.25
# a model this little over its count is left as it is
WORTH = 1.25


def read(path):
    """The dump's vertex buffers (positions, uv, rgba) and its instances
    (world matrix, iflags, near subs)."""
    with open(path, 'rb') as f:
        r = zone3ds.Reader(f.read())
    if r.take(8) != b'XIZD0002':
        raise SystemExit(f'{path}: not a zone dump (XIZD0002)')
    r.f32(16)
    ninst, nvb, ntex = r.u32(3)
    for _ in range(ntex):
        r.u32(3)
        r.take(r.u32())
    vbs = []
    for _ in range(nvb):
        raw = r.take(r.u32())
        floats = np.frombuffer(raw, np.float32).reshape(
            -1, map_nds.VERTEX // 4)
        rgba = np.frombuffer(raw, np.uint8).reshape(-1, map_nds.VERTEX)
        vbs.append((floats[:, :3].astype(np.float64),
                    floats[:, 7:9].astype(np.float64),
                    rgba[:, 24:28][:, [2, 1, 0, 3]].astype(np.float64)))
    insts = []
    for _ in range(ninst):
        world = np.array(r.f32(16)).reshape(4, 4)
        iflags, nnear, nfar = r.u32(3)
        subs = [tuple(r.u32(5)) for _ in range(nnear + nfar)][:nnear]
        insts.append((world, iflags, tuple(subs)))
    return vbs, insts


def local(vbs, subs):
    """A model's triangles as read_dump() places them: for each sub its
    corners (n, 3, 3), uv (n, 3, 2) and rgba (n, 3, 4)."""
    out = []
    for vb, _, prim, count, _ in subs:
        pos, uv, rgb = vbs[vb]
        idx = np.array([i for tri in zone3ds.triangles(prim, count)
                        for i in tri], np.int64).reshape(-1, 3)
        out.append((pos[idx], uv[idx], rgb[idx]))
    return out


def target_of(size):
    return next((n for most, n in TARGETS if size <= most), None)


def thinned_model(parts, scale, target):
    """parts thinned as one model to about target triangles, in the same
    form. scale is the largest copy's, so welds and specks are in
    yalms."""
    tris = {}
    for n, (pos, uv, rgb) in enumerate(parts):
        if pos.size == 0:
            continue
        a = np.zeros((len(pos), 3, 12))
        a[..., :3] = pos * scale
        a[..., 6:10] = rgb
        a[..., 10:12] = uv
        tris[n] = a
    out = thin_nds.thin(tris, target)
    empty = (np.zeros((0, 3, 3)), np.zeros((0, 3, 2)), np.zeros((0, 3, 4)))
    result = []
    for n in range(len(parts)):
        a = out.get(n)
        if a is None or a.size == 0:
            result.append(empty)
            continue
        rgb = a[..., 6:10].copy()
        rgb[..., 3] = parts[n][2][..., 3].mean()
        result.append((a[..., :3] / scale, a[..., 10:12], rgb))
    return result


def thinned(path):
    """Each small prop's model in the dump at path, by its near subs as
    read_dump() keys them, thinned as local() gives a model."""
    started = time.time()
    vbs, insts = read(path)
    models = {}
    for world, iflags, subs in insts:
        if subs:
            models.setdefault(subs, []).append((world, iflags))
    out = {}
    before = after = 0
    for subs, copies in models.items():
        see = map_nds.ALPHA_TEST | map_nds.BLENDED
        if any(zone3ds.material(iflags, s[4]) & see
               for _, iflags in copies for s in subs):
            continue
        parts = local(vbs, subs)
        count = sum(len(p[0]) for p in parts)
        if not count:
            continue
        every = np.concatenate([p[0].reshape(-1, 3) for p in parts])
        scale = max(np.linalg.norm(w[:3, :3], axis=1).mean()
                    for w, _ in copies)
        target = target_of(float(np.ptp(every, axis=0).max()) * scale)
        if target is not None:
            target = max(target, int(count * LEAST_SHARE))
        if target is None or count <= target * WORTH:
            continue
        thin = thinned_model(parts, scale, target)
        left = sum(len(p[0]) for p in thin)
        if left >= count:
            continue
        out[subs] = thin
        before += count * len(copies)
        after += left * len(copies)
    print(f'props: {len(out)} models thinned, {before} triangles to '
          f'{after}, {time.time() - started:.0f} s', flush=True)
    return out
