"""Spell effects recorded from the PC client, for the 3DS client.

  py -3.12 tools/fxrec3ds.py <recordings> --out <folder> [--show N]
  py -3.12 tools/fxrec3ds.py <recordings> --out <folder> --sounds <dirs>
  py -3.12 tools/fxrec3ds.py <recordings> --out <folder> --models
  py -3.12 tools/fxrec3ds.py <folder> --compress

The PC client records with FFXI_FXREC (runtime/portable/winapi/d3d8.c):
each recording's folder (<recordings>/<spell>/) holds rec.bin, each
texture it drew (tex_<handle>.bin) and meta.json (the spell, where its
target stood and the second recorded before its cast).

rec.bin, little-endian: "FRAM", the frame, its time (milliseconds from
the recording's start), the view and projection (16 floats each);
"DRAW", the texture's handle, alpha blend on, its source and
destination blend, alpha test on and its reference, z write, the
texture stage's colour and alpha operations, 1 when a vertex shader
placed it, the triangles, then each corner: x, y, z (seen from the
camera, which the frame's view undoes here; for a shader's, on the
screen: x, y, z over w, which its view and projection undo), u, v
(floats) and its colour (D3DCOLOR).

The recorder keeps only the effect's draws: those whose texture the
frames before the cast did not draw.

Each recording is played FPS frames a second on the 3DS: its frames
are taken FPS a second of the time recorded, from the first that draws
to the last. One bigger than BUDGET keeps every other frame, at half
the rate, until it fits or plays MIN_FPS a second: the 3DS reads a
recording whole into a heap of a few megabytes.

The part before the cast ends (meta.json's before + cast
seconds in) is the casting's, shown on the caster; the rest is shown
on the target. Positions are made relative to where the target stood
(meta.json's pos), in FFXI's axes, as the 3DS world's. A recording
cast at another (meta.json's target_pos) places each draw on the line
from the caster to the target instead, turned so that the line runs
along +x: the 3DS puts it on the line between the two where they stand,
turned as that line runs. A draw whose middle is near one of the two
belongs to that one and keeps its distance from it, however far apart
they stand. A bolt on its way is placed as a part of the distance.
An effect on several targets is not repeated on each: some parts are (a
cure's), and an area attack's later targets have parts of their own. The
recording with two targets (<spell>/two/, its meta.json's second_pos) tells
which: the first target's parts that the second shows too are marked, and
those drawn for the second alone are added, each started as late as the
other recording would (TWO_SPEED).
What an ability used on oneself draws (meta.json's "itself") is all the
caster's. One that reaches others too is recorded with the monster as
another it reaches ("others"): what is drawn there is for those alone.
Each frame's triangles go in batches of one texture and blending, as a
zone pack's (tools/zone3ds.py); colours under a plain modulate are
halved, as the 3DS doubles them as FFXI's zone art wants, and alpha
under a doubling one (MODULATE2X) is doubled, which the 3DS does not.

  <out>/spells/<n>.rfx   "XR3F0001", the textures (32 bits), each:
    format, width, height, levels, bytes (32 bits), then the bytes; then
    FPS, the frames (32 bits), the first frame of the target's part (32
    bits), then each frame: its batches (32 bits), each: its texture
    (32 bits, ~0 none), flags (32 bits: 1 alpha test, 2 added light, 4
    blended, 8 alpha doubled once more, 16 placed on the line from the
    caster to the target, its place on it in bits 8 to 15: 0 the caster,
    LINE_STEPS the target, 32 a sprite facing the camera, 64 shown on
    those an ability reaches besides its caster, 128 shown only on the
    targets after the first, 0x10000 shown on those too), vertices,
    indices (32 bits),
    origin x, y, z, scale, texture scale u, v and offset u, v (floats),
    the vertices and the indices (padded to 4)
  Each file is written in LZ11 (tools/lz11.py), as the card reads at
  about 1.5 MB a second and the effects halve. --compress compresses
  the .rfx files in a folder (and its world/ and spells/) that are not.

A model's alpha is doubled once more: the PC's shader takes a vertex
shader's four times over, and a model the 3DS draws from a recording
(--models: a Home Point crystal, recorded by spawning it) shows that
strong on the PC too. Those go in <out>/world/<model>.rfx.

The sounds come from recordings made with a client that notes each
sound effect the game plays (se.txt: milliseconds from the recording's
start, the effect's number). Those from where the spell lands on go in
  <out>/spells/sounds.bin   "XS3S0001", the animations (32 bits), each:
    its number and its sounds (16 bits each), then each sound: its
    milliseconds after the spell lands and its effect (32 bits each)

Made from your own game files. Keep them on your own console.
"""
import argparse
import bisect
import glob
import json
import math
import multiprocessing
import os
import struct
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import lz11  # noqa: E402  pylint: disable=wrong-import-position
import zone3ds  # noqa: E402  pylint: disable=wrong-import-position

FPS = 20
BUDGET, MIN_FPS = 1536 * 1024, 5
AFTER = 7.0  # seconds recorded after the cast ends (record_spells)
SOUND_TWICE = 100  # ms: the same sound again this soon is the same one
D3DBLEND_ONE = 2
D3DTOP_MODULATE, D3DTOP_MODULATE2X = 4, 5
ATEST, ADDED, BLENDED, ALPHA_4X = 1, 2, 4, 8
# placed on the line from the caster to the target, its place on it (in
# LINE_STEPS) in bits 8 to 15
ON_LINE, LINE_STEPS = 16, 20
# a draw nearer an end than this goes whole with the caster or the target.
# Measured on weapon skills recorded at 2.5 and at 8 yalms
NEAR = 0.3
# the same for a texture that flies from one to the other (flying)
FLYING_NEAR = 0.1
FLIGHT = ((0.2, 0.4), (0.4, 0.6), (0.6, 0.8))
FLIGHT_SHARE = 0.03
MELEE_SNAP = 0.35
# a draw farther than this from the caster and the target is not placed in
# the world: a character drawn again in a space of its own (a job
# ability's glow), left out
FAR = 20.0
# a sprite the PC turned to its camera, flat or curved (Protect's crystal):
# its middle normal is where the camera looked (FACING, the cosine). A ring
# about the caster or a solid is some degrees off, as the camera looks down
FACES_CAMERA, FACING = 32, 0.9995
# shown only on those an ability reaches besides its caster
OTHERS = 64
# what the targets after the first show: those drawn for them alone, and the
# first target's that each of them shows too
LATER, EACH = 128, 1 << 16
# the recording with two targets, in a recording's folder (fxrecord.py)
TWO = 'two'
# with two targets the game starts an effect's parts this much sooner after
# it lands; each then plays at its usual speed
TWO_SPEED = 1.43
# a part of the first target's is EACH when the second draws this share of
# it or more, starting within so many seconds
EACH_SHARE, EACH_SECONDS = 0.8, 0.3
# a part whose draws near the second target are mostly farther from it than
# this (yalms) is the first target's, flung wide
SECOND_NEAR = 4.0


def mat_mul(a, b):
    """4x4 row-major product, as D3D's row vectors use them."""
    return [sum(a[4 * r + k] * b[4 * k + c] for k in range(4))
            for r in range(4) for c in range(4)]


def mat_inverse(m):
    """A 4x4's inverse (Gauss-Jordan), or None."""
    a = [list(m[4 * r:4 * r + 4]) + [1.0 if r == c else 0.0
                                      for c in range(4)] for r in range(4)]
    for c in range(4):
        p = max(range(c, 4), key=lambda r, c=c: abs(a[r][c]))
        if abs(a[p][c]) < 1e-12:
            return None
        a[c], a[p] = a[p], a[c]
        k = a[c][c]
        a[c] = [v / k for v in a[c]]
        for r in range(4):
            if r != c and a[r][c]:
                f = a[r][c]
                a[r] = [x - f * y for x, y in zip(a[r], a[c])]
    return [a[r][4 + c] for r in range(4) for c in range(4)]


def unproject(inv, x, y, z):
    v = [x * inv[0] + y * inv[4] + z * inv[8] + inv[12],
         x * inv[1] + y * inv[5] + z * inv[9] + inv[13],
         x * inv[2] + y * inv[6] + z * inv[10] + inv[14],
         x * inv[3] + y * inv[7] + z * inv[11] + inv[15]]
    w = v[3] if v[3] else 1.0
    return v[0] / w, v[1] / w, v[2] / w


def read_recording(path):
    """The frames: [(seconds, [draw, ...])], each draw a dict."""
    with open(path, 'rb') as f:
        data = f.read()
    frames, at, inv, unview, forward = [], 0, None, None, None
    while at + 4 <= len(data):
        tag = data[at:at + 4]
        if tag == b'FRAM':
            ms = struct.unpack_from('<I', data, at + 8)[0]
            view = struct.unpack_from('<16f', data, at + 12)
            proj = struct.unpack_from('<16f', data, at + 76)
            inv = mat_inverse(mat_mul(view, proj))
            unview = mat_inverse(view)
            forward = (view[2], view[6], view[10])
            frames.append((ms / 1000.0, []))
            at += 12 + 128
        elif tag == b'DRAW':
            h = struct.unpack_from('<11I', data, at + 4)
            ntri = h[10]
            at += 48
            corners = []
            for _ in range(3 * ntri):
                x, y, z, u, v = struct.unpack_from('<5f', data, at)
                colour = struct.unpack_from('<I', data, at + 20)[0]
                if h[9] and inv:
                    x, y, z = unproject(inv, x, y, z)
                elif unview:
                    x, y, z = unproject(unview, x, y, z)
                corners.append(((x, y, z), u, v, colour))
                at += 24
            if frames:
                frames[-1][1].append({
                    'tex': h[0], 'blend': h[1], 'src': h[2], 'dst': h[3],
                    'atest': h[4], 'aref': h[5], 'zwrite': h[6],
                    'colorop': h[7], 'alphaop': h[8], 'shader': h[9],
                    'forward': forward,
                    'corners': corners})
        else:
            break
    return frames


def effect_draws(frames, before):
    """The frames from the cast on, with only the effect's draws: those
    whose texture the first `before` frames did not draw."""
    seen = {d['tex'] for _, draws in frames[:before] for d in draws}
    return [(n, [d for d in draws if d['tex'] not in seen])
            for n, draws in frames[before:]]


def read_texture(path):
    """A recorded texture: (D3D format, width, height, bytes)."""
    with open(path, 'rb') as f:
        data = f.read()
    fmt, w, h, size = struct.unpack_from('<4I', data, 0)
    return fmt, w, h, data[16:16 + size]


def corner(c, halve, double_alpha):
    (x, y, z), u, v, colour = c
    b, g, r, a = (colour >> s & 0xFF for s in (0, 8, 16, 24))
    if halve:
        r, g, b = r // 2, g // 2, b // 2
    if double_alpha:
        a = min(255, 2 * a)
    return (x, y, z), u, v, (r, g, b, a)


def faces_camera(corners, forward):
    """Whether the PC turned a draw to its camera, which looked along
    forward."""
    total = [0.0, 0.0, 0.0]
    for i in range(0, len(corners) - 2, 3):
        a, b, c = (corners[i + k][0] for k in range(3))
        u = [b[j] - a[j] for j in range(3)]
        v = [c[j] - a[j] for j in range(3)]
        n = (u[1] * v[2] - u[2] * v[1], u[2] * v[0] - u[0] * v[2],
             u[0] * v[1] - u[1] * v[0])
        # each triangle's normal, turned to one side, summed
        side = 1 if sum(n[j] * forward[j] for j in range(3)) >= 0 else -1
        total = [total[j] + side * n[j] for j in range(3)]
    size = math.sqrt(sum(x * x for x in total))
    return size > 0 and \
        sum(total[j] * forward[j] for j in range(3)) >= FACING * size


def pieces(corners):
    """The corners' indices, in lists of triangles that share corners."""
    found = []  # [places, indices]
    for i in range(0, len(corners) - 2, 3):
        places = {tuple(round(x, 3) for x in corners[i + k][0])
                  for k in range(3)}
        indices = [i, i + 1, i + 2]
        apart = []
        for piece in found:
            if piece[0] & places:
                places |= piece[0]
                indices = piece[1] + indices
            else:
                apart.append(piece)
        found = apart + [[places, indices]]
    return [indices for _, indices in found]


def upright(corners, forward):
    """A sprite's corners stood up, each piece whole and about its
    middle. The PC turned them to a camera that looked down; the 3DS's
    looks from elsewhere."""
    flat = math.hypot(forward[0], forward[2])
    if flat < 1e-6:
        return corners
    ax, az = forward[0] / flat, forward[2] / flat
    sin_t, cos_t = forward[1], flat
    out = list(corners)
    for indices in pieces(corners):
        mid = [sum(corners[i][0][j] for i in indices) / len(indices)
               for j in range(3)]
        for i in indices:
            x, y, z = (corners[i][0][j] - mid[j] for j in range(3))
            along, across = x * ax + z * az, x * az - z * ax
            along, y = along * cos_t + y * sin_t, y * cos_t - along * sin_t
            out[i] = ((mid[0] + along * ax + across * az, mid[1] + y,
                       mid[2] + along * az - across * ax),) + \
                tuple(corners[i][1:])
    return out


def far_off(corners, places):
    """Whether a draw's middle is farther than FAR from every place, or
    is nowhere (a corner not a number)."""
    n = len(corners)
    mid = [sum(c[0][k] for c in corners) / n for k in range(3)]
    if not all(math.isfinite(v) for v in mid):
        return True
    return all(sum((mid[k] - p[k]) ** 2 for k in range(3)) > FAR * FAR
               for p in places)


def line_place(corners, origin, line):
    """Where a draw's middle is along the line: 0 the caster, 1 the
    target."""
    dx, dy, dz, d2, _, _ = line
    n = len(corners)
    cx, cy, cz = (sum(c[0][j] for c in corners) / n - origin[j]
                  for j in range(3))
    return (cx * dx + cy * dy + cz * dz) / d2


def flying(places):
    """Whether a texture whose draws are at these places flies from the
    caster to the target: it is drawn near both, and all along."""
    return min(places) < 0.3 and max(places) > 0.8 and all(
        sum(lo <= p < hi for p in places) >= FLIGHT_SHARE * len(places)
        for lo, hi in FLIGHT)


def line_steps(frames, origin, line, meta, melee):
    """A function giving a draw's place on the line, in LINE_STEPS.

    A melee hit's part, a texture over all frames, goes whole on the
    attacker, or on the target when its middle is where the blow lands
    (MELEE_SNAP or more along): a ring around the attacker stays one.
    """
    if meta.get('itself') and not meta.get('others'):
        return lambda d: 0
    draws = [d for _, ds in frames for d in ds if d['corners']]
    if melee:
        parts = {}
        for d in draws:
            parts.setdefault(d['tex'], []).extend(d['corners'])
        ends = {tex: LINE_STEPS
                if line_place(cs, origin, line) >= MELEE_SNAP else 0
                for tex, cs in parts.items()}
        return lambda d: ends[d['tex']]
    if meta.get('itself'):
        return lambda d: LINE_STEPS \
            if line_place(d['corners'], origin, line) > 0.5 else 0
    places = {}
    for d in draws:
        places.setdefault(d['tex'], []).append(
            line_place(d['corners'], origin, line))
    near = {tex: FLYING_NEAR if flying(ps) else NEAR
            for tex, ps in places.items()}

    def step(d):
        f = line_place(d['corners'], origin, line)
        if f < near[d['tex']]:
            return 0
        if f > 1.0 - near[d['tex']]:
            return LINE_STEPS
        return round(f * LINE_STEPS)
    return step


def from_line(step, origin, line):
    """A function making a corner relative to a place on the line, turned
    so that the line runs along +x."""
    dx, dy, dz, _, cos_a, sin_a = line
    f = step / LINE_STEPS
    ax, ay, az = (o + f * d for o, d in zip(origin, (dx, dy, dz)))

    def relative(p):
        x, y, z = p[0] - ax, p[1] - ay, p[2] - az
        return x * cos_a + z * sin_a, y, -x * sin_a + z * cos_a
    return relative


def seen_along(line, forward):
    """The line with the camera's heading in place of its own, for draws
    that face the camera. forward is the view's z, which points back."""
    flat = math.hypot(forward[0], forward[2])
    if flat < 1e-6:
        return line
    return line[:4] + (-forward[0] / flat, -forward[2] / flat)


def line_to(pos, target):
    """The line from the caster to a target: its run, the square of its
    length and its heading's cosine and sine. None when they are close."""
    dx, dy, dz = (b - a for a, b in zip(pos[:3], target[:3]))
    if dx * dx + dz * dz <= 1.0:
        return None
    a = math.atan2(dz, dx)
    return (dx, dy, dz, dx * dx + dy * dy + dz * dz, math.cos(a),
            math.sin(a))


class Textures:
    """The textures of an effect's recordings, each one once."""

    def __init__(self):
        self.kept = []
        self.at = {}  # a texture's bytes -> its place in kept
        self.index = {}  # a file -> its texture's place, None without one

    def find(self, folder, handle):
        path = os.path.join(folder, f'tex_{handle:08x}.bin')
        if path not in self.index:
            self.index[path] = None
            if handle and os.path.exists(path):
                texture = read_texture(path)
                self.index[path] = self.at.setdefault(texture,
                                                      len(self.kept))
                if self.index[path] == len(self.kept):
                    self.kept.append(texture)
        return self.index[path]


def part_key(textures, folder, d):
    """What tells a draw's part from others in both its recordings."""
    return textures.find(folder, d['tex']), d['blend'], d['dst']


def second_draws(folder, textures):
    """What the targets after the first show, from the recording with two
    (TWO): the keys of the first's parts that the second repeats, the
    parts drawn for the second alone, each its frames' times (seconds
    after it lands) and draws, and the line to it."""
    folder = os.path.join(folder, TWO)
    try:
        with open(os.path.join(folder, 'meta.json'), encoding='utf8') as f:
            meta = json.load(f)
        frames = read_recording(os.path.join(folder, 'rec.bin'))
    except OSError:
        return set(), [], None
    places = [meta['pos'][:3], meta['target_pos'], meta['second_pos']]
    lands = meta['before'] + meta['cast']
    found = {}  # key -> the first's and the second's draws' times, distances
    near = {}  # key -> the second's draws in each frame
    for when, draws in frames:
        for d in draws:
            if not d['corners'] or far_off(d['corners'], places):
                continue
            n = len(d['corners'])
            x, z = (sum(c[0][j] for c in d['corners']) / n for j in (0, 2))
            away = [math.hypot(x - q[0], z - q[2]) for q in places]
            who = away.index(min(away))
            key = part_key(textures, folder, d)
            if who:
                found.setdefault(key, ([], []))[who - 1].append(
                    (when, away[who]))
            if who == 2:
                near.setdefault(key, {}).setdefault(when, []).append(d)
    each, later = set(), []
    for key, (first, second) in found.items():
        if not second or sorted(a for _, a in second)[len(second) // 2] > \
                SECOND_NEAR:
            continue
        if first and len(second) >= EACH_SHARE * len(first) and \
                abs(second[0][0] - first[0][0]) <= EACH_SECONDS:
            each.add(key)
        else:
            start = second[0][0]
            shift = (TWO_SPEED - 1) * max(0.0, start - lands) - lands
            shown = [when for when, _ in frames
                     if start <= when <= second[-1][0]]
            later.append(([when + shift for when in shown],
                          [near[key].get(when, []) for when in shown]))
    return each, later, line_to(*places[::2])


def add_draw(groups, d, tex, flags, relative, model):
    """A draw's triangles put with those of its texture and flags."""
    flags |= (ATEST if d['atest'] else 0) | \
        (ADDED if d['blend'] and d['dst'] == D3DBLEND_ONE else 0) | \
        (BLENDED if d['blend'] else 0) | \
        (ALPHA_4X if (d['shader'] or model) and
         d['alphaop'] == D3DTOP_MODULATE2X else 0)
    cs = d['corners']
    if flags & ON_LINE and faces_camera(cs, d['forward']):
        flags |= FACES_CAMERA
        cs = upright(cs, d['forward'])
    halve = d['colorop'] == D3DTOP_MODULATE
    double_alpha = d['alphaop'] == D3DTOP_MODULATE2X
    # alpha doubled past 1: the 3DS doubles it after the texture's, as the
    # PC does, so that it is not cut at 1 before
    if double_alpha and not flags & ALPHA_4X and any(
            c[3] >> 24 > 0x80 for c in cs):
        flags |= ALPHA_4X
        double_alpha = False
    tris = groups.setdefault((tex, flags), [])
    for i in range(0, len(cs) - 2, 3):
        tris.append(tuple(
            corner((relative(c[0]), c[1], c[2], c[3]), halve, double_alpha)
            for c in cs[i:i + 3]))


def convert(folder, model=False, melee=False):
    """A recording's textures and frames, for the 3DS; None if empty."""
    with open(os.path.join(folder, 'meta.json'),
              encoding='utf8') as f:
        meta = json.load(f)
    frames = read_recording(os.path.join(folder, 'rec.bin'))
    drawn = [when for when, draws in frames if draws]
    if not drawn:
        return None
    target_from = meta['before'] + meta['cast']
    origin = meta['pos'][:3]
    places = [origin]
    line = None
    if meta.get('target_pos'):
        places.append(meta['target_pos'][:3])
        line = line_to(origin, places[1])
    step_of = line_steps(frames, origin, line, meta, melee) \
        if line else None
    textures, out = Textures(), []
    each, later, later_line = second_draws(folder, textures)
    last = max([drawn[-1]] + [target_from + times[-1] for times, _ in later])

    def from_origin(p):
        return tuple(a - b for a, b in zip(p, origin))

    # from where it lands when it draws nothing yet then: a melee
    # hit's spark waits there for the swing, as its sounds do
    t, part = min(drawn[0], target_from), None
    k = 0
    while t <= last:
        while k + 1 < len(frames) and frames[k + 1][0] <= t:
            k += 1
        if part is None and t >= target_from:
            part = len(out)
        groups = {}
        for d in frames[k][1] if t <= drawn[-1] else []:
            if not d['corners'] or far_off(d['corners'], places):
                continue
            flags, relative = 0, from_origin
            if line:
                step = step_of(d)
                relative = from_line(step, origin, line)
                flags = ON_LINE | step << 8
                if step and meta.get('itself') and meta.get('others'):
                    flags |= OTHERS
                if step == LINE_STEPS and \
                        part_key(textures, folder, d) in each:
                    flags |= EACH
            add_draw(groups, d, textures.find(folder, d['tex']), flags,
                     relative, model)
        for times, draws in later:
            at = bisect.bisect_right(times, t - target_from) - 1
            if at < 0 or t - target_from > times[-1]:
                continue
            for d in draws[at]:
                way = later_line
                if faces_camera(d['corners'], d['forward']):
                    way = seen_along(later_line, d['forward'])
                add_draw(groups, d,
                         textures.find(os.path.join(folder, TWO), d['tex']),
                         ON_LINE | LINE_STEPS << 8 | LATER,
                         from_line(LINE_STEPS, origin, way), model)
        out.append(groups)
        t += 1.0 / FPS
    return textures.kept, out, part if part is not None else len(out)


def write(path, textures, frames, part):
    """The recording at path, its rate halved while it is over BUDGET."""
    fps = FPS
    body = pack_rfx(textures, frames, part, fps)
    while len(body) > BUDGET and fps // 2 >= MIN_FPS:
        frames, part, fps = frames[::2], part // 2, fps // 2
        body = pack_rfx(textures, frames, part, fps)
    with open(path, 'wb') as f:
        f.write(lz11.compress(bytes(body)))
    return fps


def convert_one(job):
    """One recording (its folder, the file, --models, --melee) made into
    its file. A line that says what was made, None for an empty one."""
    folder, dst, models, melee = job
    got = convert(folder, models, melee)
    if not got:
        return None
    write(dst + '.tmp', *got)
    os.replace(dst + '.tmp', dst)
    return (f'effect {os.path.basename(folder)}: {len(got[1])} frames, '
            f'casting {got[2]}, {os.path.getsize(dst) >> 10} KB')


def convert_all(jobs, keep):
    """The recordings made into files, half the cores at it: how many.
    keep leaves a file newer than its recording."""
    def current(folder, dst, *_):
        return os.path.exists(dst) and os.path.getmtime(dst) >= \
            os.path.getmtime(os.path.join(folder, 'meta.json'))
    todo = [j for j in jobs if not (keep and current(*j))]
    made = len(jobs) - len(todo)
    if not todo:
        return made
    with multiprocessing.Pool(max(1, (os.cpu_count() or 2) // 2)) as pool:
        for line in pool.imap(convert_one, todo):
            if line:
                made += 1
                print(line, flush=True)
    return made


def compress_file(path):
    """An .rfx file compressed in place, if it is not; its sizes."""
    with open(path, 'rb') as f:
        data = f.read()
    if not data.startswith(b'XR3F'):
        return len(data), len(data)
    packed = lz11.compress(data)
    with open(path + '.tmp', 'wb') as f:
        f.write(packed)
    os.replace(path + '.tmp', path)
    return len(data), len(packed)


def compress_all(folder):
    """Every .rfx under folder compressed, on all the cores."""
    paths = sorted(glob.glob(os.path.join(folder, '**', '*.rfx'),
                             recursive=True))
    with multiprocessing.Pool() as pool:
        sizes = pool.map(compress_file, paths, chunksize=4)
    raw = sum(a for a, _ in sizes)
    packed = sum(b for _, b in sizes)
    print(f'{len(paths)} effects: {raw >> 20} MB as {packed >> 20} MB')


def pack_rfx(textures, frames, part, fps):
    body = bytearray(b'XR3F0001' + struct.pack('<I', len(textures)))
    for fmt, w, h, data in textures:
        f, tw, th, levels, texels = zone3ds.convert_texture(fmt, w, h, data)
        body += struct.pack('<5I', f, tw, th, levels, len(texels)) + texels
    body += struct.pack('<3I', fps, len(frames), part)
    for groups in frames:
        batches = []
        for (tex, flags), tris in groups.items():
            b = zone3ds.Batch()
            for t in tris:
                if b.full():
                    batches.append((tex, flags, b))
                    b = zone3ds.Batch()
                b.add(t)
            if b.verts:
                batches.append((tex, flags, b))
        body += struct.pack('<I', len(batches))
        for tex, flags, b in batches:
            vb, ib, org, scale, uvs, uvo = b.pack()
            body += struct.pack('<4I8f', 0xFFFFFFFF if tex is None else tex,
                                flags, len(b.verts), len(ib) // 2, *org,
                                scale, *uvs, *uvo)
            body += vb + ib + bytes(-len(ib) % 4)
    return body


# sound effects numbered from here are an entity's own (101001 a step,
# 207007 a monster's cry, 501003 a Hume's voice)
ENTITY_SOUNDS = 100000


def read_sounds(folder):
    """A recording's sounds: (ms after the spell lands, effect) pairs.

    The game plays some sounds twice at once: one of each is kept. A
    character's or monster's own sounds (its voice, cries and steps,
    ENTITY_SOUNDS and up) are those of who was recorded, not of the
    spell: the client plays each entity's own.
    """
    path = os.path.join(folder, 'se.txt')
    if not os.path.exists(path):
        return []
    with open(os.path.join(folder, 'meta.json'),
              encoding='utf8') as f:
        meta = json.load(f)
    lands = int((meta['before'] + meta['cast']) * 1000)
    sounds = []
    with open(path, encoding='utf8') as f:
        for line in f:
            ms, se = (int(v) for v in line.split())
            if se & 0x80000000 or se >= ENTITY_SOUNDS:
                continue
            if any(s == se and ms - t < SOUND_TWICE for t, s in sounds):
                continue
            sounds.append((ms, se))
    return [(ms - lands, se) for ms, se in sounds if ms >= lands]


def write_sounds(folders, path):
    """Every recording's sounds in one table, from folders of recordings;
    how many animations have some."""
    table = []
    for folder in sorted(f for recordings in folders
                         for f in glob.glob(os.path.join(recordings, '*'))):
        name = os.path.basename(folder)
        if not name.isdigit():
            continue
        sounds = read_sounds(folder)
        if sounds:
            table.append((int(name), sounds))
    body = bytearray(b'XS3S0001' + struct.pack('<I', len(table)))
    for anim, sounds in table:
        body += struct.pack('<2H', anim, len(sounds))
        for ms, se in sounds:
            body += struct.pack('<2I', ms, se)
    with open(path, 'wb') as f:
        f.write(body)
    return len(table)


def main():
    ap = argparse.ArgumentParser(
        description=__doc__.split('\n', maxsplit=1)[0])
    ap.add_argument('recordings')
    ap.add_argument('--out')
    ap.add_argument('--sounds', nargs='+',
                    help='folders of recordings with se.txt, for sounds.bin')
    ap.add_argument('--show', type=int, help='describe one spell')
    ap.add_argument('--melee', action='store_true',
                    help='melee hits (record_hits): parts on the target '
                    'or the attacker, each whole')
    ap.add_argument('--models', action='store_true',
                    help='recordings of models (record_world), to world/')
    ap.add_argument('--keep', action='store_true',
                    help='leave the files newer than their recording')
    ap.add_argument('--compress', action='store_true',
                    help='compress the .rfx files already in recordings')
    args = ap.parse_args()
    if args.compress:
        compress_all(args.recordings)
        return
    if args.out and args.sounds:
        os.makedirs(os.path.join(args.out, 'spells'), exist_ok=True)
        made = write_sounds(args.sounds,
                            os.path.join(args.out, 'spells', 'sounds.bin'))
        print(f'sounds for {made} animations')
    elif args.out:
        out = os.path.join(args.out, 'world' if args.models else 'spells')
        os.makedirs(out, exist_ok=True)
        jobs = [(f, os.path.join(out, os.path.basename(f) + '.rfx'),
                 args.models, args.melee)
                for f in sorted(glob.glob(os.path.join(args.recordings, '*')))
                if os.path.basename(f).isdigit() and
                all(os.path.exists(os.path.join(f, name))
                    for name in ('rec.bin', 'meta.json'))]
        made = convert_all(jobs, args.keep)
        print(f'{made} recordings in {out}')
    if args.show is not None:
        folder = os.path.join(args.recordings, str(args.show))
        with open(os.path.join(folder, 'meta.json'),
              encoding='utf8') as f:
            meta = json.load(f)
        frames = read_recording(os.path.join(folder, 'rec.bin'))
        print(f'{len(frames)} frames, meta {meta}')
        fx = frames
        for n, draws in fx[::max(1, len(fx) // 20)]:
            tris = sum(len(d['corners']) // 3 for d in draws)
            texs = sorted({d['tex'] for d in draws})
            blends = sorted({(d['src'], d['dst']) for d in draws})
            print(f'  frame {n}: {len(draws)} draws, {tris} triangles, '
                  f'textures {[hex(t) for t in texs][:6]}, blends {blends}')


if __name__ == '__main__':
    main()
