"""A scene area's glows, recorded from the PC client, for the 3DS client.

  py -3.12 tools/scenefx3ds.py <recording> <textures> --out <file.rfx>
      [--frames FIRST:LAST:STEP] [--max-tris N] [--fps N]

The recording is what FFXI_FXREC (runtime/portable/winapi/d3d8.c) wrote
while the scene played, with FFXI_FXREC_ALL set and cut down to the draws
that add light (their blend's destination is ONE): rec.bin's layout is in
tools/fxrec3ds.py. <textures> is the folder of its tex_<handle>.bin files.

The output is a recording the 3DS plays as an effect (fxrec3ds.py's
format), in the scene's own world, so a scene area's pack and its glows
line up. The frames chosen are played in a loop. A frame keeps its
N largest triangles that are not flat: the game draws the glows in layers
of thousands of triangles and the 3DS cannot.

Made from your own game files. Keep them on your own console.
"""
import argparse
import os
import struct
import sys

import numpy as np

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import fxrec3ds  # noqa: E402  pylint: disable=wrong-import-position
import lz11  # noqa: E402  pylint: disable=wrong-import-position

D3DBLEND_ONE = 2
FLAT = 0.02  # a triangle with less area than this is a strip's turn
# a texture drawn with more triangles than this in a frame is a layered
# glow, thinned; the others (sparks, stars) are kept whole
LIGHT = 400


def read_frames(path, wanted, world=True):
    """({frame: [(head, corners)]}, {frame: ms}) for the frames in wanted.

    head is the draw's 11 words; corners an (n, 3, 6) array of x, y, z in
    the world, u, v and the colour's bits. A frame's view undoes the
    camera the game drew them from; with world false the corners stay in
    the camera's space.
    """
    with open(path, 'rb') as f:
        data = f.read()
    frames, times, at, frame, unview = {}, {}, 0, -1, None
    while at + 4 <= len(data):
        tag = data[at:at + 4]
        if tag == b'FRAM':
            frame += 1
            times[frame] = struct.unpack_from('<I', data, at + 8)[0]
            view = struct.unpack_from('<16f', data, at + 12)
            unview = np.array(fxrec3ds.mat_inverse(view)).reshape(4, 4)
            at += 140
        elif tag == b'DRAW':
            head = struct.unpack_from('<11I', data, at + 4)
            end = at + 48 + head[10] * 72
            if end > len(data):
                break
            if frame in wanted:
                raw = np.frombuffer(data, np.float32, head[10] * 18,
                                    at + 48).reshape(-1, 3, 6).copy()
                if world:
                    world_pos = np.c_[raw[:, :, :3].reshape(-1, 3),
                                      np.ones(raw.shape[0] * 3)] @ unview
                    raw[:, :, :3] = world_pos[:, :3].reshape(-1, 3, 3)
                frames.setdefault(frame, []).append((head, raw))
            at = end
        else:
            break
    return frames, times


def area(tris):
    """Each triangle's area."""
    cross = np.cross(tris[:, 1, :3] - tris[:, 0, :3],
                     tris[:, 2, :3] - tris[:, 0, :3])
    return np.linalg.norm(cross, axis=1) / 2


def rgba(bits):
    """A D3DCOLOR's red, green, blue and alpha."""
    return tuple(bits >> s & 0xFF for s in (16, 8, 0, 24))


def main():
    """Reads the recording and writes the effect."""
    ap = argparse.ArgumentParser()
    ap.add_argument('recording')
    ap.add_argument('textures')
    ap.add_argument('--out', required=True)
    ap.add_argument('--frames', default='0:1:1')
    ap.add_argument('--max-tris', type=int, default=3000)
    ap.add_argument('--fps', type=int, default=5)
    ap.add_argument('--max-area', type=float, default=1e9,
                    help='drop larger triangles (flares that face the '
                    'recording\'s camera)')
    ap.add_argument('--overlay', action='store_true',
                    help='keep the camera\'s space and the recording\'s '
                    'own clock (titles and logos)')
    ap.add_argument('--flip-z', action='store_true')
    ap.add_argument('--scale', type=float, default=20.0,
                    help='how far an overlay is pushed from the camera')
    args = ap.parse_args()
    first, last, step = (int(x) for x in args.frames.split(':'))
    if args.overlay:
        first, last, step = 0, 1 << 20, 1
    wanted = range(first, last, step)
    recorded, times = read_frames(args.recording, wanted,
                                  not args.overlay)
    textures, tex_index, out = [], {}, []
    light_max = 1 << 30 if args.overlay else LIGHT
    start = None
    for n in sorted(recorded):
        if args.overlay:
            if start is None:
                start = times[n]
            at = round((times[n] - start) * args.fps / 1000)
            while len(out) < at:
                out.append({})
            for _, tris in recorded[n]:
                tris[:, :, :3] *= args.scale
                if args.flip_z:
                    tris[:, :, 2] *= -1
        kept, light = [], []
        count = {}
        for head, tris in recorded[n]:
            count[head[0]] = count.get(head[0], 0) + len(tris)
        for head, tris in recorded[n]:
            big = area(tris)
            for k in np.nonzero((big > FLAT) & (big < args.max_area))[0]:
                if count[head[0]] > light_max:
                    kept.append((big[k], head, tris[k]))
                else:
                    light.append((big[k], head, tris[k]))
        kept.sort(key=lambda t: -t[0])
        groups = {}
        for _, head, tri in kept[:args.max_tris] + light:
            handle = head[0]
            if handle and handle not in tex_index:
                path = os.path.join(args.textures, f'tex_{handle:08x}.bin')
                if os.path.exists(path):
                    tex_index[handle] = len(textures)
                    textures.append(fxrec3ds.read_texture(path))
                else:
                    tex_index[handle] = None
            added = head[1] and head[3] == D3DBLEND_ONE
            flags = (fxrec3ds.ATEST if head[4] else 0) | \
                (fxrec3ds.ADDED if added else 0) | \
                (fxrec3ds.BLENDED if head[1] else 0)
            halve = head[7] == fxrec3ds.D3DTOP_MODULATE
            double_alpha = head[8] == fxrec3ds.D3DTOP_MODULATE2X
            corners = []
            for v in tri:
                bits = struct.unpack('<I', struct.pack('<f', v[5]))[0]
                corners.append(((float(v[0]), float(v[1]), float(v[2])),
                                float(v[3]), float(v[4]), bits))
            if double_alpha and any(c[3] >> 24 > 0x80 for c in corners):
                flags |= fxrec3ds.ALPHA_4X
                double_alpha = False
            key = (tex_index.get(handle), flags)
            groups.setdefault(key, []).append(tuple(
                fxrec3ds.corner(c, halve, double_alpha) for c in corners))
        out.append(groups)
    body = fxrec3ds.pack_rfx(textures, out, len(out), args.fps)
    with open(args.out, 'wb') as f:
        f.write(lz11.compress(bytes(body)))
    print(f'{len(out)} frames, {len(textures)} textures, '
          f'{len(body) >> 10} KB')


if __name__ == '__main__':
    main()
