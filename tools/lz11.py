"""LZ11 compression, the kind the 3DS's libctru decompresses
(decompress.h): the 3DS client's large files are read from the card
compressed, as reading is what is slow.

The format: a header of 0x11 and the size (24 bits; 0 and then 32 bits
when larger), then groups of a flag byte and eight items, the flag's
highest bit for the first. An item is a byte as it is, or for a flag bit
of 1 a copy of bytes already written, back `disp` (1 to 4096) for
`count`:

  count 3 to 16       two bytes:  count - 1 (4 bits), disp - 1 (12)
  count 17 to 272     three:      0, count - 17 (8 bits), disp - 1 (12)
  count 273 to 65808  four:       1, count - 273 (16 bits), disp - 1 (12)

compress() runs tools/lz11_fast.c when it can: it builds it once into
build/lz11 with $CC, or gcc or cc on the PATH. Without a compiler the
Python below runs. Both give the same bytes.
"""
import ctypes
import os
import shutil
import subprocess
import sys

WINDOW = 4096
MOST = 65808
# how many earlier places with the same three bytes are tried
TRIES = 32
HERE = os.path.dirname(os.path.abspath(__file__))
FAST = os.path.join(HERE, 'lz11_fast.c')
BUILT = os.path.join(HERE, '..', 'build', 'lz11',
                     'lz11_fast' + ('.dll' if sys.platform == 'win32'
                                    else '.so'))
_LIB = []


def fast():
    """lz11_fast's library, built if it is not, or None."""
    if _LIB:
        return _LIB[0]
    lib = None
    try:
        if (not os.path.exists(BUILT) or
                os.path.getmtime(BUILT) < os.path.getmtime(FAST)):
            cc = (os.environ.get('CC') or shutil.which('gcc') or
                  shutil.which('cc'))
            if cc:
                os.makedirs(os.path.dirname(BUILT), exist_ok=True)
                subprocess.run([cc, '-O2', '-shared', '-fPIC', '-o', BUILT,
                                FAST], check=True, capture_output=True)
        if os.path.exists(BUILT):
            lib = ctypes.CDLL(os.path.abspath(BUILT))
            lib.lz11_compress.restype = ctypes.c_long
            lib.lz11_compress.argtypes = (ctypes.c_char_p, ctypes.c_long,
                                          ctypes.c_char_p)
            lib.lz11_bound.restype = ctypes.c_long
            lib.lz11_bound.argtypes = (ctypes.c_long,)
    except (OSError, subprocess.CalledProcessError):
        lib = None
    _LIB.append(lib)
    return lib


def compress(data):
    """data in LZ11."""
    lib = fast()
    if lib is not None:
        data = bytes(data)
        out = ctypes.create_string_buffer(lib.lz11_bound(len(data)))
        n = lib.lz11_compress(data, len(data), out)
        if n >= 0:
            return out.raw[:n]
    return compress_py(data)


def compress_py(data):
    """data in LZ11, by Python alone."""
    n = len(data)
    out = bytearray([0x11])
    if n < 1 << 24:
        out += n.to_bytes(3, 'little')
    else:
        out += b'\0\0\0' + n.to_bytes(4, 'little')
    seen = {}
    at = 0
    flag_at, bit, flags = -1, 0, 0
    while at < n:
        if bit == 0:
            if flag_at >= 0:
                out[flag_at] = flags
            flag_at, flags = len(out), 0
            out.append(0)
        best, best_disp = 0, 0
        if at + 3 <= n:
            key = data[at:at + 3]
            places = seen.get(key)
            if places:
                limit = min(MOST, n - at)
                for p in reversed(places[-TRIES:]):
                    if at - p > WINDOW:
                        break
                    k = 3
                    while k < limit and data[p + k] == data[at + k]:
                        k += 1
                    if k > best:
                        best, best_disp = k, at - p
                        if k == limit:
                            break
        step = best if best >= 3 else 1
        for q in range(at, min(at + step, n - 2)):
            seen.setdefault(data[q:q + 3], []).append(q)
        if best >= 3:
            flags |= 0x80 >> bit
            d = best_disp - 1
            if best <= 16:
                out += bytes(((best - 1) << 4 | d >> 8, d & 0xFF))
            elif best <= 272:
                c = best - 17
                out += bytes((c >> 4, (c & 0xF) << 4 | d >> 8, d & 0xFF))
            else:
                c = best - 273
                out += bytes((0x10 | c >> 12, (c >> 4) & 0xFF,
                              (c & 0xF) << 4 | d >> 8, d & 0xFF))
        else:
            out.append(data[at])
        at += step
        bit = (bit + 1) & 7
    if flag_at >= 0:
        out[flag_at] = flags
    return bytes(out)


def decompress(data):
    """LZ11's bytes as they were."""
    assert data[0] == 0x11
    n = int.from_bytes(data[1:4], 'little')
    at = 4
    if n == 0:
        n = int.from_bytes(data[4:8], 'little')
        at = 8
    out = bytearray()
    while len(out) < n:
        flags = data[at]
        at += 1
        for bit in range(8):
            if len(out) >= n:
                break
            if not flags & 0x80 >> bit:
                out.append(data[at])
                at += 1
                continue
            b0 = data[at]
            if b0 >> 4 == 0:
                count = ((b0 & 0xF) << 4 | data[at + 1] >> 4) + 17
                disp = ((data[at + 1] & 0xF) << 8 | data[at + 2]) + 1
                at += 3
            elif b0 >> 4 == 1:
                count = ((b0 & 0xF) << 12 | data[at + 1] << 4 |
                         data[at + 2] >> 4) + 273
                disp = ((data[at + 2] & 0xF) << 8 | data[at + 3]) + 1
                at += 4
            else:
                count = (b0 >> 4) + 1
                disp = ((b0 & 0xF) << 8 | data[at + 1]) + 1
                at += 2
            for _ in range(count):
                out.append(out[-disp])
    return bytes(out)
