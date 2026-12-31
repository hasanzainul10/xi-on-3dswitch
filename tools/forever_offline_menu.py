"""The 3DS's way to the XI: Forever Offline launcher's Squad and Hardcore.

  "XI Forever Offline.exe" --run <this file> --kit <kit> [--address <a>]

forever_offline_server.py starts it with the servers. It runs under the
kit's own Python, which has the MariaDB and bcrypt drivers, and imports
the launcher's own Squad and Hardcore code from the kit, so the rules
are the launcher's.

Kits with a 3DS page carry their own copy, launcher_3ds_service.py, and
forever_offline_server.py runs that one. This copy is for older kits:
keep the two in step.

The protocol is one JSON object a line over TCP (port 54290), and one
JSON line back. Every request but "hello" carries the game account's
name and password ("user", "password"), checked as the login server
checks them, and acts only on that account's own characters. The
answer is {"ok": true, ...} or {"ok": false, "error": "<words>"}.

Squad changes wait until the character is signed out: the map server
keeps its squad in memory while it plays, as the launcher warns.

Visits to a friend's world (the launcher's co-op) go through the kit's
own launcher_coop: the 3DS gets the guest sign-in it plays there with.
While a character is away, the service looks in on its visit every 20
seconds, as the launcher does. A friend's invite code holds that
world's secret, so the 3DS is told only the friends' world names.

With the launcher's character folder on (CO-OP page, "play on another
PC"), a character back from a trip goes to that folder at once, and
each character on a trip leaves a <name>.away.json there, so the other
PCs know their copy is not the one in play.

GM levels, too, are for the world's own account only, so a friend's
account on this world cannot give itself the server's commands.

Hosting (friends visiting this world) runs the kit's own Host, here, for
the world's own account only: the one the launcher plays with. Its
first setup, a backup and the Windows Firewall rule, stays with the
launcher's CO-OP page.
"""
import argparse
import concurrent.futures
import hashlib
import importlib
import json
import os
import secrets
import socketserver
import sys
import threading
import time

PORT = 54290
VERSION = 1
# The oldest 3DS app this service serves (platforms/3ds/net/xifo.h's
# XIFO_VERSION). Raise it when a request changes in a way an older app
# would get wrong: that app then asks to be built again.
MIN_APP = 1
MAX_LINE = 4096
MAX_GM = 5  # the highest level a server command asks for
KEEP_SECONDS = 20
WORLD_SECONDS = 60  # how often the open worlds are asked how they are
WORLDS_SENT = 8  # the open worlds the 3DS lists
# In the launcher's character folder (CO-OP page, "play on another PC"):
# one per character on a trip from this PC, so the other PCs know their
# copy is not the one being played.
AWAY_EXT = '.away.json'
PC_ID = '3ds_pc_id.txt'  # this kit's name in its markers, nothing more


class Refused(Exception):
    """A request the service won't do, in words for the player."""


class Kit:
    """The kit's settings, its launcher modules and the database."""

    def __init__(self, kit):
        self.dir = kit
        with open(os.path.join(kit, 'config.json'), encoding='utf-8') as f:
            self.cfg = json.load(f)
        sys.path.insert(0, kit)
        self.sq = importlib.import_module('launcher_squad')
        self.hc = importlib.import_module('launcher_hardcore')
        self.coop = importlib.import_module('launcher_coop')
        self.pp = importlib.import_module('launcher_passport')
        self.host = None
        self.worlds = []  # the open worlds, as keep_worlds last saw them
        self.short_tried = 0.0  # when a short code was last asked of the Hub
        self.address = '127.0.0.1'
        self.bcrypt = importlib.import_module('bcrypt')
        self.server_dir = self.cfg.get('server_dir', '')
        self.sq.read_subjob_ratio(self.server_dir)
        self.lock = threading.Lock()

    def connect(self):
        return self.sq.connect(self.cfg)


def rows(conn, query, params=()):
    cur = conn.cursor()
    try:
        cur.execute(query, params)
        return cur.fetchall()
    finally:
        cur.close()


def password_ok(kit, given, stored):
    stored = str(stored or '')
    if stored.startswith('*'):
        # MariaDB's PASSWORD(), as the kit makes an account. The login
        # server turns it into bcrypt at the first sign-in.
        inner = hashlib.sha1(given.encode('utf-8')).digest()
        return stored == '*' + hashlib.sha1(inner).hexdigest().upper()
    if not stored.startswith('$2'):
        return given == stored
    # Python's bcrypt reads $2a$ and $2b$; $2y$ is the same hash
    if stored.startswith('$2y$'):
        stored = '$2b$' + stored[4:]
    return kit.bcrypt.checkpw(given.encode('utf-8'), stored.encode('ascii'))


def account(kit, conn, req):
    """The account's id and login, or Refused."""
    user = str(req.get('user', ''))
    found = rows(conn, 'SELECT id, password, status FROM accounts '
                 'WHERE login = ?', (user,))
    if not found or not password_ok(kit, str(req.get('password', '')),
                                    found[0][1]):
        raise Refused('Wrong name or password.')
    if int(found[0][2] or 1) != 1:
        raise Refused('This account is not active.')
    return int(found[0][0]), user


def own_char(kit, conn, accid, req):
    """The request's character id, after checking it is the account's."""
    try:
        charid = int(req.get('char', 0))
    except (TypeError, ValueError):
        charid = 0
    mine = {c for c, _ in kit.sq.list_characters(conn)}
    found = rows(conn, 'SELECT accid FROM chars WHERE charid = ?', (charid,))
    if not found or int(found[0][0]) != accid or charid not in mine:
        raise Refused('That character is not one of yours here.')
    return charid


def online(conn, charid):
    return bool(rows(conn, 'SELECT 1 FROM accounts_sessions '
                     'WHERE charid = ? LIMIT 1', (charid,)))


def signed_out(conn, charid):
    if online(conn, charid):
        raise Refused('Log this character out first: the world keeps its '
                      'squad while it plays.')


def own_mate(conn, charid, req):
    try:
        mate = int(req.get('mate', 0))
    except (TypeError, ValueError):
        mate = 0
    if not rows(conn, 'SELECT 1 FROM squad_mate WHERE id = ? AND charid = ?',
                (mate, charid)):
        raise Refused('That squad mate is not in this squad.')
    return mate


def mate_name(req):
    name = str(req.get('name', '')).strip()
    if not (name.isalpha() and name.isascii() and 3 <= len(name) <= 15):
        raise Refused('A name is 3 to 15 letters, no spaces or numbers.')
    return name[0].upper() + name[1:].lower()


def job_id(kit, value):
    try:
        job = int(value)
    except (TypeError, ValueError):
        job = 0
    if not 0 <= job <= len(kit.sq.JOBS):
        raise Refused('No such job.')
    return job


def do_chars(kit, conn, accid):
    """Each character's hardcore mode; "pending" when it takes it at its
    next login."""
    hardcore = {c['charid']: c['mode'] for c in kit.hc.characters(conn)}
    pending = {str(e.get('name', '')).lower(): e.get('mode', 0)
               for e in kit.hc.settings(kit.dir)['pending']
               if isinstance(e, dict)}
    out = []
    for charid, name in kit.sq.list_characters(conn):
        if int(rows(conn, 'SELECT accid FROM chars WHERE charid = ?',
                    (charid,))[0][0]) != accid:
            continue
        mode = hardcore.get(charid, 0)
        out.append({'char': charid, 'name': name,
                    'mode': mode or pending.get(name.lower(), 0),
                    'pending': not mode and name.lower() in pending})
    return {'chars': out}


def do_squad(kit, conn, charid):
    sq = kit.sq
    mates = []
    for m in sq.get_squad(conn, charid):
        level, sub, sub_level = sq.effective_levels(m)
        role, mode = sq.get_behavior(conn, charid, m['id'])
        fixed = (sq.random_look(conn, charid, m['id']) is not None or
                 sq.look_locked(conn, charid, m['id']))
        mates.append({'mate': m['id'], 'slot': m['slot'], 'name': m['name'],
                      'race': m['race'], 'face': m['face'],
                      'mjob': m['mjob'], 'sjob': m['sjob'], 'level': level,
                      'sub': sub, 'sub_level': sub_level, 'role': role,
                      'mode': mode, 'look_fixed': fixed,
                      'fated': sq.random_jobs(conn, charid, m['id'])})
    return {'mates': mates, 'max_mates': sq.MAX_SLOTS,
            'new_level': sq.new_mate_max_level(conn, charid),
            'unlocked': sorted(sq.unlocked_jobs(conn, charid)),
            'roles': sq.ROLES, 'modes': sq.MODES,
            'online': bool(rows(conn, 'SELECT 1 FROM accounts_sessions '
                                'WHERE charid = ? LIMIT 1', (charid,)))}


def do_mate(kit, conn, charid, what, req):
    """The squad changes; each answers with the squad as it is after."""
    sq = kit.sq
    signed_out(conn, charid)
    try:
        if what == 'mate_new':
            top = sq.new_mate_max_level(conn, charid)
            level = int(req.get('level', top))
            if not 1 <= level <= top:
                raise Refused(f'A new mate starts at level 1 to {top}.')
            job = job_id(kit, req.get('job'))
            if not job:
                raise Refused('Pick a job.')
            sq.create_mate(conn, charid, mate_name(req), job, level)
            return do_squad(kit, conn, charid)
        mate = own_mate(conn, charid, req)
        if what == 'mate_delete':
            sq.delete_mate(conn, mate)
        elif what == 'mate_rename':
            rename(kit, conn, mate, mate_name(req))
        elif what == 'mate_jobs':
            sq.set_jobs(conn, charid, mate, job_id(kit, req.get('mjob')) or 1,
                        job_id(kit, req.get('sjob')))
        elif what == 'mate_look':
            set_look(kit, conn, charid, mate, req)
        elif what == 'mate_behavior':
            sq.set_behavior(conn, charid, mate, str(req.get('role')),
                            str(req.get('mode')))
    except ValueError as e:
        # the launcher's own refusals, already in words for the player
        raise Refused(str(e)) from e
    return do_squad(kit, conn, charid)


def rename(kit, conn, mate, name):
    """As the launcher renames: the mate's greetings follow it."""
    sq = kit.sq
    old = rows(conn, 'SELECT name FROM squad_mate WHERE id = ?', (mate,))
    sq.rename_mate(conn, mate, name)
    if not old or old[0][0] == name:
        return
    data = os.path.join(kit.dir, 'squad-data')
    user = os.path.join(data, 'squad_greetings_user.json')
    sq.rename_greetings(user, old[0][0], name)
    sq.write_greetings_lua(
        os.path.join(kit.server_dir, 'modules', 'custom', 'lua',
                     'squad_greetings_data.lua'),
        sq.greeting_data(
            os.path.join(data, 'squad_greetings_default.json'), user))


def set_look(kit, conn, charid, mate, req):
    """A look is set once, as on the launcher of a player's install."""
    sq = kit.sq
    if sq.random_look(conn, charid, mate) is not None:
        raise Refused('Fate picked this mate\'s look.')
    if sq.look_locked(conn, charid, mate):
        raise Refused('This mate\'s look is already set for good.')
    race, face = int(req.get('race', 0)), int(req.get('face', -1))
    if not (1 <= race <= 8 and 0 <= face <= 15):
        raise Refused('No such race or face.')
    sq.set_look(conn, mate, race, face)
    sq.lock_look(conn, charid, mate)


def do_hc_list(kit, conn, accid):
    mine = {c['char'] for c in do_chars(kit, conn, accid)['chars']}
    out = []
    for c in kit.hc.characters(conn):
        if c['charid'] in mine:
            out.append({'char': c['charid'], 'name': c['name'],
                        'mode': 'Era+' if c.get('plus')
                                else kit.hc.MODES[c['mode']],
                        'job': c['job'],
                        'level': c['level'], 'dead': bool(c['dead']),
                        'deaths': c['deaths'], 'perma': c['perma'],
                        'survived': kit.hc.survival_text(
                            (c['dead'] or int(time.time())) - c['start'])
                        if c['start'] else ''})
    return {'hardcore': out}


def do_hc_create(kit, conn, accid, login, req):
    """Randomized: the character is made now, everything rolled but the
    name. Iron, Steel, Silver and Era: the name is marked, and the
    character becomes that mode at its first login, before its first
    level. Era with plus is Era+."""
    hc = kit.hc
    try:
        mode = int(req.get('mode', 0))
    except (TypeError, ValueError):
        mode = 0
    if mode not in hc.MODES:
        raise Refused('No such mode.')
    name = str(req.get('name', '')).strip()
    if not hc.NAME_RE.match(name):
        raise Refused('A character name is 3 to 15 letters (A-Z), '
                      'no spaces.')
    name = name[0].upper() + name[1:].lower()
    ready = {n.lower(): c for c, n in hc.eligible(conn)}
    taken = rows(conn, 'SELECT charid, accid FROM chars WHERE charname '
                 'LIKE ? AND accid > 0', (name,))
    if taken and (name.lower() not in ready or int(taken[0][1]) != accid):
        raise Refused(f'{name} is taken, or has already gained a level.')
    perma = bool(req.get('perma')) and mode == 4
    plus = bool(req.get('plus')) and mode == hc.ERA
    if mode == 4 and not taken:
        try:
            charid, roll = hc.create_randomized(conn, login, name,
                                                kit.server_dir)
        except hc.CreateError as e:
            raise Refused(str(e)) from e
        hc.add_pending(kit.dir, kit.server_dir, name, 4, charid, perma)
        return {'made': True, 'char': charid, 'name': name,
                'race': hc.RACES[roll['race']], 'race_id': roll['race'],
                'face': roll['face'], 'size': roll['size'],
                'nation': hc.NATIONS[roll['nation']]}
    charid = ready.get(name.lower())
    hc.add_pending(kit.dir, kit.server_dir, name, mode, charid, perma,
                   plus=plus)
    return {'made': False, 'char': charid or 0, 'name': name}


def visit_row(kit, row):
    """One of the account's visits, with the guest sign-in once it has
    arrived."""
    host = row['host']
    can, why = kit.coop.can_take_back(host)
    out = {'char': row['charid'], 'name': row['name'],
           'world': str((host.get('world') or {}).get('name', '')),
           'arrived': bool(host.get('arrived')), 'take_back': can,
           'why': why}
    if host.get('arrived'):
        out.update(address=host.get('game_address') or host['address'],
                   login=host.get('login', ''),
                   password=kit.coop.guest_password(host['gkey']),
                   fingerprint=host.get('fingerprint') or '')
    return out


def away_rows(kit, conn, accid):
    """The kit's away rows for this account's characters."""
    mine = {int(r[0]) for r in rows(
        conn, 'SELECT charid FROM coop_away WHERE accid = ? AND state = ?',
        (accid, 'away'))}
    return [r for r in kit.coop.away(kit.cfg) if r['charid'] in mine]


def away_char(kit, conn, accid, req):
    try:
        charid = int(req.get('char', 0))
    except (TypeError, ValueError):
        charid = 0
    for row in away_rows(kit, conn, accid):
        if row['charid'] == charid:
            return row
    raise Refused('That character is not away on a visit.')


def do_visits(kit, conn, accid):
    return {'visits': [visit_row(kit, r) for r in away_rows(kit, conn,
                                                             accid)],
            'friends': [{'name': f['name']}
                        for f in kit.coop.friends(kit.dir)],
            'worlds': [{k: w[k] for k in ('name', 'state', 'up',
                                          'password')}
                       for w in kit.worlds]}


def invite_of(kit, req):
    """The invite the request names: a friend kept by the kit, a code
    or a short code."""
    coop = kit.coop
    if 'friend' in req:
        known = coop.friends(kit.dir)
        try:
            return known[int(req['friend'])]['code']
        except (TypeError, ValueError, IndexError) as e:
            raise Refused('That friend\'s world is not kept here.') from e
    if 'world' in req:
        try:
            return kit.worlds[int(req['world'])]['link']
        except (TypeError, ValueError, IndexError) as e:
            raise Refused('That world is no longer listed.') from e
    code = ''.join(str(req.get('code', '')).split())
    if coop.short_code(code):
        return coop.resolve_short(code)
    return code


def do_visit_start(kit, conn, charid, req):
    coop = kit.coop
    code = invite_of(kit, req)
    invite = coop.read_code(code)
    words = {}
    if req.get('alias'):
        words['alias'] = mate_name({'name': req['alias']})
    if req.get('world_password'):
        words['password'] = str(req['world_password'])
    name = rows(conn, 'SELECT charname FROM chars WHERE charid = ?',
                (charid,))[0][0]
    host = coop.start_visit(kit.cfg, kit.dir, invite, charid, **words)
    coop.remember_friend(kit.dir, code, host['world'].get('name', ''))
    mark_trips(kit.cfg, kit.dir, coop.away(kit.cfg))
    row = {'charid': charid, 'name': name, 'host': host}
    return {'visit': visit_row(kit, row)}


def do_visit(kit, conn, accid, what, req):
    row = away_char(kit, conn, accid, req)
    coop, charid = kit.coop, row['charid']
    if what == 'visit_home':
        done = coop.come_home(kit.cfg, kit.dir, charid,
                              force=bool(req.get('force')))
        out = {'name': done['name'], 'notes': done.get('notes', [])}
    elif what == 'visit_take_back':
        can, why = coop.can_take_back(row['host'])
        if not can:
            raise Refused(why)
        out = {'name': coop.take_back(kit.cfg, kit.dir, charid)['name']}
    else:
        out = {'name': coop.cancel_visit(kit.cfg, kit.dir, charid)['name']}
    back_home(kit, charid)
    return out


def sync_folder(cfg):
    """The launcher's character folder, when its sync is on."""
    if not cfg.get('char_sync'):
        return ''
    return cfg.get('char_sync_dir') or ''


def pc_id(kit_dir, make=True):
    """This kit's own name in the away markers: random, kept in the
    kit, and sent nowhere else."""
    path = os.path.join(kit_dir, PC_ID)
    try:
        with open(path, encoding='utf-8') as f:
            found = f.read().strip()
        if found:
            return found
    except OSError:
        pass
    if not make:
        return ''
    made = secrets.token_hex(8)
    with open(path, 'w', encoding='utf-8') as f:
        f.write(made)
    return made


def read_marker(path):
    try:
        with open(path, encoding='utf-8') as f:
            marker = json.load(f)
        return marker if isinstance(marker, dict) else None
    except (OSError, ValueError):
        return None


def mark_trips(cfg, kit_dir, away):
    """A marker in the character folder for each of this PC's
    characters on a trip (away: launcher_coop.away's rows), and none
    for those back home. The kit's own sync leaves away characters out,
    so without it another PC's copy looks like the one in play."""
    folder = sync_folder(cfg)
    if not folder or not os.path.isdir(folder):
        return
    me = pc_id(kit_dir)
    going = set()
    for row in away:
        name = row['name']
        going.add(name.lower())
        marker = {'name': name, 'pc': me, 'since': str(row.get('since', '')),
                  'world': str(((row.get('host') or {}).get('world') or {})
                               .get('name', ''))}
        path = os.path.join(folder, name + AWAY_EXT)
        if read_marker(path) == marker:
            continue
        with open(path + '.part', 'w', encoding='utf-8') as f:
            json.dump(marker, f)
        os.replace(path + '.part', path)
    for entry in os.listdir(folder):
        if not entry.endswith(AWAY_EXT):
            continue
        marker = read_marker(os.path.join(folder, entry))
        if marker and marker.get('pc') == me and \
                str(marker.get('name', '')).lower() not in going:
            os.remove(os.path.join(folder, entry))


def trips_elsewhere(cfg, kit_dir):
    """The other PCs' markers: [(name, world)]. Only reads the folder."""
    folder = sync_folder(cfg)
    if not folder or not os.path.isdir(folder):
        return []
    entries = [e for e in os.listdir(folder) if e.endswith(AWAY_EXT)]
    if not entries:
        return []
    me = pc_id(kit_dir, make=False)
    found = []
    for entry in sorted(entries):
        marker = read_marker(os.path.join(folder, entry))
        if marker and marker.get('pc') != me:
            found.append((str(marker.get('name', '')),
                          str(marker.get('world', '')) or 'another world'))
    return found


def carry_home(kit, charid):
    """A character just back from a trip goes to the character folder
    at once, as the launcher's own sync would write it when the world
    stops. A character whose last file from another PC was refused waits
    for that sync, which keeps the refused file safe first."""
    # pylint: disable=protected-access
    folder = sync_folder(kit.cfg)
    if not folder:
        return
    pp = kit.pp
    conn = pp.connect(kit.cfg)
    try:
        name = rows(conn, 'SELECT charname FROM chars WHERE charid = ?',
                    (charid,))[0][0]
        state = pp._sync_state(kit.dir)
        if state.get(name, {}).get('refused'):
            return
        data = pp.save_carry(conn, charid)
    finally:
        conn.close()
    passport = pp.unpack(data)
    content = pp._fingerprint(
        json.dumps([passport['tables'], passport.get('squad')],
                   sort_keys=True).encode('utf-8'))
    os.makedirs(folder, exist_ok=True)
    path = os.path.join(folder, name + pp.CARRY_EXT)
    with open(path + '.part', 'wb') as f:
        f.write(data)
    os.replace(path + '.part', path)
    state[name] = {'mark': pp._fingerprint(data),
                   'made': int(passport.get('made', 0)), 'content': content}
    pp._write_sync_state(kit.dir, state)
    print(f'{name}: saved to the character folder.', flush=True)


def back_home(kit, charid):
    """After a trip ends here: the character to the folder, the markers
    brought up to date. A failure is only reported: the launcher's own
    sync writes the character when the world stops."""
    try:
        carry_home(kit, charid)
        mark_trips(kit.cfg, kit.dir, kit.coop.away(kit.cfg))
    except Exception as e:  # pylint: disable=broad-except
        print(f'character folder: {type(e).__name__}: {e}', flush=True)


def keep_visits(kit):
    """The launcher's look at each visit, for as long as the service
    runs: fresh copies of the character, and its return when the host
    sent it home. A host that stopped taking visitors closes once the
    last of them fetched its character. The first look is at once, so a
    PC that was off gets a fresh copy of a trip played meanwhile."""
    while True:
        try:
            with kit.lock:
                for row in kit.coop.away(kit.cfg):
                    done = kit.coop.keep_visit(
                        kit.cfg, kit.dir, row,
                        log=lambda s: print(s, flush=True))
                    if done == 'home':
                        back_home(kit, row['charid'])
                host = kit.host
                if host and host.closing and not host.waiting():
                    host.stop()
                    kit.host = None
        except Exception as e:  # pylint: disable=broad-except
            print(f'keep_visit: {type(e).__name__}: {e}', flush=True)
        time.sleep(KEEP_SECONDS)


def world_cards(kit):
    """The open worlds, The Hub first, with what the launcher's cards
    show. The list is the website's, read again when ten minutes old, as
    the launcher does. The worlds are asked all at once, as each may take
    seconds to answer."""
    kit.coop.refresh_worlds(kit.dir)
    worlds = kit.coop.all_worlds(kit.dir)[:WORLDS_SENT]
    with concurrent.futures.ThreadPoolExecutor(len(worlds) or 1) as pool:
        cards = list(pool.map(lambda w: kit.coop.world_card(kit.dir, w),
                              worlds))
    return [{'name': c['name'], 'state': c['state'], 'up': c['up'],
             'password': c['password'], 'link': w['link']}
            for w, c in zip(worlds, cards)]


def keep_worlds(kit):
    """The open worlds' cards, kept fresh outside the kit's lock: a
    visits answer never waits on the internet."""
    while True:
        try:
            kit.worlds = world_cards(kit)
        except Exception as e:  # pylint: disable=broad-except
            print(f'keep_worlds: {type(e).__name__}: {e}', flush=True)
        time.sleep(WORLD_SECONDS)


def owner(kit, login, what):
    if login.lower() != str(kit.cfg.get('game_user', '')).lower():
        raise Refused(f'Only the launcher\'s own account can {what}.')


def do_gm(kit, conn, accid):
    levels = dict(rows(conn, 'SELECT charid, gmlevel FROM chars '
                       'WHERE accid = ?', (accid,)))
    return {'chars': [{'char': charid, 'name': name, 'gm': levels[charid]}
                      for charid, name in kit.sq.list_characters(conn)
                      if charid in levels]}


def do_gm_set(kit, conn, accid, req):
    charid = own_char(kit, conn, accid, req)
    level = req.get('level')
    if not isinstance(level, int) or not 0 <= level <= MAX_GM:
        raise Refused(f'A GM level is 0 to {MAX_GM}.')
    if online(conn, charid):
        raise Refused('Log this character out first.')
    cur = conn.cursor()
    try:
        cur.execute('UPDATE chars SET gmlevel = ? WHERE charid = ?',
                    (level, charid))
        if not level:
            # hidden, it could not use the command that shows it again
            cur.execute('UPDATE char_flags SET gmModeEnabled = 0, '
                        'gmHiddenEnabled = 0 WHERE charid = ?', (charid,))
    finally:
        cur.close()
    return do_gm(kit, conn, accid)


def short_for(kit, long_code):
    """The short code the Hub keeps for long_code, as the launcher shows
    it, or ''. Asks the Hub for one, or renews it, in the background, as
    the launcher's CO-OP page does."""
    coop, st = kit.coop, kit.host.settings
    age = time.time() - float(st.get('short_at') or 0)
    kept = st.get('short') and st.get('short_for') == long_code
    if kept and age < coop.SHORT_REFRESH:
        return coop.show_short(st['short'])
    if time.time() - kit.short_tried >= coop.SHORT_RETRY:
        kit.short_tried = time.time()
        threading.Thread(target=register_short, args=(kit, long_code),
                         daemon=True).start()
    return coop.show_short(st['short']) if kept and age < 7 * 86400 else ''


def register_short(kit, long_code):
    """Leaves long_code, sealed with a new short code (or the one kept),
    on the Hub. The Hub cannot open it."""
    coop = kit.coop
    with kit.lock:
        if not kit.host:
            return
        st = kit.host.settings
        same = st.get('short') and st.get('short_for') == long_code
        old = ((st['short'], st.get('short_drop') or '')
               if st.get('short') and not same else None)
        code = st['short'] if same else coop.make_short()
        token = (st['short_drop'] if same and st.get('short_drop')
                 else os.urandom(16).hex())
    try:
        if old:
            coop.drop_short(*old)
        ok = coop.register_short(code, long_code, token)
    except Exception:  # pylint: disable=broad-except
        ok = False  # no Hub: the long code is the only one
    with kit.lock:
        if not kit.host:
            return
        st = kit.host.settings
        if ok:
            st.update(short=code, short_for=long_code, short_drop=token,
                      short_at=int(time.time()))
        elif old or not same:
            st.update(short='', short_for='', short_drop='', short_at=0)
        try:
            coop.save_settings(kit.dir, st)
        except OSError:
            pass
    print('short code ' + ('ready' if ok else 'not made'), flush=True)


def drop_short(kit):
    """Takes the short code off the Hub, as the launcher does when it
    stops hosting."""
    coop, st = kit.coop, kit.host.settings
    if not st.get('short'):
        return
    code, token = st['short'], st.get('short_drop') or ''
    st.update(short='', short_for='', short_drop='', short_at=0)
    try:
        coop.save_settings(kit.dir, st)
    except OSError:
        pass
    if token:
        threading.Thread(target=coop.drop_short, args=(code, token),
                         daemon=True).start()


def host_status(kit, conn):
    host = kit.host
    out = {'hosting': bool(host and not host.closing),
           'closing': bool(host and host.closing), 'invite': '',
           'short': '', 'world': kit.pp.world_identity(conn)['name'],
           'visitors': []}
    if host:
        s = host.settings
        out['invite'] = kit.coop.make_invite(s['address'], s['port'],
                                             s['secret'], out['world'])
        if not host.closing:
            out['short'] = short_for(kit, out['invite'])
        out['visitors'] = [{'guest': g['guest_id'], 'name': g['local'],
                            'online': g['online'], 'state': g['state']}
                           for g in host.guests()]
    return out


def host_on(kit, conn):
    coop = kit.coop
    if kit.host and not kit.host.closing:
        return host_status(kit, conn)
    settings = coop.load_settings(kit.dir)
    if not settings.get('backup_done'):
        raise Refused('Host once from the CO-OP page of the launcher first: '
                      'it backs the world up and lets the server through '
                      'Windows Firewall.')
    if kit.address == '127.0.0.1':
        raise Refused('Friends cannot reach this world: start the server '
                      'with --lan.')
    if kit.host:
        kit.host.stop()
    settings.update(hosting=True, address=kit.address)
    host = coop.Host(kit.cfg, kit.dir, settings,
                     log=lambda s: print(s, flush=True))
    port = settings['port']
    try:
        host.start()
    except OSError as e:
        raise Refused(f'Port {port} is taken: is the launcher '
                      'hosting?') from e
    kit.host = host
    return host_status(kit, conn)


def host_off(kit, conn):
    """No more arrivals, and each visitor out of the game is saved for
    the trip home. The host answers until those trips are fetched."""
    out = host_status(kit, conn)
    if kit.host:
        drop_short(kit)
        out['still'] = kit.host.send_everyone_home()
        if not kit.host.waiting():
            kit.host.stop()
            kit.host = None
    return dict(host_status(kit, conn), still=out.get('still', []))


def host_kick(kit, conn, req):
    if not kit.host or not kit.host.kick(str(req.get('guest', ''))):
        raise Refused('That visitor is not in the game here.')
    return host_status(kit, conn)


VISIT = ('visit_home', 'visit_take_back', 'visit_cancel')
SQUAD = ('mate_new', 'mate_delete', 'mate_rename', 'mate_jobs', 'mate_look',
         'mate_behavior')


def answer(kit, req):
    what = req.get('do')
    if what == 'hello':
        return {'v': VERSION, 'min': MIN_APP,
                'name': 'XI Forever Offline',
                'features': ['squad', 'hardcore', 'visit', 'host',
                             'gm']}
    conn = kit.connect()
    try:
        accid, login = account(kit, conn, req)
        if what == 'chars':
            return do_chars(kit, conn, accid)
        if what == 'hc_list':
            return do_hc_list(kit, conn, accid)
        if what == 'hc_create':
            return do_hc_create(kit, conn, accid, login, req)
        if what == 'visits':
            return do_visits(kit, conn, accid)
        if what.startswith('host_'):
            owner(kit, login, 'host this world')
            if what == 'host_on':
                return host_on(kit, conn)
            if what == 'host_off':
                return host_off(kit, conn)
            if what == 'host_kick':
                return host_kick(kit, conn, req)
            return host_status(kit, conn)
        if what in ('gm', 'gm_set'):
            owner(kit, login, 'set GM levels')
            if what == 'gm_set':
                return do_gm_set(kit, conn, accid, req)
            return do_gm(kit, conn, accid)
        if what in VISIT:
            return do_visit(kit, conn, accid, what, req)
        charid = own_char(kit, conn, accid, req)
        if what == 'squad':
            return do_squad(kit, conn, charid)
        if what in SQUAD:
            return do_mate(kit, conn, charid, what, req)
        if what == 'visit_start':
            return do_visit_start(kit, conn, charid, req)
        raise Refused(f'Unknown request {what!r}.')
    finally:
        conn.close()


class Handler(socketserver.StreamRequestHandler):
    """One connection: requests and answers, a line each."""

    timeout = 30

    def handle(self):
        while True:
            line = self.rfile.readline(MAX_LINE)
            if not line:
                return
            try:
                req = json.loads(line)
                if not isinstance(req, dict):
                    raise Refused('Not a request.')
                with self.server.kit.lock:
                    out = dict(answer(self.server.kit, req), ok=True)
            except Refused as e:
                out = {'ok': False, 'error': str(e)}
            except self.server.kit.coop.CoopError as e:
                # the kit's own words; "code" says when the 3DS should
                # ask for a visiting name or the world's password
                out = {'ok': False, 'error': str(e),
                       'code': getattr(e, 'code', '')}
            except ValueError:
                out = {'ok': False, 'error': 'Not a request.'}
            except Exception as e:  # pylint: disable=broad-except
                # a database or kit failure: the 3DS shows it, we go on
                print(f'{type(e).__name__}: {e}', flush=True)
                out = {'ok': False, 'error': 'The server could not do it '
                       f'({type(e).__name__}).'}
            self.wfile.write(json.dumps(out).encode('utf-8') + b'\n')


class Server(socketserver.ThreadingTCPServer):
    daemon_threads = True
    allow_reuse_address = False


def main():
    ap = argparse.ArgumentParser(description=__doc__.split('\n', 1)[0])
    ap.add_argument('--kit', default=os.getcwd(),
                    help='the XI: Forever Offline folder')
    ap.add_argument('--address', default='127.0.0.1',
                    help='the address to answer on')
    ap.add_argument('--port', type=int, default=PORT)
    a = ap.parse_args()
    with Server((a.address, a.port), Handler) as server:
        server.kit = Kit(a.kit)
        server.kit.address = a.address
        threading.Thread(target=keep_visits, args=(server.kit,),
                         daemon=True).start()
        threading.Thread(target=keep_worlds, args=(server.kit,),
                         daemon=True).start()
        print(f'Forever Offline menus on {a.address}:{a.port}', flush=True)
        server.serve_forever()


if __name__ == '__main__':
    main()
