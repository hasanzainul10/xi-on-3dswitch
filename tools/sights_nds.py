"""Collects the 3D maps' visibility tables into one archive, and unpacks
one.

  py -3.12 tools/sights_nds.py pack <tables folder> <archive.zip>
  py -3.12 tools/sights_nds.py unpack <archive.zip> <tables folder>

The tables are what tools/pvs_nds.py writes when a build is given
--sights: for each zone, what each place sees. Working them out is most
of a zone's build, so a player can start from an archive made on
another PC. A table is used only when its zone's inputs are the same as
the player's (pvs_nds.key_of()), and worked out again when not.

The archive holds the tables as they are, and sights.json: the tables'
version (pvs_nds.TABLE_VERSION) and each table's name, cells and size.
pack checks each table reads before it goes in. unpack writes only
tables of this version, and leaves any already there in place.

The tables hold group numbers only, nothing of the game's art.
"""
import argparse
import json
import os
import sys
import zipfile

import numpy as np

import pvs_nds

INDEX = 'sights.json'
END = '.npz'


def cells_in(path):
    """How many cells a table has, or None when it does not read."""
    try:
        with np.load(path) as f:
            sizes, groups = f['sizes'], f['groups']
    except (OSError, ValueError, KeyError):
        return None
    if sizes.sum() != len(groups):
        return None
    return len(sizes)


def pack(folder, archive):
    """Writes every table in folder that reads into archive."""
    tables, bad = [], []
    for name in sorted(os.listdir(folder)):
        if not name.endswith(END):
            continue
        path = os.path.join(folder, name)
        cells = cells_in(path)
        if cells is None:
            bad.append(name)
            continue
        tables.append({'name': name, 'cells': cells,
                       'bytes': os.path.getsize(path)})
    index = {'version': pvs_nds.TABLE_VERSION, 'tables': tables}
    with zipfile.ZipFile(archive + '.tmp', 'w', zipfile.ZIP_STORED) as z:
        z.writestr(INDEX, json.dumps(index, indent=1))
        for t in tables:
            z.write(os.path.join(folder, t['name']), t['name'])
    os.replace(archive + '.tmp', archive)
    total = sum(t['bytes'] for t in tables)
    print(f'{archive}: {len(tables)} tables, {total >> 10} KB')
    for name in bad:
        print(f'left out, does not read: {name}')
    return 1 if bad else 0


def unpack(archive, folder):
    """Writes archive's tables into folder."""
    with zipfile.ZipFile(archive) as z:
        index = json.loads(z.read(INDEX))
        version = index['version']
        if version != pvs_nds.TABLE_VERSION:
            print(f'{archive}: tables of version {version}, '
                  f'this build uses {pvs_nds.TABLE_VERSION}: none used')
            return 1
        os.makedirs(folder, exist_ok=True)
        added = 0
        for t in index['tables']:
            name = os.path.basename(t['name'])
            out = os.path.join(folder, name)
            if not name.endswith(END) or os.path.exists(out):
                continue
            with open(out + '.tmp', 'wb') as f:
                f.write(z.read(t['name']))
            os.replace(out + '.tmp', out)
            added += 1
    there = len(index['tables']) - added
    print(f'{folder}: {added} tables added, {there} there already')
    return 0


def main(argv=None):
    ap = argparse.ArgumentParser(
        description=__doc__.split('\n', maxsplit=1)[0])
    sub = ap.add_subparsers(dest='what', required=True)
    p = sub.add_parser('pack', help='a tables folder into an archive')
    p.add_argument('folder')
    p.add_argument('archive')
    u = sub.add_parser('unpack', help='an archive into a tables folder')
    u.add_argument('archive')
    u.add_argument('folder')
    args = ap.parse_args(argv)
    if args.what == 'pack':
        return pack(args.folder, args.archive)
    return unpack(args.archive, args.folder)


if __name__ == '__main__':
    sys.exit(main())
