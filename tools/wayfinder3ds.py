"""The Wayfinder's data for the 3DS client: where each quest and mission
step leads, and the ways between zones.

  py -3.12 tools/wayfinder3ds.py <LandSandBoat checkout> --data <folder>

<folder> is the card's xinet folder as built (chronicle.bin,
chronicle_steps.bin, zones.bin, keyitems.bin, spells.bin, maps/maps.bin;
without the first two, no step has a place);
way.bin is written there. --spells names another spells.bin.

From the LandSandBoat checkout (https://github.com/LandSandBoat/server,
GPL-3.0) it reads each zone's lines and NPCs (data/zones/<zone>/zone.yaml
and npcs.yaml), the zones' numbers (sql/zone_settings.sql), and where
the home point crystals, survival guides and Adoulin's waypoints are
(scripts/globals/homepoint.lua, teleports/survival_guide_map.lua,
waypoint.lua), where each Teleport spell lands
(scripts/globals/teleports.lua), the chocobo stables
(scripts/globals/rental_chocobo.lua and the renters' scripts) and the
zones a chocobo may go (zone.yaml's misc: mount).

A step's place is found from its text, in this order: an NPC it names in
the zone it is in, a map square it gives ("(G-8)"), or the zone alone.
The zone is the one the step names, else the last one an earlier step
of the same entry named, else where the entry starts.

  <folder>/way.bin  "XW3W0005", then how many zone lines, home points,
    survival guides, transports, waypoints, teleports, stables and steps
    (32 bits each) and where the strings start; then each zone line: its
    zone and the zone it leads to (16 bits each), where it is and where
    it puts us (x, z: 4 floats);
    each home point and guide: its number and zone (16 bits each), x, z
    (floats); each transport (TRANSPORTS): its zone and the one it goes
    to (16 bits each), where it leaves and lands (4 floats), its fare in
    gil (32 bits), the key item it needs (16 bits, 0xFFFF none) and the
    trip's seconds with the wait (16 bits); each waypoint: its offset
    (its bit among the unlocked ones, ALWAYS for one always there), zone,
    group and the key item it needs (16 bits each, 0 none: a warp rune's),
    x, z (floats); each teleport (TELEPORTS): its spell, the key item it
    needs and the zone it lands in (16 bits each, 16 of nothing), x, z
    (floats); each stable: its zone and the zone its chocobo starts in
    (16 bits each), the level it asks for and 1 for the dearer price (a
    byte each), 16 bits of nothing, where the renter stands and where we
    start riding (x, z: 4 floats); the zones a chocobo may go (MOUNT_ZONES
    bits, zone 0 the first byte's lowest); each step, by key: its kind
    and area (a byte each), entry (16 bits), the FNV-1a hash of its text
    (32 bits), its zone (16 bits), how it was found (16 bits: 1 an NPC,
    2 a square, 3 the zone alone), x, z (floats) and the name of what is
    there (a string); then the strings.

  <folder>/places.bin  "XW3P0001", how many places (32 bits) and where
    the names start, then each place (PLACE_*): its kind and tags
    (TAG_*, a byte each), its zone (16 bits), x, z (floats) and its
    name's offset (32 bits); then the names. The Wayfinder's search finds
    a place by its name, and goes there as it goes to a step's.

Made from LandSandBoat's data and your own card's files. Keep it on your
own card.
"""
import argparse
import glob
import os
import re
import struct
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import chronicle3ds  # noqa: E402  pylint: disable=wrong-import-position

MAGIC = b'XW3W0005'
PLACES_MAGIC = b'XW3P0001'
# the kinds of place the search finds (platforms/3ds/way.h's)
(PLACE_NPC, PLACE_HOME_POINT, PLACE_GUIDE, PLACE_WAYPOINT, PLACE_DOCK,
 PLACE_STABLE, PLACE_ZONE) = range(1, 8)
# what an NPC does, from its script and name
TAG_SHOP, TAG_GUILD, TAG_MOOGLE, TAG_AUCTION = 1, 2, 4, 8
WP_RUNE = 20  # a warp rune's waypoint group (platforms/3ds/way.c)
MOUNT_ZONES = 320
FOUND_NPC, FOUND_SQUARE, FOUND_ZONE = 1, 2, 3
SQUARE = re.compile(r'\(?\b([A-O])-?(\d{1,2})\b')


def fold(s):
    """A name as compared: lower case, letters and digits only."""
    return re.sub(r'[^a-z0-9]', '', s.lower())


def zone_ids(lsb):
    """Each zone folder's name to its number. A folder has the zone's name
    in lower case, with an underscore for any run of punctuation:
    Vunkerl_Inlet_[S] is vunkerl_inlet_s."""
    out = {}
    text = open(os.path.join(lsb, 'sql', 'zone_settings.sql'),
                encoding='utf-8', errors='replace').read()
    for m in re.finditer(r"VALUES \((\d+),'[^']*',\d+,'([^']+)'\)", text):
        name = re.sub(r'[^a-z0-9]+', '_', m.group(2).lower()).strip('_')
        out[name] = int(m.group(1))
    return out


def floats(text):
    return [float(v) for v in re.findall(r'-?\d+(?:\.\d+)?', text)]


def zone_lines(lsb, ids):
    """(zone, to zone, x, z, to x, to z) for each zone line."""
    out = []
    for path in sorted(glob.glob(os.path.join(lsb, 'data', 'zones', '*',
                                              'zone.yaml'))):
        zone = ids.get(os.path.basename(os.path.dirname(path)))
        text = open(path, encoding='utf-8').read()
        if zone is None or 'zonelines:' not in text:
            continue
        block = text.split('zonelines:', 1)[1]
        for m in re.finditer(r'from:\s*\[([^\]]*)\]\s*\n\s*to:\s*(\w+)\s*'
                             r'\n\s*at:\s*\[([^\]]*)\]', block):
            to = ids.get(m.group(2).lower())
            a, b = floats(m.group(1)), floats(m.group(3))
            if to is not None and len(a) >= 3 and len(b) >= 3:
                out.append((zone, to, a[0], a[2], b[0], b[2]))
    return out


def npcs(lsb):
    """Each zone's NPCs: zone to {folded name: (name, x, z)}."""
    out = {}
    for path in glob.glob(os.path.join(lsb, 'data', 'zones', '*',
                                       'npcs.yaml')):
        parts = re.split(r'\n  (\d+):[ \t]*\n',
                         open(path, encoding='utf-8').read())
        for npcid, body in zip(parts[1::2], parts[2::2]):
            npcid = int(npcid)
            name = re.search(r'display_name:\s*(.+)', body)
            at = re.search(r'\bat:\s*\[([^\]]*)\]', body)
            if not name or not at:
                continue
            name = name.group(1).strip().strip('"\'')
            pos = floats(at.group(1))
            if len(fold(name)) < 4 or len(pos) < 3 or not any(pos[:3]):
                continue
            zone = npcid >> 12 & 0xFFF
            out.setdefault(zone, {}).setdefault(fold(name),
                                                (name, pos[0], pos[2]))
    return out


def homepoints(lsb, zone_names):
    """(number, zone, x, z) for each home point crystal."""
    text = open(os.path.join(lsb, 'scripts', 'globals', 'homepoint.lua'),
                encoding='utf-8').read()
    out = []
    for m in re.finditer(r'\[\s*(\d+)\]\s*=\s*\{[^{}]*dest\s*=\s*\{([^}]*)'
                         r'xi\.zone\.(\w+)', text):
        pos = floats(m.group(2))
        zone = zone_names.get(m.group(3).lower())
        if zone is not None and len(pos) >= 3:
            out.append((int(m.group(1)), zone, pos[0], pos[2]))
    return out


def guides(lsb, zone_names):
    """(number, zone, x, z) for each survival guide."""
    path = os.path.join(lsb, 'scripts', 'globals', 'teleports',
                        'survival_guide_map.lua')
    text = open(path, encoding='utf-8').read()
    out = []
    for m in re.finditer(r'\[(\d+)\]\s*=\s*\{([^{}]*)\}', text):
        body = m.group(2)
        zone = re.search(r'xi\.zone\.(\w+)', body)
        x = re.search(r'posX\s*=\s*(-?[\d.]+)', body)
        z = re.search(r'posZ\s*=\s*(-?[\d.]+)', body)
        if zone and x and z and zone.group(1).lower() in zone_names:
            out.append((int(m.group(1)), zone_names[zone.group(1).lower()],
                        float(x.group(1)), float(z.group(1))))
    return out


# A waypoint always there (Lower Jeuno's, and the warp runes' places):
# no bit says it is unlocked
ALWAYS = 0xFFFF
JEUNO_WAYPOINT, JEUNO_GROUP = 100, 10
# the warp runes' places, one way from any waypoint, each with its rune
RUNES, RUNE_GROUP = range(200, 211), 20
RUNE_NAMES = ("san d'oria", 'bastok', 'windurst', 'selbina', 'mhaura',
              'kazham', 'rabao', 'norg', 'tavnazia', 'whitegate', 'nashmau')
ENIGMATIC = 300


def waypoints(lsb, zone_names, key_items):
    """(offset, zone, group, key item, x, z) for each of Adoulin's
    waypoints with a menu, Lower Jeuno's and the warp runes' places
    (scripts/globals/waypoint.lua). A waypoint's offset is its bit among
    those the waypoint's event says are unlocked; its key item, 0 for
    none, is a rune's."""
    text = open(os.path.join(lsb, 'scripts', 'globals', 'waypoint.lua'),
                encoding='utf-8').read()
    by_name = {n.lower(): k for k, n in key_items.items()}
    out = []
    for m in re.finditer(r'\[\s*(\d+)\]\s*=\s*\{\s*(\d+|nil),\s*(\d+|nil),'
                         r'\s*(?:\d+|nil),\s*\{([^}]*)xi\.zone\.(\w+)', text):
        index, pos = int(m.group(1)), floats(m.group(4))
        zone = zone_names.get(m.group(5).lower())
        if zone is None or len(pos) < 3:
            continue
        if index == JEUNO_WAYPOINT:
            out.append((ALWAYS, zone, JEUNO_GROUP, 0, pos[0], pos[2]))
        elif index in RUNES:
            name = RUNE_NAMES[index - RUNES[0]] + ' warp rune'
            if name in by_name:
                out.append((ALWAYS, zone, RUNE_GROUP, by_name[name],
                            pos[0], pos[2]))
        elif m.group(2) != 'nil' and index < ENIGMATIC:
            out.append((int(m.group(2)), zone, int(m.group(3)), 0, pos[0],
                        pos[2]))
    return out


def names_bin(path):
    """A names table (XI3I0001): number to name."""
    d = open(path, 'rb').read()
    n = struct.unpack_from('<I', d, 8)[0]
    at = 12 + 8 * n
    out = {}
    for k in range(n):
        number, o = struct.unpack_from('<II', d, 12 + 8 * k)
        out[number & 0xFFFF] = d[at + o:d.index(b'\0', at + o)].decode(
            'latin-1')
    return out


def maps_bin(path):
    """Each zone's first map: zone to (scale, offset x, offset y)."""
    d = open(path, 'rb').read()
    out = {}
    for k in range(struct.unpack_from('<I', d, 8)[0]):
        zone, _, number, scale, ox, oy = struct.unpack_from(
            '<HHBBhh', d, 12 + 10 * k)
        if scale and (zone not in out or number == 0):
            out[zone] = (scale, ox, oy)
    return out


def square_place(square, game_map):
    """The middle of a map square ("G", 8) in x, z."""
    scale, ox, oy = game_map
    px = 16 + 32 * (ord(square[0]) - ord('A')) + 16
    py = 16 + 32 * (square[1] - 1) + 16
    return (px + ox) * 5.0 / scale, -(py + oy) * 5.0 / scale


def entries(data):
    """Each entry of chronicle.bin: (kind, area, id, start zone name,
    start NPC, its steps' texts); none without the guides."""
    path = os.path.join(data, 'chronicle.bin')
    if not os.path.exists(path):
        return []
    d = open(path, 'rb').read()
    nareas, _, _, at_areas, at_rows, _, at_steps, at_str = \
        struct.unpack_from('<HHI5I', d, 8)

    def text(o):
        return d[at_str + o:d.index(b'\0', at_str + o)].decode('latin-1')
    out = []
    for a in range(nareas):
        kind, which, n, first, _ = struct.unpack_from('<BBHII', d,
                                                      at_areas + 12 * a)
        for r in range(first, first + n):
            row = struct.unpack_from('<2H3H2B11I2I', d, at_rows + 64 * r)
            nsteps, strs, step = row[6], row[7:18], row[19]
            steps = [text(struct.unpack_from('<I', d,
                                              at_steps + 4 * (step + s))[0])
                     for s in range(nsteps)]
            out.append((kind, which, row[0], text(strs[4]), text(strs[3]),
                        steps))
    return out


MATCHER = struct.calcsize('<BBbBHHIBBBBiii8iI')


def mapped_steps(data):
    """chronicle_steps.bin's step texts by (kind, area, entry); none
    without the guides."""
    path = os.path.join(data, 'chronicle_steps.bin')
    if not os.path.exists(path):
        return {}
    d = open(path, 'rb').read()
    nrows, *counts = struct.unpack_from('<I6I', d, 8)
    at_str = counts[5]
    table = 8 + 4 + 6 * 4 + 4 * sum(counts[:5])

    def text(o):
        return d[at_str + o:d.index(b'\0', at_str + o)].decode('latin-1')

    def skip_matchers(p):
        return p + 1 + d[p] * MATCHER
    out = {}
    for k in range(nrows):
        kind, area, number, at, _ = struct.unpack_from('<BBHII', d,
                                                       table + 12 * k)
        nsteps, ngroups = d[at], d[at + 1]
        p = skip_matchers(at + 5)
        for _ in range(ngroups):
            p = skip_matchers(p + 1)
        for _ in range(2):
            p += 1 + d[p]
        texts = []
        for _ in range(nsteps):
            texts.append(text(struct.unpack_from('<BbBhHHI', d, p)[6]))
            p += struct.calcsize('<BbBhHHI')
            p += 1 + d[p]
            p = skip_matchers(skip_matchers(p))
        out[(kind, area, number)] = texts
    return out


# The airships and ferries: where each leaves from (an NPC's script name in
# the zone's npcs.yaml, or x, z) and lands, the key item it needs by its
# name in keyitems.bin, the fare and the trip's seconds with the wait,
# from LandSandBoat's zone scripts. An airship ride costs 200 gil with the
# pass; a ferry ticket 100 gil, bought at the dock. Kazham has no door:
# its zone puts those who land at -4, 14.
AIRSHIP = ('airship pass', 200, 240)
KAZHAM = ('airship pass for kazham', 200, 240)
FERRY = (None, 100, 600)
# Mhaura's ferry to Aht Urhgan takes a boarding permit with the ticket
PERMIT_FERRY = ('boarding permit', 100, 600)
TRANSPORTS = (
    ('port_jeuno', '_6u4', 'port_san_doria', '_6g9', AIRSHIP),
    ('port_jeuno', '_6ua', 'port_bastok', '_6k8', AIRSHIP),
    ('port_jeuno', '_6ue', 'port_windurst', '_6o6', AIRSHIP),
    ('port_jeuno', '_6u8', 'kazham', (-4.0, 14.0), KAZHAM),
    ('selbina', 'Catus', 'mhaura', 'Albin', FERRY),
    ('mhaura', 'Albin', 'aht_urhgan_whitegate', 'Zarfhid', PERMIT_FERRY),
    ('aht_urhgan_whitegate', 'Muyadah', 'nashmau', 'Sajhra', FERRY),
)


# The White Mage's Teleport spells: the spell's name in spells.bin, the
# gate crystal key item it needs by its name in keyitems.bin, and its
# name in teleports.lua's table of where each lands.
TELEPORTS = (
    ('Teleport-Holla', 'holla gate crystal', 'HOLLA'),
    ('Teleport-Dem', 'dem gate crystal', 'DEM'),
    ('Teleport-Mea', 'mea gate crystal', 'MEA'),
    ('Teleport-Yhoat', 'yhoator gate crystal', 'YHOAT'),
    ('Teleport-Altep', 'altepa gate crystal', 'ALTEP'),
    ('Teleport-Vahzl', 'vahzl gate crystal', 'VAHZL'),
)


def teleports(lsb, spells, key_items):
    """(spell, key item, zone, 0, x, z) for each of TELEPORTS."""
    text = open(os.path.join(lsb, 'scripts', 'globals', 'teleports.lua'),
                encoding='utf-8').read()
    spell_by_name = {n.lower(): k for k, n in spells.items()}
    key_by_name = {n.lower(): k for k, n in key_items.items()}
    out = []
    for spell, key, name in TELEPORTS:
        m = re.search(r'\[ids\.' + name + r'\]\s*=\s*\{([^}]*)\}', text)
        pos = floats(m.group(1)) if m else []
        if (len(pos) < 5 or spell.lower() not in spell_by_name or
                key not in key_by_name):
            print(f'{spell}: not placed')
            continue
        out.append((spell_by_name[spell.lower()], key_by_name[key],
                    int(pos[4]), 0, pos[0], pos[2]))
    return out


def stables(lsb, lua_zone):
    """(zone, to zone, level, dearer, 0, x, z, to x, to z) for each chocobo
    renter. Its zone's row in rental_chocobo.lua gives the level and the
    price, and where a town's chocobo starts. A field's starts by the
    renter. The past's stables ([S]) need a mission we cannot see."""
    text = open(os.path.join(lsb, 'scripts', 'globals',
                             'rental_chocobo.lua'), encoding='utf-8').read()
    rows = {}
    for m in re.finditer(r'\[xi\.zone\.(\w+)\]\s*=\s*\{\s*levelReq\s*=\s*'
                         r'(\d+),[^,]*,\s*premiumCost\s*=\s*(\w+),\s*past\s*='
                         r'\s*(\w+)\s*,\s*pos\s*=\s*(nil|\{[^}]*\})', text):
        name, level, dear, past, pos = m.groups()
        if past == 'true' or name.lower() not in lua_zone:
            continue
        start = None
        if pos != 'nil':
            to = re.search(r'xi\.zone\.(\w+)', pos)
            at = floats(pos.split('xi.zone')[0])
            if to and to.group(1).lower() in lua_zone and len(at) >= 3:
                start = (lua_zone[to.group(1).lower()], at[0], at[2])
        rows[lua_zone[name.lower()]] = (int(level), dear == 'true', start)
    out = []
    for path in sorted(glob.glob(os.path.join(lsb, 'scripts', 'zones', '*',
                                              'npcs', '*.lua'))):
        if 'renterOnTrigger' not in open(path, encoding='utf-8').read():
            continue
        folder = os.path.basename(os.path.dirname(os.path.dirname(path)))
        zone = lua_zone.get(re.sub(r'[^a-z0-9_]', '', folder.lower()))
        if zone not in rows:
            continue
        level, dear, start = rows[zone]
        at = npc_place(lsb, folder.lower(),
                       os.path.splitext(os.path.basename(path))[0])
        if not at:
            print(f'stable {folder}/{os.path.basename(path)}: not placed')
            continue
        to_zone, to_x, to_z = start or (zone, *at)
        out.append((zone, to_zone, level, int(dear), 0, *at, to_x, to_z))
    return out


def mount_zones(lsb, ids):
    """The zones a chocobo may go, as MOUNT_ZONES bits."""
    bits = bytearray(MOUNT_ZONES // 8)
    for path in glob.glob(os.path.join(lsb, 'data', 'zones', '*',
                                       'zone.yaml')):
        zone = ids.get(os.path.basename(os.path.dirname(path)))
        misc = re.search(r'^misc:\s*\[([^\]]*)\]',
                         open(path, encoding='utf-8').read(), re.M)
        if (zone is not None and zone < MOUNT_ZONES and misc and
                'mount' in re.split(r'[\s,]+', misc.group(1))):
            bits[zone // 8] |= 1 << zone % 8
    return bytes(bits)


def npc_rows(lsb):
    """(zone, name, x, z, tags) for each named NPC, one of a name a zone.
    Its script's folder is found by its folded name, as the data's
    folders are spelled otherwise (abyssea_altepa, Abyssea-Altepa)."""
    scripts = {fold(d): os.path.join(lsb, 'scripts', 'zones', d)
               for d in os.listdir(os.path.join(lsb, 'scripts', 'zones'))}
    out, seen = [], set()
    for path in sorted(glob.glob(os.path.join(lsb, 'data', 'zones', '*',
                                              'npcs.yaml'))):
        folder = scripts.get(fold(os.path.basename(os.path.dirname(path))))
        parts = re.split(r'\n  (\d+):[ \t]*\n',
                         open(path, encoding='utf-8').read())
        for npcid, body in zip(parts[1::2], parts[2::2]):
            name = re.search(r'display_name:\s*(.+)', body)
            at = re.search(r'\bat:\s*\[([^\]]*)\]', body)
            script = re.search(r'script:\s*(\S+)', body)
            if not name or not at:
                continue
            name = name.group(1).strip().strip('"\'')
            pos = floats(at.group(1))
            zone = int(npcid) >> 12 & 0xFFF
            # home points and guides come from their own lists; doors
            # are not places to go to
            if (len(fold(name)) < 3 or len(pos) < 3 or not any(pos[:3]) or
                    (zone, fold(name)) in seen or
                    fold(name).startswith(('homepoint', 'survivalguide',
                                           'door'))):
                continue
            seen.add((zone, fold(name)))
            tags = (TAG_MOOGLE if 'moogle' in fold(name) else 0) | (
                TAG_AUCTION if 'auction' in fold(name) else 0)
            lua = (os.path.join(folder, 'npcs', script.group(1) + '.lua')
                   if folder and script else None)
            if lua and os.path.exists(lua):
                text = open(lua, encoding='utf-8', errors='replace').read()
                tags |= TAG_SHOP if 'xi.shop' in text else 0
                tags |= TAG_GUILD if 'generalGuild' in text else 0
            out.append((zone, name, pos[0], pos[2], tags))
    return out


def places_bin(lsb, parts):
    """places.bin: every named NPC, home point, guide, waypoint, dock,
    stable and zone, with how many of each kind."""
    zone_name = parts['zone_names']
    rows = [(PLACE_NPC, tags, zone, x, z, name)
            for zone, name, x, z, tags in npc_rows(lsb)]
    per_zone = {}
    for _, zone, x, z in sorted(parts['hps']):
        per_zone[zone] = per_zone.get(zone, 0) + 1
        rows.append((PLACE_HOME_POINT, 0, zone, x, z,
                     f'Home Point #{per_zone[zone]}'))
    rows += [(PLACE_GUIDE, 0, zone, x, z, 'Survival Guide')
             for _, zone, x, z in parts['sgs']]
    rows += [(PLACE_WAYPOINT, 0, zone, x, z,
              'Warp rune' if group == WP_RUNE else 'Waypoint')
             for _, zone, group, _, x, z in parts['stops']]
    for zone, to, x, z, _, _, _, key, _ in parts['rides']:
        how = 'Ferry' if key == 0xFFFF else 'Airship'
        dest = zone_name.get(to, '?')
        rows.append((PLACE_DOCK, 0, zone, x, z, f'{how} to {dest}'))
    rows += [(PLACE_STABLE, 0, rent[0], rent[5], rent[6], 'Chocobo stable')
             for rent in parts['rents']]
    rows += [(PLACE_ZONE, 0, zone, 0.0, 0.0, name)
             for zone, name in sorted(zone_name.items())
             if zone < 1024 and name and name != '?']
    names = chronicle3ds.Strings()
    body = bytearray()
    for kind, tags, zone, x, z, name in rows:
        body += struct.pack('<BBH2fI', kind, tags, zone, x, z, names(name))
    head = PLACES_MAGIC + struct.pack('<2I', len(rows), 16 + len(body))
    counts = {}
    for row in rows:
        counts[row[0]] = counts.get(row[0], 0) + 1
    return bytes(head + body + names.blob), counts


def npc_place(lsb, zone, script):
    """x, z of the NPC with this script name in a zone's npcs.yaml."""
    text = open(os.path.join(lsb, 'data', 'zones', zone, 'npcs.yaml'),
                encoding='utf-8').read()
    m = re.search(r'script:\s*' + re.escape(script) +
                  r'\s*\n(?:.*\n){0,2}?\s*at:\s*\[([^\]]*)\]', text)
    pos = floats(m.group(1)) if m else []
    return (pos[0], pos[2]) if len(pos) >= 3 else None


def transports(lsb, ids, key_items):
    """Each trip of TRANSPORTS, both ways: (zone, to zone, x, z, to x,
    to z, gil, key item, seconds)."""
    by_name = {n.lower(): k for k, n in key_items.items()}
    out = []
    for a, a_at, b, b_at, (item, gil, seconds) in TRANSPORTS:
        pa = a_at if isinstance(a_at, tuple) else npc_place(lsb, a, a_at)
        pb = b_at if isinstance(b_at, tuple) else npc_place(lsb, b, b_at)
        if a not in ids or b not in ids or not pa or not pb:
            print(f'transport {a} to {b}: not placed')
            continue
        key = by_name.get(item, 0xFFFF) if item else 0xFFFF
        out.append((ids[a], ids[b], *pa, *pb, gil, key, seconds))
        out.append((ids[b], ids[a], *pb, *pa, gil, key, seconds))
    return out


class Places:
    """Finds the place a step leads to."""

    def __init__(self, zone_by_name, people, maps):
        self.zones = sorted(((fold(n), z) for n, z in zone_by_name.items()
                             if len(fold(n)) >= 4), key=lambda t: -len(t[0]))
        self.people = people
        self.maps = maps

    def zone_in(self, text):
        f = fold(text)
        return next((z for n, z in self.zones if n in f), None)

    def npc_in(self, text, zone):
        f = fold(text)
        found = [v for k, v in self.people.get(zone, {}).items() if k in f]
        return max(found, key=lambda v: len(v[0])) if found else None

    def __call__(self, text, zone):
        """(zone, found, x, z, name) or None; and the zone now."""
        zone = self.zone_in(text) or zone
        if zone is None:
            return None, zone
        npc = self.npc_in(text, zone)
        if npc:
            return (zone, FOUND_NPC, npc[1], npc[2], npc[0]), zone
        square = SQUARE.search(text)
        if square and zone in self.maps and 1 <= int(square.group(2)) <= 15:
            x, z = square_place((square.group(1), int(square.group(2))),
                                self.maps[zone])
            return (zone, FOUND_SQUARE, x, z,
                    f'({square.group(1)}-{square.group(2)})'), zone
        return (zone, FOUND_ZONE, 0.0, 0.0, ''), zone


def build(lsb, data, spells_bin):
    ids = zone_ids(lsb)
    game_names = names_bin(os.path.join(data, 'zones.bin'))
    zone_by_name = {n: z for z, n in game_names.items() if n and n != '?'}
    # the scripts name zones as xi.zone.SOUTHERN_SAN_DORIA
    lua_zone = {re.sub(r'[^a-z0-9_]', '', name): number
                for name, number in ids.items()}
    places = Places(zone_by_name, npcs(lsb),
                    maps_bin(os.path.join(data, 'maps', 'maps.bin')))
    mapped = mapped_steps(data)
    strings = chronicle3ds.Strings()
    steps = {}
    how = {FOUND_NPC: 0, FOUND_SQUARE: 0, FOUND_ZONE: 0, 0: 0}
    for kind, area, number, start_zone, start_npc, texts in entries(data):
        zone = places.zone_in(start_zone) if start_zone else None
        texts = mapped.get((kind, area, number), []) + texts
        for text in texts:
            if not text:
                continue
            found, zone = places(text, zone)
            if not found and start_npc:
                found, _ = places(start_npc, zone)
            key = (kind, area, number, chronicle3ds.fnv1a(text))
            if key in steps:
                continue
            how[found[1] if found else 0] += 1
            if found:
                steps[key] = found
    lines = zone_lines(lsb, ids)
    hps = homepoints(lsb, lua_zone)
    sgs = guides(lsb, lua_zone)
    rides = transports(lsb, ids,
                       names_bin(os.path.join(data, 'keyitems.bin')))
    out = bytearray()
    for line in lines:
        out += struct.pack('<HH4f', *line)
    for number, zone, x, z in hps + sgs:
        out += struct.pack('<HH2f', number, zone, x, z)
    for ride in rides:
        out += struct.pack('<HH4fIHH', *ride)
    stops = waypoints(lsb, lua_zone,
                      names_bin(os.path.join(data, 'keyitems.bin')))
    for stop in stops:
        out += struct.pack('<4H2f', *stop)
    casts = teleports(lsb, names_bin(spells_bin),
                      names_bin(os.path.join(data, 'keyitems.bin')))
    for cast in casts:
        out += struct.pack('<4H2f', *cast)
    rents = stables(lsb, lua_zone)
    for rent in rents:
        out += struct.pack('<HHBBH4f', *rent)
    mounts = mount_zones(lsb, ids)
    out += mounts
    for key in sorted(steps):
        zone, found, x, z, name = steps[key]
        out += struct.pack('<BBHIHH2fI', *key, zone, found, x, z,
                           strings(name))
    head = MAGIC + struct.pack('<9I', len(lines), len(hps), len(sgs),
                               len(rides), len(stops), len(casts),
                               len(rents), len(steps), 8 + 36 + len(out))
    parts = {'zone_names': game_names, 'hps': hps, 'sgs': sgs,
             'rides': rides, 'stops': stops, 'rents': rents}
    return (bytes(head + out + strings.blob), how,
            (len(lines), len(hps), len(sgs), len(rides), len(stops),
             len(casts), len(rents), sum(bin(b).count('1') for b in mounts)),
            parts)


def main():
    ap = argparse.ArgumentParser(
        description=__doc__.split('\n', maxsplit=1)[0])
    ap.add_argument('lsb')
    ap.add_argument('--data', required=True)
    ap.add_argument('--spells')
    args = ap.parse_args()
    blob, how, counts, parts = build(args.lsb, args.data, args.spells or
                                     os.path.join(args.data, 'spells.bin'))
    nlines, nhps, nsgs, nrides, nstops, ncasts, nrents, nmounts = counts
    path = os.path.join(args.data, 'way.bin')
    with open(path, 'wb') as f:
        f.write(blob)
    total = sum(how.values())
    print(f'{nlines} zone lines, {nhps} home points, {nsgs} guides, '
          f'{nrides} airship and ferry trips, {nstops} waypoints, '
          f'{ncasts} teleports, {nrents} chocobo stables, {nmounts} zones '
          'to ride in')
    print(f'{total} steps: {how[FOUND_NPC]} at an NPC, {how[FOUND_SQUARE]} '
          f'at a map square, {how[FOUND_ZONE]} at a zone only, {how[0]} '
          f'with no place; {len(blob) // 1024} KB in {path}')
    blob, kinds = places_bin(args.lsb, parts)
    path = os.path.join(args.data, 'places.bin')
    with open(path, 'wb') as f:
        f.write(blob)
    print(f'{sum(kinds.values())} places ({kinds.get(PLACE_NPC, 0)} NPCs, '
          f'{kinds.get(PLACE_ZONE, 0)} zones); {len(blob) // 1024} KB in '
          f'{path}')


if __name__ == '__main__':
    main()
