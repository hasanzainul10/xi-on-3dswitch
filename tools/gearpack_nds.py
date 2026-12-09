"""Packs gear layers for the NDS client, which puts players together
from them.

  py -3.12 tools/gearpack_nds.py <game folder> <looks file> <out folder>
      [--image <FFXiMain>] [--jobs N]

<looks file> has a line a character: its race, face, and head, body,
hands, legs and feet models (the low 12 bits of each Look word), as
numbers with spaces between. Lines starting with # are left out. Each
race, slot and model the lines name is drawn once, by
tools/gearsprites_nds.py's rule: the slot's model on a race with every
other armour slot empty, keeping the pixels where the model is in
front, split by material class. Weapons show only in battle, which the
client does not draw yet, so they are left out.

<out>/g/<race>/<slot>/<model>.bin, little-endian, a slot 0 (the face)
to 5 (the feet):
  "XNG1", how many motions (u8, a pad byte), the classes this model hides
  on the others (u16, a bit each), 16 colours (BGR555; 0 is unused),
  then for each of tools/npcpack_nds.py's MOTIONS: its frames (u8, a
  pad byte) and how long one cycle takes (u16, ms). Then where each
  view starts (u32 from the file's start), motion by motion, frame by
  frame, facing by facing (the five of sprite_nds.DRAWN), and where the
  last ends. A view is how many pieces it has (u8), then each piece:
  its class (u8), its box on the 64 x 64 canvas (x, y, w, h: u8 each),
  a pad byte, its depth (s16, 1/256 yalm, larger is farther), its
  pixels' length (u16), and its pixels: LZ11 of 4-bit colour indexes,
  row by row, each row a whole number of bytes, the left pixel low.
  The feet are at (32, 56), as in the NPC sprites.

Layers are made from your own game files. Keep them on your own device.
"""
import argparse
import multiprocessing
import os
import struct
import sys

import numpy as np

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import gearsprites_nds  # noqa: E402  pylint: disable=wrong-import-position
import lz11  # noqa: E402  pylint: disable=wrong-import-position
import npcpack_nds  # noqa: E402  pylint: disable=wrong-import-position
import sprite_nds  # noqa: E402  pylint: disable=wrong-import-position
import xifiles  # noqa: E402  pylint: disable=wrong-import-position

SLOTS = range(6)
FACE = 0


def needed(path):
    """The (race, slot, model) the looks file names, sorted."""
    out = set()
    with open(path, encoding='utf-8') as f:
        for line in f:
            if not line.strip() or line.lstrip().startswith('#'):
                continue
            race, *models = (int(w, 0) for w in line.split())
            for slot, model in zip(SLOTS, models):
                out.add((race, slot, model & 0xfff))
    return sorted(out)


def views_of(args, race, slot, model, motion, count):
    """A slot's layers in one motion: gearsprites_nds.Views and the
    frames drawn, and the cycle's length in ms.
    """
    look = gearsprites_nds.reference_of([1] + [0] * 8)
    look[slot] = model if slot == FACE else slot << 12 | model
    args.motion = motion
    ch = sprite_nds.Character(args.game, args.image, race, look, motion)
    count = max(1, min(count, ch.frames))
    frames = [round(i * ch.frames / count) for i in range(count)]
    views = gearsprites_nds.Views(args, look, frames, slot)
    ms = round(ch.frames / (ch.motion['speed'] * npcpack_nds.TICKS) * 1000)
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
    """A (race, slot, model)'s file bytes."""
    game, image, race, slot, model = job
    args = sprite_nds.parse_args([game, '--race', str(race), '--look',
                                  '1,0,0,0,0,0,0,0,0', '--image', image])
    parts, heads, hides = [], [], 0
    for name, count in npcpack_nds.MOTIONS:
        views, frames, ms = views_of(args, race, slot, model, name, count)
        layers = gearsprites_nds.slot_layers(views, slot)
        eyes = []
        if slot == FACE:
            eyes = sprite_nds.eye_spots(views.ch, args, frames, views.full)
        parts.append((layers, eyes, len(frames)))
        heads.append((len(frames), ms))
        for h in views.ch.hides.get(xifiles.SLOTS[slot], []):
            for c in gearsprites_nds.char3ds.HIDES.get(h, ()):
                hides |= 1 << c
    # one palette over every motion, class, facing and frame
    flat = [img for layers, _, _ in parts
            for images, _ in layers.values() for img in images]
    painted = slot == FACE and any(any(e) for _, e, _ in parts)
    cut = iter(sprite_nds.quantize(
        [sprite_nds.saturate(i, args.saturation) for i in flat],
        args.colors - painted * sprite_nds.EYE_COLOURS) if flat else [])
    colours = {}
    views_out = []
    w = args.size[0]
    left = npcpack_nds.FEET[0] - w // 2
    top = npcpack_nds.FEET[1] - (args.size[1] - args.feet)
    for layers, eyes, count in parts:
        done = {}
        for c, (images, depths) in layers.items():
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
    out = b'XNG1' + struct.pack('<BxH16H', len(heads), hides, *pal)
    for count, ms in heads:
        out += struct.pack('<BxH', count, ms)
    at = len(out) + 4 * (len(views_out) + 1)
    for v in views_out:
        out += struct.pack('<I', at)
        at += len(v)
    out += struct.pack('<I', at)
    return job, out + b''.join(views_out)


def main():
    ap = argparse.ArgumentParser(
        description=__doc__.split('\n', maxsplit=1)[0])
    ap.add_argument('game')
    ap.add_argument('looks')
    ap.add_argument('out')
    ap.add_argument('--image', default=xifiles.IMAGE)
    ap.add_argument('--jobs', type=int, default=os.cpu_count())
    args = ap.parse_args()
    jobs = [(args.game, args.image, race, slot, model)
            for race, slot, model in needed(args.looks)
            if not os.path.exists(os.path.join(
                args.out, 'g', str(race), str(slot), f'{model}.bin'))]
    with multiprocessing.Pool(args.jobs) as pool:
        for n, (job, data) in enumerate(pool.imap_unordered(draw, jobs)):
            _, _, race, slot, model = job
            folder = os.path.join(args.out, 'g', str(race), str(slot))
            os.makedirs(folder, exist_ok=True)
            with open(os.path.join(folder, f'{model}.bin'), 'wb') as f:
                f.write(data)
            print(f'{n + 1}/{len(jobs)}: race {race} slot {slot} '
                  f'model {model}, {len(data)} bytes', flush=True)
    print(f'{args.out}: {len(jobs)} layers drawn')


if __name__ == '__main__':
    sys.exit(main())
