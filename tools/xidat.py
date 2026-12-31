"""Reads FINAL FANTASY XI's DAT files: the chunks, and the models in them.

  py -3.12 tools/xidat.py chunks <file.DAT>

A DAT file is a run of chunks. Each starts with 16 bytes: a 4-character
name, then a word with the chunk's type in its low 7 bits and its size in
16-byte units in the next 19, then 8 bytes the game fills in once loaded.
The chunk's data follows the 16 bytes.
"""
import argparse
import struct
import sys

CHUNK_TYPES = {
    0x20: 'img',  # a texture
    0x29: 'sk2',  # a skeleton
    0x2a: 'os2',  # a skinned mesh
    0x2b: 'mo2',  # a motion
}


def chunks(data):
    """(offset, name, type, size) of each chunk, size including its header."""
    out = []
    at = 0
    while at + 16 <= len(data):
        name = data[at:at + 4].decode('latin-1')
        info = struct.unpack_from('<I', data, at + 4)[0]
        size = ((info >> 7) & 0x7ffff) * 16
        out.append((at, name, info & 0x7f, size))
        if size < 16:
            break
        at += size
    return out


def img_info(data, at):
    """An img chunk's flag, name, width, height, FourCC and data size.

    Its data starts with a flag byte, a 16-character name (as the meshes'
    texture records name it, 'tim     ' and the texture's own name), then
    a BITMAPINFOHEADER. A compressed one (DXT) has its FourCC stored
    backwards after the header, then the size of its texels.
    """
    base = at + 16
    flag = data[base]
    name = data[base + 1:base + 17].decode('latin-1')
    w, h, _, bits = struct.unpack_from('<IIHH', data, base + 0x15)
    fourcc = data[base + 0x39:base + 0x3d][::-1].decode('latin-1')
    size = struct.unpack_from('<I', data, base + 0x3d)[0]
    return flag, name, w, h, bits, fourcc, size


def read_sk2(data, at):
    """An sk2 chunk's bones: (parent, flag, rotation, translation).

    The data is a 16-bit word, the bone count, then 30 bytes a bone: its
    parent, a flag byte, a rotation quaternion (x, y, z, w) and a
    translation from its parent.
    """
    base = at + 16
    n = struct.unpack_from('<H', data, base + 2)[0]
    bones = []
    for k in range(n):
        p = base + 4 + 30 * k
        parent, flag = data[p], data[p + 1]
        bones.append((parent, flag, struct.unpack_from('<4f', data, p + 2),
                      struct.unpack_from('<3f', data, p + 18)))
    return bones


def read_mo2(data, at):
    """An mo2 chunk: frames, speed, and each bone's channels by frame.

    The data is a 16-bit word, the element count, the frame count and a
    float speed, then 84 bytes an element: its bone, then for the
    rotation (x, y, z, w), the translation (x, y, z) and the scale
    (x, y, z), each channel's key index and then the channels' defaults.
    A key index counts floats from 10 bytes into the data, where a
    channel's values follow one a frame; 0 or bit 31 set means none, and
    the default holds.
    """
    base = at + 16
    _, n, frames = struct.unpack_from('<3H', data, base)
    speed = struct.unpack_from('<f', data, base + 6)[0]
    bones = {}
    for e in range(n):
        p = base + 10 + 84 * e
        words = struct.unpack_from('<21I', data, p)
        floats = struct.unpack_from('<21f', data, p)

        def channels(first, count, words=words, floats=floats):
            out = []
            for c in range(count):
                idx, default = words[first + c], floats[first + count + c]
                at = base + 10 + 4 * idx
                # a channel past the data's end (in some battle files)
                # keeps its default
                if (idx & 0x80000000 or idx == 0 or
                        at + 4 * frames > len(data)):
                    out.append([default] * frames)
                else:
                    out.append(list(struct.unpack_from(
                        f'<{frames}f', data, at)))
            return out
        bones[words[0]] = (channels(1, 4), channels(9, 3), channels(15, 3))
    return {'frames': frames, 'speed': speed, 'bones': bones}


def quat_rows(q):
    """A quaternion (x, y, z, w) as a D3D row-major 3x3 (row vectors)."""
    x, y, z, w = q
    return [1 - 2 * (y * y + z * z), 2 * (x * y + z * w), 2 * (x * z - y * w),
            2 * (x * y - z * w), 1 - 2 * (x * x + z * z), 2 * (y * z + x * w),
            2 * (x * z + y * w), 2 * (y * z - x * w), 1 - 2 * (x * x + y * y)]


def quat_mul(a, b):
    """a times b, quaternions (x, y, z, w)."""
    ax, ay, az, aw = a
    bx, by, bz, bw = b
    return (aw * bx + ax * bw + ay * bz - az * by,
            aw * by - ax * bz + ay * bw + az * bx,
            aw * bz + ax * by - ay * bx + az * bw,
            aw * bw - ax * bx - ay * by - az * bz)


def pose(bones, motions, frame, root, order):
    """Every bone's world matrix (D3D row-major): its rest transform with
    the motions' channels at a frame, parents first, from a root matrix.

    `order` is how a motion's rotation and the bone's rest rotation
    combine: 'motion*rest' or 'rest*motion'.
    """
    out = []
    for k, (parent, _, rest_q, rest_t) in enumerate(bones):
        q, t, s = rest_q, rest_t, (1.0, 1.0, 1.0)
        for m in motions:
            ch = m['bones'].get(k)
            if not ch:
                continue
            f = min(frame, m['frames'] - 1)
            mq = tuple(c[f] for c in ch[0])
            q = quat_mul(mq, rest_q) if order == 'motion*rest' else \
                quat_mul(rest_q, mq)
            t = tuple(rest_t[i] + ch[1][i][f] for i in range(3))
            s = tuple(c[f] for c in ch[2])
        r = quat_rows(q)
        local = [r[0] * s[0], r[1] * s[0], r[2] * s[0], 0.0,
                 r[3] * s[1], r[4] * s[1], r[5] * s[1], 0.0,
                 r[6] * s[2], r[7] * s[2], r[8] * s[2], 0.0,
                 t[0], t[1], t[2], 1.0]
        out.append(mat_mul(local, out[parent] if k else root))
    return out


def mat_inverse_rigid(m):
    """The inverse of a D3D row-major rotation and translation matrix."""
    r = [[m[4 * i + j] for j in range(3)] for i in range(3)]
    t = m[12:15]
    rt = [[r[j][i] for j in range(3)] for i in range(3)]
    ti = [-sum(t[k] * rt[k][j] for k in range(3)) for j in range(3)]
    return [rt[0][0], rt[0][1], rt[0][2], 0.0, rt[1][0], rt[1][1], rt[1][2],
            0.0, rt[2][0], rt[2][1], rt[2][2], 0.0, ti[0], ti[1], ti[2], 1.0]


def mat_mul(a, b):
    """a times b, D3D row-major (a first)."""
    # Written out because sprite drawing calls this tens of thousands of
    # times. sum() adds floats more exactly than +, so it stays.
    b0, b1, b2, b3, b4, b5, b6, b7 = b[:8]
    b8, b9, b10, b11, b12, b13, b14, b15 = b[8:16]
    out = []
    for i in range(0, 16, 4):
        r0, r1, r2, r3 = a[i:i + 4]
        out += (sum((r0 * b0, r1 * b4, r2 * b8, r3 * b12)),
                sum((r0 * b1, r1 * b5, r2 * b9, r3 * b13)),
                sum((r0 * b2, r1 * b6, r2 * b10, r3 * b14)),
                sum((r0 * b3, r1 * b7, r2 * b11, r3 * b15)))
    return out


def check_skeleton(bones, palette):
    """How far each bone's offset from its parent, as the game posed it,
    is from the skeleton's: the largest difference."""
    worst = 0.0
    for k, (parent, _, _, trans) in enumerate(bones):
        if k == 0:
            continue
        local = mat_mul(palette[k], mat_inverse_rigid(palette[parent]))
        worst = max(worst, max(abs(local[12 + i] - trans[i])
                               for i in range(3)))
    return worst


def os2_section(data, base, at):
    """An os2 header's (offset, length) pair at `at`, in bytes from base."""
    off, words = struct.unpack_from('<IH', data, base + at)
    return base + 2 * off, 2 * words


def read_os2(data, at):
    """An os2 chunk: its flags, vertices and command stream.

    The data starts with a header of (32-bit offset, 16-bit length) pairs,
    both in 16-bit words from the start of the data: the command stream
    at +0x06, the bone remap at +0x0c, the vertex counts at +0x12, each
    vertex's bone words at +0x18 and the vertices at +0x1e.

    Rigid vertices (one bone) are a position and a normal, 24 bytes.
    Weighted ones (two bones) are 56 bytes: x, y, z, w, then the normal's
    x, y, z, each as the first bone's value then the second's; w is the
    weight. With flags bit 0x01 the vertices have no normals: 12 bytes
    and 32 bytes. Banners and other cloth are made so. Their normals are
    read as zero. A bone word holds the bone in bits 0-6, its mirror bone
    in 7-13 and the mirror's axis in 14-15. With the remap (flags bit
    0x80), each bone number is an index into it.
    """
    base = at + 16
    flags = data[base + 2]
    cmd, cmd_len = os2_section(data, base, 0x06)
    remap_at, remap_len = os2_section(data, base, 0x0c)
    counts, _ = os2_section(data, base, 0x12)
    desc, _ = os2_section(data, base, 0x18)
    src, _ = os2_section(data, base, 0x1e)
    nr, nw = struct.unpack_from('<HH', data, counts)
    remap = (struct.unpack_from(f'<{remap_len // 2}H', data, remap_at)
             if flags & 0x80 else None)

    def bone(word):
        b, m = word & 0x7f, (word >> 7) & 0x7f
        if remap:
            b, m = remap[b], remap[m]
        return b, m, word >> 14

    plain = flags & 0x01
    rigid, weighted = (12, 32) if plain else (24, 56)
    verts = []
    for i in range(nr):
        p = struct.unpack_from('<3f' if plain else '<6f', data,
                               src + rigid * i)
        d = struct.unpack_from('<H', data, desc + 4 * i)[0]
        verts.append(((p[0], p[1], p[2], 1.0), (0.0,) * 4,
                      (0.0,) * 3 if plain else p[3:6], (0.0,) * 3,
                      bone(d), bone(d)))
    for i in range(nw):
        v = struct.unpack_from('<8f' if plain else '<14f', data,
                               src + rigid * nr + weighted * i)
        da, db = struct.unpack_from('<HH', data, desc + 4 * (nr + i))
        normals = ((0.0,) * 3, (0.0,) * 3) if plain else (v[8:14:2],
                                                          v[9:14:2])
        verts.append((v[0:8:2], v[1:8:2]) + normals + (bone(da), bone(db)))
    return {'flags': flags, 'hide': data[base + 3],
            'mirror': data[base + 4] & 1, 'verts': verts,
            'nr': nr, 'nw': nw, 'cmd': data[cmd:cmd + cmd_len]}


def os2_draws(cmd, nverts, interleaved, classes=False):
    """The command stream's draws: (texture name, triangles), a triangle
    three (vertex, u, v) corners; None if it doesn't parse.

    A list (0x54) has n triangles of 30 bytes: three vertices, then
    three (u, v) pairs. A strip (0x5453) has n triangles: the first is
    as a list's, then each of n - 1 corners of 10 bytes (a vertex, u, v)
    makes a triangle with the two before it. `interleaved` reads a
    list's triangle as three such corners instead, to test the layout.
    With `classes`, each draw also has its material's class: bits 8-11
    of the material record's word at +0x0c, which a mesh's hide byte
    hides.
    """
    draws, tex, cls, at = [], None, 0, 0
    while at + 2 <= len(cmd):
        op = struct.unpack_from('<H', cmd, at)[0]
        if op == 0xffff:
            return draws
        if op & 0x8000:
            kind = (op >> 4) & 15
            if kind == 0:
                tex = cmd[at + 2:at + 18].split(b'\0')[0].decode('latin-1')
                at += 0x12
            elif kind == 1:
                word = struct.unpack_from('<I', cmd, at + 2 + 0xc)[0]
                cls = (word >> 8) & 15
                at += 0x2e
            else:
                return None
            continue
        n = struct.unpack_from('<H', cmd, at + 2)[0]
        tris = []
        if op == 0x54:
            for t in range(n):
                p = at + 4 + 30 * t
                if interleaved:
                    c = [struct.unpack_from('<Hff', cmd, p + 10 * k)
                         for k in range(3)]
                else:
                    i = struct.unpack_from('<3H', cmd, p)
                    uv = struct.unpack_from('<6f', cmd, p + 6)
                    c = [(i[k], uv[2 * k], uv[2 * k + 1]) for k in range(3)]
                tris.append(c)
            at += 4 + 30 * n
        elif op == 0x5453:
            i = struct.unpack_from('<3H', cmd, at + 4)
            uv = struct.unpack_from('<6f', cmd, at + 10)
            c = [(i[k], uv[2 * k], uv[2 * k + 1]) for k in range(3)]
            tris.append(list(c))
            for t in range(1, n):
                c.append(struct.unpack_from('<Hff', cmd,
                                            at + 34 + 10 * (t - 1)))
                tris.append(c[-3:] if t % 2 == 0 else
                            [c[-2], c[-3], c[-1]])
            at += 0x18 + 10 * n
        elif op == 0x43:
            at += 4 + 10 * n
            continue
        elif op == 0x4353:
            at += 0xc + 2 * n
            continue
        else:
            return None
        if any(v >= nverts for t in tris for v, _, _ in t):
            return None
        draws.append((tex, tris, cls) if classes else (tex, tris))
    return draws


def compare(found, want):
    """Vertices whose position, weights, normal or bones differ, and
    whose positions alone differ."""
    diff = moved = 0
    for k in range(found['nr'] + found['nw']):
        a, b, na, _, (ba, ma, xa), (bb, mb, xb) = found['verts'][k]
        w = want[k]
        if any(abs(x - y) > 1e-5 for x, y in zip(a + b, w[0:8])):
            moved += 1
        if (any(abs(x - y) > 1e-5 for x, y in zip(a + b + na, w[0:4] +
                                                  w[4:8] + w[8:11])) or
                w[16] != (ba | bb << 8 | ma << 16 | mb << 24) or
                w[17] != (xa | xb << 2)):
            diff += 1
    return diff, moved


def corner_key(a, b, u, v):
    """A corner as positions and texture coordinates, rounded."""
    return tuple(round(x, 4) for x in (*a, *b, u, v))


def tri_key(corners):
    """A triangle whatever corner it starts at or which way it winds."""
    return tuple(sorted(corners))


def game_tris(mesh, uv, ib, items):
    """The game's triangles of one mesh, from the dump's index buffer."""
    out = set()
    for _, _, first, count, prim, _, _, mirror, _ in items:
        if mirror:
            continue
        idx = ib[first:first + (3 * count if prim == 4 else count + 2)]
        for t in range(count):
            tri = idx[3 * t:3 * t + 3] if prim == 4 else idx[t:t + 3]
            out.add(tri_key([corner_key(mesh[i][0:4], mesh[i][4:8], *uv[i])
                             for i in tri]))
    return out


def file_tris(found):
    """The same, from an os2 chunk's command stream."""
    out = set()
    draws = os2_draws(found['cmd'], found['nr'] + found['nw'], False) or []
    for _, tris in draws:
        for t in tris:
            out.add(tri_key([corner_key(found['verts'][i][0],
                                        found['verts'][i][1], u, v)
                             for i, u, v in t]))
    return out


def check(dump_path, res_path, game, quiet=False):
    """Each dumped mesh against the os2 chunks holding its first vertices
    and its first triangle record (chars_*.res): equipment variants share
    their vertices, not their texture coordinates. Returns each matched
    mesh's (file, chunk offset), by its index in the dump.
    """
    import re  # pylint: disable=import-outside-toplevel
    import chars3ds  # pylint: disable=import-outside-toplevel
    with open(dump_path, 'rb') as f:
        dump = chars3ds.read_dump(f.read())
    meshes, ibs, items = dump[3], dump[4], dump[6]
    with open(res_path, encoding='utf-8') as f:
        text = f.read()
    srcs = re.findall(r'^src \w+ (.*)$', text, re.M)
    firsts = re.findall(r'^tri \w+ (.*)$', text, re.M)
    files = {}
    for path in game:
        with open(path, 'rb') as f:
            files[path] = f.read()
    good = bad = tri_checked = tri_bad = 0
    sources = {}
    say = (lambda *a: None) if quiet else print
    for i, line in enumerate(srcs):
        pat = bytes.fromhex(line.replace(' ', ''))[:32]
        tri = (bytes.fromhex(firsts[i].replace(' ', ''))[:40]
               if i < len(firsts) else b'')
        mine = [it for it in items if it[0] == i]
        theirs = (game_tris(meshes[i][0], meshes[i][1], ibs[mine[0][1]],
                            mine) if mine else set())
        best, fewest = None, (float('inf'), float('inf'))
        for path, data in files.items():
            for at, name, typ, size in chunks(data):
                if (typ != 0x2a or data.find(pat, at, at + size) < 0 or
                        data.find(tri, at, at + size) < 0):
                    continue
                found = read_os2(data, at)
                if found['nr'] + found['nw'] > len(meshes[i][0]):
                    continue
                diff, moved = compare(found, meshes[i][0])
                # of the variants with these vertices, the one with
                # the triangles the game drew
                score = (diff, len(theirs - file_tris(found)) if not diff
                         else float('inf'))
                if score < fewest:
                    fewest = score
                    best = (diff, moved, path, name, found['nr'] +
                            found['nw'], found, at)
        if best is None:
            say(f'mesh {i}: not in the files given')
            continue
        diff, moved, path, name, n, found, at = best
        bad += diff > 0
        good += diff == 0
        if not diff:
            sources[i] = (path, at)
        if diff:
            say(f'mesh {i} ({name}, {path}): {n} vertices, {diff} differ, '
                  f'{moved} in position')
            continue
        if not mine:
            continue
        ours = file_tris(found)
        tri_checked += 1
        if theirs - ours:
            tri_bad += 1
            say(f'mesh {i} ({name}): {len(theirs - ours)} of the game\'s '
                  f'{len(theirs)} triangles not in the file\'s {len(ours)}')
        elif ours - theirs:
            say(f'mesh {i} ({name}): the file has {len(ours - theirs)} '
                  f'triangles the game did not draw (hidden materials)')
    say(f'{good} meshes match, {bad} differ')
    say(f'triangles: {tri_checked - tri_bad} of {tri_checked} meshes have '
          f'every triangle the game drew')
    return sources


def check_skeletons(dump_path, res_path, dats):
    """Each dumped actor's palette against the sk2 chunk of its skeleton."""
    import re  # pylint: disable=import-outside-toplevel
    import chars3ds  # pylint: disable=import-outside-toplevel
    with open(dump_path, 'rb') as f:
        palette = chars3ds.read_dump(f.read())[5]
    with open(res_path, encoding='utf-8') as f:
        lines = f.read().splitlines()
    skels = []
    for path in dats:
        with open(path, 'rb') as f:
            data = f.read()
        for at, name, typ, _ in chunks(data):
            if typ == 0x29:
                skels.append((path, name, data[at + 16:at + 16 + 44],
                              read_sk2(data, at)))
    for i, line in enumerate(lines):
        m = re.match(r'actor (\d+) bone (\d+) bones (\d+)', line)
        if not m or i + 1 >= len(lines):
            continue
        bone0, nb = int(m.group(2)), int(m.group(3))
        raw = bytes.fromhex(''.join(lines[i + 1].split()[2:]))[0x70:0x70 + 44]
        for path, name, head, bones in skels:
            if head == raw and len(bones) == nb:
                worst = check_skeleton(bones, palette[bone0:bone0 + nb])
                print(f'actor {m.group(1)}: {nb} bones, sk2 {name!r} of '
                      f'{path}: offsets within {worst:.4f}')
                break
        else:
            print(f'actor {m.group(1)}: no sk2 chunk given has its bones')


def main():
    ap = argparse.ArgumentParser(
        description=__doc__.split('\n', maxsplit=1)[0])
    sub = ap.add_subparsers(dest='what', required=True)
    p = sub.add_parser('chunks', help="list a DAT file's chunks")
    p.add_argument('dat')
    p = sub.add_parser('check', help='dumped meshes against the files')
    p.add_argument('dump', help='chars_*.xicd (host/scene_chars_dump.inc)')
    p.add_argument('res', help='its chars_*.res')
    p.add_argument('dats', nargs='+', help='the DAT files to look in')
    p = sub.add_parser('skeletons', help='dumped palettes against sk2')
    p.add_argument('dump', help='chars_*.xicd')
    p.add_argument('res', help='its chars_*.res')
    p.add_argument('dats', nargs='+', help='the DAT files to look in')
    a = ap.parse_args()
    if a.what == 'check':
        check(a.dump, a.res, a.dats)
        return
    if a.what == 'skeletons':
        check_skeletons(a.dump, a.res, a.dats)
        return
    with open(a.dat, 'rb') as f:
        data = f.read()
    if a.what == 'chunks':
        for at, name, typ, size in chunks(data):
            kind = CHUNK_TYPES.get(typ, '')
            print(f'{at:#08x} {name!r:8} type {typ:#04x} {kind:4} '
                  f'size {size:#x}')


if __name__ == '__main__':
    sys.exit(main())
