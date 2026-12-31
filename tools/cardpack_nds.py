"""Packs the DS data folder's many small files, a folder at a time.

  py -3.12 tools/cardpack_nds.py <data folder> [--remove]

A card's FAT finds a file by reading its folder through, and on a DSi's
card that is slow for folders of hundreds of files: the client stalled
as characters and map pieces came. Each folder that holds such files
gets a pack beside it, <folder>.pak, which the client finds a file in by
an index it keeps in memory (platforms/nds/source/pak.c).

The folders packed: each zone's map pieces (maps/<zone>), the gear
layers (g/<race>/<slot>), their emotes (e/<race>/<slot>), the monsters'
sprites (m), the NPCs' (npc/<race>), the sound effects (se,
tools/sfx_nds.py) and the spells' effects (fx, tools/vfx_nds.py).
npcs.bin and the 3D map, mesh.bin, are left in their folder, as the
client reads them a piece at a time. So are any two files whose names
hash the same.

A pack: "XNPK", how many files (u32), then each file's entry, sorted by
name hash: the hash (FNV-1a of its name, u32), where it starts and how
long it is (u32 each, from the pack's start); then the files.

--remove deletes the files a pack holds, so the card keeps one copy.

Made from your own game files. Keep them on your own device.
"""
import argparse
import glob
import os
import struct

FOLDERS = ('maps/*', 'g/*/*', 'e/*/*', 'm', 'npc/*', 'se', 'fx')
LEFT_OUT = {'npcs.bin', 'mesh.bin'}


def fnv(name):
    """FNV-1a of a name's bytes, as the client hashes it."""
    h = 2166136261
    for b in name.encode():
        h = ((h ^ b) * 16777619) & 0xFFFFFFFF
    return h


def pack(folder, remove):
    """Writes folder.pak. Returns how many files it holds."""
    names = sorted(n for n in os.listdir(folder)
                   if os.path.isfile(os.path.join(folder, n))
                   and n not in LEFT_OUT)
    by_hash = {}
    for n in names:
        by_hash.setdefault(fnv(n), []).append(n)
    kept = sorted((h, ns[0]) for h, ns in by_hash.items() if len(ns) == 1)
    if not kept:
        return 0
    at = 8 + 12 * len(kept)
    index, blobs = bytearray(), []
    for h, n in kept:
        with open(os.path.join(folder, n), 'rb') as f:
            data = f.read()
        index += struct.pack('<3I', h, at, len(data))
        blobs.append(data)
        at += len(data)
    # a new file, not written over the old one, which may be a hard link
    # to a pack somewhere else
    with open(folder + '.pak.new', 'wb') as f:
        f.write(b'XNPK' + struct.pack('<I', len(kept)) + index)
        for data in blobs:
            f.write(data)
    os.replace(folder + '.pak.new', folder + '.pak')
    if remove:
        for _, n in kept:
            os.remove(os.path.join(folder, n))
    return len(kept)


def main():
    ap = argparse.ArgumentParser(
        description=__doc__.split('\n', maxsplit=1)[0])
    ap.add_argument('data')
    ap.add_argument('--remove', action='store_true')
    args = ap.parse_args()
    folders = sorted(d for pattern in FOLDERS
                     for d in glob.glob(os.path.join(args.data, pattern))
                     if os.path.isdir(d))
    total = 0
    for d in folders:
        total += pack(d, args.remove)
    print(f'{total} files in {len(folders)} packs')


if __name__ == '__main__':
    main()
