"""The DS map's moving leaves: which instances of a zone dump are door
leaves and lifts, found as tools/zone3ds.py finds them, and doors.bin,
which platforms/nds/source/doors.c turns and moves. tools/mesh_nds.py
keeps their triangles out of mesh.bin and makes their lists.

doors.bin, little-endian:
  "XNDR", version (u16, 1), how many leaves (u16)
  then 32 bytes a leaf: its tag (4 bytes: "_..." a door, "@up" or "@dn"
  a lift), its hinge (3 x s32, 1/256 yalm, the game's coordinates), its
  turn (s32: 1 or -1 for a door, a lift's trip down in 1/256 yalm), its
  reach (u16, the farthest it gets from its hinge, 1/16 yalm), its cost
  (u16, as a mesh.bin group's), where its list starts (u32, from the
  file's start) and the list's bytes (u32)
  then the lists, each as a mesh.bin group's, its vertices in yalms from
  the hinge
"""
import collections
import os
import struct
import sys

import collision3ds
import xifiles
import zone3ds

# the longest side of the smallest leaf that moves: the smaller ones are
# switches and gizmos, which stay in the map
LEAF_LEAST = 1.0

# hinge in yalms; turn is 1 or -1, or a lift's trip in yalms
Leaf = collections.namedtuple('Leaf', 'tag hinge turn instances')


def find(game, image, zone, dump):
    """The zone's leaves that move, each with its instances in the dump."""
    xifiles.IMAGE = image
    path = collision3ds.zone_file(xifiles.Files(game), zone)
    if not path or not os.path.exists(path):
        sys.exit(f'{game}: no file for zone {zone}')
    leaves = zone3ds.door_leaves(game, zone)
    if not leaves:
        return []
    with open(dump, 'rb') as f:
        _, _, vbs, instances = zone3ds.read_dump(f.read())
    picked = zone3ds.leaf_instances(instances, vbs, leaves)
    merged = {}
    for k, matches in picked.items():
        for _, _, keyed in matches:
            for key, runs in keyed.items():
                merged.setdefault(k, {}).setdefault(key, []).extend(runs)
    turns = zone3ds.leaf_turns(merged, leaves)
    found = []
    for k in sorted(merged):
        if max(zone3ds.sides(merged[k])) < LEAF_LEAST:
            continue
        tag, x, y, z, _ = leaves[k]
        if tag[:1] == b'@':
            lift = zone3ds.lift_entry(zone, x, y, z)
            if not lift:
                continue
            tag, y, turn = lift
            x, z = zone3ds.middle(merged[k])
        else:
            turn = turns[k]
        found.append(Leaf(tag, (x, y, z), turn, [m[1] for m in picked[k]]))
    return found


def write(out, leaves):
    """Writes out/doors.bin from (leaf, reach, cost, list) of each."""
    head = struct.pack('<4sHH', b'XNDR', 1, len(leaves))
    at = len(head) + 32 * len(leaves)
    rows, bodies = [], []
    for leaf, reach, cost, words in leaves:
        lift = leaf.tag[:1] == b'@'
        rows.append(struct.pack(
            '<4s4iHHII', leaf.tag, *(int(round(v * 256)) for v in leaf.hinge),
            int(round(leaf.turn * 256)) if lift else int(leaf.turn),
            min(reach, 0xFFFF), min(cost, 0xFFFF), at, len(words)))
        bodies.append(words)
        at += len(words)
    with open(os.path.join(out, 'doors.bin'), 'wb') as f:
        f.write(head + b''.join(rows) + b''.join(bodies))
    print(f'{out}/doors.bin: {len(leaves)} leaves', flush=True)
