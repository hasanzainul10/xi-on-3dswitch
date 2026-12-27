"""A private server's own game files, for the 3DS builder.

  py -3.12 tools/serverfiles3ds.py list <server> [--game G] [--kit K]
  py -3.12 tools/serverfiles3ds.py get <server> [--pack ID ...]
      [--game G] [--kit K] [--out FOLDER] [--json]
  py -3.12 tools/serverfiles3ds.py get <server> --install DIR [--json]

This works as the launcher's serverfiles.rs does, for the servers whose
files need no token:

- cexi: CatsEyeXI's launcher manifest (launcher.catseyexi.com). Its DATs
  are needed to play there. Its interface and music are extra packs.
  Its HD textures and HD maps are left out: the 3DS's screen has no use
  for them.
- xifo: Phoenix's Era-DATs, which XI: Forever Offline puts into the game.
  The commit is the one the kit pins for the game's build
  (client-patches/era_packs.json), read from --kit when given. The FO
  launcher changes some of these files again (NPC numbers, key items,
  item stacks). Only the kit has those changes: with the kit, the builder
  uses its game folder instead (setup_3ds.py --kit).
- horizon: nothing to fetch. HorizonXI's install keeps its overlays in
  polplugins/DATs.

--install takes the files from an install the player has instead:
CatsEyeXI's or HorizonXI's (polplugins/DATs, without the HD folders), or
XI: Forever Offline's kit (its Era-DATs folder). Nothing is copied.

The packs go into <out>/<server>/<pack>, a folder of overlays: the game
prefers them in name order, as XIPivot and the launcher do. Each file is
checked against its hash and recorded in the pack's .xioa-files.json, the
launcher's own record, so a second run fetches only what changed. Files a
pack no longer has are removed. A pack that is not asked for any more is
removed too, when this tool made it.

get prints the folders to give setup_3ds.py as --dats, a line each, and
with --install the game folder it found beside them, if any.
"""
import argparse
import concurrent.futures
import gzip
import hashlib
import json
import os
import shutil
import struct
import sys
import threading
import time
import urllib.parse
import urllib.request
from datetime import datetime, timezone

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
OUT = os.path.join(ROOT, 'build', '3ds', 'overlays')
SERVERS = ('cexi', 'xifo', 'horizon')
WORKERS = 8
RECORD = '.xioa-files.json'
AGENT = 'xi-on-anything'

CEXI = 'https://launcher.catseyexi.com'
# (pack, name, needed to play, picked unless left out, build, prefix):
# the server's DATs are in the Ashita build.
CEXI_PARTS = (
    ('catseyexi', 'CatsEyeXI DATs', True, True, 'ashita',
     'polplugins/DATs/catseyexi/'),
    ('cexi-ui', 'CatsEyeXI interface', False, False, 'cexi-ui', ''),
    ('ffxi-lofi', 'Lo-fi music', False, False, 'lofi', ''),
)

# An install's overlays the 3DS has no use for: they are only bigger.
NOT_3DS = ('ffxi-hd', 'ffxi-maps')

ERA_REPO = 'phoenixffxi/Era-DATs'
# The kit's pins when no kit is given, newest first: (the first game
# build it is for, the commit).
ERA_PINS = (((2026, 10, 26), '6241024e4cd21e51885f1073d8110725f7644ca2'),
            ((0, 0, 0), '0c7677c0b81e1e08f198bada513dfa608121cea6'))
ERA_MANIFEST = os.path.join('client-patches', 'era_packs.json')

JSON_OUT = False


class Failure(Exception):
    pass


def emit(**event):
    print(json.dumps(event), flush=True)


def note(text):
    if JSON_OUT:
        emit(t='note', text=text)
    else:
        print(text, flush=True)


def get(url, timeout=60):
    req = urllib.request.Request(url, headers={'User-Agent': AGENT})
    try:
        with urllib.request.urlopen(req, timeout=timeout) as r:
            return r.read()
    except OSError as e:
        raise Failure(f'{url}: {e}') from None


def url_path(path):
    return urllib.parse.quote(path.replace('\\', '/'), safe='/')


def dat_file(rel):
    """Only what the game reads from an overlay: its ROM and sound
    folders and its tables, no notes."""
    top = rel.split('/', 1)[0].lower()
    return top.startswith(('rom', 'sound')) or top.endswith('.dat')


def safe(rel):
    parts = rel.split('/')
    return (rel and not rel.startswith('/') and ':' not in rel and
            '..' not in parts and '' not in parts)


class Pack:
    """One pack a player can pick, and what to fetch for it."""

    def __init__(self, pack_id, name, required, default_on):
        self.id, self.name = pack_id, name
        self.required, self.default_on = required, default_on
        # (url, path in the pack, size or None, check)
        self.files = []

    def size(self):
        sizes = [f[2] for f in self.files]
        return sum(sizes) if None not in sizes else None


# ---- CatsEyeXI ------------------------------------------------------------

def cexi_list(build):
    """One build's files: "path=hash" lines, gzipped."""
    text = gzip.decompress(
        get(f"{CEXI}/launcher/build_main_{build['name']}.gz")).decode(
            'utf-8', 'replace')
    out = []
    for line in text.splitlines():
        path, _, digest = line.partition('=')
        path = path.replace('\\', '/')
        if path and digest.strip():
            out.append((path, digest.strip().lower()))
    return out


def cexi_packs(_):
    builds = [b for b in json.loads(get(f'{CEXI}/launcher/launcher.json'))
              ['builds'] if b.get('tag') == 'main']
    lists = {}
    packs = []
    for pack_id, name, required, default_on, build, take in CEXI_PARTS:
        b = next((b for b in builds if b['name'] == build), None)
        if b is None:
            continue
        if build not in lists:
            lists[build] = cexi_list(b)
        folder = b['folder'].replace('\\', '/')
        p = Pack(pack_id, name, required, default_on)
        for path, digest in lists[build]:
            rel = path[len(take):] if path.startswith(take) else None
            if rel and safe(rel) and dat_file(rel):
                # a new hash is a new URL, past CatsEyeXI's cache
                url = (f'{CEXI}/{url_path(folder)}/{url_path(path)}?'
                       f'{urllib.parse.quote(digest)}')
                p.files.append((url, rel, None, ('sha1', digest)))
        if p.files:
            packs.append(p)
    if not any(p.required for p in packs):
        raise Failure("CatsEyeXI's file list has no server DATs in it.")
    return packs


# ---- XI: Forever Offline --------------------------------------------------

def game_build(game):
    """(year, month, day) FFXiMain.dll was built, from its PE time stamp,
    as the kit reads it; None when unknown."""
    try:
        with open(os.path.join(game, 'FFXiMain.dll'), 'rb') as f:
            head = f.read(4096)
        pe = struct.unpack_from('<I', head, 0x3C)[0]
        if head[pe:pe + 4] != b'PE\0\0':
            return None
        when = datetime.fromtimestamp(
            struct.unpack_from('<I', head, pe + 8)[0], timezone.utc)
        return (when.year, when.month, when.day)
    except (OSError, ValueError, OverflowError, struct.error):
        return None


def era_commit(game, kit):
    """The Era-DATs commit for the game, and the game version it names."""
    pins = ERA_PINS
    if kit:
        try:
            with open(os.path.join(kit, ERA_MANIFEST), encoding='utf-8') as f:
                m = json.load(f)
            pins = ((tuple(m['new']['from_build']), m['new']['commit']),
                    ((0, 0, 0), m['old']['commit']))
        except (OSError, ValueError, KeyError, TypeError) as e:
            raise Failure(f'No era list in the kit at {kit} ({e}).') from None
    build = game_build(game) if game else None
    for first, commit in pins:
        if build is None or build >= first:
            return commit, build
    return pins[-1][1], build


def blob_sha(data):
    """git's hash of a file, as GitHub's tree lists it."""
    return hashlib.sha1(b'blob %d\0' % len(data) + data).hexdigest()


def xifo_packs(a):
    commit, build = era_commit(a.game, a.kit)
    when = '%d-%02d-%02d' % build if build else 'unknown'
    note(f'Era-DATs at {commit[:10]} (game built {when})')
    cache = os.path.join(a.out, 'xifo', f'.era-tree-{commit}.json')
    try:
        with open(cache, encoding='utf-8') as f:
            tree = json.load(f)
    except (OSError, ValueError):
        tree = json.loads(get(f'https://api.github.com/repos/{ERA_REPO}/'
                              f'git/trees/{commit}?recursive=1'))
        if tree.get('truncated'):
            raise Failure("GitHub's list of the Era-DATs is cut short.")
        os.makedirs(os.path.dirname(cache), exist_ok=True)
        with open(cache, 'w', encoding='utf-8') as f:
            json.dump(tree, f)
    p = Pack('era-dats', "Phoenix's Era-DATs", True, True)
    for e in tree['tree']:
        rel = e['path']
        if e['type'] == 'blob' and safe(rel) and dat_file(rel):
            url = (f'https://raw.githubusercontent.com/{ERA_REPO}/{commit}/'
                   f'{url_path(rel)}')
            p.files.append((url, rel, e['size'], ('blob', e['sha'])))
    if not p.files:
        raise Failure('The Era-DATs list has no game files in it.')
    return [p]


# ---- an install the player has -------------------------------------------

def polplugins_dats(install):
    """The polplugins/DATs (or pivot) folder of a CatsEyeXI or HorizonXI
    install, found from any folder of it, as the launcher looks."""
    here = os.path.abspath(install)
    for _ in range(4):
        for root in (here, os.path.join(here, 'HorizonXI'),
                     os.path.join(here, 'Ashita')):
            for name in ('DATs', 'pivot'):
                d = os.path.join(root, 'polplugins', name)
                if os.path.isdir(d):
                    return d
        here = os.path.dirname(here)
    for top, dirs, _ in os.walk(install):
        dirs[:] = [d for d in dirs if not d.startswith('.')]
        if os.path.basename(top).lower() == 'polplugins':
            for d in dirs:
                if d.lower() in ('dats', 'pivot'):
                    return os.path.join(top, d)
    raise Failure(f'No polplugins/DATs folder in {install}.')


def install_dats(server, install):
    """The overlays of an install, for the 3DS."""
    if not install or not os.path.isdir(install):
        raise Failure('Give the install\'s folder with --install.')
    if server == 'xifo':
        for d in (install, os.path.join(install, 'Era-DATs')):
            if is_overlay(d):
                return [d]
        raise Failure(f'No Era-DATs in {install}.')
    found = [d for d in overlays(polplugins_dats(install))
             if os.path.basename(d).lower() not in NOT_3DS]
    if not found:
        raise Failure(f'No overlays in {install}.')
    return found


def is_game(folder):
    return (os.path.isfile(os.path.join(folder, 'FFXiMain.dll')) and
            os.path.isdir(os.path.join(folder, 'ROM')))


def install_game(server, install):
    """The game an install plays, or None: XI: Forever Offline's from its
    settings, the others' near their DATs."""
    if server == 'xifo':
        try:
            with open(os.path.join(install, 'config.json'),
                      encoding='utf-8') as f:
                game = json.load(f).get('ffxi_client_dir') or ''
        except (OSError, ValueError, AttributeError):
            return None
        return game if game and is_game(game) else None
    here = os.path.abspath(install)
    for _ in range(4):
        if os.path.dirname(here) == here:
            break
        for top, dirs, _ in os.walk(here):
            if is_game(top):
                return top
            if top[len(here):].count(os.sep) >= 3:
                dirs[:] = []
            dirs[:] = sorted(d for d in dirs if not d.startswith('.') and
                             d.lower() not in ('polplugins', 'rom'))
        here = os.path.dirname(here)
    return None


# ---- folders of overlays --------------------------------------------------

def is_overlay(folder):
    try:
        return any(e.is_dir() and (e.name.lower().startswith(('rom',
                                                              'sound')))
                   for e in os.scandir(folder))
    except OSError:
        return False


def overlays(folder):
    """The overlays in a folder: itself when it is one, else the ones in
    it, in name order as host64 takes them."""
    if is_overlay(folder):
        return [folder]
    try:
        found = sorted(e.name for e in os.scandir(folder)
                       if not e.name.startswith('.') and e.is_dir() and
                       is_overlay(e.path))
    except OSError:
        return []
    return [os.path.join(folder, n) for n in found]


# ---- fetching -------------------------------------------------------------

def matches(check, data):
    kind, digest = check
    if kind == 'sha1':
        return hashlib.sha1(data).hexdigest().startswith(digest)
    return blob_sha(data) == digest


def fetch_one(url, dest, size, check):
    """One file, checked, written beside its place and moved there."""
    last = ''
    for attempt in range(4):
        if attempt:
            time.sleep(0.5 * 2 ** attempt)
        try:
            data = get(url, timeout=120)
        except Failure as e:
            last = str(e)
            continue
        if not matches(check, data) or (size is not None and
                                        size != len(data)):
            last = f'{url}: the download did not match its checksum'
            continue
        os.makedirs(os.path.dirname(dest), exist_ok=True)
        with open(dest + '.part', 'wb') as f:
            f.write(data)
        os.replace(dest + '.part', dest)
        return len(data)
    raise Failure(last)


def key(check):
    return f'{check[0]}:{check[1]}'


def fetch(pack, folder):
    """Brings folder to the pack's files."""
    os.makedirs(folder, exist_ok=True)
    record_path = os.path.join(folder, RECORD)
    try:
        with open(record_path, encoding='utf-8') as f:
            old = json.load(f)
    except (OSError, ValueError):
        old = {}
    had_record = os.path.isfile(record_path)
    have, todo = {}, []
    for url, rel, size, check in pack.files:
        dest = os.path.join(folder, *rel.split('/'))
        there = os.path.isfile(dest) and (size is None or
                                          os.path.getsize(dest) == size)
        if there and old.get(rel) == key(check):
            have[rel] = key(check)
        else:
            todo.append((url, rel, size, check, dest))
    total = len(todo)
    done = [0, 0]
    lock = threading.Lock()
    failed = None

    def one(job):
        url, rel, size, check, dest = job
        n = fetch_one(url, dest, size, check)
        with lock:
            have[rel] = key(check)
            done[0] += 1
            done[1] += n
            show(pack, done[0], total, done[1])

    try:
        with concurrent.futures.ThreadPoolExecutor(WORKERS) as ex:
            for f in concurrent.futures.as_completed(
                    [ex.submit(one, j) for j in todo]):
                try:
                    f.result()
                except Failure as e:
                    failed = failed or e
                    ex.shutdown(cancel_futures=True)
    finally:
        # what came is kept even when the run stopped, so the next carries on
        with open(record_path, 'w', encoding='utf-8') as f:
            json.dump(have, f)
    if failed:
        raise failed
    if had_record:
        for rel in set(old) - set(have):
            if safe(rel):
                try:
                    os.remove(os.path.join(folder, *rel.split('/')))
                except OSError:
                    pass
    return total, done[1]


def show(pack, n, total, size):
    if JSON_OUT:
        emit(t='progress', done=n, total=total, detail=pack.name)
    elif n == total or n % 50 == 0:
        print(f'  {pack.name}: {n} of {total} files, {size / 2**20:.0f} MB',
              flush=True)


# ---- the whole ------------------------------------------------------------

def packs_of(a):
    return {'cexi': cexi_packs, 'xifo': xifo_packs}[a.server](a)


def do_list(a):
    if a.install or a.server == 'horizon':
        found = [{'id': os.path.basename(o), 'name': os.path.basename(o),
                  'required': True, 'default_on': True, 'installed': True,
                  'path': o} for o in install_dats(a.server, a.install)]
        if JSON_OUT:
            emit(t='packs', server=a.server, folder=a.install, packs=found)
        else:
            for p in found:
                print(f"{p['id']}: {p['path']}")
        return
    root = os.path.join(a.out, a.server)
    out = []
    for p in packs_of(a):
        size = p.size()
        out.append({'id': p.id, 'name': p.name, 'required': p.required,
                    'default_on': p.default_on, 'files': len(p.files),
                    'size': size, 'installed': os.path.isfile(
                        os.path.join(root, p.id, RECORD))})
    if JSON_OUT:
        emit(t='packs', server=a.server, folder=root, packs=out)
        return
    for p in out:
        what = ('needed' if p['required'] else
                'picked' if p['default_on'] else 'extra')
        mb = f", {p['size'] / 2**20:.0f} MB" if p['size'] else ''
        got = ', downloaded' if p['installed'] else ''
        print(f"{p['id']}: {p['name']} ({what}, {p['files']} files{mb}"
              f'{got})')


def do_get(a):
    if a.install or a.server == 'horizon':
        found = install_dats(a.server, a.install)
        for d in found:
            note(f'{d}: used where it is')
        done(found, install_game(a.server, a.install))
        return
    root = os.path.join(a.out, a.server)
    packs = packs_of(a)
    wanted = set(a.pack or [p.id for p in packs if p.default_on])
    unknown = wanted - {p.id for p in packs}
    if unknown:
        raise Failure('No such pack: ' + ', '.join(sorted(unknown)))
    picked = [p for p in packs if p.required or p.id in wanted]
    for p in picked:
        note(f'{p.name}: {len(p.files)} files')
        n, size = fetch(p, os.path.join(root, p.id))
        note(f'{p.name}: {n} fetched ({size / 2**20:.0f} MB), the rest '
             'already there')
    keep = {p.id for p in picked}
    for name in sorted(os.listdir(root)):
        folder = os.path.join(root, name)
        if name not in keep and os.path.isfile(os.path.join(folder, RECORD)):
            shutil.rmtree(folder, ignore_errors=True)
            note(f'{name}: removed')
    done([root])


def done(dats, game=None):
    if JSON_OUT:
        emit(t='done', dats=dats, game=game)
        return
    for d in dats:
        print(d)
    if game:
        print(f'its game: {game}')


def main():
    global JSON_OUT  # pylint: disable=global-statement
    ap = argparse.ArgumentParser(
        description=__doc__.split('\n', maxsplit=1)[0])
    ap.add_argument('what', choices=('list', 'get'))
    ap.add_argument('server', choices=SERVERS)
    ap.add_argument('--pack', action='append',
                    help='a pack to fetch (default: the ones picked unless '
                    'left out); the needed ones always come')
    ap.add_argument('--game', help='the FINAL FANTASY XI folder, for the '
                    'Era-DATs of its version')
    ap.add_argument('--kit', help="XI: Forever Offline's folder, for its "
                    'pins')
    ap.add_argument('--install', help='an install of the server\'s own '
                    "(CatsEyeXI's, HorizonXI's or XI: Forever Offline's "
                    'kit) to take its files from instead')
    ap.add_argument('--out', default=OUT)
    ap.add_argument('--json', action='store_true',
                    help='JSON events a line, for the builder window')
    a = ap.parse_args()
    JSON_OUT = a.json
    if a.install:
        a.install = os.path.normpath(a.install)
    try:
        (do_list if a.what == 'list' else do_get)(a)
    except Failure as e:
        if JSON_OUT:
            emit(t='error', text=str(e))
        else:
            print(e, file=sys.stderr)
        sys.exit(1)


if __name__ == '__main__':
    main()
