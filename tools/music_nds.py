"""The game's music for the NDS client, as IMA ADPCM it streams.

  py -3.12 tools/music_nds.py <game folder> <out folder> [--jobs N]
      [--only N ...]

The music is in sound*/win/music/data/music<n>.bgw (tools/audio3ds.py
reads the head). Its PS2 ADPCM is decoded as platforms/3ds/audio.c does,
resampled, and written twice:

  <out>/music/<n>.xmu     22050 Hz, stereo, for a DSi
  <out>/music_ds/<n>.xmu  16384 Hz, mono, for a DS, which has less
                          time and card to spare

A track plays its intro, then its loop again and again. A head's count
of frames does not always match its data: the data's size decides, and
the loop's start is scaled with it.

A head's codec (byte 0x0C) of 3 is ATRAC3, 384 bytes a stereo frame,
scrambled in a way not worked out yet: those tracks (the expansions'
music) are left out and said so.

An .xmu, little-endian: "XMU1", the rate (u32), channels (u8, 3 pad
bytes), the samples a block holds a channel (u32), the intro's samples
and the loop's (u32 each). Then the intro's blocks, then the loop's:
each starts again, so the loop can be jumped to. A block is each
channel's in turn: the decoder's state (sample s16, step index u8, a pad
byte), then the samples, 4 bits each, low nibble first. A part's last
block is padded with silence past its samples.

The loops run in C (tools/music_fast.c, by tools/cbuild.py) when a
compiler is there, else in Python, much slower.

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
from scipy import signal

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import cbuild  # noqa: E402  pylint: disable=wrong-import-position

BLOCK = 2048
# the two sets: folder, rate, channels
SETS = (('music', 22050, 2), ('music_ds', 16384, 1))
C0 = (0, 60, 115, 98, 122)
C1 = (0, 0, -52, -55, -60)
STEPS = (7, 8, 9, 10, 11, 12, 13, 14, 16, 17, 19, 21, 23, 25, 28, 31, 34,
         37, 41, 45, 50, 55, 60, 66, 73, 80, 88, 97, 107, 118, 130, 143,
         157, 173, 190, 209, 230, 253, 279, 307, 337, 371, 408, 449, 494,
         544, 598, 658, 724, 796, 876, 963, 1060, 1166, 1282, 1411, 1552,
         1707, 1878, 2066, 2272, 2499, 2749, 3024, 3327, 3660, 4026, 4428,
         4871, 5358, 5894, 6484, 7132, 7845, 8630, 9493, 10442, 11487,
         12635, 13899, 15289, 16818, 18500, 20350, 22385, 24623, 27086,
         29794, 32767)
MOVES = (-1, -1, -1, -1, 2, 4, 6, 8) * 2


def fast():
    """tools/music_fast.c's functions, or None without a compiler."""
    lib = cbuild.load('music_fast')
    if lib and not lib.decode_ps2.argtypes:
        lib.decode_ps2.argtypes = [ctypes.c_void_p, ctypes.c_int,
                                   ctypes.c_int, ctypes.c_int,
                                   ctypes.c_void_p]
        lib.encode_ima.argtypes = [ctypes.c_void_p, ctypes.c_int,
                                   ctypes.c_int,
                                   ctypes.POINTER(ctypes.c_int),
                                   ctypes.POINTER(ctypes.c_int),
                                   ctypes.c_void_p]
    return lib


def read_track(path):
    """A track's samples (frames, channels) int16, rate and loop start
    (in samples); None when it is not a track.
    """
    with open(path, 'rb') as f:
        data = f.read()
    if not data.startswith(b'BGMStream') or len(data) < 0x30 or \
            data[0x0C] != 0:
        return None
    length, loop = struct.unpack_from('<2I', data, 0x18)
    rate = sum(struct.unpack_from('<2I', data, 0x20)) & 0xFFFFFFFF
    start = struct.unpack_from('<I', data, 0x28)[0]
    channels, spf = data[0x2E], data[0x2F] or 16
    frame = 1 + spf // 2
    if channels not in (1, 2) or not rate or spf & 1 or start > len(data):
        return None
    frames = (len(data) - start) // (frame * channels)
    if length and length != frames:
        loop = loop * frames // length
    src = np.frombuffer(data, np.uint8, frames * frame * channels, start)
    pcm = np.zeros(frames * spf * channels, np.int16)
    lib = fast()
    if lib:
        lib.decode_ps2(src.ctypes.data, frames, channels, spf,
                       pcm.ctypes.data)
    else:
        decode_py(src, frames, channels, spf, pcm)
    return pcm.reshape(-1, channels), rate, min(loop, frames) * spf


def decode_py(src, frames, channels, spf, out):
    """decode_ps2 of tools/music_fast.c."""
    h1, h2 = [0, 0], [0, 0]
    at = 0
    for f in range(frames):
        for c in range(channels):
            filt, shift = int(src[at]) >> 4, int(src[at]) & 15
            c0 = C0[filt] if filt < 5 else 0
            c1 = C1[filt] if filt < 5 else 0
            for i in range(spf):
                b = int(src[at + 1 + i // 2])
                nib = b >> 4 if i & 1 else b & 15
                s = (((nib << 12) ^ 0x8000) - 0x8000 >> shift) + \
                    ((c0 * h1[c] + c1 * h2[c]) >> 6)
                h2[c], h1[c] = h1[c], s
                out[(f * spf + i) * channels + c] = np.int16(
                    ((s + 0x8000) & 0xFFFF) - 0x8000)
            at += 1 + spf // 2


def resampled(pcm, rate, to, channels):
    """pcm (frames, channels) at rate, as float frames at to, downmixed
    to one channel when channels is 1.
    """
    x = pcm.astype(np.float64)
    if channels == 1 and x.shape[1] == 2:
        x = x.mean(axis=1, keepdims=True)
    elif channels == 2 and x.shape[1] == 1:
        x = np.repeat(x, 2, axis=1)
    if rate != to:
        g = np.gcd(rate, to)
        x = signal.resample_poly(x, to // g, rate // g, axis=0)
    return np.clip(np.round(x), -32768, 32767).astype(np.int16)


def encode_part(pcm):
    """A part's blocks: (samples, channels) int16 as the .xmu's bytes."""
    n, channels = pcm.shape
    blocks = -(-n // BLOCK)
    padded = np.zeros((blocks * BLOCK, channels), np.int16)
    padded[:n] = pcm
    lib = fast()
    out = bytearray()
    for b in range(blocks):
        for c in range(channels):
            chunk = np.ascontiguousarray(padded[b * BLOCK:(b + 1) * BLOCK, c])
            pred, index = int(chunk[0]), start_index(chunk)
            body = np.zeros(BLOCK // 2, np.uint8)
            if lib:
                p, k = ctypes.c_int(pred), ctypes.c_int(index)
                lib.encode_ima(chunk.ctypes.data, BLOCK, 1, ctypes.byref(p),
                               ctypes.byref(k), body.ctypes.data)
            else:
                encode_py(chunk, pred, index, body)
            out += struct.pack('<hBx', pred, index) + body.tobytes()
    return bytes(out)


def start_index(chunk):
    """A step index to start a block at: the step nearest its first
    samples' differences, so a loud block does not start too small.
    """
    d = np.abs(np.diff(chunk[:8].astype(np.int32)))
    want = int(d.mean()) if len(d) else 0
    return int(np.argmin(np.abs(np.array(STEPS) - want)))


def encode_py(chunk, pred, index, out):
    """encode_ima of tools/music_fast.c."""
    p, k = pred, index
    for i, s in enumerate(chunk.tolist()):
        step, diff = STEPS[k], s - p
        code, delta = 0, step >> 3
        if diff < 0:
            code, diff = 8, -diff
        if diff >= step:
            code, diff, delta = code | 4, diff - step, delta + step
        if diff >= step >> 1:
            code, diff = code | 2, diff - (step >> 1)
            delta += step >> 1
        if diff >= step >> 2:
            code, delta = code | 1, delta + (step >> 2)
        p = max(-32768, min(32767, p - delta if code & 8 else p + delta))
        k = max(0, min(88, k + MOVES[code]))
        out[i // 2] |= code << 4 if i & 1 else code


def convert(job):
    """One track into each set: its number and what was written."""
    path, out = job
    track = read_track(path)
    if track is None:
        return path, 'left out: not ADPCM (codec 3 is scrambled ATRAC3)'
    pcm, rate, loop = track
    number = int(os.path.basename(path)[5:-4])
    sizes = []
    for folder, to, channels in SETS:
        x = resampled(pcm, rate, to, channels)
        cut = loop * to // rate
        intro, body = x[:cut], x[cut:]
        head = b'XMU1' + struct.pack('<IB3x3I', to, channels, BLOCK,
                                     len(intro), len(body))
        blob = head + encode_part(intro) + encode_part(body)
        os.makedirs(os.path.join(out, folder), exist_ok=True)
        with open(os.path.join(out, folder, f'{number}.xmu'), 'wb') as f:
            f.write(blob)
        sizes.append(len(blob))
    return path, f'{number}: ' + ', '.join(f'{s // 1024} KB' for s in sizes)


def main():
    ap = argparse.ArgumentParser(
        description=__doc__.split('\n', maxsplit=1)[0])
    ap.add_argument('game')
    ap.add_argument('out')
    ap.add_argument('--jobs', type=int, default=os.cpu_count())
    ap.add_argument('--only', type=int, nargs='*')
    args = ap.parse_args()
    paths = sorted(glob.glob(os.path.join(
        args.game, 'sound*', 'win', 'music', 'data', 'music*.bgw')))
    if args.only:
        paths = [p for p in paths
                 if int(os.path.basename(p)[5:-4]) in args.only]
    fast()
    with concurrent.futures.ProcessPoolExecutor(args.jobs) as pool:
        for i, (path, what) in enumerate(pool.map(
                convert, [(p, args.out) for p in paths])):
            print(f'{i + 1}/{len(paths)}: {os.path.basename(path)} {what}',
                  flush=True)


if __name__ == '__main__':
    sys.exit(main())
