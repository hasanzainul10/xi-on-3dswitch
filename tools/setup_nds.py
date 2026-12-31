"""Build the DS client and its data, and put them on an SD card.

tools/setup_nds_gui.py runs it with the window's answers.

  py -3.12 tools/setup_nds.py [--game <FINAL FANTASY XI folder>]
                              [--sd <SD card's root> | --no-card]
                              [--out <folder>]
                              [--zones <which>]
                              [--dumps <folder>] [--sprites <passes>]
                              [--spells <folder> | --no-effects]
                              [--jobs <N>]
                              [--dump-windows <N>] [--dump-hidden]
                              [--redo-data] [--install] [--check] [--json]

The steps:
  1. Checks this PC: Python's packages, and BlocksDS, the DS compiler,
     in an msys2 with Wonderful Toolchains.
  2. Finds the game and its version.
  3. Prepares the game's code (tools/prepare.py). The tools read the
     unpacked FFXiMain.dll.
  4. Downloads LandSandBoat's zone, monster and gear files and its
     navmeshes, once, keeping only what is read, and makes the DS's
     tables from them (tools/tables_nds.py).
  5. Dumps the zones that have no dump yet: the PC client walks through
     them (tools/zonedump3ds.py, as for the 3DS, whose dumps these
     are). --dumps adds a folder of dumps made before (z<N>.xizd or
     zone<N>.xizd, and the Mog House rooms' mh<N>.xizd).
  6. Makes each zone's map, rooms, NPCs and 3D map, and the files all
     zones share (tools/build_all_nds.py). --zones is "all" (the
     default), "towns", or numbers and ranges ("230-246,118"). Several
     zones are built at once, as many as the free memory holds. What
     each place in a 3D map sees is most of the work: it is downloaded
     once (SIGHTS_URL), used where it fits this game's zones, and worked
     out and kept where it does not.
  7. Draws the characters (tools/build_sprites_nds.py: the passes
     --sprites names, all but emote by default, or "none") and the
     monsters (tools/monster_nds.py), and each weapon's battle kind
     (tools/battlekinds_nds.py). This is the longest step.
     Without the emote pass only faces and bare bodies are drawn for
     emotes, so a character has no armour on in one. Without sheathed a
     DSi shows no weapon out of battle.
  8. Music, sound effects, the monsters' sounds, cutscenes, status
     icons, ships, and the effects of spells, abilities and hits. The
     game draws those from scripts the DS cannot run, so the PC client
     plays each one and its draws are recorded (tools/fxrecord.py, in
     the zone dumps' windows). That takes an hour or two the first
     time; an effect recorded before is kept. --spells names a folder
     of recordings made before instead (a spells folder with
     sounds.bin), and --no-effects leaves the effects out.
  9. Builds xinds.nds.
 10. Packs the card's large folders (tools/cardpack_nds.py) and copies
     what changed to the card: xinds/, and the app to roms/nds/. The
     card's sign-in, settings, hotbar and logs are left alone. With
     --no-card it only packs, into <out>/card/xinds, for a copy by hand.

--sd may be any folder. Each step skips what is already done, so run it
again after a game update or a pull. Everything is made in --out
(build/nds by default), and the log goes to setup.log there. The
answers, the folder among them, are kept in build/nds/setup.json.

--json prints one JSON object a line, as tools/setup_3ds.py does.

What this makes comes from your own game files. Keep it on your own PC
and console. Never share it.
"""

import argparse
import ctypes
import filecmp
import json
import os
import shutil
import string
import subprocess
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
ROOT = HERE.parent
sys.path.insert(0, str(HERE))
import setup_3ds as s3  # noqa: E402  pylint: disable=wrong-import-position
import setup_switch as ss  # noqa: E402  pylint: disable=wrong-import-position
import freemem  # noqa: E402  pylint: disable=wrong-import-position
import sights_nds  # noqa: E402  pylint: disable=wrong-import-position
import tables_nds  # noqa: E402  pylint: disable=wrong-import-position
import zonedump3ds  # noqa: E402  pylint: disable=wrong-import-position

HOME = ROOT / 'build' / 'nds'
SAVED = HOME / 'setup.json'
OUT = LOG = MADE = LSB = TABLES = DUMPS = ZONES = DATA = STAGE = NITRO = None
SIGHTS = None
# what the 3D maps' places see, made by a full build (tools/sights_nds.py
# pack): group numbers only, nothing of the game's art
SIGHTS_URL = ('https://github.com/hasanzainul10/xi-on-3dswitch/'
              'releases/download/nds-sights-1/sights.zip')
# a big field's 3D map peaks near 7 GB
ZONE_MB = 7000
APP = ROOT / 'platforms' / 'nds' / 'xinds.nds'
IMAGE = ROOT / 'generated' / 'FFXiMain.unpacked.dll'
# the 3DS setup's dumps, which tools/zonedump3ds.py keeps by default
DUMPED = ROOT / 'build' / '3ds' / 'dumps'
PACKAGES = {'capstone': 'capstone', 'pefile': 'pefile', 'PIL': 'pillow',
            'numpy': 'numpy', 'scipy': 'scipy', 'psutil': 'psutil'}
BLOCKSDS = 'opt/wonderful/thirdparty/blocksds/core'
# puts the toolchain and the DLLs its tools need on PATH
WF_ENV = 'opt/wonderful/bin/wf-env'
STEPS = ['Checking this PC', 'Finding the game', "Preparing the game's code",
         "LandSandBoat's tables", 'Zone dumps', 'Zones', 'Characters',
         'Music, sounds, effects and cutscenes', 'Building the app',
         'Putting it on the SD card']
SPRITE_PASSES = ['still', 'ride', 'work', 'mount', 'battle', 'shot',
                 'sheathed', 'emote']
# the DS does without it, and it takes longer than the rest together
SPRITE_OPTIONAL = {'emote'}
# a full game's items.bin names over 23,000
ITEMS_LEAST = 20000
SPRITE_DEFAULT = [p for p in SPRITE_PASSES if p not in SPRITE_OPTIONAL]
# what the tools leave beside the card's files that the DS does not read
NOT_FOR_CARD = {'sprites.json', 'report.html', 'mount_plan.json'}
# the card's own files, which only the DS writes
CARD_OWN = {'login.txt', 'profiles.txt', 'settings.txt', 'hotbar.cfg',
            'wifi.txt'}


class Failure(Exception):
    pass


def set_out(out):
    """Makes everything in the folder out."""
    global OUT, LOG, MADE, LSB, TABLES, DUMPS, ZONES, DATA, STAGE, NITRO
    global SIGHTS
    OUT = Path(out)
    LOG = OUT / 'setup.log'
    MADE = OUT / 'made.json'
    LSB = OUT / 'lsb'
    TABLES = OUT / 'tables'
    DUMPS = OUT / 'dumps'
    # tools/build_all_nds.py writes the card's files in <out>/sd/xinds;
    # the other tools write into the same folder
    ZONES = OUT / 'zones'
    DATA = ZONES / 'sd' / 'xinds'
    STAGE = OUT / 'card' / 'xinds'
    NITRO = OUT / 'nitro'
    SIGHTS = OUT / 'sights'


set_out(HOME)


def step(n):
    if s3.JSON_OUT:
        s3.emit(t='step', n=n + 1, of=len(STEPS), name=STEPS[n])
        return
    print(f'\n[{n + 1}/{len(STEPS)}] {STEPS[n]}', flush=True)


note = s3.note
progress = s3.progress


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
            s3.say('    ' + line.rstrip())
    if p.wait():
        raise Failure('%s failed. The last lines were:\n%s\n'
                      '(everything is in %s)'
                      % (Path(cmd[1]).name,
                         '\n'.join('    ' + t for t in tail), LOG))


def tool(name, *argv):
    return [sys.executable, '-u', HERE / name, *argv]


def load_json(path):
    try:
        return json.loads(path.read_text(encoding='utf-8'))
    except (OSError, ValueError):
        return {}


def save(answers):
    HOME.mkdir(parents=True, exist_ok=True)
    SAVED.write_text(json.dumps(answers, indent=2) + '\n', encoding='utf-8')


# ---- 1. this PC -----------------------------------------------------------

def missing_python():
    return [pip for mod, pip in PACKAGES.items() if subprocess.run(
        [sys.executable, '-c', 'import ' + mod], capture_output=True,
        check=False).returncode]


def msys_with_blocksds():
    """The msys2 folder BlocksDS is installed in, or None."""
    for root in s3.msys_roots():
        if ((root / BLOCKSDS / 'sys').is_dir() and
                (root / WF_ENV).exists() and
                (root / 'usr/bin/make.exe').exists()):
            return root
    return None


def check_pc():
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
    if sys.platform != 'win32':
        problems.append('Windows: the DS build runs only there for now')
    elif not msys_with_blocksds():
        problems.append('BlocksDS: install msys2 (msys2.org), then '
                        'Wonderful Toolchains (wonderful.asie.pl) and in '
                        'its shell "wf-pacman -S blocksds-toolchain '
                        'blocksds-mbedtls"')
    return problems


# ---- 4. LandSandBoat ------------------------------------------------------

def tables(fresh):
    """LandSandBoat's files, and the tables made from them. Returns the
    navmeshes' folder."""
    server = LSB / 'server'
    # a download from before the tables read npcs.yaml lacks them
    stale = (server / '.complete').exists() and not any(
        (server / 'data' / 'zones').glob('*/npcs.yaml'))
    s3.kept_files(s3.LSB_URL, server, tables_nds.FILES, fresh or stale)
    navs = s3.navmeshes(False)
    if (fresh or stale or not (TABLES / 'parts.txt').exists()
            or not (TABLES / 'npc_list.sql').exists()):
        run(tool('tables_nds.py', server, TABLES))
    note('tables made')
    return navs


def zone_types():
    """{zone: type} from the tables' zones.tsv."""
    types = {}
    with open(TABLES / 'zones.tsv', encoding='utf-8') as f:
        for line in f:
            zone, _, kind = line.rstrip('\n').split('\t')[:3]
            types[int(zone)] = int(kind or 0)
    return types


def chosen_zones(spec):
    """The zone numbers --zones names."""
    spec = spec.strip().lower()
    if spec == 'all':
        return list(zonedump3ds.ALL_ZONES)
    if spec == 'towns':
        return sorted(z for z, kind in zone_types().items() if kind == 1)
    return zonedump3ds.parse_zones(spec, '')


# ---- 5. zone dumps --------------------------------------------------------

def dump_sources(a):
    """The folders dumps are taken from, the first first."""
    found = [Path(a.dumps)] if a.dumps else []
    return found + [DUMPED]


def link(src, dst):
    if dst.exists():
        if dst.stat().st_size == src.stat().st_size:
            return
        dst.unlink()
    try:
        os.link(src, dst)
    except OSError:
        shutil.copy2(src, dst)


def gather_dumps(a):
    """Links each dump found into DUMPS under the name the DS build
    reads. Returns the zones and Mog House rooms that have one."""
    DUMPS.mkdir(parents=True, exist_ok=True)
    zones, rooms = set(), set()
    for folder in dump_sources(a):
        if not folder.is_dir():
            continue
        for p in folder.glob('*.xizd'):
            stem = p.stem
            if stem.startswith('mh') and stem[2:].isdigit():
                rooms.add(int(stem[2:]))
                link(p, DUMPS / p.name)
                continue
            number = stem[4:] if stem.startswith('zone') else stem[1:]
            if stem[0] == 'z' and number.isdigit():
                n = int(number)
                if n not in zones:
                    zones.add(n)
                    link(p, DUMPS / f'z{n}.xizd')
    return zones, rooms


def zone_dumps(game, a, zones):
    """Dumps the zones and rooms that have none. Returns the zones that
    have one."""
    have, rooms = gather_dumps(a)
    todo = [z for z in zones if z not in have]
    rooms_todo = [r for r in zonedump3ds.MOG_ROOMS if r not in rooms]
    note(f'{len(zones) - len(todo)} of {len(zones)} zones have a dump, '
         f'{len(rooms)} Mog House rooms')
    if a.no_dump or not (todo or rooms_todo):
        return sorted(have & set(zones))
    note('The PC client is built first. The first build takes a long time '
         '(an hour or more on some PCs).')
    client = s3.build_pc_client()
    note(f'{a.dump_windows} copies of the game move through the zones by '
         'themselves. Leave them be until this step ends.')
    base = tool('zonedump3ds.py', '--game', game, '--client', client,
                '--huffman', s3.compress_dat().parent,
                '--windows', str(a.dump_windows), '--no-packs') + (
                    ['--hidden'] if a.dump_hidden else [])
    if todo:
        run(base + ['--zones', ','.join(map(str, todo))], show=True)
    if rooms_todo:
        run(base + ['--zones', 'mog'], show=True)
    have, _ = gather_dumps(a)
    missed = [z for z in todo if z not in have]
    if missed:
        note(f'no dump for {len(missed)} zones: '
             + ', '.join(map(str, missed[:20])))
    return sorted(have & set(zones))


# ---- 6.-8. the data -------------------------------------------------------

def stamp(label, *inputs):
    """What a step was made from: the game, and its inputs' sizes."""
    sizes = [Path(p).stat().st_size if Path(p).exists() else 0
             for p in inputs]
    return f'{label} {sizes}'


def once(name, made, label, cmd, inputs=(), show=False):
    """Runs cmd unless it ran before from the same label and inputs."""
    key = stamp(label, *inputs)
    if made.get(name) == key:
        note(f'{name}: already made')
        return
    note(f'{name}: making')
    run(cmd, show=show)
    made[name] = key
    MADE.write_text(json.dumps(made, indent=2) + '\n', encoding='utf-8')


def jobs_args(a):
    return ['--jobs', str(a.jobs)] if a.jobs else []


def fetch_sights():
    """Unpacks the downloaded tables of what the 3D maps' places see into
    SIGHTS, once. Without them the zones work it out, more slowly."""
    archive = OUT / 'sights.zip'
    if not archive.exists():
        try:
            s3.download(SIGHTS_URL, archive)
        except OSError as e:
            note(f'no visibility tables to download ({e}): the zones work '
                 'them out, which takes longer')
            return
    sights_nds.unpack(str(archive), str(SIGHTS))


def build_zones(game, a, zones, navs):
    if not zones:
        raise Failure('No zone has a dump: run this on a PC with the game '
                      'installed, or give --dumps.')
    fetch_sights()
    # each zone also runs workers of its own on half the cores
    at_once = a.jobs or freemem.jobs(ZONE_MB, max(1, (os.cpu_count() or 4)
                                                  // 4))
    note(f'{len(zones)} zones, {at_once} at a time. A zone already made '
         'is left alone.')
    run(tool('build_all_nds.py', game, '--dumps', DUMPS, '--navs', navs,
             '--tables', TABLES, '--npcs', TABLES / 'npc_list.sql',
             '--image', IMAGE, '--out', ZONES, '--sights', SIGHTS,
             '--jobs', str(at_once),
             *(['--items-game', a.items_game] if a.items_game else []),
             *[x for z in zones for x in ('--zone', str(z))]), show=True)
    with open(DATA / 'items.bin', 'rb') as f:
        named = int.from_bytes(f.read(12)[8:], 'little')
    if named < ITEMS_LEAST:
        note(f"WARNING: this game's files name only {named} items, so the DS "
             'shows ? for the rest. Forever Offline cuts them down. Delete '
             f"{DATA / 'equip.bin'} and give a full install with "
             '--items-game.')


def zones_only(src, dst, zones, zone_of):
    """The lines of src whose zone (zone_of(line), None to drop it) is
    one of zones, written to dst."""
    with open(src, encoding='utf-8', errors='replace') as f, \
            open(dst, 'w', encoding='utf-8', newline='\n') as out:
        for line in f:
            if zone_of(line) in zones:
                out.write(line)
    return dst


def npc_zone(line):
    if not line.startswith('INSERT'):
        return None
    npcid = line[line.find('(') + 1:].split(',', 1)[0]
    return tables_nds.zone_of(int(npcid)) if npcid.isdigit() else None


def plain_parts(parts):
    """The lines of parts an emote needs at the least, in a file of their
    own: the faces and the bare armour slots."""
    out = TABLES / 'parts_plain.txt'
    rows = [line.split() for line in parts.read_text('utf-8').splitlines()
            if line[:1].isdigit()]
    kept = {(int(r[0]), 0, int(r[2])) for r in rows if r[1] == '0'}
    kept |= {(int(r[0]), slot, 0) for r in rows for slot in range(1, 6)}
    out.write_text(''.join(f'{r} {s} {m}\n' for r, s, m in sorted(kept)),
                   'utf-8')
    return out


def characters(game, a, label, made, zones):
    passes = [p for p in a.sprites.split(',') if p in SPRITE_PASSES]
    parts = TABLES / 'parts.txt'
    for p in passes:
        once(f'sprites {p}', made, label,
             tool('build_sprites_nds.py', game, parts, DATA, '--image',
                  IMAGE, '--only', p, *jobs_args(a)), [parts], show=True)
    if passes and 'emote' not in passes:
        plain = plain_parts(parts)
        once('sprites emote, bare', made, label,
             tool('build_sprites_nds.py', game, plain, DATA, '--image',
                  IMAGE, '--only', 'emote', *jobs_args(a)), [plain],
             show=True)
    zones = set(zones)
    mobs = zones_only(TABLES / 'mobs.tsv', TABLES / 'mobs_chosen.tsv',
                      zones | {tables_nds.NO_ZONE},
                      lambda line: int(line.split('\t', 1)[0]))
    npcs = zones_only(TABLES / 'npc_list.sql',
                      TABLES / 'npc_list_chosen.sql', zones, npc_zone)
    note("monsters: the chosen zones' models; one drawn before is left "
         'alone')
    run(tool('monster_nds.py', game, DATA, '--mobs', mobs, '--npcs', npcs,
             '--image', IMAGE, *jobs_args(a)), show=True)
    once('battle kinds', made, label,
         tool('battlekinds_nds.py', game, DATA, '--image', IMAGE))
    once('home point crystal', made, label, tool('crystal_nds.py', DATA))


def record_effects(game, a):
    """Records the effects the PC client draws, the ones not recorded
    yet, and makes the spells folder from them. Returns it, or None."""
    rec, spells = OUT / 'effects' / 'rec', OUT / 'effects' / 'spells'
    note('The PC client is built first, if it is not yet.')
    client = s3.build_pc_client()
    note(f'{a.dump_windows} copies of the game play each effect by '
         'themselves. Leave them be until this step ends.')
    run(tool('fxrecord.py', '--game', game, '--client', client,
             '--huffman', s3.compress_dat().parent, '--image', IMAGE,
             '--out', rec, '--spells', spells,
             '--windows', str(a.dump_windows)) + (
                 ['--hidden'] if a.dump_hidden else []), show=True)
    return spells if any(spells.glob('*.rfx')) else None


def sounds(game, a, label, made):
    once('music', made, label, tool('music_nds.py', game, DATA,
                                    *jobs_args(a)))
    once('sound effects', made, label, tool('sfx_nds.py', game, DATA,
                                            *jobs_args(a)))
    once('status icons', made, label, tool('status_nds.py', game, '--out',
                                           DATA))
    once('ships', made, label, tool('ships_nds.py', game, '--out', DATA,
                                    '--image', IMAGE))
    once("monsters' sounds", made, label,
         tool('sounds3ds.py', game, '--out', DATA))
    once('cutscenes', made, label,
         tool('cutscenes3ds.py', game, '--out', DATA))
    if a.no_effects:
        note('effects: left out (--no-effects)')
        return
    spells = Path(a.spells) if a.spells else record_effects(game, a)
    if not spells or not any(spells.glob('*.rfx')):
        note('effects: LEFT OUT, as none was recorded')
        return
    once('effects', made, label,
         tool('vfx_nds.py', spells, DATA, *jobs_args(a)),
         [spells / 'sounds.bin', *sorted(spells.glob('*.rfx'))[-1:]])


# ---- 9. the app -----------------------------------------------------------

def posix(path):
    """A Windows path as msys2's shell writes it."""
    p = Path(path).resolve().as_posix()
    return f'/{p[0].lower()}{p[2:]}' if p[1:2] == ':' else p


def build_app():
    """Builds xinds.nds. Its NitroFS holds only compress.dat: the rest is
    on the card, and a sign-in is made on the DS."""
    NITRO.mkdir(parents=True, exist_ok=True)
    shutil.copy2(s3.compress_dat(), NITRO / 'compress.dat')
    msys = msys_with_blocksds()
    script = (f'source /{WF_ENV}; export BLOCKSDS=/{BLOCKSDS}; '
              f"cd '{posix(APP.parent)}' && "
              f"make -j{os.cpu_count() or 4} NITROFSDIR='{posix(NITRO)}'")
    env = dict(os.environ, MSYSTEM='MSYS', CHERE_INVOKING='1')
    run([msys / 'usr/bin/bash.exe', '-lc', script], env)
    note(f'{APP} ({APP.stat().st_size >> 10} KB)')


# ---- 10. the card ---------------------------------------------------------

def ds_cards():
    """Mounted drives that look like a DS's or a DSi's SD card."""
    if sys.platform != 'win32':
        return []
    found = []
    for d in string.ascii_uppercase:
        r = Path(f'{d}:/')
        if d in 'AC' or not os.path.exists(r):
            continue
        try:
            if any((r / n).is_dir() for n in ('xinds', '_nds', 'roms/nds')):
                found.append(str(r))
        except OSError:
            continue
    return found


def stage():
    """DATA's card files as hard links in STAGE, then packed there."""
    shutil.rmtree(STAGE, ignore_errors=True)
    # a pack beside its folder is an old one: cardpack makes it anew
    files = [p for p in DATA.rglob('*') if p.is_file() and
             p.relative_to(DATA).parts[0] not in NOT_FOR_CARD and
             not (p.suffix == '.pak' and p.with_suffix('').is_dir())]
    for p in files:
        dst = STAGE / p.relative_to(DATA)
        dst.parent.mkdir(parents=True, exist_ok=True)
        link(p, dst)
    note(f'{len(files)} files; packing the large folders (some minutes)')
    run(tool('cardpack_nds.py', STAGE, '--remove'))


def same(src, dst):
    st, dt = src.stat(), dst.stat()
    if st.st_size != dt.st_size:
        return False
    return (dt.st_mtime + 2 >= st.st_mtime or
            filecmp.cmp(src, dst, shallow=False))


def put_on_card(card):
    stage()
    root = Path(card) / 'xinds'
    pairs = [(p, root / p.relative_to(STAGE)) for p in STAGE.rglob('*')
             if p.is_file()]
    todo = [(s, d) for s, d in pairs if d.name not in CARD_OWN and
            not (d.exists() and same(s, d))]
    total, done = sum(s.stat().st_size for s, _ in todo), 0
    for n, (src, dst) in enumerate(todo, 1):
        dst.parent.mkdir(parents=True, exist_ok=True)
        shutil.copy2(src, dst)
        done += src.stat().st_size
        if n % 25 == 0 or n == len(todo):
            progress(n, len(todo), f'{done >> 20} of {total >> 20} MB '
                     'copied')
    # a pack takes the place of the files it holds: the client reads one
    # or the other. The files it leaves out (cardpack's LEFT_OUT) stay.
    for pak in STAGE.rglob('*.pak'):
        kept = pak.with_suffix('')
        loose = root / kept.relative_to(STAGE)
        if not loose.is_dir():
            continue
        for p in loose.iterdir():
            if p.is_file() and not (kept / p.name).exists():
                p.unlink()
    roms = Path(card) / 'roms' / 'nds'
    roms.mkdir(parents=True, exist_ok=True)
    shutil.copy2(APP, roms / APP.name)
    note(f'{len(todo)} files copied, of {len(pairs)}; the app is in {roms}')


# ---- the whole ------------------------------------------------------------

def args_of():
    ap = argparse.ArgumentParser(description=__doc__.split('\n', 1)[0])
    ap.add_argument('--game', help='the FINAL FANTASY XI folder')
    ap.add_argument('--items-game', help='another FINAL FANTASY XI folder to '
                    "take the items from, when this one's are cut down")
    ap.add_argument('--sd', help="the SD card's root folder")
    ap.add_argument('--no-card', action='store_true',
                    help='make the card\'s files but copy nothing to it')
    ap.add_argument('--out', help='the folder everything is made in '
                    '(default build/nds)')
    ap.add_argument('--zones', help='all (default), towns, or numbers and '
                    'ranges')
    ap.add_argument('--dumps', help='a folder of zone dumps made before')
    ap.add_argument('--no-dump', action='store_true',
                    help='only the zones that have a dump')
    ap.add_argument('--dump-windows', type=int,
                    help='copies of the game dumping zones at once')
    ap.add_argument('--dump-hidden', action='store_true',
                    help='show no game window while dumping')
    ap.add_argument('--sprites', help='the character passes, by commas: '
                    + ','.join(SPRITE_PASSES) + ' (all but '
                    + ' and '.join(sorted(SPRITE_OPTIONAL))
                    + ' by default), or none')
    ap.add_argument('--spells', help='a spells folder of effects recorded '
                    'before, in place of recording them')
    ap.add_argument('--no-effects', action='store_true',
                    help='leave the effects of spells, abilities and hits '
                    'out')
    ap.add_argument('--jobs', type=int, metavar='N',
                    help='workers a tool runs at once (default from this '
                    "PC's cores and memory)")
    ap.add_argument('--redo-data', action='store_true',
                    help="download LandSandBoat's files and make every "
                    'shared file again')
    ap.add_argument('--install', action='store_true',
                    help="install Python's missing packages, then go on")
    ap.add_argument('--check', action='store_true',
                    help='check this PC and stop')
    ap.add_argument('--json', action='store_true',
                    help='JSON events a line, for a launcher')
    return ap.parse_args()


def keep_awake():
    """Keeps Windows from sleeping until this process ends. Asleep, the
    build stops, and a PC left alone for the night goes to sleep."""
    if os.name == 'nt':
        # ES_CONTINUOUS | ES_SYSTEM_REQUIRED
        ctypes.windll.kernel32.SetThreadExecutionState(0x80000001)


def main():
    a = args_of()
    if a.jobs is not None and a.jobs < 1:
        raise Failure('--jobs takes 1 or more.')
    s3.JSON_OUT = a.json
    saved = load_json(SAVED)
    out = Path(a.out or saved.get('out') or HOME).resolve()
    # the app's make takes it in single quotes
    if "'" in str(out):
        raise Failure(f'{out}: pick a build folder without a quote in it.')
    set_out(out)
    a.zones = (a.zones or saved.get('zones') or 'all').strip()
    a.sprites = (a.sprites or saved.get('sprites') or
                 ','.join(SPRITE_DEFAULT)).strip().lower()
    a.dump_windows = max(1, a.dump_windows or saved.get('dump_windows') or
                         s3.dump_windows_default())
    log('=== setup_nds.py ' + ' '.join(sys.argv[1:]))

    step(0)
    if a.install and missing_python():
        run([sys.executable, '-m', 'pip', 'install',
             '--disable-pip-version-check', '-q'] + missing_python(),
            show=True)
    problems = check_pc()
    if a.json and a.check:
        s3.emit(t='check', missing=problems, cores=os.cpu_count() or 0,
                ram_gb=s3.ram_gb(), dump_windows=s3.dump_windows_default())
    for p in problems:
        note('missing: ' + p)
    if problems:
        raise Failure('Install what is missing above, then run this again.')
    note(f'BlocksDS: {msys_with_blocksds() / BLOCKSDS}')
    if a.check:
        return
    keep_awake()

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
    card = a.sd or saved.get('sd')
    if not card and not a.no_card:
        found = ds_cards()
        card = found[0] if len(found) == 1 else None
    if a.sd and not a.no_card and Path(a.sd).parent.is_dir():
        Path(a.sd).mkdir(exist_ok=True)
    if not a.no_card and (not card or not Path(card).is_dir()):
        raise Failure("Give the SD card's folder with --sd (put the card in "
                      'the PC), or --no-card.')
    a.items_game = a.items_game or saved.get('items_game')
    save({'game': game, 'items_game': a.items_game or '',
          'sd': card or '', 'copy': not a.no_card,
          'out': str(OUT), 'zones': a.zones,
          'sprites': a.sprites, 'spells': a.spells or '',
          'effects': not a.no_effects,
          'dump_windows': a.dump_windows,
          'dump_hidden': a.dump_hidden})

    step(2)
    if ss.prepared(label, game):
        note('already prepared')
    else:
        run(tool('prepare.py', '--game', game))
        note('done')

    step(3)
    navs = tables(a.redo_data)
    zones = chosen_zones(a.zones)

    step(4)
    zones = zone_dumps(game, a, zones)

    step(5)
    build_zones(game, a, zones, navs)

    made = {} if a.redo_data else load_json(MADE)
    step(6)
    characters(game, a, label, made, zones)

    step(7)
    sounds(game, a, label, made)

    step(8)
    build_app()

    step(9)
    if a.no_card:
        stage()
        note(f'not copied. For the card: {STAGE} as xinds, and {APP} in '
             'roms/nds.')
    else:
        put_on_card(card)

    if a.json:
        s3.emit(t='done', card=str(card or ''), game=label)
        return
    if a.no_card:
        print(f'\nDone. Copy {STAGE} to the card as xinds, and {APP} to '
              "the card's roms/nds. Leave the card's own login.txt, "
              'profiles.txt, settings.txt and hotbar.cfg in place.')
        return
    print('\nDone. On the DS or DSi, start roms/nds/xinds.nds from '
          'TWiLight Menu++ and sign in on its page.\nIts log is '
          'xinds/log.txt on the card. After a game update or a new '
          'version of this repository, run this again: it does only what '
          'changed.')


if __name__ == '__main__':
    try:
        main()
    except (Failure, s3.Failure) as e:
        if s3.JSON_OUT:
            s3.emit(t='error', text=str(e))
        print('\n' + str(e), file=sys.stderr)
        raise SystemExit(1) from None
    except KeyboardInterrupt:
        if s3.JSON_OUT:
            s3.emit(t='stopped')
        print('\nStopped. Run it again to carry on from where it was.',
              file=sys.stderr)
        raise SystemExit(130) from None
