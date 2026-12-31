"""A character's sprites in 8 facings, for the NDS client.

  py -3.12 tools/sprite_nds.py <game folder> --race 1 \
      --look 0x8,0x101d,0x201d,0x301d,0x401d,0x501d,0x6161,0x7021,0 \
      [--motion idl|wlk|run|btl|at0|at1|at2] [--frames 1]
      [--out <folder>]
      [--compare <reference sheet>]

The DS has no stick, so its camera never turns: the map and every sprite
are drawn from one fixed camera with no perspective, turned --turn
degrees clockwise from north. The map looks down 30 degrees, the 2:1
diamond grid of tactics games. Sprites look down only --pitch (20), so
faces show under fringes and hats, as hand-drawn tactics sprites do. The facings are screen directions:
s faces the camera, e faces screen right. s, se, e, ne and n are drawn,
and sw, w and nw are those mirrored.

Everything comes from the game's files, as tools/char3ds.py reads them:
the race's skeleton and motion, each slot's meshes and textures, and the
hide rules. The size on screen is fixed in pixels a yalm (--scale), not
fitted to the canvas, and the feet are at the same pixel in every
sprite. A piece of gear therefore lands on the same pixels whatever it
is worn with, so the client can layer gear sprites over a body.

The look follows small hand-drawn tactics sprites:
  - Proportions: bones are scaled by a race's entry in
    tools/nds_proportions.json. "head" scales the bone most of the face's
    vertices hang on, and everything under it. "legs" scales each leg
    from the hip. The feet are then put back on the ground. "width"
    widens the character across the screen. "eyes" paints a short dark
    line and its white for each eye the camera sees (tools/eyes_nds.py
    finds where), in the eye's own colour from the face's texture.
  - Size: "size" draws a race larger or smaller than --scale (size_for):
    small races grow and big ones shrink, as tactics games draw nearly
    everyone about a tile tall.
  - Stance: the idle stands as tactics sprites do, from "stance": one
    leg forward and one back, legs apart, arms in, elbows bent (degrees).
  - Light: from the camera's upper left, cut into three steps, using the
    meshes' own normals. As in the game, light goes up to twice a
    texture's own brightness.
  - Outline: one pixel around the sprite, in a dark shade of the colour
    beside it. Inside it, a darker pixel where a nearer part meets a
    farther one: another slot or texture, or a jump in depth.
  - Colours: made more vivid (--saturation), then cut to --colors (15,
    a DS palette with its transparent entry),
    shared by every facing and frame of the sprite.
Each sprite is drawn --supersample times larger and shrunk with a box
filter.

Out, in the --out folder:
  <name>_<facing>_<frame>.png  each sprite, transparent
  <name>_sheet.png             the frames across, the facings down
  <name>.json                  what made them: race, Look, camera, sizes
  <name>_compare.png           with --compare: the sheet beside the
                               reference, both enlarged alike

Sprites are made from your own game files. Keep them on your own device.
"""
import argparse
import colorsys
import functools
import json
import math
import os
import sys

import numpy as np
from PIL import Image

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import chars3ds  # noqa: E402  pylint: disable=wrong-import-position
import char3ds  # noqa: E402  pylint: disable=wrong-import-position
import gear3ds  # noqa: E402  pylint: disable=wrong-import-position
import gpu_raster  # noqa: E402  pylint: disable=wrong-import-position
import xidat  # noqa: E402  pylint: disable=wrong-import-position
import xifiles  # noqa: E402  pylint: disable=wrong-import-position
import zone3ds  # noqa: E402  pylint: disable=wrong-import-position

# the facings, the drawn ones first
DIRECTIONS = ('s', 'se', 'e', 'ne', 'n', 'nw', 'w', 'sw')
DRAWN = DIRECTIONS[:5]
# a mirrored facing and the drawn one it is the mirror of
MIRRORS = {'nw': 'ne', 'w': 'e', 'sw': 'se'}
# each facing's direction on screen: (right, up)
SCREEN = {'s': (0, -1), 'se': (1, -1), 'e': (1, 0), 'ne': (1, 1),
          'n': (0, 1)}
# a motion's layers: (its digit, which race file after the first),
# armed and unarmed for layer 2 (tools/gear3ds.py LAYERS)
LAYERS = ((0, 0), (1, 1))
ARMED, UNARMED = 3, 4
# the battle motions, which come from the main hand's battle files
# (tools/gear3ds.py battle_file): the stance, three attacks, drawing and
# sheathing the weapon (in and ot, the first of their kind in the file)
# and the battle run, which a sprite calls brn
BATTLE = ('btl', 'at0', 'at1', 'at2', 'in', 'ot', 'brn')
# the motions every character has; the rest are the race's own
# (tools/gear3ds.py own_motions)
MOVING = ('idl', 'wlk', 'run')
PROPORTIONS = os.path.join(os.path.dirname(os.path.abspath(__file__)),
                           'nds_proportions.json')
# the light's steps, times the texture (2 is the game's brightest)
STEPS = ((0.45, 2.0), (0.0, 1.6), (-2.0, 1.2))
OUTLINE_SHADE = 0.45
INNER_SHADE = 0.75
# a texel shows when its alpha is above this, as the 3DS client's
# characters test it: the game's textures count 128 as opaque, and fur
# dithers its alpha about it
ALPHA_CUT = 0x45
# drawn sizes: a character's height in yalms, against a Hume male's, is
# raised to SIZE_CURVE (1 keeps the game's heights, 0 makes everyone as
# tall as a Hume). Between a Hume's height and SIZE_TALL (the tall races:
# Elvaan, Galka) it is raised to SIZE_CURVE_TALL, so they stay clearly
# taller than a Hume and apart from each other.
SIZE_HUME = 1.78
SIZE_TALL = 2.5
SIZE_CURVE = 0.4
SIZE_CURVE_TALL = 0.7
# the added eyes' colour, and how far behind the face in front of them
# (yalms) an eye still shows
EYE = (24, 18, 30)
EYE_WHITE = (236, 232, 224)
EYE_SHADOW = (150, 144, 150)
# the painted shapes: each pixel (x, y, colour's name) from the spot's
# own pixel, x away from the middle of the head.
#   open: an upright dark line with the white on its inner side, its top
#     in the lid's shadow, as hand-drawn tactics sprites have
#   closed: a short line in the face's own colour darkened (LID_SHADE),
#     for a face whose eyes are shut (a Moogle)
#   round: a 2x2 eye with a white glint, for eyes large for the face
#   bead: a dark upright dot, no white, for eyes that show none
#     (Tarutaru)
#   dot, dot2: a mark (a nose) of one or two pixels
STYLES = {
    'open': ((0, 0, 'top'), (0, 1, 'low'), (-1, 0, 'shadow'),
             (-1, 1, 'white')),
    'closed': ((0, 0, 'lid'), (-1, 0, 'lid')),
    'round': ((0, 0, 'top'), (-1, 0, 'white'), (0, 1, 'low'),
              (-1, 1, 'top')),
    'bead': ((0, 0, 'top'), (0, 1, 'top')),
    'dot': ((0, 0, 'mark'),),
    'dot2': ((0, 0, 'mark'), (1, 0, 'mark')),
}
PAINT = {'top': EYE, 'low': EYE, 'shadow': EYE_SHADOW, 'white': EYE_WHITE,
         'mark': EYE, 'lid': EYE_SHADOW}
# a shut eye's line: the face's own colour times this, softer than black
LID_SHADE = 0.5
# each race's and model's own eye style and marks
FEATURES = os.path.join(os.path.dirname(os.path.abspath(__file__)),
                        'nds_features.json')
# the eye's own colour, from the face's texture, is kept as its hue and
# given these brightnesses: the line's top, its bottom (the iris), and
# the least saturation, so a dark brown eye still reads as brown
IRIS_TOP = 0.16
IRIS_LOW = 0.34
IRIS_SATURATION = 0.5
# a nose is the face's front-most point within NOSE_SIDE of the eyes'
# distance from the face's middle and NOSE_DOWN of it under the eyes; its
# colour is read in a disc of NOSE_DISC of that distance, from the
# MARK_VIVID of its pixels least like the skin
NOSE_SIDE = 0.25
NOSE_DOWN = 1.2
NOSE_DISC = 0.12
MARK_VIVID = 0.4
# a protected part takes a sprite pixel it covers this share of; ears
# are the head's triangles reaching EAR_REACH of its farthest corner
PROTECT_COVER = 0.25
EAR_REACH = 0.8
# a weapon takes a sprite pixel it covers this share of and is nearest
# in, so a staff or a dagger stays a solid line; where it lies over
# something farther, the pixels beside it are its colour darkened
WEAPON_COVER = 0.1
WEAPON_SLOTS = tuple(xifiles.SLOTS.index(s) for s in ('main', 'sub', 'ranged'))
# the close-up the colour is read from: its size in pixels and in the
# eyes' distance, the disc read around each eye's middle as a share of
# that distance. The colour is read from the disc's pixels darker than
# IRIS_DARK times the face's middle brightness, leaving out black ones
# (lashes, pupils) under IRIS_FLOOR brightness or saturation. Where
# IRIS_OFF of them or more are IRIS_HUE or further from the skin's hue,
# the eye is their colour; else it is brown, the skin's own hue.
IRIS_VIEW, IRIS_SPAN = 160, 2.0
IRIS_DISC = 0.18
IRIS_DARK = 0.7
IRIS_FLOOR = 0.15
IRIS_OFF = 0.03
IRIS_HUE = 40 / 360
# the face's hair classes: eyes show through a fringe, as drawn sprites
# keep them
HAIR = (1, 2)
# the stance's joints are found on a race's bare body (STANCE_LOOK); the
# soles are the lowest STANCE_SOLE of the body's height, and an arm
# reaches STANCE_ARM yalms or more to its side of the head
STANCE_LOOK = (3, 0x1000, 0x2000, 0x3000, 0x4000, 0x5000, 0, 0, 0)
STANCE_SOLE = 0.06
STANCE_ARM = 0.02
# the fewest pixels between two eyes' dark lines, so a pixel of the face
# stays between their whites and they read as two eyes
EYE_GAP = 4
EYE_DEPTH = 0.08


def texture_rgba(entry):
    """A texture as an RGBA array, rows top first."""
    fmt, w, h, data = entry
    if not data:
        return np.full((8, 8, 4), 200, np.uint8)
    return zone3ds.dxt_array(fmt, w, h, data)


def slot_tris(slots):
    """Each visible triangle of the slots' meshes: its slot, its
    texture's index, its material class, and three corners (a, b,
    normal a, normal b, uv, bone a, bone b). The textures' names come
    with them.

    As tools/char3ds.py's tris_of, but the normals, slots and classes are
    kept.
    """
    hidden = set()
    for _, meshes in slots:
        for m in meshes:
            hidden |= set(char3ds.HIDES.get(m['hide'], ()))
    names, tris = [], []
    for slot, meshes in slots:
        for m in meshes:
            draws = xidat.os2_draws(m['cmd'], m['nr'] + m['nw'], False,
                                    classes=True) or []
            for tex, triangles, cls in draws:
                if cls in hidden:
                    continue
                if tex not in names:
                    names.append(tex)
                for mirror in range(1 + m['mirror']):
                    for t in triangles:
                        tris.append((slot, names.index(tex), cls, tuple(
                            corner(m['verts'][k], (u, v), mirror)
                            for k, u, v in t)))
    return names, tris


def corner(vert, uv, mirror):
    a, b, na, nb, (ba, ma, xa), (bb, mb, xb) = vert
    if mirror:
        a, b = chars3ds.flip(a, xa), chars3ds.flip(b, xb)
        na, nb = chars3ds.flip(na, xa), chars3ds.flip(nb, xb)
        ba, bb = ma, mb
    return (tuple(a), tuple(b), tuple(na), tuple(nb), uv, ba, bb)


def pose(bones, motion, frame, root, scales):
    """xidat.pose for one motion, each bone's scale also times its entry
    in scales.
    """
    out = []
    for k, (parent, _, rest_q, rest_t) in enumerate(bones):
        q, t, s = rest_q, rest_t, (1.0, 1.0, 1.0)
        ch = motion['bones'].get(k)
        if ch:
            f = min(frame, motion['frames'] - 1)
            q = xidat.quat_mul(tuple(c[f] for c in ch[0]), rest_q)
            t = tuple(rest_t[i] + ch[1][i][f] for i in range(3))
            s = tuple(c[f] for c in ch[2])
        k_s = scales.get(k, 1.0)
        r = xidat.quat_rows(q)
        local = [r[0] * s[0] * k_s, r[1] * s[0] * k_s, r[2] * s[0] * k_s,
                 0.0, r[3] * s[1] * k_s, r[4] * s[1] * k_s,
                 r[5] * s[1] * k_s, 0.0, r[6] * s[2] * k_s,
                 r[7] * s[2] * k_s, r[8] * s[2] * k_s, 0.0,
                 t[0], t[1], t[2], 1.0]
        out.append(xidat.mat_mul(local, out[parent] if k else root))
    return out


def ancestors(skel, bone):
    out = [bone]
    while bone:
        bone = skel[bone][0]
        out.append(bone)
    return out


def _rows(m):
    return np.array(m, np.float64).reshape(4, 4)


def subtree(skel, bone):
    """bone and every bone under it."""
    out = {bone}
    for k in range(bone + 1, len(skel)):
        if skel[k][0] in out:
            out.add(k)
    return sorted(out)


def turn_about(place, axis, degrees):
    """A row-major matrix turning by degrees about axis through place."""
    x, y, z = axis / np.linalg.norm(axis)
    a = math.radians(degrees)
    c, s, t = math.cos(a), math.sin(a), 1 - math.cos(a)
    r = np.array([[t * x * x + c, t * x * y - s * z, t * x * z + s * y],
                  [t * x * y + s * z, t * y * y + c, t * y * z - s * x],
                  [t * x * z - s * y, t * y * z + s * x, t * z * z + c]])
    out = np.eye(4)
    out[:3, :3] = r.T
    out[3, :3] = place - place @ r.T
    return out


def find_joints(ch, mats):
    """The joints the stance turns, from ch's shape posed by mats at yaw
    0: its two hips (where the feet's bone chains part), each arm's
    shoulder and elbow with its side (1 or -1), the body's forward and
    side directions. None for a body without two legs and two arms.
    """
    skel = ch.skel
    nb = len(mats)
    ba, bb = np.minimum(ch.ba, nb - 1), np.minimum(ch.bb, nb - 1)
    pos = mats[:, 3, :3]
    tris = (np.einsum('ni,nij->nj', ch.a, mats[ba]) +
            np.einsum('ni,nij->nj', ch.b, mats[bb]))[:, :3]
    top, low = tris[:, 1].min(), tris[:, 1].max()
    sole = tris[:, 1] > low - STANCE_SOLE * (low - top)
    chains = [ancestors(skel, b)[::-1] for b in set(ba[sole].tolist())]
    chains = [c for c in chains
              if not any(len(o) > len(c) and o[:len(c)] == c
                         for o in chains)]
    if len(chains) < 2:
        return None
    common = 0
    while all(len(c) > common + 1 and c[common] == chains[0][common]
              for c in chains):
        common += 1
    hips = sorted({c[common] for c in chains})
    if len(hips) != 2:
        return None
    # the toes reach past the ankles: the body faces that way
    forward = (tris[sole] - pos[ba[sole]]).mean(axis=0)
    forward[1] = 0
    if not np.linalg.norm(forward):
        return None
    forward /= np.linalg.norm(forward)
    side = np.cross(forward, (0.0, -1.0, 0.0))
    head = ch.head if ch.head is not None else int(ba[tris[:, 1].argmin()])
    path = ancestors(skel, head)
    legs = {b for h in hips for b in subtree(skel, h)}
    used = set(ba.tolist())
    arms = []
    # the arms: the first bone on the head's path with a long chain to
    # each side that reaches down past it
    for at in path[1:]:
        found = {}
        for k in range(1, len(skel)):
            if skel[k][0] != at or k in path or k in legs:
                continue
            under = [b for b in subtree(skel, k) if b in used]
            if len(subtree(skel, k)) < 3 or not under:
                continue
            end = max(under, key=lambda b: pos[b][1])
            lean = (pos[end] - pos[path[-1]]) @ side
            way = 1 if lean > 0 else -1
            if abs(lean) > STANCE_ARM and abs(lean) > found.get(
                    way, (0, 0, 0))[2]:
                found[way] = (k, end, abs(lean))
        if len(found) == 2:
            arms = [(k, end, way) for way, (k, end, _) in found.items()]
            break
    elbows = []
    for k, end, way in arms:
        chain = ancestors(skel, end)
        chain = chain[:chain.index(k) + 1][::-1]
        if len(chain) < 3:
            continue
        line = pos[end] - pos[chain[0]]

        def bend(b, line=line, start=pos[chain[0]]):
            v = pos[b] - start
            return np.linalg.norm(v - (v @ line) / (line @ line) * line)
        elbow = max(chain[1:-1], key=bend)
        # the shoulder: the joint above the elbow, past bones of no length
        at = elbow
        while at != k and np.linalg.norm(pos[skel[at][0]] -
                                         pos[elbow]) < 1e-3:
            at = skel[at][0]
        elbows.append((skel[at][0] if at != k else k, elbow, way))
    return hips, elbows, forward, side


def stand(skel, mats, joints, stance):
    """mats with the tactics stance: one leg forward and the other back,
    both a little apart, the arms nearer the body and the elbows bent.
    """
    hips, arms, forward, side = joints
    mats = mats.copy()

    def turn(bone, axis, degrees):
        t = turn_about(mats[bone, 3, :3].copy(), axis, degrees)
        for b in subtree(skel, bone):
            mats[b] = mats[b] @ t
    for n, hip in enumerate(hips):
        out = np.sign((mats[hip, 3, :3] - mats[0, 3, :3]) @ side) or 1
        turn(hip, side, stance['stride'] if n == 0 else -stance['back'])
        turn(hip, forward, -stance['apart'] * out)
    for shoulder, elbow, way in arms:
        turn(shoulder, forward, stance['arms_in'] * way)
        turn(elbow, side, stance['elbow'])
    return mats


_JOINTS = {}


def race_joints(game, image, race):
    """The stance's joints of a race, found once on its bare body so
    that every piece of gear a race wears turns alike.
    """
    if race not in _JOINTS:
        bare = Character(game, image, race, list(STANCE_LOOK), 'idl', {})
        _JOINTS[race] = find_joints(bare, bare.bones(0, 0.0, {}))
    return _JOINTS[race]


def head_bone(slots):
    """The bone most of the face's vertices hang on; None without one."""
    face = [v[k][0] for m in dict(slots).get('face', ()) for v in m['verts']
            for k in (4, 5)]
    return max(set(face), key=face.count) if face else None


def proportion_bones(skel, slots, profile):
    """Bone scales from a profile: the head bone and each hip."""
    by_slot = dict(slots)
    scales = {}
    head = head_bone(slots)
    if head is not None and profile.get('head', 1.0) != 1.0:
        scales[head] = profile['head']
    # a mirrored mesh keeps one leg; the other is on the mirror bones
    feet = {v[k][j] for m in by_slot.get('feet', ()) for v in m['verts']
            for k in (4, 5) for j in ((0, 1) if m['mirror'] else (0,))}
    if feet and profile.get('legs', 1.0) != 1.0:
        # only the lowest bones, so a short chain does not end the search
        # at the pelvis
        chains = [ancestors(skel, b)[::-1] for b in feet]
        chains = [c for c in chains
                  if not any(len(o) > len(c) and o[:len(c)] == c
                             for o in chains)]
        common = 0
        while all(len(c) > common + 1 and c[common] == chains[0][common]
                  for c in chains):
            common += 1
        for c in chains:
            scales[c[common]] = profile['legs']
    return scales


def motion_in(data, name):
    for at, n, typ, _ in xidat.chunks(data):
        if typ == 0x2b and n == name:
            return xidat.read_mo2(data, at)
    return None


def battle_layers(client, race, data_of, race_files, gear, motion,
                  kind=None):
    """A battle motion's three layers: 0 and 1 from the battle file of
    the main hand's kind (or of kind), 2 from the one 256 after, each
    from the race's own files where the battle file lacks it.
    """
    hand = gear[xifiles.SLOTS.index('main')]
    if kind is None:
        kind = (gear3ds.battle_kind(data_of(hand)) if hand else
                gear3ds.UNARMED)
    ranged = client.gear[race - 1][xifiles.SLOTS.index('ranged')][0]
    first = ranged[0] + ranged[1]
    a, b = data_of(first + kind), data_of(first + 256 + kind)
    own = [data_of(race_files[k]) for k in (0, 1, ARMED)]
    if motion == 'brn':
        motion = 'run'
    elif motion in ('in', 'ot'):
        names = sorted({n[:3] for d in (a, b)
                        for _, n, typ, _ in xidat.chunks(d)
                        if typ == 0x2b and n.startswith(motion)})
        if not names:
            raise SystemExit(f'no motion {motion} for this weapon')
        motion = motion + '0' if motion + '0' in names else names[0]
    layers = []
    for layer, data in enumerate((a, a, b)):
        found = (motion_in(data, f'{motion}{layer}') or
                 motion_in(own[layer], f'{motion}{layer}'))
        if not found:
            raise SystemExit(f'no motion {motion}{layer} for this weapon')
        layers.append(found)
    return layers


@functools.lru_cache(maxsize=2)
def own_motions(game, image, race):
    """The race's own motions (tools/gear3ds.py own_motions), read once
    a process."""
    return gear3ds.own_motions(xifiles.files_of(game),
                               xifiles.client_of(image), race)


def held(layers):
    """The layers that are there, each held at its last frame to the
    longest one's length, so they merge."""
    layers = [m for m in layers if m]
    frames = max(m['frames'] for m in layers)
    out = []
    for m in layers:
        pad = frames - m['frames']
        out.append({'frames': frames, 'speed': m['speed'],
                     'bones': {b: tuple([c + [c[-1]] * pad for c in chs]
                                        for chs in v)
                               for b, v in m['bones'].items()}})
    return out


def own_layers(game, image, race, motion, armed):
    """A motion of the race's own files as legs, body and arms layers,
    the arms armed or not; None if the race lacks it."""
    layers = own_motions(game, image, race).get(motion)
    if not layers or not any(layers):
        return None
    if len(layers) == 4:
        layers = layers[:2] + [layers[2] if armed else layers[3]]
    return held(layers)


def has_motion(game, image, race, motion):
    """Whether a race can play a motion."""
    return (motion in MOVING or motion in BATTLE or
            own_layers(game, image, race, motion, False) is not None)


def skeleton(data):
    """The skeleton in a race's first file."""
    return next(xidat.read_sk2(data, at)
                for at, _, typ, _ in xidat.chunks(data) if typ == 0x29)


def unrest_of(skel, motion):
    """The inverse of a motion's root matrix at its first frame."""
    rest = xidat.pose(skel, [motion], 0, char3ds.IDENT, 'motion*rest')
    return xidat.mat_inverse_rigid(rest[0])


class Body:
    """What a Character of a race and Look is made of, whatever its
    motion: its bones, meshes, textures and triangle corners.
    Characters share it, so nothing may change it.
    """

    def __init__(self, game, image, race, look):
        files = xifiles.files_of(game)
        race_files, gear = xifiles.character(xifiles.client_of(image),
                                             race, look)
        base = char3ds.read(files.path(race_files[0]))
        self.skel = skeleton(base)
        self.slots, datas, self.weapon_bones = [], [], set()
        for slot, number in zip(xifiles.SLOTS, gear):
            if number is None:
                continue
            data = char3ds.read(files.path(number))
            datas.append(data)
            meshes = [xidat.read_os2(data, at)
                      for at, _, typ, _ in xidat.chunks(data) if typ == 0x2a]
            if slot in ('main', 'sub', 'ranged'):
                self.weapon_bones |= {v[k][0] for m in meshes
                                      for v in m['verts'] for k in (4, 5)}
            self.slots.append((slot, meshes))
        for b in sorted(self.weapon_bones, reverse=True):
            self.weapon_bones.update(ancestors(self.skel, b))
        self.head = head_bone(self.slots)
        names, tris = slot_tris(self.slots)
        textures = char3ds.find_textures(datas)
        self.textures = [texture_rgba(textures.get(n, (0, 8, 8, b'')))
                         for n in names]
        self.slot = np.array([xifiles.SLOTS.index(t[0]) for t in tris],
                             np.int32)
        self.tex = np.array([t[1] for t in tris], np.int32)
        self.cls = np.array([t[2] for t in tris], np.int32)
        corners = [c for t in tris for c in t[3]]
        self.a, self.b, self.na, self.nb, self.uv = (
            np.array([c[i] for c in corners], np.float64) for i in range(5))
        self.ba = np.array([c[5] for c in corners], np.int32)
        self.bb = np.array([c[6] for c in corners], np.int32)


@functools.lru_cache(maxsize=4)
def body_of(game, image, race, look):
    """The Body of a race and Look (a tuple). The last few are kept, as
    a part is drawn in one motion after another."""
    return Body(game, image, race, look)


class Moves:
    """A motion of a race's own files that every Look without a weapon
    plays alike, and the poses made of it so far, which Characters
    share.
    """

    def __init__(self, skel, layers):
        self.skel = skel
        self.motion = char3ds.merged_motion(layers)
        self.unrest = unrest_of(skel, self.motion)
        self.poses = {}

    def bones(self, frame, yaw, scales):
        """Every bone's world matrix, as Character.bones()."""
        key = frame, yaw, tuple(sorted(scales.items()))
        if key not in self.poses:
            root = xidat.mat_mul(self.unrest, char3ds.standing(
                (0, 0, 0), yaw, 1.0))
            mats = np.array(pose(self.skel, self.motion, frame, root,
                                 scales), np.float64).reshape((-1, 4, 4))
            mats.setflags(write=False)
            self.poses[key] = mats
        return self.poses[key]


@functools.lru_cache(maxsize=256)
def moves_of(game, image, race, motion, armed):
    """The Moves of a race's motion, made once a process; None if the
    race lacks it."""
    layers = own_layers(game, image, race, motion, armed)
    if layers is None:
        return None
    number = xifiles.client_of(image).race_files[race]
    base = char3ds.read(xifiles.files_of(game).path(number))
    return Moves(skeleton(base), layers)


class Character:
    """A race and Look, posed by one motion."""

    def __init__(self, game, image, race, look, motion, profile=None,
                 kind=None, armed=None):
        body = body_of(game, image, race, tuple(look))
        self.skel, slots = body.skel, body.slots
        client = xifiles.client_of(image)
        race_files, gear = xifiles.character(client, race, look)

        def data_of(number):
            return char3ds.read(xifiles.files_of(game).path(number))

        # armed=True poses an off-hand alone as it hangs beside a main hand
        if armed is None:
            armed = look[xifiles.SLOTS.index('main')] & 0xfff
        # set when the motion's poses are shared with other Looks
        self.moves = None
        if motion in BATTLE:
            layers = battle_layers(client, race, data_of, race_files, gear,
                                   motion, kind)
        elif race in xifiles.CHILDREN:
            # a child's one file has only the first layer of a motion
            if motion not in MOVING:
                raise SystemExit(f'no motion {motion} for race {race}')
            base = data_of(race_files[0])
            layers = [char3ds.motion_named(base, f'{motion}0', base)]
        elif motion not in MOVING:
            layers = own_layers(game, image, race, motion, armed) if \
                body.weapon_bones else None
            if not body.weapon_bones:
                self.moves = moves_of(game, image, race, motion, bool(armed))
            if layers is None and self.moves is None:
                raise SystemExit(f'no motion {motion} for race {race}')
        else:
            base = data_of(race_files[0])
            layers = [char3ds.motion_named(data_of(race_files[k]),
                                           f'{motion}{digit}', base)
                      for digit, k in LAYERS]
            layers.append(char3ds.motion_named(
                data_of(race_files[ARMED if armed else UNARMED]),
                f'{motion}2', base))
        self.motion = self.moves.motion if self.moves else \
            char3ds.merged_motion(layers, body.weapon_bones)
        self.unrest = self.moves.unrest if self.moves else \
            unrest_of(self.skel, self.motion)
        self.scales = proportion_bones(self.skel, slots, profile or {})
        self.head = body.head
        self.width = (profile or {}).get('width', 1.0)
        self.size = (profile or {}).get('size', 1.0)
        self.stance = (profile or {}).get('stance')
        self.still = self.motion if motion == 'idl' else None
        self.take_features(features_of('races', race))
        # a face's colours are read once for every motion drawn of it
        self.face_key = (race, look[0])
        self.joints = None
        if self.stance:
            self.joints = race_joints(game, image, race)

        self.hides = {slot: [m['hide'] for m in meshes]
                      for slot, meshes in slots}
        for name in ('textures', 'slot', 'tex', 'cls', 'a', 'b', 'na', 'nb',
                     'uv', 'ba', 'bb'):
            setattr(self, name, getattr(body, name))
        eyes = (profile or {}).get('eyes')
        self.eyes = None
        if eyes and self.head is not None:
            self.eyes = np.array(eyes['at'], np.float64)
        # how far the proportions lift the feet: the lowest point (the
        # game's y grows downward) at the first frame, with and without.
        # A weapon hung below the feet does not count, or it would lift
        # the body off the ground.
        self.lift = 0.0
        if self.scales:
            body = ~np.isin(self.slot, WEAPON_SLOTS)
            if not body.any():
                body[:] = True
            plain = self.corners(0, 0.0, {})[0][body][..., 1].max()
            self.lift = plain - self.corners(0, 0.0)[0][body][..., 1].max()

    @property
    def frames(self):
        return self.motion['frames']

    def take_features(self, features):
        """An entry of tools/nds_features.json: the eyes' style and the
        marks to paint, found when first drawn (find_marks).
        """
        self.eye_style = features.get('eye_style', 'open')
        self.eye_band = features.get('eye_band')
        self.mark_specs = features.get('marks', [])
        self.marks = None
        self.protect_specs = features.get('protect', [])
        self.protected = None

    def eye_points(self, frame, yaw):
        """The eyes' places in the game's space (n, 3), posed like
        corners.
        """
        return self.head_points(frame, yaw, self.eyes)

    def head_points(self, frame, yaw, at):
        """Places in the head bone's space (n, 3) moved to the game's
        space, posed like corners.
        """
        mats = self.bones(frame, yaw)
        at = np.c_[at, np.ones(len(at))]
        p = (at @ mats[self.head])[:, :3]
        if self.scales:
            p[:, 1] += self.lift
        return p

    def bones(self, frame, yaw, scales=None):
        """Every bone's world matrix (n, 4, 4), D3D row-major. A still
        motion stands in the tactics stance, when ch has one.
        """
        scales = self.scales if scales is None else scales
        standing = getattr(self, 'joints', None) is not None and (
            self.motion is getattr(self, 'still', None))
        moves = getattr(self, 'moves', None)
        if moves and self.motion is moves.motion:
            return moves.bones(frame, yaw, scales)
        root = xidat.mat_mul(self.unrest, char3ds.standing(
            (0, 0, 0), 0.0 if standing else yaw, 1.0))
        mats = np.array(pose(self.skel, self.motion, frame, root, scales),
                        np.float64).reshape((-1, 4, 4))
        if not standing:
            return mats
        mats = stand(self.skel, mats, self.joints, self.stance)
        # the stance is set facing yaw 0, then the whole body turned
        turn = (np.linalg.inv(_rows(char3ds.standing((0, 0, 0), 0.0, 1.0)))
                @ _rows(char3ds.standing((0, 0, 0), yaw, 1.0)))
        return mats @ turn

    def corners(self, frame, yaw, scales=None):
        """Every triangle corner's place in the game's space and its
        normal, each (n, 3, 3), bone 0 at the origin turned to yaw.
        """
        scales = self.scales if scales is None else scales
        mats = self.bones(frame, yaw, scales)
        nb = len(mats)
        ba, bb = np.minimum(self.ba, nb - 1), np.minimum(self.bb, nb - 1)
        p = (np.einsum('ni,nij->nj', self.a, mats[ba]) +
             np.einsum('ni,nij->nj', self.b, mats[bb]))
        n = (np.einsum('ni,nij->nj', self.na, mats[ba][:, :3, :3]) +
             np.einsum('ni,nij->nj', self.nb, mats[bb][:, :3, :3]))
        n /= np.maximum(np.linalg.norm(n, axis=1), 1e-9)[:, None]
        p = p[:, :3]
        if scales:
            p[:, 1] += self.lift
        return p.reshape(-1, 3, 3), n.reshape(-1, 3, 3)


def camera_basis(pitch, turn=0.0):
    """The camera's right, up and forward in the game's space: looking
    down at pitch, turned clockwise from north by turn (degrees). The
    game's y grows downward; north is +z and east +x.
    """
    p, t = math.radians(pitch), math.radians(turn)
    ahead = np.array([math.sin(t), 0.0, math.cos(t)])
    forward = ahead * math.cos(p) + np.array([0.0, math.sin(p), 0.0])
    right = np.array([math.cos(t), 0.0, -math.sin(t)])
    up = np.cross(forward, right)
    if up[1] > 0:
        up = -up
    return right, up, forward


def facing_yaw(facing, basis):
    """The yaw that faces a screen direction. Yaw 0 faces east (+x) and
    pi/2 faces south (-z).
    """
    right, _, forward = basis
    ahead = np.array([forward[0], 0.0, forward[2]])
    ahead /= np.linalg.norm(ahead)
    sx, sy = SCREEN[facing]
    v = right * sx + ahead * sy
    return math.atan2(-v[2], v[0])


def rasterize(ch, posed, size, origin, px, basis, light_gain=1.0):
    """Draw the triangles into an RGBA image of size (w, h), the place
    (0, 0, 0) at pixel origin, px pixels a yalm. Also returns each
    pixel's depth and the triangle drawn there (-1 for none), so a layer
    of some triangles is the pixels where they are in front.
    """
    tris, normals = posed
    w, h = size
    right, up, forward = basis
    sx = origin[0] + tris @ right * px
    sy = origin[1] - tris @ up * px
    depth = tris @ forward
    color = np.zeros((h, w, 4), np.uint8)
    zbuf = np.full((h, w), np.inf)
    ids = np.full((h, w), -1, np.int32)
    light = -forward * 0.5 + up * 0.7 - right * 0.5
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
        inside &= texel[..., 3] > ALPHA_CUT
        if not inside.any():
            continue
        sub[inside] = zz[inside]
        ids[y0:y1, x0:x1][inside] = t
        out = color[y0:y1, x0:x1]
        n = (w0[..., None] * normals[t, 0] + w1[..., None] * normals[t, 1] +
             w2[..., None] * normals[t, 2])
        facing = n @ forward
        n = np.where(facing[..., None] > 0, -n, n)
        lit = (n @ light) / np.maximum(np.linalg.norm(n, axis=-1), 1e-9)
        shade = np.select([lit > s[0] for s in STEPS],
                          [s[1] for s in STEPS], STEPS[-1][1]) * light_gain
        rgb = np.clip(texel[..., :3] * shade[..., None], 0, 255)
        out[inside, :3] = rgb[inside]
        out[inside, 3] = 255
    return color, zbuf, ids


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


def outline(img, shade=OUTLINE_SHADE):
    """A one-pixel outline on the transparent pixels next to the sprite,
    each the mean of the sprite pixels beside it, darkened.
    """
    solid = img[..., 3] == 255
    rgb = img[..., :3].astype(np.float64) * solid[..., None]
    total = np.zeros_like(rgb)
    count = np.zeros(solid.shape)
    for dy, dx in ((1, 0), (-1, 0), (0, 1), (0, -1)):
        total += np.roll(rgb, (dy, dx), axis=(0, 1))
        count += np.roll(solid, (dy, dx), axis=(0, 1))
    edge = (count > 0) & ~solid
    out = img.copy()
    out[edge, :3] = (total[edge] / count[edge, None] * shade).astype(np.uint8)
    out[edge, 3] = 255
    return out


def height_of(ch):
    """How tall ch stands in the idle's first frame, in yalms, without
    proportions.
    """
    p = ch.corners(0, 0.0, {})[0][..., 1]
    return float(p.max() - p.min())


def size_for(tall):
    """The size a character tall yalms is drawn at, against a Hume's:
    small ones grow and big ones shrink, as tactics games draw nearly
    everyone about a tile tall, but the order of heights is kept.
    """
    tall = max(tall, 0.05)
    if tall <= SIZE_HUME:
        drawn = (tall / SIZE_HUME) ** SIZE_CURVE
    else:
        drawn = ((min(tall, SIZE_TALL) / SIZE_HUME) ** SIZE_CURVE_TALL *
                 (max(tall, SIZE_TALL) / SIZE_TALL) ** SIZE_CURVE)
    return drawn * SIZE_HUME / tall


def px_of(ch, args):
    """Pixels a yalm for ch: the canvas's, times its size."""
    return args.scale * getattr(ch, 'size', 1.0)


def render_full(ch, args, frames):
    """Each drawn facing's frames at full size, in DRAWN order: the
    image, depths and triangles of rasterize.
    """
    k = args.supersample
    w, h = args.size
    origin = (w * k / 2, (h - args.feet) * k)
    basis = camera_basis(args.pitch, args.turn)
    out = []
    for facing in DRAWN:
        for f in frames:
            tris, normals = ch.corners(f, facing_yaw(facing, basis))
            # widened across the screen, about the feet
            across = (tris @ basis[0])[..., None] * basis[0]
            tris = tris + across * (ch.width - 1.0)
            if getattr(args, 'cpu', False) or not gpu_raster.available():
                out.append(rasterize(ch, (tris, normals), (w * k, h * k),
                                     origin, px_of(ch, args) * k, basis,
                                     args.light))
            else:
                out.append(gpu_raster.rasterize(
                    ch, (tris, normals), (w * k, h * k), origin,
                    px_of(ch, args) * k, basis, args.light, STEPS))
    return out


def eye_spots(ch, args, frames, full):
    """For each view of render_full, the eyes and marks the face in
    front does not hide (its hair does not count): each one's sprite
    pixel (x, y), the side (1 or -1) away from the middle of the head,
    its colours by name, and its style (STYLES).
    """
    if ch.eyes is None:
        return [[] for _ in full]
    k = args.supersample
    w, h = args.size
    origin = (w * k / 2, (h - args.feet) * k)
    basis = camera_basis(args.pitch, args.turn)
    right, up, forward = basis
    iris = iris_of(ch)
    eye = dict(zip(('top', 'low'), iris)) if iris else {}
    if lid_of(ch) is not None:
        eye['lid'] = lid_of(ch)
    marks = find_marks(ch)
    views = iter(full)
    out = []
    for facing in DRAWN:
        for f in frames:
            _, zbuf, ids = next(views)
            yaw = facing_yaw(facing, basis)
            head = ch.bones(f, yaw)[ch.head][3, :3]
            middle = head @ right * ch.width
            places = [p for p, _, _ in marks]
            points = ch.head_points(f, yaw, np.array(
                list(ch.eyes) + places, np.float64))
            points = (points + (points @ right)[:, None] * right *
                      (ch.width - 1.0))
            seen = []
            for n, p in enumerate(points):
                x = origin[0] + p @ right * px_of(ch, args) * k
                y = origin[1] - p @ up * px_of(ch, args) * k
                if not (0 <= x < w * k and 0 <= y < h * k):
                    continue
                # some hair textures have holes that the depth shows
                # through, so a spot must also be on the head's near side
                depth = p @ forward
                t = ids[int(y), int(x)]
                fringe = (n < len(ch.eyes) and t >= 0 and
                          ch.slot[t] == 0 and ch.cls[t] in HAIR)
                if depth < head @ forward and (
                        fringe or depth <= zbuf[int(y), int(x)] + EYE_DEPTH):
                    seen.append((n, x / k, y / k,
                                 1 if p @ right >= middle else -1))
            eyes = eye_pair([(x, y, side) for n, x, y, side in seen
                             if n < len(ch.eyes)])
            spots = [(x, y, side, eye, ch.eye_style)
                     for x, y, side in eyes]
            for n, x, y, _ in seen:
                if n < len(ch.eyes):
                    continue
                _, style, colour = marks[n - len(ch.eyes)]
                if len(eyes) == 2:
                    # on the middle of the two eyes, as the face is even
                    x = (eyes[0][0] + eyes[1][0]) / 2 + 0.5
                width = max(dx for dx, _, _ in STYLES[style]) + 1
                spots.append((math.floor(x - width / 2 + 0.5), int(y), 1,
                              {'mark': colour}, style))
            out.append(spots)
    return out


def features_of(kind, key):
    """kind ('races' or 'models') key's entry in FEATURES; {} without
    one.
    """
    with open(FEATURES, encoding='utf-8') as f:
        return json.load(f).get(kind, {}).get(str(key), {})


_FACES = {}


def face_known(ch):
    """What was read of ch's face before, by its race and face, so every
    motion of a face is painted alike; a fresh dict for a face of no key
    (a model, drawn once).
    """
    key = getattr(ch, 'face_key', None)
    if key is None:
        return {}
    return _FACES.setdefault(key, {})


def lid_of(ch):
    """A shut eye's colour: the face's middle colour times LID_SHADE,
    read once a face; None without a close-up.
    """
    known = face_known(ch)
    if 'lid' not in known:
        view = close_up(ch)
        known['lid'] = None
        if view is not None:
            img, ids = view[0], view[1]
            skin = np.median(img[ids >= 0][:, :3], axis=0)
            known['lid'] = tuple(int(c * LID_SHADE) for c in skin)
    return known['lid']


def close_up(ch):
    """A close-up of the face from in front, the eyes a fixed distance
    apart in it: the image, its triangle ids, the eyes' places, a
    function from a place to its pixel, and pixels a yalm. Made once a
    character; None without two eyes.
    """
    if hasattr(ch, 'face_view'):
        return ch.face_view
    ch.face_view = None
    basis = camera_basis(0, 0)
    right, up, _ = basis
    yaw = facing_yaw('s', basis)
    eyes = ch.eye_points(0, yaw)
    # an eye whose vertices the model lacks is NaN
    if len(eyes) != 2 or not np.isfinite(eyes).all():
        return None
    centre = eyes.mean(axis=0)
    apart = np.linalg.norm(eyes[0] - eyes[1])
    if apart <= 0:
        return None
    px = IRIS_VIEW / (IRIS_SPAN * apart)
    tris, normals = ch.corners(0, yaw)
    img, _, ids = rasterize(ch, (tris - centre, normals),
                            (IRIS_VIEW, IRIS_VIEW),
                            (IRIS_VIEW / 2, IRIS_VIEW / 2), px, basis)

    def pixel(p):
        return (IRIS_VIEW / 2 + (p - centre) @ right * px,
                IRIS_VIEW / 2 - (p - centre) @ up * px)
    ch.face_view = (img, ids, eyes, pixel, px)
    return ch.face_view


def disc(places, reach):
    """The close-up's pixels within reach of any of the pixel places."""
    ys, xs = np.mgrid[:IRIS_VIEW, :IRIS_VIEW]
    out = np.zeros((IRIS_VIEW, IRIS_VIEW), bool)
    for x, y in places:
        out |= (xs - x) ** 2 + (ys - y) ** 2 <= reach ** 2
    return out


def find_marks(ch):
    """ch's marks (mark_specs): each one's place in the head bone's
    space, style and colour from the face's texture. Made once a
    character; a mark not found is left out.
    """
    if ch.marks is not None:
        return ch.marks
    known = face_known(ch)
    if 'marks' in known:
        ch.marks = known['marks']
        return ch.marks
    ch.marks = known['marks'] = []
    view = close_up(ch) if ch.mark_specs else None
    if view is None:
        return ch.marks
    img, ids, _, pixel, px = view
    for spec in ch.mark_specs:
        at = nose_of(ch) if spec.get('what') == 'nose' else None
        if at is None:
            continue
        place = ch.head_points(0, facing_yaw('s', camera_basis(0, 0)),
                               np.array([at]))[0]
        eyes = ch.eye_points(0, facing_yaw('s', camera_basis(0, 0)))
        reach = NOSE_DISC * np.linalg.norm(eyes[0] - eyes[1]) * px
        rgb = img[disc([pixel(place)], reach) & (ids >= 0)][:, :3]
        if not len(rgb):
            continue
        rgb = rgb.astype(np.float64)
        skin = np.median(img[ids >= 0][:, :3], axis=0)
        away = np.linalg.norm(rgb - skin, axis=1)
        colour = rgb[away >= np.quantile(away, 1 - MARK_VIVID)].mean(axis=0)
        ch.marks.append((at, spec.get('style', 'dot'),
                         tuple(int(c) for c in colour)))
    return ch.marks


def nose_of(ch):
    """The nose's place in the head bone's space: the front-most point
    of the head near the face's middle, under the eyes; None without
    one.
    """
    mats = ch.bones(0, 0.0, {})
    nb = len(mats)
    ba, bb = np.minimum(ch.ba, nb - 1), np.minimum(ch.bb, nb - 1)
    p = (np.einsum('ni,nij->nj', ch.a, mats[ba]) +
         np.einsum('ni,nij->nj', ch.b, mats[bb]))[:, :3]
    head = mats[ch.head]
    eyes = (np.c_[ch.eyes, np.ones(len(ch.eyes))] @ head)[:, :3]
    middle = eyes.mean(axis=0)
    across = eyes[0] - eyes[1]
    apart = np.linalg.norm(across)
    across /= apart
    front = middle - head[3, :3]
    front[1] = 0
    front -= (front @ across) * across
    if not np.linalg.norm(front):
        return None
    front /= np.linalg.norm(front)
    under = set(b for b in range(nb) if ch.head in ancestors(ch.skel, b))
    v = p - middle
    near = (np.isin(ba, list(under)) &
            (np.abs(v @ across) < NOSE_SIDE * apart) &
            (v[:, 1] > 0) & (v[:, 1] < NOSE_DOWN * apart))
    if not near.any():
        return None
    tip = p[near][np.argmax(v[near] @ front)]
    return (np.r_[tip, 1.0] @ np.linalg.inv(head))[:3]


def iris_of(ch):
    """The eye's two colours (its line's top and bottom): the hue of the
    eyes' middles in a close-up of the face from in front, at IRIS_TOP
    and IRIS_LOW brightness. Made once a character; None when the eyes
    are not drawn there.
    """
    if hasattr(ch, 'iris'):
        return ch.iris
    known = face_known(ch)
    if 'iris' in known:
        ch.iris = known['iris']
        return ch.iris
    ch.iris = known['iris'] = None
    view = close_up(ch)
    if view is None:
        return None
    img, ids, eyes, pixel, px = view
    reach = IRIS_DISC * np.linalg.norm(eyes[0] - eyes[1]) * px
    disc_ = disc([pixel(e) for e in eyes], reach)
    drawn = img[ids >= 0][:, :3].astype(np.float64) / 255
    rgb = img[disc_ & (ids >= 0)][:, :3].astype(np.float64) / 255
    if not len(rgb):
        return None
    lum = np.array([0.299, 0.587, 0.114])
    skin = np.median(drawn, axis=0)
    rgb = rgb[rgb @ lum < IRIS_DARK * (skin @ lum)]
    hsv = np.array([colorsys.rgb_to_hsv(*c) for c in rgb]).reshape(-1, 3)
    hsv = hsv[(hsv[:, 1] >= IRIS_FLOOR) & (hsv[:, 2] >= IRIS_FLOOR)]
    if not len(hsv):
        return None
    away = abs(hsv[:, 0] - colorsys.rgb_to_hsv(*skin)[0])
    off = np.minimum(away, 1 - away) >= IRIS_HUE
    if off.sum() >= IRIS_OFF * len(hsv):
        hsv = hsv[off]
    # hue is an angle: its mean is taken on the circle
    turn = hsv[:, 0] * 2 * np.pi
    hue = np.arctan2((np.sin(turn) * hsv[:, 1]).sum(),
                     (np.cos(turn) * hsv[:, 1]).sum()) / (2 * np.pi) % 1
    sat = max(hsv[:, 1].mean(), IRIS_SATURATION)
    ch.iris = known['iris'] = tuple(
        tuple(round(c * 255) for c in colorsys.hsv_to_rgb(hue, sat, v))
        for v in (IRIS_TOP, IRIS_LOW))
    return ch.iris


def eye_pair(spots):
    """Eye places (x, y, side) in fractions of a sprite pixel, made
    whole. Two eyes share a row and sit EYE_GAP or more pixels apart,
    even about their middle, so a face looks the same on both sides.
    """
    if len(spots) != 2:
        return [(int(x), int(y), side) for x, y, side in spots]
    (x0, y0, s0), (x1, y1, s1) = sorted(spots)
    gap = max(EYE_GAP, round(x1 - x0))
    left = math.floor((x0 + x1 - gap) / 2 + 0.5)
    y = int((y0 + y1) / 2)
    return [(left, y, s0), (left + gap, y, s1)]


def paint_eyes(images, spots):
    """Each spot's STYLES shape on each image, where the sprite covers
    it. The game paints its eyes and such on the face texture, too small
    to last in a small sprite.
    """
    for img, points in zip(images, spots):
        h, w = img.shape[:2]
        for x, y, side, colours, style in points:
            for dx, dy, name in STYLES[style]:
                px, py = x + dx * side, y + dy
                if 0 <= px < w and 0 <= py < h and img[py, px, 3] == 255:
                    img[py, px, :3] = colours.get(name, PAINT[name])
    return images


def painted_colours(spots):
    """How many colours the spots paint: the palette keeps them."""
    return len({tuple(colours.get(name, PAINT[name]))
                for points in spots
                for _, _, _, colours, style in points
                for _, _, name in STYLES[style]})


def inner_lines(ch, full, k, shade=INNER_SHADE, jump=0.25):
    """A shrunk sprite with dark lines inside it, as hand-drawn sprites
    have: on a pixel next to one that is nearer, where the two show a
    different slot or texture, or the depth jumps by more than jump
    yalms.
    """
    img, zbuf, ids = full
    small = shrink(img, k)
    h, w = small.shape[:2]
    tri = np.where(ids >= 0, ids, 0)
    key = np.where(ids >= 0, ch.slot[tri] * 4096 + ch.tex[tri], -1)
    blocks = key[:h * k, :w * k].reshape(h, k, w, k)
    # each pixel's key: its middle sample's, and its nearest depth
    mid = blocks[:, k // 2, :, k // 2]
    depth = zbuf[:h * k, :w * k].reshape(h, k, w, k).min(axis=(1, 3))
    solid = small[..., 3] == 255
    line = np.zeros((h, w), bool)
    for dy, dx in ((1, 0), (-1, 0), (0, 1), (0, -1)):
        other = np.roll(mid, (dy, dx), axis=(0, 1))
        other_z = np.roll(depth, (dy, dx), axis=(0, 1))
        other_solid = np.roll(solid, (dy, dx), axis=(0, 1))
        nearer = other_solid & solid & (other_z < depth)
        gap = np.where(nearer, depth - np.where(nearer, other_z, 0), 0)
        line |= nearer & ((other != mid) | (gap > jump))
    line &= solid
    out = small.copy()
    out[line, :3] = (out[line, :3] * shade).astype(np.uint8)
    return out


def render(ch, args, full):
    """render_full's views, shrunk, the protected parts kept."""
    k = args.supersample
    if args.no_inner_lines:
        small = [shrink(img, k) for img, _, _ in full]
    else:
        small = [inner_lines(ch, f, k) for f in full]
    return [keep_weapons(ch, keep_parts(ch, s, f, k), f, k)
            for s, f in zip(small, full)]


def find_protected(ch):
    """Which triangles are protected parts (protect_specs): the "bones"
    listed and all under them, a "bone" alone, and with "ears" the head's
    triangles reaching farthest across or up from its middle. Made once
    a character.
    """
    if ch.protected is not None:
        return ch.protected
    ch.protected = np.zeros(len(ch.slot), bool)
    first = ch.ba.reshape(-1, 3)[:, 0]
    for spec in ch.protect_specs:
        if 'bones' in spec:
            bones = {b for top in spec['bones'] for b in subtree(ch.skel, top)
                     if top < len(ch.skel)}
            ch.protected |= np.isin(first, list(bones))
        elif 'bone' in spec:
            ch.protected |= first == spec['bone']
        elif spec.get('what') == 'ears' and ch.head is not None:
            ch.protected |= ears_of(ch)
    return ch.protected


def ears_of(ch):
    """The head's triangles whose middles reach EAR_REACH or more of the
    farthest any of its corners reaches across or up from the middle of
    the head (the face slot's, for a player): long ears and the like.
    """
    tris = ch.corners(0, 0.0, {})[0]
    under = [b for b in range(len(ch.skel))
             if ch.head in ancestors(ch.skel, b)]
    on = np.isin(ch.ba.reshape(-1, 3), under).all(axis=1)
    face = xifiles.SLOTS.index('face')
    if (ch.slot == face).any():
        on &= ch.slot == face
    if not on.any():
        return on
    corners = tris[on].reshape(-1, 3)
    centre = corners.mean(axis=0)
    # across and up only: depth along the face does not count; the
    # game's y grows downward, the face looks along x at yaw 0
    def reach(p):
        v = p - centre
        return np.hypot(v[..., 2], np.minimum(v[..., 1], 0))
    far = reach(corners).max()
    return on & (reach(tris.mean(axis=1)) >= EAR_REACH * far)


def keep_parts(ch, small, full, k):
    """small with each pixel a protected part covers PROTECT_COVER of
    or more in full taking that part's colour, so thin ears, tails and
    wings last at sprite size.
    """
    mask = find_protected(ch)
    if not mask.any():
        return small
    img, _, ids = full
    h, w = small.shape[:2]
    on = (ids >= 0) & mask[np.maximum(ids, 0)]
    on = on[:h * k, :w * k].reshape(h, k, w, k)
    cover = on.mean(axis=(1, 3))
    rgb = img[:h * k, :w * k, :3].reshape(h, k, w, k, 3).astype(np.float64)
    total = (rgb * on[..., None]).sum(axis=(1, 3))
    take = cover >= PROTECT_COVER
    out = small.copy()
    out[take, :3] = (total[take] /
                     on.sum(axis=(1, 3))[take, None]).astype(np.uint8)
    out[take, 3] = 255
    return out


def weapon_pixels(full, k, arm):
    """The small pixels some triangles (arm, a flag a triangle) take by
    WEAPON_COVER, their colour there, and the pixels beside them that
    show something farther, with their darkened colour.
    """
    img, zbuf, ids = full
    h, w = img.shape[0] // k, img.shape[1] // k
    hit = ids >= 0
    mine = hit & arm[np.maximum(ids, 0)]

    def blocks(a):
        return a[:h * k, :w * k].reshape(h, k, w, k, *a.shape[2:])

    z = blocks(zbuf)
    on = blocks(mine)
    arm_z = np.where(on, z, np.inf).min(axis=(1, 3))
    rest_z = np.where(blocks(hit & ~mine), z, np.inf).min(axis=(1, 3))
    take = (on.mean(axis=(1, 3)) >= WEAPON_COVER) & (arm_z <= rest_z)
    rgb = blocks(img[..., :3].astype(np.float64))
    colour = ((rgb * on[..., None]).sum(axis=(1, 3)) /
              np.maximum(on.sum(axis=(1, 3)), 1)[..., None])
    total = np.zeros_like(colour)
    count = np.zeros((h, w))
    near = np.full((h, w), np.inf)
    for dy, dx in ((1, 0), (-1, 0), (0, 1), (0, -1)):
        total += np.roll(colour * take[..., None], (dy, dx), axis=(0, 1))
        count += np.roll(take, (dy, dx), axis=(0, 1))
        near = np.minimum(near, np.roll(np.where(take, arm_z, np.inf),
                                        (dy, dx), axis=(0, 1)))
    # an empty pixel gets the sprite's own outline instead
    ring = (count > 0) & ~take & np.isfinite(rest_z) & (near < rest_z)
    ring_colour = total / np.maximum(count, 1)[..., None] * OUTLINE_SHADE
    return take, colour, ring, ring_colour


def keep_weapons(ch, small, full, k):
    """small with the weapons drawn by weapon_pixels."""
    arm = np.isin(ch.slot, WEAPON_SLOTS)
    if not arm.any():
        return small
    take, colour, ring, ring_colour = weapon_pixels(full, k, arm)
    out = small.copy()
    out[take, :3] = np.clip(colour[take], 0, 255).astype(np.uint8)
    out[ring, :3] = np.clip(ring_colour[ring], 0, 255).astype(np.uint8)
    out[take | ring, 3] = 255
    return out


def all_facings(drawn, count):
    """The drawn facings' sprites, then the mirrored ones, in DIRECTIONS
    order, count frames each.
    """
    by = {f: drawn[i * count:(i + 1) * count] for i, f in enumerate(DRAWN)}
    for facing, source in MIRRORS.items():
        by[facing] = [s[:, ::-1].copy() for s in by[source]]
    return [s for facing in DIRECTIONS for s in by[facing]]


def compare(sheet, ref_path, out_path, zoom=3):
    """The sheet beside a reference sheet, both enlarged alike."""
    ref = Image.open(ref_path).convert('RGBA')
    ours = Image.new('RGBA', sheet.size, (152, 136, 152, 255))
    ours.alpha_composite(sheet)
    w, h = ours.width + ref.width + 8, max(ours.height, ref.height)
    both = Image.new('RGBA', (w, h), (40, 40, 44, 255))
    both.paste(ours, (0, 0))
    both.paste(ref, (ours.width + 8, 0))
    both.resize((w * zoom, h * zoom), Image.NEAREST).save(out_path)


def profile_of(path, race):
    """A race's proportions: the default entry, with the race's own
    entry over it.
    """
    if not path:
        return {}
    with open(path, encoding='utf-8') as f:
        table = json.load(f)
    return {**table.get('default', {}), **table.get(str(race), {})}


def parse_args(argv=None):
    ap = argparse.ArgumentParser(
        description=__doc__.split('\n', maxsplit=1)[0])
    ap.add_argument('game')
    ap.add_argument('--race', type=int, required=True)
    ap.add_argument('--look', type=xifiles.parse_look, required=True,
                    help='face,head,body,hands,legs,feet,main,sub,ranged')
    ap.add_argument('--motion', default='idl')
    ap.add_argument('--frames', type=int, default=1,
                    help='frames taken evenly from the motion')
    ap.add_argument('--pitch', type=float, default=20.0,
                    help='how far the camera looks down, in degrees')
    ap.add_argument('--turn', type=float, default=45.0,
                    help='the camera\'s turn clockwise from north')
    ap.add_argument('--scale', type=float, default=14.5,
                    help='pixels a yalm')
    ap.add_argument('--size', type=int, nargs=2, default=(48, 64),
                    metavar=('W', 'H'))
    ap.add_argument('--feet', type=int, default=8,
                    help='pixels from the bottom to the feet')
    ap.add_argument('--supersample', type=int, default=6)
    ap.add_argument('--colors', type=int, default=15)
    ap.add_argument('--proportions', default=PROPORTIONS,
                    help='bone scales by race; "" for the game\'s own')
    ap.add_argument('--saturation', type=float, default=1.3)
    ap.add_argument('--light', type=float, default=1.3,
                    help='times the light steps')
    ap.add_argument('--no-outline', action='store_true')
    ap.add_argument('--no-inner-lines', action='store_true')
    ap.add_argument('--compare', help='a reference sheet to put beside')
    ap.add_argument('--image', default=xifiles.IMAGE,
                    help='the unpacked FFXiMain.dll')
    ap.add_argument('--name')
    ap.add_argument('--cpu', action='store_true',
                    help='draw on the CPU even when the GPU can')
    ap.add_argument('--out', default='nds_sprites')
    return ap.parse_args(argv)


def saturate(img, amount):
    """Colours moved away from their grey by amount (1 leaves them)."""
    rgb = img[..., :3].astype(np.float64)
    grey = rgb.mean(axis=-1, keepdims=True)
    out = img.copy()
    out[..., :3] = np.clip(grey + (rgb - grey) * amount, 0, 255)
    return out


def finish(sprites, args, spots=None):
    """Saturation, outline, colours and eyes, as every sprite of a set
    gets them. The eyes keep a colour of their own.
    """
    sprites = [saturate(s, args.saturation) for s in sprites]
    if not args.no_outline:
        sprites = [outline(s) for s in sprites]
    if not spots or not any(spots):
        return quantize(sprites, args.colors)
    return paint_eyes(quantize(sprites, args.colors -
                               painted_colours(spots)), spots)


def main():
    args = parse_args()
    ch = Character(args.game, args.image, args.race, args.look, args.motion,
                   profile_of(args.proportions, args.race))
    count = max(1, min(args.frames, ch.frames))
    frames = [round(i * ch.frames / count) for i in range(count)]
    full = render_full(ch, args, frames)
    drawn = render(ch, args, full)
    sprites = all_facings(finish(drawn, args, eye_spots(ch, args, frames,
                                                         full)), count)

    os.makedirs(args.out, exist_ok=True)
    w, h = args.size
    name = args.name or f'race{args.race}_{args.motion}'
    sheet = Image.new('RGBA', (w * count, h * len(DIRECTIONS)))
    for i, s in enumerate(sprites):
        d, f = divmod(i, count)
        img = Image.fromarray(s, 'RGBA')
        img.save(os.path.join(args.out, f'{name}_{DIRECTIONS[d]}_{f}.png'))
        sheet.paste(img, (f * w, d * h))
    sheet.save(os.path.join(args.out, f'{name}_sheet.png'))
    if args.compare:
        compare(sheet, args.compare,
                os.path.join(args.out, f'{name}_compare.png'))
    meta = {'race': args.race, 'look': [hex(x) for x in args.look],
            'motion': args.motion, 'motion_frames': ch.frames,
            'frames': frames, 'facings': list(DIRECTIONS),
            'mirrored': MIRRORS, 'size': [w, h],
            'feet': [w // 2, h - args.feet], 'pitch': args.pitch,
            'turn': args.turn, 'pixels_a_yalm': args.scale,
            'bone_scales': {str(b): s for b, s in ch.scales.items()},
            'supersample': args.supersample, 'colors': args.colors,
            'saturation': args.saturation, 'light': args.light,
            'width': ch.width,
            'outline': not args.no_outline}
    with open(os.path.join(args.out, f'{name}.json'), 'w',
              encoding='utf-8') as f:
        json.dump(meta, f, indent=1)
    print(f'{args.out}: {len(sprites)} sprites of {w}x{h}, '
          f'{len(ch.tex)} triangles, {ch.frames} motion frames, '
          f'bone scales {ch.scales}')


if __name__ == '__main__':
    sys.exit(main())
