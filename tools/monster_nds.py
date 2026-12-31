"""Monster and model NPC sprites for the NDS client.

  py -3.12 tools/monster_nds.py <game folder> <out folder>
      [--model N ...] [--mobs <mobs_raw.tsv>] [--npcs <npc_list.sql>]
      [--image <FFXiMain>] [--jobs N] [--again] [--only]

A monster, and an NPC whose Look starts 00 00, is a model number
(tools/model3ds.py). Each model is drawn as tools/sprite_nds.py draws a
character: the same camera, light, outline and colours, five facings
drawn and three mirrored, in every motion of MOTIONS the model's file
has. The models come from --model, from the Looks in --mobs (zone and
Look a line, as the LSB tables give them), and from the NPCs of
--npcs.

A model is drawn at sprite_nds's pixels a yalm times its size
(sprite_nds.size_for) when its stance motions (FIT) fit the 64 x 64
canvas. One too long for it (a dragon, seen from the side) gets a
128 x 64 canvas, which the client shows as two sprites side by side. A
model still too large is drawn smaller until it fits. Its feet go where
the room above and below them is shared out evenly. The other motions
may reach past the canvas' edge and are cut there.

<out>/m/<model>.bin, little-endian:
  "XNS3", how many motions (u8), the scale it was drawn at (u8, pixels
  a yalm), the feet's row (u8), 1 for a 128 x 64 canvas else 0 (u8),
  16 colours (BGR555; 0 is see-through), then
  each motion: its name (4 bytes, NUL padded), its frames (u8, 0 when
  the model lacks it, a pad byte) and how long one cycle takes (u16,
  ms). Then where each picture starts (u32 from the file's start),
  motion by motion, frame by frame, facing by facing (the five of
  sprite_nds.DRAWN), and where the last ends. A picture is as in
  tools/npcpack_nds.py: LZ11 of the canvas' 4-bit colour indexes, row
  by row, the feet in its middle column of the feet's row.

A model whose skeleton is a player race's, bone for bone (a Hume or
Elvaan NPC of its own model), is drawn in that race's proportions, as
the players are (tools/nds_proportions.json). An NPC's model of a
skeleton of its own that stands on two feet, taller than it is wide,
gets the default proportions: its head bone is the one most of its top
hangs on, and its legs start where its two feet's bones part.

A model with no skeleton or mesh gets no file. Sprites are made from
your own game files. Keep them on your own device.
"""
import argparse
import copy
import multiprocessing
import os
import re
import struct
import sys

import numpy as np

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import char3ds  # noqa: E402  pylint: disable=wrong-import-position
import eyes_nds  # noqa: E402  pylint: disable=wrong-import-position
import gear3ds  # noqa: E402  pylint: disable=wrong-import-position
import lz11  # noqa: E402  pylint: disable=wrong-import-position
import model3ds  # noqa: E402  pylint: disable=wrong-import-position
import npcpack_nds  # noqa: E402  pylint: disable=wrong-import-position
import sprite_nds  # noqa: E402  pylint: disable=wrong-import-position
import xidat  # noqa: E402  pylint: disable=wrong-import-position
import xifiles  # noqa: E402  pylint: disable=wrong-import-position

# an eyelid bone's triangle corners at most, and how far apart, in yalms,
# a mirrored pair of them may be
LID_CORNERS = 40
LID_MISS = 0.02
# the share of a model's height, from its top, its head is found in
HEAD_TOP = 0.45
# a trust's model is a person's, whatever its pose: the first model and
# how many times taller than wide it must be to take the default shape
TRUST_FIRST = 3000
TRUST_SLIM = 1.44
# a trust shorter than this (yalms) is a small animal: it keeps its shape
TRUST_TALL = 1.0
# trusts that look worse with the default shape
TRUST_PLAIN = {3107}

# Child models of no race: the head scale, the size against a Hume and
# how far apart the eyes stay.
EYE_WIPE = 7
CHIBI = {956: (3.8, 0.7, 0.25)}

# A model of no race and no person's shape gets no drawn eyes, unless its
# head has eyelids: a chest or a Cardian has none. FACES are the people
# this misses. FACELESS are the ones it takes for people: automatons, a
# bow, wings, lanterns, and slimes, whose own eyes are large enough.
FACES = {61, 72, 119, 132, 523, 779, 976, 1308, 1423, 2741, 2832, 2933,
         3104, 3180}
FACELESS = {264, 265, 995, 998, 1206, 1274, 1538, 2346, 2431, 2438, 2439,
            2451, 2454, 2469, 2799, 3029, 3030, 3094, 3144, 3145, 3587}

SIZE = npcpack_nds.SIZE
# the motions, and how many frames each is cut into
MOTIONS = (('idl', 4), ('wlk', 8), ('run', 8), ('btl', 4), ('at0', 6),
           ('at1', 6), ('at2', 6), ('dfi', 3), ('ded', 4), ('cor', 1),
           ('ma0', 2), ('ma1', 4), ('ma2', 2))
# the motions a model's size is fitted to
FIT = ('idl', 'wlk', 'run', 'btl')
# the canvas' rows, one pixel kept clear at each edge for the outline;
# its columns are SIZE, or WIDE for a model too long to keep its size in
# SIZE (a dragon): the client shows it as two sprites side by side
ROWS = SIZE - 2
WIDE = 2 * SIZE
NPC_ROW = re.compile(r"INSERT INTO `npc_list` VALUES \(\d+,'[^']*','[^']*',"
                     r'\d+,[-\d.]+,[-\d.]+,[-\d.]+,.*?,0x([0-9A-Fa-f]{40}),')


def models_in(look):
    """The model of a Look's hex, or None if it is not a model's."""
    raw = bytes.fromhex(look)
    if len(raw) < 4 or raw[:2] != b'\x00\x00':
        return None
    model = int.from_bytes(raw[2:4], 'little')
    return model or None


def npc_models(args):
    """The models the NPCs of --npcs are."""
    out = set()
    if args.npcs:
        with open(args.npcs, encoding='utf-8', errors='replace') as f:
            for line in f:
                m = NPC_ROW.match(line)
                if m:
                    out.add(models_in(m.group(1)))
    out.discard(None)
    return out


def models_of(args):
    """Every model asked for, sorted."""
    out = set(args.model or ())
    if args.mobs:
        with open(args.mobs, encoding='utf-8') as f:
            for line in f:
                cols = line.split()
                if len(cols) == 2:
                    out.add(models_in(cols[1]))
    if args.npcs:
        with open(args.npcs, encoding='utf-8', errors='replace') as f:
            for line in f:
                m = NPC_ROW.match(line)
                if m:
                    out.add(models_in(m.group(1)))
    out.discard(None)
    return sorted(out)


def motion_of(motions, name):
    """A motion's layers merged whole, the scales kept, as
    tools/model3ds.py keeps a monster's; None if the model lacks it."""
    if name[:2] == 'ma':
        layers = next((m for m in (model3ds.layers_of(motions, c + name[2])
                                   for c in model3ds.CASTS) if m), None)
    else:
        layers = model3ds.layers_of(motions, name)
    if not layers:
        return None
    layers = sprite_nds.held(layers)
    bones = {}
    for m in layers:
        bones.update(m['bones'])
    return {'frames': layers[0]['frames'], 'speed': layers[0]['speed'],
            'bones': bones}


class Model(sprite_nds.Character):
    """A model, posed by one of its motions: what sprite_nds draws."""

    # pylint: disable=super-init-not-called
    def __init__(self, data):
        self.skel = gear3ds.skeleton_of(data)
        if not self.skel:
            raise ValueError('no skeleton')
        meshes = [xidat.read_os2(data, at)
                  for at, _, typ, _ in xidat.chunks(data) if typ == 0x2a]
        if not meshes:
            raise ValueError('no mesh')
        self.motions = {n: xidat.read_mo2(data, at)
                        for at, n, typ, _ in xidat.chunks(data)
                        if typ == 0x2b}
        # a model hides none of its own parts
        names, tris = sprite_nds.slot_tris(
            [('body', [dict(m, hide=0) for m in meshes])])
        if not tris:
            raise ValueError('no triangle')
        textures = char3ds.find_textures([data])
        self.textures = [sprite_nds.texture_rgba(
            textures.get(n, (0, 8, 8, b''))) for n in names]
        self.slot = np.zeros(len(tris), np.int32)
        self.tex = np.array([t[1] for t in tris], np.int32)
        self.cls = np.array([t[2] for t in tris], np.int32)
        corners = [c for t in tris for c in t[3]]
        self.a, self.b, self.na, self.nb, self.uv = (
            np.array([c[i] for c in corners], np.float64) for i in range(5))
        self.ba = np.array([c[5] for c in corners], np.int32)
        self.bb = np.array([c[6] for c in corners], np.int32)
        self.scales, self.lift, self.width = {}, 0.0, 1.0
        self.size = None
        self.stance = self.joints = self.still = None
        self.take_features({})
        self.eyes = self.head = None
        self.motion = self.idle = None
        self.idle = self.use('idl')
        if self.idle is None:
            first = next(iter(self.motions.values()), None)
            if first is None:
                raise ValueError('no motion')
            self.idle = {'frames': first['frames'], 'speed': first['speed'],
                         'bones': dict(first['bones'])}
        self.motion = self.still = self.idle
        rest = xidat.pose(self.skel, [self.idle], 0, char3ds.IDENT,
                          'motion*rest')
        self.unrest = xidat.mat_inverse_rigid(rest[0])

    def take_race(self, fits):
        """A race's proportions, when the skeleton is that race's; False
        when it is no race's.
        """
        parents = [b[0] for b in self.skel]
        fit = next((f for f in fits if f['parents'] == parents), None)
        if fit is None:
            return False
        self.size = fit['size']
        self.stance, self.joints = fit['stance'], fit['joints']
        self.take_features(fit['features'])
        if not fit['scales']:
            return True
        self.scales, self.width = fit['scales'], fit['width']
        self.head, self.eyes = fit['head'], fit['eyes']
        # the feet lifted as the proportions lift them, as a player's
        plain = self.corners(0, 0.0, {})[0][..., 1].max()
        self.lift = plain - self.corners(0, 0.0)[0][..., 1].max()
        return True

    def take_shape(self, profile, slim=2.0, short=0.0):
        """The proportions found from the shape, for a model that stands
        on two feet, is slim times taller than wide and is not shorter than
        short; False when it does not.
        """
        pos = self.corners(0, 0.0, {})[0].reshape(-1, 3)
        bone = self.ba
        top, low = pos[:, 1].min(), pos[:, 1].max()
        tall = low - top
        wide = max(np.ptp(pos[:, 0]), np.ptp(pos[:, 2]))
        if tall <= 0 or tall < slim * wide or tall < short:
            return False
        # the game's y grows downward: the top band is the smallest y
        head = bone[pos[:, 1] < top + 0.15 * tall]
        feet = set(bone[pos[:, 1] > low - 0.06 * tall].tolist())
        chains = [sprite_nds.ancestors(self.skel, b)[::-1] for b in feet]
        chains = [c for c in chains
                  if not any(len(o) > len(c) and o[:len(c)] == c
                             for o in chains)]
        if len(chains) < 2 or not len(head):
            return False
        common = 0
        while all(len(c) > common + 1 and c[common] == chains[0][common]
                  for c in chains):
            common += 1
        legs = {c[common] for c in chains}
        if len(legs) < 2:
            return False
        self.head = int(np.bincount(head).argmax())
        if profile.get('stance'):
            self.joints = sprite_nds.find_joints(self, self.bones(0, 0.0, {}))
            self.stance = profile['stance']
        self.scales = {b: profile.get('legs', 1.0) for b in legs}
        if profile.get('head', 1.0) != 1.0:
            self.scales[self.head] = profile['head']
        self.width = profile.get('width', 1.0)
        plain = self.corners(0, 0.0, {})[0][..., 1].max()
        self.lift = plain - self.corners(0, 0.0)[0][..., 1].max()
        return True

    def find_eyes(self, search=True):
        """Its own eyes: on the eyelids' bones where the head has a
        mirrored pair of them, else, with search, looked for on the
        head's triangles as tools/eyes_nds.py does for a race's face.
        Kept as they were when neither finds them.
        """
        if self.head is None:
            return
        # the eyelids hang on bones under the head's; a part rising above
        # the head (a Moogle's pompom) is no part of the face
        pos = self.corners(0, 0.0, {})[0].reshape(-1, 3)
        top = pos[self.ba == self.head, 1].min()
        under = [b for b in range(len(self.skel))
                 if self.head in sprite_nds.ancestors(self.skel, b) and
                 not ((self.ba == b).any() and
                      pos[self.ba == b, 1].mean() < top)]
        # a face with its eyes' band given has no eyelid bones to trust
        found = None if self.eye_band else self.lids(under)
        if found is None and (search or self.eye_band):
            face = copy.copy(self)
            eyes_nds.keep_only(face, np.isin(self.ba, under).reshape(-1, 3)
                               .all(axis=1))
            if len(face.ba):
                found, _ = eyes_nds.eyes_on(face, skin=True,
                                            band=self.eye_band)
        if found is not None:
            self.eyes = np.array(found, np.float64)

    def find_head(self):
        """The head of a model no proportions gave one: the bone most of
        the top HEAD_TOP of the model hangs on.
        """
        pos = self.corners(0, 0.0, {})[0].reshape(-1, 3)
        top, low = pos[:, 1].min(), pos[:, 1].max()
        band = self.ba[pos[:, 1] < top + HEAD_TOP * (low - top)]
        if len(band):
            self.head = int(np.bincount(band).argmax())

    def lids(self, under):
        """The eyes, in the head bone's space, from two small bones under
        the head whose triangles mirror each other across the face; None
        without them.
        """
        pos = self.corners(0, 0.0, {})[0].reshape(-1, 3)
        head = np.linalg.inv(self.bones(0, 0.0, {})[self.head])
        places = {}
        for b in under[1:]:
            sel = self.ba == b
            if 0 < sel.sum() <= LID_CORNERS:
                at = pos[sel].mean(axis=0)
                places[b] = (np.r_[at, 1.0] @ head)[:3]
        best = None
        for i, p in places.items():
            for j, q in places.items():
                if i >= j or p[2] * q[2] >= 0:
                    continue
                miss = (abs(p[0] - q[0]) + abs(p[1] - q[1]) +
                        abs(abs(p[2]) - abs(q[2])))
                if miss < LID_MISS and (best is None or miss < best[0]):
                    best = (miss, p, q)
        if best is None:
            return None
        _, p, q = best
        x, y = (p[0] + q[0]) / 2, (p[1] + q[1]) / 2
        z = (abs(p[2]) + abs(q[2])) / 2
        return [[x, y, z], [x, y, -z]]

    def use(self, name):
        """Pose by a motion from now on; None if the model lacks it."""
        # the idle made once, so the stance knows it (Character.bones)
        m = self.idle if name == 'idl' and self.idle else motion_of(
            self.motions, name)
        if m is not None:
            self.motion = m
        return m


def frames_of(ch, count):
    count = max(1, min(count, ch.frames))
    return [round(i * ch.frames / count) for i in range(count)]


def plan(ch, args, width=SIZE):
    """Each motion's frames, the walk and run the idle where missing,
    the scale the motions of FIT fit a canvas width wide at, and the
    feet's row.
    """
    played, reach = reach_of(ch, args)
    return (played,) + fit(reach, args.scale, width)


def reach_of(ch, args):
    """Each motion's frames, as plan, and how far the motions of FIT
    reach in yalms times the model's size: up and down from the feet,
    and to either side.
    """
    basis = sprite_nds.camera_basis(args.pitch, args.turn)
    right, up, _ = basis
    played = []
    reach = np.zeros(3)
    for name, count in MOTIONS:
        m = ch.use(name)
        if m is None and name in sprite_nds.MOVING:
            ch.motion = m = ch.idle
        if m is None:
            played.append((name, None, []))
            continue
        frames = frames_of(ch, count)
        played.append((name, m, frames))
        if name not in FIT:
            continue
        for facing in sprite_nds.DRAWN:
            yaw = sprite_nds.facing_yaw(facing, basis)
            for f in frames:
                p = ch.corners(f, yaw)[0].reshape(-1, 3)
                x, y = p @ right, p @ up
                reach = np.maximum(reach, (y.max(), -y.min(),
                                           np.abs(x).max()))
    return played, np.maximum(reach, 1e-6) * (ch.size or 1.0)


def fit(reach, scale, width):
    """The scale, at most scale, at which reach fits a canvas width wide,
    and the feet's row.
    """
    side = width // 2 - 1
    scale = min(scale, ROWS / (reach[0] + reach[1]), side / reach[2])
    spare = ROWS - (reach[0] + reach[1]) * scale
    return scale, round(1 + reach[0] * scale + spare / 2)


def hover_rows(images, feet, size):
    """How many rows nearer its feet a small floating model's pictures
    are to be shown. size_for draws it larger, and the air under it with
    it, so a doll hung over a moogle; the air is to stay the game's. The
    lowest picture counts, so that none sinks into the ground.
    """
    rows = [np.nonzero((img[..., 3] == 255).any(axis=1))[0] for img in images]
    air = min((feet - 1 - int(r[-1]) for r in rows if len(r)), default=0)
    return round(max(air, 0) * (1.0 - 1.0 / max(size, 1.0)))


def draw(job):
    """A model's file bytes, its scale, and why it has none."""
    game, image, model, npc = job
    files = xifiles.Files(game)
    path = files.path(model3ds.model_file(model))
    if not path or not os.path.exists(path):
        return None, 0, 'no file'
    try:
        return drawn_model(game, image, char3ds.read(path), npc, model)
    # one model's odd file is logged, not the end of the run
    except Exception as e:  # pylint: disable=broad-exception-caught
        return None, 0, f'{type(e).__name__}: {e}'


_FITS = []


def race_fits(game, image):
    """Each player race's skeleton and proportions, made once a process."""
    if not _FITS:
        for race in range(1, 9):
            ch = sprite_nds.Character(
                game, image, race, [1] + [0] * 8, 'idl',
                sprite_nds.profile_of(sprite_nds.PROPORTIONS, race))
            _FITS.append({'parents': [b[0] for b in ch.skel],
                          'scales': ch.scales, 'width': ch.width,
                          'head': ch.head, 'eyes': ch.eyes,
                          'size': ch.size, 'stance': ch.stance,
                          'joints': ch.joints,
                          'features': sprite_nds.features_of('races', race)})
    return _FITS


def wipe_eyes(img, spots):
    """img with the eyes the model's face carries painted over in its
    skin, so the two drawn eyes are the only ones, close to the middle.
    """
    if len(spots) != 2:
        return img
    img = img.copy()
    cx = int(round(sum(s[0] for s in spots) / 2))
    cy = int(round(sum(s[1] for s in spots) / 2))
    skin = img[cy, cx].astype(int)
    if skin[3] != 255:
        return img
    for y in range(cy - 1, cy + 2):
        for x in range(cx - EYE_WIPE, cx + EYE_WIPE + 1):
            if (0 <= x < img.shape[1] and img[y, x, 3] == 255 and
                    abs(img[y, x, :3].astype(int) - skin[:3]).sum() > 60):
                img[y, x] = skin
    return img


def drawn_model(game, image, data, npc=False, model=None):
    """draw's result for a model file's bytes: an NPC's (npc) may take
    the proportions its shape gives, and its face is looked for. A
    model's entry in tools/nds_features.json gives its eyes' style and
    marks.
    """
    ch = Model(data)
    trust = (model is not None and model >= TRUST_FIRST and
             model not in TRUST_PLAIN)
    npc = npc or trust
    if not ch.take_race(race_fits(game, image)) and npc:
        ch.take_shape(sprite_nds.profile_of(sprite_nds.PROPORTIONS, 0),
                      TRUST_SLIM if trust else 2.0,
                      TRUST_TALL if trust else 0.0)
    own = sprite_nds.features_of('models', model)
    if own:
        ch.take_features(own)
    shaped = ch.head is not None
    if not shaped and npc:
        ch.find_head()
        if model in CHIBI and ch.head is not None and not ch.scales:
            ch.scales = {ch.head: CHIBI[model][0]}
            ch.size = CHIBI[model][1]
    if model not in FACELESS:
        ch.find_eyes(shaped or model in FACES)
    if model in CHIBI and ch.eyes is not None:
        ch.eyes[:, 2] *= CHIBI[model][2]
    if ch.size is None:
        ch.size = sprite_nds.size_for(sprite_nds.height_of(ch))
    args = sprite_nds.parse_args([game, '--race', '1', '--look',
                                  '0,0,0,0,0,0,0,0,0', '--image', image,
                                  '--size', str(SIZE), str(SIZE)])
    played, reach = reach_of(ch, args)
    width = SIZE
    scale, feet = fit(reach, args.scale, SIZE)
    if scale < args.scale and fit(reach, args.scale, WIDE)[0] > scale:
        width = WIDE
        scale, feet = fit(reach, args.scale, WIDE)
    args.scale, args.size, args.feet = scale, (width, SIZE), SIZE - feet
    drawn, spots, heads = [], [], []
    for name, m, frames in played:
        if m is None:
            heads.append((name, 0, 0))
            continue
        ch.motion = m
        full = sprite_nds.render_full(ch, args, frames)
        views = sprite_nds.render(ch, args, full)
        eyes = sprite_nds.eye_spots(ch, args, frames, full)
        count = len(frames)
        # render_full goes facing by facing; the file frame by frame
        order = [d * count + f for f in range(count)
                 for d in range(len(sprite_nds.DRAWN))]
        drawn += [views[i] for i in order]
        spots += [eyes[i] for i in order]
        cycle = m['frames'] / (m['speed'] * npcpack_nds.TICKS)
        heads.append((name, count, round(cycle * 1000)))
    if model in CHIBI:
        drawn = [wipe_eyes(img, sp) for img, sp in zip(drawn, spots)]
    drawn = sprite_nds.finish(drawn, args, spots)
    colours, pictures = {}, []
    for img in drawn:
        idx = np.zeros((SIZE, width), np.uint8)
        for y, x in zip(*np.nonzero(img[..., 3] == 255)):
            key = tuple(int(c) >> 3 for c in img[y, x, :3])
            if key not in colours:
                colours[key] = min(len(colours) + 1, 15)
            idx[y, x] = colours[key]
        pictures.append(lz11.compress(
            (idx[:, 0::2] | idx[:, 1::2] << 4).tobytes()))
    pal = [0] * 16
    for (r, g, b), i in colours.items():
        pal[i] = r | g << 5 | b << 10
    # the byte after the feet: 1 for a WIDE canvas
    out = b'XNS3' + struct.pack('<4B16H', len(heads),
                                max(1, round(args.scale)),
                                feet - hover_rows(drawn, feet, ch.size),
                                int(width == WIDE), *pal)
    for name, count, ms in heads:
        out += struct.pack('<4sBxH', name.encode(), count, ms)
    at = len(out) + 4 * (len(pictures) + 1)
    for p in pictures:
        out += struct.pack('<I', at)
        at += len(p)
    out += struct.pack('<I', at)
    return out + b''.join(pictures), args.scale, None


def main():
    ap = argparse.ArgumentParser(
        description=__doc__.split('\n', maxsplit=1)[0])
    ap.add_argument('game')
    ap.add_argument('out')
    ap.add_argument('--model', type=int, action='append')
    ap.add_argument('--mobs')
    ap.add_argument('--npcs')
    ap.add_argument('--image', default=xifiles.IMAGE)
    ap.add_argument('--jobs', type=int, default=1)
    ap.add_argument('--again', action='store_true',
                    help='draw models that already have a file')
    ap.add_argument('--only', action='store_true',
                    help='draw only the --model ones; --npcs then only '
                    'says which are NPCs')
    args = ap.parse_args()
    folder = os.path.join(args.out, 'm')
    os.makedirs(folder, exist_ok=True)
    asked = sorted(set(args.model or ())) if args.only else models_of(args)
    models = [m for m in asked if args.again or not os.path.exists(
        os.path.join(folder, f'{m}.bin'))]
    npcs = npc_models(args)
    jobs = [(args.game, args.image, m, m in npcs) for m in models]
    with multiprocessing.Pool(args.jobs) as pool:
        for k, (model, (blob, scale, why)) in enumerate(
                zip(models, pool.imap(draw, jobs))):
            if blob is None:
                print(f'{k + 1}/{len(models)}: model {model}: {why}',
                      flush=True)
                continue
            with open(os.path.join(folder, f'{model}.bin'), 'wb') as f:
                f.write(blob)
            small = f', drawn at {scale:.1f} px a yalm' if scale < 16 else ''
            print(f'{k + 1}/{len(models)}: model {model}, {len(blob)} '
                  f'bytes{small}', flush=True)


if __name__ == '__main__':
    main()
