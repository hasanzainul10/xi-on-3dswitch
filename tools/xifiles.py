"""Which of FINAL FANTASY XI's DAT files a character is made of.

  py -3.12 tools/xifiles.py <game folder> <race> <look>

The game numbers its DAT files. VTABLE.DAT says which ROM folder holds a
file (ROM, ROM2 to ROM9, each with its own tables) and FTABLE.DAT where in
it, as host/addons/res.c reads them. CatsEyeXI's files add ROM10 and up,
which host64's --cexi reads as far as ROM13 (host/cexi.c).

A character is a race (1 Hume male to 8 Galka, as the entity's Race) and
a Look: nine model numbers, face, head, body, hands, legs, feet, main,
sub and ranged, each in the low 12 bits of a 16-bit word. Two tables in
the client turn them into file numbers. Both are found by their contents
in generated/FFXiMain.unpacked.dll, so a new build needs no addresses:

- The gear groups (host/cexi.c): for each race and slot, six groups of
  {first file, models}. A model number is counted off group by group.
  When an overlay's VTABLE.DAT reaches past the expanded gear files
  (CatsEyeXI's), the last group of each race's head to sub holds the
  rest of 4096 models, as host64's --cexi gives them.
- The race files, one 16-bit file number a race. That file holds the
  skeleton and the motions every character of the race plays. The next
  four hold more motion layers: idl1 and the like in the next two, idl2
  and the like in the two after.

Checked against the game on the player-crowd replay scene: for 26 actors
of three races, every mesh the game drew is in the files their race and
Look give, and the skeleton it used is the race file's.

NPCs have bodies past the eight races: a Look's race 29 to 31 is a
child's. The client keeps them in the same tables: the race files' goes
on to them, and its list of pointers into the gear groups (at 0x1035d380
in build 30251227_0, a pointer a race) gives each its own row, after the
eight races' rows. Here they are bodies 9 to 11 (CHILDREN), so a body
indexes the tables as a race does.

A server's own files come as overlay folders laid out like the game
folder, as host64's --dats reads them: a file in the first folder that
has it wins over the game's. XI_DATS lists them, split by os.pathsep, so
every converter and its worker processes read the same ones.
"""
import os
import struct
import sys

SLOTS = ('face', 'head', 'body', 'hands', 'legs', 'feet', 'main', 'sub',
         'ranged')
RACES = 8
GROUPS = 6
# the Look's races of the children's bodies, which follow the eight races
CHILDREN = (29, 30, 31)
BODIES = RACES + len(CHILDREN)
ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
IMAGE = os.path.join(ROOT, 'generated', 'FFXiMain.unpacked.dll')

# Hume male's head: its first two groups, after the face's 48 bytes
GEAR_SIG = struct.pack('<4I', 7112, 256, 63323, 48)
# the race files of no race, Hume male to Galka (Tarutaru share theirs)
RACE_SIG = struct.pack('<9H', 7072, 7072, 10248, 13424, 16600, 19776,
                       19776, 23176, 26352)
DATS_ENV = 'XI_DATS'
# the expanded gear files: race 0's face first, then 4096 a race and slot
GEAR_FIRST, GEAR_MOST = 128240, 4096
ROMS = 13


def overlays():
    """The overlay folders XI_DATS names, first first."""
    return [d for d in os.environ.get(DATS_ENV, '').split(os.pathsep) if d]


def expanded(dats=None):
    """Whether an overlay's file table reaches past the expanded gear
    files. dats: the overlays, or None for XI_DATS's."""
    files = GEAR_FIRST + RACES * len(SLOTS) * GEAR_MOST
    for folder in overlays() if dats is None else dats:
        path = os.path.join(folder, 'VTABLE.DAT')
        # a byte a file
        if os.path.isfile(path) and os.path.getsize(path) >= files:
            return True
    return False


def find(game, rel, dats=None):
    """The path of rel, a path inside the game folder: in the first
    overlay that has it, else in the game. dats: the overlays, or None for
    XI_DATS's."""
    for folder in overlays() if dats is None else dats:
        path = os.path.join(folder, rel)
        if os.path.isfile(path):
            return path
    return os.path.join(game, rel)


class Files:
    """The game's file numbers and where each file is."""

    def __init__(self, game, dats=None):
        self.game = game
        self.dats = overlays() if dats is None else list(dats)
        self.tables = {}
        for rom in range(1, ROMS + 1):
            if rom == 1:
                names = ('VTABLE.DAT', 'FTABLE.DAT')
            else:
                names = (f'ROM{rom}/VTABLE{rom}.DAT',
                         f'ROM{rom}/FTABLE{rom}.DAT')
            try:
                self.tables[rom] = tuple(
                    open(self.find(n), 'rb').read() for n in names)
            except OSError:
                continue

    def find(self, rel):
        """The path of rel, a path inside the game folder."""
        return find(self.game, rel, self.dats)

    def path(self, number):
        """The file's path, or None if no table has it."""
        for rom, (v, f) in self.tables.items():
            if number < len(v) and v[number] == rom and \
                    2 * number + 2 <= len(f):
                at = struct.unpack_from('<H', f, 2 * number)[0]
                folder = 'ROM' if rom == 1 else f'ROM{rom}'
                return self.find(os.path.join(folder, str(at >> 7),
                                              f'{at & 0x7f}.DAT'))
        return None


def one(data, sig, what):
    """The only place sig is in data."""
    at = data.find(sig)
    if at < 0 or data.find(sig, at + 1) >= 0:
        raise SystemExit(f'{what}: not found once in the client')
    return at


class Client:
    """The client's gear groups and race files."""

    def __init__(self, image=IMAGE):
        with open(image, 'rb') as f:
            data = f.read()
        gear = one(data, GEAR_SIG, 'gear groups') - 48
        self.gear = [[[struct.unpack_from(
            '<2I', data, gear + ((row * 9 + slot) * GROUPS + g) * 8)
                       for g in range(GROUPS)]
                      for slot in range(len(SLOTS))]
                     for row in range(BODIES)]
        if expanded():
            self.widen()
        at = one(data, RACE_SIG, 'race files')
        files = struct.unpack_from(f'<{max(CHILDREN) + 1}H', data, at)
        self.race_files = files[:RACES + 1] + tuple(files[r]
                                                     for r in CHILDREN)

    def widen(self):
        """The expanded gear groups, as host/cexi.c's setup_gear makes
        them, or the groups as they are if any differs from retail's."""
        want = {}
        for race in range(RACES):
            for slot in range(SLOTS.index('head'), SLOTS.index('sub') + 1):
                groups = self.gear[race][slot]
                retail = 608 if slot < SLOTS.index('main') else 1196
                if sum(c for _, c in groups[:-1]) != retail or \
                        groups[-1][1] != 64:
                    return
                first = GEAR_FIRST + (race * len(SLOTS) + slot) * GEAR_MOST
                want[race, slot] = (first + retail, GEAR_MOST - retail)
        for (race, slot), last in want.items():
            self.gear[race][slot][-1] = last

    def gear_file(self, race, slot, model):
        """The file of a race's model in a slot (race from 1), or None."""
        for first, count in self.gear[race - 1][slot]:
            if model < count:
                return first + model if first else None
            model -= count
        return None


def character(client, race, look):
    """The files of a character: its skeleton and motion files (the race
    file and the four after it), and each slot's mesh file (None for an
    empty weapon slot).
    """
    if not 1 <= race <= RACES:
        raise SystemExit(f'race {race} is not a player race (1 to {RACES})')
    base = client.race_files[race]
    gear = []
    for slot, word in enumerate(look):
        model = word & 0xfff
        weapon = slot >= SLOTS.index('main')
        gear.append(None if weapon and not model else
                    client.gear_file(race, slot, model))
    return [base + k for k in range(5)], gear


def parse_look(text):
    """Nine numbers, hex or decimal, split by commas."""
    look = [int(x, 0) for x in text.split(',')]
    if len(look) != len(SLOTS):
        names = ','.join(SLOTS)
        raise SystemExit(f'a look is {len(SLOTS)} numbers, {names}')
    return look


def main():
    if len(sys.argv) != 4:
        raise SystemExit(__doc__.split('\n\n', maxsplit=1)[0])
    files = Files(sys.argv[1])
    motions, gear = character(Client(), int(sys.argv[2]),
                              parse_look(sys.argv[3]))
    for k, n in enumerate(motions):
        print(f'race file +{k}: {n} {files.path(n)}')
    for slot, n in zip(SLOTS, gear):
        where = files.path(n) if n is not None else '-'
        print(f'{slot}: {n} {where}')


if __name__ == '__main__':
    main()
