"""Records the game's effects from the PC client, for the 3DS and DS clients.

  py -3.12 tools/fxrecord.py --game <folder> --client <host64.exe>
                             --huffman <folder with compress.dat>
                             --out <recordings> [--spells <folder>]
                             [--kinds spells,ws,ja,dance,rune,melee]
                             [--only N[,N...]] [--windows N] [--hidden]
                             [--redo]

The spells', weapon skills', abilities' and melee hits' effects are drawn
by the game from its own effect scripts. The handheld clients cannot run
those, so the PC client (host64, FFXI_FXREC) draws each effect once and
its draws are kept:

  1. A static server (tools/replay/staticserver.py) runs inside this
     script, one for each window, on its own loopback address.
  2. host64 signs in to it and stands in Buburimu Peninsula (118), a
     monster ahead of the character.
  3. For each effect the recording starts (rec.go), the server sends the
     action, and the recording stops when the effect is over. The draws,
     their textures and the sounds the game played (se.txt) go into
     <out>/fx/<n>, melee hits into <out>/melee/<n>, with meta.json.
  4. With --spells, tools/fxrec3ds.py turns them into <folder>/spells:
     <n>.rfx and sounds.bin, which tools/vfx_nds.py reads.

The numbers are those the clients look effects up by: a spell's animation
as it is, 30000 + a weapon skill's (category 3), 31000 + an ability's (6),
34000 + a dance's (14), 35000 + a ward's (15), and 20000 + a weapon's
battle kind times 2 for a melee hit, plus 1 for a critical hit. Every
animation number is tried. One the game has no effect for gives an empty
recording, which is not kept: its number goes into <out>/empty.txt.

A number with a recording, or in empty.txt, is not recorded again without
--redo, so an interrupted run goes on where it stopped. The recordings are made from
your own game files. Keep them on your own PC and console.
"""

import argparse
import concurrent.futures
import glob
import json
import os
import shutil
import socket
import subprocess
import sys
import threading
import time
from types import SimpleNamespace

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)
sys.path.insert(0, HERE)
sys.path.insert(0, os.path.join(HERE, 'replay'))
# pylint: disable=wrong-import-position
import gear3ds  # noqa: E402
import replay  # noqa: E402
import staticserver as ss  # noqa: E402
import xifiles  # noqa: E402
# pylint: enable=wrong-import-position

ZONE = 118
SPELL_LAST, WS_LAST, JA_LAST, DANCE_LAST, RUNE_LAST = 1100, 260, 350, 40, 10
KINDS = {  # kind: (category, first number, animations)
    'spells': (4, 0, range(1, SPELL_LAST + 1)),
    'ws': (3, 30000, range(1, WS_LAST + 1)),
    'ja': (6, 31000, range(1, JA_LAST + 1)),
    'dance': (14, 34000, range(0, DANCE_LAST + 1)),
    'rune': (15, 35000, range(0, RUNE_LAST + 1)),
}
MELEE = 20000
HIT, CRITICAL = 1, 67
# How far ahead of the character the monster stands: a spell's parts on
# the caster and on the target apart, a melee hit within reach
AHEAD, MELEE_AHEAD = 8.0, 2.5
BEFORE, AFTER = 1.0, 7.0
# A melee recording sometimes misses the swing: the largest of these
# tries is kept
MELEE_TRIES = 2
# seconds the character takes to draw its weapon when it engages
ENGAGE = 3.0
SETTLE = 20  # seconds for the zone to load before the first recording
RESTARTS = 3
STAGGER = 10


def say(text):
    print('  ' + text, flush=True)


def progress(done, total, detail=''):
    """A bar in the form the setup windows read."""
    width = 30
    fill = int(done / max(total, 1) * width)
    pct = done * 100 // max(total, 1)
    print(f"  [{'#' * fill}{'.' * (width - fill)}] {pct:3d}%  {detail}",
          flush=True)


def melee_models(game, image, race):
    """One main hand model of each battle kind: kind -> model."""
    files, client = xifiles.Files(game), xifiles.Client(image)
    models = {}
    for model, kind in enumerate(gear3ds.battle_kinds(files, client, race)):
        models.setdefault(kind, model)
    return models


def jobs_for(kinds, models):
    """The effects to record, in order: (number, folder, category,
    animation, message, main hand model)."""
    jobs = []
    for name in kinds:
        if name == 'melee':
            continue
        category, base, anims = KINDS[name]
        jobs += [(base + n, 'fx', category, n, None, None) for n in anims]
    if 'melee' in kinds:
        for kind, model in sorted(models.items()):
            for crit, message in enumerate((HIT, CRITICAL)):
                jobs.append((MELEE + kind * 2 + crit, 'melee', 1, 0,
                             message, model))
    return jobs


def empties(out):
    """The numbers that gave an empty recording before."""
    try:
        with open(os.path.join(out, 'empty.txt'), encoding='utf-8') as f:
            return {int(v) for v in f.read().split() if v.isdigit()}
    except OSError:
        return set()


def recorded(out, job, empty):
    return job[0] in empty or os.path.exists(
        os.path.join(out, job[1], str(job[0]), 'meta.json'))


def serve(a, ip):
    """A static server on ip, in this process. It outlives the games that
    sign in to it."""
    args = argparse.Namespace(
        huffman=a.huffman, config=None, sql=None, name=None, zone=None,
        pos=None, hour=12, motd='recording effects', bind=ip, public_ip=ip,
        session_hash='5354415449435345535349304e000001', auth_port=54231,
        data_port=54230, view_port=54001, zone_port=54230)
    char = dict(ss.DEFAULT_CHAR)
    char['zone'], char['pos'] = ZONE, None
    srv = ss.Server(args, char, ss.Zones(None), ss.Huffman(args.huffman))
    ctx = ss.tls_context()
    if ctx:
        ss.tcp_listener(args.bind, args.auth_port, srv.serve_auth, ctx)
    ss.tcp_listener(args.bind, args.data_port, srv.serve_data)
    ss.tcp_listener(args.bind, args.view_port, srv.serve_view)
    udp = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    udp.bind((args.bind, args.zone_port))

    def zone():
        while True:
            try:
                srv.serve_zone(udp)
            except ConnectionResetError:
                pass
    threading.Thread(target=zone, daemon=True).start()
    return srv


class Window:
    """Window k: a host64 signed in to the static server srv."""

    def __init__(self, a, k, srv):
        self.a = a
        self.ip = srv.args.bind
        self.dir = os.path.join(a.out, 'work', f'w{k}')
        self.live = os.path.join(self.dir, 'live')
        os.makedirs(self.live, exist_ok=True)
        self.client = self.ctl = None
        self.target = None  # where the monster stands
        self.srv = srv
        srv.sessions.clear()
        srv.by_char.clear()
        self.main = srv.char['main']
        env = {'FFXI_FXREC': self.live}
        if a.hidden:
            env['FFXI_HIDDEN'] = '1'
        if k:
            env['FFXI_PIPE_CACHE_READONLY'] = '1'
        data = os.path.join(self.dir, 'data')
        # the game writes a character's files in its USER folder, which an
        # install in Program Files does not allow
        user = os.path.join(self.dir, 'user')
        os.makedirs(data, exist_ok=True)
        os.makedirs(user, exist_ok=True)
        opts = SimpleNamespace(control_port=a.control_port + k,
                               client=a.client, game=a.game, client_args=[])
        try:
            self.client, self.ctl = replay.launch(
                opts, data, os.path.join(self.dir, 'client.log'),
                ['--server', self.ip, '--user', 'rec', '--pass', 'rec',
                 '--user-dir', user], env)
            replay.through_lobby(self.ctl)
            deadline = time.time() + 90
            while not self.session() and time.time() < deadline:
                time.sleep(1)
            if not self.session():
                raise RuntimeError('never came into the zone')
            time.sleep(SETTLE)
        except BaseException:
            self.close()
            raise

    def session(self):
        for s in list(self.srv.sessions.values()):
            if getattr(s, 'zone', None) == ZONE:
                return s
        return None

    def alive(self):
        return self.client.poll() is None

    def place_target(self, ahead):
        """The monster ahead of the character: its place as the game
        stands it, on the ground."""
        s = self.session()
        x, y, z, _ = s.pos
        if self.target and self.target[0] == ahead:
            return self.target[1]
        s.command(['fxtarget', str(x + ahead), str(y), str(z)])
        time.sleep(2)
        height = y
        for e in self.ctl('entities', radius=30) or []:
            p = e.get('position') or {}
            if abs(p.get('x', 0) - (x + ahead)) < 0.1 and \
                    abs(p.get('y', 0) - z) < 0.1:
                height = p['z']
        self.target = (ahead, [x + ahead, height, z])
        return self.target[1]

    def record(self, job):
        """One recording into the job's folder: rec.bin's size, 0 for
        none."""
        number, folder, category, anim, message, model = job
        s = self.session()
        target = self.place_target(MELEE_AHEAD if category == 1 else AHEAD)
        if model is not None and model != self.main:
            s.command(['main', str(model)])
            self.main = model
            time.sleep(3)  # the weapon's files load
        # a melee round is drawn only while the character fights. A weapon
        # skill or an ability is recorded idle: engaged, the game crashes
        # soon after one with a sword.
        if s.status != (ss.ENGAGED if category == 1 else 0):
            s.set_status(ss.ENGAGED if category == 1 else 0)
            time.sleep(ENGAGE)
        for old in glob.glob(os.path.join(self.live, '*')):
            os.remove(old)
        go = os.path.join(self.live, 'rec.go')
        open(go, 'w', encoding='utf-8').close()
        time.sleep(BEFORE)
        if category == 4:
            s.command(['cast', '1', str(anim)])
            cast = s.srv.char.get('cast_seconds') or s.CAST_SECONDS
        else:
            s.command(['act', str(category), str(anim)] +
                      ([str(message)] if message else []))
            cast = 0.0
        time.sleep(cast + AFTER)
        os.remove(go)
        time.sleep(1.0)  # the recording closes
        rec = os.path.join(self.live, 'rec.bin')
        size = os.path.getsize(rec) if os.path.exists(rec) else 0
        # the recorder writes the textures drawn after its first frames:
        # with none, the game drew no effect
        if not glob.glob(os.path.join(self.live, 'tex_*.bin')):
            return 0
        dst = os.path.join(self.a.out, folder, str(number))
        if os.path.isdir(dst):
            shutil.rmtree(dst)
        os.makedirs(dst)
        for f in glob.glob(os.path.join(self.live, '*')):
            shutil.move(f, os.path.join(dst, os.path.basename(f)))
        with open(os.path.join(dst, 'meta.json'), 'w',
                  encoding='utf-8') as f:
            json.dump({'spell': anim, 'pos': list(s.pos), 'before': BEFORE,
                       'cast': cast, 'target_pos': target}, f)
        return size

    def close(self):
        if self.ctl:
            try:
                self.ctl('chat_send', line='/logout')
                self.ctl.close()
            except (OSError, RuntimeError):
                pass
        replay.stop(self.client)


def log_to(path):
    """The servers' log, all windows', into one file."""
    f = open(path, 'a', encoding='utf-8')  # pylint: disable=consider-using-with
    lock = threading.Lock()

    def log(tag, msg):
        with lock:
            f.write(f'{time.strftime("%H:%M:%S")} [{tag}] {msg}\n')
            f.flush()
    return log


def run(a, jobs):
    """Records jobs with a.windows copies of the game: how many were kept,
    and the numbers that stopped a game."""
    todo = list(jobs)
    lock = threading.Lock()
    kept, failed, done = [0], [], [0]

    def worker(k):
        window, restarts = None, 0
        time.sleep(k * STAGGER)
        try:
            srv = serve(a, f'127.0.0.{20 + k}')
        except OSError as e:
            say(f'window {k + 1}: no server: {e}')
            return
        try:
            while True:
                with lock:
                    if not todo:
                        return
                    job = todo.pop(0)
                    done[0] += 1
                    progress(done[0] - 1, len(jobs), f'effect {job[0]}')
                if window is None or not window.alive():
                    if window:
                        window.close()
                        window = None
                        restarts += 1
                    if restarts > RESTARTS:
                        say(f'window {k + 1}: the game stopped too often')
                        with lock:
                            todo.insert(0, job)
                            done[0] -= 1
                        return
                    try:
                        window = Window(a, k, srv)
                    except (SystemExit, OSError, RuntimeError) as e:
                        say(f'window {k + 1}: the game did not start: {e}')
                        restarts += 1
                        with lock:
                            todo.insert(0, job)
                            done[0] -= 1
                        continue
                try:
                    tries = MELEE_TRIES if job[1] == 'melee' else 1
                    best = 0
                    for _ in range(tries):
                        best = max(best, window.record(job))
                except (OSError, RuntimeError):
                    best = 0
                if not window.alive():
                    with lock:
                        failed.append(job[0])
                    continue
                with lock:
                    if best:
                        kept[0] += 1
                    else:
                        with open(os.path.join(a.out, 'empty.txt'), 'a',
                                  encoding='utf-8') as f:
                            f.write(f'{job[0]}\n')
        finally:
            if window:
                window.close()

    threads = [threading.Thread(target=worker, args=(k,))
               for k in range(max(1, a.windows))]
    for t in threads:
        t.start()
    for t in threads:
        t.join()
    progress(len(jobs), len(jobs), 'recorded')
    return kept[0], failed + [j[0] for j in todo]


def convert(a):
    """The recordings turned into a.spells/spells: rfx files and
    sounds.bin."""
    tool = os.path.join(HERE, 'fxrec3ds.py')
    out = os.path.dirname(os.path.abspath(a.spells)) \
        if os.path.basename(a.spells) == 'spells' else a.spells
    fx, melee = os.path.join(a.out, 'fx'), os.path.join(a.out, 'melee')
    if not os.path.isdir(fx) and not os.path.isdir(melee):
        say('no recordings to make effects from')
        return
    steps = []
    if os.path.isdir(fx):
        steps.append([fx, '--out', out])
    if os.path.isdir(melee):
        steps.append([melee, '--out', out, '--melee'])
    steps.append([fx, '--out', out, '--sounds'] +
                 [d for d in (fx, melee) if os.path.isdir(d)])
    with concurrent.futures.ThreadPoolExecutor(2) as pool:
        runs = [pool.submit(subprocess.run, [sys.executable, tool] + s,
                            capture_output=True, text=True, check=False)
                for s in steps[:-1]]
        for r in runs:
            r = r.result()
            if r.returncode:
                raise SystemExit('fxrec3ds.py: ' + r.stderr.strip()[-300:])
    r = subprocess.run([sys.executable, tool] + steps[-1],
                       capture_output=True, text=True, check=False)
    if r.returncode:
        raise SystemExit('fxrec3ds.py: ' + r.stderr.strip()[-300:])
    say(r.stdout.strip().splitlines()[-1] if r.stdout.strip() else
        'no sounds')
    rfx = glob.glob(os.path.join(out, 'spells', '*.rfx'))
    say(f'{len(rfx)} effects in {os.path.join(out, "spells")}')


def main():
    ap = argparse.ArgumentParser(
        description=__doc__.split('\n', maxsplit=1)[0])
    ap.add_argument('--game', required=True)
    ap.add_argument('--client', required=True, help='host64.exe')
    ap.add_argument('--image', default=xifiles.IMAGE,
                    help='the unpacked FFXiMain.dll, for the weapons')
    ap.add_argument('--huffman', required=True,
                    help='a folder with compress.dat')
    ap.add_argument('--out', required=True,
                    help='the recordings: fx/ and melee/ in it')
    ap.add_argument('--spells',
                    help='the folder whose spells/ the effects are made in')
    ap.add_argument('--kinds', default='spells,ws,ja,dance,rune,melee')
    ap.add_argument('--only', help='these numbers alone, as 1,30016,20002')
    ap.add_argument('--redo', action='store_true')
    ap.add_argument('--control-port', type=int, default=54340,
                    help="the first window's; the others' follow it")
    ap.add_argument('--windows', type=int, default=1)
    ap.add_argument('--hidden', action='store_true',
                    help='show no game window')
    ap.add_argument('--convert-only', action='store_true',
                    help='only turn the recordings there into --spells')
    a = ap.parse_args()
    a.out = os.path.abspath(a.out)
    a.client = os.path.abspath(a.client)
    if a.convert_only:
        if not a.spells:
            ap.error('--convert-only needs --spells')
        convert(a)
        return
    kinds = [k.strip() for k in a.kinds.split(',') if k.strip()]
    for k in kinds:
        if k not in KINDS and k != 'melee':
            ap.error(f'--kinds: no kind {k}')
    models = melee_models(a.game, a.image, ss.DEFAULT_CHAR['race']) \
        if 'melee' in kinds else {}
    jobs = jobs_for(kinds, models)
    if a.only:
        only = {int(v) for v in a.only.split(',') if v.strip()}
        jobs = [j for j in jobs if j[0] in only]
    if not a.redo:
        empty = empties(a.out)
        jobs = [j for j in jobs if not recorded(a.out, j, empty)]
    elif not a.only and os.path.exists(os.path.join(a.out, 'empty.txt')):
        os.remove(os.path.join(a.out, 'empty.txt'))
    os.makedirs(os.path.join(a.out, 'work'), exist_ok=True)
    ss.log = log_to(os.path.join(a.out, 'work', 'server.log'))
    if jobs:
        say(f'{len(jobs)} effects to record, about 10 seconds each, '
            f'{max(1, a.windows)} at a time')
        kept, failed = run(a, jobs)
        say(f'{kept} recordings kept in {a.out}')
        if failed:
            say('the game stopped on ' +
                ', '.join(str(n) for n in sorted(failed)[:40]))
    else:
        say('every effect asked for has a recording')
    if a.spells:
        convert(a)


if __name__ == '__main__':
    main()
