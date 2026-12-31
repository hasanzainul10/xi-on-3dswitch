"""Packs gear layers for the NDS client, which puts players together
from them.

  py -3.12 tools/gearpack_nds.py <game folder> <parts file> <out folder>
      [--image <FFXiMain>] [--jobs N]
      [--battle | --shot | --ride | --work | --mount | --emote |
       --sheathed]

<parts file> has a line a part: its race, slot (0 the face to 8 the
ranged weapon, as tools/xifiles.py SLOTS) and model (the low 12 bits of
its Look word), as numbers with spaces between. A line of seven numbers
is a character instead: its race, face, and head, body, hands, legs and
feet models. Lines starting with # are left out. List model 0 of each
armour slot (1 to 5) for each race too: it is the slot with nothing
worn, and the client draws no one whose slots it cannot all find.
Each part is drawn once, by tools/gearsprites_nds.py's rule: the slot's
model on a race with every other armour slot empty, keeping the pixels
where the model is in front, split by material class.

A part's motions come in files of their own, so the client loads only
what it plays:

  <out>/g/<race>/<slot>/<model>.bin  STILL, every motion out of battle.
      A main or off-hand weapon's, with --sheathed, has idl, wlk and run
      only, the weapon hung where the game sheathes it.
  <out>/g/<race>/<slot>/<model>.k<kind>.bin  BATTLE, as a main hand of
      that battle kind (tools/gear3ds.py battle_kind) holds them: with
      --battle, for every kind a part of armour, a main weapon for its
      own, an off-hand one for the one-handed kinds.
  <out>/g/<race>/<slot>/<model>.s<class>.bin  SHOT, shooting a ranged
      weapon of that class (SHOTS): with --shot, for every class a part
      of armour, a ranged weapon for its own. Its motions are lg0
      (drawing it), lg1 (aiming) and lg2 (letting go), whatever the
      game names them for the class.
  <out>/g/<race>/<slot>/<model>.r.bin  on a chocobo (tools/mount_nds.py):
      with --ride, every face and armour part. Its motions are idl, wlk
      and run, as STILL's.
  <out>/g/<race>/9/0.r.bin  with --ride, the chocobo itself for each race
      listed, in two pieces: class 0 behind the rider, class 1 before it.
  <out>/g/<race>/<slot>/<model>.w.bin  crafting and fishing
      (tools/work_nds.py): with --work, every face and armour part.
  <out>/g/<race>/9/<model>.w.bin  with --work, each fishing rod the game
      has for a race listed, in two pieces as the chocobo's.
  <out>/e/<race>/<slot>/<model>.e<n>.bin  one emote (EMOTE_NAMES[n]): with
      --emote, every face and armour part, a file an emote. A file holds
      the one motion.
  <out>/g/<race>/<slot>/<model>.m.bin  on a mount other than the chocobo:
      with --mount, every face and armour part. Each motion is a variant
      of the rider (a pose set, a turn on the seat and a level of its
      size, as tools/mount_nds.py plans them), named v00, v01 and on, a
      single frame.
  <out>/g/<race>/9/<mount>.r.bin  with --mount, each mount for a race
      listed, in two pieces as the chocobo's, and with a class 2 piece
      in each view that draws nothing: its x and y, less 128, are the
      pixels to move the rider's sprite by.
  <out>/g/<race>/mount.tab  with --mount, a byte a mount: its rider's
      variant, or 255 when the race does not ride it.
  <out>/mount_plan.json  with --mount, the plan the files follow.
  <out>/g/<race>/shot.tab  with --shot, a byte a ranged model: its
      class, or 0 when it cannot be shot. Model 0 is a thrown thing with
      no weapon worn.

A file, little-endian:
  "XNG2", how many motions (u8, a pad byte), the classes this model hides
  on the others (u16, a bit each), 16 colours (BGR555; 0 is unused),
  then each motion: its name (4 bytes, NUL padded), its frames (u8, 0
  when the part has none, a pad byte) and how long one cycle takes (u16,
  ms). Then where each view starts (u32 from the file's start), motion by
  motion, frame by frame, facing by facing (the five of
  sprite_nds.DRAWN), and where the last ends. A view is how many pieces
  it has (u8), then each piece: its class (u8), its box on the 64 x 64
  canvas (x, y, w, h: u8 each), a pad byte, its depth (s16, 1/256 yalm,
  larger is farther), its pixels' length (u16), and its pixels: LZ11 of
  4-bit colour indexes, row by row, each row a whole number of bytes,
  the left pixel low. The feet are at (32, 56), as in the NPC sprites.

--jobs is how many processes draw at once. By default it is as many as
the free memory holds at WORKER_MB each (tools/freemem.py), and no more
than the CPU threads: a worker waits on the GPU for part of each view,
and a second thread on the core fills that time. A worker reserves far
more than it touches, so on Windows its commit, not its RAM, is what
runs out first.

Layers are made from your own game files. Keep them on your own device.
"""
import argparse
import concurrent.futures
import functools
import itertools
import multiprocessing
import os
import struct
import sys

import numpy as np

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import freemem  # noqa: E402  pylint: disable=wrong-import-position
import gear3ds  # noqa: E402  pylint: disable=wrong-import-position
import gearsprites_nds  # noqa: E402  pylint: disable=wrong-import-position
import lz11  # noqa: E402  pylint: disable=wrong-import-position
import mount_nds  # noqa: E402  pylint: disable=wrong-import-position
import mounts3ds  # noqa: E402  pylint: disable=wrong-import-position
import npcpack_nds  # noqa: E402  pylint: disable=wrong-import-position
import sprite_nds  # noqa: E402  pylint: disable=wrong-import-position
import work_nds  # noqa: E402  pylint: disable=wrong-import-position
import xifiles  # noqa: E402  pylint: disable=wrong-import-position

ARMOUR = range(6)
WEAPONS = range(6, 9)
# one worker's memory at its peak: an emote worker held 860 to 894 MB of
# commit, so this leaves a little over
WORKER_MB = 1024
FACE = 0
# the motions out of battle and in it, and how many frames each is cut
# into: a held pose 1, a short move 2 to 4, a walk or run 8
STILL = (('idl', 1), ('wlk', 8), ('run', 8), ('ded', 4), ('cor', 1),
         ('ma0', 2), ('ma1', 4), ('ma2', 2), ('si0', 3), ('si1', 1),
         ('si2', 3), ('lo0', 3), ('lo1', 1), ('lo2', 3))
# the emotes the client plays (platforms/nds/source/motion.c names them),
# each cut into EMOTE_FRAMES frames; a file's number is its place here and
# in motion.c's table
EMOTE_NAMES = (
    'poi bow sl1 sl2 sl3 kne lau wee den nod wav wel gla che clp pok sta '
    'sig cmf sur why blu ang ups pan thk fum gut ye6 tos dc0 dc1 dc2 dc3 '
    'def dig mow bel xe0 xe1 xe2 xe3 xe4 xe5 xe6 ce0 ce1 ce2 ce3 ce4 ce5 '
    'ce6').split() + [f'j{job:02d}' for job in range(1, 23)]
EMOTE_FRAMES = 3
# a weapon's still motions: hung where the game sheathes it
SHEATHED = STILL[:3]
# the class of a sheathed weapon's part over the body, which no hide byte
# names (tools/char3ds.py HIDES)
FRONT_CLASS = 9
# bare_views by race, motion and frames
BARE = {}
# how near on the screen, in model units, a weapon's triangle is to the
# body's for the two to overlap
OVERLAP = 0.03
BATTLE = (('btl', 2), ('at0', 4), ('at1', 4), ('at2', 4))
KINDS = (1, 2, 3, 4, 5, 6, 7, 8, 10, 127)
# a ranged weapon's class, byte 14 of its info chunk, and the game's
# motions for it: gun or crossbow, boomerang, thrown and bow. The other
# classes are instruments and the like, which do not shoot.
SHOTS = {3: ('gu0', 'gu1', 'gu2'), 4: ('na0', 'na1', 'na2'),
         5: ('na0', 'na1', 'na3'), 6: ('yu0', 'yu1', 'yu2')}
SHOT = (('lg0', 3), ('lg1', 2), ('lg2', 4))
THROWN = 5
# the kinds with a hand free for the off-hand: sword, dagger, katana, and
# axe or club
ONE_HANDED = (1, 3, 7, 127)
MAIN, SUB, RANGED = WEAPONS
# a job's kind for a rider's layers and its chocobo, and for a worker's
# and its rod; a chocobo or a rod is in the slot PROP
RIDE, WORK, MOUNT, EMOTE = 'ride', 'work', 'mount', 'emote'
SHEATHE = 'sheathe'
PROP = 9
# what draw_group gives for a part with no memory left to draw it
SHORT = 'short'
# the most files of one part a worker draws before handing them back
GROUP = 20
# seconds with no part back from any worker before draw_round calls the
# pool hung
HUNG = 600


def needed(path):
    """The (race, slot, model) the parts file names, sorted."""
    out = set()
    with open(path, encoding='utf-8') as f:
        for line in f:
            if not line.strip() or line.lstrip().startswith('#'):
                continue
            words = [int(w, 0) for w in line.split()]
            if len(words) == 3:
                out.add((words[0], words[1], words[2] & 0xfff))
                continue
            race, *models = words
            for slot, model in zip(ARMOUR, models):
                out.add((race, slot, model & 0xfff))
    return sorted(out)


def shot_classes(files, client, race):
    """Each ranged model's class in SHOTS, 0 for none, model 0 first.
    """
    models = sum(count for _, count in client.gear[race - 1][RANGED])
    out = bytearray(models)
    out[0] = THROWN
    for model in range(1, models):
        number = client.gear_file(race, RANGED, model)
        path = files.path(number) if number else None
        if not path or not os.path.exists(path):
            continue
        data = gearsprites_nds.char3ds.read(path)
        for at, _, typ, _ in gear3ds.xidat.chunks(data):
            if typ == 0x45 and data[at + 16 + 14] in SHOTS:
                out[model] = data[at + 16 + 14]
    return bytes(out)


def views_of(args, slot, model, motion, count):
    """A slot's layers in one motion: gearsprites_nds.Views and the
    frames drawn, and the cycle's length in ms.
    """
    look = gearsprites_nds.reference_of([1] + [0] * 8)
    look[slot] = model if slot == FACE else slot << 12 | model
    args.motion = motion
    ch = gearsprites_nds.character_of(args, look)
    count = max(1, min(count, ch.frames))
    frames = [round(i * ch.frames / count) for i in range(count)]
    ms = round(ch.frames / (ch.motion['speed'] * npcpack_nds.TICKS) * 1000)
    views = gearsprites_nds.Views(args, look, frames, slot, ch)
    return views, frames, ms


def piece_bytes(cls, img, at, depth, colours):
    """One piece: its head and packed pixels."""
    h, w = img.shape[:2]
    pw = (w + 1) // 2 * 2
    idx = np.zeros((h, pw), np.uint8)
    for y, x in zip(*np.nonzero(img[..., 3] == 255)):
        key = tuple(int(c) >> 3 for c in img[y, x, :3])
        if key not in colours:
            colours[key] = min(len(colours) + 1, 15)
        idx[y, x] = colours[key]
    data = lz11.compress((idx[:, 0::2] | idx[:, 1::2] << 4).tobytes())
    x, y = at
    return struct.pack('<6BhH', cls, x, y, w, h, 0,
                       max(-32768, min(32767, round(depth * 256))),
                       len(data)) + data


def draw(job):
    """A (race, slot, model)'s file bytes for its motions, as a main
    hand of battle kind holds them; None for a part the game lacks. A
    motion is its name in the file, its frames and, when the game calls
    it something else, the game's name.
    """
    game, image, race, slot, model, motions, kind = job
    args = sprite_nds.parse_args([game, '--race', str(race), '--look',
                                  '1,0,0,0,0,0,0,0,0', '--image', image])
    args.kind = kind
    if kind == RIDE:
        args.kind = None
        args.size = list(mount_nds.CANVAS)
        if slot == PROP:
            return job, draw_prop(args, mount_nds.bird_layers(args, race))
        args.character = mount_nds.Rider
    elif kind == MOUNT:
        args.kind = None
        args.size = list(mount_nds.CANVAS)
        if slot == PROP:
            row = dict(zip(('set', 'turn', 'level', 'size'), motions))
            return job, draw_prop(args, mount_nds.mount_layers(
                args, race, model, row))
    elif str(kind).startswith(EMOTE):
        args.kind = None
    elif kind == SHEATHE:
        args.kind = None
        args.character = functools.partial(sprite_nds.Character, armed=True)
    elif kind == WORK:
        args.kind = None
        args.size = list(mount_nds.CANVAS)
        if slot == PROP:
            return job, draw_prop(args,
                                  work_nds.rod_layers(args, race, model))
    parts, heads, hides = [], [], 0
    for name, count, *game_name in motions:
        if kind == MOUNT:
            args.character = mount_nds.rider_for(*game_name[1:])
        try:
            views, frames, ms = views_of(args, slot, model,
                                         (game_name or [name])[0], count)
        except SystemExit:
            parts.append(({}, [], 0))
            heads.append((name, 0, 0))
            continue
        layers = gearsprites_nds.slot_layers(views, slot)
        if kind == SHEATHE:
            layers = hung(args, views, frames, slot, layers)
        eyes = []
        if slot == FACE:
            eyes = sprite_nds.eye_spots(views.ch, args, frames, views.full)
        parts.append((layers, eyes, len(frames)))
        heads.append((name, len(frames), ms))
        for h in views.ch.hides.get(xifiles.SLOTS[slot], []):
            for c in gearsprites_nds.char3ds.HIDES.get(h, ()):
                hides |= 1 << c
    # The client reads a piece of class 2 as a seat, so a gear layer of
    # that class is not stored.
    parts = [({c: v for c, v in layers.items() if c != mount_nds.SEAT_CLASS},
              eyes, count) for layers, eyes, count in parts]
    return job, pack(args, parts, heads, hides, slot == FACE)


def draw_group(group):
    """draw() of each job of one part, or its (job, SHORT) when the PC
    ran out of memory for it. One worker draws them all, as it loads the
    part once."""
    out = []
    for job in group:
        try:
            out.append(draw(job))
        except MemoryError:
            out.append((job, SHORT))
    return group, out


def grouped(jobs):
    """Jobs one after another for the same part, as lists of at most
    GROUP."""
    out = []
    for _, same in itertools.groupby(jobs, lambda job: job[2:5]):
        same = list(same)
        out += [same[i:i + GROUP] for i in range(0, len(same), GROUP)]
    return out


def in_front(centres, basis, ahead, weapon, body):
    """Whether a weapon is nearer than the body where the two overlap on
    the screen. Only there does the order show: a staff across the back
    seen from behind and to one side reaches past the body's middle at
    both ends, yet covers the back between them. With no overlap, the
    middle depths decide.
    """
    near = centres @ ahead
    screen = np.stack([centres @ basis[0], centres @ basis[1]], 1)
    mine, theirs = np.nonzero(weapon)[0], np.nonzero(body)[0]
    apart = np.linalg.norm(screen[mine, None] - screen[None, theirs], axis=2)
    votes = [near[w] < np.median(near[theirs[row < OVERLAP]])
             for w, row in zip(mine, apart) if row.min() < OVERLAP]
    if votes:
        return np.mean(votes) > 0.5
    return np.median(near[weapon]) < np.median(near[body])


def bare_views(args, frames):
    """The reference body with no weapon, every class drawn. It does not
    change with the weapon, so one serves a race's motion.
    """
    key = (args.race, args.motion, tuple(frames))
    if key not in BARE:
        look = gearsprites_nds.reference_of([1] + [0] * 8)
        BARE[key] = gearsprites_nds.Views(args, look, frames)
    return BARE[key]


def against_body(views, bare, v, slot):
    """For each small pixel of view v: whether the whole body hides the
    weapon there, and whether the weapon lies over the body. The weapon's
    render keeps only the class 0 parts, so the head and hair are not in
    it: a blade behind the head would show through them.
    """
    k = views.k
    _, z, ids = views.full[v]
    _, body_z, body_ids = bare.full[v]
    h, w = ids.shape[0] // k, ids.shape[1] // k

    def count(a):
        return a[:h * k, :w * k].reshape(h, k, w, k).sum(axis=(1, 3))

    def least(a, on):
        a = np.where(on, a, np.inf)[:h * k, :w * k]
        return a.reshape(h, k, w, k).min(axis=(1, 3))

    mine = (ids >= 0) & (views.ch.slot[np.maximum(ids, 0)] == slot)
    body = body_ids >= 0
    nearer = mine & (~body | (z < body_z))
    over = count(mine & body & (z < body_z))
    samples, seen = count(mine), count(nearer)
    hidden = seen * 2 < samples
    above = (over > 0) & (over * 2 >= seen)
    # an outline pixel holds no weapon sample: it goes with the weapon's
    # depth beside it
    arm_z = least(z, mine)
    near = np.full((h, w), np.inf)
    for dy, dx in ((1, 0), (-1, 0), (0, 1), (0, -1)):
        near = np.minimum(near, np.roll(arm_z, (dy, dx), axis=(0, 1)))
    behind = least(body_z, body)
    edge = (samples == 0) & np.isfinite(behind)
    hidden |= edge & (near >= behind)
    above |= edge & (near < behind)
    return hidden, above


def hung(args, views, frames, slot, layers):
    """A sheathed weapon's layers. A median depth would sort the weapon
    among the body's own layers, and as the camera looks down it mostly
    measures height: a staff on the back then went under a robe.

    The pixels over the body are a layer of FRONT_CLASS in front of it,
    since the weapon's render already cut them where the body is nearer.
    The rest goes wholly behind the body or wholly in front, as the
    weapon lies, so a bigger robe than the reference covers it or not.
    """
    basis = sprite_nds.camera_basis(args.pitch, args.turn)
    ahead = basis[2] * (1.0, 0.0, 1.0)
    weapon = views.ch.slot == slot
    body = (views.ch.cls == 0) & ~weapon
    if not weapon.any() or not body.any():
        return layers
    sides = []
    for facing in sprite_nds.DRAWN:
        for f in frames:
            tris, _ = views.ch.corners(f,
                                       sprite_nds.facing_yaw(facing, basis))
            front = in_front(tris.mean(axis=1), basis, ahead, weapon, body)
            sides.append(mount_nds.BEFORE if front else mount_nds.BEHIND)
    out = {c: (list(images), [None if d is None else s
                              for d, s in zip(depths, sides)])
           for c, (images, depths) in layers.items()}
    bare = bare_views(args, frames)
    fronts, front_depths = [], []
    for v in range(len(sides)):
        hidden, above = against_body(views, bare, v, slot)
        front = np.zeros_like(next(iter(out.values()))[0][v])
        for images, _ in out.values():
            img = images[v]
            solid = img[..., 3] == 255
            mine = solid & above & ~hidden
            front[mine] = img[mine]
            images[v] = img.copy()
            images[v][solid & (hidden | above)] = 0
        fronts.append(front)
        front_depths.append(mount_nds.BEFORE if (front[..., 3] == 255).any()
                            else None)
    if any(d is not None for d in front_depths):
        out[FRONT_CLASS] = (fronts, front_depths)
    return out


def draw_prop(args, layers):
    """The file of a chocobo's or a rod's layers."""
    parts, heads = [], []
    for name, whole, front, count, ms, *seats in layers:
        views = len(whole)
        classes = {0: (whole, [mount_nds.BEHIND] * views),
                   1: (front, [mount_nds.BEFORE] * views)}
        if seats:
            classes[mount_nds.SEAT_CLASS] = (seats[0], [0.0] * views)
        parts.append((classes, [], count))
        heads.append((name, count, ms))
    return pack(args, parts, heads, 0, False)


def pack(args, parts, heads, hides, face):
    """A file's bytes: parts has each motion's layers by class, eye spots
    and frame count, heads its name, frame count and cycle. None when no
    motion has a frame.
    """
    # one palette over every motion, class, facing and frame
    flat = [img for layers, _, _ in parts
            for c, (images, _) in layers.items()
            if c != mount_nds.SEAT_CLASS for img in images]
    painted = face and any(any(e) for _, e, _ in parts)
    kept = sprite_nds.painted_colours([v for _, e, _ in parts for v in e])
    cut = iter(sprite_nds.quantize(
        [sprite_nds.saturate(i, args.saturation) for i in flat],
        args.colors - painted * kept) if flat else [])
    colours = {}
    views_out = []
    w = args.size[0]
    left = npcpack_nds.FEET[0] - w // 2
    top = npcpack_nds.FEET[1] - (args.size[1] - args.feet)
    for layers, eyes, count in parts:
        done = {}
        for c, (images, depths) in layers.items():
            if c == mount_nds.SEAT_CLASS:
                done[c] = (images, depths)
                continue
            images = [next(cut) for _ in images]
            if painted:
                sprite_nds.paint_eyes(images, eyes)
            done[c] = (images, depths)
        # Views go facing by facing; the file goes frame by frame
        for f in range(count):
            for d in range(len(sprite_nds.DRAWN)):
                v = d * count + f
                pieces = []
                for c, (images, depths) in sorted(done.items()):
                    if c == mount_nds.SEAT_CLASS:
                        dx, dy = (max(-127, min(127, n)) +
                                  mount_nds.SEAT_BIAS for n in images[v])
                        pieces.append(struct.pack('<6BhH', c, dx, dy, 0, 0,
                                                  0, 0, 0))
                        continue
                    cropped = gearsprites_nds.crop(images[v])
                    if cropped is None or depths[v] is None:
                        continue
                    img, (x, y) = cropped
                    pieces.append(piece_bytes(c, img, (left + x, top + y),
                                              depths[v], colours))
                views_out.append(bytes([len(pieces)]) + b''.join(pieces))
    pal = [0] * 16
    for (r, g, b), i in colours.items():
        pal[i] = r | g << 5 | b << 10
    if not any(count for _, count, _ in heads):
        return None
    out = b'XNG2' + struct.pack('<BxH16H', len(heads), hides, *pal)
    for name, count, ms in heads:
        out += name.encode('ascii').ljust(4, b'\0')
        out += struct.pack('<BxH', count, ms)
    at = len(out) + 4 * (len(views_out) + 1)
    for v in views_out:
        out += struct.pack('<I', at)
        at += len(v)
    out += struct.pack('<I', at)
    return out + b''.join(views_out)


def default_jobs():
    """Workers the free memory holds, at least 1 and at most the CPU
    threads."""
    return freemem.jobs(WORKER_MB, os.cpu_count() or 1)


def main():
    ap = argparse.ArgumentParser(
        description=__doc__.split('\n', maxsplit=1)[0])
    ap.add_argument('game')
    ap.add_argument('looks')
    ap.add_argument('out')
    ap.add_argument('--image', default=xifiles.IMAGE)
    ap.add_argument('--jobs', type=int,
                    help='processes drawing at once (default: as many as '
                    'the free memory holds, up to the CPU threads)')
    ap.add_argument('--battle', action='store_true',
                    help='draw the battle motions, a file a weapon kind')
    ap.add_argument('--shot', action='store_true',
                    help='draw the ranged shot, a file a weapon class')
    ap.add_argument('--ride', action='store_true',
                    help='draw the riders and their chocobos')
    ap.add_argument('--work', action='store_true',
                    help='draw crafting, fishing and the rods')
    ap.add_argument('--emote', action='store_true',
                    help='draw the emotes')
    ap.add_argument('--mount', action='store_true',
                    help='draw the riders and mounts other than the '
                    'chocobo')
    ap.add_argument('--sheathed', action='store_true',
                    help='draw the main and off-hand weapons out of battle')
    args = ap.parse_args()
    todo = []
    kinds_of = {}
    classes_of = {}
    parts = needed(args.looks)
    if args.ride:
        todo = [(race, PROP, 0, (), RIDE, '.r')
                for race in sorted({race for race, _, _ in parts})]
        todo += [(race, slot, model, mount_nds.RIDER, RIDE, '.r')
                 for race, slot, model in parts if slot not in WEAPONS]
        parts = []
    if args.mount:
        rows, variants = mount_nds.load_plan(
            os.path.join(args.out, 'mount_plan.json'), args.game,
            args.image)
        races = {race for race, _, _ in parts}
        rows = {r: m for r, m in rows.items() if r in races}
        for race, by_mount in rows.items():
            tab = bytearray([mount_nds.NO_VARIANT] * mounts3ds.MOUNTS_COUNT)
            for mount, row in by_mount.items():
                tab[mount] = row['variant']
            os.makedirs(os.path.join(args.out, 'g', str(race)),
                        exist_ok=True)
            with open(os.path.join(args.out, 'g', str(race), 'mount.tab'),
                      'wb') as f:
                f.write(tab)
        todo = [(race, PROP, mount,
                 (row['set'], row['turn'], row['level'], row['size']),
                 MOUNT, '.r')
                for race, by_mount in rows.items()
                for mount, row in by_mount.items()]
        todo += [(race, slot, model,
                  tuple((f'v{n:02d}', 1, f'{s}hi', turn, level)
                        for n, (s, turn, level) in enumerate(variants[race])),
                  MOUNT, '.m')
                 for race, slot, model in parts if slot not in WEAPONS]
        parts = []
    if args.emote:
        todo = [(race, slot, model, ((name, EMOTE_FRAMES),), f'{EMOTE}{n}',
                 f'.e{n}')
                for race, slot, model in parts if slot not in WEAPONS
                for n, name in enumerate(EMOTE_NAMES)]
        parts = []
    if args.work:
        files = xifiles.Files(args.game)
        todo = [(race, PROP, model, (), WORK, '.w')
                for race in sorted({race for race, _, _ in parts})
                for model in range(mounts3ds.ROD_BLOCK)
                if work_nds.rod_path(files, race, model)]
        todo += [(race, slot, model, work_nds.WORK, WORK, '.w')
                 for race, slot, model in parts if slot not in WEAPONS]
        parts = []
    if args.sheathed:
        todo = [(race, slot, model, SHEATHED, SHEATHE, '')
                for race, slot, model in parts
                if slot in (MAIN, SUB) and model]
        parts = []
    for race, slot, model in parts:
        if args.shot:
            if slot in (MAIN, SUB):
                continue
            if race not in classes_of:
                classes_of[race] = shot_classes(
                    xifiles.Files(args.game), xifiles.Client(args.image),
                    race)
            classes = classes_of[race]
            if slot == RANGED:
                own = [c for c in classes[model:model + 1] if c]
            else:
                own = list(SHOTS)
            todo += [(race, slot, model,
                      tuple((n, count, game) for (n, count), game in
                            zip(SHOT, SHOTS[c])), c, f'.s{c}')
                     for c in own]
            continue
        if not args.battle:
            if slot not in WEAPONS:
                todo.append((race, slot, model, STILL, None, ''))
            continue
        if slot == RANGED:
            continue
        if slot == MAIN:
            if race not in kinds_of:
                kinds_of[race] = gear3ds.battle_kinds(
                    xifiles.Files(args.game), xifiles.Client(args.image),
                    race)
            kinds = kinds_of[race]
            own = [kinds[model]] if model < len(kinds) else []
        else:
            own = ONE_HANDED if slot == SUB else KINDS
        todo += [(race, slot, model, BATTLE, k, f'.k{k}') for k in own]
    for race, classes in classes_of.items():
        os.makedirs(os.path.join(args.out, 'g', str(race)), exist_ok=True)
        with open(os.path.join(args.out, 'g', str(race), 'shot.tab'),
                  'wb') as f:
            f.write(classes)
    jobs = [(args.game, args.image, race, slot, model, motions, kind)
            for race, slot, model, motions, kind, tail in todo
            if not os.path.exists(path_of(args.out, race, slot, model,
                                          tail))]
    tails = {(r, s, m, k): t for r, s, m, _, k, t in todo}
    made = 0
    if args.jobs is None:
        args.jobs = default_jobs()
        print(f'{args.jobs} worker(s), from {freemem.free_mb()} MB free',
              flush=True)
    done, short = 0, []

    def save(job, data):
        nonlocal done, made
        _, _, race, slot, model, _, kind = job
        path = path_of(args.out, race, slot, model,
                       tails[(race, slot, model, kind)])
        os.makedirs(os.path.dirname(path), exist_ok=True)
        # an empty file says the part is not in the game
        with open(path, 'wb') as f:
            f.write(data or b'')
        made += bool(data)
        done += 1
        print(f'{done}/{len(jobs)}: race {race} slot {slot} '
              f'model {model} kind {kind}, '
              f'{len(data) if data else 0} bytes', flush=True)

    def got(_, files):
        for job, data in files:
            if data == SHORT:
                short.append(job)
            else:
                save(job, data)

    left, suspects = grouped(jobs), []
    while left:
        left, lost = draw_round(left, args.jobs, got)
        suspects += lost
    # other programs can take the memory the workers were counted from
    if short:
        print(f'{len(short)} part(s) ran out of memory, drawn again one '
              'at a time', flush=True)
    for job in short:
        save(*draw(job))
    suspects = [job for group in suspects for job in group]
    if suspects:
        print(f'{len(suspects)} part(s) were being drawn when a worker '
              'died or hung, drawn again one at a time', flush=True)
    skipped = 0
    for job in suspects:
        _, lost = draw_round([[job]], 1, got)
        skipped += len(lost)
    if skipped:
        print(f'{skipped} part(s) killed or hung their worker and were '
              'left out; run again to retry them', flush=True)
    print(f'{args.out}: {made} of {len(jobs)} layers drawn')


def draw_round(jobs, workers, got, work=draw_group):
    """Draws jobs on workers, calling got(*work(job)) for each, until done
    or until a worker dies or no part comes back for HUNG seconds.
    Returns the jobs not yet sent and those that were out then.

    multiprocessing.Pool waits forever for a part whose worker died, and
    the GPU driver can take a worker down. Only a few parts are out at
    once, so the ones lost with a worker are few enough to redo alone.
    """
    queue = iter(jobs)
    out = {}
    try:
        with concurrent.futures.ProcessPoolExecutor(
                workers, max_tasks_per_child=500) as pool:
            for job in itertools.islice(queue, 2 * workers):
                out[pool.submit(work, job)] = job
            while out:
                done, _ = concurrent.futures.wait(
                    out, HUNG, concurrent.futures.FIRST_COMPLETED)
                if not done:
                    for worker in multiprocessing.active_children():
                        worker.terminate()
                    raise concurrent.futures.process.BrokenProcessPool
                for future in done:
                    got(*future.result())
                    del out[future]
                    job = next(queue, None)
                    if job is not None:
                        out[pool.submit(work, job)] = job
    except concurrent.futures.process.BrokenProcessPool:
        return list(queue), list(out.values())
    return [], []


def path_of(out, race, slot, model, tail):
    folder = 'e' if tail.startswith('.e') else 'g'
    return os.path.join(out, folder, str(race), str(slot),
                        f'{model}{tail}.bin')


if __name__ == '__main__':
    sys.exit(main())
