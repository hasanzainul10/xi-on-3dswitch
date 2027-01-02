#!/usr/bin/env python3
"""A tiny FFXI server with fixed data: sign in, pick the one character, be in a zone.

It is for performance testing. There is no database, no NPCs, no mobs and no game logic: one
account with a fixed session hash, one simulated character, and enough of the lobby and the zone
protocol to log in, stand in a zone and change zones.

  python3 tools/replay/staticserver.py --huffman <dir with compress.dat> [--zone 246] [--name Tester]
                                [--config char.json] [--sql <dir with zonelines.sql, zone_settings.sql>]

then start the game against it:

  FFXI_LSB_SESSION=1:<hash> build/host64 ... --server 127.0.0.1      (no auth exchange), or
  build/host64 ... --server 127.0.0.1 --user anything                 (any name and password work)

Ports (a LandSandBoat server's): 54231 auth (TLS, needs the openssl command for its certificate),
54230 login data (TCP), 54001 lobby (TCP), 54230 zone (UDP).

In the zone, chat commands (say them, e.g. "!zone 245"):
  !zone <id> [x y z [rot]]   change zone (to a known position for the zone, or the one given)
  !mog <room> [zone [exit]]  into a Mog House room, by its model (0x121 a
                             San d'Oria native's, 0x267 to 0x26A upstairs);
                             exit is the door's MyRoomExitBit (0 none)
  !mogmenu                   the Moogle's menu (0x02E)
  !timer <s> [warn s]        a battlefield's countdown (0x075); 0 ends it
  !pet <name>|off [hp% tp]   our pet's line (0x068)
  !named <line> <name>       the zone's dialogue line naming name (0x027)
  !ghost                     an NPC's update without its spawn; sent whole
                             when the client asks for it (0x016)
  !cs <event> [s0 ...]       an event of the zone's, with strings (0x033)
  !drop <item> [count]       an item into the treasure pool (0x0D2); a lot
                             (0x041) wins it 5 s later, a pass (0x042) loses
                             it (0x0D3)
  !die [raise|tractor]       we die; and 8 s later a Raise or a Tractor is
                             offered (0x0F9), as !raise and !tractor do
  !multi                     an action of two hits with spikes, then a spell
                             on three targets (0x028)
  !std <n> [v ...]           standard message n (0x009): numbers are its
                             Para0 on, words its string2 and string3
  !sys <n> [a [b]]           standard message n with two numbers (0x053)
  !hp <k> <hp> [mp tp]       party member k's HP line (0x0DF)
  !leave <k>                 party member k leaves (0x0C8 without them)
  !trustgone <k>             trust k despawns (0x00E flag 0x20, then 0x0C8)
  !trustback <k>             trust k called again, with a new id
  !pos <x> <y> <z> [rot]     move within the zone (re-enters the zone at that position)
  !wpos <x> <y> <z> [mode]   move within the zone as setPos does (0x05B)
  !where                     print the zone and position
  !buffs [id ...]            show these effects' icons (none: clear them),
                             the first ending in 45 s, the rest in 5 minutes
  !pbuffs <k> [id ...]       party member k's effects (0x076)
  !menu <kind>|all           open a menu of each kind (tools/replay/menutest.py)
  !fxtarget <x> <y> <z> [model]  a monster there, which !cast and !act hit
  !act <category> <anim> [message]  an action (0x028) of that category at
                             it, or at us: 1 a melee hit (67 critical), 3 a
                             weapon skill, 6 an ability, 14 a dance, 15 a ward
  !area <category> <anim> [us]  the same at each monster of the config's
                             npcs, or at us and the config's others
  !main <model>              hold another main hand weapon
FFXI_STATIC_DEBUG=1 logs every zone packet the client sends.
Zone lines work when --sql points at a LandSandBoat sql/ folder (zonelines.sql); its
zone_settings.sql adds each zone's music.

The zone protocol's compression is a fixed Huffman code that the client builds in memory. It is
not shipped here: --huffman (or FFXI_HUFFMAN) names a folder holding it as compress.dat, the 2048
byte table every LandSandBoat install has in res/.

Protocol layouts follow atom0s's XiPackets documentation and the LandSandBoat server.
"""
import argparse
import hashlib
import json
import math
import os
import random
import re
import socket
import ssl
import struct
import subprocess
import sys
import threading
import time

import menutest

LOG_LOCK = threading.Lock()
DEBUG = bool(os.environ.get('FFXI_STATIC_DEBUG'))


def log(tag, msg):
    with LOG_LOCK:
        print(f'{time.strftime("%H:%M:%S")} [{tag}] {msg}', flush=True)


def md5(b):
    return hashlib.md5(b).digest()


# --- the character ------------------------------------------------------------------------------

# Where a character can stand in a few zones (x, y = height, z, rotation 0-255), for !zone without a
# position when there is no zonelines.sql to find one.
KNOWN_POSITIONS = {
    50: (-11.0, 2.0, -142.0, 192),   # Aht Urhgan Whitegate
    100: (-126.0, -62.0, 273.0, 99),  # West Ronfaure
    118: (111.5, 0.5, -137.3, 0),    # Buburimu Peninsula
    231: (0.0, 0.0, -13.0, 192),     # Northern San d'Oria
    232: (-1.0, 0.0, 44.0, 128),     # Port San d'Oria
    236: (-36.0, 7.0, -58.0, 194),   # Port Bastok
    246: (-87.0, 12.0, 116.0, 128),  # Port Jeuno
}

DEFAULT_CHAR = {
    'name': 'Tester',
    'char_id': 0x10001,     # also the content id
    'account_id': 1,
    'race': 1,              # 1 Hume male .. 8 Galka
    'face': 1,
    'size': 0,              # 0 small, 1 medium, 2 large
    'nation': 0,            # 0 San d'Oria, 1 Bastok, 2 Windurst
    'main_job': 1,          # 1 WAR
    'main_level': 99,
    'sub_job': 0,
    'sub_level': 0,
    'hp': 1500, 'mp': 0,
    # True: every spell learned, for casting from the menu
    'all_spells': False,
    'all_key_items': False,  # True: every key item held, every map among them
    # the quest and mission logs: {log type: [the bits set]},
    # e.g. {"0x50": [0, 1]}
    'logs': {},
    # the missions under way (the 0xFFFF log): its eight 32-bit words
    'missions': [0] * 8,
    # how the 19 conquest regions stand: {"owners": [0 none, 1 San d'Oria,
    # 2 Bastok, 3 Windurst, 4 beastmen, ...], "tally": days to the tally,
    # "points": our conquest points}
    'conquest': {},
    # True: made-up levels, skills, merits, job points and currencies
    'status_demo': False,
    # what is worn: [[equip slot, inventory slot], ...] (2 ranged, 3 ammo)
    'worn': [],
    # the inventory: [item id, count] for slots 1 on. Sorting and
    # synthesis change it (a synthesis makes one of its first ingredient)
    'items': [],
    # other players beside the character, to see them drawn: each
    # {"name", "race", "face", "dx", "dz"} in the character's gear, its
    # own main hand model if "main", and "party": {"hp", "mp", "tp",
    # "hpp", "mpp", "hp_max", "jobs": [main, level, sub, level],
    # "party_no": its party in an alliance, 0 ours} for one in the party,
    # and "bazaar": [[item, count, price], ...] for one who sells
    'others': [],
    # in a Mog House from the first zone-in: its room's model, as !mog
    # takes it, and the town whose areas its door offers (0 none)
    'mog': 0,
    'weather': 0,  # the zone's weather at sign-in, as !weather takes it
    'mog_exit': 0,
    'mog_2f': False,  # the 2F open (0x067's MogExpansionFlag)
    # visiting another's Mog House: the host's id (0x067's +0x20, 0
    # ours), and ours open to visitors (+0x24)
    'mog_host': 0,
    'mog_open': False,
    # pieces in the Mog Safes: each [bag, slot, item, extra data in hex
    # (24 bytes: 40 in byte 1 installed, bytes 6 to 9 column, level, row
    # and rotation)]
    'furniture': [],
    # trusts in our party, sent as LandSandBoat sends them (a dynamic
    # entity, its first 0x00E the long one with flags 0x57): each
    # {"name", "race", "face", "dx", "dz", "index"} in the character's gear
    'trusts': [],
    # status effect ids shown as our icons from the start (!buffs sets
    # them too)
    'buffs': [],
    # NPCs of one model beside the character: each {"model", "name",
    # "dx", "dz", "monster", "claim", "index"}; a monster is one to fight
    # and cast at, claimed by the id "claim" when it is there; "index" is
    # its place in the zone's list of NPCs, which names it
    'npcs': [],
    # spells the character casts by itself at the first monster of npcs,
    # one each "every" seconds, round and round: {"spells": [[spell,
    # animation], ...], "every": 10}. An entry of four is a weapon skill,
    # job ability or ranged shot: [category (3, 6 or 2), its number,
    # animation, message]
    'autocast': {},
    # the character engaged with the first monster of npcs, a melee
    # round each "every" seconds while it is not casting, round the
    # messages (1 a hit, 67 a critical hit, 15 a miss): {"every": 3,
    # "messages": [1, 67, 15]}. A message may be [message, added], added
    # as action_packet's: [1, [1, 0, 20, 163]] a hit with en-fire's burst
    'autoattack': {},
    # a fight of the other players and the monsters of npcs, to load the
    # client: each "every" seconds one of them acts. A player swings at a
    # monster (a hit, a critical hit, a miss or a hit with en-fire), or
    # one time in "skill_one_in" uses a weapon skill of "skills" ([number,
    # animation] each) or casts a spell of "spells" ([spell, animation]
    # each); a monster swings at a player or the character.
    # {"every": 0.4, "skill_one_in": 8, "skills": [], "spells": []}
    'brawl': {},
    # the abilities known (0x0AC), each kind a list of numbers: {"job":
    # [...], "skills": [...], "pet": [...], "traits": [...]}. A job
    # ability used starts a recast of RECAST_SECONDS (0x119).
    'abilities': {},
    # a trust spell's model when it calls its trust: {"940": 3044}; any
    # other is TRUST_MODEL
    'trust_models': {},
    # how long a spell takes to cast, in seconds; None: CAST_SECONDS
    'cast_seconds': None,
    'zone': 246,
    'pos': None,            # [x, y, z, rot]; None: a known position for the zone
    # equipment model ids (the game's look ids, not item ids)
    'head': 0, 'body': 8, 'hands': 8, 'legs': 8, 'feet': 8, 'main': 0, 'sub': 0, 'ranged': 0,
    'speed': 50,            # 40 normal walk speed, 50 a little faster
    'server_name': 'Static',
}


class Zones:
    """What --sql gives, from a LandSandBoat sql/ folder.

    Its zone lines, zone music and each spell's animation.
    """

    def __init__(self, sql_dir):
        self.lines = {}  # zone line id -> (to_zone, x, y, z, rot)
        self.music = {}  # zone -> (day, night, solo, party)
        self.names = {}
        self.animations = {}  # spell -> the animation its result shows
        if not sql_dir:
            return
        num = r'(-?[\d.]+)'
        try:
            with open(os.path.join(sql_dir, 'zonelines.sql'), encoding='utf-8', errors='replace') as f:
                pat = re.compile(r'INSERT INTO `zonelines` VALUES \(' + ','.join([num] * 12) + r'\)')
                for m in pat.finditer(f.read()):
                    v = [float(x) for x in m.groups()]
                    self.lines[int(v[0])] = (int(v[5]), v[6], v[7], v[8], int(v[11] / (2 * math.pi) * 256) & 255)
        except OSError as e:
            log('zone', f'no zone lines: {e}')
        try:
            with open(os.path.join(sql_dir, 'zone_settings.sql'), encoding='utf-8', errors='replace') as f:
                pat = re.compile(r"INSERT INTO `zone_settings` VALUES \((\d+),\d+,'[^']*',\d+,'([^']*)',(\d+),(\d+),(\d+),(\d+)")
                for m in pat.finditer(f.read()):
                    z = int(m.group(1))
                    self.names[z] = m.group(2)
                    self.music[z] = tuple(int(x) for x in m.groups()[2:6])
        except OSError as e:
            log('zone', f'no zone settings: {e}')
        try:
            path = os.path.join(sql_dir, 'spell_list.sql')
            with open(path, encoding='utf-8', errors='replace') as f:
                pat = re.compile(
                    r"INSERT INTO `spell_list` VALUES \((\d+),'[^']*',\w+,"
                    + r'[^,]+,' * 11 + r'(\d+)')
                for m in pat.finditer(f.read()):
                    self.animations[int(m.group(1))] = int(m.group(2))
        except OSError as e:
            log('zone', f'no spell list: {e}')
        log('zone', f'{len(self.lines)} zone lines, {len(self.music)} zones from {sql_dir}')

    def position(self, zone):
        if zone in KNOWN_POSITIONS:
            return KNOWN_POSITIONS[zone]
        for to_zone, x, y, z, rot in self.lines.values():
            if to_zone == zone:
                return (x, y, z, rot)
        return (0.0, 0.0, 0.0, 0)

    def name(self, zone):
        return self.names.get(zone, f'zone {zone}')


# --- the zone protocol's ciphers ----------------------------------------------------------------

def _pi_hex_words(count):
    """The first count 32-bit words of pi's fraction: Blowfish's initial P-array and S-boxes."""
    bits = 32 * count + 64
    one = 1 << bits

    def atan_inv(x):  # atan(1/x) * one
        total, term, x2, n, sign = 0, one // x, x * x, 1, 1
        while term:
            total += sign * (term // n)
            term //= x2
            n += 2
            sign = -sign
        return total

    pi = 16 * atan_inv(5) - 4 * atan_inv(239)
    frac = (pi - 3 * one) >> 64
    return [(frac >> (32 * (count - 1 - i))) & 0xFFFFFFFF for i in range(count)]


_PI = _pi_hex_words(18 + 1024)
M32 = 0xFFFFFFFF


class Blowfish:
    """The client's Blowfish. Its round function differs from the standard one: the second and
    fourth S-box lookups add only their lowest bit (plus 32), and nothing is XORed."""

    def __init__(self, key16):
        P = list(_PI[:18])
        S = list(_PI[18:])
        self.P, self.S = P, S
        j = 0
        for i in range(18):
            d = 0
            for _ in range(4):
                b = key16[j]
                if b >= 0x80:  # the key is signed chars: sign extension spills into the word
                    b |= 0xFFFFFF00
                d = ((d << 8) | b) & M32
                j = (j + 1) % len(key16)
            P[i] ^= d
        l = r = 0
        for i in range(0, 18, 2):
            l, r = self.encipher(l, r)
            P[i], P[i + 1] = l, r
        for i in range(0, 1024, 2):
            l, r = self.encipher(l, r)
            S[i], S[i + 1] = l, r

    def _f(self, x):
        S = self.S
        return ((((S[256 + ((x >> 8) & 255)] & 1) ^ 32) + ((S[768 + (x >> 24)] & 1) ^ 32)
                 + S[512 + ((x >> 16) & 255)] + S[x & 255]) & M32)

    def encipher(self, l, r):
        P, f = self.P, self._f
        for i in range(16):
            l ^= P[i]
            r ^= f(l)
            l, r = r, l
        l, r = r, l
        return l ^ P[17], r ^ P[16]

    def decipher(self, l, r):
        P, f = self.P, self._f
        for i in range(17, 1, -1):
            l ^= P[i]
            r ^= f(l)
            l, r = r, l
        l, r = r, l
        return l ^ P[0], r ^ P[1]

    def run(self, buf, start, words, enc):
        """ECB over words (even) 32-bit words of buf from start, in place"""
        op = self.encipher if enc else self.decipher
        for o in range(start, start + words * 4, 8):
            l, r = struct.unpack_from('<II', buf, o)
            struct.pack_into('<II', buf, o, *op(l, r))


def zone_cipher(key20):
    """The Blowfish for a 20-byte session key: MD5 of it, cut at its first zero byte."""
    h = bytearray(md5(bytes(key20)))
    if 0 in h:
        z = h.index(0)
        h[z:] = bytes(16 - z)
    return Blowfish(bytes(h))


class Huffman:
    """The zone protocol's compression: one fixed prefix code per byte, bits LSB first. Encoded data
    is a 1 byte, then the bit stream; its length is the stream's bits + 8."""

    def __init__(self, folder):
        path = os.path.join(folder, 'compress.dat')
        with open(path, 'rb') as f:
            t = f.read()
        if len(t) != 2048:
            raise ValueError(f'{path}: {len(t)} bytes, not 2048')
        w = struct.unpack('<512I', t)
        # the table is indexed by the byte as a signed char + 0x80: codes, then lengths at + 0x100
        self.code = [w[(b + 128) & 255] for b in range(256)]
        self.bits = [w[256 + ((b + 128) & 255)] for b in range(256)]
        self.decode_map = {(self.bits[b], self.code[b] & ((1 << self.bits[b]) - 1)): b for b in range(256)}

    def compress(self, data):
        acc = n = 0
        out = bytearray([1])
        total = 0
        for b in data:
            k = self.bits[b]
            acc |= (self.code[b] & ((1 << k) - 1)) << n
            n += k
            total += k
            while n >= 8:
                out.append(acc & 255)
                acc >>= 8
                n -= 8
        if n:
            out.append(acc & 255)
        return bytes(out), total + 8

    def decompress(self, data, nbits):
        if not data or data[0] != 1:
            return None
        out = bytearray()
        code = length = 0
        limit = min(nbits - 8, (len(data) - 1) * 8)
        for i in range(max(limit, 0)):
            code |= ((data[1 + (i >> 3)] >> (i & 7)) & 1) << length
            length += 1
            b = self.decode_map.get((length, code))
            if b is not None:
                out.append(b)
                code = length = 0
            elif length > 24:
                break
        return bytes(out)


# --- lobby (TCP) --------------------------------------------------------------------------------

IXFF = b'IXFF'
VIEW_KEY = 0xAD5DE04F


def lobby_packet(command, body, size=None):
    """A lobby reply: size, "IXFF", command, MD5 of the whole packet (taken with it zeroed), body."""
    n = size if size is not None else 28 + len(body)
    assert 28 + len(body) <= n, f'lobby 0x{command:02X}: {len(body)} bytes of body in {n}'
    p = bytearray(n)
    struct.pack_into('<I4sI', p, 0, n, IXFF, command)
    p[28:28 + len(body)] = body
    p[12:28] = md5(bytes(p))
    return bytes(p)


def cstr(s, n):
    b = s.encode('ascii', 'replace')[:n - 1]
    return b + bytes(n - len(b))


# CatsEyeXI's Party Finder (0x1A2, its partyfinder add-on's): the
# listings a refresh gets, and their layout
PF_LISTINGS = [
    {'name': 'Ayame', 'kind': 2, 'cat': 1, 'job': 1, 'level': 50,
     'size': 3, 'role': 0, 'id': 0x00100101,
     'comment': 'Crawlers Nest, need a healer'},
    {'name': 'Kupo', 'kind': 1, 'cat': 2, 'job': 3, 'level': 40,
     'sub': 4, 'sub_level': 20, 'role': 2, 'id': 0x00100102,
     'comment': 'Can heal for missions'},
]


def pf_message(action, body=b''):
    """A Party Finder message: its action at +4, then the rest."""
    return sub(0x1A2, bytes((action,)) + body)


def pf_listing(e):
    """A listing (action 1): category, job, level, zone, content, id,
    name, comment, then role, kind, party size, auto-accept, lowest
    level, support job and level, game mode and the role counts."""
    return pf_message(1, struct.pack(
        '<BBBHHI16s64s12B', e['cat'], e['job'], e['level'], 0, 0, e['id'],
        cstr(e['name'], 16), cstr(e.get('comment', ''), 64), e['role'],
        e['kind'], e.get('size', 1), 0, 0, e.get('sub', 0),
        e.get('sub_level', 0), 0, 0, 0, 0, 0))


class Server:
    session_class = None  # ZoneSession (set below); a subclass of it for a server built on this one

    def __init__(self, args, char, zones, huff):
        self.args = args
        self.char = char
        self.zones = zones
        self.huff = huff
        self.host_ip = args.public_ip
        self.hash = bytes.fromhex(args.session_hash)
        hour = getattr(args, 'hour', None)
        self.clock = vana_offset(hour) if hour is not None else 0  # added to the game clock (--hour, !time)
        # The key the client's zone cipher starts from: 16 bytes of the account service's session
        # value, md5(session hash) as LSB's profile service gives it, then the view key with the
        # client's own adjustment (+9).
        # A login data connection that sends 0xA2 replaces it with what the client said.
        self.key = bytearray(md5(self.hash)) + struct.pack('<I', (VIEW_KEY + 9) & M32)
        self.sessions = {}  # (ip, port) -> ZoneSession
        self.by_char = {}   # char id -> ZoneSession waiting for its next 0x00A

    # The character's lobby record (lpkt_chr_info_sub2, 140 bytes)
    def char_record(self):
        c = self.char
        r = bytearray(140)
        cid = c['char_id']
        struct.pack_into('<IHHHBB', r, 0, cid, cid & 0xFFFF, 0, 1, 0, (cid >> 16) & 0xFF)
        r[12:28] = cstr(c['name'], 16)
        r[28:44] = cstr(c['server_name'], 16)
        m = 44  # TC_OPERATION_MAKE
        struct.pack_into('<HBBHBBBBH', r, m, c['race'], c['main_job'], c['sub_job'], c['face'], c['nation'], 0,
                         c['face'], c['size'], 0)
        looks = [c['face'], c['head'], c['body'], c['hands'], c['legs'], c['feet'], c['main'], c['sub']]
        struct.pack_into('<8H', r, m + 12, *looks)
        r[m + 28] = c['zone'] & 255
        r[m + 29] = c['main_level']
        r[m + 35] = (c['zone'] >> 8) & 1
        struct.pack_into('<I', r, m + 52, 0xFFFFFFFF)  # every job unlocked
        r[m + 56 + c['main_job']] = c['main_level']
        return bytes(r)

    def view_reply(self, cmd, pkt):
        c = self.char
        if cmd == 0x26:  # version and expansions -> the key
            return lobby_packet(0x05, struct.pack('<III', VIEW_KEY, 0x0FFF, 0x00FC), 0x28)
        if cmd == 0x1F:  # the character list
            return lobby_packet(0x20, struct.pack('<I', 1) + self.char_record())
        if cmd == 0x24:  # the world list
            return lobby_packet(0x23, struct.pack('<II', 1, 0x20) + cstr(c['server_name'], 16))
        if cmd == 0x07:  # this character: where its zone is
            cid = c['char_id']
            ip = socket.inet_aton(self.host_ip)
            body = struct.pack('<II', cid, cid & 0xFFFF) + cstr(c['name'], 16) + struct.pack(
                '<I4sI4sI', (cid >> 16) & 0xFF, ip, self.args.zone_port, ip, 54002)  # zone, then search
            self.prepare_zone_in()
            return lobby_packet(0x0B, body, 0x48)
        if cmd in (0x14, 0x21, 0x22, 0x28):  # delete, create, name check, rename: all fine
            return lobby_packet(0x03, b'', 0x20)
        return None

    def prepare_zone_in(self):
        c = self.char
        s = self.session_class(self, None)
        s.zone = c['zone']
        s.pos = list(c['pos']) if c['pos'] else list(self.zones.position(c['zone']))
        s.set_key(self.key)
        self.by_char[c['char_id']] = s

    # --- servers ---
    def serve_view(self, conn, addr):
        log('lobby', f'{addr[0]} connected')
        buf = b''
        try:
            while True:
                d = conn.recv(4096)
                if not d:
                    break
                buf += d
                while len(buf) >= 28:
                    n = struct.unpack_from('<I', buf)[0]
                    if n < 28 or n > 0x10000:
                        n = len(buf)
                    if len(buf) < n:
                        break
                    pkt, buf = buf[:n], buf[n:]
                    cmd = pkt[8]
                    reply = self.view_reply(cmd, pkt)
                    log('lobby', f'0x{cmd:02X} -> ' + (f'0x{reply[8]:02X}' if reply else 'nothing'))
                    if reply:
                        conn.sendall(reply)
                    if cmd == 0x07:
                        return  # the client waits for the lobby to close
        except OSError as e:
            log('lobby', f'{e}')
        finally:
            conn.close()

    def serve_data(self, conn, addr):
        log('data', f'{addr[0]} connected')
        try:
            while True:
                d = conn.recv(4096)
                if not d:
                    break
                if d[0] == 0xA2 and len(d) >= 21:  # the client's zone key
                    self.key = bytearray(d[1:21])
                    log('data', f'zone key {self.key.hex()}')
        except OSError:
            pass
        finally:
            conn.close()

    def serve_auth(self, conn, addr):
        try:
            req = conn.recv(8192).decode('utf-8', 'replace')
            user = re.search(r'"username"\s*:\s*"([^"]*)"', req)
            log('auth', f'sign-in as {user.group(1) if user else "?"}')
            reply = {'result': 1, 'account_id': self.char['account_id'],
                     'session_hash': [b - 256 if b >= 128 else b for b in self.hash]}
            conn.sendall(json.dumps(reply).encode())
        except (OSError, ssl.SSLError) as e:
            log('auth', f'{e}')
        finally:
            try:
                conn.close()
            except OSError:
                pass

    def serve_zone(self, sock):
        while True:
            try:
                data, addr = sock.recvfrom(4096)
            except ConnectionResetError:
                # Windows: a packet to a client that has gone came back
                continue
            try:
                s = self.sessions.get(addr)
                out = self.session_class.incoming(self, s, addr, bytearray(data))
                if out:
                    sock.sendto(out, addr)
            except Exception as e:  # one bad packet must not stop the zone
                log('zone', f'{addr}: {type(e).__name__}: {e}')


# --- zone (UDP) ---------------------------------------------------------------------------------

HDR = 28  # the zone protocol's packet header
TARGID = 0x400  # the character's index among the zone's entities
RESTING = 33  # the status while /heal (or a logout) rests the character
ENGAGED = 1  # the status while it fights
DEAD = 3
GHOST_INDEX = 0x320  # !ghost's NPC, whose spawn is sent only when asked
PET_INDEX = 0x330  # !pet's
CAST_START = 0x6163  # a spell's start's argument ("ca")
LOGOUT_SECONDS = 30
VANA_EPOCH = 1009810800  # the game clock counts Earth seconds from here
VANA_HOUR, VANA_DAY = 144, 3456  # in Earth seconds: Vana'diel's clock runs 25 times as fast


def vana_offset(hour):
    """Earth seconds to add to the clock so that it is now this Vana'diel hour (0-23, fractions too)"""
    return int(hour * VANA_HOUR - (time.time() - VANA_EPOCH)) % VANA_DAY


class Msg(bytearray):
    zone_out = False  # 0x00B: build() moves the key on after sending it


def put_bits(buf, at, n, value):
    """value's n low bits into buf from bit at, low bit first, as the
    action message packs them."""
    for i in range(n):
        if value >> i & 1:
            buf[(at + i) // 8] |= 1 << ((at + i) % 8)


# an action result's kind by its category (LandSandBoat's normalize: a
# melee round 1, ranged 2, a weapon skill 3, an ability 2, a monster's
# skill 3, a pet's 3, a dancer's 2, a rune fencer's 3)
RESULT_KIND = {1: 1, 2: 2, 3: 3, 6: 2, 11: 3, 13: 3, 14: 2, 15: 3}
ATTACK_FOURCC = 0x306B7461  # "atk0": a melee round's argument
RECAST_SECONDS = 60
# a trade's steps (0x022, 0x033), and what the other player offers
TRADE_OPEN, TRADE_CANCEL, TRADE_CONFIRM, TRADE_DONE = 0, 1, 2, 9
TRADE_ITEM = 4096  # a Fire Crystal, twelve of them
# a hit's recoil: light, a critical's heavy
HITS = {1: 1, 67: 3, 352: 1, 353: 3}
CRITICALS = (67, 353)


# the trust spells, and the model of one not in trust_models (Semih
# Lafihna's, as CatsEyeXI sends her)
TRUST_SPELLS = (896, 1023)
TRUST_MODEL = 3044
# the test player !motions plays its motions on, beside the character
ACTOR_ID, ACTOR_INDEX = 0x00100100, TARGID + 0x40
# the emotes !motions plays (LandSandBoat's xi.emote)
EMOTES = list(range(0, 39)) + [43, 44, 65, 66, 67, 68]


# !fxtarget's monster, and each !act category's message: a melee hit, a
# weapon skill's damage, an ability used, a dance's and a ward's
FX_TARGET_INDEX = 0x320
ACT_MESSAGES = {1: 1, 3: 185, 6: 100, 14: 100, 15: 100}


def action_packet(actor, category, arg, target, anim, message, value,
                  added=None):
    """An action (0x028) with one target and one result, in bits from
    byte 5 of the message: the actor (32 at bit 40), one target (6 at
    72), the category (4 at 82), its argument (32 at 86), the target (32
    at 150), one result (4 at 182), then the result from 186: its
    animation (12 at 5 in), value (17 at 27 in) and message (10 at 44 in),
    85 bits, and two flags (no added effect, no reaction). An added
    effect (an en-spell's, a weapon's), added=(animation, effect, value,
    message), sets the first flag and follows it: 6, 4, 17 and 10 bits.
    The result's kind (2 bits at 3 in) is the category's, its info (5 at
    17 in) 2 for a critical hit, and a hit's recoil 2 bits at 22 in: the
    game draws a hit and a critical hit by these, not by the message.
    Byte 4 holds how many bytes of bits follow."""
    end = 186 + 85 + 2 + (37 if added else 0)
    buf = bytearray((end + 7) // 8)
    if added:
        put_bits(buf, 186 + 85, 1, 1)
        put_bits(buf, 186 + 86, 6, added[0])
        put_bits(buf, 186 + 92, 4, added[1])
        put_bits(buf, 186 + 96, 17, added[2])
        put_bits(buf, 186 + 113, 10, added[3])
    put_bits(buf, 40, 32, actor)
    put_bits(buf, 72, 6, 1)
    put_bits(buf, 82, 4, category)
    put_bits(buf, 150, 32, target)
    put_bits(buf, 182, 4, 1)
    if category == 1 and not arg:
        arg = ATTACK_FOURCC
    put_bits(buf, 86, 32, arg)
    put_bits(buf, 186 + 3, 2, RESULT_KIND.get(category, 0))
    put_bits(buf, 186 + 17, 5, 2 if message in CRITICALS else 0)
    if category in (1, 2):
        put_bits(buf, 186 + 22, 2, HITS.get(message, 0))
    put_bits(buf, 186 + 5, 12, anim)
    put_bits(buf, 186 + 27, 17, value)
    put_bits(buf, 186 + 44, 10, message)
    buf[4] = len(buf) - 5
    return sub(0x028, bytes(buf[4:]))


def multi_action_packet(actor, category, arg, targets):
    """An action (0x028) with several targets and results, laid out as
    action_packet's: targets is [(id, [result, ...]), ...], each result
    (animation, message, value, added, react), added and react each None
    or (kind, info, value, message). A reaction's value is 14 bits."""
    bits = []

    def put(n, v):
        bits.append((n, v))
    put(32, actor)
    put(6, len(targets))
    put(4, 0)
    put(4, category)
    put(32, arg or (ATTACK_FOURCC if category == 1 else 0))
    put(32, 0)
    for target, results in targets:
        put(32, target)
        put(4, len(results))
        for anim, message, value, added, react in results:
            put(3, 0)
            put(2, RESULT_KIND.get(category, 0))
            put(12, anim)
            put(5, 2 if message in CRITICALS else 0)
            put(2, HITS.get(message, 0) if category in (1, 2) else 0)
            put(3, 0)
            put(17, value)
            put(10, message)
            put(31, 0)
            for extra, widths in ((added, (6, 4, 17, 10)),
                                  (react, (6, 4, 14, 10))):
                put(1, 1 if extra else 0)
                for w, v in zip(widths, extra or ()):
                    put(w, v)
    at, end = 40, 40 + sum(n for n, _ in bits)
    buf = bytearray((end + 7) // 8)
    for n, v in bits:
        put_bits(buf, at, n, v)
        at += n
    buf[4] = len(buf) - 5
    return sub(0x028, bytes(buf[4:]))


def basic_message(actor, target, actor_index, target_index, message,
                  number1, number2):
    """0x029: a line of the game's battle messages and its numbers (a
    check's: the level, then its rating's word, 64 to 71)."""
    return sub(0x029, struct.pack('<4I3H2x', actor, target, number1,
                                  number2, actor_index, target_index,
                                  message))


def npc_packet(index, model, pos, flags=0x1F, name='NPC', monster=False,
               claim=0, ident=None):
    """0x00E: an NPC of one model (SubKind 0) where pos is, a monster
    to fight if monster (Flags1's MonsterFlag), claimed by the id claim
    (0 none); flags 0x20 takes it away. Its id is ident, else made of
    index alone."""
    b = bytearray(0x4C)
    struct.pack_into('<IHBBfff', b, 0, ident or 0x01000000 | index,
                     index & 0xFFF, flags, 0, *pos)
    struct.pack_into('<BBBB', b, 0x18, 40, 40, 100, 0)
    b[0x1C] = 1 if monster else 0
    struct.pack_into('<I', b, 0x28, claim)
    struct.pack_into('<HH', b, 0x2C, 0, model)
    b[0x30:0x40] = cstr(name, 16)
    return sub(0x00E, b)


def sub(ptype, body):
    """One message inside a zone packet: 9-bit type, size in 4-byte units, sync (set when sent)."""
    body = bytes(body)
    n = (4 + len(body) + 3) & ~3
    p = Msg(n)
    p[4:4 + len(body)] = body
    struct.pack_into('<H', p, 0, (ptype & 0x1FF) | ((n // 4) << 9))
    return p


class ZoneSession:
    def __init__(self, srv, addr):
        self.srv = srv
        self.addr = addr
        self.zone = 0
        self.pos = [0.0, 0.0, 0.0, 0]
        # the Mog House room's model, 0 out of it; and the town whose
        # other areas its door offers (MyRoomExitBit)
        self.mog = srv.char.get('mog', 0)
        self.mog_exit = srv.char.get('mog_exit', 0)
        self.server_id = 0
        self.client_id = 0
        self.cipher = self.prev_cipher = None
        self.key = None
        self.queue = []
        self.last = None  # the last packet sent, enciphered, until the client acknowledges it
        self.logged_in = False
        self.zoning = False
        self.seen = set()  # message types the client has sent
        self.items = None  # the inventory, [id, count] from slot 1
        self.prices = {}  # our bazaar's, by inventory slot
        self.synth = None  # the slots a synthesis under way uses
        self.checks = 0
        self.recasts = {}  # each ability recast timer's end
        self.trade_with = None  # (id, index) of the one we trade with
        self.trade_counter = 0
        self.status = 0  # 33 while resting
        self.casting_until = 0.0
        self.fx_target = None  # !fxtarget's monster: what !cast and !act hit
        self.logout_timer = None
        self.menus = menutest.MenuTest(self, sub, log)

    def set_key(self, key):
        self.key = bytearray(key)
        self.cipher = zone_cipher(self.key)

    def bump_key(self):
        """After 0x00B the client moves its key on by 2 (the last word, as a number)."""
        self.prev_cipher = self.cipher
        v = (struct.unpack_from('<I', self.key, 16)[0] + 2) & M32
        struct.pack_into('<I', self.key, 16, v)
        self.cipher = zone_cipher(self.key)

    @staticmethod
    def incoming(srv, s, addr, buf):
        n = len(buf)
        if n <= HDR + 16:
            return None
        # A login (0x00A) arrives in the clear: MD5 of the body sits in the last 16 bytes.
        if md5(bytes(buf[HDR:n - 16])) == bytes(buf[n - 16:]) and (struct.unpack_from('<H', buf, HDR)[0] & 0x1FF) == 0x0A:
            cid = struct.unpack_from('<I', buf, HDR + 12)[0]
            s = srv.by_char.pop(cid, None) or (s if s and s.key else None)
            if s is None:
                s = srv.session_class(srv, addr)
                s.zone = srv.char['zone']
                s.pos = list(srv.zones.position(s.zone))
                s.set_key(srv.key)
                log('zone', f'login from {addr} for {cid:#x} without the lobby: using the default key')
            s.addr = addr
            srv.sessions[addr] = s
            s.client_id = struct.unpack_from('<H', buf, 0)[0]
            s.queue.clear()
            s.last = None
            log('zone', f'{addr} char {cid:#x} logs in to {srv.zones.name(s.zone)} at '
                        f'({s.pos[0]:.1f}, {s.pos[1]:.1f}, {s.pos[2]:.1f})')
            s.on_login()
            # A client that changed zones says which sync it expects next; a new one acknowledges
            # packet 0, so the reply is packet 1.
            sync = struct.unpack_from('<H', buf, HDR + 2)[0]
            if sync > 1:
                s.server_id = sync
                return s.build(buf, next_id=False)
            s.server_id = 0
            return s.build(buf)
        if s is None:
            return None
        body = s.decrypt(buf)
        if body is None:
            return None
        s.parse(buf, body)
        # Delivery is one packet at a time: until the client acknowledges the last one, it is sent again.
        if s.last is not None and struct.unpack_from('<H', buf, 2)[0] != s.server_id:
            return s.resend()
        return s.build(buf)

    def decrypt(self, buf):
        n = len(buf)
        words = ((n - HDR) // 4) & ~1
        for c in (self.cipher, self.prev_cipher):
            if c is None:
                continue
            b = bytearray(buf)
            c.run(b, HDR, words, False)
            if md5(bytes(b[HDR:n - 16])) == bytes(b[n - 16:]):
                nbits = struct.unpack_from('<I', b, n - 20)[0]
                body = self.srv.huff.decompress(bytes(b[HDR:n - 20]), nbits)
                if body is None:
                    log('zone', f'{self.addr}: a packet that does not decompress')
                return body
        log('zone', f'{self.addr}: a packet neither key opens')
        return None

    def parse(self, hdr, body):
        code = struct.unpack_from('<H', hdr, 0)[0]
        if DEBUG:
            types = []
            o = 0
            while o + 4 <= len(body) and body[o + 1] & 0xFE:
                types.append(f'{struct.unpack_from("<H", body, o)[0] & 0x1FF:03X}@{struct.unpack_from("<H", body, o + 2)[0]}')
                o += (body[o + 1] & 0xFE) * 2
            log('debug', f'in #{code} ack {struct.unpack_from("<H", hdr, 2)[0]} (sent #{self.server_id}): {" ".join(types)}')
        o = 0
        while o + 4 <= len(body):
            size = (body[o + 1] & 0xFE) * 2
            if size == 0 or o + size > len(body):
                break
            ptype = struct.unpack_from('<H', body, o)[0] & 0x1FF
            sync = struct.unpack_from('<H', body, o + 2)[0]
            if self.client_id < sync <= code:
                self.handle(ptype, body[o:o + size])
            o += size
        self.client_id = code

    def handle(self, t, p):
        handled = t in self.seen
        self.seen.add(t)
        if t == 0x00C:  # the client has the zone: send it everything else
            self.after_zone_in()
        elif t == 0x015 and not self.zoning:  # position (the old zone's, while changing zones)
            x, y, z = struct.unpack_from('<fff', p, 4)
            self.pos = [x, y, z, struct.unpack_from('<b', p, 20)[0] & 255]
        # an event: text typed (0x060), answered with it as the event's
        # string 0 (0x05D) and its update taken (0x052); its end (0x05B
        # with update 0) released
        elif t == 0x060:
            text = bytes(p[12:28]).split(b'\0')[0]
            log('zone', f'event text {text!r}')
            self.queue.append(sub(0x05D, bytes(36) + cstr(
                text.decode('ascii', 'replace'), 16) + bytes(48)))
            self.queue.append(sub(0x052, bytes(4)))
        elif t == 0x05B and not struct.unpack_from('<H', p, 14)[0]:
            option = struct.unpack_from('<I', p, 8)[0]
            log('zone', f'event ended, option {option}')
            self.queue.append(sub(0x052, bytes(4)))
        # a look at another player's bazaar, and a purchase from it
        elif t == 0x105:
            k = struct.unpack_from('<I', p, 4)[0] - 0x00100001
            others = self.srv.char.get('others') or []
            self.bazaar_of = k
            if 0 <= k < len(others):
                for slot, (item, count, price) in enumerate(
                        others[k].get('bazaar') or []):
                    self.queue.append(self.bazaar_item(slot, item, count,
                                                       price))
        elif t == 0x106 and getattr(self, 'bazaar_of', None) is not None:
            other = (self.srv.char.get('others') or [])[self.bazaar_of]
            slot, count = p[4], struct.unpack_from('<I', p, 8)[0]
            goods = other.get('bazaar') or []
            ok = slot < len(goods) and 0 < count <= goods[slot][1]
            if ok:
                goods[slot][1] -= count
                self.queue.append(self.bazaar_item(slot, *goods[slot]))
            self.queue.append(sub(0x106, struct.pack('<I', 0 if ok else 1)
                                  + cstr(other.get('name', 'Other'), 16)))
        elif t == 0x016:  # an entity asked for again: its whole spawn
            index = struct.unpack_from('<H', p, 4)[0]
            log('zone', f'entity {index:#x} asked for')
            if index == GHOST_INDEX:
                x, y, z, _ = self.pos
                self.queue.append(npc_packet(GHOST_INDEX, 82, (x + 3, y, z),
                                             name='Ghost'))
        elif t == 0x05E:  # a zone line
            rect = struct.unpack_from('<I', p, 4)[0]
            line = self.srv.zones.lines.get(rect)
            if line:
                self.change_zone(line[0], list(line[1:]))
            else:
                self.say(f'zone line {rect:#x}: unknown (start the server with --sql for zone lines)')
                self.queue.append(sub(0x052, bytes(4)))  # release the client's controls
        # a trade with one of the config's other players, who takes it
        elif t == 0x032:
            other, index = struct.unpack_from('<IH', p, 4)
            self.trade_with = (other, index)
            later = threading.Timer(1.0, self.trade_open)
            later.daemon = True
            later.start()
        elif t == 0x033 and self.trade_with:
            self.trade_answer(struct.unpack_from('<I', p, 4)[0])
        elif t == 0x034 and self.trade_with:
            count, item = struct.unpack_from('<IH', p, 4)
            self.trade_counter += 1
            self.queue.append(sub(0x025, struct.pack(
                '<IHBB', count, item, p[11], p[10])))
        # a job ability or weapon skill from the menu
        elif t == 0x01A and struct.unpack_from('<H', p, 0x0A)[0] in (7, 9):
            self.use_ability(struct.unpack_from('<H', p, 0x0A)[0],
                             struct.unpack_from('<H', p, 0x0C)[0],
                             struct.unpack_from('<I', p, 4)[0])
        # a spell from the menu
        elif t == 0x01A and struct.unpack_from('<H', p, 0x0A)[0] == 3:
            spell = struct.unpack_from('<H', p, 0x0C)[0]
            self.cast(spell, self.srv.zones.animations.get(spell, spell),
                      struct.unpack_from('<I', p, 4)[0])
        # a ranged attack: the shot begun (category 12), then a hit (2,
        # message 352) a second later
        elif t == 0x01A and struct.unpack_from('<H', p, 0x0A)[0] == 0x10:
            target = struct.unpack_from('<I', p, 4)[0]
            me = self.srv.char['char_id']
            self.queue.append(action_packet(me, 12, 0, target, 0, 0, 0))
            later = threading.Timer(1.0, lambda: self.queue.append(
                action_packet(me, 2, 0, target, 0, 352, 75)))
            later.daemon = True
            later.start()
        # fishing, as LandSandBoat's fishingutils answers: the cast
        # (status 56), a fish on the hook check (0x115, status 57), the
        # outcome (58 caught, 62 not) and the let-go (0)
        elif t == 0x01A and struct.unpack_from('<H', p, 0x0A)[0] == 0x0E:
            self.set_status(56)
        # a mount called or let go: the Mounted effect (252) on or off
        elif t == 0x01A and struct.unpack_from('<H', p, 0x0A)[0] == 0x11:
            log('zone', 'dig')
        elif t == 0x01A and struct.unpack_from('<H', p, 0x0A)[0] in (
                0x1A, 0x12):
            on = struct.unpack_from('<H', p, 0x0A)[0] == 0x1A
            log('zone', f'mount {p[0x0C]}' if on else 'dismount')
            self.buffs = [b for b in getattr(self, 'buffs', None) or []
                          if b != 252] + ([252] if on else [])
            # entity status 5 is on a chocobo, 85 on any other mount
            self.set_status((85 if p[0x0C] else 5) if on else 0)
            self.queue.append(self.effect_times())
        elif t == 0x110:
            para, mode = struct.unpack_from('<i', p, 8)[0], p[14]
            log('zone', f'fishing mode {mode} para {para}')
            if mode == 2:
                self.queue.append(sub(0x115, struct.pack(
                    '<7HBBI', 2000, 5, 128, 5, 400, 200, 60, 0, 0, 0)))
                self.set_status(57)
                self.say('Something caught the hook!')
            elif mode == 3:
                caught = 0 <= para <= 4
                self.set_status(58 if caught else 62)
                self.say('You caught a fish!' if caught else
                         'You give up and reel in your line.' if para == 200
                         else 'You lost your catch.')
            elif mode == 4:
                self.set_status(0)
        # a lot or a pass on the treasure pool: said, then the item won
        # 5 s after a lot, lost at once after a pass
        elif t in (0x041, 0x042) and p[4] in getattr(self, 'pool', {}):
            slot = p[4]
            lot = random.randint(1, 999) if t == 0x041 else 0xFFFF
            self.trophy(slot, 0, lot)
            def end():
                self.trophy(slot, 1 if lot != 0xFFFF else 3)
                self.pool.pop(slot, None)
            later = threading.Timer(5.0 if lot != 0xFFFF else 0.5, end)
            later.daemon = True
            later.start()
        # the home point, Raise or Tractor menu answered: 0 yes, 1 no
        elif t == 0x01A and struct.unpack_from('<H', p, 0x0A)[0] in (
                0x0B, 0x0D, 0x13):
            what = struct.unpack_from('<H', p, 0x0A)[0]
            answer = struct.unpack_from('<I', p, 0x0C)[0]
            log('zone', f'menu {what:#x} answered {answer}')
            if what == 0x0D and answer == 0:
                self.set_status(0)
        elif t == 0x0B5:  # chat
            text = bytes(p[6:]).split(b'\0')[0].decode('ascii', 'replace')
            if text.startswith('!'):
                self.command(text[1:].split())
        elif t == 0x04B:  # the server message, which the client asks for until it has all of it
            kind, lang = p[6], p[7]
            stamp, offset = struct.unpack_from('<i', p, 8)[0], struct.unpack_from('<i', p, 16)[0]
            if kind == 1:
                self.queue.append(self.server_message(lang, stamp, offset))
        elif t == 0x016 and struct.unpack_from('<H', p, 4)[0] == TARGID:  # the character asks about itself
            self.queue += [self.char_update(), self.char_status()]
        elif t == 0x061:  # its stats
            self.queue += [self.char_stats(), self.party_member()]
        elif t in (0x10F, 0x115):  # the currencies' pages
            self.queue.append(self.currencies(0x113 if t == 0x10F else 0x118))
        elif t == 0x05A:  # conquest and Besieged standings
            self.queue.append(self.conquest_packet())
        elif t == 0x03A and p[4] == 0:  # sort the inventory
            self.items.sort(key=lambda i: i[0] or 0x10000)
            self.queue += self.bag_packets()
        elif t == 0x096:  # a synthesis: its crystal, then its ingredients
            self.synth = [p[8]] + list(p[0x1A:0x1A + min(p[9], 8)])
            self.queue.append(sub(0x030, struct.pack(
                '<IHHBB2x', self.srv.char['char_id'], TARGID, 0, 0, 0)))
        elif t == 0x059 and self.synth:  # its animation is over
            self.queue += self.synth_result()
        # a check of another player: their jobs and linkshell (0x0C9 mode
        # 1), then their gear (mode 3), as LandSandBoat answers
        elif t == 0x0DD and struct.unpack_from(
                '<I', p, 4)[0] & 0xFFF00000 == 0x00100000:
            target, index = struct.unpack_from('<IH', p, 4)
            b = bytearray(0x5C)
            struct.pack_into('<IHB', b, 0, target, index, 1)
            b[0x0C:0x1C] = cstr('Testshell', 16)
            b[0x1E:0x22] = bytes((1, 13, 75, 37))
            self.queue.append(sub(0x0C9, b))
            gear = [(16640, 0), (12416, 4), (12544, 5), (12672, 6),
                    (12800, 7), (12928, 8)]
            b = bytearray(8 + 28 * 8)
            struct.pack_into('<IHBB', b, 0, target, index, 3, len(gear))
            for k, (item, slot) in enumerate(gear):
                struct.pack_into('<HB', b, 8 + 28 * k, item, slot)
            self.queue.append(sub(0x0C9, b))
        elif t == 0x0DD:  # a check: each one another of the answers
            target, index = struct.unpack_from('<IH', p, 4)
            self.checks += 1
            self.queue.append(basic_message(
                self.srv.char['char_id'], target, TARGID, index,
                170 + self.checks % 9, 10, 64 + self.checks % 8))
        elif t == 0x03D:  # a player put on the blacklist or taken off
            pid = struct.unpack_from('<I', p, 4)[0]
            name = bytes(p[8:0x18]).split(b'\0')[0].decode('latin-1')
            mode = p[0x18]
            names = self.srv.char.setdefault('blacklist', [])
            names[:] = [n for n in names if n[1].lower() != name.lower()]
            if mode == 0:
                pid = pid or 0x2000 + len(name)
                names.append([pid, name])
            what = 'add' if mode == 0 else 'delete'
            log('zone', f'blacklist {what} {name}')
            self.queue.append(sub(0x042, struct.pack(
                '<I16sb3x', pid, name.encode(), mode)))
        elif t in (0x0C0, 0x0BF):  # job points asked for, or one raised
            jps = self.srv.char.setdefault('job_points', {})
            if t == 0x0BF and self.mog:
                jid = struct.unpack_from('<H', p, 4)[0]
                jps[jid] = min(jps.get(jid, 0) + 1, 20)
                log('zone', f'job point {jid:#x} now {jps[jid]}')
            b = bytearray(0x100)
            for k in range(10):  # the warrior's ten
                jid = (1 << 5) | k
                level = jps.get(jid, 0)
                struct.pack_into('<HH', b, 4 * k, jid,
                                 (level << 10) | (level + 1))
            self.queue.append(sub(0x08D, b))
        elif t == 0x0BE:  # merits: the mode, or one raised or lowered
            kind, up, half = struct.unpack_from('<BBH', p, 4)
            c = self.srv.char
            if kind == 2:
                c['merit_mode'] = up
            elif kind == 3 and self.mog:
                merits = c.setdefault('merits', {})
                mid = half << 1
                have, points = merits.get(mid, 0), c.get('merit_points', 7)
                if up and have < 5 and points > have:
                    merits[mid], c['merit_points'] = have + 1, points - have - 1
                elif not up and have:
                    merits[mid] = have - 1
                log('zone', f'merit {mid:#x} now {merits.get(mid, 0)}')
                self.queue.append(sub(0x08C, struct.pack('<HH', 1, 0)
                                      + self.merit_entry(mid) + bytes(4)))
            self.queue.append(self.merit_info())
        elif t in (0x050, 0x051):  # one piece worn, or a set of them
            pieces = [p[4:7]] if t == 0x050 else [
                p[8 + 4 * k:11 + 4 * k] for k in range(p[4])]
            for inv, slot, bag in pieces:
                self.queue.append(sub(0x050, struct.pack(
                    '<BBBB', inv, slot, bag, 0)))
            log('zone', f'{t:#05x}: {len(pieces)} pieces worn')
        elif t == 0x053:  # lockstyle
            log('zone', f'lockstyle mode {p[5]}, {p[4]} pieces')
        elif t in (0x109, 0x10B):  # our bazaar opened, or being priced
            log('zone', 'bazaar ' + ('open' if t == 0x109 else 'pricing'))
        elif t == 0x10A:  # a price in our bazaar
            slot, price = p[4], struct.unpack_from('<I', p, 8)[0]
            self.prices[slot] = price
            log('zone', f'bazaar slot {slot} at {price}')
            self.queue += self.bag_packets()
        elif t == 0x1A2:  # the Party Finder
            self.queue += self.party_finder(p)
        elif t in (0x06E, 0x06F):  # an invite, or leaving: party or alliance
            kind = p[0x0A] if t == 0x06E else p[4]
            log('zone', f'{t:#05x} kind {kind}')
        elif t in (0x0AB, 0x0AD):  # a guild shop's lists
            self.queue.append(self.guild_list(t == 0x0AD))
        elif t in (0x0AA, 0x0AC):  # a guild purchase or sale
            self.queue += self.guild_trade(p, t == 0x0AC)
        elif t in (0x0E1, 0x0E2):  # the linkshell message: ask, set
            if t == 0x0E2:
                text = p[0x10:0x90].split(b'\0')[0]
                self.srv.char['ls_message'] = text.decode('latin-1')
            self.queue.append(self.ls_message(1 if t == 0x0E2 else 2))
        elif t == 0x0C4:  # a linkshell worn or taken off
            slot, wear = p[6], p[8]
            if 1 <= slot <= len(self.items) and self.items[slot - 1][0]:
                iid, count = self.items[slot - 1]
                log('zone', f'linkshell slot {slot} worn {wear}')
                self.queue.append(sub(0x01F, struct.pack(
                    '<IHBBB', count, iid, 0, slot, 0x13 if wear else 0)))
                if wear:
                    self.queue.append(self.ls_message(2))
        elif t in (0x0F4, 0x0F5, 0x0F6):  # widescan and tracking
            self.queue += self.widescan(t, struct.unpack_from('<I', p, 4)[0])
        elif t == 0x04D:  # the delivery box we receive in
            self.queue += self.dbox(p)
        elif t == 0x10E:  # a record's reward claimed: done, taken off
            rid = struct.unpack_from('<H', p, 4)[0]
            log('zone', f'record {rid} claimed')
            self.roe_packets()
            self.roe_slots = [0 if v & 0xFFF == rid else v
                              for v in self.roe_slots]
            self.srv.char.setdefault('roe_done', []).append(rid)
            self.queue += self.roe_packets()
        elif t in (0x10C, 0x10D):  # a record set, or taken off
            self.roe_set(struct.unpack_from('<H', p, 4)[0], t == 0x10C)
        elif t == 0x04E:  # the auction house
            self.menus.incoming_auction(p)
        # a custom menu's answer
        elif t == 0x0B6 and self.menus.incoming_tell(p):
            pass
        elif t == 0x03C:  # the blacklist
            self.queue.append(self.blacklist())
        elif t == 0x0E7:  # /logout, /shutdown: again, stopped
            if self.logout_timer:
                self.stop_logout()
            else:
                self.start_logout()
        elif t == 0x0E8 and self.status == RESTING:  # standing up
            self.stop_logout()
        elif t == 0x05D:  # an emote: back to the client, as from us
            target, index = struct.unpack_from('<IH', p, 4)
            self.queue.append(self.emote_packet(
                self.srv.char['char_id'], TARGID, target, index, p[10],
                struct.unpack_from('<H', p, 12)[0], p[11]))
        elif not handled:  # the rest needs no answer here; each is logged once
            log('zone', f'0x{t:03X} ({len(p)} bytes) ignored')

    def command(self, words):
        try:
            if words and words[0] == 'zone' and len(words) >= 2:
                zone = int(words[1], 0)
                pos = [float(v) for v in words[2:5]] + [int(words[5]) if len(words) > 5 else 0] if len(words) >= 5 else None
                self.mog = 0
                self.change_zone(zone, pos)
            elif words and words[0] == 'mog' and len(words) >= 2:
                self.mog = int(words[1], 0)
                zone = int(words[2], 0) if len(words) > 2 else self.zone
                self.mog_exit = int(words[3], 0) if len(words) > 3 else 0
                self.change_zone(zone, [0.0, 0.0, 0.0, 0])
            elif words and words[0] == 'wpos' and len(words) >= 4:
                x, y, z = (float(v) for v in words[1:4])
                mode = int(words[4], 0) if len(words) > 4 else 0
                self.pos = [x, y, z, self.pos[3]]
                self.queue.append(sub(0x05B, struct.pack(
                    '<fffIHBbI', x, y, z, self.srv.char['char_id'], TARGID,
                    mode, (int(self.pos[3]) + 128) % 256 - 128, 0)))
            elif words and words[0] == 'std' and len(words) >= 2:
                nums = [w for w in words[2:] if w.isdigit()]
                strs = [w for w in words[2:] if not w.isdigit()]
                text = ' '.join(f'Para{k} {v}' for k, v in enumerate(nums))
                for k, v in enumerate(strs[:2]):
                    text += f' string{k + 2} {v}'
                data = text.strip().encode('ascii', 'replace')[:120]
                body = struct.pack('<IHHB', 0, 0, int(words[1], 0), 0)
                self.queue.append(sub(0x009, body + data + b'\0'))
            elif words and words[0] == 'sys' and len(words) >= 2:
                a, b = (int(w, 0) for w in (words[2:4] + ['0', '0'])[:2])
                self.queue.append(sub(0x053, struct.pack(
                    '<IIHH', a, b, int(words[1], 0), 0)))
            elif words and words[0] == 'die':
                self.set_status(DEAD)
                if words[1:] in (['raise'], ['tractor']):
                    later = threading.Timer(8.0, self.offer, (words[1],))
                    later.daemon = True
                    later.start()
            elif words in (['raise'], ['tractor']):
                self.offer(words[0])
            elif words and words[0] == 'drop' and len(words) >= 2:
                self.drop(int(words[1], 0),
                          int(words[2], 0) if len(words) > 2 else 1)
            elif words and words[0] == 'cs' and len(words) >= 2:
                # an event of ours in this zone, with strings (0x033)
                strings = b''.join(cstr(w, 16) for w in
                                   (words[2:6] + [''] * 4)[:4])
                self.queue.append(sub(0x033, struct.pack(
                    '<IHHHH', self.srv.char['char_id'], TARGID, self.zone,
                    int(words[1], 0), 8) + strings + bytes(32)))
            elif words == ['ghost']:
                # an NPC's position alone, its spawn never sent: the
                # client should ask for it (0x016)
                x, y, z, _ = self.pos
                self.queue.append(npc_packet(GHOST_INDEX, 0, (x + 3, y, z),
                                             flags=0x01, name=''))
            elif words and words[0] == 'named' and len(words) >= 3:
                # a dialogue line of the zone's, naming someone (0x027)
                self.queue.append(sub(0x027, struct.pack(
                    '<IHHHBB4I', self.srv.char['char_id'], TARGID,
                    int(words[1], 0) | 0x8000, 4, 0, 0, 0, 0, 0, 0)
                    + cstr(words[2], 32) + bytes(16 + 32)))
            elif words and words[0] == 'pet' and len(words) >= 2:
                # our pet (0x068), or none for "off"
                b = bytearray(0x28)
                struct.pack_into('<BBHI', b, 0, 0x04, 0x18, TARGID,
                                 self.srv.char['char_id'])
                if words[1] != 'off':
                    hpp = int(words[2], 0) if len(words) > 2 else 100
                    tp = int(words[3], 0) if len(words) > 3 else 0
                    struct.pack_into('<HBBH', b, 0x08, PET_INDEX, hpp, 100,
                                     tp)
                    b[0x14:0x24] = cstr(words[1], 16)
                    self.queue.append(sub(0x068, b))
                else:
                    self.queue.append(sub(0x068, b[:0x08]))
            elif words and words[0] == 'timer' and len(words) >= 2:
                # a battlefield's countdown (0x075): seconds, and the warning
                clock = int(time.time()) - VANA_EPOCH + self.srv.clock
                b = bytearray(0xA8)
                struct.pack_into('<IIII', b, 0, 1, clock, int(words[1], 0),
                                 int(words[2], 0) if len(words) > 2 else 0)
                b[0x20] = 1  # the countdown's flag
                self.queue.append(sub(0x075, b))
            elif words and words[0] == 'weather' and len(words) >= 2:
                # the zone's weather changes (0x057): its start, number
                clock = int(time.time()) - VANA_EPOCH + self.srv.clock
                self.queue.append(sub(0x057, struct.pack(
                    '<IHH', clock, int(words[1]), 0)))
            elif words and words[0] == 'pfask' and len(words) >= 2:
                # someone asks to join our Party Finder listing: WAR50 tank
                self.queue.append(pf_message(11, struct.pack(
                    '<BBB16s', 1, 50, 1, cstr(words[1].capitalize(), 16))))
            elif words and words[0] == 'chatk' and len(words) >= 4:
                # a line of another kind (0x017): party 4, linkshell 5...
                name = words[2].capitalize().encode()[:15].ljust(
                    15, bytes(1))
                self.queue.append(sub(0x017, struct.pack(
                    '<BBH', int(words[1]), 0, self.zone) + name
                    + ' '.join(words[3:]).encode() + bytes(1)))
            elif words and words[0] == 'chat' and len(words) >= 3:
                # another player says something (0x017, kind 0)
                name = words[1].encode()[:15].ljust(15, bytes(1))
                self.queue.append(sub(0x017, struct.pack(
                    '<BBH', 0, 0, self.zone) + name
                    + ' '.join(words[2:]).encode() + bytes(1)))
            elif words == ['fence']:
                # a battlefield's bars and a fence 10 yalms round us
                b = bytearray(0xA8)
                x, _, z, _ = self.pos
                struct.pack_into('<I', b, 0, 0xFFFF)
                struct.pack_into('<iiII', b, 0x10, int(x * 1000),
                                 int(z * 1000), 10000, 50000)
                b[0x20] = 2 | 8  # progress bars, a fence
                for k, (name, value) in enumerate((('Defeat foes', 40),
                                                   ('Open chests', 75))):
                    struct.pack_into('<I16s', b, 0x24 + 20 * k, value,
                                     name.encode())
                self.queue.append(sub(0x075, b))
            elif words == ['mogmenu']:
                self.queue.append(sub(0x02E, b''))
            elif words and words[0] == 'sold' and len(words) >= 2:
                # someone bought from our bazaar: an inventory slot
                slot = int(words[1])
                iid = self.items[slot - 1][0] if slot <= len(self.items) \
                    else 0
                self.queue.append(sub(0x10A, struct.pack(
                    '<IH16s2x', 1, iid, b'Zorba')))
            elif words and words[0] == 'guild':
                # a guild shop opened (0), closed (1) or on holiday (2)
                state = int(words[1]) if len(words) > 1 else 0
                self.queue.append(sub(0x086, struct.pack(
                    '<B3xI', state, 0)))
            elif words and words[0] == 'hp' and len(words) >= 3:
                k = int(words[1], 0)
                other = self.srv.char['others'][k]
                p = other['party']
                p['hp'] = int(words[2], 0)
                for key, w in zip(('mp', 'tp'), words[3:5]):
                    p[key] = int(w, 0)
                most = max(p.get('hp_max', 1000), 1)
                p['hpp'] = min(100, p['hp'] * 100 // most)
                self.queue.append(self.party_attr(k, other))
            elif words and words[0] == 'trustgone' and len(words) >= 2:
                # trust k despawns (0x00E's flag 0x20), and the party
                # list comes with us alone, as LandSandBoat's may
                t = self.srv.char['trusts'][int(words[1], 0)]
                index = t.get('index', 0x700 + int(words[1], 0))
                self.queue.append(npc_packet(
                    index, 0, tuple(self.pos[:3]), flags=0x20, name='',
                    ident=0x01000000 | (self.zone << 12) | index))
                table = bytearray(4 + 20 * 12)
                struct.pack_into('<IH', table, 4, self.srv.char['char_id'],
                                 TARGID)
                struct.pack_into('<H', table, 12, self.zone)
                self.queue.append(sub(0x0C8, table))
            elif words and words[0] == 'trustback' and len(words) >= 2:
                # trust k called again: a new entity, so a new id
                k = int(words[1], 0)
                t = self.srv.char['trusts'][k]
                t['index'] = t.get('index', 0x700 + k) + 0x10
                self.queue += self.trust_packets()
            elif words and words[0] == 'leave' and len(words) >= 2:
                self.srv.char['others'][int(words[1], 0)]['party'] = None
                self.queue.append(self.group_table())
            elif words and words[0] == 'pos' and len(words) >= 4:
                self.change_zone(self.zone, [float(v) for v in words[1:4]] + [int(words[4]) if len(words) > 4 else self.pos[3]])
            elif words and words[0] == 'invite':
                # the first other player invites us to a party (0x0DC)
                other = (self.srv.char.get('others') or [{}])[0]
                self.queue.append(sub(0x0DC, struct.pack(
                    '<IHBB16sH2x', 0x00100001, TARGID + 1, 0, 0,
                    cstr(other.get('name', 'Other0'), 16),
                    other.get('race', 1))))
            elif words and words[0] == 'roe' and len(words) >= 3:
                # a record's count: !roe <id> <count>, done at its goal
                rid, count = int(words[1], 0), int(words[2], 0)
                for k, v in enumerate(self.roe_slots):
                    if v & 0xFFF == rid:
                        self.roe_slots[k] = rid | count << 12
                self.queue += self.roe_packets()
            elif words and words[0] == 'trade':
                # the first other player asks us to trade
                self.trade_with = (0x00100001, TARGID + 1)
                self.queue.append(sub(0x021, struct.pack(
                    '<IH2x', *self.trade_with)))
            elif words and words[0] == 'menu' and len(words) >= 2:
                if not self.menus.send(words[1]):
                    self.say('menus: ' + ', '.join(menutest.KINDS + ('all',)))
            elif words and words[0] == 'where':
                self.say(f'{self.srv.zones.name(self.zone)} ({self.zone}): {self.pos[0]:.2f} {self.pos[1]:.2f} '
                         f'{self.pos[2]:.2f} rot {self.pos[3]}')
            elif words and words[0] == 'buffs':
                self.buffs = [int(w, 0) for w in words[1:]][:32]  # status effect ids, shown as icons
                self.queue += [self.char_status(), self.effect_times()]
            elif words and words[0] == 'pbuffs' and len(words) >= 2:
                self.queue.append(self.party_effects(
                    int(words[1], 0), [int(w, 0) for w in words[2:]]))
            elif words == ['multi']:
                # Bron's two hits on us, our spikes answering the second;
                # then our spell on us and the party (Cure II)
                me = self.srv.char['char_id']
                bron, aria = 0x00100002, 0x00100001
                self.queue.append(multi_action_packet(bron, 1, 0, [
                    (me, [(0, 1, 30, None, None),
                          (0, 1, 40, None, (1, 0, 12, 44))])]))
                self.queue.append(multi_action_packet(me, 4, 2, [
                    (t, [(2, 7, 90 + 5 * k, None, None)])
                    for k, t in enumerate((me, aria, bron))]))
            elif words and words[0] == 'cast' and len(words) >= 2:
                spell = int(words[1], 0)
                anim = int(words[2], 0) if len(words) > 2 else \
                    self.srv.zones.animations.get(spell, spell)
                self.cast(spell, anim, self.fx_target)
            elif words and words[0] == 'fxtarget' and len(words) >= 4:
                self.fx_target = 0x01000000 | FX_TARGET_INDEX
                self.queue.append(npc_packet(
                    FX_TARGET_INDEX,
                    int(words[4], 0) if len(words) > 4 else 280,
                    tuple(float(v) for v in words[1:4]), name='Target',
                    monster=True))
            elif words and words[0] == 'act' and len(words) >= 3:
                me = self.srv.char['char_id']
                category, anim = int(words[1], 0), int(words[2], 0)
                message = int(words[3], 0) if len(words) > 3 else \
                    ACT_MESSAGES.get(category, 0)
                self.queue.append(action_packet(
                    me, category, 0 if category == 1 else anim,
                    self.fx_target or me, 0 if category == 1 else anim,
                    message, 20 if category == 1 else 50))
            elif words and words[0] == 'area' and len(words) >= 3:
                me = self.srv.char['char_id']
                category, anim = int(words[1], 0), int(words[2], 0)
                if words[3:] == ['us']:
                    hit = [me] + [0x00100001 + k for k in range(
                        len(self.srv.char.get('others') or []))]
                else:
                    hit = [0x01000000 | (0x300 + k) for k in range(
                        len(self.srv.char.get('npcs') or []))]
                self.queue.append(multi_action_packet(
                    me, category, anim,
                    [(t, [(anim, ACT_MESSAGES.get(category, 2), 50, None,
                           None)]) for t in hit]))
            elif words and words[0] == 'main' and len(words) >= 2:
                self.srv.char['main'] = int(words[1], 0)
                self.queue += [self.char_update(), self.grap_list()]
            elif words and words[0] == 'motions':
                self.motions(words[1:])
            elif words and words[0] == 'emote' and len(words) >= 2:
                actor = (self.srv.char['char_id'], TARGID) \
                    if 'me' in words else (ACTOR_ID, ACTOR_INDEX)
                self.queue.append(self.emote_packet(
                    *actor, self.srv.char['char_id'], TARGID,
                    int(words[1], 0), 0, 0))
            elif words and words[0] == 'time' and len(words) >= 2:
                self.srv.clock = vana_offset(float(words[1]))  # the client reads the clock at a zone-in
                self.change_zone(self.zone, list(self.pos))
            else:
                self.say('commands: !zone <id> [x y z [rot]], '
                         '!wpos <x> <y> <z> [mode], '
                         '!mog <room> [zone [exit]], !mogmenu, '
                         '!std <n> [v ...], !sys <n> [a [b]], '
                         '!hp <k> <hp> [mp tp], !leave <k>, '
                         '!pos <x> <y> <z> [rot], !where, !time <hour>, '
                         '!buffs [id ...], !cast <spell> [animation], '
                         '!fxtarget <x> <y> <z> [model], '
                         '!act <category> <animation> [message], '
                         '!area <category> <animation> [us], '
                         '!main <model>, '
                         '!roe <record> <count>, !menu <kind>|all, '
                         '!motions [me] [from <step>] [race <n>], '
                         '!emote <n> [me]')
        except ValueError:
            self.say('numbers, please')

    CAST_SECONDS = 2.0

    def cast(self, spell, anim, target=None, reached=()):
        """The character casts spell on target (itself by default): its
        start (0x028 category 8), and CAST_SECONDS later its end
        (category 4), whose result shows effect animation anim: on
        another, 50 damage (message 2). reached: the others an area spell
        reaches."""
        me = self.srv.char['char_id']
        target = target or me
        self.casting_until = time.time() + (
            self.srv.char.get('cast_seconds') or self.CAST_SECONDS)
        # the start's argument is "ca" (0x6163), as a real server's
        self.queue.append(action_packet(me, 8, CAST_START, target, 0,
                                        3 if target == me else 327, spell))

        def finish():
            result = (anim, 7 if target == me else 2,
                      10 if target == me else 50, None, None)
            self.queue.append(multi_action_packet(
                me, 4, spell, [(t, [result]) for t in (target, *reached)]))
            if TRUST_SPELLS[0] <= spell <= TRUST_SPELLS[1]:
                self.queue.append(self.summoned_trust(spell))

        timer = threading.Timer(
            self.srv.char.get('cast_seconds') or self.CAST_SECONDS, finish)
        timer.daemon = True
        timer.start()
        log('zone', f'{self.addr} casts {spell} (animation {anim})')

    def summoned_trust(self, spell):
        """0x00E: the trust a trust spell calls, beside the character. Its
        PetNewFlag (0x04 at +0x24) makes the client play the trust's
        arrival, but only when the entity is new to it."""
        x, y, z, rot = self.pos
        self.summoned = getattr(self, 'summoned', 0) + 1
        index = 0x720 + self.summoned % 0x1E0  # each new to the client
        b = bytearray(0x4C)
        struct.pack_into('<IHBBfff', b, 0,
                         0x01000000 | (self.zone << 12) | index, index, 0x1F,
                         int(rot) & 255, x + 1.5 + self.summoned % 3, y,
                         z + 1.5)
        struct.pack_into('<BBBB', b, 0x18, 40, 40, 100, 0)
        b[0x21], b[0x23], b[0x24] = 0x08, 0x08, 0x45
        model = (self.srv.char.get('trust_models') or {}).get(str(spell))
        struct.pack_into('<HH', b, 0x2C, 0, model or TRUST_MODEL)
        b[0x30:0x40] = cstr(f'Trust{spell}', 16)
        return sub(0x00E, b)

    def change_zone(self, zone, pos):
        self.zone = zone
        self.pos = pos if pos else list(self.srv.zones.position(zone))
        self.zoning = True
        log('zone', f'{self.addr} -> {self.srv.zones.name(zone)} ({zone}) at {self.pos}')
        self.queue.append(self.logout_packet(2, zone_change=True))

    def logout_packet(self, state, zone_change=False):
        ip = socket.inet_aton(self.srv.host_ip) if zone_change else bytes(4)
        port = self.srv.args.zone_port if zone_change else 0
        p = sub(0x00B, struct.pack('<B3x4sI8xI', state, ip, port, 0))
        p.zone_out = True
        return p

    def say(self, text):
        msg = text.encode('ascii', 'replace')[:150]
        self.queue.append(sub(0x017, struct.pack('<BBH', 6, 0, self.zone) + bytes(15) + msg + b'\0'))

    # --- what the client is sent ---
    def party_finder(self, p):
        """The Party Finder's answers: the list for a refresh, an ack
        for register and withdraw, and a join request accepted, its
        leader's invite after it."""
        action = p[4]
        log('zone', f'party finder action {action}')
        mine = getattr(self, 'pf_mine', None)
        if action == 3:
            rows = PF_LISTINGS + ([mine] if mine else [])
            return ([pf_message(0)] + [pf_listing(e) for e in rows] +
                    [pf_message(2)])
        if action == 1:
            self.pf_mine = {
                'name': self.srv.char['name'], 'kind': p[9], 'cat': p[5],
                'role': p[8], 'job': 1, 'level': 1, 'id': 0x00100001,
                'comment': p[12:72].split(b'\0')[0].decode('latin-1')}
            return [pf_message(3)]
        if action == 2:
            self.pf_mine = None
            return [pf_message(4)]
        if action == 8:
            leader = p[8:24].split(b'\0')[0]
            return [pf_message(12, struct.pack('<BBx16s48s', 1, 0, leader,
                                               b'')),
                    sub(0x0DC, struct.pack('<IHBB16sH2x', 0x00100101,
                                           TARGID + 1, 0, 0,
                                           leader.ljust(16, b'\0'), 1))]
        return []

    def on_login(self):
        self.logged_in = True
        self.zoning = False
        self.queue += [sub(0x04F, bytes(4)), self.grap_list(), self.item_max(), self.login_packet()]

    def conquest_packet(self):
        """0x05E: each region's 4 bytes from +0x16 (its owner last),
        the days to the tally at
        +0x88 and our conquest points at +0x8C"""
        c = self.srv.char.get('conquest') or {}
        b = bytearray(0xB0)
        for i, owner in enumerate((c.get('owners') or [])[:19]):
            b[0x16 + 4 * i + 3] = owner
            if owner:  # its holder dominant, as the client draws the bars
                b[0x16 + 4 * i + 2] = 3 << 2 * (owner - 1) if owner <= 4 else 0
        b[0x88] = c.get('tally', 0)
        struct.pack_into('<i', b, 0x8C, c.get('points', 0))
        return sub(0x05E, b)

    def after_zone_in(self):
        c = self.srv.char
        q = [sub(0x008, b'\xff' * 48),  # every zone visited: every map viewable
             self.item_max(), self.grap_list(), self.job_info(), self.char_status(), self.char_stats(),
             self.party_member(), self.char_update()]
        held = b'\xff' * 64 if c.get('all_key_items') else bytes(64)
        q += [sub(0x055, held + held + struct.pack('<HH', table, 0))
              for table in range(7)]
        # the quest and mission logs: quests offered and completed per
        # area, missions done, then
        # the missions under way: 32 bytes of bits or words, then the log's type
        offered = (0x50, 0x58, 0x60, 0x68, 0x70, 0x78, 0x80, 0x88)
        logs = offered + tuple(x + 0x40 for x in offered) + (0xD0, 0xD8, 0x30, 0x38, 0xE0, 0xE8, 0xF0, 0xF8, 0x100, 0x108)
        bits = {int(k, 0) if isinstance(k, str) else k: v
                for k, v in (c.get('logs') or {}).items()}
        for port in logs:
            data = bytearray(32)
            for b in bits.get(port, ()):
                data[b // 8] |= 1 << b % 8
            q.append(sub(0x056, bytes(data) + struct.pack('<HH', port, 0)))
        words = (list(c.get('missions') or []) + [0] * 8)[:8]
        q.append(sub(0x056, struct.pack('<8I', *words)
                     + struct.pack('<HH', 0xFFFF, 0)))
        if c.get('status_demo'):
            q += self.status_demo()
        spells = b'\xff' * 128 if c.get('all_spells') else bytes(128)
        q += [sub(0x0AA, spells),
              sub(0x0AE, struct.pack('<Q', c.get('mounts', 0))),
              sub(0x0AC, self.abilities_known()),
              self.char_sync(),
              *self.merit_list(),
              self.blacklist()]
        if self.items is None:
            self.items = [list(i) for i in c.get('items') or []]
        q += self.bag_packets()
        # what is worn: the config's [equip slot, inventory slot] (0x050)
        q += [sub(0x050, struct.pack('<BBBB', inv, slot, 0, 0))
              for slot, inv in c.get('worn') or []]
        q += self.other_players()
        q += self.trust_packets()
        self.start_autocast()
        self.start_autoattack()
        self.start_brawl()
        q += self.roe_packets()
        q += [npc_packet(n.get('index', 0x300 + k), n['model'],
                         (self.pos[0] + n.get('dx', 0.0), self.pos[1],
                          self.pos[2] + n.get('dz', 4.0)),
                         name=n.get('name', 'NPC'),
                         monster=n.get('monster', False),
                         claim=n.get('claim', 0),
                         ident=0x01000000 | self.zone << 12 | n['index']
                         if 'index' in n else None)
              for k, n in enumerate(c.get('npcs') or [])]
        # the item containers in the order the game expects them, then
        # "all loaded"
        flags = 0
        for cid in (0, 1, 9, 2, 17, 8, 10, 11, 12, 13, 14, 15, 16, 3, 4, 5, 6, 7):
            flags |= 1 << cid
            q.append(sub(0x01D, struct.pack('<BB2xI', 0, cid, flags)))
        q.append(sub(0x01D, struct.pack('<BB2xI', 1, 18, flags)))
        self.queue += q
        self.say(f'{self.srv.zones.name(self.zone)} ({self.zone}). Say !help for commands.')

    def start_autocast(self):
        """The config's autocast, at its first monster."""
        auto = self.srv.char.get('autocast') or {}
        monsters = [k for k, n in enumerate(self.srv.char.get('npcs') or [])
                    if n.get('monster')]
        if not auto.get('spells') or not monsters:
            return
        target = 0x01000000 | (0x300 + monsters[0])

        def loop(k=0):
            entry = auto['spells'][k % len(auto['spells'])]
            if len(entry) == 4:
                category, number, anim, message = entry
                me = self.srv.char['char_id']
                at_foe = category in (2, 3)
                self.queue.append(action_packet(
                    me, category, number, target if at_foe else me,
                    anim, message, 50 if at_foe else 0))
            else:
                self.cast(entry[0], entry[1], target)
            timer = threading.Timer(auto.get('every', 10), loop, (k + 1,))
            timer.daemon = True
            timer.start()
        timer = threading.Timer(auto.get('every', 10), loop)
        timer.daemon = True
        timer.start()

    def start_autoattack(self):
        """The config's autoattack: engaged, a hit each round."""
        auto = self.srv.char.get('autoattack') or {}
        monsters = [k for k, n in enumerate(self.srv.char.get('npcs') or [])
                    if n.get('monster')]
        if not auto or not monsters:
            return
        target = 0x01000000 | (0x300 + monsters[0])
        me = self.srv.char['char_id']

        messages = auto.get('messages') or [1]

        def loop(k=0):
            if self.status != ENGAGED:
                self.set_status(ENGAGED)
            if time.time() >= self.casting_until:
                message, added = messages[k % len(messages)], None
                if isinstance(message, list):
                    message, added = message[0], tuple(message[1])
                self.queue.append(action_packet(
                    me, 1, 0, target, 0, message, 0 if message == 15 else 20,
                    added=added))
                k += 1
            timer = threading.Timer(auto.get('every', 3), loop, (k,))
            timer.daemon = True
            timer.start()
        timer = threading.Timer(auto.get('every', 3), loop)
        timer.daemon = True
        timer.start()

    def trade_step(self, kind):
        """0x022: a step of the trade, by the other player."""
        return sub(0x022, struct.pack('<IIH2x', self.trade_with[0], kind,
                                      self.trade_with[1]))

    def trade_open(self):
        """The trade's window opened, and the other's offer in it."""
        if not self.trade_with:
            return
        self.trade_counter = 1
        self.queue += [self.trade_step(TRADE_OPEN),
                       sub(0x023, struct.pack(
                           '<IHHBB24s2x', 12, self.trade_counter,
                           TRADE_ITEM, 0, 0, bytes(24)))]

    def trade_answer(self, kind):
        """0x033: the window taken up, let go, or confirmed; the other
        player confirms too, and it is done."""
        if kind == TRADE_OPEN:
            self.trade_open()
        elif kind == TRADE_CONFIRM:
            self.queue += [self.trade_step(TRADE_CONFIRM),
                           self.trade_step(TRADE_DONE)]
            self.trade_with = None
        else:
            self.queue.append(self.trade_step(TRADE_CANCEL))
            self.trade_with = None

    def abilities_known(self):
        """0x0AC: the config's abilities as its four bit tables."""
        a = self.srv.char.get('abilities') or {}
        b = bytearray(224)
        for kind, at in (('skills', 0), ('job', 64), ('pet', 128),
                         ('traits', 192)):
            for i in a.get(kind, []):
                b[at + i // 8] |= 1 << (i % 8)
        return bytes(b)

    def use_ability(self, action, number, target):
        """A job ability (9) or weapon skill (7): its action, and for an
        ability a recast in 0x119 (its timer id the number's low byte)."""
        me = self.srv.char['char_id']
        if action == 7:
            self.queue.append(action_packet(me, 3, number, target, 1,
                                            185, 300))
            return
        self.queue.append(action_packet(me, 6, number, me, 0, 100, 0))
        self.recasts[number & 0xFF] = time.time() + RECAST_SECONDS
        b = bytearray(0x100)
        now = time.time()
        live = [(t, int(end - now)) for t, end in self.recasts.items()
                if end > now][:31]
        for k, (timer, left) in enumerate(live):
            struct.pack_into('<HBBH', b, 8 * k, left, 0, timer, 0)
        self.queue.append(sub(0x119, bytes(b)))

    def start_brawl(self):
        """The config's brawl: the other players and the monsters fight,
        one of them acting each "every" seconds."""
        brawl = self.srv.char.get('brawl') or {}
        monsters = [0x01000000 | (0x300 + k) for k, n in
                    enumerate(self.srv.char.get('npcs') or [])
                    if n.get('monster')]
        players = [0x00100001 + k for k, _ in
                   enumerate(self.srv.char.get('others') or [])]
        if not brawl or not monsters or not players:
            return
        me = self.srv.char['char_id']
        rng = random.Random(1)

        def player_turn():
            actor = rng.choice(players)
            target = monsters[players.index(actor) % len(monsters)]
            if rng.randrange(brawl.get('skill_one_in', 8)) == 0:
                if brawl.get('skills') and rng.random() < 0.5:
                    number, anim = rng.choice(brawl['skills'])
                    return action_packet(actor, 3, number, target, anim,
                                         185, rng.randrange(100, 900))
                if brawl.get('spells'):
                    number, anim = rng.choice(brawl['spells'])
                    return action_packet(actor, 4, number, target, anim,
                                         2, rng.randrange(50, 400))
            roll = rng.random()
            if roll < 0.15:
                return action_packet(actor, 1, 0, target, 0, 15, 0)
            if roll < 0.3:
                return action_packet(actor, 1, 0, target, 0, 67,
                                     rng.randrange(60, 120))
            added = (1, 0, rng.randrange(5, 30), 163) if roll > 0.85 \
                else None
            return action_packet(actor, 1, 0, target, 0, 1,
                                 rng.randrange(20, 60), added=added)

        def monster_turn():
            actor = rng.choice(monsters)
            target = rng.choice(players + [me])
            message = 15 if rng.random() < 0.3 else 1
            return action_packet(actor, 1, 0, target, 0, message,
                                 0 if message == 15 else
                                 rng.randrange(5, 40))

        def loop():
            self.queue.append(player_turn() if rng.random() < 0.65
                              else monster_turn())
            timer = threading.Timer(brawl.get('every', 0.4), loop)
            timer.daemon = True
            timer.start()
        timer = threading.Timer(brawl.get('every', 0.4), loop)
        timer.daemon = True
        timer.start()

    def emote_packet(self, actor, actor_index, target, target_index, emote,
                     param, mode):
        """0x05A: an emote, as the server sends it to those near."""
        return sub(0x05A, struct.pack(
            '<IIHHHHHBx', actor, target, actor_index, target_index, emote,
            param, 0, mode) + bytes(32))

    def actor_packet(self, pos, status, speed=40, rot=0):
        """0x00D: the test player (ACTOR_ID) where pos is."""
        looks = self.looks()
        looks[0] = self.actor_race << 8
        b = bytearray(0x68)
        struct.pack_into('<IHBBfff', b, 0, ACTOR_ID, ACTOR_INDEX, 0x1F,
                         rot & 255, *pos)
        struct.pack_into('<BBBB', b, 0x18, speed, 40, 100, status)
        b[0x3F] = 10
        struct.pack_into('<9H', b, 0x44, *looks)
        b[0x56:0x66] = cstr('Actor', 16)
        return sub(0x00D, b)

    def motion_steps(self, me):
        """!motions' steps: each a line said and what it sends, as
        (label, status, packets) or (label, 'walk', speed) for a walk.
        A status of None leaves the status as it is."""
        c = self.srv.char['char_id']
        actor, index = (c, TARGID) if me else (ACTOR_ID, ACTOR_INDEX)
        other = (ACTOR_ID, ACTOR_INDEX) if me else (c, TARGID)

        def synth(outcome):
            return sub(0x030, struct.pack('<IHHBB2x', actor, index, 0x12,
                                          outcome, 44))

        steps = [
            ('idle', 0, []),
            ('fight: the weapon drawn', ENGAGED, []),
            ('an attack', None,
             [action_packet(actor, 1, 0, other[0], 0, 1, 20)]),
            ('a critical hit', None,
             [action_packet(actor, 1, 0, other[0], 0, 67, 90)]),
            ('hit by the other', None,
             [action_packet(other[0], 1, 0, actor, 0, 1, 20)]),
            ('a weapon skill', None,
             [action_packet(actor, 3, 32, other[0], 18, 185, 300)]),
            ('casting starts', None,
             [action_packet(actor, 8, CAST_START, other[0], 0, 327, 144)]),
            ('casting ends', None,
             [action_packet(actor, 4, 144, other[0], 144, 2, 50)]),
            ('an ability', None,
             [action_packet(actor, 6, 16, actor, 0, 100, 0)]),
            ('the weapon sheathed', 0, []),
            ('resting', RESTING, []), ('standing', 0, []),
            ('sitting', 47, []), ('standing', 0, []),
        ]
        for outcome, name in ((0, 'made'), (1, 'the crystal breaks'),
                              (2, 'high quality')):
            steps += [(f'synthesis, {name}', 44, [synth(outcome)]),
                      ('synthesis ends', 0, [])]
        for ending in ((57, 'a bite'), (51, 'the fight'),
                       (58, 'the catch')), \
                ((57, 'a bite'), (59, 'the rod breaks')), \
                ((60, 'the line breaks'),), ((62, 'giving up'),):
            steps.append(('fishing: the cast', 56, []))
            steps += [(f'fishing: {name}', status, [])
                      for status, name in ending]
            steps.append(('fishing ends', 0, []))
        steps += [(f'emote {e}', None,
                   [self.emote_packet(actor, index, other[0], other[1], e,
                                      1 if e == 2 else 0, 0)])
                  for e in EMOTES]
        steps += [('a dance, cut short by walking off', None,
                   [self.emote_packet(actor, index, 0, 0, 31, 0, 0)])]
        if not me:
            steps += [('walking off', 'walk', 40),
                      ('walking slowly', 'walk', 20)]
        steps += [('dying', 3, []), ('raised', 0, [])]
        return steps

    def motions(self, words):
        """!motions: each motion in turn, on the test player beside the
        character or with "me" on the character, MOTION_SECONDS apart,
        each said in the chat. Again stops it."""
        if getattr(self, 'motion_loop', None):
            self.motion_loop = None
            self.say('motions stopped')
            return
        me = 'me' in words
        first = int(words[words.index('from') + 1]) \
            if 'from' in words else 0
        self.actor_race = int(words[words.index('race') + 1]) \
            if 'race' in words else 1
        steps = self.motion_steps(me)
        token = self.motion_loop = object()
        home = list(self.pos[:3])
        home[0] += 2.0

        def walk(speed, seconds):
            """The test player round a circle, its updates sent
            unevenly, as a busy server sends them."""
            rng = random.Random(speed)
            angle, end = 0.0, time.time() + seconds
            last = time.time()
            while time.time() < end and self.motion_loop is token:
                time.sleep(rng.uniform(0.15, 0.7))
                now = time.time()
                angle += speed * 0.1 * (now - last) / 4.0
                last = now
                pos = (home[0] + 4.0 * math.cos(angle) - 4.0, home[1],
                       home[2] + 4.0 * math.sin(angle))
                facing = math.atan2(math.cos(angle), -math.sin(angle))
                self.queue.append(self.actor_packet(
                    pos, 0, speed, int(facing / (2 * math.pi) * 256)))
            self.queue.append(self.actor_packet(home, 0))

        def loop():
            if not me:
                self.queue.append(self.actor_packet(home, 0))
            for k in range(first, len(steps)):
                if self.motion_loop is not token:
                    return
                label, status, what = steps[k]
                self.say(f'motion {k}: {label}')
                log('zone', f'motion {k}: {label}')
                if status == 'walk':
                    walk(what, 8.0)
                    continue
                self.queue += what
                if status is not None:
                    if me:
                        self.set_status(status)
                    else:
                        self.queue.append(self.actor_packet(home, status))
                if label.endswith('walking off'):
                    time.sleep(0.6)
                    walk(40, 2.0)
                time.sleep(self.MOTION_SECONDS)
            self.motion_loop = None
            self.say('motions done')

        threading.Thread(target=loop, daemon=True).start()

    MOTION_SECONDS = 4.0

    def drop(self, item, count):
        """0x0D2: item into the pool's first free slot."""
        if not hasattr(self, 'pool'):
            self.pool = {}
        slot = next((k for k in range(10) if k not in self.pool), None)
        if slot is None:
            return
        self.pool[slot] = item
        b = bytearray(0x3C)
        struct.pack_into('<IIHHHHBB', b, 0, count, ACTOR_ID, 0, 0, item,
                         ACTOR_INDEX, slot, 0)
        struct.pack_into('<I', b, 0x14, int(time.time()))
        self.queue.append(sub(0x0D2, b))

    def trophy(self, slot, judge, lot=0):
        """0x0D3: our lot (judge 0, 0xFFFF a pass), or the slot won
        (1) or lost (3)."""
        c = self.srv.char
        b = bytearray(0x34)
        name = cstr(c['name'], 16)
        struct.pack_into('<IIHhHh', b, 0, c['char_id'] if judge != 3 else 0,
                         c['char_id'] if judge == 0 else 0, TARGID,
                         lot if lot != 0xFFFF else 0, TARGID,
                         -1 if lot == 0xFFFF else lot)
        b[0x10], b[0x11] = slot, judge
        b[0x12:0x22] = name if lot != 0xFFFF else bytes(16)
        b[0x22:0x32] = name
        self.queue.append(sub(0x0D3, b))

    @staticmethod
    def bazaar_item(slot, item, count, price):
        """0x105: one item of a bazaar: price, count, tax, item, slot."""
        return sub(0x105, struct.pack('<IIHHB', price, count, 0, item, slot)
                   + bytes(27))

    def offer(self, what):
        """0x0F9: a Raise or a Tractor offered to us, dead."""
        self.queue.append(sub(0x0F9, struct.pack(
            '<IHH', self.srv.char['char_id'], TARGID,
            1 if what == 'raise' else 2)))

    def set_status(self, status):
        self.status = status
        self.queue += [self.char_update(), self.char_status()]

    def start_logout(self):
        """Rests the character, then LOGOUT_SECONDS later logs it out."""
        def done():
            self.logout_timer = None
            self.queue.append(self.logout_packet(1))
            log('zone', f'{self.addr} logs out')
        self.set_status(RESTING)
        self.say(f'Logging out in {LOGOUT_SECONDS} seconds.')
        self.logout_timer = threading.Timer(LOGOUT_SECONDS, done)
        self.logout_timer.daemon = True
        self.logout_timer.start()

    def stop_logout(self):
        """Stands the character, its logout (if any) stopped."""
        if self.logout_timer:
            self.logout_timer.cancel()
            self.logout_timer = None
            self.say('Logout cancelled.')
        self.set_status(0)

    # a guild shop's goods: item, stock or bought, most, price
    GUILD_SELLS = [[4096, 12, 20, 300], [17440, 1, 5, 900],
                   [4097, 0, 20, 300]]
    GUILD_BUYS = [[4096, 2, 30, 60]]

    def guild_list(self, buys):
        """0x085 (what the guild buys) or 0x083 (what it sells), in one
        part"""
        goods = self.GUILD_BUYS if buys else self.GUILD_SELLS
        b = bytearray(0xF4)
        for k, (iid, count, most, price) in enumerate(goods):
            struct.pack_into('<HBBi', b, 8 * k, iid, count, most, price)
        b[0xF0], b[0xF1] = len(goods), 0x80
        return sub(0x085 if buys else 0x083, b)

    def guild_trade(self, p, sell):
        """0x0AA or 0x0AC answered (0x082, 0x084): the stock after, how
        many traded (-1 refused); the inventory changed"""
        iid, slot, count = struct.unpack_from('<HBB', p, 4)
        goods = self.GUILD_BUYS if sell else self.GUILD_SELLS
        for g in goods:
            if g[0] != iid:
                continue
            if sell and 1 <= slot <= len(self.items) and \
                    self.items[slot - 1][0] == iid:
                count = min(count, self.items[slot - 1][1], g[2] - g[1])
                self.items[slot - 1][1] -= count
                if self.items[slot - 1][1] <= 0:
                    self.items[slot - 1] = [0, 0]
                g[1] += count
            elif not sell and g[1]:
                count = min(count, g[1])
                g[1] -= count
                self.items.append([iid, count])
            else:
                break
            what = 'sell' if sell else 'buy'
            log('zone', f'guild {what} {count} {iid}')
            return [sub(0x084 if sell else 0x082, struct.pack(
                '<HBb', iid, g[1], count))] + self.bag_packets()
        return [sub(0x084 if sell else 0x082,
                    struct.pack('<HBb', iid, 0, -1))]

    def ls_message(self, kind):
        """0x0CC: the linkshell's message, its kind 1 newly set or 2
        loaded"""
        b = bytearray(0xAC)
        b[0] = 0x70
        text = self.srv.char.get('ls_message', 'Welcome to the shell.')
        b[4:4 + len(text[:128])] = text[:128].encode('latin-1')
        b[0x88:0x88 + 6] = b'Tester'
        struct.pack_into('<H', b, 0x98, kind)
        return sub(0x0CC, b)

    # Widescan's finds: index, level, kind (1 an NPC, 2 a monster) and
    # place from us in x and z
    SCAN_DEMO = ((5, 0, 1, 10, 20), (40, 0, 1, -30, 5), (300, 25, 2, 60, -40),
                 (301, 30, 2, -80, -80))

    def widescan(self, t, word):
        """0x0F4 asks for a scan: its start, finds and end (0x0F6 1, each
        0x0F4, 0x0F6 2). 0x0F5 tracks an index: where it is (0x0F5).
        0x0F6 stops tracking (0x0F6 3)."""
        if t == 0x0F6:
            return [sub(0x0F6, bytes([3, 0, 0, 0]))]
        if t == 0x0F5:
            for index, level, _, dx, dz in self.SCAN_DEMO:
                if index == word:
                    x, y, z = self.pos[:3]
                    return [sub(0x0F5, struct.pack(
                        '<fffBxHBxxx', x + dx, y, z + dz, level, index, 1))]
            return []
        out = [sub(0x0F6, bytes([1, 0, 0, 0]))]
        for index, level, kind, dx, dz in self.SCAN_DEMO:
            out.append(sub(0x0F4, struct.pack(
                '<HBBhh16s', index, level, kind, dx, dz, b'')))
        return out + [sub(0x0F6, bytes([2, 0, 0, 0]))]

    @staticmethod
    def pbx(command, slot, result, item=None, count=-1, box=1):
        """0x04B: what was asked, the box, a slot, the result, a count
        (Check's at +0xE for the box we receive in, +0xF for the other),
        then the item: Stat (7 received, 1 set, 3 sent, 5 not sent), who
        sent it or who it goes to, its number and how many"""
        b = bytearray(0x54)
        check = command == 5
        struct.pack_into('<BbbbiBbbb', b, 0, command, box, slot, -1, -1,
                         result, -1 if check else count,
                         count if check and box == 1 else -1,
                         count if check and box == 2 else -1)
        if item:
            iid, many, who = item[:3]
            stat = 7 if box == 1 else 3 if item[3] else 5
            struct.pack_into('<I16s', b, 0x0C, stat, who.encode()[:16])
            struct.pack_into('<H', b, 0x2C, iid)
            struct.pack_into('<I', b, 0x34, many)
        return sub(0x04B, b)

    def give(self, iid, many):
        """An item into the inventory's first empty slot"""
        for i in self.items:
            if not i[0]:
                i[:] = [iid, many]
                return
        self.items.append([iid, many])

    def dbox(self, p):
        """Answers a delivery box message (0x04D) as LandSandBoat does.
        In the box we receive in the char's 'dbox' [item, count, sender]
        items wait to be brought in; the box we send from takes stacks of
        the inventory, each [item, count, to, sent]."""
        command, _, slot, inv, stack = struct.unpack_from('<BBbbi', p, 4)
        waiting = self.srv.char.setdefault('dbox', [])
        if not hasattr(self, 'dbox_boxes'):
            self.dbox_boxes = {1: [None] * 8, 2: [None] * 8}
            self.dbox_box = 1
        if command in (0x0D, 0x0E):
            self.dbox_box = 1 if command == 0x0E else 2
        box = self.dbox_box
        slots = self.dbox_boxes[box]
        here = 0 <= slot < 8 and slots[slot]
        log('zone', f'delivery box {box}: {command:#x} slot {slot}')
        if command in (0x0D, 0x0E, 0x0F):
            return [self.pbx(command, -1, 1,
                             box=-1 if command == 0x0F else box)]
        if command == 0x01:
            return [self.pbx(1, i, 1, slots[i],
                             sum(1 for s in slots if s), box)
                    for i in range(8)]
        if command == 0x05:
            free = sum(1 for s in slots if not s)
            new = min(free, len(waiting)) if box == 1 else 0
            return [self.pbx(5, -1, 2, count=-1, box=box),
                    self.pbx(5, -1, 1, count=new, box=box)]
        if command == 0x06 and waiting and 0 <= slot < 8 and \
                not slots[slot]:
            slots[slot] = tuple(waiting.pop(0)) + (False,)
            return [self.pbx(6, slot, 2), self.pbx(6, slot, 1, slots[slot])]
        if command == 0x08 and here:
            return [self.pbx(8, slot, 1, slots[slot])]
        if command == 0x0A and here and not (box == 2 and here[3]):
            got, slots[slot] = slots[slot], None
            self.give(got[0], got[1])
            return [self.pbx(0x0A, slot, 1, got, box=box)] + \
                self.bag_packets()
        if command == 0x09 and here:  # sent back to who sent it
            got, slots[slot] = slots[slot], None
            return [self.pbx(9, slot, 2, got), self.pbx(9, slot, 1, got)]
        if command == 0x02 and 0 <= slot < 8 and not here and \
                1 <= inv <= len(self.items) and self.items[inv - 1][0]:
            iid, have = self.items[inv - 1]
            many = min(stack, have)
            to = bytes(p[0x10:0x20]).split(b'\0')[0].decode('latin-1')
            self.items[inv - 1][1] -= many
            if self.items[inv - 1][1] <= 0:
                self.items[inv - 1] = [0, 0]
            slots[slot] = (iid, many, to, False)
            return [self.pbx(2, slot, 1, slots[slot], box=2)] + \
                self.bag_packets()
        if command in (0x03, 0x04) and here:  # sent, or called back
            slots[slot] = here[:3] + (command == 0x03,)
            return [self.pbx(command, slot, 2, slots[slot], box=2),
                    self.pbx(command, slot, 1, slots[slot], box=2)]
        return []

    def bag_packets(self):
        """0x020 for each inventory slot, empty ones too."""
        out = []
        for slot in range(1, 81):
            iid, count = (self.items[slot - 1] if slot <= len(self.items)
                          else (0, 0))
            price = self.prices.get(slot, 0) if iid else 0
            out.append(sub(0x020, struct.pack(
                '<IIHBB', count if iid else 0, price, iid, 0, slot)
                + bytes(0x18)))
        for bag, slot, iid, ext in self.srv.char.get('furniture', []):
            out.append(sub(0x020, struct.pack(
                '<IIHBBB', 1, 0, iid, bag, slot, 0)
                + bytes.fromhex(ext).ljust(0x18, b'\0')[:0x18]))
        return out

    def synth_result(self):
        """A synthesis's end: its slots used up, one of its first
        ingredient made, then the result (0x06F, success)."""
        used, self.synth = self.synth, None
        made = self.items[used[1] - 1][0] if len(used) > 1 else 0
        for slot in used:
            if 1 <= slot <= len(self.items) and self.items[slot - 1][0]:
                self.items[slot - 1][1] -= 1
                if self.items[slot - 1][1] <= 0:
                    self.items[slot - 1] = [0, 0]
        if made:
            for i in self.items:
                if not i[0]:
                    i[:] = [made, 1]
                    break
            else:
                self.items.append([made, 1])
        return self.bag_packets() + [sub(0x06F, struct.pack(
            '<BbBxH', 0, 0, 1, made) + bytes(0x22))]

    def server_message(self, lang, stamp, offset):
        """0x04D: the server message (the login message), up to 236 bytes of it at offset"""
        text = self.srv.args.motd.encode('ascii', 'replace') + b'\0'
        part = text[offset:offset + 236]
        return sub(0x04D, struct.pack('<BbBBiiii', 1 if offset == 0 else 2, 1, 1, lang, stamp or int(time.time()),
                                      len(text), offset, len(part)) + part)

    def blacklist(self):
        """0x041: the char's 'blacklist' [id, name], 12 at most (the
        list's start and last part)"""
        names = self.srv.char.get('blacklist', [])[:12]
        b = bytearray(240)
        for k, (pid, name) in enumerate(names):
            struct.pack_into('<I16s', b, 20 * k, pid, name.encode())
        return sub(0x041, bytes(b) + struct.pack('<bbH', 3, len(names), 0))

    def female(self):
        return self.srv.char['race'] in (2, 4, 6, 7)

    def looks(self):
        c = self.srv.char
        return [c['face'] | (c['race'] << 8), c['head'] + 0x1000, c['body'] + 0x2000, c['hands'] + 0x3000,
                c['legs'] + 0x4000, c['feet'] + 0x5000, c['main'] + 0x6000, c['sub'] + 0x7000, c['ranged'] + 0x8000]

    def grap_list(self):
        return sub(0x051, struct.pack('<9H2x', *self.looks()))

    def item_max(self):
        b = bytearray(96)  # 18 container sizes, then 18 usable sizes
        for i in range(18):
            b[i] = 81
            struct.pack_into('<H', b, 32 + 2 * i, 81)
        return sub(0x01C, b)

    def login_packet(self):
        """0x00A: the zone, where the character stands in it, the clock, the music"""
        c = self.srv.char
        now = int(time.time())
        x, y, z, rot = self.pos
        b = bytearray(0x100)
        struct.pack_into('<IHBbfff', b, 0x00, c['char_id'], TARGID, 0, (int(rot) + 128) % 256 - 128, x, y, z)
        struct.pack_into('<BBBB', b, 0x18, c['speed'], 40, 100, 0)  # speed, animation speed, HP%, status
        struct.pack_into('<I', b, 0x1C, (self.female() * 128 + (1 << c['size'])) << 8)
        struct.pack_into('<I', b, 0x24, 0x0100)
        struct.pack_into('<IIII', b, 0x2C, self.zone, 0, now, now - VANA_EPOCH + self.srv.clock)
        struct.pack_into('<HH9H', b, 0x3C, 0, self.zone, *self.looks())
        music = self.srv.zones.music.get(self.zone, (0, 0, 0, 0))
        struct.pack_into('<5H', b, 0x52, *music, 0xD4)
        struct.pack_into('<H', b, 0x64, c['weather'])
        # login state: 1 in the Mog House, 2 in the game
        struct.pack_into('<I', b, 0x7C, 1 if self.mog else 2)
        b[0x80:0x90] = cstr(c['name'], 16)
        struct.pack_into('<II', b, 0x9C, 3600, 60 * 360)  # play time, death counter
        # the room's model (0x01FF none); upstairs, sub map 2 (LandSandBoat)
        b[0xA4] = 2 if 0x267 <= self.mog <= 0x26A else 0
        struct.pack_into('<H', b, 0xA6, self.mog or 0x01FF)
        b[0xAA] = self.mog_exit if self.mog else 0
        b[0xAC:0xF0] = self.dancer()
        struct.pack_into('<I', b, 0xFC, 1)
        return sub(0x00A, b)

    def dancer(self):
        """the job and stats summary 0x00A and 0x01B share (0x44 bytes)"""
        c = self.srv.char
        b = bytearray(0x44)
        struct.pack_into('<HHBBBBI', b, 0, c['race'], c['face'], c['main_job'], c['face'], c['size'], c['sub_job'],
                         0xFFFFFFFE)
        b[0x0C + c['main_job']] = c['main_level']
        struct.pack_into('<7H', b, 0x1C, *([50] * 7))
        struct.pack_into('<ii', b, 0x38, c['hp'], c['mp'])
        b[0x40] = 1
        return b

    def job_info(self):
        """0x01B: jobs and levels.

        With status_demo, each job's level from +0x49 (from the head).
        """
        c = self.srv.char
        b = bytearray(self.dancer() + bytes(0x68 - 0x44))
        # job_lev2: every job's level, by job, as LandSandBoat fills it
        b[0x44 + c['main_job']] = c['main_level']
        if c['sub_job']:
            b[0x44 + c['sub_job']] = c['sub_level']
        if self.srv.char.get('status_demo'):
            for job in range(22):
                b[0x45 + job] = (job * 7) % 99 + 1
        return sub(0x01B, b)

    def status_demo(self):
        """With status_demo: skills (0x062: 16 bits a skill from +0x80,
        crafts from +0xE0),
        merits (0x063 type 2) and job points (0x063 type 5)"""
        skills = bytearray(0xFC)
        for skill in range(1, 46):
            struct.pack_into('<H', skills, 0x7C + 2 * skill, skill * 9 % 400)
        for craft in range(10):
            struct.pack_into('<H', skills, 0xDC + 2 * craft,
                             (craft * 11) << 5 | craft % 10)
        jp = bytearray(0x9C)
        struct.pack_into('<HH', jp, 0, 5, 0x98)
        for job in range(1, 23):
            struct.pack_into('<HHH', jp, 0x08 + 6 * job, job * 100,
                             job * 3, job * 50)
        return [sub(0x062, skills), self.merit_info(), sub(0x063, jp)]

    # With status_demo, a few merits: HP/MP, attributes, others, the
    # warrior's two groups and a weapon skill
    DEMO_MERITS = ([0x40, 0x42, 0x44] + list(range(0x80, 0x8E, 2))
                   + list(range(0x140, 0x14A, 2))
                   + list(range(0x180, 0x18A, 2))
                   + list(range(0x800, 0x808, 2)) + [0x680, 0x682])

    def merit_info(self):
        """0x063 type 2: limit points, merit points (7 bits) with bit 13
        set (we may earn limit points) and bit 15 while we do, the most
        points, after its type (2)"""
        c = self.srv.char
        word = c.get('merit_points', 7) | 0x2000
        if c.get('merit_mode'):
            word |= 0x8000
        b = bytearray(12)
        struct.pack_into('<HHHHB', b, 0, 2, 0x0C, 1234, word, 30)
        return sub(0x063, b)

    def merit_entry(self, mid):
        """A merit's number, next cost (0 outside a Mog House) and
        count"""
        count = self.srv.char.setdefault('merits', {}).get(mid, 0)
        cost = 0 if not self.mog or count >= 5 else count + 1
        return struct.pack('<HBB', mid, cost, count)

    def merit_list(self):
        """0x08C: the demo merits, or none"""
        if not self.srv.char.get('status_demo'):
            return [sub(0x08C, bytes(8))]
        ids = self.DEMO_MERITS
        return [sub(0x08C, struct.pack('<HH', len(ids), 0)
                    + b''.join(self.merit_entry(m) for m in ids)
                    + bytes(4))]

    def currencies(self, which):
        """0x113 or 0x118, a few of them set with status_demo"""
        b = bytearray(0xFC if which == 0x113 else 0x9C)
        if self.srv.char.get('status_demo'):
            for at in range(0, len(b) - 4, 16):
                struct.pack_into('<I', b, at, at * 37)
        return sub(which, b)

    def party_member(self):
        """0x0DF: the character's HP/MP/TP line in the party list"""
        c = self.srv.char
        b = bytearray(0x24)
        struct.pack_into('<IIIIHBBBBH', b, 0, c['char_id'], c['hp'], c['mp'], 0, TARGID, 100, 100, 0, 0, self.zone)
        struct.pack_into('<BBBB', b, 0x1C, c['main_job'], c['main_level'], c['sub_job'], c['sub_level'])
        return sub(0x0DF, b)

    def char_stats(self):
        """0x061: HP, MP, jobs, base stats, home point"""
        c = self.srv.char
        b = bytearray(0x70)
        struct.pack_into('<iiBBBBhh', b, 0, c['hp'], c['mp'], c['main_job'], c['main_level'], c['sub_job'],
                         c['sub_level'], 0, 1000)
        struct.pack_into('<7H', b, 0x10, *([50] * 7))
        struct.pack_into('<hh', b, 0x2C, 100, 100)
        struct.pack_into('<HHHH', b, 0x40, 0, 1, 0, self.zone)
        b[0x4C] = c['nation']
        # exemplar points to the next master level (packet +0x6C): 2500 at master level 0, as a server
        # sends it; pointwatch reads the master level back from this number
        struct.pack_into('<I', b, 0x68, 2500)
        return sub(0x061, b)

    def effect_times(self):
        """0x063 kind 9: our effects' icons and ends, the first 45 s
        away and the rest 5 minutes, in Vana'diel's timestamp times 60
        (kept to 32 bits), as LandSandBoat sends them."""
        clock = int(time.time()) - VANA_EPOCH + self.srv.clock
        b = bytearray(0xC4)
        struct.pack_into('<HH', b, 0, 9, 0xC4)
        buffs = getattr(self, 'buffs', None) or []
        for i in range(32):
            icon = buffs[i] if i < len(buffs) else 0xFF
            left = 45 if i == 0 else 300
            struct.pack_into('<H', b, 4 + 2 * i, icon)
            struct.pack_into('<I', b, 0x44 + 4 * i,
                             ((clock + left) * 60) & 0xFFFFFFFF
                             if i < len(buffs) else 0x7FFFFFFF)
        return sub(0x063, b)

    def party_effects(self, k, effects):
        """0x076: other player k's effects, as their party slot's."""
        b = bytearray(5 * 48)
        struct.pack_into('<IH', b, 0, 0x00100001 + k, TARGID + 1 + k)
        high = 0
        for i in range(32):
            e = effects[i] if i < len(effects) else 0xFF
            b[16 + i] = e & 0xFF
            high |= ((e >> 8) & 3) << (2 * i)
        struct.pack_into('<Q', b, 8, high)
        return sub(0x076, b)

    def char_status(self):
        """0x037: status icons, flags, speed"""
        c = self.srv.char
        b = bytearray(0x5C)
        b[0:32] = b'\xff' * 32  # no status effects, unless !buffs gave some
        bits = 0
        buffs = getattr(self, 'buffs', None)
        if buffs is None:
            buffs = c.get('buffs') or []
        for i, icon in enumerate(buffs[:32]):
            b[i] = icon & 0xFF
            bits |= ((icon >> 8) & 3) << (2 * i)
        struct.pack_into('<Q', b, 0x48, bits)
        flags0 = (self.female() << 8) | ((c['size'] & 3) << 11) | (100 << 16)
        flags1 = (c['speed'] & 0xFFF) | (40 << 17)
        struct.pack_into('<III', b, 0x20, c['char_id'], flags0, flags1)
        b[0x2C] = self.status
        struct.pack_into('<II', b, 0x38, 60 * 360, int(time.time()) - VANA_EPOCH + self.srv.clock + 360)
        b[0x54] = 0x10
        return sub(0x037, b)

    def char_update(self):
        """0x00D: the character as an entity in the zone (position, flags, model, name)"""
        c = self.srv.char
        x, y, z, rot = self.pos
        b = bytearray(0x68)
        struct.pack_into('<IHBBfff', b, 0, c['char_id'], TARGID, 0x1F, int(rot) & 255, x, y, z)
        struct.pack_into('<BBBB', b, 0x18, c['speed'], 40, 100, self.status)
        struct.pack_into('<I', b, 0x1C, ((c['size'] & 3) << 9) | (self.female() << 15))
        b[0x3F] = 10  # hitbox size, tenths
        struct.pack_into('<9H', b, 0x44, *self.looks())
        b[0x56:0x66] = cstr(c['name'], 16)
        return sub(0x00D, b)

    def other_players(self):
        """0x00D for each of the config's other players."""
        out = []
        x, y, z, rot = self.pos
        for k, o in enumerate(self.srv.char.get('others') or []):
            looks = self.looks()
            looks[0] = o.get('face', 0) | (o.get('race', 1) << 8)
            if 'main' in o:
                looks[6] = o['main'] + 0x6000
            b = bytearray(0x68)
            struct.pack_into('<IHBBfff', b, 0, 0x00100001 + k,
                             TARGID + 1 + k, 0x1F,
                             int(rot + o.get('turn', 0)) & 255,
                             x + o.get('dx', 2.0), y, z + o.get('dz', 0.0))
            struct.pack_into('<BBBB', b, 0x18, 40, 40, 100, 0)
            b[0x3F] = 10
            struct.pack_into('<9H', b, 0x44, *looks)
            b[0x56:0x66] = cstr(o.get('name', f'Other{k}'), 16)
            if o.get('bazaar'):
                b[0x1F] |= 0x80  # Flags1's BazaarFlag
            out.append(sub(0x00D, b))
            if o.get('party'):
                out.append(self.party_line(k, o))
        if any(o.get('party') for o in self.srv.char.get('others') or []):
            out.append(self.own_party_line())
        return out

    def roe_packets(self):
        """Records of Eminence: sparks (0x110), the records set and their
        counts (0x111), the records done, a quarter each (0x112). The
        config's "roe_done" lists the done; "roe_set" those set."""
        c = self.srv.char
        if not hasattr(self, 'roe_slots'):
            self.roe_slots = [0] * 64
            for k, rid in enumerate((c.get('roe_set') or [])[:30]):
                self.roe_slots[k] = rid
        done = bytearray(512)
        for rid in c.get('roe_done') or []:
            if 0 <= rid < 4096:
                done[rid >> 3] |= 1 << (rid & 7)
        out = [sub(0x110, struct.pack('<IHH8B', c.get('sparks', 1000), 0, 0,
                                      *([0] * 8))),
               sub(0x111, struct.pack('<64I', *self.roe_slots))]
        out += [sub(0x112, bytes(done[128 * q:128 * (q + 1)]) +
                    struct.pack('<HH', q, 0)) for q in range(4)]
        return out

    def roe_set(self, rid, on):
        """0x10C or 0x10D: the record set in a free slot, or taken off."""
        self.roe_packets()
        slots = self.roe_slots
        if on and all(v & 0xFFF != rid for v in slots[:30]):
            free = [k for k in range(30) if not slots[k]]
            if free:
                slots[free[0]] = rid
        elif not on:
            self.roe_slots = [0 if v & 0xFFF == rid else v for v in slots]
        what = 'set' if on else 'taken off'
        log('zone', f'record {rid} {what}')
        self.queue += self.roe_packets()[:2]

    def own_party_line(self):
        """0x0DD: the character in its own party, as its leader (GAttr
        bit 2, at +0x10 of the body)."""
        c = self.srv.char
        b = bytearray(0x3C)
        struct.pack_into('<4II', b, 0, c['char_id'], c['hp'], c['mp'], 0,
                         4)
        struct.pack_into('<H', b, 0x14, TARGID)
        b[0x19], b[0x1A] = 100, 100
        struct.pack_into('<H', b, 0x1C, self.zone)
        b[0x24:0x34] = cstr(c['name'], 16)
        return sub(0x0DD, b)

    def trust_packets(self):
        """Each trust: its first 0x00E, an update after, and its 0x0DD."""
        out = []
        x, y, z, rot = self.pos
        for k, t in enumerate(self.srv.char.get('trusts') or []):
            index = t.get('index', 0x700 + k)
            tid = 0x01000000 | (self.zone << 12) | index
            looks = self.looks()
            looks[0] = t.get('face', 0) | (t.get('race', 1) << 8)
            pos = (x + t.get('dx', 1.5), y, z + t.get('dz', 1.5))
            for first in (True, False):
                b = bytearray(0x52 if first else 0x44)
                struct.pack_into('<IHBBfff', b, 0, tid, index,
                                 0x57 if first else 0x07, int(rot) & 255,
                                 *pos)
                if first:
                    b[0x14] = 0x01
                struct.pack_into('<BBBB', b, 0x18, 40, 40, 100, 0)
                b[0x21], b[0x23], b[0x24] = 0x08, 0x08, 0x45
                struct.pack_into('<H9H', b, 0x2C, 1, *looks)
                if first:
                    b[0x40:0x50] = cstr(t.get('name', f'Trust{k}'), 16)
                out.append(sub(0x00E, b))
            b = bytearray(0x3C)
            struct.pack_into('<4I', b, 0, tid, 1000, 300, 0)
            struct.pack_into('<H', b, 0x14, index)
            b[0x19], b[0x1A] = 100, 100
            struct.pack_into('<H', b, 0x1C, self.zone)
            b[0x24:0x34] = cstr(t.get('name', f'Trust{k}'), 16)
            out.append(sub(0x0DD, b))
        return out

    def party_line(self, k, o):
        """0x0DD: other player k in the party, its HP, MP and TP."""
        p = o['party']
        b = bytearray(0x3C)
        struct.pack_into('<5I', b, 0, 0x00100001 + k, p.get('hp', 1000),
                         p.get('mp', 500), p.get('tp', 0),
                         p.get('party_no', 0) & 3)
        struct.pack_into('<H', b, 0x14, TARGID + 1 + k)
        b[0x19], b[0x1A] = p.get('hpp', 100), p.get('mpp', 100)
        struct.pack_into('<H', b, 0x1C, self.zone)
        b[0x1E:0x22] = bytes(p.get('jobs', (1, 75, 13, 37)))
        b[0x24:0x34] = cstr(o.get('name', f'Other{k}'), 16)
        return sub(0x0DD, b)

    def party_attr(self, k, o):
        """0x0DF: other player k's HP, MP and TP, and jobs."""
        p = o['party']
        b = bytearray(0x24)
        struct.pack_into('<4IH', b, 0, 0x00100001 + k, p.get('hp', 1000),
                         p.get('mp', 500), p.get('tp', 0), TARGID + 1 + k)
        b[0x12], b[0x13] = p.get('hpp', 100), p.get('mpp', 100)
        struct.pack_into('<H', b, 0x16, self.zone)
        b[0x1C:0x20] = bytes(p.get('jobs', (1, 75, 13, 37)))
        return sub(0x0DF, b)

    def group_table(self):
        """0x0C8: who is in the party, us first; none when we're alone."""
        others = self.srv.char.get('others') or []
        ids = [k for k, o in enumerate(others) if o.get('party')]
        rows = [(self.srv.char['char_id'], TARGID)] if ids else []
        rows += [(0x00100001 + k, TARGID + 1 + k) for k in ids]
        b = bytearray(4 + 20 * 12)
        for i, (uid, index) in enumerate(rows):
            struct.pack_into('<IH', b, 4 + 12 * i, uid, index)
            struct.pack_into('<H', b, 4 + 12 * i + 8, self.zone)
        return sub(0x0C8, b)

    def char_sync(self):
        """0x067 kind 2: the character's own entry"""
        c = self.srv.char
        b = bytearray(0x24)
        struct.pack_into('<BBHI', b, 0, 2, 9, TARGID, c['char_id'])
        struct.pack_into('<I', b, 0x1C, c.get('mog_host', 0))
        b[0x20] = 1 if c.get('mog_open') else 0  # MogHouseFlag
        b[0x21] = c['main_level']
        b[0x23] = 1 if c.get('mog_2f') else 0  # MogExpansionFlag
        return sub(0x067, b)

    def build(self, client_hdr, next_id=True):
        """The next packet: what is queued, compressed, signed and enciphered."""
        if next_id:
            self.server_id = (self.server_id + 1) & 0xFFFF
        h = bytearray(client_hdr[:HDR])
        struct.pack_into('<HH', h, 0, self.server_id, self.client_id)
        struct.pack_into('<I', h, 8, int(time.time()))
        data, nbits, zone_out = self.pack()
        data += struct.pack('<I', nbits)
        data += md5(data)
        out = h + data
        self.cipher.run(out, HDR, (len(data) // 4) & ~1, True)
        self.last = out
        if zone_out:
            self.bump_key()
            self.srv.by_char[self.srv.char['char_id']] = self
            self.queue.clear()
        return bytes(out)

    def pack(self):
        """The queued messages the next packet takes, compressed (bytes and bit count), and whether one of
        them is the zone-out."""
        body = bytearray()
        zone_out = False
        while self.queue:
            p = self.queue[0]
            if len(body) + len(p) > 700 and body:  # Huffman can grow it; the client takes 1300
                break
            self.queue.pop(0)
            struct.pack_into('<H', p, 2, self.server_id)
            body += p
            zone_out = zone_out or p.zone_out
        data, nbits = self.srv.huff.compress(bytes(body))
        return data, nbits, zone_out

    def resend(self):
        """The last packet again, its header brought up to date (the header is not enciphered)."""
        struct.pack_into('<H', self.last, 2, self.client_id)
        struct.pack_into('<I', self.last, 8, int(time.time()))
        return bytes(self.last)


Server.session_class = ZoneSession


# --- start --------------------------------------------------------------------------------------

def tcp_listener(bind, port, handler, wrap=None):
    s = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
    s.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
    s.bind((bind, port))
    s.listen(8)

    def loop():
        while True:
            conn, addr = s.accept()
            if wrap:
                try:
                    conn = wrap.wrap_socket(conn, server_side=True)
                except (ssl.SSLError, OSError) as e:
                    log('auth', f'TLS: {e}')
                    conn.close()
                    continue
            threading.Thread(target=handler, args=(conn, addr), daemon=True).start()

    threading.Thread(target=loop, daemon=True).start()


def tls_context():
    """TLS for the auth port, with a self-signed certificate made once by the openssl command."""
    cache = os.path.join(os.path.expanduser('~'), '.cache', 'ffxi-staticserver')
    cert, key = os.path.join(cache, 'cert.pem'), os.path.join(cache, 'key.pem')
    if not (os.path.exists(cert) and os.path.exists(key)):
        os.makedirs(cache, exist_ok=True)
        try:
            subprocess.run(['openssl', 'req', '-x509', '-newkey', 'rsa:2048', '-nodes', '-days', '3650',
                            '-subj', '/CN=staticserver', '-keyout', key, '-out', cert],
                           check=True, capture_output=True)
        except (OSError, subprocess.CalledProcessError) as e:
            log('auth', f'no certificate ({e}): the auth port is off, use FFXI_LSB_SESSION')
            return None
    ctx = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
    ctx.minimum_version = ssl.TLSVersion.TLSv1_2
    ctx.load_cert_chain(cert, key)
    return ctx


class ArgumentParser(argparse.ArgumentParser):
    """argparse reading a word that starts with a negative number as a value on every Python, as 3.13
    and later do (--pos -322.43,5.0,-362.77,219): before 3.13 only a plain number like -90 was one."""

    def __init__(self, *args, **kwargs):
        super().__init__(*args, **kwargs)
        self._negative_number_matcher = re.compile(r'-\.?\d')


def main():
    ap = ArgumentParser(description=__doc__.split('\n\n')[0])
    ap.add_argument('--huffman', default=os.environ.get('FFXI_HUFFMAN'), help='folder with compress.dat')
    ap.add_argument('--config', help='JSON with character fields (see DEFAULT_CHAR)')
    ap.add_argument('--sql', help='a LandSandBoat sql/ folder: zone lines and music')
    ap.add_argument('--name')
    ap.add_argument('--zone', type=int)
    ap.add_argument('--pos', help='x,y,z[,rot]')
    ap.add_argument('--hour', type=float, help="Vana'diel's hour at sign-in (0-23); the clock runs on from it")
    ap.add_argument('--motd', default='Static server: no NPCs, no monsters. Say !help for commands.')
    ap.add_argument('--bind', default='0.0.0.0')
    ap.add_argument('--public-ip', default='127.0.0.1', help='the address the client reaches this server at')
    ap.add_argument('--session-hash', default='5354415449435345535349304e000001', help='32 hex digits')
    ap.add_argument('--auth-port', type=int, default=54231)
    ap.add_argument('--data-port', type=int, default=54230)
    ap.add_argument('--view-port', type=int, default=54001)
    ap.add_argument('--zone-port', type=int, default=54230)
    ap.add_argument('--search-port', type=int, default=54002)
    args = ap.parse_args()

    if not args.huffman:
        ap.error('--huffman (or FFXI_HUFFMAN): the folder holding compress.dat')
    huff = Huffman(args.huffman)
    char = dict(DEFAULT_CHAR)
    if args.config:
        with open(args.config) as f:
            char.update(json.load(f))
    if args.name:
        char['name'] = args.name
    if args.zone is not None:
        char['zone'] = args.zone
        char['pos'] = None
    if args.pos:
        v = [float(x) for x in args.pos.split(',')]
        char['pos'] = v[:3] + [int(v[3]) if len(v) > 3 else 0]
    if len(bytes.fromhex(args.session_hash)) != 16:
        ap.error('--session-hash: 32 hex digits')

    srv = Server(args, char, Zones(args.sql), huff)
    ctx = tls_context()
    if ctx:
        tcp_listener(args.bind, args.auth_port, srv.serve_auth, ctx)
    tcp_listener(args.bind, args.data_port, srv.serve_data)
    tcp_listener(args.bind, args.view_port, srv.serve_view)
    menutest.search_server(args.bind, args.search_port, Blowfish, md5, log)
    udp = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    udp.bind((args.bind, args.zone_port))
    log('server', f'{char["name"]} ({char["char_id"]:#x}) in {srv.zones.name(char["zone"])}; '
                  f'FFXI_LSB_SESSION={char["account_id"]}:{args.session_hash}')
    try:
        srv.serve_zone(udp)
    except KeyboardInterrupt:
        pass


if __name__ == '__main__':
    main()
