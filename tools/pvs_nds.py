"""Which of a zone's groups can be seen from where the player stands.

The DS draws a couple of thousand triangles a frame, and most of a
town's in front of the camera are hidden behind walls, floors and
houses. So the zone's walkable floor (the navmesh's squares) is cut
into CELL_YALMS columns, one for each floor level in them, and from
each a few eye points draw the zone round them on the GPU, a cube's six
faces each, with each triangle's number as its colour. The groups whose
triangles are drawn anywhere are those the cell sees.

The eye points are where the player's eyes and the camera behind them
can be: over the cell's middle and corners, higher over its middle,
and round it at the camera's turns, tilts and distances. The DS pulls
its camera in front of a wall that is behind the player, so a camera
point stops at the first wall between it and the cell's middle. Triangles
that are cut out or blended hide nothing, and the groups near the cell
are always seen, so a cell sees more than it should rather than
less.

This is the slowest part of a zone's build, so what the cells see can
be kept in a folder of tables, <name>-<key>.npz each. The key is a hash
of the triangles, their groups, the cells and the settings here, so a
table made on another PC is used only when every input is the same.
A table holds group numbers only, nothing of the game's art.
"""
import concurrent.futures
import hashlib
import os
import time

import moderngl
import numpy as np

import gpu_raster

# raised when what is drawn changes in a way the settings below do not
# show, so tables made before are not used
TABLE_VERSION = 2
# a cell's side, the squares it is made of (yalms)
CELL_YALMS = 4
# floor levels nearer than this in a cell are one (yalms)
SAME_LEVEL = 2.0
# how far the camera sees, and a little more, and its nearest (yalms)
FAR = 32.0
NEAR = 0.1
# a cube face's pixels, and the faces across the texture they are all
# drawn into, a cell's eye points' together
FACE = 64
ACROSS = 18
# the groups always seen: those within this of the cell (yalms)
NEAR_ALWAYS = 6.0
# the eye points over a cell's floor (yalms, the game's y grows down):
# x and z from its middle as a share of its side, and height
EYES = ((0, 0, 1), (-0.45, -0.45, 1), (0.45, -0.45, 1), (-0.45, 0.45, 1),
        (0.45, 0.45, 1), (0, 0, 4))
# and round it, where the camera can stand behind the player: looking
# at their chest (CHEST yalms up) from every eighth of a turn, at these
# tilts (degrees) and distances (yalms)
CHEST = 1.0
TURNS = 8
TILTS = (15.0, 35.0, 55.0)
AWAYS = (5.0, 10.0)
# a camera point stops this short of a wall (yalms), and one that would
# stop nearer the chest than WALL_NEAREST is left where it is, as the
# middle is then in a wall and the player stands elsewhere in the cell
WALL_GAP = 0.5
WALL_NEAREST = 0.5

VS = '''
#version 330
in vec3 place;
uniform mat4 view;
void main() { gl_Position = view * vec4(place, 1.0); }
'''
FS = '''
#version 330
out uint id;
void main() { id = uint(gl_PrimitiveID + 1); }
'''

# a cube's faces: forward and up of each
FACES = (((1, 0, 0), (0, -1, 0)), ((-1, 0, 0), (0, -1, 0)),
         ((0, 0, 1), (0, -1, 0)), ((0, 0, -1), (0, -1, 0)),
         ((0, 1, 0), (0, 0, 1)), ((0, -1, 0), (0, 0, 1)))


def look(eye, forward, up):
    """A 90 degree view from eye, as an OpenGL matrix (column order)."""
    f = np.array(forward, float)
    u = np.array(up, float)
    r = np.cross(f, u)
    view = np.eye(4)
    view[0, :3], view[1, :3], view[2, :3] = r, u, -f
    view[:3, 3] = -view[:3, :3] @ eye
    proj = np.zeros((4, 4))
    proj[0, 0] = proj[1, 1] = 1.0
    proj[2, 2] = -(FAR + NEAR) / (FAR - NEAR)
    proj[2, 3] = -2 * FAR * NEAR / (FAR - NEAR)
    proj[3, 2] = -1.0
    return (proj @ view).T.astype('f4').tobytes()


def cells_of(floors):
    """The walkable cells: (column, row, floor level) each, the level the
    lowest of those in the cell near it."""
    # the floors in row, column and level order, as the merging needs
    r, c, k = np.nonzero(~np.isnan(floors.levels))
    xs = np.floor((floors.x0 + c) / CELL_YALMS).astype(int)
    zs = np.floor((floors.z0 + r) / CELL_YALMS).astype(int)
    found = {}
    for x, z, level in zip(xs.tolist(), zs.tolist(),
                           floors.levels[r, c, k]):
        levels = found.setdefault((x, z), [])
        for i, have in enumerate(levels):
            if abs(have - level) < SAME_LEVEL:
                levels[i] = max(have, level)
                break
        else:
            levels.append(float(level))
    return [(x, z, level) for (x, z), levels in sorted(found.items())
            for level in levels]


def clear_part(start, way, walls):
    """The share of the segment from start along way before it meets one
    of walls, triangles as (n, 3, 3) corners, or 1."""
    a = walls[:, 0]
    e1, e2 = walls[:, 1] - a, walls[:, 2] - a
    p = np.cross(way, e2)
    det = (e1 * p).sum(1)
    ok = np.abs(det) > 1e-9
    inv = np.where(ok, 1 / np.where(ok, det, 1), 0)
    t = start - a
    u = (t * p).sum(1) * inv
    q = np.cross(t, e1)
    v = (q * way).sum(1) * inv
    s = (e2 * q).sum(1) * inv
    hit = ok & (u >= 0) & (v >= 0) & (u + v <= 1) & (s > 0) & (s < 1)
    return float(s[hit].min()) if hit.any() else 1.0


def eyes_of(cell, walls=None):
    """A cell's eye points (yalms). With walls, the solid triangles near
    it as (n, 3, 3) corners, the camera points stop at them."""
    x, z, level = cell
    mid = np.array([(x + 0.5) * CELL_YALMS, level, (z + 0.5) * CELL_YALMS])
    out = [mid + (dx * CELL_YALMS, -h, dz * CELL_YALMS)
           for dx, dz, h in EYES]
    chest = mid - (0, CHEST, 0)
    for a in range(TURNS):
        t = a * 2 * np.pi / TURNS
        for tilt in np.radians(TILTS):
            for away in AWAYS:
                # back along the camera's forward, up as the game's -y
                way = away * np.array(
                    (-np.sin(t) * np.cos(tilt), -np.sin(tilt),
                     -np.cos(t) * np.cos(tilt)))
                if walls is not None and len(walls):
                    reach = clear_part(chest, way, walls) * away - WALL_GAP
                    if WALL_NEAREST <= reach < away:
                        way = way * (reach / away)
                out.append(chest + way)
    return out


def seen_groups_here(corners, group, see_through, cells, progress=None,
                     times=None):
    """seen_groups() in this process. Adds the seconds it spent drawing,
    reading back and on the rest to times, when given."""
    started = time.time()
    drawing = reading = 0.0
    ctx, _ = gpu_raster.context()
    prog = ctx.program(vertex_shader=VS, fragment_shader=FS)
    faces = (len(EYES) + TURNS * len(TILTS) * len(AWAYS)) * len(FACES)
    down = (faces + ACROSS - 1) // ACROSS
    size = (FACE * ACROSS, FACE * down)
    ids = ctx.texture(size, 1, dtype='u4')
    depth = ctx.depth_texture(size)
    fbo = ctx.framebuffer([ids], depth)
    vbo = ctx.buffer(corners.reshape(-1, 3).astype('f4').tobytes())
    mid = corners.mean(axis=1)
    # a strip of triangles by x, so a cell tests only those near it
    by_x = np.argsort(mid[:, 0], kind='stable')
    sorted_x = mid[by_x, 0]
    zero = np.zeros(size[0] * size[1], np.uint32).tobytes()
    ctx.enable(moderngl.DEPTH_TEST)
    out = []
    for n, cell in enumerate(cells):
        x, z, level = cell
        centre = np.array([(x + 0.5) * CELL_YALMS, level,
                           (z + 0.5) * CELL_YALMS])
        reach = FAR + CELL_YALMS
        lo, hi = np.searchsorted(sorted_x, [centre[0] - reach,
                                            centre[0] + reach])
        strip = np.sort(by_x[lo:hi])
        gap = np.abs(mid[strip] - centre).max(axis=1) < reach
        strip = strip[gap]
        lists = [strip[~see_through[strip]], strip[see_through[strip]]]
        chest = centre - (0, CHEST, 0)
        # the solid triangles whose box meets the cube the camera is in
        box = corners[lists[0]]
        walls = lists[0][((box.min(axis=1) < chest + max(AWAYS)) &
                          (box.max(axis=1) > chest - max(AWAYS))).all(1)]
        views = [look(eye, forward, up)
                 for eye in eyes_of(cell, corners[walls])
                 for forward, up in FACES]
        hit = np.zeros(len(corners), bool)
        fbo.use()
        fbo.clear(depth=1.0)
        for k, tris in enumerate(lists):
            if tris.size == 0:
                continue
            index = ctx.buffer((tris[:, None] * 3 +
                                np.arange(3)).astype('u4').tobytes())
            vao = ctx.vertex_array(prog, [(vbo, '3f', 'place')],
                                   index_buffer=index, index_element_size=4)
            ids.write(zero)
            # the see-through hide nothing: drawn over the rest, unwritten
            fbo.depth_mask = k == 0
            t0 = time.time()
            for f, view in enumerate(views):
                fbo.viewport = (f % ACROSS * FACE, f // ACROSS * FACE, FACE,
                                FACE)
                prog['view'].write(view)
                vao.render(moderngl.TRIANGLES)
            # the GPU draws behind the calls: wait, so drawing and
            # reading back are timed apart
            ctx.finish()
            t1 = time.time()
            got = np.frombuffer(ids.read(), np.uint32)
            got = np.unique(got[got > 0]) - 1
            drawing += t1 - t0
            reading += time.time() - t1
            hit[tris[got]] = True
            vao.release()
            index.release()
        fbo.depth_mask = True
        close = strip[np.abs(mid[strip] - centre).max(axis=1) <
                      NEAR_ALWAYS + CELL_YALMS / 2]
        hit[close] = True
        out.append(np.unique(group[hit]))
        if progress and n % 200 == 0:
            progress(n, len(cells))
    for thing in (prog, ids, depth, fbo, vbo):
        thing.release()
    if times is not None:
        times['drawing'] += drawing
        times['reading'] += reading
        times['rest'] += time.time() - started - drawing - reading
    return out


def seen_chunk(job):
    """One piece of seen_groups()'s cells, in a worker process, and its
    times."""
    times = dict.fromkeys(('drawing', 'reading', 'rest'), 0.0)
    return seen_groups_here(*job, times=times), times


def key_of(corners, group, see_through, cells):
    """A table's name for these inputs: a hash of them and of the
    settings above, so a table is used only where it is right."""
    h = hashlib.sha256()
    h.update(repr((TABLE_VERSION, CELL_YALMS, SAME_LEVEL, FAR, NEAR, FACE,
                   ACROSS, NEAR_ALWAYS, EYES, CHEST, TURNS, TILTS, AWAYS,
                   WALL_GAP, WALL_NEAREST, FACES,
                   cells)).encode())
    for a in (corners, group, see_through):
        a = np.ascontiguousarray(a)
        h.update(f'{a.dtype.str}{a.shape}'.encode())
        h.update(a.tobytes())
    return h.hexdigest()[:32]


def read_table(path, count):
    """A table's groups seen, one array a cell, or None when it is not
    for count cells."""
    with np.load(path) as f:
        sizes, groups = f['sizes'], f['groups']
    if len(sizes) != count or sizes.sum() != len(groups):
        return None
    return np.split(groups.astype(np.int64), np.cumsum(sizes)[:-1])


def write_table(path, seen):
    """Writes a table, whole or not at all."""
    sizes = np.array([len(s) for s in seen], np.uint32)
    groups = (np.concatenate(seen) if seen else np.zeros(0)).astype(
        np.uint32)
    with open(path + '.tmp', 'wb') as f:
        np.savez_compressed(f, sizes=sizes, groups=groups)
    os.replace(path + '.tmp', path)


def seen_groups(corners, group, see_through, cells, progress=None,
                tables=None, name='zone'):
    """For each cell, the groups (numbers in group, one a triangle) seen
    from it, as a sorted array. With tables, a folder, the table there
    for these inputs is read when there is one, and written when not.
    PVS_WORKERS processes share the cells, one a CPU thread without
    it."""
    path = None
    if tables:
        path = os.path.join(
            tables, f'{name}-{key_of(corners, group, see_through, cells)}'
            '.npz')
        if os.path.exists(path):
            seen = read_table(path, len(cells))
            if seen is not None:
                print(f'sights: from {path}', flush=True)
                return seen
    seen = seen_here(corners, group, see_through, cells, progress)
    if path:
        os.makedirs(tables, exist_ok=True)
        write_table(path, seen)
        print(f'sights: written to {path}', flush=True)
    return seen


def seen_here(corners, group, see_through, cells, progress=None):
    """seen_groups() worked out on the GPU."""
    workers = int(os.environ.get('PVS_WORKERS', os.cpu_count() or 1))
    times = dict.fromkeys(('drawing', 'reading', 'rest'), 0.0)
    if workers <= 1 or len(cells) < workers * 16:
        out = seen_groups_here(corners, group, see_through, cells, progress,
                               times)
    else:
        pieces = np.array_split(np.arange(len(cells)), workers * 4)
        jobs = [(corners, group, see_through, [cells[i] for i in piece])
                for piece in pieces if len(piece)]
        out = []
        with concurrent.futures.ProcessPoolExecutor(workers) as pool:
            for part, spent in pool.map(seen_chunk, jobs):
                out.extend(part)
                for k, v in spent.items():
                    times[k] += v
                if progress:
                    progress(len(out), len(cells))
    drawing, reading, rest = (times[k] for k in ('drawing', 'reading', 'rest'))
    print(f'sights: drawing {drawing:.0f} s, reading back '
          f'{reading:.0f} s, the rest {rest:.0f} s, '
          f'{workers} worker(s) together', flush=True)
    return out
