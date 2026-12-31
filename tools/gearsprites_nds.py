"""Gear layers for the NDS client's sprites, and a check that they put a
character back together.

  py -3.12 tools/gearsprites_nds.py <game folder> --race 1 \\
      --look 0x3,0x1040,0x2040,0x3040,0x4040,0x5040,0x6161,0x7021,0 \\
      [--motion wlk] [--frames 2] [--out <folder>]
      (and tools/sprite_nds.py's camera and style options)

FFXI has thousands of gear models, so the client cannot have a sprite
for every Look. It draws a character from layers instead: one for each
slot's model, put down far to near, as Diablo II does with its armour
parts.

A slot's layer is what can be seen of its model on a reference outfit:
the same race, face and weapons, with every armour slot at model 0. The
whole outfit is drawn with the model in place, and the layer keeps the
pixels where the model's own triangles are in front. Each layer is also
split by material class, as a mesh's hide byte names them
(tools/char3ds.py HIDES), so a helmet that hides the hair just leaves
the face's hair layer out.

Each layer keeps, for each facing and frame, the middle depth of its
visible pixels, and layers are put down far to near by it, so a sword
goes behind the body when the character faces away. The depth comes
from the layer's own drawing, so a slot that is empty on the reference
outfit still has one.

Each layer gets its own --colors palette over all its facings and
frames, and is cut to its bounding box. Its place is kept as an offset
on the canvas, as Ragnarok Online and MapleStory place gear on the body.
Layers that come out the same are written once. The outline is drawn
after the layers are put together, so it goes round the whole character.

Each small pixel belongs to the layer that covers most of it, so the
layers of one drawing fit back together exactly. What can differ is
only what the reference outfit changes.

The check: the Look is also drawn for itself and split by the same
rule, and the layers put together are compared with that, before
colours are cut. A pixel differs in shape
if one of them is empty where the other is not, and in colour if their
colours are far apart. --limit is the share of the character's pixels
that may differ.

Out, in the --out folder:
  layers/<race>/<slot>/<model>/<motion>/<facing>_<frame>_c<class>.png
  manifest.json   each layer's file, offset and depth, the hide bytes
  check.png       whole, put together, and the differing pixels (red)
                  for each drawn facing and frame

Layers are made from your own game files. Keep them on your own device.
"""
import hashlib
import json
import os
import sys

import numpy as np
from PIL import Image

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import char3ds  # noqa: E402  pylint: disable=wrong-import-position
import sprite_nds  # noqa: E402  pylint: disable=wrong-import-position
import xifiles  # noqa: E402  pylint: disable=wrong-import-position

ARMOUR = range(1, 6)
FACE = xifiles.SLOTS.index('face')
# colours this far apart (summed over r, g, b) count as different
COLOUR_LIMIT = 60


def reference_of(look):
    """The Look with every armour slot at model 0."""
    return [(i << 12) if i in ARMOUR else w for i, w in enumerate(look)]


def with_slot(look, slot, word):
    out = list(look)
    out[slot] = word
    return out


def keep_tris(ch, keep):
    """Leave only the kept triangles in a Character."""
    corners = np.repeat(keep, 3)
    for name in ('a', 'b', 'na', 'nb', 'uv', 'ba', 'bb'):
        setattr(ch, name, getattr(ch, name)[corners])
    for name in ('slot', 'tex', 'cls'):
        setattr(ch, name, getattr(ch, name)[keep])


def character_of(args, look):
    """The character Views draws a Look with: args.race in args.motion,
    in its proportions."""
    return getattr(args, 'character', sprite_nds.Character)(
        args.game, args.image, args.race, look, args.motion,
        sprite_nds.profile_of(args.proportions, args.race),
        getattr(args, 'kind', None))


class Views:
    """A Look drawn from every drawn facing at the chosen frames. With
    only (a slot), the other slots keep just their class 0 triangles,
    which no hide byte hides, so a part the Look may hide does not cut
    holes in the slot's layer. args.character, if set, is the
    sprite_nds.Character subclass to draw with. ch, if given, is the
    character already made by character_of(), which is changed here.
    """

    def __init__(self, args, look, frames, only=None, ch=None):
        self.ch = ch or character_of(args, look)
        if only is not None:
            keep_tris(self.ch, (self.ch.slot == only) | (self.ch.cls == 0))
        self.full = sprite_nds.render_full(self.ch, args, frames)
        self.k = args.supersample
        self.split = {}

    def mask(self, view, slot, cls=None):
        """The full-size pixels where the slot's triangles (of a class)
        are in front.
        """
        ids = self.full[view][2]
        hit = ids >= 0
        tri = np.where(hit, ids, 0)
        out = hit & (self.ch.slot[tri] == slot)
        if cls is not None:
            out &= self.ch.cls[tri] == cls
        return out

    def owners(self, view):
        """For each small pixel: the layer (slot * 16 + class) with the
        most of its samples, and whether the whole sprite is solid there.
        """
        if view not in self.split:
            self.split[view] = self.count_layers(view)
        return self.split[view][:2]

    def count_layers(self, view):
        """owners(), the box of samples anything is drawn in, each
        one's layer, that box in small pixels and, for each layer and
        small pixel of it, how many samples it has there and their
        colours' sum. One bincount over all the samples counts every
        layer at once.
        """
        img, _, ids = self.full[view]
        k = self.k
        high, wide = ids.shape[0] // k, ids.shape[1] // k
        # only the small pixels something is drawn in are counted
        rows = np.nonzero((ids[:high * k] >= 0).any(axis=1))[0]
        cols = np.nonzero((ids[:, :wide * k] >= 0).any(axis=0))[0]
        y0, x0, h, w = 0, 0, 1, 1
        if rows.size and cols.size:
            y0, x0 = int(rows[0]) // k, int(cols[0]) // k
            h, w = int(rows[-1]) // k + 1 - y0, int(cols[-1]) // k + 1 - x0
        box = np.s_[y0 * k:(y0 + h) * k, x0 * k:(x0 + w) * k]
        img, ids = img[box], ids[box]
        tri = np.where(ids >= 0, ids, 0)
        key = np.where(ids >= 0, self.ch.slot[tri] * 16 +
                       self.ch.cls[tri], -1)
        keys = np.unique(key[key >= 0])
        small = key[:h * k, :w * k]
        on_key = small >= 0
        # each sample's bin: its layer's place in keys, then its pixel
        pixel = (np.arange(h * k)[:, None] // k * w +
                 np.arange(w * k)[None, :] // k)
        bins = (np.searchsorted(keys, small) * (h * w) + pixel)[on_key]
        size = len(keys) * h * w

        def per_layer(weights=None, where=None):
            b, wt = bins, weights
            if where is not None:
                b = b[where]
                wt = None if wt is None else wt[where]
            return np.bincount(b, wt, size).reshape((len(keys), h, w))

        counts = per_layer()
        rgb = img[:h * k, :w * k, :3][on_key].astype(np.float64)
        totals = np.stack([per_layer(rgb[:, c]) for c in range(3)], -1)
        owner = keys[np.argmax(counts, axis=0)] if len(keys) else \
            np.full((h, w), -1)
        # sprite_nds.shrink's opaque pixels, without its colours
        alpha = img[:h * k, :w * k, 3].reshape(h, k, w, k) / 255.0
        solid = alpha.mean(axis=(1, 3)) >= 0.5
        # a protected part takes a pixel it covers enough of, as
        # sprite_nds.keep_parts does for a whole sprite
        kept = sprite_nds.find_protected(self.ch)
        if kept.any():
            on = ((ids >= 0) & kept[tri])[:h * k, :w * k]
            held = per_layer(where=on[on_key])
            take = on.reshape(h, k, w, k).mean(axis=(1, 3)) >= \
                sprite_nds.PROTECT_COVER
            owner = np.where(take, keys[np.argmax(held, axis=0)], owner)
            solid |= take
        small = np.s_[y0:y0 + h, x0:x0 + w]
        whole = np.full((high, wide), -1, owner.dtype)
        whole[small] = owner
        filled = np.zeros((high, wide), bool)
        filled[small] = solid
        return whole, filled, box, key, small, keys, counts, totals

    def layer(self, view, slot, cls):
        """A layer's small sprite: the pixels it owns, in the mean
        colour of its own samples there. The layers of one view fit
        together into the whole sprite exactly.
        """
        self.owners(view)
        owner, solid, _, _, box, keys, counts, totals = self.split[view]
        q = slot * 16 + cls
        h, w = owner.shape
        out = np.zeros((h, w, 4), np.uint8)
        at = np.searchsorted(keys, q)
        if at < len(keys) and keys[at] == q:
            count, total = counts[at], totals[at]
            keep = solid[box] & (owner[box] == q) & (count > 0)
            out[box][keep, :3] = np.clip(total[keep] / count[keep, None],
                                         0, 255)
            out[box][keep, 3] = 255
        k = self.k
        if slot in sprite_nds.WEAPON_SLOTS:
            arm = (self.ch.slot == slot) & (self.ch.cls == cls)
            take, colour, ring, ring_colour = sprite_nds.weapon_pixels(
                self.full[view], k, arm)
            out[take, :3] = np.clip(colour[take], 0, 255)
            out[ring, :3] = np.clip(ring_colour[ring], 0, 255)
            out[take | ring, 3] = 255
        return out

    def classes(self, slot):
        return sorted(set(self.ch.cls[self.ch.slot == slot].tolist()))

    def depth(self, view, slot, cls):
        """The middle depth of a layer's visible pixels; None if none."""
        self.owners(view)
        _, _, box, key, *_ = self.split[view]
        z = self.full[view][1][box][key == slot * 16 + cls]
        return float(np.median(z)) if z.size else None

    def whole(self, view):
        return sprite_nds.shrink(self.full[view][0], self.k)


def slot_layers(views, slot):
    """{class: ([image per view], [depth per view])} for one slot of a
    drawn Look.
    """
    each = range(len(views.full))
    return {c: ([views.layer(v, slot, c) for v in each],
                [views.depth(v, slot, c) for v in each])
            for c in views.classes(slot)}


def hidden_by(hides):
    out = set()
    for bytes_ in hides.values():
        for h in bytes_:
            out |= set(char3ds.HIDES.get(h, ()))
    return out


def put_together(layers, hidden, view):
    """The layers of one view, far to near, hidden classes left out."""
    canvas = None
    found = sorted(((depths[view], slot, cls)
                    for slot, by_class in layers.items()
                    for cls, (_, depths) in by_class.items()
                    if cls not in hidden and depths[view] is not None),
                   reverse=True)
    for _, slot, cls in found:
        img = layers[slot][cls][0][view]
        if canvas is None:
            canvas = np.zeros_like(img)
        solid = img[..., 3] == 255
        canvas[solid] = img[solid]
    return canvas


def differ(a, b):
    """The pixels where two sprites differ, and the shares of the pixels
    either covers that differ in shape (one is empty) and in colour.
    """
    sa, sb = a[..., 3] == 255, b[..., 3] == 255
    far = np.abs(a[..., :3].astype(int) - b[..., :3].astype(int)).sum(-1)
    shape = sa != sb
    colour = sa & sb & (far > COLOUR_LIMIT)
    either = max((sa | sb).sum(), 1)
    return shape | colour, shape.sum() / either, colour.sum() / either


def crop(img):
    """The opaque box of a sprite and its top left corner; None if empty."""
    rows = np.nonzero((img[..., 3] == 255).any(axis=1))[0]
    cols = np.nonzero((img[..., 3] == 255).any(axis=0))[0]
    if not rows.size:
        return None
    y0, y1, x0, x1 = rows[0], rows[-1] + 1, cols[0], cols[-1] + 1
    return img[y0:y1, x0:x1], (int(x0), int(y0))


class Writer:
    """Layer files, written once for each distinct image."""

    def __init__(self, out):
        self.out = out
        self.seen = {}
        self.entries = []

    def add(self, key, img, depth):
        cut = crop(img)
        if cut is None:
            return
        part, at = cut
        digest = hashlib.sha1(part.tobytes() + bytes(part.shape[:2])).digest()
        if digest not in self.seen:
            path = '/'.join(str(k) for k in key[:-2]) + \
                f'/{key[-2]}_c{key[-1]}.png'
            full = os.path.join(self.out, 'layers', path)
            os.makedirs(os.path.dirname(full), exist_ok=True)
            Image.fromarray(part, 'RGBA').save(full)
            self.seen[digest] = 'layers/' + path
        self.entries.append({'id': '/'.join(str(k) for k in key),
                             'file': self.seen[digest], 'at': at,
                             'depth': round(depth, 2)})


def facing_depths(depths, count):
    """Every facing's depths, in DIRECTIONS order: a mirrored facing
    has the depths of the drawn one it mirrors.
    """
    by = {f: depths[i * count:(i + 1) * count]
          for i, f in enumerate(sprite_nds.DRAWN)}
    for facing, source in sprite_nds.MIRRORS.items():
        by[facing] = by[source]
    return [d for facing in sprite_nds.DIRECTIONS for d in by[facing]]


def run(args):
    count = max(1, args.frames)
    look = list(args.look)
    ref = reference_of(look)
    total = sprite_nds.Character(args.game, args.image, args.race, ref,
                                 args.motion).frames
    frames = [round(i * total / count) for i in range(count)]

    layers, hides = {}, {}
    eyes = []
    for slot, name in enumerate(xifiles.SLOTS):
        views = Views(args, with_slot(ref, slot, look[slot]), frames, slot)
        layers[slot] = slot_layers(views, slot)
        if slot == FACE:
            eyes = sprite_nds.eye_spots(views.ch, args, frames, views.full)
        hides[name] = views.ch.hides.get(name, [])
    # the Look drawn for itself, split by the same rule as the layers
    whole = Views(args, look, frames)
    own = {s: slot_layers(whole, s) for s in range(len(xifiles.SLOTS))}

    # the check, before the colours are cut
    hidden = hidden_by(hides)
    rows, shapes, colours = [], [], []
    for v in range(len(whole.full)):
        made = put_together(layers, hidden, v)
        plain = put_together(own, set(), v)
        diff, shape, colour = differ(made, plain)
        shapes.append(shape)
        colours.append(colour)
        red = np.zeros_like(made)
        red[diff] = (255, 0, 0, 255)
        rows.append([plain, made, red])

    # one palette per layer, over its classes, facings and frames
    for slot, by_class in layers.items():
        flat = [img for images, _ in by_class.values() for img in images]
        if not flat:
            continue
        # the face layer keeps colours for the eyes
        painted = slot == FACE and any(eyes)
        cut = iter(sprite_nds.quantize(
            [sprite_nds.saturate(i, args.saturation) for i in flat],
            args.colors - painted * sprite_nds.painted_colours(eyes)))
        for c, (images, depths) in by_class.items():
            images = [next(cut) for _ in images]
            if painted:
                sprite_nds.paint_eyes(images, eyes)
            by_class[c] = (images, depths)
    for v, row in enumerate(rows):
        made = put_together(layers, hidden, v)
        plain = sprite_nds.quantize(
            [sprite_nds.saturate(row[0], args.saturation)], args.colors)[0]
        row[0:2] = [sprite_nds.outline(plain), sprite_nds.outline(made)]

    os.makedirs(args.out, exist_ok=True)
    writer = Writer(args.out)
    word = {s: look[s] & 0xfff for s in range(len(look))}
    for slot, by_class in layers.items():
        for c, (images, depths) in by_class.items():
            for i, (img, depth) in enumerate(zip(
                    sprite_nds.all_facings(images, count),
                    facing_depths(depths, count))):
                if depth is None:
                    continue
                facing, f = divmod(i, count)
                writer.add((args.race, xifiles.SLOTS[slot], word[slot],
                            args.motion,
                            f'{sprite_nds.DIRECTIONS[facing]}_{f}', c), img,
                           depth)
    w, h = args.size
    manifest = {
        'race': args.race, 'look': [hex(x) for x in look],
        'motion': args.motion, 'frames': frames,
        'canvas': [w, h], 'feet': [w // 2, h - args.feet],
        'facings': list(sprite_nds.DIRECTIONS),
        'mirrored': sprite_nds.MIRRORS, 'hides': hides,
        'layers': writer.entries,
        'check': {'shape': [round(x, 4) for x in shapes],
                  'colour': [round(x, 4) for x in colours],
                  'limit': args.limit}}
    with open(os.path.join(args.out, 'manifest.json'), 'w',
              encoding='utf-8') as f:
        json.dump(manifest, f, indent=1)

    sheet = Image.new('RGBA', (w * 3, h * len(rows)), (152, 136, 152, 255))
    for r, row in enumerate(rows):
        for c, img in enumerate(row):
            sheet.alpha_composite(Image.fromarray(img, 'RGBA'),
                                  (c * w, r * h))
    sheet.resize((sheet.width * 3, sheet.height * 3), Image.NEAREST).save(
        os.path.join(args.out, 'check.png'))
    worst = max(a + b for a, b in zip(shapes, colours))
    print(f'{args.out}: {len(writer.entries)} layers, '
          f'{len(writer.seen)} files; hidden classes {sorted(hidden)}; '
          f'differing pixels, worst view: {worst:.1%} (shape '
          f'{max(shapes):.1%}, colour {max(colours):.1%})')
    return 0 if worst <= args.limit else 1


def main():
    argv = sys.argv[1:]
    limit = 0.10
    if '--limit' in argv:
        i = argv.index('--limit')
        limit = float(argv[i + 1])
        del argv[i:i + 2]
    args = sprite_nds.parse_args(argv)
    args.limit = limit
    if args.frames == 1:
        args.frames = 2
    return run(args)


if __name__ == '__main__':
    sys.exit(main())
