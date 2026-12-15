"""The actions event scripts play on NPCs' models and bodies, for the 3DS.

  py -3.12 tools/eventactions3ds.py <game folder> --sql <LandSandBoat sql>
      --out <folder>

Opcode 0x5B plays an action on an NPC from files a value at +1 names
(the actor at +3, the scheduler's name at +11). As FFXiMain reads them
(0x100b50e0 in build 30251227_0), the file is BASES's for the value's
range. Its motions are made for the NPC's own skeleton: a model's, or a
body's (a race's, or a child's). The game's files do not say what an NPC
looks like; the server does, so LandSandBoat's npc_list.sql gives each
actor's look (a model, or a race).

The scripts are walked as platforms/3ds/event.c walks them: the lengths
of its opcodes of one length are read from its table, and those its
mode byte decides are kept here by hand (by_mode). Each action a
script plays on a known NPC is made for that NPC's skeleton, its
scheduler's motions one after another (gear3ds.scheduler_motions).

A schedule's load (0x45, 0x62 and the like: cutscenes3ds.py) may move
the actor at +3 too, by the motions its schedule names, in that file or
in the actor's own, so those are made as well. Their value is SCENE with
the cutscene file's number. A player's are made for every race.

  <out>/evactions.pak   "XEAP0001", the count, then each action by key,
                        value and name: its key (a body 1 to 11, or
                        MODEL + a model), its value, its name (4 bytes),
                        where it starts and its bytes; then the actions,
                        each a motion as the race files have them

Made from your own game files. Keep them on your own console.
"""
import argparse
import os
import re
import struct
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import cutscenes3ds  # noqa: E402  pylint: disable=wrong-import-position
import events3ds  # noqa: E402  pylint: disable=wrong-import-position
import gear3ds  # noqa: E402  pylint: disable=wrong-import-position
import model3ds  # noqa: E402  pylint: disable=wrong-import-position
import xidat  # noqa: E402  pylint: disable=wrong-import-position
import xifiles  # noqa: E402  pylint: disable=wrong-import-position

MAGIC = b'XEAP0001'
MODEL = 0x10000000
ACTION = 0x5B
# the schedules' loads, in the order of cutscenes3ds.SETS
LOADS = (0x45, 0x62, 0x9F, 0xBB, 0xC5, 0xCD, 0xD0, 0xD5)
SCENE = 0x40000000  # event.h's EV_SCENE_ACTION
PLAYER = (0x7FFFFFC0, 0x7FFFFFF0, 0x7FFFFFF9)
SELF = 0x7FFFFFF8  # the script's own NPC
NO_ACTION = b'xxxx'
# (values up to, the first file)
BASES = ((512, 32104), (1024, 49135), (2048, 56345), (3072, 59739),
         (1 << 30, 66339))
EVENT_C = os.path.join(xifiles.ROOT, 'platforms', '3ds', 'event.c')


def file_of(value):
    if value & SCENE:
        return cutscenes3ds.file_of(*divmod(value & ~SCENE, cutscenes3ds.MOST))
    for top, first in BASES:
        if value < top:
            return first + value
    return None


def lengths():
    """event.c's opcodes of one length (its g_length table)."""
    with open(EVENT_C, encoding='utf-8') as f:
        src = f.read()
    table = src[src.index('g_length[0xDA] = {'):]
    table = table[:table.index('};')]
    return {int(op, 16): int(n) for op, n in
            re.findall(r'\[0x([0-9A-F]+)\]\s*=\s*(\d+)', table)}


def _pick(m, default, *picks, **named):
    """event.c's BY_MODE: picks[m], or named['m<hex>'], or default."""
    if m < len(picks) and picks[m]:
        return picks[m]
    return named.get(f'm{m:x}', default)


def by_mode(op, m):
    """The length of an opcode whose length its mode byte m gives, as
    event.c's length() gives it (kept by hand in step with it); 0 when
    it is not known."""
    # pylint: disable=too-many-return-statements,too-many-branches
    if op in (0x1F, 0x5A):
        return 8 if m == 0 else 2
    if op in (0x31, 0x47):
        return 10 if m == 0 else 2
    if op in (0x46, 0xA6):
        return 4 if m == 2 else 2
    if op in (0xA7, 0xB2):
        return 4 if m == 1 else 2
    if op == 0x5C:
        return 6 if m & 0x80 or m in (0xA0, 0xA1) else 4
    if op == 0x72:
        return 10 if m == 0 else 4
    if op == 0x79:
        return 12 if m == 1 else 10
    if op == 0xAB:
        return 4 if m in (0x11, 0x14) else 2
    if op == 0xB7:
        return 10 if m == 0 else 8
    if op == 0xBF:
        return 8 if m == 0 else 10
    picks = {
        0x59: (4, 4, 8, 4, 8, 8, 7, 6, 4, 8),
        0x5F: (2, 2, 2, 6, 16, 16, 18, 18, 14),
        0x60: (2, 4, 4, 6),
        0x75: (6, 4, 2, 8),
        0x7A: (2, 6, 7, 6, 2, 8, 6),
        0x8C: (2, 8, 2, 12, 10, 10, 14),
        0x9D: (6, 8, 8, 6, 8, 8, 8, 8, 6, 23, 9, 10, 10, 8, 10, 8, 10, 10),
        0xAC: (4, 4, 4, 6, 6, 8),
        0xAE: (6, 6, 8, 8, 8, 8, 10, 6, 10, 10),
        0xB3: (2, 4, 14, 2, 4, 4, 18, 4, 4, 2, 4),
        0xB4: (2, 20, 6, 6, 2, 6, 3, 3, 4, 2, 4, 4, 2, 4, 2, 2),
        0xB6: (2, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 20, 4, 14, 16, 4, 2,
               4),
        0xC2: (2, 2, 4, 6),
        0xD4: (2, 8, 8, 8, 6, 12, 12),
        0xD8: (6, 6, 8, 8, 8, 12),
    }
    if op in picks:
        return _pick(m, *picks[op])
    if op == 0x71:
        return _pick(m, 2, 2, 2, 2, 4, m10=4, m11=4, m12=6, m13=4, m20=16,
                     m21=2, m30=4, m31=4, m32=6, m40=4, m41=8, m50=4,
                     m51=2, m52=4, m53=2, m54=10, m55=4)
    if op == 0xCC:
        return _pick(m, 4, 4, 10, 10, 14, 10, m10=6, m11=4, m20=4)
    return 0


def ops_of(code, start, end, fixed):
    """Each opcode of an event's code: (op, its bytes)."""
    pc = start
    while pc < end:
        op = code[pc]
        m = code[pc + 1] if pc + 1 < len(code) else 0
        n = fixed.get(op) or by_mode(op, m)
        if not n:
            return
        yield op, code[pc:pc + n]
        pc += n


def blocks(data):
    """A zone's event blocks: (actor, event starts, constants, code)."""
    count = struct.unpack_from('<I', data, 0)[0]
    sizes = struct.unpack_from(f'<{count}I', data, 4)
    at = 4 + 4 * count
    for size in sizes:
        b = data[at:at + size]
        at += size
        actor, events = struct.unpack_from('<2I', b, 0)
        starts = struct.unpack_from(f'<{events}H', b, 8)
        nconst = struct.unpack_from('<I', b, 8 + 4 * events)[0]
        consts = struct.unpack_from(f'<{nconst}I', b, 12 + 4 * events)
        code_at = 12 + 4 * events + 4 * nconst
        size = struct.unpack_from('<I', b, code_at)[0]
        yield actor, starts, consts, b[code_at + 4:code_at + 4 + size]


def played(files):
    """Each (actor, value, name) a 0x5B or a schedule's load of any zone
    may play."""
    fixed = lengths()
    out = set()
    for zone in range(events3ds.ZONES):
        path = files.path(events3ds.numbers(zone)[0])
        if not path or not os.path.exists(path):
            continue
        data = gear3ds.read(path)
        if not events3ds.is_events(path):
            continue
        for actor, starts, consts, code in blocks(data):
            for start in starts:
                end = min([s for s in starts if s > start] + [len(code)])
                for op, b in ops_of(code, start, end, fixed):
                    if op != ACTION and op not in LOADS or len(b) < 15:
                        continue
                    word = struct.unpack_from('<H', b, 1)[0]
                    who = struct.unpack_from('<I', b, 3)[0]
                    if not word & 0x8000 or (word & 0x7FFF) >= len(consts):
                        continue
                    if who == SELF:
                        who = actor
                    value = consts[word & 0x7FFF]
                    if op in LOADS:
                        if value >= cutscenes3ds.MOST:
                            continue
                        value += LOADS.index(op) * cutscenes3ds.MOST
                        value |= SCENE
                    name = bytes(b[11:15])
                    if name.strip(b'\0') and name != NO_ACTION:
                        out.add((who, value, name))
    return out


def looks(sql):
    """Each NPC's key, from npc_list.sql: MODEL + its model, or its
    body."""
    out = {}
    pattern = re.compile(r'^INSERT INTO `npc_list` VALUES \((\d+),.*?,'
                         r'0x([0-9A-Fa-f]{40}),')
    with open(os.path.join(sql, 'npc_list.sql'), encoding='utf-8',
              errors='replace') as f:
        for line in f:
            m = pattern.match(line)
            if not m:
                continue
            look = bytes.fromhex(m.group(2))
            if look[0] == 0:
                out[int(m.group(1))] = MODEL + (look[2] | look[3] << 8)
            elif look[0] == 1:
                race = look[3]
                if 1 <= race <= xifiles.RACES:
                    out[int(m.group(1))] = race
                elif race in xifiles.CHILDREN:
                    out[int(m.group(1))] = (xifiles.RACES + 1 +
                                            xifiles.CHILDREN.index(race))
    return out


def actor_file(files, client, key):
    """The bytes of key's own model or race file, or b''."""
    if key >= MODEL:
        number = model3ds.model_file(key - MODEL)
    else:
        number = client.race_files[key]
    path = files.path(number) if number is not None else None
    if not path or not os.path.exists(path):
        return b''
    return gear3ds.read(path)


def action(data, name, skel, own=b''):
    """A scheduler's motions one after another, as a race file's motion;
    None when it plays none. A motion data lacks is looked for in own."""
    # pylint: disable=protected-access
    found = [[gear3ds._motion(data, f'{m}{layer}') or
              gear3ds._motion(own, f'{m}{layer}') for layer in (0, 1, 2)]
             for m in gear3ds.scheduler_motions(data, name)]
    found = [layers for layers in found if any(layers)]
    if not found:
        return None
    speed = next(m['speed'] for layers in found for m in layers if m)
    lengths_ = [max(gear3ds._resample(m, speed)['frames']
                    for m in layers if m) for layers in found]
    layers = [gear3ds.join([x[k] for x in found], lengths_, speed)
              for k in range(3)]
    return gear3ds.motion_blob(skel, layers + [None])


def main():
    ap = argparse.ArgumentParser(
        description=__doc__.split('\n', maxsplit=1)[0])
    ap.add_argument('game')
    ap.add_argument('--sql', required=True,
                    help="LandSandBoat's sql folder (npc_list.sql)")
    ap.add_argument('--out', required=True)
    args = ap.parse_args()
    files, client = xifiles.Files(args.game), xifiles.Client()
    keys = looks(args.sql)
    wanted = {}
    for who, value, name in played(files):
        if who in keys:
            wanted.setdefault((keys[who], value), set()).add(name)
        elif value & SCENE and who in PLAYER:
            for race in range(1, xifiles.RACES + 1):
                wanted.setdefault((race, value), set()).add(name)
    made, skels, owns, cache = [], {}, {}, {}
    for (key, value), names in sorted(wanted.items()):
        if key not in skels:
            owns[key] = actor_file(files, client, key)
            skels[key] = (gear3ds.skeleton_of(owns[key])
                          if owns[key] else None)
        number = file_of(value)
        if not skels[key] or number is None:
            continue
        if number not in cache:
            path = files.path(number)
            cache.clear()
            cache[number] = (gear3ds.read(path) if path and
                             os.path.exists(path) else b'')
        data = cache[number]
        if not data:
            continue
        schedulers = {n.encode('latin-1') for _, n, typ, _ in
                      xidat.chunks(data) if typ == 0x07}
        for name in sorted(names & schedulers):
            # a schedule's load plays the actor's own motions too
            blob = action(data, name.decode('latin-1'), skels[key],
                          owns[key] if value & SCENE else b'')
            if blob:
                made.append((key, value, name, blob))
    at = len(MAGIC) + 4 + 20 * len(made)
    out = bytearray(MAGIC + struct.pack('<I', len(made)))
    for key, value, name, blob in made:
        out += struct.pack('<2I', key, value) + name + struct.pack(
            '<2I', at, len(blob))
        at += len(blob)
    for *_, blob in made:
        out += blob
    path = os.path.join(args.out, 'evactions.pak')
    with open(path, 'wb') as f:
        f.write(out)
    print(f'{len(made)} actions of {len(wanted)} files, '
          f'{len(out) // 2**20} MB in {path}')


if __name__ == '__main__':
    main()
