"""A character's sprites in 8 directions, for the NDS client.

  py -3.12 tools/sprite_nds.py <game folder> --race 1 \\
      --look 0x8,0x101d,0x201d,0x301d,0x401d,0x501d,0x6161,0x7021,0 \\
      [--motion idl|wlk|run] [--frames 1] [--out <folder>]

The DS has no stick, so its camera never turns: the map and every sprite
are drawn from one fixed camera, looking north and down at --pitch
degrees, with no perspective. Here the character turns in front of that
camera, to each of the 8 headings the D-pad walks in.

Everything comes from the game's files, as tools/char3ds.py reads them:
the race's skeleton and motion, each slot's meshes and textures, and the
hide rules. The size on screen is fixed in pixels a yalm (--scale), not
fitted to the canvas. A Galka is taller than a Tarutaru, and a piece of
gear lands on the same pixels whatever it is worn with, so the client
can layer gear sprites over a body. The feet are at the same pixel in
every sprite.

Each sprite is drawn --supersample times larger, shrunk with a box
filter, then cut to --colors colours shared by all its directions and
frames (15 by default: a DS sprite palette with its transparent entry).
The light is fixed to the camera, so all directions are lit alike. As
in the game, light goes up to twice a texture's own brightness.

Out, in the --out folder:
  <name>_<dir>_<frame>.png  each sprite, transparent
  <name>_sheet.png          the frames across, the directions down
  <name>.json               what made them: race, Look, camera, sizes

Sprites are made from your own game files. Keep them on your own device.
"""
import argparse
import json
import math
import os
import sys

import numpy as np
from PIL import Image

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import char3ds  # noqa: E402  pylint: disable=wrong-import-position
import xidat  # noqa: E402  pylint: disable=wrong-import-position
import xifiles  # noqa: E402  pylint: disable=wrong-import-position
import zone3ds  # noqa: E402  pylint: disable=wrong-import-position

# the D-pad's headings, clockwise from facing the camera
DIRECTIONS = ('s', 'sw', 'w', 'nw', 'n', 'ne', 'e', 'se')
# a motion's layers: (its digit, which race file after the first),
# armed and unarmed for layer 2 (tools/gear3ds.py LAYERS)
LAYERS = ((0, 0), (1, 1))
ARMED, UNARMED = 3, 4


def texture_rgba(entry):
    """A texture as an RGBA array, rows top first."""
    fmt, w, h, data = entry
    if not data:
        return np.full((8, 8, 4), 200, np.uint8)
    return np.array(zone3ds.decode_dxt(fmt, w, h, data), np.uint8)


class Character:
    """A race and Look, posed by one motion."""

    def __init__(self, game, image, race, look, motion):
        files = xifiles.Files(game)
        client = xifiles.Client(image)
        race_files, gear = xifiles.character(client, race, look)

        def data_of(number):
            return char3ds.read(files.path(number))

        base = data_of(race_files[0])
        self.skel = next(xidat.read_sk2(base, at)
                         for at, _, typ, _ in xidat.chunks(base)
                         if typ == 0x29)
        found, datas, weapon_bones = [], [], set()
        for slot, number in zip(xifiles.SLOTS, gear):
            if number is None:
                continue
            data = data_of(number)
            datas.append(data)
            meshes = [xidat.read_os2(data, at)
                      for at, _, typ, _ in xidat.chunks(data) if typ == 0x2a]
            if slot in ('main', 'sub', 'ranged'):
                weapon_bones |= {v[k][0] for m in meshes
                                 for v in m['verts'] for k in (4, 5)}
            found += meshes
        for b in sorted(weapon_bones, reverse=True):
            while b:
                b = self.skel[b][0]
                weapon_bones.add(b)
        armed = look[xifiles.SLOTS.index('main')] & 0xfff
        layers = [char3ds.motion_named(data_of(race_files[k]),
                                       f'{motion}{digit}', base)
                  for digit, k in LAYERS]
        layers.append(char3ds.motion_named(
            data_of(race_files[ARMED if armed else UNARMED]),
            f'{motion}2', base))
        self.motion = char3ds.merged_motion(layers, weapon_bones)

        names, tris = char3ds.tris_of(found)
        textures = char3ds.find_textures(datas)
        self.textures = [texture_rgba(textures.get(n, (0, 8, 8, b'')))
                         for n in names]
        self.tex = np.array([t for t, _ in tris], np.int32)
        corners = [c for _, tri in tris for c in tri]
        self.a = np.array([c[0] for c in corners], np.float64)
        self.b = np.array([c[1] for c in corners], np.float64)
        self.uv = np.array([c[2] for c in corners], np.float64)
        self.ba = np.array([c[3] for c in corners], np.int32)
        self.bb = np.array([c[4] for c in corners], np.int32)
        rest = xidat.pose(self.skel, [self.motion], 0, char3ds.IDENT,
                          'motion*rest')
        self.unrest = xidat.mat_inverse_rigid(rest[0])

    @property
    def frames(self):
        return self.motion['frames']

    def corners(self, frame, yaw):
        """Every triangle corner's place in the game's space, (n, 3, 3),
        bone 0 at the origin turned to yaw.
        """
        root = xidat.mat_mul(self.unrest,
                             char3ds.standing((0, 0, 0), yaw, 1.0))
        mats = np.array(xidat.pose(self.skel, [self.motion], frame, root,
                                   'motion*rest'), np.float64)
        mats = mats.reshape((-1, 4, 4))
        nb = len(mats)
        ba, bb = np.minimum(self.ba, nb - 1), np.minimum(self.bb, nb - 1)
        p = (np.einsum('ni,nij->nj', self.a, mats[ba]) +
             np.einsum('ni,nij->nj', self.b, mats[bb]))
        return p[:, :3].reshape(-1, 3, 3)


def camera_basis(pitch):
    """The camera's right, up and forward in the game's space. The game's
    y grows downward; north is +z.
    """
    p = math.radians(pitch)
    forward = np.array([0.0, math.sin(p), math.cos(p)])
    right = np.array([1.0, 0.0, 0.0])
    up = np.cross(forward, right)
    if up[1] > 0:
        up = -up
    return right, up, forward


def rasterize(ch, tris, size, origin, px, basis):
    """Draw the triangles into an RGBA image of size (w, h), the place
    (0, 0, 0) at pixel origin, px pixels a yalm.
    """
    w, h = size
    right, up, forward = basis
    sx = origin[0] + tris @ right * px
    sy = origin[1] - tris @ up * px
    depth = tris @ forward
    color = np.zeros((h, w, 4), np.uint8)
    zbuf = np.full((h, w), np.inf)
    light = -forward * 0.6 + up * 0.7 - right * 0.4
    light /= np.linalg.norm(light)
    for t in range(len(tris)):
        x, y, z = sx[t], sy[t], depth[t]
        x0, x1 = max(int(x.min()), 0), min(int(x.max()) + 1, w)
        y0, y1 = max(int(y.min()), 0), min(int(y.max()) + 1, h)
        if x0 >= x1 or y0 >= y1:
            continue
        area = (x[1] - x[0]) * (y[2] - y[0]) - (x[2] - x[0]) * (y[1] - y[0])
        if abs(area) < 1e-9:
            continue
        gx, gy = np.meshgrid(np.arange(x0, x1) + 0.5,
                             np.arange(y0, y1) + 0.5)
        w0 = ((x[1] - gx) * (y[2] - gy) - (x[2] - gx) * (y[1] - gy)) / area
        w1 = ((x[2] - gx) * (y[0] - gy) - (x[0] - gx) * (y[2] - gy)) / area
        w2 = 1.0 - w0 - w1
        inside = (w0 >= 0) & (w1 >= 0) & (w2 >= 0)
        if not inside.any():
            continue
        zz = w0 * z[0] + w1 * z[1] + w2 * z[2]
        sub = zbuf[y0:y1, x0:x1]
        inside &= zz < sub
        if not inside.any():
            continue
        uv = ch.uv[3 * t:3 * t + 3]
        u = w0 * uv[0, 0] + w1 * uv[1, 0] + w2 * uv[2, 0]
        v = w0 * uv[0, 1] + w1 * uv[1, 1] + w2 * uv[2, 1]
        tex = ch.textures[ch.tex[t]]
        th, tw = tex.shape[:2]
        texel = tex[(np.floor(v * th).astype(int) % th),
                    (np.floor(u * tw).astype(int) % tw)]
        inside &= texel[..., 3] >= 128
        if not inside.any():
            continue
        n = np.cross(tris[t, 1] - tris[t, 0], tris[t, 2] - tris[t, 0])
        norm = np.linalg.norm(n)
        n = n / norm if norm else forward
        if n @ forward > 0:
            n = -n
        shade = 1.0 + 0.9 * max(0.0, float(n @ light))
        rgb = np.clip(texel[..., :3] * shade, 0, 255)
        sub[inside] = zz[inside]
        out = color[y0:y1, x0:x1]
        out[inside, :3] = rgb[inside]
        out[inside, 3] = 255
    return color


def shrink(img, k):
    """A box filter to 1/k the size: a pixel is opaque when half of its
    block is, its colour the opaque ones' mean.
    """
    h, w = img.shape[0] // k, img.shape[1] // k
    blocks = img[:h * k, :w * k].reshape(h, k, w, k, 4).astype(np.float64)
    alpha = blocks[..., 3] / 255.0
    cover = alpha.mean(axis=(1, 3))
    weight = alpha.sum(axis=(1, 3))
    rgb = (blocks[..., :3] * alpha[..., None]).sum(axis=(1, 3))
    rgb /= np.maximum(weight, 1e-9)[..., None]
    out = np.zeros((h, w, 4), np.uint8)
    solid = cover >= 0.5
    out[solid, :3] = np.clip(rgb[solid], 0, 255)
    out[solid, 3] = 255
    return out


def quantize(images, colors):
    """All images cut to one palette of the given colours."""
    sheet = np.concatenate([i.reshape(-1, 4) for i in images])
    solid = sheet[sheet[:, 3] == 255][:, :3]
    if solid.size == 0:
        return images
    strip = Image.fromarray(solid.reshape(1, -1, 3), 'RGB')
    pal = strip.quantize(colors, method=Image.Quantize.MEDIANCUT)
    out = []
    for img in images:
        rgb = Image.fromarray(np.ascontiguousarray(img[..., :3]), 'RGB')
        q = np.array(rgb.quantize(palette=pal, dither=Image.Dither.NONE)
                     .convert('RGB'))
        res = img.copy()
        res[..., :3] = np.where(img[..., 3:] == 255, q, 0)
        out.append(res)
    return out


def outline(img, color):
    """A one-pixel outline on the transparent pixels next to the sprite."""
    solid = img[..., 3] == 255
    near = np.zeros_like(solid)
    near[1:] |= solid[:-1]
    near[:-1] |= solid[1:]
    near[:, 1:] |= solid[:, :-1]
    near[:, :-1] |= solid[:, 1:]
    edge = near & ~solid
    out = img.copy()
    out[edge] = color
    return out


def main():
    ap = argparse.ArgumentParser(
        description=__doc__.split('\n', maxsplit=1)[0])
    ap.add_argument('game')
    ap.add_argument('--race', type=int, required=True)
    ap.add_argument('--look', type=xifiles.parse_look, required=True,
                    help='face,head,body,hands,legs,feet,main,sub,ranged')
    ap.add_argument('--motion', default='idl')
    ap.add_argument('--frames', type=int, default=1,
                    help='frames taken evenly from the motion')
    ap.add_argument('--pitch', type=float, default=40.0,
                    help='how far the camera looks down, in degrees')
    ap.add_argument('--scale', type=float, default=16.0,
                    help='pixels a yalm')
    ap.add_argument('--size', type=int, nargs=2, default=(48, 64),
                    metavar=('W', 'H'))
    ap.add_argument('--feet', type=int, default=8,
                    help='pixels from the bottom to the feet')
    ap.add_argument('--supersample', type=int, default=6)
    ap.add_argument('--colors', type=int, default=15)
    ap.add_argument('--no-outline', action='store_true')
    ap.add_argument('--image', default=xifiles.IMAGE,
                    help='the unpacked FFXiMain.dll')
    ap.add_argument('--name')
    ap.add_argument('--out', default='nds_sprites')
    args = ap.parse_args()

    ch = Character(args.game, args.image, args.race, args.look, args.motion)
    k = args.supersample
    w, h = args.size
    big = (w * k, h * k)
    origin = (w * k / 2, (h - args.feet) * k)
    basis = camera_basis(args.pitch)
    count = max(1, min(args.frames, ch.frames))
    frames = [round(i * ch.frames / count) for i in range(count)]

    sprites = []
    for d in range(len(DIRECTIONS)):
        # yaw 0 faces east (+x) and pi/2 south (-z), toward the camera
        yaw = math.pi / 2 + d * math.pi / 4
        for f in frames:
            img = rasterize(ch, ch.corners(f, yaw), big, origin,
                            args.scale * k, basis)
            sprites.append(shrink(img, k))
    sprites = quantize(sprites, args.colors)
    if not args.no_outline:
        sprites = [outline(s, (20, 16, 24, 255)) for s in sprites]

    os.makedirs(args.out, exist_ok=True)
    name = args.name or f'race{args.race}_{args.motion}'
    sheet = Image.new('RGBA', (w * count, h * len(DIRECTIONS)))
    for i, s in enumerate(sprites):
        d, f = divmod(i, count)
        img = Image.fromarray(s, 'RGBA')
        img.save(os.path.join(args.out, f'{name}_{DIRECTIONS[d]}_{f}.png'))
        sheet.paste(img, (f * w, d * h))
    sheet.save(os.path.join(args.out, f'{name}_sheet.png'))
    meta = {'race': args.race, 'look': [hex(x) for x in args.look],
            'motion': args.motion, 'motion_frames': ch.frames,
            'frames': frames, 'directions': list(DIRECTIONS),
            'size': [w, h], 'feet': [w // 2, h - args.feet],
            'pitch': args.pitch, 'pixels_a_yalm': args.scale,
            'supersample': k, 'colors': args.colors,
            'outline': not args.no_outline}
    with open(os.path.join(args.out, f'{name}.json'), 'w',
              encoding='utf-8') as f:
        json.dump(meta, f, indent=1)
    print(f'{args.out}: {len(sprites)} sprites of {w}x{h}, '
          f'{len(ch.tex)} triangles, {ch.frames} motion frames')


if __name__ == '__main__':
    sys.exit(main())
