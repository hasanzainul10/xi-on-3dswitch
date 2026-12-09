"""Packs a zone's NPCs and their sprites for the NDS client.

  py -3.12 tools/npcpack_nds.py <game folder> <npc_list.sql> <zone>
      <map folder> <out folder> [--image <FFXiMain>]

Takes each NPC of LandSandBoat's npc_list.sql in the zone whose Look is
a character's (it starts 01 00: face, race, then eight 16-bit slots) and
draws it with tools/sprite_nds.py, idle, first frame. NPCs with the same
race and Look share a sprite. Other NPCs (monsters, objects) are left
out for now. After the NPCs' sprites come eight more, one for each race
in plain clothes (PLAYER_LOOK), which the client draws players with
until it can put their gear together.

<out>/npcs.bin, little-endian:
  "XNN1", how many NPCs and NPC sprites (u16 each), then each NPC: its place
  (3 x s32, 1/256 yalm), the facing it is drawn with (u8, an index of
  sprite_nds.DIRECTIONS, from its rotation and the map's camera), a pad
  byte, its sprite (u16), its name (24 bytes, NUL padded)

<out>/s<n>.bin, LZ11: a sprite: 16 colours (BGR555; 0 is see-through),
  then the five drawn facings (sprite_nds.DRAWN) as 64 x 64 bytes of
  colour indexes each. The other three are the drawn ones mirrored. The
  feet are at (32, 56).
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
            if not 1 <= race <= xifiles.RACES:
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


def draw(job):
    """A sprite's file bytes for a race and Look."""
    game, image, race, look = job
    args = sprite_nds.parse_args([game, '--race', str(race), '--look',
                                  ','.join(map(str, look)), '--image', image])
    ch = sprite_nds.Character(game, image, race, list(look), 'idl',
                              sprite_nds.profile_of(args.proportions, race))
    full = sprite_nds.render_full(ch, args, [0])
    drawn = sprite_nds.finish(sprite_nds.render(ch, args, full), args,
                              sprite_nds.eye_spots(ch, args, [0], full))
    colours = {}
    frames = []
    w, h = args.size
    for img in drawn:
        idx = np.zeros((SIZE, SIZE), np.uint8)
        x0, y0 = FEET[0] - w // 2, FEET[1] - (h - args.feet)
        for y, x in zip(*np.nonzero(img[..., 3] == 255)):
            key = tuple(int(c) >> 3 for c in img[y, x, :3])
            if key not in colours:
                colours[key] = min(len(colours) + 1, 15)
            idx[y0 + y, x0 + x] = colours[key]
        frames.append(idx)
    pal = [0] * 16
    for (r, g, b), i in colours.items():
        pal[i] = r | g << 5 | b << 10
    return lz11.compress(struct.pack('<16H', *pal) +
                         b''.join(f.tobytes() for f in frames))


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
    args = ap.parse_args()
    with open(os.path.join(args.map, 'map.json'), encoding='utf-8') as f:
        info = json.load(f)
    npcs = npcs_of(args.sql, args.zone)
    kinds = sorted({(race, look) for _, _, _, race, look in npcs})
    os.makedirs(args.out, exist_ok=True)
    players = [(race, PLAYER_LOOK) for race in range(1, xifiles.RACES + 1)]
    jobs = [(args.game, args.image, race, look)
            for race, look in kinds + players]
    with multiprocessing.Pool(args.jobs) as pool:
        for i, data in enumerate(pool.imap(draw, jobs)):
            with open(os.path.join(args.out, f's{i}.bin'), 'wb') as f:
                f.write(data)
            print(f'sprite {i + 1}/{len(jobs)}', flush=True)
    out = b'XNN1' + struct.pack('<2H', len(npcs), len(kinds))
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
