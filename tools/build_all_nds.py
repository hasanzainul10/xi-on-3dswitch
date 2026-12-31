"""Builds every zone's NDS data in one run.

  py -3.12 tools/build_all_nds.py <game folder> --dumps <folder>
      --navs <folder> --tables <folder> --npcs <npc_list.sql>
      --image <FFXiMain> --out <folder> [--room-dumps <folder>]
      [--chronicle <folder>] [--sights <folder>]
      [--zone N ...] [--jobs N] [--again] [--only STEP ...]

Maps, rooms, NPCs, collision and zone lines. For each zone it runs, as
the zone's own steps would be run by hand:

  1. tools/map_nds.py      the map, from the zone's dump (z<N>.xizd in
                           --dumps) and navmesh (<name>.nav in --navs)
  2. tools/rooms_nds.py    its rooms, tuned by tools/rooms/<zone>.json
                           when there is one
  3. tools/mappack_nds.py  the pack the DS reads
  4. tools/npcpack_nds.py  its NPCs (npcs.bin in the pack), with their
                           sprites shared by every zone in npc/
  5. tools/mesh_nds.py     its 3D map (mesh.bin in the pack), which the
                           DS draws in place of the 2D one

and once for all of them, tools/collision3ds.py's collision files,
tools/lines3ds.py's zone lines (zones/lines.bin), and the game's text
from the 3DS converters (TEXT, and tools/events3ds.py's events and
dialogue), tools/gamemap_nds.py's game maps (gmap/), tools/ui_nds.py's
window art (ui.bin), tools/furniture_nds.py's Mog House furniture
(furniture.bin) and tools/mogroom_nds.py's Mog House rooms
(maps/mh<room>), from the room dumps (mh<room>.xizd) in --room-dumps,
or in --dumps without it.

--tables holds files taken from a LandSandBoat database:

  zones.tsv   a line a zone: its number, name and type
  places.tsv  a line a monster spawn: its zone, x, y and z

The navmesh's pieces kept are those an NPC or a monster stands on.
Fields and dungeons (types 2 and 4) are drawn at COARSE_SCALE pixels a
yalm, not MAP_SCALE, so they fit on the card. The DS scales them up.

A zone whose steps all ran is left alone, so a stopped run goes on where
it was. --only runs just the steps named (map, rooms, pack, npcs, mesh).
A 3D map takes only the 2D map's map.json from its steps. Its slowest
part, what each place sees, is read from --sights' tables when one was
made from the same inputs, and written there when not. --again runs
the zones named by --zone again. Each zone's output
is in <out>/work/<zone> (its log is log.txt there), and the DS's files
are in <out>/sd/xinds, ready to copy to the card. <out>/report.html shows
each zone's map with its rooms, sizes, times and what failed.

Made from your own game files. Keep the output on your own machine.
"""
import argparse
import concurrent.futures
import glob
import html
import os
import shutil
import struct
import subprocess
import sys
import threading
import time

from PIL import Image

import pvs_nds

try:
    import psutil
except ImportError:  # steps are timed, but their memory is not measured
    psutil = None

HERE = os.path.dirname(os.path.abspath(__file__))
PREVIEW_WIDTH = 360
# how often a running step's memory is read (seconds)
MEMORY_EVERY = 0.5


def memory_of(pid):
    """The memory in use by a process and its workers (bytes)."""
    try:
        top = psutil.Process(pid)
        total = top.memory_info().rss
        for child in top.children(recursive=True):
            try:
                total += child.memory_info().rss
            except psutil.Error:
                pass
        return total
    except (psutil.Error, OSError):
        # OSError: Windows refuses even the process list when memory is
        # short
        return 0


def run(argv, out):
    """Runs a step with its output to out. Returns its exit code, its
    seconds, and the most memory it and its workers used at once (MB, 0
    without psutil)."""
    start = time.time()
    proc = subprocess.Popen(argv, stdout=out, stderr=subprocess.STDOUT)
    peak = [0]

    def watch():
        while proc.poll() is None:
            peak[0] = max(peak[0], memory_of(proc.pid))
            time.sleep(MEMORY_EVERY)

    watcher = None
    if psutil:
        watcher = threading.Thread(target=watch, daemon=True)
        watcher.start()
    code = proc.wait()
    if watcher:
        watcher.join()
    return code, time.time() - start, peak[0] / 1e6


def zone_names(path):
    """Each zone's name and type, by its number."""
    names, types = {}, {}
    with open(path, encoding='utf-8') as f:
        for line in f:
            row = line.rstrip('\n').split('\t')
            if len(row) >= 2:
                names[int(row[0])] = row[1]
            if len(row) >= 3 and row[2].isdigit():
                types[int(row[0])] = int(row[2])
    return names, types


# the 3DS converters of the game's text the DS reads (names, messages,
# logs), and a file each makes
TEXT = (('items3ds', 'equip.bin'), ('skills3ds', 'spells.bin'),
        ('messages3ds', 'sysmes.bin'), ('quests3ds', 'titles.bin'))
# what the DS reads of the Chronicle converter's files: the Records of
# Eminence and the quest and mission guides
GUIDE_FILES = ('chronicle_roe.bin', 'chronicle.bin', 'chronicle_pages.bin',
               'chronicle_short.bin')
# LandSandBoat's zone types drawn coarser, as they are large: fields
# and dungeons
COARSE = (2, 4)
TOWN = 1
# map pixels a yalm, and for COARSE zones, which the DS scales up
MAP_SCALE, COARSE_SCALE = 16, 8


def tool(name, *argv):
    return [sys.executable, os.path.join(HERE, name), *map(str, argv)]


def steps_of(args, zone, nav, work, pack):
    """The zone's steps: a name, a command and the file it makes."""
    dump = os.path.join(args.dumps, f'z{zone}.xizd')
    where = ['--npcs', args.npcs, '--places',
             os.path.join(args.tables, 'places.tsv'), '--zone', zone]
    mapped = os.path.join(work, 'map')
    rooms = os.path.join(work, 'rooms')
    scale = COARSE_SCALE if args.types.get(zone) in COARSE else MAP_SCALE
    # the towns are the maps that run out of triangles
    far = ['--far', '--keep-sights'] if args.types.get(zone) == TOWN else []
    if args.sights:
        far += ['--sights', args.sights]
    return [
        ('map', tool('map_nds.py', dump, nav, '--out', mapped, *where,
                     '--scale', scale, '--jobs', args.inner),
         os.path.join(mapped, 'map.json')),
        ('rooms', tool('rooms_nds.py', dump, nav, *where, '--map', mapped,
                       '--out', rooms),
         os.path.join(rooms, 'rooms.json')),
        ('pack', tool('mappack_nds.py', mapped, pack, '--rooms', rooms,
                      '--jobs', args.inner),
         os.path.join(pack, 'map.bin')),
        ('npcs', tool('npcpack_nds.py', args.game, args.npcs, zone, mapped,
                      pack, '--image', args.image, '--shared',
                      os.path.join(args.out, 'sd', 'xinds', 'npc'),
                      '--jobs', args.inner),
         os.path.join(pack, 'npcs.bin')),
        ('mesh', tool('mesh_nds.py', dump, nav, '--out', pack, *where,
                      '--game', args.game, '--image', args.image, *far),
         os.path.join(pack, 'mesh.bin')),
    ]


def current(step, made, cells=(pvs_nds.CELL_YALMS,)):
    """Whether a step's file is there, a mesh.bin of mesh_nds.py's
    version and one of the cell sizes in cells."""
    if not os.path.exists(made):
        return False
    if step != 'mesh':
        return True
    with open(made, 'rb') as f:
        head = f.read(8)
    return len(head) == 8 and head[:4] == b'XN3D' and \
        struct.unpack('<H', head[4:6])[0] in (12, 13) and \
        struct.unpack('<H', head[6:])[0] in cells


def build_zone(args, zone, name):
    """Runs a zone's steps that have not run. Returns its report row."""
    work = os.path.join(args.out, 'work', str(zone))
    pack = os.path.join(args.out, 'sd', 'xinds', 'maps', str(zone))
    nav = os.path.join(args.navs, f'{name}.nav')
    row = {'zone': zone, 'name': name, 'failed': None, 'seconds': 0.0,
           'steps': []}
    if not os.path.exists(os.path.join(args.dumps, f'z{zone}.xizd')):
        row['failed'] = 'no dump'
        return row
    if not os.path.exists(nav):
        row['failed'] = 'no navmesh'
        return row
    os.makedirs(work, exist_ok=True)
    again = args.again and zone in args.zone
    with open(os.path.join(work, 'log.txt'), 'a', encoding='utf-8') as log:
        for step, argv, made in steps_of(args, zone, nav, work, pack):
            if args.only and step not in args.only:
                continue
            if current(step, made) and not again:
                continue
            log.write(f'== {step}: {" ".join(argv)}\n')
            log.flush()
            code, seconds, peak = run(argv, log)
            log.write(f'== {step}: {seconds:.0f} s, {peak:.0f} MB at most\n')
            log.flush()
            row['seconds'] += seconds
            row['steps'].append((step, seconds, peak))
            if code or not os.path.exists(made):
                row['failed'] = step
                break
    return row


def once(args, name, argv, made):
    """Runs a step made once for every zone, unless it has made made.
    Returns its log when it failed, else None."""
    # --again with --zone redraws those zones' maps, not these
    again = args.again and not args.zone
    if made() and not again:
        return None
    log = os.path.join(args.out, f'{name}.txt')
    with open(log, 'w', encoding='utf-8') as f:
        code, seconds, peak = run(argv, f)
    print(f'{name}: {seconds:.0f} s, {peak:.0f} MB at most', flush=True)
    return None if code == 0 and made() else log


def has(folder, end):
    """Whether folder holds a file whose name ends with end."""
    return os.path.isdir(folder) and any(f.endswith(end)
                                         for f in os.listdir(folder))


def rooms_made(dumps, data):
    """Whether each room dump in dumps has its room in data. Rooms
    have no sights, so their cell size is 0."""
    found = glob.glob(os.path.join(dumps, 'mh*.xizd'))
    names = [os.path.splitext(os.path.basename(f))[0] for f in found]
    return bool(names) and all(
        current('mesh', os.path.join(data, 'maps', name, 'mesh.bin'),
                (0,))
        for name in names)


def shared(args):
    """Collision, zone lines, the game's text and the Mog House, for
    every zone at once. Returns the logs of those that failed."""
    data = os.path.join(args.out, 'sd', 'xinds')
    zones = os.path.join(data, 'zones')
    steps = [
        ('collision', tool('collision3ds.py', args.game, '--image',
                           args.image, '--out', os.path.dirname(zones)),
         lambda: has(zones, '.col')),
        ('lines', tool('lines3ds.py', args.game, '--out', zones),
         lambda: all(os.path.exists(os.path.join(zones, name))
                     for name in ('lines.bin', 'mhdoors.bin'))),
    ]
    # the 3DS converters whose files the DS reads as they are, and a
    # file each makes
    for name, made in TEXT:
        path = os.path.join(data, made)
        game = args.items_game if name == 'items3ds' else None
        steps.append((name, tool(f'{name}.py', game or args.game, '--out',
                                 data),
                      lambda path=path: os.path.exists(path)))
    steps.append(('events3ds', tool('events3ds.py', args.game, '--out',
                                    data), lambda: has(zones, '.evt')))
    steps.append(('gamemap', tool('gamemap_nds.py', args.game, '--out', data,
                                  '--image', args.image,
                                  *(['--hd', args.hd_maps]
                                    if args.hd_maps else [])),
                  lambda: os.path.exists(os.path.join(data, 'gmap',
                                                      'maps.bin'))))
    steps.append(('ui', tool('ui_nds.py', args.game, '--out', data),
                  lambda: os.path.exists(os.path.join(data, 'ui.bin'))))
    steps.append(('furniture',
                  tool('furniture_nds.py', args.game, '--out', data,
                       '--image', args.image),
                  lambda: os.path.exists(os.path.join(data, 'furniture.bin'))))
    # after collision and lines, whose room files it needs
    dumps = args.room_dumps or args.dumps
    if glob.glob(os.path.join(dumps, 'mh*.xizd')):
        steps.append(('mogrooms',
                      tool('mogroom_nds.py', dumps, data, '--out', data),
                      lambda: rooms_made(dumps, data)))
    else:
        print(f'mogrooms: no mh<room>.xizd in {dumps}, so no Mog House '
              'rooms', flush=True)
    # the converter writes more files than the DS reads: keep them apart
    made = os.path.join(args.out, 'chronicle', 'chronicle_roe.bin')
    if args.chronicle:
        steps.append(('chronicle', tool('chronicle3ds.py', args.chronicle,
                                        '--out', os.path.dirname(made)),
                      lambda: os.path.exists(made)))
    failed = [once(args, *step) for step in steps]
    for name in GUIDE_FILES:
        src = os.path.join(os.path.dirname(made), name)
        if os.path.exists(src):
            shutil.copyfile(src, os.path.join(data, name))
    return [log for log in failed if log]


def size_of(folder):
    total = 0
    for top, _, files in os.walk(folder):
        total += sum(os.path.getsize(os.path.join(top, f)) for f in files)
    return total


def preview(args, zone):
    """A small copy of the zone's rooms.png, for the report."""
    src = os.path.join(args.out, 'work', str(zone), 'rooms', 'rooms.png')
    if not os.path.exists(src):
        return None
    folder = os.path.join(args.out, 'previews')
    os.makedirs(folder, exist_ok=True)
    out = os.path.join(folder, f'{zone}.png')
    if not os.path.exists(out) or (os.path.getmtime(out) <
                                   os.path.getmtime(src)):
        img = Image.open(src)
        img.thumbnail((PREVIEW_WIDTH, PREVIEW_WIDTH * 4))
        img.save(out)
    return f'previews/{zone}.png'


def count_rooms(args, zone):
    path = os.path.join(args.out, 'work', str(zone), 'rooms', 'rooms.json')
    if not os.path.exists(path):
        return 0
    with open(path, encoding='utf-8') as f:
        return f.read().count('"squares"')


def report(args, rows):
    """<out>/report.html: a row a zone."""
    lines = ['<!DOCTYPE html><meta charset="utf-8"><title>NDS zones'
             '</title><style>body{font:14px sans-serif;background:#222;'
             'color:#ddd}td{padding:4px 10px;vertical-align:top}'
             '.bad{color:#f88}img{display:block}</style>',
             f'<p>{len(rows)} zones, '
             f'{sum(1 for r in rows if r["failed"])} failed</p><table>']
    for r in sorted(rows, key=lambda r: r['zone']):
        pack = os.path.join(args.out, 'sd', 'xinds', 'maps', str(r['zone']))
        size = size_of(pack) / 1e6 if os.path.isdir(pack) else 0
        pic = preview(args, r['zone'])
        img = f'<img src="{pic}" loading="lazy">' if pic else ''
        state = (f'<span class="bad">failed: {html.escape(r["failed"])}'
                 '</span>' if r['failed'] else 'ok')
        steps = ''.join(f'<br>{step} {seconds:.0f} s, {peak:.0f} MB'
                        for step, seconds, peak in r.get('steps', []))
        took = r['seconds']
        lines.append(
            f'<tr><td>{r["zone"]}<br>{html.escape(r["name"])}<br>{state}'
            f'<br>{count_rooms(args, r["zone"])} rooms<br>{size:.1f} MB'
            f'<br>{took:.0f} s{steps}</td><td>{img}</td></tr>')
    lines.append('</table>')
    path = os.path.join(args.out, 'report.html')
    with open(path, 'w', encoding='utf-8') as f:
        f.write('\n'.join(lines))
    return path


def parse_args(argv=None):
    p = argparse.ArgumentParser(description=__doc__.split('\n')[0])
    p.add_argument('game')
    p.add_argument('--dumps', required=True)
    p.add_argument('--navs', required=True)
    p.add_argument('--tables', required=True)
    p.add_argument('--npcs', required=True)
    p.add_argument('--image', required=True,
                   help='the unpacked FFXiMain, for the collision key')
    p.add_argument('--out', required=True)
    p.add_argument('--items-game',
                   help='the install to take the items from, when a private '
                   "server's cut down game's")
    p.add_argument('--room-dumps',
                   help="the Mog House rooms' dumps, --dumps without it")
    p.add_argument('--chronicle',
                   help='a Chronicle checkout, for the Records of Eminence')
    p.add_argument('--hd-maps',
                   help="larger game maps: gamemap_nds.py's --hd")
    p.add_argument('--sights',
                   help="a folder of what the 3D maps' cells see, as "
                   'tools/pvs_nds.py keeps them: used where they fit, '
                   'added to where not')
    p.add_argument('--zone', type=int, action='append', default=[])
    # a big field's map takes several GB a worker: one zone at a time,
    # half the cores, keeps it in memory
    p.add_argument('--jobs', type=int, default=1,
                   help='zones built at once')
    p.add_argument('--again', action='store_true')
    p.add_argument('--only', action='append', default=[],
                   help='run just this step of each zone')
    args = p.parse_args(argv)
    args.inner = max(1, (os.cpu_count() or 2) // 2 // args.jobs)
    # tools/pvs_nds.py starts a worker a thread: zones built at once
    # share them, or their workers run out of memory
    os.environ.setdefault('PVS_WORKERS',
                          str(max(1, (os.cpu_count() or 1) // args.jobs)))
    return args


def main():
    args = parse_args()
    names, args.types = zone_names(os.path.join(args.tables, 'zones.tsv'))
    zones = args.zone or sorted(z for z in names if z)
    os.makedirs(args.out, exist_ok=True)
    failed_shared = shared(args)
    rows = []
    with concurrent.futures.ThreadPoolExecutor(args.jobs) as pool:
        todo = {pool.submit(build_zone, args, z, names.get(z, str(z))): z
                for z in zones}
        for job in concurrent.futures.as_completed(todo):
            row = job.result()
            rows.append(row)
            state = f'failed: {row["failed"]}' if row['failed'] else 'ok'
            steps = ''.join(f', {step} {seconds:.0f} s {peak:.0f} MB'
                            for step, seconds, peak in row['steps'])
            zone, name, took = row['zone'], row['name'], row['seconds']
            print(f'{len(rows)}/{len(zones)} zone {zone} '
                  f'{name}: {state}, {took:.0f} s{steps}',
                  flush=True)
    for log in failed_shared:
        print(f'failed: see {log}')
    print(report(args, rows))


if __name__ == '__main__':
    sys.exit(main())
