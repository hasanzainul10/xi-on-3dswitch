"""Zone packs for the 3DS client, dumped from the PC client.

  py -3.12 tools/zonedump3ds.py --game <folder> --client <host64.exe>
                                --huffman <folder with compress.dat>
                                [--zones all|missing|<list>] [--redo]
                                [--windows N] [--hidden] [--no-packs]
                                [--out build/3ds/xinet/zones]

A zone's geometry and textures are only known once the game has loaded
the zone, so this runs the PC client (host64, built with
host/zone_dump.c) against the static server and walks it through the
zones:

  1. tools/replay/staticserver.py starts, with the first zone.
  2. host64 starts with FFXI_ZONE_DUMP and the control port, and goes
     through the lobby.
  3. For each zone it says "!zone <n>" in chat, waits for the zone, then
     for the dump (written once the zone has stood still for ten
     seconds), and turns the dump into z<n>.xz3 with tools/zone3ds.py.
  4. Then each Mog House room, with "!mog <room> <town>": mh<room>.xz3.
     A room is the model the zone-in names (MOG_ROOMS), not a zone.

--windows runs N copies of the game at once, each with a static server
of its own on its own loopback address (127.0.0.10 on, or 16 on when
taken) and control port, and its own dump and data folders (w<k> under
--dumps, the first's --dumps itself). They take the zones and rooms
from one list. Only the first writes the graphics pipeline cache the
copies share (FFXI_PIPE_CACHE_READONLY). --hidden shows no game window
(FFXI_HIDDEN): the game runs as if its window were shown.

A zone that gives no dump is skipped and named at the end. A client
that stops is started again, and its place left to the others.

--zones takes "all", "missing" (the default: all those without a
pack), "towns", "mog" (the rooms alone), or numbers and ranges such as
"230-246,118". The first four take the rooms too. Without --redo a
zone or room that has a pack is left alone.

--no-packs keeps the dumps and makes no packs, for the DS setup, which
reads the dumps. Then "missing" and the check without --redo look for
a dump, not a pack.

The dumps and packs are made from your own game files. Keep them on
your own PC and console.
"""

import argparse
import concurrent.futures
import glob
import os
import socket
import subprocess
import sys
import threading
import time
from types import SimpleNamespace

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)
sys.path.insert(0, os.path.join(HERE, 'replay'))
import replay  # noqa: E402  pylint: disable=wrong-import-position

ALL_ZONES = [z for z in range(1, 300) if z != 286]  # 0 and 286 give none
TOWNS = list(range(230, 254)) + [26, 50, 53, 118]
ZONE_PORT = 54230  # staticserver.py's UDP zone port
# The Mog House rooms LandSandBoat's zone-in names (GetMogHouseModelID),
# each with a town it is entered from
MOG_ROOMS = {
    0x100: 245,  # Jeuno
    0x101: 231,  # San d'Oria, for one of another nation
    0x121: 231,  # San d'Oria, for its own
    0x102: 234,  # Bastok, as San d'Oria's
    0x122: 234,
    0x120: 238,  # Windurst, as San d'Oria's
    0x123: 238,
    0x124: 256,  # Adoulin
    214: 50,  # Aht Urhgan Whitegate
    745: 80,  # Southern San d'Oria [S]
    199: 87,  # Bastok Markets [S]
    219: 94,  # Windurst Waters [S]
    0x267: 231,  # upstairs, in each of its four styles
    0x268: 231,
    0x269: 231,
    0x26A: 231,
}
# The viewer reads a pack whole into 48 MB of linear memory.
PACK_LIMIT = 40 << 20
ARRIVE_TIMEOUT = 90
DUMP_TIMEOUT = 120
RESTARTS = 3
# seconds between starting each copy of the game, so they do not all
# load at once
STAGGER = 10


def parse_zones(spec, out):
    """The zone numbers spec names, in order, without repeats."""
    spec = (spec or 'missing').strip().lower()
    if spec == 'mog':
        return []
    if spec in ('all', 'missing'):
        zones = ALL_ZONES
        if spec == 'missing':
            zones = [z for z in zones if not os.path.exists(pack_path(out, z))]
        return zones
    if spec == 'towns':
        return TOWNS
    zones = []
    for part in spec.replace(' ', ',').split(','):
        if not part:
            continue
        lo, _, hi = part.partition('-')
        for z in range(int(lo), int(hi or lo) + 1):
            if z not in zones:
                zones.append(z)
    return zones


def parse_rooms(spec, out):
    """The Mog House rooms spec takes."""
    spec = (spec or 'missing').strip().lower()
    if spec not in ('all', 'missing', 'towns', 'mog'):
        return []
    return [r for r in MOG_ROOMS
            if spec != 'missing' or not os.path.exists(room_path(out, r))]


def dump_path(dumps, place):
    room, n = place
    return os.path.join(dumps, f"{'mh' if room else 'zone'}{n}.xizd")


def pack_path(out, zone):
    return os.path.join(out, f'z{zone}.xz3')


def room_path(out, room):
    return os.path.join(out, f'mh{room}.xz3')


def place_name(place):
    """A zone's or a room's name, for what is said."""
    room, n = place
    return f'Mog House room {n}' if room else f'zone {n}'


def say(text):
    print('  ' + text, flush=True)


def progress(done, total, detail=''):
    """A bar in the form tools/setup_3ds_gui.py reads."""
    width = 30
    fill = int(done / max(total, 1) * width)
    pct = done * 100 // max(total, 1)
    print(f"  [{'#' * fill}{'.' * (width - fill)}] {pct:3d}%  {detail}",
          flush=True)


def free_address(k):
    """Window k's loopback address: 127.0.0.(10 + k), or one 16 on.

    Another static server may hold the zone port on the first choice.
    The server's TCP ports would bind anyway (SO_REUSEADDR), so this
    tries the UDP one, as the server binds it.
    """
    for last in range(10 + k, 255, 16):
        ip = f'127.0.0.{last}'
        with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as s:
            try:
                s.bind((ip, ZONE_PORT))
                return ip
            except OSError:
                pass
    raise SystemExit(f'window {k + 1}: no free loopback address')


class Session:
    """Copy k's static server and host64, signed in and in a zone."""

    def __init__(self, a, first_zone, k=0):
        self.a = a
        self.server = self.client = self.ctl = None
        self.dumps = a.dumps if k == 0 else os.path.join(a.dumps, f'w{k}')
        ip = free_address(k)
        os.makedirs(self.dumps, exist_ok=True)
        log = os.path.join(self.dumps, 'server.log')
        with open(log, 'w', encoding='utf-8') as f:
            self.server = subprocess.Popen(
                [sys.executable, '-u',
                 os.path.join(HERE, 'replay', 'staticserver.py'),
                 '--huffman', a.huffman, '--zone', str(first_zone),
                 '--bind', ip, '--public-ip', ip],
                stdout=f, stderr=subprocess.STDOUT, cwd=ROOT)
        env = {'FFXI_ZONE_DUMP': self.dumps}
        if a.hidden:
            env['FFXI_HIDDEN'] = '1'
        if k:
            env['FFXI_PIPE_CACHE_READONLY'] = '1'
        try:
            replay.wait_server(self.server, log)
            data = os.path.join(self.dumps, 'data')
            # the game writes a character's files in its USER folder, which
            # an install in Program Files does not allow
            user = os.path.join(self.dumps, 'user')
            os.makedirs(data, exist_ok=True)
            os.makedirs(user, exist_ok=True)
            opts = SimpleNamespace(control_port=a.control_port + k,
                                   client=a.client, game=a.game,
                                   client_args=[])
            self.client, self.ctl = replay.launch(
                opts, data, os.path.join(self.dumps, 'client.log'),
                ['--server', ip, '--user', 'dump', '--pass', 'dump',
                 '--user-dir', user], env)
            replay.through_lobby(self.ctl)
        except BaseException:
            self.close()
            raise

    def alive(self):
        return (self.client.poll() is None and
                self.server.poll() is None)

    def zone(self):
        st = self.ctl('state') or {}
        return (st.get('zone') or {}).get('id')

    def go(self, zone):
        """Moves to zone; its arrival time, or None."""
        if self.zone() == zone:
            return time.time()
        self.ctl('chat_send', line=f'!zone {zone}')
        deadline = time.time() + ARRIVE_TIMEOUT
        while time.time() < deadline and self.alive():
            time.sleep(1)
            if self.zone() == zone:
                return time.time()
        return None

    def go_mog(self, room):
        """Into a Mog House room: when it was asked for."""
        asked = time.time()
        self.ctl('chat_send', line=f'!mog {room} {MOG_ROOMS[room]}')
        return asked

    def close(self):
        if self.ctl:
            try:
                self.ctl.close()
            except OSError:
                pass
        replay.stop(self.client)
        replay.stop(self.server)


def wait_dump(session, dumps, since):
    """The dump written after since, or None."""
    deadline = time.time() + DUMP_TIMEOUT
    while time.time() < deadline and session.alive():
        new = [p for p in glob.glob(os.path.join(dumps, 'zone_*.xizd'))
               if os.path.getmtime(p) > since]
        if new:
            path = max(new, key=os.path.getmtime)
            size = -1
            # the file is whole once its size stops changing
            while size != os.path.getsize(path):
                size = os.path.getsize(path)
                time.sleep(1)
            return path
        time.sleep(1)
    return None


def claim(a, path, place):
    """The dump at path, renamed for its zone or room before the next
    place's dump is looked for, so that no two places take one file."""
    keep = dump_path(a.dumps, place)
    os.replace(path, keep)
    return keep


def convert(a, keep, place):
    """The dump at keep turned into the zone's or room's pack: its size, or
    an error. A room has no doors to find."""
    room, n = place
    os.makedirs(a.out, exist_ok=True)
    out = room_path(a.out, n) if room else pack_path(a.out, n)
    doors = [] if room else ['--zone', str(n), '--game', a.game]
    r = subprocess.run([sys.executable, os.path.join(HERE, 'zone3ds.py'),
                        keep, out] + doors,
                       cwd=ROOT, capture_output=True, text=True,
                       check=False)
    if r.returncode:
        return 'zone3ds.py: ' + (r.stderr or r.stdout).strip()[-300:]
    return os.path.getsize(out)


def converters(windows):
    """Zones converted at once: about one for each window, up to half the
    cores and 8 (a converter takes up to about 1 GB of memory)."""
    return max(2, min(windows, (os.cpu_count() or 4) // 2, 8))


def dump(a, places):
    """Dumps and converts places, each (room, number): a zone's number, or
    with room a Mog House room's, with a.windows copies of the game.
    Returns (made, failed, too_big), their names."""
    made, failed, too_big = [], [], []
    todo = list(places)
    lock = threading.Lock()
    # each place counts twice on the bar: its dump, then its conversion
    done, total = [0, 0], (1 if a.no_packs else 2) * len(places)
    pool = concurrent.futures.ThreadPoolExecutor(converters(a.windows))
    jobs = {}

    def step(detail):
        with lock:
            if not a.no_packs:
                done[1] += 1
            progress(done[0] + done[1], total, detail)

    def converted(job):
        place = jobs[job]
        step(f'{place_name(place)} converted')

    def put_back(place):
        with lock:
            todo.insert(0, place)

    def worker(k):
        session, restarts = None, 0
        time.sleep(k * STAGGER)
        try:
            while True:
                with lock:
                    if not todo:
                        return
                    place = todo.pop(0)
                if session is None or not session.alive():
                    if session:
                        session.close()
                        session = None
                        restarts += 1
                    if restarts > RESTARTS:
                        say(f'window {k + 1}: the game stopped too often')
                        put_back(place)
                        return
                    try:
                        session = Session(a, MOG_ROOMS[place[1]] if place[0]
                                          else place[1], k)
                    except (SystemExit, OSError, RuntimeError) as e:
                        say(f'window {k + 1}: the game did not start: {e}')
                        restarts += 1
                        put_back(place)
                        continue
                name = place_name(place)
                with lock:
                    progress(done[0] + done[1], total, name)
                try:
                    if place[0]:
                        arrived = session.go_mog(place[1])
                    else:
                        arrived = session.go(place[1])
                    path = arrived and wait_dump(session, session.dumps,
                                                 arrived - 1)
                except (OSError, RuntimeError):
                    # its control port closed: the game stopped
                    put_back(place)
                    continue
                with lock:
                    done[0] += 1
                if not path:
                    say(f'{name}: no dump, skipped')
                    with lock:
                        failed.append(name)
                    step(name)
                    continue
                keep = claim(a, path, place)
                if a.no_packs:
                    with lock:
                        made.append(name)
                    step(f'{name} dumped')
                    continue
                with lock:
                    job = pool.submit(convert, a, keep, place)
                    jobs[job] = place
                job.add_done_callback(converted)
        finally:
            if session:
                session.close()

    threads = [threading.Thread(target=worker, args=(k,))
               for k in range(max(1, a.windows))]
    for t in threads:
        t.start()
    for t in threads:
        t.join()
    with lock:
        left = sum(not j.done() for j in jobs)
        if left:
            progress(done[0] + done[1], total,
                     f'converting the last {left}')
    pool.shutdown(wait=True)
    progress(total, total, 'done')
    failed += [place_name(p) for p in todo]
    for job, place in sorted(jobs.items(), key=lambda j: j[1]):
        name = place_name(place)
        try:
            result = job.result()
        except OSError as e:
            result = str(e)
        if isinstance(result, str):
            say(f'{name}: {result}')
            failed.append(name)
            continue
        made.append(name)
        if result > PACK_LIMIT:
            too_big.append(name)
    return made, failed, too_big


def main():
    ap = argparse.ArgumentParser(description=__doc__.split('\n', maxsplit=1)[0])
    ap.add_argument('--game', required=True)
    ap.add_argument('--client', required=True, help='host64.exe')
    ap.add_argument('--huffman', required=True,
                    help='a folder with compress.dat')
    ap.add_argument('--zones', default='missing')
    ap.add_argument('--redo', action='store_true')
    ap.add_argument('--out', default=os.path.join(ROOT, 'build', '3ds',
                                                  'xinet', 'zones'))
    ap.add_argument('--dumps', default=os.path.join(ROOT, 'build', '3ds',
                                                    'dumps'))
    ap.add_argument('--control-port', type=int, default=54310,
                    help="the first copy's; the others' follow it")
    ap.add_argument('--windows', type=int, default=1,
                    help='copies of the game at once (default 1)')
    ap.add_argument('--hidden', action='store_true',
                    help='show no game window')
    ap.add_argument('--no-packs', action='store_true',
                    help='keep the dumps, make no 3DS packs')
    a = ap.parse_args()
    a.dumps = os.path.abspath(a.dumps)
    a.client = os.path.abspath(a.client)
    if a.no_packs:
        spec = 'all' if a.zones == 'missing' else a.zones
        places = [(False, z) for z in parse_zones(spec, a.out)] + [
            (True, r) for r in parse_rooms(spec, a.out)]
        if not a.redo or a.zones == 'missing':
            places = [p for p in places
                      if not os.path.exists(dump_path(a.dumps, p))]
    else:
        places = [(False, z) for z in parse_zones(a.zones, a.out)] + [
            (True, r) for r in parse_rooms(a.zones, a.out)]
        if not a.redo:
            places = [p for p in places if not os.path.exists(
                room_path(a.out, p[1]) if p[0] else pack_path(a.out, p[1]))]
    zones = [n for room, n in places if not room]
    rooms = [n for room, n in places if room]
    if not places:
        say('every place asked for is done already')
        return
    say(f'{len(zones)} zones and {len(rooms)} Mog House rooms to dump, '
        f'about 15 seconds each, {max(1, a.windows)} at a time')
    made, failed, too_big = dump(a, places)
    if a.no_packs:
        say(f'{len(made)} dumps written in {a.dumps}')
    else:
        say(f'{len(made)} packs made in {a.out}')
    if failed:
        say(f"no {'dump' if a.no_packs else 'pack'} for " + ', '.join(failed))
    if too_big:
        say('too large for the 3DS to load (over 40 MB): ' +
            ', '.join(too_big))


if __name__ == '__main__':
    main()
