"""The chocobo and its rider for the NDS client's sprites.

tools/gearpack_nds.py --ride draws with these. A rider is the race's gear
layers in its chocobo motions, which seat it where the chocobo stands.
The chocobo is one more layer file a race, in two pieces: the whole bird
far behind the rider, and the pixels of it that are in front of the
rider's reference outfit, in front of everything.
"""
import copy
import os
import sys

import numpy as np

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import gear3ds  # noqa: E402  pylint: disable=wrong-import-position
import gearsprites_nds  # noqa: E402  pylint: disable=wrong-import-position
import monster_nds  # noqa: E402  pylint: disable=wrong-import-position
import mounts3ds  # noqa: E402  pylint: disable=wrong-import-position
import npcpack_nds  # noqa: E402  pylint: disable=wrong-import-position
import sprite_nds  # noqa: E402  pylint: disable=wrong-import-position
import xifiles  # noqa: E402  pylint: disable=wrong-import-position

# each motion: its name in the file, frames, the rider's and the bird's
MOTIONS = (('idl', 1, 'qhi', 'chi'), ('wlk', 8, 'qlk', 'wlk'),
           ('run', 8, 'qun', 'run'))
# the rider's motions, as gearpack_nds.draw() takes them
RIDER = tuple((name, count, rider) for name, count, rider, _ in MOTIONS)
# rider and bird need the whole 64 x 64
CANVAS = [64, 64]
# depths, in yalms, that put a piece behind or before every other one
BEHIND, BEFORE = 100.0, -100.0


class Rider(sprite_nds.Character):
    """A character on a chocobo. Its drawn size (sprite_nds.size_for) is
    scaled about its seat, the rider's point mounts3ds.SIT, so a small or
    big one stays on a chocobo of the game's size.
    """

    def __init__(self, game, image, race, look, motion, profile=None,
                 kind=None):
        self.grow, self.seat = 1.0, None
        super().__init__(game, image, race, look, motion, profile, kind)
        files, client = xifiles.Files(game), xifiles.Client(image)
        base = gear3ds.read(files.path(client.race_files[race]))
        self.seat = mounts3ds.points_of(base)[mounts3ds.SIT]
        # longer or shorter legs move the seat, not the feet on the ground
        if self.scales:
            self.lift = self._seat_at(
                super().bones(0, 0.0, {}))[1] - self._seat_at(
                    super().bones(0, 0.0))[1]
        self.grow, self.size = self.size, 1.0

    def _seat_at(self, mats):
        bone, offset = self.seat
        return (np.r_[offset, 1.0] @ mats[bone])[:3]

    def bones(self, frame, yaw, scales=None):
        mats = super().bones(frame, yaw, scales)
        if self.seat is None:
            return mats
        about = np.diag([self.grow] * 3 + [1.0])
        about[3, :3] = self._seat_at(mats) * (1.0 - self.grow)
        return mats @ about


def front_mask(prop, rider, k):
    """The small pixels where a prop is nearer than the character in more
    samples than the character shows in.
    """
    _, prop_z, prop_ids = prop
    _, rider_z, rider_ids = rider
    on_prop, on_rider = prop_ids >= 0, rider_ids >= 0
    over = on_prop & on_rider & (prop_z < rider_z)
    seen = on_rider & ~over
    h, w = over.shape[0] // k, over.shape[1] // k
    count = [m[:h * k, :w * k].reshape(h, k, w, k).sum((1, 3))
             for m in (over, seen)]
    return count[0] > count[1]


def bird_size(files, client, data, race):
    """How much larger than its file the game draws the chocobo (data)
    under a race's rider. Its info chunk has a percentage for each rider
    size, and the race file's info says which the race takes.
    """
    group = mounts3ds.info_of(
        gear3ds.read(files.path(client.race_files[race])))[13]
    return mounts3ds.info_of(data)[10 + group] / 100


def bird_layers(args, race):
    """The chocobo for a race's riders: for each motion (name, images of
    the whole bird, images of its front, frames, cycle in ms), the images
    facing by facing as sprite_nds.render_full gives them.

    args are sprite_nds's, on a CANVAS.
    """
    files = xifiles.Files(args.game)
    data = gear3ds.read(files.path(mounts3ds.CHOCOBO))
    bird = monster_nds.Model(data)
    bird.size = bird_size(files, xifiles.Client(args.image), data, race)
    look = gearsprites_nds.reference_of([1] + [0] * 8)
    profile = sprite_nds.profile_of(args.proportions, race)
    # one bird for every race, so a rider drawn narrower does not thin it
    wide = sprite_nds.profile_of(args.proportions, 0).get('width', 1.0)
    out = []
    for name, count, rider_motion, bird_motion in MOTIONS:
        if bird.use(bird_motion) is None:
            raise SystemExit(f'the chocobo lacks {bird_motion}')
        rider = Rider(args.game, args.image, race, look, rider_motion,
                      profile)
        count = min(count, rider.frames)
        phases = [i / count for i in range(count)]
        widened = copy.copy(bird)
        widened.width = wide
        birds = sprite_nds.render_full(
            widened, args,
            [round(p * bird.motion['frames']) for p in phases])
        riders = sprite_nds.render_full(
            rider, args, [round(p * rider.frames) for p in phases])
        whole = [sprite_nds.inner_lines(widened, f, args.supersample)
                 for f in birds]
        front = []
        for img, b, r in zip(whole, birds, riders):
            img = img.copy()
            img[~front_mask(b, r, args.supersample)] = 0
            front.append(img)
        rate = bird.motion['speed'] * npcpack_nds.TICKS
        out.append((name, whole, front, count,
                    round(bird.motion['frames'] / rate * 1000)))
    return out
