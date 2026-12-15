"""The chocobo and its rider for the NDS client's sprites.

tools/gearpack_nds.py --ride draws with these. A rider is the race's gear
layers in its chocobo motions, which seat it where the chocobo stands.
The chocobo is one more layer file a race, in two pieces: the whole bird
far behind the rider, and the pixels of it that are in front of the
rider's reference outfit, in front of everything.
"""
import copy
import json
import math
import os
import sys

import numpy as np

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import gear3ds  # noqa: E402  pylint: disable=wrong-import-position
import gpu_raster  # noqa: E402  pylint: disable=wrong-import-position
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


# The other mounts. A mount keeps the sprite's 64 x 64 box, so a big one
# is drawn at the largest of these fractions of its size that fits, and its
# rider at the same one.
LEVELS = (1.0, 0.7, 0.5, 0.35)
# riders turn on a mount in steps of this
TURN_STEP = math.pi / 8
MOUNT_MOTIONS = (('idl', 1, 'chi'), ('wlk', 8, 'wlk'), ('run', 8, 'run'))
# a piece of this class draws nothing: its x and y, less SEAT_BIAS, are
# where the rider's sprite goes from where it was drawn
SEAT_CLASS, SEAT_BIAS = 2, 128
# how far from the feet a sprite may reach, in pixels, to the side and
# up; below the feet it may reach as far as args.feet
REACH = 30, 54
# the variant of a rider (its pose set, turn and level) a race's mount
# has, by mount; this byte in g/<race>/mount.tab when it has none
NO_VARIANT = 255


class Turned(Rider):
    """A rider as it sits on a mount: in a pose set's motion, turned on
    the seat and drawn at a level (LEVELS) of its size.
    """
    turn, level = 0.0, 1.0

    def __init__(self, *args, **kwargs):
        super().__init__(*args, **kwargs)
        self.grow *= self.level

    def bones(self, frame, yaw, scales=None):
        return super().bones(frame, yaw + self.turn, scales)

    def seat_at(self, yaw):
        """Where the rider's seat point is, before it is moved onto a
        mount's.
        """
        return self._seat_at(self.bones(0, yaw))


def rider_for(turn, level):
    """The Turned class for a variant's turn and level index."""
    return type('Turned', (Turned,), {'turn': turn,
                                      'level': LEVELS[level]})


def _point(ch, frame, yaw, spot):
    bone, offset = spot
    return (np.r_[offset, 1.0] @ ch.bones(frame, yaw)[bone])[:3]


def _plan_args(game, image):
    args = sprite_nds.parse_args([game, '--race', '1', '--look',
                                  '1,0,0,0,0,0,0,0,0', '--image', image])
    args.size = list(CANVAS)
    return args


def plan(game, image):
    """How each race rides each mount: {race: {mount: row}} with a row's
    set, turn (a multiple of TURN_STEP), level (an index of LEVELS) and
    size, and {race: [(set, turn, level), ...]} the variants the race's
    riders are drawn in, by their number.
    """
    args = _plan_args(game, image)
    files, client = xifiles.Files(game), xifiles.Client(image)
    basis = sprite_nds.camera_basis(args.pitch, args.turn)
    right, up = basis[0], basis[1]
    yaws = [sprite_nds.facing_yaw(f, basis) for f in sprite_nds.DRAWN]
    look = gearsprites_nds.reference_of([1] + [0] * 8)
    rows, variants = {}, {}
    for race in range(1, 9):
        profile = sprite_nds.profile_of(args.proportions, race)
        riders, rows[race] = {}, {}
        for mount in range(1, mounts3ds.MOUNTS_COUNT):
            path = files.path(mounts3ds.MOUNTS + mount)
            if not path or not os.path.exists(path):
                continue
            data = gear3ds.read(path)
            s, seat, _, _, turn, size = mounts3ds.seats(
                files, client, data)[race - 1]
            if s == mounts3ds.NONE:
                continue
            turn = round(turn / TURN_STEP) % 16 * TURN_STEP
            if (s, turn) not in riders:
                riders[s, turn] = rider_for(turn, 0)(
                    game, image, race, look, f'{s}hi', profile)
            rider = riders[s, turn]
            beast = monster_nds.Model(data)
            top = [0.0, 0.0, 0.0]
            for _, _, name in MOUNT_MOTIONS:
                beast.use(name)
                count = beast.motion['frames']
                for f in range(0, count, max(1, count // 4)):
                    for yaw in yaws:
                        tris, _ = beast.corners(f, yaw)
                        spot = _point(beast, f, yaw, seat) * size
                        r_tris, _ = rider.corners(0, yaw)
                        sit = rider.seat_at(yaw)
                        r_tris = r_tris - sit + spot
                        for pts in (tris.reshape(-1, 3) * size,
                                    r_tris.reshape(-1, 3)):
                            top[0] = max(top[0], np.abs(pts @ right).max())
                            top[1] = max(top[1], (pts @ up).max())
                            top[2] = max(top[2], -(pts @ up).min())
            fit = min(REACH[0] / (args.scale * max(top[0], 1e-6)),
                      REACH[1] / (args.scale * max(top[1], 1e-6)),
                      args.feet / (args.scale * max(top[2], 1e-6)))
            level = next((i for i, v in enumerate(LEVELS) if v <= fit),
                         len(LEVELS) - 1)
            rows[race][mount] = {'set': s, 'turn': turn, 'level': level,
                                 'size': size}
        variants[race] = sorted({(r['set'], r['turn'], r['level'])
                                 for r in rows[race].values()})
        for r in rows[race].values():
            r['variant'] = variants[race].index((r['set'], r['turn'],
                                                 r['level']))
    return rows, variants


def load_plan(path, game, image):
    """plan(), kept in the file at path because it takes minutes."""
    if not os.path.exists(path):
        rows, variants = plan(game, image)
        os.makedirs(os.path.dirname(path), exist_ok=True)
        with open(path + '.tmp', 'w', encoding='utf-8') as f:
            json.dump({'rows': rows, 'variants': variants}, f)
        os.replace(path + '.tmp', path)
    with open(path, encoding='utf-8') as f:
        got = json.load(f)
    rows = {int(r): {int(m): v for m, v in ms.items()}
            for r, ms in got['rows'].items()}
    return rows, {int(r): [tuple(v) for v in vs]
                  for r, vs in got['variants'].items()}


def mount_layers(args, race, mount, row):
    """A mount for a race's riders: for each motion (name, images of the
    whole mount, images of its front, frames, cycle in ms, where the
    rider's sprite goes), the images facing by facing as
    sprite_nds.render_full gives them. row is the mount's in plan().

    The rider's sprite is drawn with its seat point where the rider's
    reference outfit's is, so it goes by the offset from there to the
    mount's seat, in pixels, for each of the images.
    """
    files, client = xifiles.Files(args.game), xifiles.Client(args.image)
    data = gear3ds.read(files.path(mounts3ds.MOUNTS + mount))
    _, seat, _, _, _, _ = mounts3ds.seats(files, client, data)[race - 1]
    beast = monster_nds.Model(data)
    look = gearsprites_nds.reference_of([1] + [0] * 8)
    profile = sprite_nds.profile_of(args.proportions, race)
    rider = rider_for(row['turn'], row['level'])(
        args.game, args.image, race, look, f"{row['set']}hi", profile)
    level = LEVELS[row['level']]
    wide = sprite_nds.profile_of(args.proportions, 0).get('width', 1.0)
    basis = sprite_nds.camera_basis(args.pitch, args.turn)
    right, up = basis[0], basis[1]
    k = args.supersample
    w, h = args.size
    origin = (w * k / 2, (h - args.feet) * k)

    def raster(ch, tris, normals, width):
        across = (tris @ right)[..., None] * right
        tris = tris + across * (width - 1.0)
        return gpu_raster.rasterize(ch, (tris, normals), (w * k, h * k),
                                    origin, args.scale * k, basis,
                                    args.light, sprite_nds.STEPS)

    out = []
    for name, count, motion in MOUNT_MOTIONS:
        if beast.use(motion) is None:
            raise SystemExit(f'mount {mount} lacks {motion}')
        frames = beast.motion['frames']
        held = [round(i / count * frames) for i in range(count)]
        whole, front, offsets = [], [], []
        for facing in sprite_nds.DRAWN:
            yaw = sprite_nds.facing_yaw(facing, basis)
            sit = rider.seat_at(yaw)
            r_tris, r_normals = rider.corners(0, yaw)
            for f in held:
                tris, normals = beast.corners(f, yaw)
                at = _point(beast, f, yaw, seat) * row['size'] * level
                tris = tris * row['size'] * level
                # the sprites' own widening moves the seat's x on screen
                put = at - sit
                put = put + ((at @ right * wide / rider.width -
                              sit @ right) - put @ right) * right
                b = raster(beast, tris, normals, wide)
                r = raster(rider, r_tris + put, r_normals, rider.width)
                img = sprite_nds.inner_lines(beast, b, k)
                whole.append(img)
                img = img.copy()
                img[~front_mask(b, r, k)] = 0
                front.append(img)
                dx = (at @ right * wide - sit @ right * rider.width)
                dy = -(at @ up - sit @ up)
                offsets.append((round(dx * args.scale),
                                round(dy * args.scale)))
        rate = beast.motion['speed'] * npcpack_nds.TICKS
        out.append((name, whole, front, count, round(frames / rate * 1000),
                    offsets))
    return out
