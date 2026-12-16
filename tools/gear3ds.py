"""Gear pieces and race files for the 3DS client, from the game's files.

  py -3.12 tools/gear3ds.py <game folder> --out <folder> [--race N]
      [--limit N] [--jobs N]

The console builds a character the server describes (its race and Look)
from these: a piece for each of its nine slots' files, and its race's
file. tools/char3ds.py builds whole characters on the PC instead; this
cuts that work at the file, so any Look can be put together later.

  <out>/gear/<number // 1000>/<number>.xg   a gear file's piece
  <out>/race/<race>.xr                      a race's skeleton and idle
  <out>/tables.bin                          the client's tables of files
  <out>/gear.pak                            every piece, in one file

The console reads gear.pak; the pieces' folder is kept so a run again
makes only the pieces not there yet.

A piece is the file's meshes in three versions (whole, and simplified to
40% and 15% of the triangles, tools/charlod.py), each in groups of at
most 28 bones, a batch for each texture and material class. The class
is kept because what a piece hides depends on the others: each piece
says which classes it hides (a mesh's hide byte, scene.c hide_set), and
the console leaves those out of the character's other pieces. A piece
also says which bones its vertices hang from: a weapon's, whose motion
elements with a scale are kept (tools/char3ds.py).

A race file is the skeleton, and the idle, the walk and the run, each in
layers as each bone's local rotation, offset and scale a frame: layer 0
from the race file, 1 from the one after, and 2 for the armed and for
the unarmed (tools/char3ds.py says how they were found for the idle;
wlk and run lie the same way). Each layer marks the bones it moves, and
whether with a scale that is not 1.

Pieces are made from your own game files. Keep them on your own console.

Piece layout ("XG3P0001"), little-endian 32-bit words:
  the classes it hides (bit n for class n), the bones it uses (4 words,
  bit n for bone n), textures, batches of each version (3 words), where
  the texture data starts, where the geometry starts, its bytes, then
  each texture: a hash of its texels, then as tools/zone3ds.py's
  each batch: texture, material class, flags (0x100: the same vertices
    and bones as the batch before), vertices, indices, vertex offset,
    index offset, bone slots, where its slots' bones start
  the texture data, and the geometry as tools/char3ds.py's.
Race layout ("XR3R0003"): bones, motions (3: idle, walk, run), layers
  (4), then the parents (a word a bone), the rest (10 floats a bone),
  and each motion: its frames, its speed (float), and each layer: its
  frames, a byte a bone (0 none, 1 moved, 2 moved with a scale; padded
  to 4), then for each bone it moves a track:
    a word of flags: 1 a rotation each frame, 2 an offset each frame,
      4 a scale each frame. A part without its flag is there once, as
      most bones only turn and many are still.
    the rotations, x, y, z, w each a 16-bit number times 32767
    the offsets, 3 floats each
    the scales, 3 floats each, none with the flag 8 (the scale is 1).
"""
import argparse
import concurrent.futures
import math
import os
import struct
import sys
import zlib

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import char3ds  # noqa: E402  pylint: disable=wrong-import-position
import xidat  # noqa: E402  pylint: disable=wrong-import-position
import xifiles  # noqa: E402  pylint: disable=wrong-import-position
import zone3ds  # noqa: E402  pylint: disable=wrong-import-position

# a motion's layers: the layer number, and which race file it is in
LAYERS = ((0, 0), (1, 1), (2, 3), (2, 4))
# the motions a character plays: standing, walking, running, then after
# the battle motions' places dying and dead, and after three more of them
# casting: its start, while it lasts, its end; then resting (the client's
# "si1" while status 33 lasts): kneeling, knelt, getting up
MOTIONS = ('idl', 'wlk', 'run')
LAST = ('ded', 'cor')
CAST = ('ma0', 'ma1', 'ma2')
REST = ('si0', 'si1', 'si2')
# logging out: kneeling with the hands together, held, getting up. The
# /kneel emote (kne, in the race's emote file EMOTES after its first)
# goes down and up again, so its halves are the first and the last; the
# hold is rs0 (in the file HOLD after), or the kneel's middle where a
# race has none.
EMOTES, HOLD = 2984, 2988
# Synthesis is the client's res0 (rx0 kneeling to it, rx1 while it
# lasts) and res2 (rx2, getting up, whatever the result), all in the
# race's first file. Fishing is the rod file's schedulers fsh0 to fsh9,
# which play fh0 to fhd; the race file keeps the cast, fh0. The rod files
# are one a skeleton, ROD_STEP apart, in ROD_GROUP's order.
CRAFT = ('rx0', 'rx1')
# a ranged shot: drawing the weapon, holding the aim and letting go, for
# guns and crossbows (gu), boomerangs and thrown things (na, whose two
# let go as na2 and na3) and bows (yu)
SHOOT = ('gu0', 'gu1', 'gu2', 'na0', 'na1', 'na2', 'na3', 'yu0', 'yu1',
         'yu2')
ROD, ROD_STEP = 38604, 96
ROD_GROUP = {1: 0, 2: 1, 3: 2, 4: 3, 5: 4, 6: 4, 7: 5, 8: 6}
CLASSES = 16
# The extra file's motions come from the race's files EXTRA after its
# first, each one's layers named with a digit after its 3 letters:
# emotes (2984 to 2991: bow, kne, che...), emotes while seated on the
# ground (2992, xe0 to xe6) and in a chair (3013, ce0 to ce6), /hurray by
# weapon (2993, ye0 to ye6), /toss, the dances and /bell. The cutscenes'
# mq* and the logout's rx* and rs0, which the race file has, are left
# out. Then come synthesis's end (rx2), the rod's motions (fh0 to fhd),
# the job emotes (job_emote) and the rider's (RIDE).
EXTRA = list(range(2984, 3001)) + [3013]
EXTRA_SKIP = ('rx', 'rs0', 'mq')
EXTRA_MAGIC = b'XR3E0001'
# A job emote is file JOB_EMOTES + (job - 1) // 2 after the race's
# first, scheduler em00 for an odd job and em01 for an even one.
JOB_EMOTES, JOBS = 3001, 22
# where a scheduler chunk's commands start, and the two the job emotes
# follow: play a motion, and run another scheduler of the file
SCHED_FIRST = 0x10
SCHED_PLAY, SCHED_CALL = 0x05, 0x03
# A rider's motions: on a chocobo from the file RIDE_CHOCOBO from the
# rod's (chi, wlk, run, mvb, and chh as the chocobo digs), kept as qhi,
# qlk, qun, qvb and qdg; on another mount from the file RIDE_MOUNT from
# it, sets 1 to 7 of hi, lk, un and vb (1hi to 7vb), as
# tools/mounts3ds.py picks them.
RIDE_CHOCOBO, RIDE_MOUNT = -1, 4
RIDE = (('chi', 'qhi'), ('wlk', 'qlk'), ('run', 'qun'), ('mvb', 'qvb'),
        ('chh', 'qdg'))
RIDE_SETS, RIDE_MOTIONS = 7, ('hi', 'lk', 'un', 'vb')


def read(path):
    with open(path, 'rb') as f:
        return f.read()


def skeleton_of(data):
    return next((xidat.read_sk2(data, at)
                 for at, _, typ, _ in xidat.chunks(data) if typ == 0x29),
                None)


def piece_tris(found):
    """Every triangle with its key, texture * CLASSES + class, and the
    textures' names: none left out, as hiding is the console's."""
    names, tris = [], []
    for m in found:
        draws = xidat.os2_draws(m['cmd'], m['nr'] + m['nw'], False,
                                classes=True) or []
        for tex, corners, cls in draws:
            if tex not in names:
                names.append(tex)
            key = names.index(tex) * CLASSES + (cls % CLASSES)
            for mirror in range(1 + m['mirror']):
                for t in corners:
                    tris.append((key, tuple(char3ds.skin(m['verts'][k],
                                                         (u, v), mirror)
                                            for k, u, v in t)))
    return names, tris


def piece(data, rest):
    """A gear file's piece, or None when it has no mesh."""
    found = [xidat.read_os2(data, at)
             for at, _, typ, _ in xidat.chunks(data) if typ == 0x2a]
    if not found:
        return None
    hides = 0
    for m in found:
        for cls in char3ds.HIDES.get(m['hide'], ()):
            hides |= 1 << cls
    bones = 0
    for m in found:
        for v in m['verts']:
            for k in (4, 5):
                if v[k][0] < 128:
                    bones |= 1 << v[k][0]
    names, tris = piece_tris(found)
    textures = char3ds.find_textures([data])
    versions = [tris] + [char3ds.far_tris(tris, rest, s)
                         for s in char3ds.FAR_SHARES]

    tex_blob, tex_table = bytearray(), []
    for name in names:
        conv = zone3ds.convert_texture(*textures.get(name, (0, 8, 8, b'')))
        tex_table.append((zlib.crc32(conv[4]), conv[0], conv[1], conv[2],
                          conv[3], len(tex_blob), len(conv[4])))
        tex_blob += conv[4]
        tex_blob += bytes(-len(tex_blob) % 128)
    geo, batches, counts = bytearray(), [], []

    def put(b):
        at = len(geo)
        geo.extend(b)
        geo.extend(bytes(-len(geo) % 16))
        return at

    for v in versions:
        first = len(batches)
        for g in char3ds.groups_of(v):
            vb, parts, slots = g.pack()
            voff, soff = put(vb), put(slots)
            for k, (key, ib) in enumerate(parts):
                batches.append((key // CLASSES, key % CLASSES,
                                char3ds.SAME_GROUP if k else 0, len(g.verts),
                                len(ib) // 2, voff, put(ib), len(g.slots),
                                soff))
        counts.append(len(batches) - first)

    head = bytearray(b'XG3P0001')
    head += struct.pack('<I', hides)
    head += struct.pack('<4I', *((bones >> (32 * i)) & 0xffffffff
                                 for i in range(4)))
    head += struct.pack('<I3I3I', len(tex_table), *counts, 0, 0, len(geo))
    for t in tex_table:
        head += struct.pack('<7I', *t)
    for b in batches:
        head += struct.pack('<9I', *b)
    tex_start = len(head) + (-len(head) % 128)
    struct.pack_into('<2I', head, 8 + 4 * 9, tex_start,
                     tex_start + len(tex_blob))
    return (bytes(head) + bytes(-len(head) % 128) + bytes(tex_blob) +
            bytes(geo))


RACE_MAGIC = b'XR3R0003'
# a track's flags: the part is there each frame, else once; or no scale,
# as it is 1 throughout
EACH_ROTATION, EACH_OFFSET, EACH_SCALE, SCALE_ONE = 1, 2, 4, 8
STILL = 1e-6


def _still(rows):
    return all(abs(a - b) <= STILL for r in rows for a, b in zip(r, rows[0]))


def _quantized(q):
    return tuple(round(max(-1.0, min(1.0, c)) * 32767) for c in q)


def track_blob(ch, frames, rest_q, rest_t):
    """A moved bone's track (the race layout's), each part once when it
    does not change."""
    qs = [_quantized(xidat.quat_mul(tuple(c[f] for c in ch[0]), rest_q))
          for f in range(frames)]
    ts = [tuple(rest_t[i] + ch[1][i][f] for i in range(3))
          for f in range(frames)]
    ss = [tuple(c[f] for c in ch[2]) for f in range(frames)]
    flags = 0
    if any(q != qs[0] for q in qs):
        flags |= EACH_ROTATION
    else:
        qs = qs[:1]
    if not _still(ts):
        flags |= EACH_OFFSET
    else:
        ts = ts[:1]
    if all(v == 1.0 for s in ss for v in s):
        flags |= SCALE_ONE
        ss = []
    elif not _still(ss):
        flags |= EACH_SCALE
    else:
        ss = ss[:1]
    out = bytearray(struct.pack('<I', flags))
    for q in qs:
        out += struct.pack('<4h', *q)
    for v in ts + ss:
        out += struct.pack('<3f', *v)
    return bytes(out)


def layer_blob(skel, m):
    """A motion layer: its frames, a byte a bone (0 not moved, 1 moved,
    2 moved with a scale), then each moved bone's track."""
    kinds, body = [], bytearray()
    for b, (_, _, rest_q, rest_t) in enumerate(skel):
        ch = m['bones'].get(b)
        if not ch:
            kinds.append(0)
            continue
        unit = all(abs(c[0] - 1.0) < 1e-6 for c in ch[2])
        kinds.append(1 if unit else 2)
        body += track_blob(ch, m['frames'], rest_q, rest_t)
    kb = bytes(kinds) + bytes(-len(kinds) % 4)
    return struct.pack('<I', m['frames']) + kb + body


def race_head(skel, motions):
    out = bytearray(RACE_MAGIC)
    out += struct.pack('<3I', len(skel), motions, len(LAYERS))
    out += struct.pack(f'<{len(skel)}I', *(p for p, _, _, _ in skel))
    for _, _, q, t in skel:
        out += struct.pack('<10f', *q, *t, 1.0, 1.0, 1.0)
    return out


def motion_blob(skel, layers):
    """A motion of a race file from its layers' motions (None: empty),
    with no frames when it has none."""
    lead = next((m for m in layers if m), None)
    out = struct.pack('<If', lead['frames'] if lead else 0,
                      lead['speed'] if lead else 1.0)
    for m in layers:
        out += layer_blob(skel, m) if m else empty_layer(len(skel))
    return out


def child_race_file(files, client, body):
    """A child's body's skeleton and its motions, as race_file's: its
    file has only the idle, the walk and the run, in one layer."""
    base = read(files.path(client.race_files[body]))
    skel = skeleton_of(base)
    count = (len(MOTIONS) + 5 + len(LAST) + 3 + len(CAST) + len(REST) +
             3 + 3)
    out = race_head(skel, count)
    for motion in MOTIONS:
        out += motion_blob(skel, [_motion(base, f'{motion}0')] +
                           [None] * (len(LAYERS) - 1))
    for _ in range(count - len(MOTIONS)):
        out += motion_blob(skel, [None] * len(LAYERS))
    return bytes(out)


def race_file(files, client, race):
    """A race's skeleton and its motions, each in layers: the idle, the
    walk and the run, none in the battle motions' places (a battle file's,
    BATTLE), dying and dead, none in three more of a battle file's, then
    casting (CAST), resting (REST), logging out (logout_motions),
    synthesis (CRAFT) and the fishing cast (rod_number), as
    platforms/3ds/gear.h numbers them."""
    base_number = client.race_files[race]
    base = read(files.path(base_number))
    skel = skeleton_of(base)
    datas = [base if k == 0 else read(files.path(base_number + k))
             for _, k in LAYERS]
    out = race_head(skel, len(MOTIONS) + 5 + len(LAST) + 3 + len(CAST) +
                    len(REST) + 3 + 3)
    for motion in MOTIONS:
        out += motion_blob(skel, [
            char3ds.motion_named(d, f'{motion}{layer}', base)
            for d, (layer, _) in zip(datas, LAYERS)])
    for _ in range(5):
        out += motion_blob(skel, [None] * len(LAYERS))
    for motion in LAST + (None, None, None) + CAST + REST:
        if motion is None:
            out += motion_blob(skel, [None] * len(LAYERS))
            continue
        out += motion_blob(skel, [
            _motion(d, f'{motion}{layer}') or
            _motion(base, f'{motion}{layer}')
            for d, (layer, _) in zip(datas, LAYERS)])
    for layers in logout_motions(files, base_number):
        out += motion_blob(skel, layers)
    rod = read(files.path(rod_number(race)))
    for data, motion in ((base, CRAFT[0]), (base, CRAFT[1]), (rod, 'fh0')):
        out += motion_blob(skel, [_motion(data, f'{motion}{layer}')
                                  for layer in (0, 1)] +
                           [None] * (len(LAYERS) - 2))
    return bytes(out)


def rod_number(race):
    """The file of a race's fishing motions."""
    return ROD + ROD_STEP * ROD_GROUP[race]


def scheduler_motions(data, name, seen=None):
    """The motions (3 letters) a scheduler chunk of data plays, in order,
    following the other schedulers of data it runs. A command is a byte
    of its kind and a byte of its length in words; a name is 8 bytes in,
    and a motion's 4th letter is its layer, '?' for each."""
    seen = set() if seen is None else seen
    if name in seen:
        return []
    seen.add(name)
    out = []
    for at, n, typ, size in xidat.chunks(data):
        if typ != 0x07 or n != name:
            continue
        body = data[at + 16:at + size]
        pos = struct.unpack_from('<I', body, SCHED_FIRST)[0]
        while pos + 12 <= len(body) and body[pos + 1]:
            kind, words = body[pos], body[pos + 1]
            what = body[pos + 8:pos + 12].decode('latin-1')
            if kind == SCHED_PLAY:
                out.append(what[:3])
            elif kind == SCHED_CALL:
                out += scheduler_motions(data, what, seen)
            pos += 4 * words
    return out


def _at_rest(frames):
    """A bone's channels held at rest for frames."""
    return ([[0.0] * frames] * 3 + [[1.0] * frames],
            [[0.0] * frames] * 3, [[1.0] * frames] * 3)


def _resample(m, speed):
    """m played at speed, as many frames as keep its length."""
    if m['speed'] == speed or not m['speed']:
        return m
    frames = max(1, round(m['frames'] * speed / m['speed']))
    pick = [min(m['frames'] - 1, int(k * m['frames'] / frames))
            for k in range(frames)]
    return {'frames': frames, 'speed': speed,
            'bones': {b: tuple([[c[k] for k in pick] for c in chs]
                               for chs in v)
                      for b, v in m['bones'].items()}}


def join(parts, lengths, speed):
    """Motions one after another as one, at speed: lengths are their
    frames at that speed. A part that is None (a layer a motion lacks)
    holds the rest pose; None if every part is."""
    if not any(parts):
        return None
    parts = [_resample(m, speed) if m else None for m in parts]
    bones = sorted({b for m in parts if m for b in m['bones']})
    out = {b: ([[] for _ in range(4)], [[] for _ in range(3)],
               [[] for _ in range(3)]) for b in bones}
    for m, frames in zip(parts, lengths):
        for b in bones:
            chs = m['bones'].get(b) if m else None
            for into, got in zip(out[b], chs or _at_rest(frames)):
                for c, values in zip(into, got):
                    c += values[:frames] + [values[-1]] * (frames -
                                                           len(values))
    return {'frames': sum(lengths), 'speed': speed, 'bones': out}


def job_emote(files, base_number, job):
    """A job emote's layers (0 to 2): its motions one after another, each
    from its job file or else the race's first; None when it has no
    motion (some jobs' are only effects)."""
    first = read(files.path(base_number))
    data = read(files.path(base_number + JOB_EMOTES + (job - 1) // 2))
    found = [[_motion(data, f'{n}{layer}') or _motion(first, f'{n}{layer}')
              for layer in (0, 1, 2)]
             for n in scheduler_motions(data, f'em0{(job - 1) % 2}')]
    found = [layers for layers in found if any(layers)]
    if not found:
        return None
    speed = next(m['speed'] for layers in found for m in layers if m)
    lengths = [max(_resample(m, speed)['frames'] for m in layers if m)
               for layers in found]
    return [join([layers[k] for layers in found], lengths, speed)
            for k in range(3)]


def extra_motions(files, client, race):
    """A race's extra motions (EXTRA) by name, each its layers from
    their names' digit (0 the legs, 1 the body, 2 the arms when armed),
    in the order extra_file() writes them."""
    base_number = client.race_files[race]
    out = {}
    for k in EXTRA:
        path = files.path(base_number + k)
        if not path or not os.path.exists(path):
            continue
        data = read(path)
        found = sorted({n[:3] for _, n, typ, _ in xidat.chunks(data)
                        if typ == 0x2b and len(n) == 4})
        for name in found:
            if name in out or name.startswith(EXTRA_SKIP):
                continue
            layers = [_motion(data, f'{name}{layer}') for layer in (0, 1, 2)]
            if any(layers):
                out[name] = layers
    first = read(files.path(base_number))
    rod = read(files.path(rod_number(race)))
    more = [('rx2', [_motion(first, f'rx2{layer}') for layer in (0, 1, 2)])]
    # the face's: the jaw and the eyelids, played over the body's motion
    more += [('mou', [_motion(first, 'mou4'), None, None]),
             ('eye', [_motion(first, 'eye3'), None, None])]
    more += [(name, [_motion(rod, f'{name}{layer}') for layer in (0, 1, 2)])
             for name in sorted({n[:3] for _, n, typ, _ in xidat.chunks(rod)
                                 if typ == 0x2b and n.startswith('fh')})]
    more += [(f'j{job:02d}', job_emote(files, base_number, job))
             for job in range(1, JOBS + 1)]
    chocobo = read(files.path(rod_number(race) + RIDE_CHOCOBO))
    more += [(name, [_motion(chocobo, f'{own}{layer}')
                     for layer in (0, 1, 2)]) for own, name in RIDE]
    mount = read(files.path(rod_number(race) + RIDE_MOUNT))
    more += [(f'{k}{m}', [_motion(mount, f'{k}{m}{layer}')
                          for layer in (0, 1, 2)])
             for k in range(1, RIDE_SETS + 1) for m in RIDE_MOTIONS]
    for name, layers in more:
        if layers and any(layers):
            out[name] = layers
    return out


def own_motions(files, client, race):
    """Every motion of a race's own files, as race_file() and
    extra_motions() find them, by name, each its layers (legs, body,
    arms): dying and dead, casting, resting, logging out (lo0 to lo2),
    synthesis, then the extras. The battle files' motions are not here.
    """
    base_number = client.race_files[race]
    base = read(files.path(base_number))
    datas = [base] + [read(files.path(base_number + k))
                      for _, k in LAYERS[1:]]
    out = {}
    for name in LAST + CAST + REST:
        layers = [_motion(d, f'{name}{layer}') or
                  _motion(base, f'{name}{layer}')
                  for d, (layer, _) in zip(datas, LAYERS)]
        if any(layers):
            out[name] = layers
    for k, layers in enumerate(logout_motions(files, base_number)):
        out[f'lo{k}'] = layers
    for name in SHOOT:
        out[name] = [_motion(base, f'{name}{layer}') for layer in (0, 1)]
    for name in CRAFT:
        out[name] = [_motion(base, f'{name}{layer}') for layer in (0, 1)]
    out.update(extra_motions(files, client, race))
    return out


def extra_file(files, client, race):
    """A race's extra motions (EXTRA), which the console reads one at a
    time when one first plays: EXTRA_MAGIC, the count, then each
    motion's name (3 letters and a 0), where it starts and its bytes,
    then the motions as race_file's, in LAYERS from their names' digit
    (0 the legs, 1 the body, 2 the arms when armed)."""
    skel = skeleton_of(read(files.path(client.race_files[race])))
    motions = extra_motions(files, client, race)
    names = list(motions)
    blobs = [motion_blob(skel, motions[n] + [None]) for n in names]
    at = len(EXTRA_MAGIC) + 4 + 12 * len(names)
    out = bytearray(EXTRA_MAGIC + struct.pack('<I', len(names)))
    for name, blob in zip(names, blobs):
        out += name.encode('ascii') + b'\0' + struct.pack('<2I', at,
                                                          len(blob))
        at += len(blob)
    for blob in blobs:
        out += blob
    return bytes(out)


def _frames(m, first, end):
    """Frames first to end of a motion, a motion of its own."""
    if m is None:
        return None
    return {'frames': end - first, 'speed': m['speed'],
            'bones': {b: tuple([c[first:end] for c in chs] for chs in v)
                      for b, v in m['bones'].items()}}


def child_extra_file(files, client, body):
    """A child's extra file, as extra_file's, with only its face's
    motions: the jaw and the eyelids."""
    first = read(files.path(client.race_files[body]))
    skel = skeleton_of(first)
    more = [('mou', [_motion(first, 'mou4'), None, None]),
            ('eye', [_motion(first, 'eye3'), None, None])]
    more = [(name, layers) for name, layers in more if any(layers)]
    blobs = [motion_blob(skel, layers + [None]) for _, layers in more]
    at = len(EXTRA_MAGIC) + 4 + 12 * len(more)
    out = bytearray(EXTRA_MAGIC + struct.pack('<I', len(more)))
    for (name, _), blob in zip(more, blobs):
        out += name.encode('ascii') + b'\0' + struct.pack('<2I', at,
                                                          len(blob))
        at += len(blob)
    for blob in blobs:
        out += blob
    return bytes(out)


def logout_motions(files, base_number):
    """Kneeling to log out, held, and getting up, each in LAYERS."""
    emotes = read(files.path(base_number + EMOTES))
    hold = read(files.path(base_number + HOLD))
    kneel = [_motion(emotes, f'kne{layer}') for layer in (0, 1)]
    mid = min(m['frames'] for m in kneel if m) // 2
    held = [_motion(hold, f'rs0{layer}') for layer in (0, 1)]
    if not any(held):
        held = [_frames(m, mid, mid + 1) for m in kneel]
    pad = [None] * (len(LAYERS) - 2)
    return ([_frames(m, 0, mid + 1) for m in kneel] + pad, held + pad,
            [_frames(m, mid, m['frames']) if m else None
             for m in kneel] + pad)


# A main hand's battle motions: the stance and three attacks. Each race
# has a block of battle files right after its ranged weapons: layers 0
# and 1 in the one numbered by the hand's battle kind, layer 2 in the one
# 256 after. The kind is byte 3 of the weapon file's info chunk (0x45);
# 0 there is kind 127, and no weapon kind 10. Read from the files the PC
# game loads when it fights (FFXI_OPEN_LOG) with fourteen weapons.
BATTLE = ('btl', 'at0', 'at1', 'at2', 'in', 'ot', 'run')
# a battle file's drawing and sheathing of the weapon: in and ot and a
# letter of its own (inb, ink...), in0 and ot0 first where there are more
UNARMED, KIND_ZERO = 10, 127


def battle_kind(data):
    for at, _, typ, _ in xidat.chunks(data):
        if typ == 0x45:
            return data[at + 16 + 3] or KIND_ZERO
    return KIND_ZERO


def battle_kinds(files, client, race):
    """Each main hand model's battle kind, model 0 (none) first."""
    hand = xifiles.SLOTS.index('main')
    models = sum(count for _, count in client.gear[race - 1][hand])
    kinds = bytearray(models)
    kinds[0] = UNARMED
    for model in range(1, models):
        number = client.gear_file(race, hand, model)
        path = files.path(number) if number else None
        kinds[model] = (battle_kind(read(path))
                        if path and os.path.exists(path) else KIND_ZERO)
    return bytes(kinds)


def _motion(data, name):
    for at, n, typ, _ in xidat.chunks(data):
        if typ == 0x2b and n == name:
            return xidat.read_mo2(data, at)
    return None


def empty_layer(nbones):
    return struct.pack('<I', 1) + bytes(nbones + (-nbones % 4))


def _named(datas, prefix):
    """The motion whose name starts with prefix in datas, prefix + 0 first,
    or None."""
    names = sorted({n[:3] for d in datas
                    for _, n, typ, _ in xidat.chunks(d)
                    if typ == 0x2b and n.startswith(prefix)})
    if prefix + '0' in names:
        return prefix + '0'
    return names[0] if names else None


def battle_file(files, client, race, kind):
    """A race file of one battle kind's motions (BATTLE), as race_file's
    with layers 0 to 2 (3 left empty), or None without its files. A layer
    the battle files lack is the race's own (a battle file has only the
    arms of its run, run1)."""
    ranged = client.gear[race - 1][xifiles.SLOTS.index('ranged')][0]
    first = ranged[0] + ranged[1]
    paths = [files.path(first + kind), files.path(first + 256 + kind)]
    if not all(p and os.path.exists(p) for p in paths):
        return None
    a, b = read(paths[0]), read(paths[1])
    base_number = client.race_files[race]
    race_files = [read(files.path(base_number + k)) for k in (0, 1, 3)]
    skel = skeleton_of(race_files[0])
    out = race_head(skel, len(BATTLE))
    for name in BATTLE:
        if name in ('in', 'ot'):
            name = _named((a, b), name)
        if name is None:
            out += motion_blob(skel, [None] * len(LAYERS))
            continue
        out += motion_blob(skel, [
            _motion(own, f'{name}{layer}') or
            _motion(race_files[layer], f'{name}{layer}')
            for layer, own in enumerate((a, a, b))] + [None])
    return bytes(out)


def battle(out, files, client, races):
    """<out>/battle/<race>.xk (a byte a main hand model, its kind) and
    <out>/battle/<race>/<kind>.xr for each kind the models use."""
    for race in races:
        kinds = battle_kinds(files, client, race)
        os.makedirs(os.path.join(out, 'battle', str(race)), exist_ok=True)
        with open(os.path.join(out, 'battle', f'{race}.xk'), 'wb') as f:
            f.write(kinds)
        for kind in sorted(set(kinds)):
            blob = battle_file(files, client, race, kind)
            if blob:
                with open(os.path.join(out, 'battle', str(race),
                                       f'{kind}.xr'), 'wb') as f:
                    f.write(blob)
        print(f'race {race}: {len(set(kinds))} battle kinds', flush=True)


def tables(client):
    """The client's tables the console needs to find a Look's files
    (tools/xifiles.py): "XT3T0002", each body's race file (12: the first
    for no race, the eight races, the three children's), then each
    body's, slot's and group's first file and models (11 x 9 x 6
    pairs)."""
    out = bytearray(b'XT3T0002')
    out += struct.pack(f'<{xifiles.BODIES + 1}I', *client.race_files)
    for race in client.gear:
        for slot in race:
            for first, count in slot:
                out += struct.pack('<2I', first, count)
    return bytes(out)


def pack(out, dest=None, only=None):
    """The pieces in <out>/gear (those numbered in only, when given) in one
    file, <dest or out>/gear.pak: one file to copy and to open on the
    console, whose FAT32 card is slow with many.

    "XGPK0001", the count and a zero word, then each piece's number, where
    it starts and its bytes (sorted by number), then the pieces, each
    16-byte aligned. Returns the count.
    """
    pieces = []
    for d, _, names in os.walk(os.path.join(out, 'gear')):
        for name in names:
            if name.endswith('.xg') and (only is None or
                                         int(name[:-3]) in only):
                pieces.append((int(name[:-3]), os.path.join(d, name)))
    pieces.sort()
    out = dest or out
    at = 16 + 12 * len(pieces)
    at += -at % 16
    index = bytearray()
    with open(os.path.join(out, 'gear.pak.part'), 'wb') as f:
        f.write(b'XGPK0001' + struct.pack('<2I', len(pieces), 0))
        f.write(bytes(at - 16))
        for number, path in pieces:
            blob = read(path)
            index += struct.pack('<3I', number, at, len(blob))
            f.write(blob)
            f.write(bytes(-len(blob) % 16))
            at += len(blob) + (-len(blob) % 16)
        f.seek(16)
        f.write(index)
    os.replace(os.path.join(out, 'gear.pak.part'),
               os.path.join(out, 'gear.pak'))
    return len(pieces)


def crowd(out, res, dest, files, client):
    """A dump's characters of a player race as dest/crowd.txt (a line
    each: race, the Look's 9 words, x, y, z, yaw), and dest/gear.pak with
    only their pieces, beside out's tables and race files."""
    del files
    os.makedirs(dest, exist_ok=True)
    numbers = set()
    lines = []
    for _, race, look, at, yaw in char3ds.entities(res):
        if not 1 <= race <= xifiles.RACES:
            continue
        _, gear = xifiles.character(client, race, look)
        numbers |= {n for n in gear if n is not None}
        lines.append(' '.join([str(race)] + [str(w) for w in look] +
                              [f'{v:.3f}' for v in (*at, yaw)]))
    with open(os.path.join(dest, 'crowd.txt'), 'w', encoding='ascii',
              newline='\n') as f:
        f.write('\n'.join(lines) + '\n')
    for name in ('tables.bin',):
        with open(os.path.join(out, name), 'rb') as f, \
                open(os.path.join(dest, name), 'wb') as g:
            g.write(f.read())
    os.makedirs(os.path.join(dest, 'race'), exist_ok=True)
    for race in range(1, xifiles.RACES + 1):
        with open(os.path.join(out, 'race', f'{race}.xr'), 'rb') as f, \
                open(os.path.join(dest, 'race', f'{race}.xr'), 'wb') as g:
            g.write(f.read())
    n = pack(out, dest, numbers)
    print(f'{len(lines)} characters, {n} pieces in {dest}')


def numbers_of(client, races):
    """Each gear file number, and the race whose skeleton poses it."""
    out = {}
    for race in races:
        for slot in range(len(xifiles.SLOTS)):
            for first, count in client.gear[race - 1][slot]:
                if first:
                    for k in range(count):
                        out.setdefault(first + k, race)
    return out


_WORK = {}


def _start(game, image):
    _WORK['files'] = xifiles.Files(game)
    _WORK['client'] = xifiles.Client(image)
    _WORK['rest'] = {}


def _one(job):
    number, race, path = job
    files, client = _WORK['files'], _WORK['client']
    src = files.path(number)
    if not src or not os.path.exists(src):
        return number, 'missing', 0
    if race not in _WORK['rest']:
        skel = skeleton_of(read(files.path(client.race_files[race])))
        ident = list(char3ds.IDENT)
        _WORK['rest'][race] = xidat.pose(skel, [], 0, ident, 'motion*rest')
    blob = piece(read(src), _WORK['rest'][race])
    if blob is None:
        return number, 'no mesh', 0
    os.makedirs(os.path.dirname(path), exist_ok=True)
    with open(path + '.part', 'wb') as f:
        f.write(blob)
    os.replace(path + '.part', path)
    return number, 'made', len(blob)


def main():
    ap = argparse.ArgumentParser(
        description=__doc__.split('\n', maxsplit=1)[0])
    ap.add_argument('game')
    ap.add_argument('--out', required=True)
    ap.add_argument('--race', type=int, action='append',
                    help='only this race (again for more)')
    ap.add_argument('--limit', type=int, help='at most this many pieces')
    ap.add_argument('--jobs', type=int, default=os.cpu_count() or 4)
    ap.add_argument('--crowd', nargs=2, metavar=('RES', 'DEST'),
                    help='a dump\'s crowd, to try the console\'s assembly: '
                    'DEST/crowd.txt and a gear.pak of its pieces only')
    ap.add_argument('--image', default=xifiles.IMAGE)
    args = ap.parse_args()
    races = args.race or list(range(1, xifiles.BODIES + 1))
    files, client = xifiles.Files(args.game), xifiles.Client(args.image)

    os.makedirs(os.path.join(args.out, 'race'), exist_ok=True)
    with open(os.path.join(args.out, 'tables.bin'), 'wb') as f:
        f.write(tables(client))
    for race in races:
        if race > xifiles.RACES:
            with open(os.path.join(args.out, 'race', f'{race}.xr'),
                      'wb') as f:
                f.write(child_race_file(files, client, race))
            with open(os.path.join(args.out, 'race', f'{race}.xe'),
                      'wb') as f:
                f.write(child_extra_file(files, client, race))
            continue
        with open(os.path.join(args.out, 'race', f'{race}.xr'), 'wb') as f:
            f.write(race_file(files, client, race))
        with open(os.path.join(args.out, 'race', f'{race}.xe'), 'wb') as f:
            f.write(extra_file(files, client, race))
    battle(args.out, files, client,
           [race for race in races if race <= xifiles.RACES])

    jobs = []
    for number, race in sorted(numbers_of(client, races).items()):
        path = os.path.join(args.out, 'gear', str(number // 1000),
                            f'{number}.xg')
        if not os.path.exists(path):
            jobs.append((number, race, path))
    if args.limit is not None:
        jobs = jobs[:args.limit]
    made = size = 0
    with concurrent.futures.ProcessPoolExecutor(
            args.jobs, initializer=_start,
            initargs=(args.game, args.image)) as ex:
        for i, (number, what, n) in enumerate(ex.map(_one, jobs,
                                                       chunksize=8)):
            made += what == 'made'
            size += n
            if (i + 1) % 500 == 0 or i + 1 == len(jobs):
                print(f'{i + 1}/{len(jobs)}: {made} pieces, '
                      f'{size / 2**20:.0f} MB (last {number}: {what})',
                      flush=True)
    print(f'{len(races)} race files, {made} new pieces, '
          f'{math.ceil(size / 2**20)} MB, in {args.out}')
    if args.crowd:
        crowd(args.out, args.crowd[0], args.crowd[1], files, client)
        return
    n = pack(args.out)
    where = os.path.join(args.out, 'gear.pak')
    print(f'{n} pieces in {where}')


if __name__ == '__main__':
    main()
