"""Records the game's effects from the PC client, for the 3DS and DS clients.

  py -3.12 tools/fxrecord.py --game <folder> --client <host64.exe>
                             --huffman <folder with compress.dat>
                             --out <recordings> [--spells <folder>]
                             [--kinds spells,actions,melee]
                             [--only N[,N...]] [--windows N] [--hidden]
                             [--redo] [--slim] [--dats <folder>]...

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
     An effect that draws on the targets after its first is recorded
     again with a second monster, into <n>/two.
  4. With --spells, tools/fxrec3ds.py turns them into <folder>/spells:
     <n>.rfx and sounds.bin. Each is made as its recording ends. --slim
     then deletes the recording's draws and textures (about 3 MB each)
     and keeps its meta.json and se.txt.

The numbers are those the clients look effects up by: a spell's animation
as it is, 30000 + a weapon skill's (category 3), 31000 + an ability's (6),
32000 + an added effect's, 33000 + a ranged attack's, 34000 + a dance's
(14), 35000 + a ward's (15), 36000 a trust's arrival, and 20000 + a
weapon's battle kind times 2 for a melee hit, plus 1 for a critical hit.
tools/fxactions.txt lists them. Each is sent with its own id, message and
weapon: some abilities draw only a part of their effect without.

One that draws nothing gives an empty recording, which is not kept: its
number goes into <out>/empty.txt. A number with a recording, or in
empty.txt, is not recorded again without --redo, so an interrupted run
goes on where it stopped.

The recordings are made from your own game files. Keep them on your own
PC and console.
"""

import argparse
import concurrent.futures
import glob
import json
import os
import shutil
import socket
import struct
import subprocess
import sys
import tempfile
import threading
import time
import typing
from types import SimpleNamespace

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)
sys.path.insert(0, HERE)
sys.path.insert(0, os.path.join(HERE, 'replay'))
# pylint: disable=wrong-import-position
import fxrec3ds  # noqa: E402
import gear3ds  # noqa: E402
import replay  # noqa: E402
import staticserver as ss  # noqa: E402
import xifiles  # noqa: E402
# pylint: enable=wrong-import-position

ZONE = 118
ACTIONS = os.path.join(HERE, 'fxactions.txt')
KINDS = ('spells', 'actions', 'melee')
MELEE = 20000
HIT, CRITICAL = 1, 67
# How far ahead of the character the monster stands: a spell's parts on
# the caster and on the target apart, a melee hit within reach
AHEAD, MELEE_AHEAD = 8.0, 2.5
# Where the second monster stands, seen from the first: farther from both
# the first and the caster than an effect on one reaches
SECOND = (12.0, 10.0)
# The recording with two targets, in a recording's folder
TWO = 'two'
BEFORE, AFTER = 1.0, 7.0
# The recorder takes what a recording's first frames draw for the zone's own
# (FXR_BEFORE in d3d8.c), so the action waits for this many.
ZONE_FRAMES = 32
# A recording goes on for up to LONGER seconds until nothing was drawn for
# QUIET: an effect that starts late is whole, and its end is not taken for
# the zone's by the next recording.
QUIET, LONGER = 0.7, 6.0
# A frame that took longer than SLOW_FRAME seconds held the effect up, and a
# spell or a shot that starts more than ON_TIME after its action was sent is
# late. With more than HELD_UP seconds of both it is recorded once more.
SLOW_FRAME, ON_TIME, HELD_UP = 0.05, 1.0, 0.3
# Around dusk and dawn the zone draws a soft glow that many spells share, and
# the recorder would take theirs for the zone's. The game reads the clock only
# as it signs in, so a window signs in again after DAYLIGHT seconds.
MORNING = 8
DAYLIGHT = 9 * ss.VANA_HOUR
# A melee recording sometimes misses the swing or the hit's flash: the
# largest of these tries is kept
MELEE_TRIES = 3
# seconds the character takes to draw its weapon when it engages
ENGAGE = 3.0
SETTLE = 20  # seconds for the zone to load before the first recording
RESTARTS = 3
# The game stops drawing effects after about 15 weapon skills and
# abilities: it starts again after this many
GAME_ACTIONS = 6
# A trust's arrival, its effect as it comes
ARRIVAL = 36000
# A ranged attack's start and its shot: the arguments a server sends
# a rec.bin's parts (d3d8.c)
FRAME_BYTES, DRAW_BYTES, TRIANGLE_BYTES = 140, 48, 72
SHOT_START, SHOT = 0x676C6163, 0x676C6873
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


class Job(typing.NamedTuple):
    """An effect to record: tools/fxactions.txt's columns. main None
    keeps the weapon in hand."""
    number: int
    category: int
    argument: int
    animation: int
    message: int
    value: int
    itself: int = 0
    others: int = 0
    main: int | None = None
    ranged: int = 0
    added: int = 0

    @property
    def later(self):
        """Whether it draws something on the targets after its first."""
        return bool(self.others and not self.itself)

    @property
    def folder(self):
        return 'melee' if MELEE <= self.number < 30000 else 'fx'


def listed():
    """tools/fxactions.txt: the spells' animations, those that draw on
    later targets too, and the actions."""
    spells, later, actions = [], [], []
    with open(ACTIONS, encoding='utf-8') as f:
        for line in f:
            words = line.split('#')[0].split()
            if words[:1] in (['spells'], ['later']):
                into = spells if words[0] == 'spells' else later
                for run_of in words[1:]:
                    first, _, last = run_of.partition('-')
                    into += range(int(first), int(last or first) + 1)
            elif words:
                actions.append(Job(*(int(w) for w in words)))
    return spells, set(later), actions


def jobs_for(kinds, models):
    """The effects to record, those of one weapon together."""
    spells, later, actions = listed()
    jobs = []
    if 'spells' in kinds:
        jobs += [Job(n, 4, 1, n, 0, 0, others=int(n in later))
                 for n in spells]
    if 'actions' in kinds:
        jobs += sorted(actions, key=lambda j: (j.category == 1, j.main,
                                               j.ranged, j.number))
    if 'melee' in kinds:
        for kind, model in sorted(models.items()):
            for crit, message in enumerate((HIT, CRITICAL)):
                jobs.append(Job(MELEE + kind * 2 + crit, 1, 0, 0, message,
                                20, main=model))
    return jobs


def empties(out):
    """The numbers that gave an empty recording before."""
    try:
        with open(os.path.join(out, 'empty.txt'), encoding='utf-8') as f:
            return {int(v) for v in f.read().split() if v.isdigit()}
    except OSError:
        return set()


def rfx_path(a, job):
    return os.path.join(spells_folder(a), f'{job.number}.rfx')


def spells_folder(a):
    """Where a.spells's effects go: itself when it is named spells."""
    folder = os.path.abspath(a.spells)
    return folder if os.path.basename(folder) == 'spells' \
        else os.path.join(folder, 'spells')


def recorded(a, job, empty):
    """Whether a job needs no recording: it drew nothing before, or its
    recording is there, or the effect made from it when --slim deleted
    the draws."""
    if job.number in empty:
        return True
    folder = os.path.join(a.out, job.folder, str(job.number))
    if job.later and not os.path.exists(
            os.path.join(folder, TWO, 'meta.json')):
        return False
    return os.path.exists(os.path.join(folder, 'meta.json')) and (
        os.path.exists(os.path.join(folder, 'rec.bin')) or
        bool(a.spells) and os.path.exists(rfx_path(a, job)))


def unlocked(action, *paths, seconds=5.0):
    """Does action on files the game or a virus scanner may have open for
    a moment."""
    deadline = time.time() + seconds
    while True:
        try:
            action(*paths)
            return
        except PermissionError:
            if time.time() > deadline:
                raise
            time.sleep(0.05)


def make_effect(folder, dst, melee, slim):
    """One recording made into the effect dst, then slimmed. Runs in a
    process of its own."""
    if fxrec3ds.convert_one((folder, dst, False, melee)) and slim:
        for f in glob.glob(os.path.join(folder, '**', '*.bin'),
                           recursive=True):
            os.remove(f)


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


class Follower:
    """Reads a rec.bin's frames while the game writes it."""

    def __init__(self, path):
        self.path = path
        self.at = 0
        self.frames = []  # [seconds, where it starts, whether it draws]

    def read(self):
        """Takes in the frames written since the last call."""
        try:
            size = os.path.getsize(self.path)
            f = open(self.path, 'rb')
        except OSError:
            return
        with f:
            while True:
                f.seek(self.at)
                head = f.read(FRAME_BYTES)
                if head[:4] == b'FRAM':
                    step = FRAME_BYTES
                elif head[:4] == b'DRAW' and len(head) >= DRAW_BYTES:
                    step = DRAW_BYTES + TRIANGLE_BYTES * struct.unpack_from(
                        '<I', head, DRAW_BYTES - 4)[0]
                else:
                    return
                if self.at + step > size:
                    return
                if step == FRAME_BYTES and head[:4] == b'FRAM':
                    ms = struct.unpack_from('<I', head, 8)[0]
                    self.frames.append([ms / 1000.0, self.at, False])
                else:
                    self.frames[-1][2] = True
                self.at += step

    def wait(self, done, seconds):
        """Reads on until done() or for so many seconds."""
        deadline = time.time() + seconds
        while time.time() < deadline:
            self.read()
            if done():
                return
            time.sleep(0.1)

    def quiet(self):
        """Whether the last QUIET seconds drew nothing."""
        drawn = [when for when, _, draws in self.frames if draws]
        return not drawn or self.frames[-1][0] - drawn[-1] >= QUIET

    def held_up(self):
        """The seconds lost to slow frames."""
        times = [when for when, _, _ in self.frames]
        return sum(max(0.0, b - a - SLOW_FRAME)
                   for a, b in zip(times, times[1:]))

    def late(self, sent):
        """The seconds past ON_TIME until the first draw after sent."""
        first = next((when for when, _, draws in self.frames
                      if draws and when >= sent), sent)
        return max(0.0, first - sent - ON_TIME)

    def cut(self, lands):
        """Ends the file AFTER seconds from the first draw after lands, for
        an effect that never goes quiet."""
        first = next((when for when, _, draws in self.frames
                      if draws and when >= lands), lands)
        for when, at, _ in self.frames:
            if when > first + AFTER:
                os.truncate(self.path, at)
                return


class Window:
    """Window k: a host64 signed in to the static server srv."""

    def __init__(self, a, k, srv):
        self.a = a
        self.ip = srv.args.bind
        self.dir = os.path.join(a.out, 'work', f'w{k}')
        os.makedirs(self.dir, exist_ok=True)
        # new for each game: a rec.go left by one that stopped would start
        # a recording at once
        self.live = tempfile.mkdtemp(prefix='live', dir=self.dir)
        self.client = self.ctl = None
        self.target = self.second = None  # where the monsters stand
        self.srv = srv
        srv.sessions.clear()
        srv.by_char.clear()
        srv.clock = ss.vana_offset(MORNING)
        self.opened = time.time()
        self.kept = None  # the rank of the recording kept: see take()
        self.actions = 0  # weapon skills and abilities drawn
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
                               client=a.client, game=a.game,
                               client_args=[x for d in a.dats
                                            for x in ('--dats', d)])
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

    def spent(self):
        """Whether the next recording needs a new game."""
        return self.actions >= GAME_ACTIONS or \
            time.time() - self.opened > DAYLIGHT

    def place_target(self, ahead):
        """The monster ahead of the character: its place as the game
        stands it, on the ground."""
        s = self.session()
        x, y, z, _ = s.pos
        if self.target and self.target[0] == ahead:
            return self.target[1]
        s.command(['fxtarget', str(x + ahead), str(y), str(z)])
        time.sleep(2)
        self.target = (ahead, self.stands(x + ahead, y, z))
        x, z = x + ahead + SECOND[0], z + SECOND[1]
        s.queue.append(ss.npc_packet(ss.FX_TARGET_INDEX + 1, 280, (x, y, z),
                                     name='Second', monster=True))
        time.sleep(2)
        self.second = self.stands(x, y, z)
        return self.target[1]

    def stands(self, x, y, z):
        """Where the game stands the entity sent to x, y, z."""
        for e in self.ctl('entities', radius=30) or []:
            p = e.get('position') or {}
            if abs(p.get('x', 0) - x) < 0.1 and abs(p.get('y', 0) - z) < 0.1:
                y = p['z']
        return [x, y, z]

    def hold(self, job):
        """The job's weapons in hand."""
        char = self.srv.char
        weapons = (char['main'] if job.main is None else job.main,
                   job.ranged)
        if weapons != (char['main'], char['ranged']):
            char['main'], char['ranged'] = weapons
            s = self.session()
            s.queue += [s.char_update(), s.grap_list()]
            time.sleep(4)  # the weapons' files load

    def act(self, s, job, two):
        """The job's action sent. One used on oneself that reaches others
        too has the monster as its second target. two: the second monster
        is hit too."""
        me = self.srv.char['char_id']
        target = me if job.itself else s.fx_target
        added = (job.added, 0, 20, 163) if job.added else None
        if job.number == ARRIVAL:
            s.queue.append(s.summoned_trust(job.argument))
        elif two or job.itself and job.others:
            result = [(job.animation, job.message, job.value, None, None)]
            s.queue.append(ss.multi_action_packet(
                me, job.category, job.argument,
                [(target, result),
                 (s.fx_target + two, result)]))
        else:
            s.queue.append(ss.action_packet(
                me, job.category,
                SHOT if job.category == 2 else job.argument, target,
                job.animation, job.message, job.value, added=added))

    def record(self, job):
        """The job's recording, and the one with two targets when it
        draws on later ones: rec.bin's size, 0 for none."""
        folder = os.path.join(self.a.out, job.folder, str(job.number))
        size = self.keep(job, folder)
        if size and job.later:
            self.keep(job, os.path.join(folder, TWO), True)
        return size

    def keep(self, job, dst, two=False):
        """The best of a job's tries in dst: its size, 0 for none. Any but
        a melee hit has a second one only when the first was held up or
        late."""
        self.kept = None
        if job.category == 1:
            return max(self.take(job, dst, two) for _ in range(MELEE_TRIES))
        size = self.take(job, dst, two)
        if size and self.kept > HELD_UP and self.actions < GAME_ACTIONS:
            self.take(job, dst, two)
        return size

    def take(self, job, dst, two=False):
        """One recording, into dst when it is better than the one there,
        the second monster hit too when two: its size, 0 for none."""
        s = self.session()
        target = self.place_target(MELEE_AHEAD if job.category == 1
                                   else AHEAD)
        self.hold(job)
        # a melee round is drawn only while the character fights. A weapon
        # skill or an ability is recorded idle: engaged, the game crashes
        # soon after one with a sword.
        status = ss.ENGAGED if job.category == 1 else 0
        if s.status != status:
            s.set_status(status)
            time.sleep(ENGAGE)
        if job.number == ARRIVAL:
            # the trust's own textures are drawn before the recording, so
            # that it keeps the arrival's alone
            s.queue.append(s.summoned_trust(job.argument))
            time.sleep(AFTER)
        for old in glob.glob(os.path.join(self.live, '*')):
            unlocked(os.remove, old)
        go = os.path.join(self.live, 'rec.go')
        open(go, 'w', encoding='utf-8').close()
        started = time.time()
        before, cast = BEFORE, 0.0
        if job.category == 2:  # its shot is drawn from the aim on
            s.queue.append(ss.action_packet(
                self.srv.char['char_id'], 12, SHOT_START, s.fx_target, 0, 0,
                0))
            before = 0.0
        rec = os.path.join(self.live, 'rec.bin')
        follow = Follower(rec)
        time.sleep(BEFORE)
        follow.wait(lambda: len(follow.frames) >= ZONE_FRAMES, LONGER)
        if before:
            before = time.time() - started
        sent = time.time() - started
        if job.category == 4:
            s.cast(job.argument, job.animation, s.fx_target,
                   [s.fx_target + 1] if two else [])
            cast = s.srv.char.get('cast_seconds') or s.CAST_SECONDS
        else:
            self.act(s, job, two)
            self.actions += 1
        time.sleep(cast + AFTER)
        follow.wait(follow.quiet, LONGER)
        unlocked(os.remove, go)
        time.sleep(1.0)  # the recording closes
        follow.read()
        size = os.path.getsize(rec) if os.path.exists(rec) else 0
        # the recorder writes the textures drawn after its first frames:
        # with none, the game drew no effect
        if not glob.glob(os.path.join(self.live, 'tex_*.bin')):
            return 0
        if not follow.quiet():
            follow.cut(before + cast)
        size = os.path.getsize(rec)
        # the lower the better
        rank = -size if job.category == 1 else follow.held_up()
        if job.category in (2, 4):
            rank += follow.late(sent + cast)
        if self.kept is not None and rank >= self.kept:
            return size
        self.kept = rank
        if os.path.isdir(dst):
            shutil.rmtree(dst)
        os.makedirs(dst)
        for f in glob.glob(os.path.join(self.live, '*')):
            unlocked(os.replace, f,
                     os.path.join(dst, os.path.basename(f)))
        meta = {'spell': job.animation, 'pos': list(s.pos),
                'before': before, 'cast': cast, 'target_pos': target,
                'itself': job.itself, 'others': job.others}
        if two:
            meta['second_pos'] = self.second
        if job.number == ARRIVAL:
            x, y, z = s.pos[:3]
            meta['pos'] = self.stands(x + 1.5 + s.summoned % 3, y, z + 1.5)
            del meta['target_pos']
        with open(os.path.join(dst, 'meta.json'), 'w',
                  encoding='utf-8') as f:
            json.dump(meta, f)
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
            f.write(time.strftime('%H:%M:%S') + f' [{tag}] {msg}\n')
            f.flush()
    return log


class Run:
    """The jobs recorded with a.windows copies of the game."""

    def __init__(self, a, jobs):
        self.a = a
        self.todo = list(jobs)
        self.total = len(jobs)
        self.lock = threading.Lock()
        self.started = self.kept = 0
        self.failed = []  # the numbers that stopped a game twice
        self.retried = set()
        # the effects are made while the next ones are recorded
        self.pool = concurrent.futures.ProcessPoolExecutor(
            max(1, a.windows)) if a.spells else None
        self.making = []

    def next(self):
        """The next job, None when none is left."""
        with self.lock:
            if not self.todo:
                return None
            self.started += 1
            job = self.todo.pop(0)
            progress(self.started - 1, self.total, f'effect {job.number}')
            return job

    def back(self, job):
        with self.lock:
            self.todo.insert(0, job)
            self.started -= 1

    def again(self, job):
        """Whether a job that stopped a game is tried once more."""
        with self.lock:
            if job in self.retried:
                self.failed.append(job.number)
                return False
            self.retried.add(job)
            return True

    def note(self, job, size):
        """A job done: kept, or in empty.txt when it drew nothing."""
        with self.lock:
            if size:
                self.kept += 1
                if self.pool:
                    self.making.append(self.pool.submit(
                        make_effect, os.path.join(
                            self.a.out, job.folder, str(job.number)),
                        rfx_path(self.a, job), job.folder == 'melee',
                        self.a.slim))
                return
            with open(os.path.join(self.a.out, 'empty.txt'), 'a',
                      encoding='utf-8') as f:
                f.write(f'{job.number}\n')

    def window(self, k, srv):
        """A game signed in to srv, None when it starts no more."""
        for _ in range(RESTARTS):
            try:
                return Window(self.a, k, srv)
            except (SystemExit, OSError, RuntimeError) as e:
                say(f'window {k + 1}: the game did not start: {e}')
        return None

    def work(self, k):
        """Window k: records jobs until none is left."""
        time.sleep(k * STAGGER)
        try:
            srv = serve(self.a, f'127.0.0.{20 + k}')
        except OSError as e:
            say(f'window {k + 1}: no server: {e}')
            return
        window, stops = None, 0
        try:
            while stops <= RESTARTS:
                job = self.next()
                if job is None:
                    return
                if window and window.spent():
                    window.close()
                    window = None
                window = window or self.window(k, srv)
                if window is None:
                    self.back(job)
                    return
                size = self.attempt(window, job)
                if size == 0 and window.actions > 1:
                    # a game that stopped drawing looks the same
                    window.close()
                    window = self.window(k, srv)
                    size = self.attempt(window, job) if window else None
                if size is not None:
                    self.note(job, size)
                    stops = 0
                    continue
                if window:
                    window.close()
                    window = None
                stops += 1
                if self.again(job):
                    self.back(job)
            say(f'window {k + 1}: the game stopped too often')
        finally:
            if window:
                window.close()

    def attempt(self, window, job):
        """The job recorded: its size, 0 when it drew nothing, None when
        the recording failed."""
        try:
            size = window.record(job)
        except (OSError, RuntimeError) as e:
            say(f'effect {job.number}: {e}')
            return None
        return size if window.alive() else None

    def go(self):
        threads = [threading.Thread(target=self.work, args=(k,))
                   for k in range(max(1, self.a.windows))]
        for t in threads:
            t.start()
        for t in threads:
            t.join()
        if self.pool:
            progress(self.total, self.total, 'making the last effects')
            for made in self.making:
                made.result()
            self.pool.shutdown()
        progress(self.total, self.total, 'recorded')
        self.failed += [j.number for j in self.todo]


def convert(a):
    """The recordings turned into a.spells/spells: rfx files and
    sounds.bin."""
    tool = os.path.join(HERE, 'fxrec3ds.py')
    out = os.path.dirname(spells_folder(a))
    fx, melee = os.path.join(a.out, 'fx'), os.path.join(a.out, 'melee')
    if not os.path.isdir(fx) and not os.path.isdir(melee):
        say('no recordings to make effects from')
        return
    have = [d for d in (fx, melee) if os.path.isdir(d)]
    for d in have:
        subprocess.run([sys.executable, tool, d, '--out', out, '--keep'] +
                       (['--melee'] if d == melee else []), check=True,
                       stdout=subprocess.DEVNULL)
    subprocess.run([sys.executable, tool, have[0], '--out', out,
                    '--sounds'] + have, check=True)
    rfx = glob.glob(os.path.join(out, 'spells', '*.rfx'))
    say(f'{len(rfx)} effects in ' + os.path.join(out, 'spells'))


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
    ap.add_argument('--kinds', default=','.join(KINDS))
    ap.add_argument('--only', help='these numbers alone, as 1,30016,20002')
    ap.add_argument('--redo', action='store_true')
    ap.add_argument('--control-port', type=int, default=54340,
                    help="the first window's; the others' follow it")
    ap.add_argument('--windows', type=int, default=1)
    ap.add_argument('--hidden', action='store_true',
                    help='show no game window')
    ap.add_argument('--slim', action='store_true',
                    help='delete the draws of a recording once its effect '
                    'is made')
    ap.add_argument('--dats', action='append', default=[],
                    help="a server's own files, as host64's --dats")
    ap.add_argument('--convert-only', action='store_true',
                    help='only turn the recordings there into --spells')
    a = ap.parse_args()
    a.out = os.path.abspath(a.out)
    a.client = os.path.abspath(a.client)
    if a.slim and not a.spells:
        ap.error('--slim needs --spells')
    if a.convert_only:
        if not a.spells:
            ap.error('--convert-only needs --spells')
        convert(a)
        return
    kinds = [k.strip() for k in a.kinds.split(',') if k.strip()]
    for k in kinds:
        if k not in KINDS:
            ap.error(f'--kinds: no kind {k}')
    models = melee_models(a.game, a.image, ss.DEFAULT_CHAR['race']) \
        if 'melee' in kinds else {}
    jobs = jobs_for(kinds, models)
    if a.only:
        only = {int(v) for v in a.only.split(',') if v.strip()}
        jobs = [j for j in jobs if j.number in only]
    if not a.redo:
        empty = empties(a.out)
        jobs = [j for j in jobs if not recorded(a, j, empty)]
    elif not a.only and os.path.exists(os.path.join(a.out, 'empty.txt')):
        os.remove(os.path.join(a.out, 'empty.txt'))
    os.makedirs(os.path.join(a.out, 'work'), exist_ok=True)
    ss.log = log_to(os.path.join(a.out, 'work', 'server.log'))
    if a.spells:
        os.makedirs(spells_folder(a), exist_ok=True)
    if jobs:
        say(f'{len(jobs)} effects to record, about 10 seconds each, '
            f'{max(1, a.windows)} at a time')
        run = Run(a, jobs)
        run.go()
        say(f'{run.kept} recordings kept in {a.out}')
        if run.failed:
            say('the game stopped on ' +
                ', '.join(str(n) for n in sorted(run.failed)[:40]))
    else:
        say('every effect asked for has a recording')
    if a.spells:
        convert(a)


if __name__ == '__main__':
    main()
