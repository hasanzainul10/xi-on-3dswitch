"""The tables the NDS build reads, from LandSandBoat's own files.

  py -3.12 tools/tables_nds.py <LandSandBoat folder> <out folder>

The folder is a checkout of LandSandBoat's server, or just the files
of it this reads (FILES). No database is needed.

Most monsters are in each zone's data/zones/<zone>/mobs.yaml, the rest
in the sql tables. A spawn there has a place (at) or a region, a
polygon in the zone's regions.yaml whose corners are on the ground:
each corner is a place a monster stands. tools/map_nds.py needs only
one place a piece of the navmesh, so a place is kept only when none
before it is in the same PLACE_CELL yalms.

Out, a line a row, tabs between:

  zones.tsv    a zone's number, name and type (1 town, 2 field,
               4 dungeon, 256 instanced, 0 none), for
               tools/build_all_nds.py --tables
  places.tsv   a zone, x, y and z where a monster stands
  mobs.tsv     a zone and a monster's model there, as a Look (40 hex
               digits), once each, for tools/monster_nds.py --mobs.
               Zone 0 (NO_ZONE) has those that no zone spawns: trusts,
               pets and what a fight or an event calls
  parts.txt    every face and every gear model of each race, for
               tools/build_sprites_nds.py
  npc_list.sql every NPC as an npc_list row, for the tools' --npcs:
               the sql table holds only some of them, the rest are in
               each zone's npcs.yaml

LandSandBoat is GPL-3.0. These tables hold only numbers and names
taken from it.
"""
import argparse
import glob
import os
import re
import sys

# what this reads, as patterns in LandSandBoat's archive
FILES = ['sql/zone_settings.sql', 'sql/mob_spawn_points.sql',
         'sql/mob_groups.sql', 'sql/mob_pools.sql',
         'sql/item_equipment.sql', 'data/zones/*/zone.yaml',
         'data/zones/*/mobs.yaml', 'data/zones/*/regions.yaml',
         'sql/npc_list.sql', 'data/zones/*/npcs.yaml']
# zone.yaml's type to the numbers the tools read
ZONE_TYPES = {'city': 1, 'outdoors': 2, 'dungeon': 4, 'dynamis': 128,
              'instanced': 256}
# item_equipment's slot bits to the parts file's slot: the armour, then
# the main hand (which may also go in the off hand), off hand and ranged
SLOTS = {16: 1, 32: 2, 64: 3, 128: 4, 256: 5, 1: 6, 3: 6, 2: 7, 4: 8}
RACES = range(1, 9)
FACES = range(32)
# yalms: tools/map_nds.py takes a piece within NPC_REACH (3) of a place
PLACE_CELL = 16
# npcs.yaml's look types to the Look's first two bytes, its size. A
# ship with a model is size 0, like a standard look.
LOOK_SIZES = {'standard': 0, 'equipped': 1, 'door': 2, 'elevator': 3,
              'ship': 4, 'automaton': 6, 'chocobo': 7}
GEAR = ['head', 'body', 'hands', 'legs', 'feet', 'main', 'sub', 'ranged']


def rows(lsb, table):
    """The rows of table's INSERT lines in sql/<table>.sql, as lists of
    the values' text (quotes taken off).
    """
    path = os.path.join(lsb, 'sql', f'{table}.sql')
    with open(path, encoding='utf-8', errors='replace') as f:
        text = f.read()
    value = re.compile(r"'((?:[^'\\]|\\.)*)'|([^,]+)")
    out = []
    for m in re.finditer(rf"INSERT INTO `{table}` VALUES \((.*?)\);",
                         text):
        out.append([a if a or not b else b.strip()
                    for a, b in value.findall(m.group(1))])
    return out


def folder_of(name):
    """A zone's folder in data/zones, from its zone_settings name."""
    return re.sub(r'[^a-z0-9]+', '_', name.lower()).strip('_')


def zone_files(lsb, name):
    """Each zone's number and the text of its data/zones/<zone>/name,
    for the zones that have one.
    """
    ids = {folder_of(r[3]): int(r[0]) for r in rows(lsb, 'zone_settings')}
    for path in sorted(glob.glob(os.path.join(lsb, 'data', 'zones', '*',
                                              name))):
        zone = ids.get(os.path.basename(os.path.dirname(path)))
        if zone is not None:
            with open(path, encoding='utf-8') as f:
                yield zone, f.read()


def zones(lsb):
    """(number, name, type) of each zone."""
    types = {}
    for zone, text in zone_files(lsb, 'zone.yaml'):
        m = re.search(r'^type:\s*\[\s*(\w+)', text, re.M)
        types[zone] = ZONE_TYPES.get(m.group(1), 0) if m else 0
    return [(int(r[0]), r[3], types.get(int(r[0]), 0))
            for r in rows(lsb, 'zone_settings')]


def zone_of(mobid):
    return int(mobid) >> 12 & 0xFFF


def section(text, name):
    """The lines of a top-level section of a yaml file."""
    m = re.search(rf'^{name}:\s*\n(.*?)(?=^\S|\Z)', text, re.M | re.S)
    return m.group(1) if m else ''


def points(text):
    """The numbers of each [x, y, z] in text."""
    return [tuple(v.strip() for v in m.split(','))
            for m in re.findall(r'\[\s*(-?[\d.]+\s*,\s*-?[\d.]+\s*,'
                                r'\s*-?[\d.]+)', text)]


def thinned(found):
    """found's places in order, without those in the cell of one before."""
    seen = set()
    out = []
    for p in found:
        key = (p[0],) + tuple(int(float(v) // PLACE_CELL) for v in p[1:])
        if key not in seen:
            seen.add(key)
            out.append(p)
    return out


def places(lsb):
    """(zone, x, y, z) of each place a monster stands."""
    out = [(zone_of(r[0]), r[7], r[8], r[9])
           for r in rows(lsb, 'mob_spawn_points')]
    regions = dict(zone_files(lsb, 'regions.yaml'))
    for zone, text in zone_files(lsb, 'mobs.yaml'):
        spawns = section(text, 'spawns')
        out += [(zone,) + p for p in
                points('\n'.join(re.findall(r'^ +at:(.*)', spawns, re.M)))]
        shapes = re.split(r'^  (\w+):\s*$',
                          section(regions.get(zone, ''), 'regions'),
                          flags=re.M)
        shapes = dict(zip(shapes[1::2], shapes[2::2]))
        for name in sorted(set(re.findall(r'^ +region:\s*(\w+)', spawns,
                                          re.M))):
            out += [(zone,) + p for p in points(shapes.get(name, ''))]
    return thinned(out)


def model_look(model):
    """A monster's Look of a model number, as the sql tables give it."""
    return f'0000{model & 0xFF:02X}{model >> 8:02X}' + '00' * 16


# mobs.tsv's zone for a monster of no zone
NO_ZONE = 0


def mobs(lsb):
    """(zone, Look) of each kind of monster a zone spawns, once each, and
    (NO_ZONE, Look) of each kind none does."""
    pools = {r[0]: r[4][2:].upper() for r in rows(lsb, 'mob_pools')}
    groups = {(r[2], r[0]): r[1] for r in rows(lsb, 'mob_groups')}
    out = set()
    for r in rows(lsb, 'mob_spawn_points'):
        zone = zone_of(r[0])
        look = pools.get(groups.get((str(zone), r[4])))
        if look:
            out.add((zone, look))
    for zone, text in zone_files(lsb, 'mobs.yaml'):
        for model in re.findall(r'look:\s*\n\s*type:\s*standard\s*\n'
                                r'\s*model:\s*(\d+)',
                                section(text, 'templates')):
            out.add((zone, model_look(int(model))))
    spawned = {look for _, look in out}
    out.update((NO_ZONE, look) for look in pools.values()
               if look not in spawned)
    return sorted(out)


def parts(lsb):
    """(race, slot, model) of every face and gear model."""
    models = {(SLOTS[int(r[8])], int(r[5]))
              for r in rows(lsb, 'item_equipment') if int(r[8]) in SLOTS}
    out = [(race, 0, face) for race in RACES for face in FACES]
    out += [(race, slot, model) for race in RACES
            for slot, model in sorted(models)]
    return out


def yaml_look(fields):
    """The Look (40 hex digits) of an npcs.yaml look's fields."""
    def u16(v):
        return f'{v & 0xFF:02X}{v >> 8:02X}'
    num = {k: int(v) for k, v in fields.items() if v.isdigit()}
    size = 0 if 'model' in num else LOOK_SIZES.get(fields.get('type'), 0)
    if fields.get('type') in ('equipped', 'chocobo'):
        look = (u16(size) + f"{num.get('face', 0):02X}"
                f"{num.get('race', 0):02X}"
                + ''.join(u16(num.get(slot, 0)) for slot in GEAR))
    else:
        look = u16(size) + u16(num.get('model', 0))
    return look.ljust(40, '0')


def npc_row(npcid, block):
    """An npc_list INSERT line of an npcs.yaml entry. Only the columns
    the tools read are its own: the rest are the table's defaults."""
    def field(name, default=''):
        m = re.search(rf'^ {{4,6}}{name}:[ \t]*(.*?)\s*$', block, re.M)
        return m.group(1).strip('"\'') if m else default
    at = [v.strip() for v in field('at', '[0, 0, 0]').strip('[]').split(',')]
    x, y, z = (at + ['0'] * 3)[:3]
    rot = at[3] if len(at) > 3 else '0'
    look = re.search(r'^( +)look:\s*\n((?:\1  .*\n?)*)', block, re.M)
    fields = dict(re.findall(r'^ +(\w+):[ \t]*(\w+)',
                             look.group(2) if look else '', re.M))
    script = field('script').replace("'", '')
    shown = field('display_name', script).replace("'", '')
    flags = field('entity_flags', '0')
    prefix = field('name_prefix', '0')
    widescan = 0 if field('widescan') == 'false' else 1
    return (f"INSERT INTO `npc_list` VALUES ({npcid},'{script}','{shown}',"
            f"{rot},{x},{y},{z},{field('moving', '0')},50,50,0,0,0,0,"
            f'{flags},0x{yaml_look(fields)},{prefix},NULL,{widescan});')


def npc_list(lsb):
    """Every NPC's npc_list line: npcs.yaml's, then the sql table's for
    the NPCs no npcs.yaml has."""
    out = {}
    for path in sorted(glob.glob(os.path.join(lsb, 'data', 'zones', '*',
                                              'npcs.yaml'))):
        with open(path, encoding='utf-8') as f:
            entries = re.split(r'^  (\d+):[ \t]*$', section(f.read(), 'npcs'),
                             flags=re.M)
        for npcid, block in zip(entries[1::2], entries[2::2]):
            out[int(npcid)] = npc_row(npcid, block)
    path = os.path.join(lsb, 'sql', 'npc_list.sql')
    with open(path, encoding='utf-8', errors='replace') as f:
        for line in f:
            m = re.match(r'INSERT INTO `npc_list` VALUES \((\d+),', line)
            if m and int(m.group(1)) not in out:
                out[int(m.group(1))] = line.rstrip('\n')
    return [out[k] for k in sorted(out)]


def write(path, table):
    with open(path, 'w', encoding='utf-8', newline='\n') as f:
        for row in table:
            f.write('\t'.join(str(v) for v in row) + '\n')


def main():
    ap = argparse.ArgumentParser(
        description=__doc__.split('\n', maxsplit=1)[0])
    ap.add_argument('lsb')
    ap.add_argument('out')
    args = ap.parse_args()
    os.makedirs(args.out, exist_ok=True)
    write(os.path.join(args.out, 'zones.tsv'), zones(args.lsb))
    write(os.path.join(args.out, 'places.tsv'), places(args.lsb))
    write(os.path.join(args.out, 'mobs.tsv'), mobs(args.lsb))
    with open(os.path.join(args.out, 'parts.txt'), 'w', encoding='utf-8',
              newline='\n') as f:
        f.write('# race slot model: every face and every gear model\n')
        for row in parts(args.lsb):
            f.write(' '.join(str(v) for v in row) + '\n')
    with open(os.path.join(args.out, 'npc_list.sql'), 'w', encoding='utf-8',
              newline='\n') as f:
        f.writelines(line + '\n' for line in npc_list(args.lsb))
    print(f'{args.out}: zones.tsv, places.tsv, mobs.tsv, parts.txt, '
          'npc_list.sql')


if __name__ == '__main__':
    sys.exit(main())
