"""A private server's own game files, for the 3DS builder.

  py -3.12 tools/serverfiles3ds.py list <server>
  py -3.12 tools/serverfiles3ds.py get <server> [--pack ID ...]
      [--out FOLDER] [--json]
  py -3.12 tools/serverfiles3ds.py get <server> --install DIR [--json]

This works as the launcher's serverfiles.rs does, for the servers whose
files need no token:

- cexi: CatsEyeXI's launcher manifest (launcher.catseyexi.com). Its DATs
  are needed to play there. Its interface and music are extra packs.
  Its HD textures and HD maps are left out: the 3DS's screen has no use
  for them.
- horizon: nothing to fetch. HorizonXI's install keeps its overlays in
  polplugins/DATs.

XI: Forever Offline is not here. Its kit puts the Era-DATs into the game
folder and then changes many files again (its own items, menus, NPC
numbers, item stacks), at every Play. Only the kit's game has all of
that, so setup_3ds.py makes Forever Offline's set from it (--kit).

--install takes the files from an install the player has instead:
CatsEyeXI's or HorizonXI's (polplugins/DATs, without the HD folders).
Nothing is copied.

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
import sys
import threading
import time
import urllib.parse
import urllib.request

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
OUT = os.path.join(ROOT, 'build', '3ds', 'overlays')
SERVERS = ('cexi', 'horizon')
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


def install_dats(install):
    """The overlays of an install, for the 3DS."""
    if not install or not os.path.isdir(install):
        raise Failure('Give the install\'s folder with --install.')
    found = [d for d in overlays(polplugins_dats(install))
             if os.path.basename(d).lower() not in NOT_3DS]
    if not found:
        raise Failure(f'No overlays in {install}.')
    return found


def is_game(folder):
    return (os.path.isfile(os.path.join(folder, 'FFXiMain.dll')) and
            os.path.isdir(os.path.join(folder, 'ROM')))


def install_game(install):
    """The game near an install's DATs, or None."""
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
    return hashlib.sha1(data).hexdigest().startswith(check[1])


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

def packs_of(_):
    return cexi_packs(None)


def do_list(a):
    if a.install or a.server == 'horizon':
        found = [{'id': os.path.basename(o), 'name': os.path.basename(o),
                  'required': True, 'default_on': True, 'installed': True,
                  'path': o} for o in install_dats(a.install)]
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
        found = install_dats(a.install)
        for d in found:
            note(f'{d}: used where it is')
        done(found, install_game(a.install))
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
    ap.add_argument('--install', help='an install of the server\'s own '
                    "(CatsEyeXI's or HorizonXI's) to take "
                    'its files from instead')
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
