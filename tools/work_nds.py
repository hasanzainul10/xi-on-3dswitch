"""Crafting and fishing, for the NDS client's sprites.

tools/gearpack_nds.py --work draws with these. A worker is the race's gear
layers in the synthesis motions (rx0 kneeling, rx1 while it lasts, rx2
getting up) and the fishing ones (fh0 to fhd). A fishing rod is a model
of its own (tools/mounts3ds.py), so it is one more layer file a race and
rod, in two pieces: the whole rod far behind the angler, and the pixels
of it that are in front of the angler's reference outfit, in front of
everything. The canvas is the characters', so a long cast leaves it.
"""
import os
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import gear3ds  # noqa: E402  pylint: disable=wrong-import-position
import gearsprites_nds  # noqa: E402  pylint: disable=wrong-import-position
import monster_nds  # noqa: E402  pylint: disable=wrong-import-position
import mount_nds  # noqa: E402  pylint: disable=wrong-import-position
import mounts3ds  # noqa: E402  pylint: disable=wrong-import-position
import npcpack_nds  # noqa: E402  pylint: disable=wrong-import-position
import sprite_nds  # noqa: E402  pylint: disable=wrong-import-position
import xidat  # noqa: E402  pylint: disable=wrong-import-position
import xifiles  # noqa: E402  pylint: disable=wrong-import-position

CRAFT = (('rx0', 3), ('rx1', 4), ('rx2', 3))
# the cast, the wait, the catch, held after it, the rod and the line
# breaking, a monster, giving up, held after the rod breaks, and the fight
FISH = (('fh0', 4), ('fh1', 2), ('fh3', 4), ('fh4', 3), ('fh5', 3),
        ('fh6', 3), ('fh7', 4), ('fh9', 2), ('fha', 2), ('fhb', 4),
        ('fhc', 2), ('fhd', 2))
WORK = CRAFT + FISH


def rod_path(files, race, model):
    """The file of a race's rod of a Look's ranged model, or None when
    that model is no rod.
    """
    if not 0 < model < mounts3ds.ROD_BLOCK:
        return None
    path = files.path(mounts3ds.ROD + mounts3ds.ROD_BLOCK *
                      gear3ds.ROD_GROUP[race] + model)
    if not path or not os.path.exists(path):
        return None
    data = gear3ds.read(path)
    rod = any(typ == 0x29 and name == mounts3ds.ROD_SKELETON
              for _, name, typ, _ in xidat.chunks(data))
    return path if rod else None


def rod_layers(args, race, model):
    """A rod for a race's anglers: for each fishing motion (name, images
    of the whole rod, images of its front, frames, cycle in ms), the
    images facing by facing as sprite_nds.render_full gives them.

    args are sprite_nds's, on the characters' canvas.
    """
    files = xifiles.Files(args.game)
    path = rod_path(files, race, model)
    if not path:
        raise SystemExit(f'ranged model {model} is no rod')
    rod = monster_nds.Model(gear3ds.read(path))
    look = gearsprites_nds.reference_of([1] + [0] * 8)
    profile = sprite_nds.profile_of(args.proportions, race)
    out = []
    for name, count in FISH:
        if rod.use(name) is None:
            raise SystemExit(f'the rod lacks {name}')
        angler = sprite_nds.Character(args.game, args.image, race, look,
                                      name, profile)
        count = min(count, angler.frames)
        phases = [i / count for i in range(count)]
        held = [round(i * angler.frames / count) for i in range(count)]
        rod.size, rod.width = angler.size, angler.width
        rods = sprite_nds.render_full(
            rod, args, [round(p * rod.motion['frames']) for p in phases])
        anglers = sprite_nds.render_full(angler, args, held)
        whole = [sprite_nds.inner_lines(rod, f, args.supersample)
                 for f in rods]
        front = []
        for img, prop, body in zip(whole, rods, anglers):
            img = img.copy()
            img[~mount_nds.front_mask(prop, body, args.supersample)] = 0
            front.append(img)
        ms = angler.frames / (angler.motion['speed'] * npcpack_nds.TICKS)
        out.append((name, whole, front, count, round(ms * 1000)))
    return out
