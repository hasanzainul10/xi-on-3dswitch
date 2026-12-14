"""Packs a zone's NPCs and their sprites for the NDS client.

  py -3.12 tools/npcpack_nds.py <game folder> <npc_list.sql> <zone>
      <map folder> <out folder> [--image <FFXiMain>] [--shared <folder>]

Takes each NPC of LandSandBoat's npc_list.sql in the zone whose Look is
a character's (it starts 01 00: face, race, then eight 16-bit slots) and
draws it with tools/sprite_nds.py, standing, walking and running. NPCs
with the same race and Look share a sprite. Other NPCs (monsters,
objects) are left out for now. After the NPCs' sprites come eight more,
one for each race in plain clothes (PLAYER_LOOK), which the client draws
players with until it can put their gear together. Online, the client
finds the sprite of each NPC the server shows by its race and Look.

<out>/npcs.bin, little-endian:
  "XNN2", how many NPCs and sprites (u16 each), then each sprite's race
  (u8, a pad byte) and Look (9 x u16: face, then the eight slots), then
  each NPC: its place
  (3 x s32, 1/256 yalm), the facing it is drawn with (u8, an index of
  sprite_nds.DIRECTIONS, from its rotation and the map's camera), a pad
  byte, its sprite (u16), its name (24 bytes, NUL padded)

With --shared, the sprites go in that folder for every zone to use, as
<race>/<face, 2 hex digits><the eight slots, 4 hex digits each>.bin,
and one already there is not drawn again. The client looks for a
zone's s<n>.bin first, then the shared one.

<out>/s<n>.bin, a sprite: "XNS2", how many motions (u8, 3 pad bytes),
  16 colours (BGR555; 0 is see-through), then for each of MOTIONS: its
  frames (u8, 0 when the sprite lacks it, a pad byte) and how long one
  cycle takes at its own speed (u16, ms). Then where each picture
  starts (u32 from the file's start), motion by motion, frame by frame,
  facing by facing (the five of sprite_nds.DRAWN), and where the last
  ends. Each picture is LZ11: 64 x 64 4-bit colour indexes, row by row,
  the left pixel of each byte low. The other three facings are the
  drawn ones mirrored. The feet are at (32, 56).
"""
import argparse
import json
import math
import multiprocessing
import os
import re
import struct
import sys

import numpy as np

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import lz11  # noqa: E402  pylint: disable=wrong-import-position
import sprite_nds  # noqa: E402  pylint: disable=wrong-import-position
import xifiles  # noqa: E402  pylint: disable=wrong-import-position

ROW = re.compile(r"INSERT INTO `npc_list` VALUES \((\d+),'([^']*)','[^']*',"
                 r'(\d+),([-\d.]+),([-\d.]+),([-\d.]+),.*?,'
                 r'0x([0-9A-Fa-f]{40}),')
SIZE = 64
# face 1, no head gear, the starting body, hands, legs and feet, unarmed
PLAYER_LOOK = (1, 0x1000, 0x2008, 0x3008, 0x4008, 0x5008, 0x6000, 0x7000, 0)
FEET = (32, 56)
# the motions a sprite may have, in the client's order, and how many
# frames each is cut into
MOTIONS = (('idl', 1), ('wlk', 8), ('run', 8))
MOVING = ('idl', 'wlk', 'run')
# motion frames a second at speed 1, as the game plays them
TICKS = 30


def npcs_of(sql, zone):
    """(name, rotation, place, race, Look) of the zone's character NPCs."""
    out = []
    with open(sql, encoding='utf-8', errors='replace') as f:
        for line in f:
            m = ROW.match(line)
            if not m or int(m.group(1)) >> 12 != 0x1000 + zone:
                continue
            look = bytes.fromhex(m.group(7))
            place = [float(m.group(i)) for i in (4, 5, 6)]
            if look[:2] != b'\x01\x00' or not any(place):
                continue
            race = look[3]
            if not (1 <= race <= xifiles.RACES or race in xifiles.CHILDREN):
                continue
            slots = [int.from_bytes(look[4 + 2 * i:6 + 2 * i], 'little')
                     for i in range(8)]
            out.append((m.group(2), int(m.group(3)), place, race,
                        (look[2],) + tuple(slots)))
    return out


def facing_of(rotation, info):
    """The drawn facing nearest a rotation (0 to 255, 0 east, as the
    game's yaw), on the map's screen.
    """
    right = np.array(info['right'])
    forward = np.array(info['forward'])
    ahead = np.array([forward[0], 0.0, forward[2]])
    ahead /= np.linalg.norm(ahead)
    yaw = rotation / 256 * 2 * math.pi
    v = np.array([math.cos(yaw), 0.0, -math.sin(yaw)])
    sx, sy = v @ right, v @ ahead

    def score(facing):
        x, y = sprite_nds.SCREEN[sprite_nds.MIRRORS.get(facing, facing)]
        if facing in sprite_nds.MIRRORS:
            x = -x
        return (x * sx + y * sy) / math.hypot(x, y)
    return sprite_nds.DIRECTIONS.index(max(sprite_nds.DIRECTIONS, key=score))


def motion_views(ch, args, count):
    """A motion's pictures, frame by frame and facing by facing, their
    eye spots, and how many frames.
    """
    count = max(1, min(count, ch.frames))
    frames = [round(i * ch.frames / count) for i in range(count)]
    full = sprite_nds.render_full(ch, args, frames)
    drawn = sprite_nds.render(ch, args, full)
    spots = sprite_nds.eye_spots(ch, args, frames, full)
    # render_full goes facing by facing
    order = [d * count + f for f in range(count)
             for d in range(len(sprite_nds.DRAWN))]
    return [drawn[i] for i in order], [spots[i] for i in order], count


def draw(job):
    """A sprite's file bytes for a race, Look and motions."""
    game, image, race, look, motions = job
    args = sprite_nds.parse_args([game, '--race', str(race), '--look',
                                  ','.join(map(str, look)), '--image', image])
    profile = sprite_nds.profile_of(args.proportions, race)
    drawn, spots, heads = [], [], []
    for name, count in MOTIONS:
        if name not in motions:
            heads.append((0, 0))
            continue
        ch = sprite_nds.Character(game, image, race, list(look), name,
                                  profile)
        views, eyes, count = motion_views(ch, args, count)
        drawn += views
        spots += eyes
        cycle = ch.frames / (ch.motion['speed'] * TICKS)
        heads.append((count, round(cycle * 1000)))
    drawn = sprite_nds.finish(drawn, args, spots)
    colours = {}
    pictures = []
    w, h = args.size
    x0, y0 = FEET[0] - w // 2, FEET[1] - (h - args.feet)
    for img in drawn:
        idx = np.zeros((SIZE, SIZE), np.uint8)
        for y, x in zip(*np.nonzero(img[..., 3] == 255)):
            key = tuple(int(c) >> 3 for c in img[y, x, :3])
            if key not in colours:
                colours[key] = min(len(colours) + 1, 15)
            idx[y0 + y, x0 + x] = colours[key]
        pictures.append(lz11.compress(
            (idx[:, 0::2] | idx[:, 1::2] << 4).tobytes()))
    pal = [0] * 16
    for (r, g, b), i in colours.items():
        pal[i] = r | g << 5 | b << 10
    out = b'XNS2' + struct.pack('<B3x16H', len(MOTIONS), *pal)
    for count, ms in heads:
        out += struct.pack('<BxH', count, ms)
    at = len(out) + 4 * (len(pictures) + 1)
    for p in pictures:
        out += struct.pack('<I', at)
        at += len(p)
    out += struct.pack('<I', at)
    return out + b''.join(pictures)


def shared_name(race, look):
    """A race and Look's file in the shared folder."""
    return os.path.join(str(race), f'{look[0] & 0xff:02x}' +
                        ''.join(f'{v:04x}' for v in look[1:]) + '.bin')


def write_sprites(args, sprites):
    """Draws sprites (race, Look) into the zone's folder, or the shared
    one with --shared, leaving out those already there."""
    paths = [os.path.join(args.shared, shared_name(race, look))
             if args.shared else os.path.join(args.out, f's{i}.bin')
             for i, (race, look) in enumerate(sprites)]
    todo = [i for i, path in enumerate(paths)
            if not args.shared or not os.path.exists(path)]
    jobs = [(args.game, args.image, *sprites[i], MOVING) for i in todo]
    with multiprocessing.Pool(args.jobs) as pool:
        for n, data in enumerate(pool.imap(draw, jobs)):
            path = paths[todo[n]]
            os.makedirs(os.path.dirname(path), exist_ok=True)
            # another zone's build may write the same sprite
            part = f'{path}.{os.getpid()}'
            with open(part, 'wb') as f:
                f.write(data)
            os.replace(part, path)
            print(f'sprite {n + 1}/{len(jobs)}', flush=True)


def main():
    ap = argparse.ArgumentParser(
        description=__doc__.split('\n', maxsplit=1)[0])
    ap.add_argument('game')
    ap.add_argument('sql')
    ap.add_argument('zone', type=int)
    ap.add_argument('map')
    ap.add_argument('out')
    ap.add_argument('--image', default=xifiles.IMAGE)
    ap.add_argument('--jobs', type=int, default=os.cpu_count())
    ap.add_argument('--shared')
    args = ap.parse_args()
    with open(os.path.join(args.map, 'map.json'), encoding='utf-8') as f:
        info = json.load(f)
    npcs = npcs_of(args.sql, args.zone)
    kinds = sorted({(race, look) for _, _, _, race, look in npcs})
    os.makedirs(args.out, exist_ok=True)
    players = [(race, PLAYER_LOOK) for race in range(1, xifiles.RACES + 1)]
    write_sprites(args, kinds + players)
    out = b'XNN2' + struct.pack('<2H', len(npcs), len(kinds + players))
    for race, look in kinds + players:
        out += struct.pack('<Bx9H', race, *look)
    for name, rotation, place, race, look in npcs:
        out += struct.pack('<3i', *(round(v * 256) for v in place))
        out += struct.pack('<BBH', facing_of(rotation, info), 0,
                           kinds.index((race, look)))
        out += name.encode('ascii', 'replace')[:23].ljust(24, b'\0')
    with open(os.path.join(args.out, 'npcs.bin'), 'wb') as f:
        f.write(out)
    print(f'{args.out}: {len(npcs)} NPCs, {len(kinds)} sprites')


if __name__ == '__main__':
    sys.exit(main())
