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

--only names the passes and their order. Without it they are ride and
work. battle is by far the longest.

sprites.json keeps the rows of passes an earlier run made.

A pass draws only the files that are missing, so a run that was stopped
goes on where it was when started again. It runs below normal priority,
to leave the PC to other work.

For a progress window, sprites.json in --logs (the out folder unless
given) lists the passes and how each one ended, and sprites_<pass>.log
there is a pass's output. The DS card takes its files in packs
(tools/cardpack_nds.py), which this does not make.
"""
import argparse
import json
import os
import subprocess
import sys

GEARPACK = os.path.join(os.path.dirname(os.path.abspath(__file__)),
                        'gearpack_nds.py')
PASSES = ('still', 'ride', 'work', 'mount', 'battle', 'shot')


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
                    default=max(1, (os.cpu_count() or 1) // 3))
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
    command = [sys.executable, GEARPACK, args.game, args.parts, args.out,
               '--jobs', str(args.jobs)]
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
            done = subprocess.run(
                command + flags, stdout=f, stderr=subprocess.STDOUT,
                check=False,
                creationflags=getattr(subprocess,
                                      'BELOW_NORMAL_PRIORITY_CLASS', 0))
        step['state'] = 'done' if done.returncode == 0 else 'failed'
        failed += done.returncode != 0
        save(path, state)
    return 1 if failed else 0


if __name__ == '__main__':
    sys.exit(main())
