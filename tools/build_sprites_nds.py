"""Draws the NDS client's gear sprites, one kind of motion after another.

  py -3.12 tools/build_sprites_nds.py <game folder> <parts file> <out folder>
      [--image <FFXiMain>] [--jobs N] [--only PASS ...] [--logs <folder>]

Each pass is a run of tools/gearpack_nds.py, which takes the same parts
file and out folder:

  still   every motion out of battle
  ride    the riders and their chocobos
  work    crafting, fishing and the rods
  mount   the riders and the mounts other than the chocobo
  battle  the battle motions, a file a weapon kind
  shot    the ranged shot
  sheathed  the main and off-hand weapons out of battle, which only a
          DSi shows
  emote   the emotes, a file an emote: longer than all the rest

--only names the passes and their order. Without it they are ride and
work. battle is by far the longest.

sprites.json keeps the rows of passes an earlier run made.

A pass draws only the files that are missing, so a run that was stopped
goes on where it was when started again. It runs below normal priority,
to leave the PC to other work.

While a pass runs, a bar line shows how much of it is drawn. For a
progress window, sprites.json in --logs (the out folder unless
given) lists the passes and how each one ended, and sprites_<pass>.log
there is a pass's output. The DS card takes its files in packs
(tools/cardpack_nds.py), which this does not make.
"""
import argparse
import json
import os
import re
import subprocess
import sys
import time

GEARPACK = os.path.join(os.path.dirname(os.path.abspath(__file__)),
                        'gearpack_nds.py')
PASSES = ('still', 'ride', 'work', 'mount', 'battle', 'shot', 'sheathed',
          'emote')
# gearpack_nds.py's line for each file it draws
COUNT = re.compile(r'(\d+)/(\d+):')
PROGRESS_EVERY = 5
BAR_WIDTH = 30


def last_count(log):
    """The "<n>/<total>:" count of the log's last whole line, or None."""
    try:
        with open(log, 'rb') as f:
            f.seek(0, os.SEEK_END)
            f.seek(max(0, f.tell() - 1024))
            lines = f.read().decode('utf-8', 'replace').splitlines()
    except OSError:
        return None
    for line in reversed(lines[:-1] if len(lines) > 1 else lines):
        found = COUNT.match(line)
        if found:
            return int(found[1]), int(found[2])
    return None


def show_progress(proc, log, name):
    """Prints a bar for a pass, in the form tools/setup_nds.py and its
    window read, each time its share done changes, until proc ends."""
    shown = None
    while proc.poll() is None:
        time.sleep(PROGRESS_EVERY)
        count = last_count(log)
        if not count:
            continue
        done, total = count
        pct = done * 100 // max(total, 1)
        if pct == shown:
            continue
        shown = pct
        fill = pct * BAR_WIDTH // 100
        print(f"  [{'#' * fill}{'.' * (BAR_WIDTH - fill)}] {pct:3d}%  "
              f'{name} {done}/{total}', flush=True)


def save(path, state):
    """Writes the run's state, whole or not at all."""
    with open(path + '.tmp', 'w', encoding='utf-8') as f:
        json.dump(state, f)
    os.replace(path + '.tmp', path)


def main():
    ap = argparse.ArgumentParser(
        description=__doc__.split('\n', maxsplit=1)[0])
    ap.add_argument('game')
    ap.add_argument('parts')
    ap.add_argument('out')
    ap.add_argument('--image')
    ap.add_argument('--jobs', type=int,
                    help='passed to gearpack_nds.py; without it, the default '
                    'that tool takes from the free memory')
    ap.add_argument('--only', nargs='+', choices=PASSES,
                    default=['ride', 'work'])
    ap.add_argument('--logs')
    args = ap.parse_args()
    logs = args.logs or args.out
    os.makedirs(logs, exist_ok=True)
    path = os.path.join(logs, 'sprites.json')
    # a run of other passes keeps the rows of earlier ones
    kept = []
    try:
        with open(path, encoding='utf-8') as f:
            kept = [p for p in json.load(f)['passes']
                    if p['name'] not in args.only]
    except (OSError, ValueError, KeyError):
        pass
    state = {'passes': kept + [{'name': p, 'state': 'waiting'}
                               for p in args.only]}
    save(path, state)
    command = [sys.executable, GEARPACK, args.game, args.parts, args.out]
    if args.jobs:
        command += ['--jobs', str(args.jobs)]
    if args.image:
        command += ['--image', args.image]
    failed = 0
    for step in state['passes'][len(kept):]:
        step['state'] = 'running'
        save(path, state)
        name = step['name']
        flags = [] if name == 'still' else [f'--{name}']
        log = os.path.join(logs, f'sprites_{name}.log')
        with open(log, 'w', encoding='utf-8') as f:
            proc = subprocess.Popen(
                command + flags, stdout=f, stderr=subprocess.STDOUT,
                creationflags=getattr(subprocess,
                                      'BELOW_NORMAL_PRIORITY_CLASS', 0))
            show_progress(proc, log, name)
        step['state'] = 'done' if proc.returncode == 0 else 'failed'
        failed += proc.returncode != 0
        save(path, state)
    return 1 if failed else 0


if __name__ == '__main__':
    sys.exit(main())
