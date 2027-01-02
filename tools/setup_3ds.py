"""Build the 3DS client and its data, and put them on an SD card.

platforms/3ds/setup-3ds.bat runs it, or tools/setup_3ds_gui.py with
the window's answers.

  py -3.12 tools/setup_3ds.py [--game <FINAL FANTASY XI folder>]
                              [--sd <SD card's root>] [--server <name>]
                              [--version <client version>]
                              [--loader <x.y.z>] [--zones <which>]
                              [--no-cia] [--offline] [--offline-fo]
                              [--redo-data] [--guides]
                              [--macros] [--wayfinder] [--set <name>]
                              [--theme <song.mp3>] [--ffmpeg <ffmpeg.exe>]
                              [--kit <Forever Offline folder>] [--json]
                              [--provider lsb|cexi|xifo|horizon]
                              [--dats <folder>]...
                              [--jobs <N>]
                              [--check]

The steps:
  1. Checks this PC: Python's packages, devkitPro's 3DS packages, and
     for the zone packs a Windows compiler and SDL3.
  2. Finds the game and its version.
  3. Prepares the game's code (tools/prepare.py). The converters read
     the unpacked FFXiMain.dll, and the PC client is built from it.
  4. Builds xizone.3dsx and xizone.cia (tools/build_3ds.py).
  5. Converts the game's data with the tools/*3ds.py converters. A
     converter runs again only when the game or the converter changed.
     They run side by side: one a core with 2 GB of memory each, up to
     16, or --jobs at once.
     --guides adds the quest and mission guides, from a download of
     github.com/jintawk/ffxi-chronicle (its text is BG-wiki's).
     --wayfinder adds the Wayfinder's routes and Find's places
     (tools/wayfinder3ds.py), from LandSandBoat's zone and script files,
     and its walking paths (tools/walkgrid3ds.py), from LandSandBoat's
     navmeshes: each archive is downloaded once and only those files
     kept (about 12 MB and 360 MB).
     --theme makes a song into the music the 3DS plays on the sign-in
     pages of an XI: Forever Offline server (tools/theme3ds.py), such
     as the kit's assets/press/default.mp3 with --set xifo. It needs
     ffmpeg, on PATH or given with --ffmpeg.
  6. Makes the zone packs: builds the PC client, then
     tools/zonedump3ds.py. --zones is "missing" (default), "all",
     "towns", "mog" (the Mog House rooms), "none", or numbers and ranges
     ("230-246,118"). The first four take the Mog House rooms too.
     --dump-windows runs that many copies of the game at once (the
     default fits this PC's memory), --dump-hidden shows none of them.
  7. Copies what changed to the card.

--sd may be any folder: tools/card3ds.py then copies it to the card or
sends it over Wi-Fi.

--kit fills in what an XI: Forever Offline kit already knows: its game
folder, its server's client version, this PC's LAN address, and its
title song (left out when this PC has no ffmpeg). When a main set
exists, the kit's game's data goes in set xifo. The card's
profiles.txt gets a profile for the kit's server.

--provider names who runs the server, as the launcher's presets do:
lsb (a private server), cexi (CatsEyeXI), xifo (XI: Forever
Offline, through --kit, the saved kit or its usual folder) or horizon
(HorizonXI). It fills in the server, the versions and, when a main set
exists, a set of the server's own. With no --dats it uses the folders
saved for that server, or fetches the server's own files with
tools/serverfiles3ds.py (CatsEyeXI's). HorizonXI's are in its install:
give them with --dats. Forever Offline's set is made from the kit's
game alone, which the kit has changed in place, and is made again when
the kit changes that game.

--json prints one JSON object a line instead of text, for a launcher:
  {"t": "step", "n": 2, "of": 7, "name": ...}
  {"t": "note", "text": ...}       a line of text, also a tool's own
  {"t": "progress", "done": 3, "total": 23, "detail": ...}
  {"t": "check", "missing": [...], "cores": 16, "ram_gb": 32,
   "jobs": 15, "dump_windows": 4}   what --check found, and the
                                   workers --jobs leaves to this PC
  {"t": "done", "card": ..., "server": ..., "version": ...,
   "loader": ..., "set": ..., "game": ...}
  {"t": "error", "text": ...}      the run stopped
  {"t": "stopped"}                 Ctrl+C

Each step skips what is already done, so run it again after a game
update or a pull. Everything goes under build/3ds, and the log to
build/3ds/setup.log.

What this makes comes from your own game files. Keep it on your own PC
and console. Never share it.
"""

import argparse
import concurrent.futures
import filecmp
import fnmatch
import hashlib
import json
import os
import re
import shutil
import sqlite3
import string
import struct
import subprocess
import sys
import tarfile
import urllib.request
import zipfile
from pathlib import Path
from types import SimpleNamespace

HERE = Path(__file__).resolve().parent
ROOT = HERE.parent
sys.path.insert(0, str(HERE))
import setup_switch as ss  # noqa: E402  pylint: disable=wrong-import-position
import switch_toolchain  # noqa: E402  pylint: disable=wrong-import-position
import serverfiles3ds  # noqa: E402  pylint: disable=wrong-import-position
import xifiles  # noqa: E402  pylint: disable=wrong-import-position
import xifo_kit  # noqa: E402  pylint: disable=wrong-import-position

# The msys2 folders devkitPro may be in, as build_switch.py looks for them.
msys_roots = switch_toolchain._msys_roots  # pylint: disable=protected-access

OUT = ROOT / 'build' / '3ds'
# The main set's data. A named set (--set) has its own, in
# OUT/sets/<name>/xinet, and main() points DATA and MADE there.
MAIN = DATA = OUT / 'xinet'
TOOLS = OUT / 'tools'
LOG = OUT / 'setup.log'
SAVED = OUT / 'setup.json'
MADE = DATA / 'made.json'
# Python modules, by the name pip installs them under. Pillow is for the
# quest guides' crests and the macro library's icons, qrcode for the
# sign-in code tools/xifo_kit.py draws.
PACKAGES = {'capstone': 'capstone', 'pefile': 'pefile', 'PIL': 'pillow',
            'qrcode': 'qrcode'}
CHRONICLE_URL = ('https://codeload.github.com/jintawk/ffxi-chronicle/zip/'
                 'refs/heads/master')
DKP_PACKAGES = ['3ds-dev']
STEPS = ['Checking this PC', 'Finding the game', "Preparing the game's code",
         'Building the app', "Converting the game's data", 'Zone packs',
         'Combat effects', 'Putting it on the SD card']
SDL3_VERSION = '3.4.16'
SDL3_URL = ('https://github.com/libsdl-org/SDL/releases/download/'
            f'release-{SDL3_VERSION}/SDL3-devel-{SDL3_VERSION}-VC.zip')
LLVM_MINGW_API = ('https://api.github.com/repos/mstorsjo/llvm-mingw/'
                  'releases/latest')
# the last LandSandBoat commit with sql/npc_list.sql, which
# tools/eventactions3ds.py reads
LSB_COMMIT = '1ab73d14874e89c0573639bae2693ca9929ed0ea'
COMPRESS_URL = ('https://raw.githubusercontent.com/LandSandBoat/server/'
                f'{LSB_COMMIT}/res/compress.dat')
# zone dumping: at most this many copies of the game, each taking about
# DUMP_WINDOW_GB of memory, with DUMP_PC_GB kept for the rest of the PC
DUMP_WINDOWS_MOST = 4
DUMP_WINDOW_GB = 1
DUMP_PC_GB = 6
LSB_URL = ('https://codeload.github.com/LandSandBoat/server/tar.gz/'
           f'{LSB_COMMIT}')
NAVMESH_URL = ('https://codeload.github.com/LandSandBoat/xiNavmeshes/tar.gz/'
               'refs/heads/master')
# LandSandBoat's files that tools/wayfinder3ds.py and
# tools/eventactions3ds.py read, in its archive
LSB_WAYFINDER = [
    'sql/zone_settings.sql',
    'sql/npc_list.sql',
    'data/zones/*/zone.yaml',
    'data/zones/*/npcs.yaml',
    'scripts/globals/homepoint.lua',
    'scripts/globals/waypoint.lua',
    'scripts/globals/teleports.lua',
    'scripts/globals/rental_chocobo.lua',
    'scripts/globals/teleports/survival_guide_map.lua',
    'scripts/zones/*/npcs/*.lua',
]
# --theme's music number: platforms/3ds/zone_main.c's XIFO_THEME
THEME_NUMBER = 900
# The zone the viewer shows before sign-in: the first of these with a pack.
START_ZONES = [235, 234, 230, 238, 241, 118]

# Each converter, and a file or glob that says it has run.
CONVERTERS = [
    ('ui3ds', 'ui.pak', 'menu art and the font'),
    ('items3ds', 'equip.bin', 'items and gear lists'),
    ('skills3ds', 'spells.bin', 'spells, abilities and key items'),
    ('spells3ds', 'spells/*.sfx', 'spell sounds'),
    ('status3ds', 'status_icons.bin', 'status icons'),
    ('messages3ds', 'sysmes.bin', 'messages'),
    ('quests3ds', 'titles.bin', 'quest logs and titles'),
    ('maps3ds', 'maps/maps.bin', 'maps'),
    ('lines3ds', 'zones/lines.bin', 'zone lines'),
    ('collision3ds', 'zones/*.col', 'collision'),
    ('events3ds', 'zones/*.evt', 'events and dialogue'),
    ('cutscenes3ds', 'zones/cut*.bin', 'cutscenes'),
    ('effects3ds', 'dust.bin', 'zone effects'),
    ('sky3ds', 'zones/*.sky', 'skies'),
    ('weather3ds', 'zones/*.wx', 'rain'),
    ('skydome3ds', 'zones/*.dome', 'stars, moon and clouds'),
    ('glows3ds', 'zones/*.glow', 'lamps and fires'),
    ('sounds3ds', 'monster_sounds.bin', 'monster sounds'),
    ('audio3ds', 'music/*', 'music and sound effects'),
    ('gear3ds', 'gear.pak', 'gear and races (about 2 GB, a few minutes)'),
    ('model3ds', 'model.pak',
     'monsters, NPCs and trusts (about 1.2 GB, about 30 minutes)'),
    ('mounts3ds', 'mounts.pak', 'mounts'),
    ('furniture3ds', 'furniture.pak', 'furniture (about 54 MB, a minute)'),
    ('ships3ds', 'ships.pak', 'airships and ferries (16 MB)'),
    ('eventmotions3ds', 'race/*.xv', "characters' actions in events "
     '(about 330 MB, about a minute)'),
    ('eventactions3ds', 'evactions.pak', "NPCs' actions in events "
     '(about 390 MB, about 6 minutes)'),
]


# the first word of an offline card's listing (card_listing)
CARD_LIST_MAGIC = 'xi3ds-card'


class Failure(Exception):
    pass


# ---- output ---------------------------------------------------------------

# --json: events for a launcher instead of text
JSON_OUT = False


def emit(**event):
    print(json.dumps(event), flush=True)


def step(n):
    if JSON_OUT:
        emit(t='step', n=n + 1, of=len(STEPS), name=STEPS[n])
        return
    print(f'\n[{n + 1}/{len(STEPS)}] {STEPS[n]}', flush=True)


def note(text):
    if JSON_OUT:
        emit(t='note', text=text)
        return
    print('  ' + text, flush=True)


def say(text):
    """A line as it is, or a note with --json."""
    if JSON_OUT:
        emit(t='note', text=text.strip())
        return
    print(text, flush=True)


def progress(done, total, detail=''):
    if JSON_OUT:
        emit(t='progress', done=done, total=total, detail=detail)
        return
    width = 30
    fill = int(done / max(total, 1) * width)
    pct = done * 100 // max(total, 1)
    print(f"  [{'#' * fill}{'.' * (width - fill)}] {pct:3d}%  {detail}",
          flush=True)


def log(text):
    OUT.mkdir(parents=True, exist_ok=True)
    with open(LOG, 'a', encoding='utf-8') as f:
        f.write(text if text.endswith('\n') else text + '\n')


def run(cmd, env=None, show=False):
    """Runs cmd with its output in the log. show: its lines printed too.

    Raises Failure with its last lines.
    """
    cmd = [str(c) for c in cmd]
    log('> ' + ' '.join(cmd))
    p = subprocess.Popen(cmd, cwd=ROOT, stdout=subprocess.PIPE,
                         stderr=subprocess.STDOUT, text=True,
                         errors='replace', env=env)
    tail = []
    for line in p.stdout:
        log(line)
        tail = (tail + [line.rstrip()])[-15:]
        if show and line.strip():
            say(line.rstrip())
    if p.wait():
        raise Failure('%s failed. The last lines were:\n%s\n'
                      '(everything is in %s)'
                      % (' '.join(Path(c).name for c in cmd[1:3]),
                         '\n'.join('    ' + t for t in tail), LOG))


def ram_gb():
    """This PC's memory in GB, or 0 when it can't be told."""
    if sys.platform != 'win32':
        return 0
    import ctypes  # pylint: disable=import-outside-toplevel

    class Status(ctypes.Structure):  # pylint: disable=too-few-public-methods
        _fields_ = [('length', ctypes.c_ulong), ('load', ctypes.c_ulong),
                    ('total', ctypes.c_ulonglong),
                    ('free', ctypes.c_ulonglong)] + [
                        (f'x{k}', ctypes.c_ulonglong) for k in range(5)]
    st = Status()
    st.length = ctypes.sizeof(Status)
    if not ctypes.windll.kernel32.GlobalMemoryStatusEx(ctypes.byref(st)):
        return 0
    return st.total // (1 << 30)


def dump_windows_default():
    """Copies of the game to dump with at once: what memory allows, up to
    DUMP_WINDOWS_MOST, a copy each DUMP_WINDOW_GB past the PC's own."""
    return max(1, min(DUMP_WINDOWS_MOST,
                      (ram_gb() - DUMP_PC_GB) // DUMP_WINDOW_GB))


def load_saved():
    try:
        return json.loads(SAVED.read_text(encoding='utf-8'))
    except (OSError, ValueError):
        return {}


def dats_mark(dats):
    """A short mark of the overlay folders' files, which changes when any
    of them does, so the data is made again."""
    h = hashlib.sha1()
    for folder in dats:
        h.update(folder.encode('utf-8') + b'\0')
        for root, dirs, files in os.walk(folder):
            dirs.sort()
            for name in sorted(files):
                path = os.path.join(root, name)
                st = os.stat(path)
                h.update(f'{os.path.relpath(path, folder)}|{st.st_size}|'
                         f'{st.st_mtime_ns}\0'.encode('utf-8'))
    return h.hexdigest()[:12]


def save(answers):
    OUT.mkdir(parents=True, exist_ok=True)
    SAVED.write_text(json.dumps(answers, indent=2) + '\n', encoding='utf-8')


def download(url, dest):
    """url saved at dest, through a .part file."""
    note(f'downloading {url}')
    dest.parent.mkdir(parents=True, exist_ok=True)
    part = dest.with_name(dest.name + '.part')
    req = urllib.request.Request(url, headers={'User-Agent': 'xi-on-anything'})
    with urllib.request.urlopen(req, timeout=60) as r, open(part, 'wb') as f:
        shutil.copyfileobj(r, f)
    part.replace(dest)


# ---- offline play ---------------------------------------------------------

# The server inside the 3DS is another program (GPL-3), fetched built: its
# libraries, linked into the CIA, and its folder for the card. Their
# source is https://github.com/hasanzainul10/xi3ds-lsb.
OFFLINE_URL = ('https://github.com/hasanzainul10/xi-on-3dswitch/'
               'releases/download/3ds-v0.9.1/')
OFFLINE_SHA256 = {
    'xiserver-libs.zip': (
        '71031e140b586c638136ff2afe75b099'
        '6ebe0215982aa4428a88d566a3884ed2'),
    'xiserver-card.zip': (
        'fbdf6333d9483fb9e2ba2a4361f449a3'
        'b17dcef948cf93c841d7ca97703ee40b'),
    'xiserver-fo-libs.zip': (
        '1a1f89c864b69b2c22597b153410125c'
        'ee4409f3796365915092e97b9e36c19f'),
    'xiserver-fo-card.zip': (
        '9b5b96ef5f55be8bcbc36c55ac5cc44c'
        '5aa384c8544ea16a6a6d42e7f2fa7448'),
}


class Server:  # pylint: disable=too-few-public-methods
    """One offline server: its release files, where build_3ds.py links its
    libraries from, its folder on the card and its CIA."""

    def __init__(self, name, folder, cia_arg, cia):
        self.libs = f'{name}-libs.zip'
        self.card = f'{name}-card.zip'
        self.lib_dir = OUT / ('xilocal' + name[len('xiserver'):])
        self.folder = folder
        self.cia_arg = cia_arg
        self.cia = cia


# The LandSandBoat server, and XI: Forever Offline's (squad and hardcore),
# a title of its own that plays the xifo data set.
LSB = Server('xiserver', 'xiserver', 'offline', 'xizone.cia')
FO = Server('xiserver-fo', 'xiserver-fo', 'offline-fo',
            'xizone_offline_fo.cia')


def sha256(path):
    h = hashlib.sha256()
    with open(path, 'rb') as f:
        while block := f.read(1 << 20):
            h.update(block)
    return h.hexdigest()


def offline_file(name):
    """The release's file name, downloaded once and checked."""
    dest = OUT / 'offline' / name
    want = OFFLINE_SHA256[name]
    if not dest.exists() or sha256(dest) != want:
        download(OFFLINE_URL + name, dest)
        if sha256(dest) != want:
            raise Failure(f'{name} did not download whole. Run this again.')
    return dest


def offline_libs(server):
    """The server's libraries, where build_3ds.py links them from."""
    libs = offline_file(server.libs)
    shutil.rmtree(server.lib_dir, ignore_errors=True)
    with zipfile.ZipFile(libs) as z:
        z.extractall(server.lib_dir)


def card_listing(zpath, folder):
    """A card zip's listing, as the 3DS reads it (platforms/3ds/net/card.c).

    The first line is "xi3ds-card 1 <folder> <files>". Each file has a
    line "<sha256> <size> <offset> <packed> <method> <path>", where offset
    is where its packed bytes start in the zip. Returns the text, as
    bytes, and the files' unpacked size.
    """
    lines, total = [], 0
    with open(zpath, 'rb') as raw, zipfile.ZipFile(zpath) as z:
        for e in z.infolist():
            if e.is_dir():
                continue
            if not e.filename.startswith(folder + '/'):
                raise Failure(f'{zpath.name}: {e.filename} is outside '
                              f'{folder}/.')
            if e.compress_type not in (zipfile.ZIP_STORED,
                                       zipfile.ZIP_DEFLATED):
                raise Failure(f'{zpath.name}: {e.filename} is packed in a '
                              'way the 3DS cannot unpack.')
            if ' ' in e.filename or '\n' in e.filename:
                raise Failure(f'{zpath.name}: {e.filename} has a space.')
            raw.seek(e.header_offset)
            head = raw.read(30)
            if head[:4] != b'PK\3\4':
                raise Failure(f'{zpath.name}: no local header for '
                              f'{e.filename}.')
            name_len, extra_len = struct.unpack('<HH', head[26:30])
            start = e.header_offset + 30 + name_len + extra_len
            h = hashlib.sha256()
            with z.open(e) as f:
                while block := f.read(1 << 20):
                    h.update(block)
            lines.append(f'{h.hexdigest()} {e.file_size} {start} '
                         f'{e.compress_size} {e.compress_type} '
                         f'{e.filename}\n')
            total += e.file_size
    head = f'{CARD_LIST_MAGIC} 1 {folder} {len(lines)}\n'
    return (head + ''.join(lines)).encode('utf-8'), total


def save_format(text):
    """The number in a card's save.version. A card without one is 1."""
    return text.strip() if text else '1'


def put_offline_card(root, server):
    """The server's folder on the card.

    The save on it is kept while its format is the new card's. A save of
    another format does not load in the new server, so it is moved aside
    and the card's empty save takes its place.
    """
    card = offline_file(server.card)
    into = root / '3ds'
    folder = into / server.folder
    mark = folder / 'card.sha256'
    want = OFFLINE_SHA256[server.card]
    listing = folder / 'card.list'
    if mark.exists() and mark.read_text(encoding='ascii').strip() == want:
        note(f'the offline server is already on the card ({server.folder})')
        if not listing.exists():
            listing.write_bytes(card_listing(card, server.folder)[0])
        return
    note('copying the offline server to the card (it takes a while)')
    saved_name = f'{server.folder}/xi.sqlite'
    save_file = into / saved_name
    version = folder / 'save.version'
    with zipfile.ZipFile(card) as z:
        try:
            new = z.read(f'{server.folder}/save.version').decode('ascii')
        except KeyError:
            new = None
        old = version.read_text(encoding='ascii') if version.exists() \
            else None
        keep = save_file.exists() and save_format(old) == save_format(new)
        if save_file.exists() and not keep:
            n = 1
            while (aside := save_file.with_name(f'xi.sqlite.old{n}')).exists():
                n += 1
            save_file.replace(aside)
            # SQLite would replay an old journal into the new empty save,
            # so each one goes with its save, under the name it opens by.
            for tail in ('-wal', '-shm'):
                journal = save_file.with_name(save_file.name + tail)
                if journal.exists():
                    journal.replace(aside.with_name(aside.name + tail))
            note('the offline save is of an older server: moved to '
                 f'{server.folder}/{aside.name}, and a new one starts')
        for entry in z.infolist():
            if not (keep and entry.filename == saved_name):
                z.extract(entry, into)
    # The app's own card update (platforms/3ds/net/card.c) compares the
    # card's files by this listing, and its leftovers no longer apply.
    listing.write_bytes(card_listing(card, server.folder)[0])
    for name in ('card.update', 'card.todo', 'card.list.new'):
        (folder / name).unlink(missing_ok=True)
    mark.write_text(want + '\n', encoding='ascii')
    if keep:
        note(f'kept the offline save on the card ({saved_name})')


def bake_textmap(root, server):
    """Maps the offline server's text numbers onto this card's dialogue.

    The server's IDs.lua numbers lines of one game version. The 3DS can
    map a zone at its first visit, but that takes seconds and more memory
    than it has left once a zone is loaded. textmap_bake.exe comes with
    the server's libraries.
    """
    tool = server.lib_dir / 'textmap_bake.exe'
    folder = root / '3ds' / server.folder
    if not tool.exists() or not (folder / 'xi.sqlite').exists():
        note('offline text numbers: left for the 3DS to map')
        return
    zones = OUT / 'offline' / 'zones.txt'
    zones.parent.mkdir(parents=True, exist_ok=True)
    with sqlite3.connect(folder / 'xi.sqlite') as db:
        rows = db.execute('SELECT name, zoneid FROM zone_settings').fetchall()
    zones.write_text(''.join(f'{n} {z}\n' for n, z in rows),
                     encoding='ascii')
    run([tool, folder / 'scripts', zones, DATA / 'zones',
         folder / 'textmap.bin'])
    note(f'offline text numbers mapped to this game version ({server.folder})')


# ---- 1. this PC -----------------------------------------------------------

def devkitpro():
    """devkitPro's root with devkitARM in it, or None."""
    roots = []
    if os.environ.get('DEVKITPRO', '').startswith('/'):
        roots += [r / os.environ['DEVKITPRO'].lstrip('/')
                  for r in msys_roots()]
    elif os.environ.get('DEVKITPRO'):
        roots.append(Path(os.environ['DEVKITPRO']))
    roots += [Path('C:/devkitPro')] + [
        r / 'opt/devkitpro' for r in msys_roots()]
    for r in roots:
        if (r / 'devkitARM/bin/arm-none-eabi-gcc.exe').exists():
            return r.resolve()
    return None


def absent_packages(dkp):
    if not dkp:
        return DKP_PACKAGES
    need = [dkp / 'libctru/lib/libctru.a', dkp / 'libctru/lib/libcitro3d.a',
            dkp / 'libctru/lib/libcitro2d.a', dkp / 'tools/bin/picasso.exe',
            dkp / 'tools/bin/3dsxtool.exe', dkp / 'tools/bin/smdhtool.exe']
    return [] if all(p.exists() for p in need) else DKP_PACKAGES


def pacman(dkp):
    """The command that runs devkitPro's pacman, or None."""
    return ss.find_pacman(SimpleNamespace(
        DKP=dkp, _msys_roots=msys_roots))


def missing_python():
    """pip's names for the packages Python cannot import."""
    return [pip for mod, pip in PACKAGES.items() if subprocess.run(
        [sys.executable, '-c', 'import ' + mod], capture_output=True,
        check=False).returncode]


def visual_studio():
    """Visual Studio's folder when it has the C++ tools, or None."""
    pf = os.environ.get('ProgramFiles(x86)', r'C:\Program Files (x86)')
    vswhere = Path(pf) / 'Microsoft Visual Studio/Installer/vswhere.exe'
    if not vswhere.exists():
        return None
    r = subprocess.run([str(vswhere), '-latest', '-products', '*',
                        '-requires',
                        'Microsoft.VisualStudio.Component.VC.Tools.x86.x64',
                        '-property', 'installationPath'],
                       capture_output=True, text=True, check=False)
    return r.stdout.strip() or None


def llvm_mingw():
    """llvm-mingw's folder: LLVM_MINGW, or one unpacked in build/3ds/tools."""
    if os.environ.get('LLVM_MINGW'):
        return Path(os.environ['LLVM_MINGW'])
    found = sorted(TOOLS.glob('llvm-mingw-*-ucrt-x86_64'))
    return found[-1] if found else None


def sdl3():
    """The SDL3 VC development package's folder, or None."""
    for d in [os.environ.get('SDL3_DIR'),
              rf'C:\Dev\SDL3\SDL3-{SDL3_VERSION}',
              rf'D:\Dev\SDL3\SDL3-{SDL3_VERSION}',
              str(TOOLS / f'SDL3-{SDL3_VERSION}')]:
        if d and (Path(d) / 'include/SDL3/SDL.h').exists():
            return Path(d)
    return None


def check_pc(zones):
    """[problems], each a line saying what is missing."""
    problems = []
    if sys.version_info < (3, 12):
        problems.append('Python 3.12 or newer (this is '
                        f'{sys.version_info[0]}.{sys.version_info[1]})')
    py = missing_python()
    if py:
        problems.append("Python's " + ', '.join(py) +
                        f': {Path(sys.executable).name} -m pip install ' +
                        ' '.join(py))
    dkp = devkitpro()
    if absent_packages(dkp):
        problems.append("devkitPro's 3DS packages (3ds-dev)" if dkp else
                        'devkitPro (the free 3DS compiler)')
    elif zones != 'none' and sys.platform != 'win32':
        problems.append('the zone packs need Windows: use --zones none')
    return problems


def install_missing():
    """Installs what check_pc() found missing, as far as it can."""
    py = missing_python()
    if py:
        run([sys.executable, '-m', 'pip', 'install',
             '--disable-pip-version-check', '-q'] + py, show=True)
    dkp = devkitpro()
    if not absent_packages(dkp):
        return
    cmd = pacman(dkp)
    if not cmd and sys.platform == 'win32':
        exe = ss.get_installer()
        note('In the installer: keep the default folder (C:\\devkitPro) and '
             'tick "3DS Development".')
        subprocess.run([str(exe)], check=False)
        dkp = devkitpro()
        cmd = pacman(dkp)
    if cmd and absent_packages(dkp):
        if cmd[-1] == '-lc':
            full = cmd + ['pacman -S --needed --noconfirm ' +
                          ' '.join(DKP_PACKAGES)]
        else:
            full = cmd + ['-S', '--needed', '--noconfirm'] + DKP_PACKAGES
        run(full, show=True)


def pc_compiler():
    """How to build the PC client: ('vs', None) or ('mingw', folder).

    Downloads llvm-mingw when there is no Visual Studio, and SDL3 when
    it is missing.
    """
    if not sdl3():
        zip_path = TOOLS / f'SDL3-devel-{SDL3_VERSION}-VC.zip'
        if not zip_path.exists():
            download(SDL3_URL, zip_path)
        with zipfile.ZipFile(zip_path) as z:
            z.extractall(TOOLS)
    if visual_studio():
        return 'vs', None
    if not llvm_mingw():
        req = urllib.request.Request(
            LLVM_MINGW_API, headers={'User-Agent': 'xi-on-anything'})
        with urllib.request.urlopen(req, timeout=30) as r:
            release = json.load(r)
        asset = next(a for a in release['assets']
                     if a['name'].endswith('-ucrt-x86_64.zip'))
        zip_path = TOOLS / asset['name']
        if not zip_path.exists():
            download(asset['browser_download_url'], zip_path)
        note('unpacking llvm-mingw')
        with zipfile.ZipFile(zip_path) as z:
            z.extractall(TOOLS)
    return 'mingw', llvm_mingw()


# ---- 2. the game, 7. the card ---------------------------------------------

def card_candidates():
    """Mounted drives that look like a 3DS's SD card."""
    if sys.platform != 'win32':
        roots = [d for b in ('/Volumes', '/media', '/run/media', '/mnt')
                 if Path(b).is_dir() for d in Path(b).iterdir()]
    else:
        roots = [Path(f'{d}:/') for d in string.ascii_uppercase
                 if d not in 'AC' and os.path.exists(f'{d}:/')]
    found = []
    for r in roots:
        try:
            if ((r / 'Nintendo 3DS').is_dir() or (r / 'luma').is_dir() or
                    (r / '3ds').is_dir()):
                found.append(str(r))
        except OSError:
            continue
    return found


def copy_tree(pairs):
    """Copies each (source, destination) whose destination is missing,
    of another size, or older. A destination on the source's drive, as a
    folder for tools/card3ds.py, gets a hard link instead of a copy, so
    the card's 20 GB are not kept twice."""
    todo = []
    for src, dst in pairs:
        if (not dst.exists() or dst.stat().st_size != src.stat().st_size or
                dst.stat().st_mtime + 2 < src.stat().st_mtime):
            todo.append((src, dst))
    total = sum(s.stat().st_size for s, _ in todo)
    done = 0
    for n, (src, dst) in enumerate(todo, 1):
        dst.parent.mkdir(parents=True, exist_ok=True)
        if dst.exists():
            # a hard link to the source's old copy: write a new file
            dst.unlink()
        try:
            os.link(src, dst)
        except OSError:
            shutil.copy2(src, dst)
        done += src.stat().st_size
        if n % 25 == 0 or n == len(todo):
            progress(n, len(todo), f'{done >> 20} of {total >> 20} MB '
                     'copied')
    return len(todo)


def net_txt(server, version, loader):
    return f'server={server}\nversion={version}\nloader={loader}\n'


def differing(cache_path):
    """The set's files that the main set lacks or has otherwise, as paths
    below DATA. A file's answer is kept in cache_path while neither copy
    changes, so a run reads only what changed."""
    try:
        cache = json.loads(cache_path.read_text(encoding='utf-8'))
    except (OSError, ValueError):
        cache = {}
    kept, out = {}, []
    files = [p for p in sorted(DATA.rglob('*')) if p.is_file() and p != MADE]
    for n, src in enumerate(files, 1):
        rel = src.relative_to(DATA).as_posix()
        base = MAIN / rel
        st = src.stat()
        key = [st.st_size, int(st.st_mtime)]
        if base.exists():
            mst = base.stat()
            key += [mst.st_size, int(mst.st_mtime)]
        old = cache.get(rel)
        if old and old[:-1] == key:
            differs = old[-1]
        else:
            differs = (not base.exists() or base.stat().st_size != st.st_size
                       or not filecmp.cmp(src, base, shallow=False))
        kept[rel] = key + [differs]
        if differs:
            out.append(rel)
        if n % 2000 == 0:
            progress(n, len(files), 'comparing with the main set')
    cache_path.write_text(json.dumps(kept), encoding='utf-8')
    return out


def set_on_card(root, name):
    """The set's files that differ from the main set, in
    3ds/xinet/sets/<name>, with files.txt listing them. Files an earlier
    files.txt listed that the set no longer has are removed."""
    if not any(MAIN.glob('*.pak')):
        raise Failure('Build the main set first (without --set): a set '
                      'keeps only the files that differ from it.')
    rels = differing(DATA.parent / 'same.json')
    folder = root / '3ds/xinet/sets' / name
    listed = folder / 'files.txt'
    try:
        before = set(listed.read_text(encoding='utf-8').split())
    except OSError:
        before = set()
    for rel in before - set(rels):
        (folder / rel).unlink(missing_ok=True)
    folder.mkdir(parents=True, exist_ok=True)
    listed.write_text(''.join(r + '\n' for r in rels), encoding='utf-8')
    total = sum((DATA / r).stat().st_size for r in rels)
    note(f'set {name}: {len(rels)} files differ from the main set '
         f'({total >> 20} MB)')
    return [(DATA / r, folder / r) for r in rels]


def profile_line(root, a, label=None):
    """A profile for a.server that plays with set a.set, in the card's
    profiles.txt: the line for that server is updated, or one is added,
    named label. With no profiles.txt yet, net.txt's server comes first,
    as the 3DS would make it."""
    path = root / '3ds/xinet/profiles.txt'
    try:
        lines = path.read_text(encoding='utf-8').splitlines()
    except OSError:
        lines = []
        net = root / '3ds/xinet/net.txt'
        if net.exists():
            kv = dict(line.split('=', 1) for line in
                      net.read_text(encoding='ascii').splitlines()
                      if '=' in line)
            if kv.get('server'):
                lines.append('|'.join((kv['server'], kv['server'], '0',
                                       kv.get('version', ''),
                                       kv.get('loader', ''), '')))
    for n, line in enumerate(lines):
        f = line.split('|')
        if len(f) >= 3 and f[1] == a.server:
            lines[n] = '|'.join(f[:3] + [a.version, a.loader, a.set] +
                                f[6:])
            break
    else:
        label = label or f'{a.server} ({a.set})'
        lines.append('|'.join((label[:31], a.server, '0', a.version,
                               a.loader, a.set)))
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text(''.join(line + '\n' for line in lines), encoding='utf-8')
    note(f'profiles.txt: {a.server} plays with set {a.set}')


def empty_xifo_set(root):
    """The FO title plays the xifo set. When the kit's game is the main
    set's, the set differs in no file, but the card must still have it."""
    listed = root / '3ds/xinet/sets/xifo/files.txt'
    if not listed.exists():
        listed.parent.mkdir(parents=True, exist_ok=True)
        listed.write_text('', encoding='utf-8')
        note('set xifo: the same files as the main set')


def put_on_card(card, a):
    root = Path(card)
    pairs = []
    if a.set:
        pairs += set_on_card(root, a.set)
        if a.effects:
            pairs += [(src, root / '3ds/xinet/spells' / src.name)
                      for src in sorted((MAIN / 'spells').glob('*'))
                      if src.suffix == '.rfx' or src.name == 'sounds.bin']
    else:
        for src in sorted(DATA.rglob('*')):
            if src.is_file() and src.name != MADE.name:
                pairs.append((src, root / '3ds/xinet' /
                              src.relative_to(DATA)))
    pairs.append((OUT / 'xizone.3dsx', root / '3ds/xizone.3dsx'))
    pairs.append((compress_dat(), root / '3ds/xinet/compress.dat'))
    if (OUT / 'xizone.cia').exists() and not a.no_cia:
        pairs.append((OUT / 'xizone.cia', root / 'cias/xizone.cia'))
    if FO in a.servers:
        pairs.append((OUT / FO.cia, root / 'cias' / FO.cia))
    for z in START_ZONES + sorted(int(p.stem[1:]) for p in
                                  (MAIN / 'zones').glob('z*.xz3')):
        pack = MAIN / 'zones' / f'z{z}.xz3'
        if pack.exists():
            pairs.append((pack, root / '3ds/xizone/zone.xz3'))
            break
    else:
        note('no zone pack yet: the viewer needs at least one to start')
    n = copy_tree(pairs)
    note(f'{n} files copied' if n else 'the card was up to date')
    for server in a.servers:
        put_offline_card(root, server)
        bake_textmap(root, server)
    if FO in a.servers:
        empty_xifo_set(root)
    if a.kit and a.server:
        profile_line(root, a, xifo_kit.SERVER_NAME)
    elif a.set and a.server:
        profile_line(root, a)
    elif a.server:
        (root / '3ds/xinet').mkdir(parents=True, exist_ok=True)
        (root / '3ds/xinet/net.txt').write_text(
            net_txt(a.server, a.version, a.loader), encoding='ascii')
        note(f'net.txt: signs in to {a.server}')


# ---- 4. the app, 5. the data, 6. the zones -------------------------------

def dkp_env():
    env = dict(os.environ, PYTHONUNBUFFERED='1')
    dkp = devkitpro()
    if dkp:
        env['DEVKITPRO'] = dkp.as_posix()
    return env


def build_app(a):
    run([sys.executable, HERE / 'build_3ds.py', 'zone'], dkp_env())
    note('built build/3ds/xizone.3dsx')
    if a.no_cia:
        return
    if a.servers:
        for server in a.servers:
            offline_libs(server)
            run([sys.executable, HERE / 'build_3ds.py', 'cia',
                 server.cia_arg], dkp_env())
            note(f'built build/3ds/{server.cia}, with offline play')
        return
    try:
        run([sys.executable, HERE / 'build_3ds.py', 'cia'], dkp_env())
        note('built build/3ds/xizone.cia')
    except Failure as e:
        log(str(e))
        note('could not make the .cia (details in the log); the .3dsx works')


def converter_stamp(name, label):
    src = HERE / f'{name}.py'
    return {'game': label, 'tool': int(src.stat().st_mtime)}


def wayfinder_label(label, a):
    """way.bin is made again when the guides come or go: its steps."""
    return label + (' with guides' if a.guides else '')


def converted(name, marker, label, made):
    return (made.get(name) == converter_stamp(name, label) and
            any(DATA.glob(marker)))


def data_format():
    """XI_DATA_FORMAT from the app's source: the data's layout."""
    text = (ROOT / 'platforms/3ds/data_format.h').read_text(encoding='ascii')
    return int(re.search(r'#define XI_DATA_FORMAT (\d+)', text)[1])


def stamp_format():
    """data.version, which the app checks its data's layout against.
    Written only when it changes, so the card copy stays as it was."""
    path = DATA / 'data.version'
    text = f'{data_format()}\n'
    if not path.exists() or path.read_text(encoding='ascii') != text:
        path.write_text(text, encoding='ascii')


def convert_data(game, label, a):
    try:
        made = json.loads(MADE.read_text(encoding='utf-8'))
    except (OSError, ValueError):
        made = {}
    jobs = list(CONVERTERS)
    if a.guides:
        jobs.append(('chronicle3ds', 'chronicle.bin',
                     'quest and mission guides (from ffxi-chronicle)'))
    if a.macros:
        jobs.append(('macros3ds', 'macrolib.txt',
                     'the macro library (from slashmacros.com)'))
    # last: it reads the zones, spells, key items, maps and guides
    if a.wayfinder:
        jobs.append(('walkgrid3ds', 'walk/*.wg',
                     "walking paths (LandSandBoat's navmeshes, a 360 MB "
                     'download once)'))
        jobs.append(('wayfinder3ds', 'places.bin',
                     "the Wayfinder's routes and Find's places (from "
                     'LandSandBoat)'))

    def label_of(name):
        return wayfinder_label(label, a) if name == 'wayfinder3ds' else label
    todo = [j for j in jobs if a.redo_data or
            not converted(j[0], j[1], label_of(j[0]), made)]
    if not todo:
        note('all made already')
        return
    # The Wayfinder's two read what the others make, so they run last and
    # in order. The others read only the game.
    last = [j for j in todo if j[0] in ('walkgrid3ds', 'wayfinder3ds')]
    groups = [([j for j in todo if j not in last], a.jobs or convert_jobs()),
              (last, 1)]
    done = 0
    progress(done, len(todo), f'up to {groups[0][1]} at once')
    for group, width in groups:
        cmds = [(j, converter_cmd(j[0], game, a)) for j in group]
        failed = None
        with concurrent.futures.ThreadPoolExecutor(width) as ex:
            running = {ex.submit(run, cmd): j for j, cmd in cmds}
            for f in concurrent.futures.as_completed(running):
                name, _, what = running[f]
                try:
                    f.result()
                except Failure as e:
                    failed = failed or e
                    for other in running:
                        other.cancel()
                    continue
                made[name] = converter_stamp(name, label_of(name))
                MADE.write_text(json.dumps(made, indent=1), encoding='utf-8')
                done += 1
                progress(done, len(todo), what)
        if failed:
            raise failed


def make_theme(a):
    """--theme's song in the set's music, made again when the song is
    newer."""
    if not a.theme:
        return
    if (getattr(a, 'theme_optional', False) and not a.ffmpeg and
            not shutil.which('ffmpeg')):
        note("no ffmpeg on this PC, so the kit's song is left out (the 3DS "
             'plays without it; --ffmpeg adds it)')
        return
    song = Path(a.theme)
    out = DATA / 'music' / f'{THEME_NUMBER}.bgw'
    if not song.is_file():
        raise Failure(f'No song at {song}.')
    if out.exists() and out.stat().st_mtime >= song.stat().st_mtime:
        note('the theme is made already')
        return
    out.parent.mkdir(parents=True, exist_ok=True)
    cmd = [sys.executable, HERE / 'theme3ds.py', song, '--out', out,
           '--number', THEME_NUMBER]
    if a.ffmpeg:
        cmd += ['--ffmpeg', a.ffmpeg]
    run(cmd)
    note(f'the theme: {song.name}')


def convert_jobs():
    """Converters run at once: one a core, and 2 GB of memory each."""
    cores = os.cpu_count() or 4
    return max(1, min(cores, ram_gb() // 2 or cores, 16))


def converter_cmd(name, game, a):
    out = DATA / 'zones' if name == 'lines3ds' else DATA
    out.mkdir(parents=True, exist_ok=True)
    if name == 'wayfinder3ds':
        args = [lsb_files(a.redo_data), '--data', DATA]
    elif name == 'eventactions3ds':
        lsb = lsb_files(a.redo_data)
        # a download from before it read npc_list.sql lacks it
        if not (lsb / 'sql' / 'npc_list.sql').exists():
            lsb = lsb_files(True)
        args = [game, '--sql', lsb / 'sql', '--out', out]
    elif name == 'walkgrid3ds':
        args = [navmeshes(a.redo_data), lsb_files(a.redo_data), '--out',
                DATA]
    else:
        source = {'macros3ds': [],
                  'chronicle3ds': [chronicle(a.redo_data)]}.get(name, [game])
        args = source + ['--out', out]
    return [sys.executable, HERE / f'{name}.py'] + args


def chronicle(fresh):
    """A copy of ffxi-chronicle, downloaded once (again when fresh)."""
    zip_path = OUT / 'chronicle.zip'
    folder = OUT / 'chronicle'
    if fresh or not zip_path.exists():
        download(CHRONICLE_URL, zip_path)
        shutil.rmtree(folder, ignore_errors=True)
    if not folder.exists():
        with zipfile.ZipFile(zip_path) as z:
            z.extractall(folder)
    return next(folder.iterdir())


def lsb_files(fresh):
    """LandSandBoat's files the converters read (LSB_WAYFINDER)."""
    return kept_files(LSB_URL, OUT / 'lsb' / 'server', LSB_WAYFINDER, fresh)


def navmeshes(fresh):
    """LandSandBoat's navmeshes, a .nav file a zone."""
    return kept_files(NAVMESH_URL, OUT / 'lsb' / 'navmeshes', ['*.nav'],
                      fresh)


def kept_files(url, folder, patterns, fresh):
    """The files of a GitHub archive (url) that match patterns, kept
    in folder: the archive is streamed once, and the rest not kept."""
    done = folder / '.complete'
    if fresh:
        shutil.rmtree(folder, ignore_errors=True)
    if done.exists():
        return folder
    shutil.rmtree(folder, ignore_errors=True)
    note(f'downloading {url} (only the files needed are kept)')
    req = urllib.request.Request(url,
                                 headers={'User-Agent': 'xi-on-anything'})
    kept = 0
    with urllib.request.urlopen(req, timeout=60) as r, \
            tarfile.open(fileobj=r, mode='r|gz') as tar:
        for member in tar:
            # the archive's first folder is the branch's, as server-base
            name = member.name.split('/', 1)[-1]
            parts = Path(name).parts
            if (not member.isfile() or '..' in parts or
                    not any(fnmatch.fnmatch(name, p) for p in patterns)):
                continue
            dest = folder.joinpath(*parts)
            dest.parent.mkdir(parents=True, exist_ok=True)
            with tar.extractfile(member) as src, open(dest, 'wb') as out:
                shutil.copyfileobj(src, out)
            kept += 1
            if kept % 2000 == 0:
                note(f'{kept} files kept')
    note(f'{kept} files kept')
    done.write_text('', encoding='utf-8')
    return folder


def build_pc_client():
    """Builds host64 with the zone dumper. Returns the .exe's path."""
    kind, folder = pc_compiler()
    env = dict(os.environ, SDL3_DIR=str(sdl3()), PYTHONUNBUFFERED='1')
    if kind == 'vs':
        note('building with Visual Studio')
        run([sys.executable, HERE / 'build.py', 'host64'], env)
        return ROOT / 'build' / 'host64.exe'
    note(f'building with llvm-mingw ({folder})')
    env['LLVM_MINGW'] = str(folder)
    dkp = devkitpro()
    if dkp and not shutil.which('make') and not shutil.which('mingw32-make'):
        # LuaJIT is built with make: devkitPro's msys2 has one
        msys = dkp.parent.parent if dkp.parent.name == 'opt' else dkp / 'msys2'
        env['PATH'] = env['PATH'] + os.pathsep + str(msys / 'usr/bin')
    out = OUT / 'pc'
    run([sys.executable, HERE / 'build_mingw.py', 'host64', '--out', out],
        env)
    return out / 'host64.exe'


def compress_dat():
    path = OUT / 'lsb' / 'compress.dat'
    if not path.exists():
        download(COMPRESS_URL, path)
    return path


def zone_packs(game, a):
    if a.set:
        note("a set plays in the main set's zone packs")
        return
    if a.zones == 'none':
        note('left out (--zones none)')
        return
    note('The PC client is built first. The first build takes a long time '
         '(an hour or more on some PCs).')
    client = build_pc_client()
    if a.dump_hidden:
        note(f'{a.dump_windows} copies of the game move through the zones '
             'by themselves, with no window.')
    else:
        note(f'{a.dump_windows} game windows open and move through the '
             'zones by themselves. Leave them be until this step ends.')
    run([sys.executable, '-u', HERE / 'zonedump3ds.py', '--game', game] +
        [x for d in a.overlays for x in ('--dats', d)] +
        ['--client', client, '--huffman', compress_dat().parent,
         '--zones', a.zones, '--out', DATA / 'zones',
         '--windows', str(a.dump_windows)] +
        (['--hidden'] if a.dump_hidden else []), show=True)


def combat_effects(game, a):
    """Records the effects the PC client draws, those with no recording
    yet. They go in the main set: every set plays with them."""
    if not a.effects:
        note('left out (--effects records them)')
        return
    client = build_pc_client()
    note(f'{a.dump_windows} copies of the game play each effect by '
         'themselves. The first time takes about two hours. It '
         'can be stopped and carries on next time.')
    run([sys.executable, '-u', HERE / 'fxrecord.py', '--game', game] +
        [x for d in a.overlays for x in ('--dats', d)] +
        ['--client', client, '--huffman', compress_dat().parent,
         '--out', OUT / 'effects', '--spells', MAIN / 'spells', '--slim',
         '--windows', str(a.dump_windows)] +
        (['--hidden'] if a.dump_hidden else []), show=True)


# ---- the whole ------------------------------------------------------------

# Who runs the server (--provider), as the launcher's presets: what it
# fills in, the data set kept beside a main set, and serverfiles3ds.py's
# name for its own files. Forever Offline's come from its kit.
PROVIDERS = {
    'lsb': {'server': '', 'version': '30251227_0', 'loader': '2.0.0',
            'set': '', 'files': None},
    'cexi': {'server': 'server.catseyexi.com', 'version': '30251227_0',
             'loader': '2.0.0', 'set': 'cexi', 'files': 'cexi'},
    'xifo': {'server': None, 'version': xifo_kit.FALLBACK_VERSION,
             'loader': xifo_kit.LOADER, 'set': 'xifo', 'files': None},
    'horizon': {'server': 'play.horizonxi.com', 'version': '30251227_0',
                'loader': '2.0.0', 'set': 'horizon', 'files': 'horizon'},
}


def from_provider(a, saved):
    """Fills in what a left out from a.provider's defaults."""
    if a.provider == 'xifo':
        kit = a.kit or saved.get('kit') or xifo_kit.DEFAULT_KIT
        if not os.path.isfile(os.path.join(kit, 'config.json')):
            raise Failure('XI: Forever Offline needs its kit: give its '
                          'folder with --kit.')
        a.kit = kit
        return
    p = PROVIDERS[a.provider]
    if a.server is None:
        a.server = p['server']
    a.version = a.version or p['version']
    a.loader = a.loader or p['loader']
    if a.set is None and any(MAIN.glob('*.pak')):
        a.set = p['set']


def same_folder(one, two):
    return bool(one and two) and (os.path.normcase(os.path.normpath(one)) ==
                                  os.path.normcase(os.path.normpath(two)))


def provider_dats(a, saved):
    """The server's own files when --dats gave none: the ones saved for
    the same server, else fetched by serverfiles3ds.py."""
    if saved.get('provider') == a.provider and saved.get('dats'):
        return saved['dats']
    files = PROVIDERS[a.provider]['files']
    if files is None:
        return []
    if files == 'horizon':
        raise Failure("HorizonXI's own files are in its install: give its "
                      'polplugins/DATs folder with --dats.')
    note(f"fetching {files}'s own files")
    cmd = [sys.executable, '-u', HERE / 'serverfiles3ds.py', 'get', files]
    run(cmd, show=True)
    return [os.path.join(serverfiles3ds.OUT, files)]


def from_kit(a):
    """Fills in what a left out from the kit at a.kit."""
    try:
        cfg, _, _ = xifo_kit.load_kit(a.kit)
    except (OSError, ValueError) as e:
        raise Failure(f'No XI: Forever Offline kit at {a.kit} ({e}).') \
            from None
    game = cfg.get('ffxi_client_dir')
    if not game or not ss.is_game(game):
        raise Failure(f"The kit's game folder ({game or 'none'}) has no "
                      'FINAL FANTASY XI in it: fix ffxi_client_dir in its '
                      'launcher.')
    if a.game and not same_folder(a.game, game):
        raise Failure("XI: Forever Offline's data comes from the kit's own "
                      f'game ({game}), which the kit changes: leave out '
                      '--game.')
    if any(a.dats or []):
        raise Failure("XI: Forever Offline's data comes from the kit's own "
                      'game alone: leave out --dats.')
    a.game = game
    a.dats = []
    a.version = a.version or xifo_kit.client_version(cfg)
    a.loader = a.loader or xifo_kit.LOADER
    if not a.theme:
        a.theme = xifo_kit.theme_song(a.kit)
        a.theme_optional = True
    if a.server is None:
        try:
            a.server = xifo_kit.lan_address()
        except OSError:
            a.server = '127.0.0.1'
    # the kit's changes stay out of the main set the other servers use
    if not a.set and any(MAIN.glob('*.pak')):
        a.set = 'xifo'


def main():
    ap = argparse.ArgumentParser(description=__doc__.split('\n', 1)[0])
    ap.add_argument('--game', help='the FINAL FANTASY XI folder')
    ap.add_argument('--dats', action='append', metavar='FOLDER',
                    help="a server's own files, laid out like the game "
                    "folder, or a folder of them (serverfiles3ds.py's), as "
                    "host64's --dats: the first wins (--dats \"\" for "
                    'none)')
    ap.add_argument('--sd', help="the SD card's root folder")
    ap.add_argument('--server', help='the server the 3DS signs in to')
    ap.add_argument('--version', help='the client version the server wants '
                    '(default 30251227_0)')
    ap.add_argument('--loader', help='the loader version the server wants '
                    '(default 2.0.0)')
    ap.add_argument('--zones', help='missing (default), all, towns, mog, '
                    'none, or numbers and ranges')
    ap.add_argument('--dump-windows', type=int,
                    help='copies of the game dumping zones at once (default '
                    "from this PC's memory)")
    ap.add_argument('--dump-hidden', action='store_true',
                    help='show no game window while dumping')
    ap.add_argument('--jobs', type=int, metavar='N',
                    help="converters run at once (default from this PC's "
                    'cores and memory); the zone dump runs no more copies '
                    'of the game than this')
    ap.add_argument('--no-cia', action='store_true', help='only the .3dsx')
    ap.add_argument('--offline', action='store_true',
                    help='offline play on a New 3DS, with no server: adds a '
                    'server to the .cia and the card (GPL-3, about 270 MB '
                    'to download)')
    ap.add_argument('--offline-fo', action='store_true',
                    help="XI: Forever Offline's server, as --offline, in "
                    'a title of its own (GPL-3, about 330 MB to download)')
    ap.add_argument('--redo-data', action='store_true',
                    help='run every converter again')
    ap.add_argument('--guides', action='store_true',
                    help='quest and mission guides from ffxi-chronicle')
    ap.add_argument('--macros', action='store_true',
                    help='fetch the macro library from slashmacros.com')
    ap.add_argument('--wayfinder', action='store_true',
                    help="the Wayfinder's routes and Find's places, from "
                    "LandSandBoat's files")
    ap.add_argument('--effects', action='store_true',
                    help='the effects of spells, weapon skills, abilities '
                    'and hits, recorded from the game: about two hours '
                    'the first time')
    ap.add_argument('--set', metavar='NAME',
                    help="another game build's data, kept beside the main "
                    'set and named in the profile for --server')
    ap.add_argument('--theme', metavar='SONG',
                    help='a song for the sign-in pages of XI: Forever '
                    "Offline's servers, as the kit's "
                    'assets/press/default.mp3')
    ap.add_argument('--ffmpeg', help='ffmpeg, for --theme, when it is '
                    'not on PATH')
    ap.add_argument('--install', action='store_true',
                    help='install what this PC is missing, then go on')
    ap.add_argument('--check', action='store_true',
                    help='check this PC and stop')
    ap.add_argument('--kit', metavar='FOLDER',
                    help='an XI: Forever Offline kit, for its game, '
                    'server, version and song')
    ap.add_argument('--provider', choices=list(PROVIDERS),
                    help="who runs the server: fills in its address, "
                    'versions and set, and fetches its own files when '
                    '--dats gives none; kept for next time')
    ap.add_argument('--json', action='store_true',
                    help='JSON events a line, for a launcher')
    a = ap.parse_args()
    global DATA, MADE, JSON_OUT  # pylint: disable=global-statement
    JSON_OUT = a.json
    saved = load_saved()
    if a.provider:
        from_provider(a, saved)
    if a.kit:
        from_kit(a)
    a.set = a.set or ''
    if a.set:
        if not re.fullmatch(r'[a-z0-9_-]{1,15}', a.set):
            raise Failure('A set\'s name is up to 15 small letters, '
                          'digits, "-" or "_".')
        DATA = OUT / 'sets' / a.set / 'xinet'
        MADE = DATA / 'made.json'
    a.zones = (a.zones or saved.get('zones') or 'missing').strip()
    a.version = a.version or saved.get('version') or '30251227_0'
    a.loader = a.loader or saved.get('loader') or '2.0.0'
    a.dump_windows = max(1, a.dump_windows or saved.get('dump_windows') or
                         dump_windows_default())
    if a.jobs:
        a.jobs = max(1, min(a.jobs, 64))
        a.dump_windows = min(a.dump_windows, a.jobs)
    log('=== setup_3ds.py ' + ' '.join(sys.argv[1:]))
    a.servers = [s for s, on in ((LSB, a.offline), (FO, a.offline_fo))
                 if on]
    if a.servers and a.no_cia:
        raise Failure('Offline play needs the .cia: leave out --no-cia.')

    step(0)
    if a.install:
        install_missing()
    problems = check_pc(a.zones)
    if JSON_OUT and a.check:
        emit(t='check', missing=problems, cores=os.cpu_count() or 0,
             ram_gb=ram_gb(), jobs=convert_jobs(),
             dump_windows=dump_windows_default())
    for p in problems:
        note('missing: ' + p)
    if problems:
        raise Failure('Install what is missing above, then run this again '
                      '(--install installs it).')
    note(f'devkitPro: {devkitpro()}')
    if a.check:
        return

    step(1)
    game = a.game or saved.get('game') or ss.registry_game()
    if not game or not ss.is_game(game):
        raise Failure('Give the FINAL FANTASY XI folder with --game (the one '
                      'with FFXiMain.dll and ROM in it).')
    game = os.path.normpath(game)
    try:
        label = ss.identify(game)
    except ss.Failure as e:
        raise Failure(str(e)) from None
    note(f'{game}: game version {label}')
    if a.dats is not None:
        dats = a.dats
    elif a.provider:
        dats = provider_dats(a, saved)
    else:
        dats = saved.get('dats', [])
    a.dats = [os.path.normpath(d) for d in dats if d]
    a.overlays = []
    for d in a.dats:
        found = serverfiles3ds.overlays(d)
        if not found:
            raise Failure(f'No game files in {d} (--dats).')
        a.overlays += found
    if len(a.overlays) > 8:
        raise Failure('host64 takes 8 folders of game files at most '
                      f'(--dats gives {len(a.overlays)}).')
    for d in a.overlays:
        note(f"the server's own files: {d}")
    # the converters' worker processes read it too
    if a.overlays:
        os.environ[xifiles.DATS_ENV] = os.pathsep.join(a.overlays)
    else:
        os.environ.pop(xifiles.DATS_ENV, None)
    card = a.sd or saved.get('sd')
    if not card:
        found = card_candidates()
        card = found[0] if len(found) == 1 else None
    if a.sd and Path(a.sd).parent.is_dir():
        Path(a.sd).mkdir(exist_ok=True)
    if not card or not Path(card).is_dir():
        raise Failure("Give the SD card's folder with --sd (put the card in "
                      'the PC).')
    a.server = a.server if a.server is not None else saved.get('server', '')
    save({'game': game, 'sd': card, 'server': a.server, 'zones': a.zones,
          'set': a.set, 'dats': a.dats, 'version': a.version,
          'loader': a.loader,
          'provider': a.provider or saved.get('provider', 'lsb'),
          'kit': a.kit or saved.get('kit', ''),
          'dump_windows': a.dump_windows, 'dump_hidden': a.dump_hidden,
          'offline': a.offline, 'offline_fo': a.offline_fo})

    step(2)
    if ss.prepared(label, game):
        note('already prepared')
    else:
        run([sys.executable, HERE / 'prepare.py', '--game', game])
        note('done')

    step(3)
    build_app(a)

    step(4)
    note('The first time takes about an hour, most of it the models. After '
         'that only what changed is made again.')
    made = label + (f' +dats {dats_mark(a.overlays)}' if a.overlays else '')
    if a.kit:
        made += f' +kit {dats_mark([game])}'
    convert_data(game, made, a)
    stamp_format()
    make_theme(a)

    step(5)
    zone_packs(game, a)

    step(6)
    combat_effects(game, a)

    step(7)
    put_on_card(card, a)

    if JSON_OUT:
        emit(t='done', card=str(card), server=a.server, version=a.version,
             loader=a.loader, set=a.set, game=label)
        return
    print('\nDone. On the 3DS: install cias/xizone.cia with FBI, or start '
          'xizone from the Homebrew Launcher.\nIts log is '
          'sdmc:/3ds/xinet/zone_log.txt. After a game update or a new '
          'version of this repository, run this again: it does only what '
          'changed.')


if __name__ == '__main__':
    try:
        main()
    except Failure as e:
        if JSON_OUT:
            emit(t='error', text=str(e))
        print('\n' + str(e), file=sys.stderr)
        raise SystemExit(1) from None
    except KeyboardInterrupt:
        if JSON_OUT:
            emit(t='stopped')
        print('\nStopped. Run it again to carry on from where it was.',
              file=sys.stderr)
        raise SystemExit(130) from None
