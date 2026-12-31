"""Each race's battle kinds for the NDS client.

  py -3.12 tools/battlekinds_nds.py <game folder> <out folder>
      [--image <FFXiMain.unpacked.dll>]

  <out>/battle/<race>.xk   a byte a main hand model: its battle kind
                           (tools/gear3ds.py), which picks the battle
                           motions the DS draws it with

The 3DS's gear converter makes these with its gear, which the DS does not
use, so this makes only the tables.
"""

import argparse
import os
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import gear3ds  # noqa: E402  pylint: disable=wrong-import-position
import xifiles  # noqa: E402  pylint: disable=wrong-import-position


def main():
    ap = argparse.ArgumentParser(description=__doc__.split('\n', maxsplit=1)[0])
    ap.add_argument('game')
    ap.add_argument('out')
    ap.add_argument('--image', default=xifiles.IMAGE)
    args = ap.parse_args()
    files, client = xifiles.Files(args.game), xifiles.Client(args.image)
    os.makedirs(os.path.join(args.out, 'battle'), exist_ok=True)
    for race in range(1, xifiles.RACES + 1):
        kinds = gear3ds.battle_kinds(files, client, race)
        with open(os.path.join(args.out, 'battle', f'{race}.xk'),
                  'wb') as f:
            f.write(kinds)
        print(f'race {race}: {len(kinds)} models, '
              f'{len(set(kinds))} battle kinds', flush=True)


if __name__ == '__main__':
    main()
