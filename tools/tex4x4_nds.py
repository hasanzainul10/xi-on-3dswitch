"""The DS's 4x4 compressed textures (TEXIMAGE_PARAM format 5).

A texture is 4 x 4 texel blocks. Each block is a 32-bit word of 2-bit
texel indices and a 16-bit word naming its two colours in palette
memory and how its four indices use them:

  mode 1: the two colours, half way between, and see-through
  mode 3: the two colours, then 5/8 and 3/8 of the way between

Every block of a zone shares a palette of colour pairs: the pairs the
blocks would pick on their own are grouped into at most PAIRS, and each
block takes the pair that draws it best. Only blocks with see-through
texels use mode 1, and their see-through texels are exactly those that
do not show, so no block shows less or more than the picture it came
from.
"""
import struct
import warnings

import numpy as np
from scipy.cluster import vq

# the colour pairs the palette holds, 4 bytes each
PAIRS = 2048
# the nearest pairs a block tries
TRIES = 8
# the blocks the pairs are grouped from, picked at random
SAMPLE = 24000
MODE_SEE = 1
MODE_BLEND = 3
# texture memory: slots 0 and 2 hold compressed texels, slot 1 their
# blocks' words (slot 0's from its start, slot 2's from half way) and
# direct colour textures in what is left
SLOT = 0x20000
# the zone's texels at most, compressed: two slots at 2 bits each
TEXELS = 2 * SLOT * 4
TEXTURE_SMALLEST, TEXTURE_LARGEST = 8, 512
# a texture's texels at most for each pixel it covers at 16 pixels a
# yalm, about the camera's at 10 yalms: 16 texels a yalm. The DS has no
# smaller copies for far away, so more texels than pixels shimmer as the
# camera moves, and cut out textures' thin parts show as specks.
TEXELS_A_PIXEL = 1.0
# the times a texture worse than direct colour is given a larger size
ROUNDS = 4
COMPRESSED, DIRECT_COLOUR = 5, 7
# TEXIMAGE_PARAM: repeated both ways
REPEAT = 1 << 16 | 1 << 17


def to5(rgb):
    """0 to 255 colours as the DS's 0 to 31."""
    return np.clip(np.rint(rgb / 255 * 31), 0, 31)


def blocks_of(img, shows):
    """img (h, w, 3) and shows (h, w) as (n, 16, 3) and (n, 16), block
    by block, row by row."""
    h, w = shows.shape
    b = img.reshape(h // 4, 4, w // 4, 4, 3).transpose(0, 2, 1, 3, 4)
    s = shows.reshape(h // 4, 4, w // 4, 4).transpose(0, 2, 1, 3)
    return b.reshape(-1, 16, 3), s.reshape(-1, 16)


def own_pairs(texels, shows):
    """Each block's two colours on its own: the ends of its texels (0 to
    31) along their widest direction."""
    n = len(texels)
    out = np.zeros((n, 2, 3))
    w = shows.astype(float)
    count = np.maximum(w.sum(axis=1), 1)
    mean = (texels * w[..., None]).sum(axis=1) / count[:, None]
    d = (texels - mean[:, None]) * w[..., None]
    cov = np.einsum('nki,nkj->nij', d, d)
    # the widest direction, by a few power steps from the brightest one
    axis = np.ones((n, 3))
    for _ in range(6):
        axis = np.einsum('nij,nj->ni', cov, axis)
        axis /= np.maximum(np.linalg.norm(axis, axis=1), 1e-9)[:, None]
    t = np.einsum('nki,ni->nk', texels - mean[:, None], axis)
    t = np.where(shows, t, np.nan)
    lo = np.nan_to_num(np.nanmin(np.where(shows.any(1)[:, None], t, 0), 1))
    hi = np.nan_to_num(np.nanmax(np.where(shows.any(1)[:, None], t, 0), 1))
    out[:, 0] = mean + axis * hi[:, None]
    out[:, 1] = mean + axis * lo[:, None]
    return np.clip(np.rint(out), 0, 31)


def colours_of(pairs, modes):
    """Each block's four colours (0 to 31, as floats), by its pair and
    mode; the see-through one is left as the half way one."""
    c0, c1 = pairs[:, 0], pairs[:, 1]
    blend = modes == MODE_BLEND
    third = np.where(blend[:, None], (c0 * 5 + c1 * 3) // 8, (c0 + c1) // 2)
    fourth = np.where(blend[:, None], (c0 * 3 + c1 * 5) // 8, third)
    return np.stack([c0, c1, third, fourth], axis=1)


def pick(texels, shows, colours, see):
    """Each texel's index and the block's error: the nearest of the
    colours, and 3 where it does not show in a see-through block."""
    d = ((texels[:, :, None, :] - colours[:, None, :, :]) ** 2).sum(-1)
    d[see, :, 3] = np.inf
    idx = d.argmin(axis=2)
    err = np.where(shows, d.min(axis=2), 0).sum(axis=1)
    idx = np.where(see[:, None] & ~shows, 3, idx)
    return idx, err


def encode(textures):
    """textures: (img (h, w, 3) 0 to 255, shows (h, w) bool, any
    see-through texel) each. Returns the palette (PAIRS or fewer, 2, 3,
    0 to 31) and for each texture its blocks' indices (n, 16), pair
    numbers (n) and modes (n)."""
    parts = []
    for img, shows, _ in textures:
        t, s = blocks_of(to5(img), shows)
        parts.append((t, s))
    texels = np.concatenate([p[0] for p in parts])
    shows = np.concatenate([p[1] for p in parts])
    see = np.concatenate([
        np.full(len(p[0]), cut and True) & ~p[1].all(axis=1)
        for p, (_, _, cut) in zip(parts, textures)])
    own = own_pairs(texels, shows)
    # a pair's colours in a fixed order, brighter first
    swap = own[:, 1].sum(1) > own[:, 0].sum(1)
    own[swap] = own[swap][:, ::-1]
    flat = own.reshape(-1, 6)
    k = min(PAIRS, len(np.unique(flat, axis=0)))
    rng = np.random.default_rng(1)
    sample = flat[rng.permutation(len(flat))[:SAMPLE]]
    with warnings.catch_warnings():
        # a group left empty keeps its place, a pair no block takes
        warnings.simplefilter('ignore')
        centroids, _ = vq.kmeans2(sample, k, iter=10, minit='points',
                                  seed=rng)
    palette = np.clip(np.rint(centroids), 0, 31).reshape(-1, 2, 3)
    best = np.zeros(len(flat), np.int64)
    best_err = np.full(len(flat), np.inf)
    best_idx = np.zeros((len(flat), 16), np.int64)
    modes = np.where(see, MODE_SEE, MODE_BLEND)
    for a in range(0, len(flat), 4096):
        f = flat[a:a + 4096]
        dist = ((f[:, None, :] - palette.reshape(1, -1, 6)) ** 2).sum(-1)
        near = np.argsort(dist, axis=1)[:, :TRIES]
        for j in range(TRIES):
            cand = near[:, j]
            cols = colours_of(palette[cand], modes[a:a + 4096])
            idx, err = pick(texels[a:a + 4096], shows[a:a + 4096], cols,
                            see[a:a + 4096])
            better = err < best_err[a:a + 4096]
            best[a:a + 4096][better] = cand[better]
            best_err[a:a + 4096][better] = err[better]
            best_idx[a:a + 4096][better] = idx[better]
    out, at = [], 0
    for t, _ in parts:
        n = len(t)
        out.append((best_idx[at:at + n], best[at:at + n], modes[at:at + n]))
        at += n
    return palette, out


def decode(shape, palette, idx, pairs, modes):
    """A texture's colours (h, w, 3, 0 to 31) and shows (h, w), as the
    DS draws them."""
    h, w = shape
    cols = colours_of(palette[pairs], modes)
    rgb = np.take_along_axis(cols, idx[..., None], axis=1)
    shows = ~((modes[:, None] == MODE_SEE) & (idx == 3))
    rgb = rgb.reshape(h // 4, w // 4, 4, 4, 3).transpose(0, 2, 1, 3, 4)
    shows = shows.reshape(h // 4, w // 4, 4, 4).transpose(0, 2, 1, 3)
    return rgb.reshape(h, w, 3), shows.reshape(h, w)


def most_size(w, h, density, most):
    """A texture's largest useful size: most texels for each screen
    pixel, as density says it has at full size, in powers of two."""
    if density <= most:
        return w, h
    step = int(np.rint(np.log2(np.sqrt(density / most))))
    return max(w >> step, TEXTURE_SMALLEST), max(h >> step,
                                                  TEXTURE_SMALLEST)


def most_sizes(raw, density):
    """Each texture's largest useful size (most_size())."""
    return [most_size(w, h, density[i], TEXELS_A_PIXEL)
            for i, (_, w, h, _) in enumerate(raw)]


def sizes_for(raw, used, least, cut_of):
    """Each texture's size: the full one, at most TEXTURE_LARGEST and as
    many texels as it shows (most_sizes(), used the textures' screen
    areas and densities), then the texture with the least of the screen
    to each texel halving until they fit in TEXELS; none below least."""
    areas, density = used
    sizes = []
    for (w, h), (lw, lh) in zip(most_sizes(raw, density), least):
        sizes.append([max(min(w, TEXTURE_LARGEST), lw),
                      max(min(h, TEXTURE_LARGEST), lh)])

    def use(i):
        w, h = sizes[i]
        if w <= least[i][0] and h <= least[i][1]:
            return float('inf')
        return areas[i] / (w * h)

    while sum(w * h for w, h in sizes) > TEXELS:
        big = min(range(len(sizes)), key=use)
        if use(big) == float('inf'):
            break
        axis = 0 if sizes[big][0] >= sizes[big][1] else 1
        if sizes[big][axis] // 2 < least[big][axis]:
            axis = 1 - axis
        sizes[big][axis] //= 2
    return sizes


def psnr(a, b, shows):
    d = ((a - b) ** 2).sum(-1)[shows]
    return 10 * np.log10(255 ** 2 * 3 / max(float(d.mean()), 1e-9)) \
        if d.size else 99.0


def grown(img, full):
    """img (h, w, k) repeated up to full's size."""
    fh, fw = full.shape[:2]
    h, w = img.shape[:2]
    return np.repeat(np.repeat(img, fh // h, 0), fw // w, 1)


def place(sizes, free):
    """Where each (bytes, key) goes in free ([start, end) ranges): the
    largest first, each in the first range with room. None for one that
    finds none."""
    at = {}
    room = [list(r) for r in free]
    for n, key in sorted(sizes, key=lambda nk: -nk[0]):
        for r in room:
            if r[1] - r[0] >= n:
                at[key] = r[0]
                r[0] += n
                break
        else:
            at[key] = None
    return at


def bgr555(rgb5):
    c = rgb5.astype(np.uint16)
    return c[..., 0] | c[..., 1] << 5 | c[..., 2] << 10


def param(addr, w, h, fmt):
    return (addr >> 3 | REPEAT | (w.bit_length() - 4) << 20 |
            (h.bit_length() - 4) << 23 | fmt << 26)


def encode_all(textures, sizes, least, cut_of, tools):
    """Encodes the textures at sizes. Returns the palette, each one's
    blocks' words and words of pairs (packed), and those that draw worse
    than direct colour at least (plain)."""
    shrink, alpha_ref = tools
    items, keys = [], []
    for i, (w, h) in enumerate(sizes):
        if textures[i] is None:
            continue
        img = shrink(textures[i][0], w, h)
        shows = (img[..., 3] > alpha_ref) if cut_of.get(i) else \
            np.ones((h, w), bool)
        items.append((img, shows))
        keys.append(i)
    palette, enc = encode([(img[..., :3], shows, bool(cut_of.get(i)))
                           for i, (img, shows) in zip(keys, items)])
    packed, plain = {}, []
    for i, (_, shows), (idx, pairs, modes) in zip(keys, items, enc):
        w, h = sizes[i]
        rgb, seen = decode((h, w), palette, idx, pairs, modes)
        if not (seen == shows).all():
            raise ValueError(f'texture {i}: its see-through texels moved')
        full = textures[i][0]
        lw, lh = least[i]
        old = np.rint(shrink(full, lw, lh)[..., :3] / 255 * 31) * 255 / 31
        vis = grown(shows, full)
        new_db = psnr(grown(rgb * 255 / 31, full), full[..., :3], vis)
        old_db = psnr(grown(old, full), full[..., :3], vis)
        if new_db < old_db:
            plain.append(i)
            continue
        words = (idx << (2 * np.arange(16))).sum(axis=1).astype('<u4')
        info = (pairs | modes << 14).astype('<u2')
        packed[i] = (words.tobytes(), info.tobytes())
    return palette, packed, plain


def pack(textures, raw, cut_of, used, least, tools):
    """The zone's textures for the DS: the texture section of mesh.bin,
    each texture's TEXIMAGE_PARAM (0 for one it cannot show) and size,
    and a line about them.

    textures gives each texture's mip levels (map_nds.Textures), cut_of
    whether its texels that do not show are cut out, used each one's
    screen areas and densities (sizes_for()), least today's direct colour
    sizes. tools are shrink(img, w, h), a picture made smaller,
    direct(rgb, shows), its direct colour texels, and the alpha a cut
    out texel shows over. A texture that compresses worse than direct
    colour at its least size is given a larger size, up to ROUNDS
    times; one still worse is direct colour, at that size or smaller to
    fit, or left out (0) when even its smallest size does not.
    """
    shrink, direct, alpha_ref = tools
    # direct colour's sizes, no larger than the screen shows: what a
    # compressed texture is held to and never goes below
    least = [(min(lw, mw), min(lh, mh)) for (lw, lh), (mw, mh) in
             zip(least, most_sizes(raw, used[1]))]
    floors = [list(f) for f in least]
    for _ in range(ROUNDS):
        sizes = sizes_for(raw, used, floors, cut_of)
        palette, packed, plain = encode_all(
            textures, sizes, least, cut_of, (shrink, alpha_ref))
        if not plain:
            break
        # worse than direct colour: a larger size next time, if it can
        grew = False
        for i in plain:
            full = textures[i][0].shape[1::-1]
            axis = 0 if floors[i][0] <= floors[i][1] else 1
            if sizes[i][axis] * 2 <= min(full[axis], TEXTURE_LARGEST):
                floors[i][axis] = sizes[i][axis] * 2
                grew = True
        if not grew:
            break
    slots = [bytearray(SLOT) for _ in range(3)]
    at = place([(len(words), i) for i, (words, _) in packed.items()],
               [(0, SLOT), (2 * SLOT, 3 * SLOT)])
    params, used = [0] * len(sizes), [0, 0, 0]
    for i, a in at.items():
        if a is None:
            raise ValueError(f'texture {i}: no room, compressed')
        words, info = packed[i]
        w, h = sizes[i]
        s, off = a // SLOT, a % SLOT
        slots[s][off:off + len(words)] = words
        ia = off // 2 + (SLOT // 2 if s == 2 else 0)
        slots[1][ia:ia + len(info)] = info
        used[s] = max(used[s], off + len(words))
        used[1] = max(used[1], ia + len(info))
        params[i] = param(a, w, h, COMPRESSED)
    half0 = max([0] + [o + len(packed[i][0])
                       for i, o in at.items() if o < SLOT]) // 2
    half2 = max([0] + [o - 2 * SLOT + len(packed[i][0])
                       for i, o in at.items() if o >= SLOT]) // 2
    free = [(SLOT + half0, SLOT + SLOT // 2),
            (SLOT + SLOT // 2 + half2, 2 * SLOT)]
    shrunk, dropped = [], []
    for i in plain:
        sizes[i] = list(least[i])
        while True:
            w, h = sizes[i]
            spot = place([(w * h * 2, i)], free)[i]
            if spot is not None or w * h <= 64:
                break
            sizes[i][0 if w >= h else 1] //= 2
            shrunk.append(i)
        if spot is None:
            # texture memory is full: one texture left out costs less than
            # a zone that does not build
            dropped.append(i)
            continue
        w, h = sizes[i]
        img = shrink(textures[i][0], w, h)
        shows = (img[..., 3] > alpha_ref) if cut_of.get(i) else \
            np.ones((h, w), bool)
        texels = direct(img[..., :3], shows).astype('<u2').tobytes()
        off = spot - SLOT
        slots[1][off:off + len(texels)] = texels
        used[1] = max(used[1], off + len(texels))
        free = [(a, b) if not a <= spot < b else (spot + len(texels), b)
                for a, b in free]
        params[i] = param(spot, w, h, DIRECT_COLOUR)
    pal = bgr555(palette.reshape(-1, 3)).astype('<u2').tobytes()
    section = (struct.pack('<4I', used[0], used[1], used[2], len(pal)) +
               bytes(slots[0][:used[0]]) + bytes(slots[1][:used[1]]) +
               bytes(slots[2][:used[2]]) + pal)
    line = (f'{len(packed)} textures compressed, {len(plain)} direct '
            f'colour {plain}, {len(set(shrunk))} of them shrunk to fit, '
            f'{len(palette)} colour pairs')
    if dropped:
        line += f', no room for {dropped}'
    return section, params, [tuple(s) for s in sizes], line
