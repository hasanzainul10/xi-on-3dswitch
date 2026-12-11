"""The game's sound effects for the NDS client, as the DS plays them.

  py -3.12 tools/sfx_nds.py <game folder> <out folder> [--jobs N]
      [--only N ...]

The effects are sound*/win/se/se<n / 1000>/se<n>.spw (host/sewave.h):
"SeWave" and 2 zeros, its size, its codec (0 the PS2's ADPCM, as the
music's, 1 16-bit PCM), its number, its length in frames, its loop's
start, two words whose sum is its rate, where its data starts (32 bits
each), its channels (byte 0x2A) and its samples a frame (byte 0x2C, 0
for 16). Each is decoded (tools/music_nds.py), mixed to one channel,
resampled to RATE and written as the DS's own IMA ADPCM, which its
sound channels play from memory:

  <out>/se/<n>.xse   "XSE1", the rate (u16), 1 when it loops (u8, a pad
                     byte), its length and its loop's start in words of
                     the data (u32 each), then the data: the decoder's
                     state (sample s16, step index u8, a pad byte) and
                     4-bit samples, low nibble first, to a whole word

tools/cardpack_nds.py packs se/ into se.pak, as the client reads it.

Made from your own game files. Keep them on your own device.
"""
import argparse
import concurrent.futures
import ctypes
import glob
import os
import struct
import sys

import numpy as np

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import music_nds  # noqa: E402  pylint: disable=wrong-import-position

RATE = 16384


def read_effect(path):
    """An effect's samples (frames, channels) int16, rate, loop start in
    frames or None, and number; None when it is not an effect.
    """
    with open(path, 'rb') as f:
        data = f.read()
    if not data.startswith(b'SeWave\0\0') or len(data) < 0x30:
        return None
    codec, number, length, loop = struct.unpack_from('<4I', data, 0x0C)
    rate = sum(struct.unpack_from('<2I', data, 0x1C)) & 0x7FFFFFFF
    start = struct.unpack_from('<I', data, 0x24)[0]
    channels, spf = data[0x2A], data[0x2C] or 16
    if channels not in (1, 2) or not rate or start > len(data):
        return None
    if codec == 1:
        n = min(length * channels, (len(data) - start) // 2)
        pcm = np.frombuffer(data, '<i2', n, start).copy()
        frames = n // channels
    elif codec == 0 and not spf & 1:
        frames = min(length, (len(data) - start) //
                     ((1 + spf // 2) * channels))
        src = np.frombuffer(data, np.uint8,
                            frames * (1 + spf // 2) * channels, start)
        pcm = np.zeros(frames * spf * channels, np.int16)
        lib = music_nds.fast()
        if lib:
            lib.decode_ps2(src.ctypes.data, frames, channels, spf,
                           pcm.ctypes.data)
        else:
            music_nds.decode_py(src, frames, channels, spf, pcm)
        frames *= spf
        loop *= spf
    else:
        return None
    pcm = pcm[:frames * channels].reshape(-1, channels)
    loops = 0 < loop < frames
    return pcm, rate, loop if loops else None, number


def encode(pcm):
    """One channel (n,) int16 as the DS's IMA ADPCM: its state and
    samples, padded to a whole word.
    """
    n = len(pcm) + (-len(pcm)) % 8
    x = np.zeros(n, np.int16)
    x[:len(pcm)] = pcm
    pred, index = int(x[0]), music_nds.start_index(x)
    body = np.zeros(n // 2, np.uint8)
    lib = music_nds.fast()
    if lib:
        p, k = ctypes.c_int(pred), ctypes.c_int(index)
        lib.encode_ima(x.ctypes.data, n, 1, ctypes.byref(p),
                       ctypes.byref(k), body.ctypes.data)
    else:
        music_nds.encode_py(x, pred, index, body)
    return struct.pack('<hBx', pred, index) + body.tobytes()


def convert(job):
    """One effect: its file's name and what was written."""
    path, out = job
    effect = read_effect(path)
    if effect is None:
        return path, 'not an effect this reads'
    pcm, rate, loop, number = effect
    x = music_nds.resampled(pcm, rate, RATE, 1)[:, 0]
    data = encode(x)
    words = len(data) // 4
    # the loop's start, in words of the data, past the decoder's state
    loop_word = 1 + (loop * RATE // rate) // 8 if loop is not None else 0
    blob = b'XSE1' + struct.pack('<HBx2I', RATE, loop is not None, words,
                                 loop_word) + data
    with open(os.path.join(out, 'se', f'{number}.xse'), 'wb') as f:
        f.write(blob)
    return path, f'{number}: {len(blob)} bytes'


def main():
    ap = argparse.ArgumentParser(
        description=__doc__.split('\n', maxsplit=1)[0])
    ap.add_argument('game')
    ap.add_argument('out')
    ap.add_argument('--jobs', type=int, default=os.cpu_count())
    ap.add_argument('--only', type=int, nargs='*')
    args = ap.parse_args()
    paths = sorted(glob.glob(os.path.join(
        args.game, 'sound*', 'win', 'se', 'se*', 'se*.spw')))
    if args.only:
        paths = [p for p in paths
                 if int(os.path.basename(p)[2:-4]) in args.only]
    os.makedirs(os.path.join(args.out, 'se'), exist_ok=True)
    music_nds.fast()
    bad = 0
    with concurrent.futures.ProcessPoolExecutor(args.jobs) as pool:
        for i, (path, what) in enumerate(pool.map(
                convert, [(p, args.out) for p in paths], chunksize=32)):
            bad += what.startswith('not')
            if i % 500 == 0 or what.startswith('not'):
                print(f'{i + 1}/{len(paths)}: {os.path.basename(path)} '
                      f'{what}', flush=True)
    print(f'{len(paths) - bad} of {len(paths)} effects written')


if __name__ == '__main__':
    sys.exit(main())
