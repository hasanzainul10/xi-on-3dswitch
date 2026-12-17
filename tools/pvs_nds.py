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
and round it at the camera's turns, tilts and distances. Triangles
that are cut out or blended hide nothing, and the groups near the cell
are always seen, so a cell sees more than it should rather than
less.
"""
import concurrent.futures
import os

import moderngl
import numpy as np

import gpu_raster

# a cell's side, the squares it is made of (yalms)
CELL_YALMS = 8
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
    rows, cols, _ = floors.levels.shape
    found = {}
    for r in range(rows):
        for c in range(cols):
            for level in floors.levels[r, c]:
                if np.isnan(level):
                    continue
                x = int(np.floor((floors.x0 + c) / CELL_YALMS))
                z = int(np.floor((floors.z0 + r) / CELL_YALMS))
                levels = found.setdefault((x, z), [])
                for k, have in enumerate(levels):
                    if abs(have - level) < SAME_LEVEL:
                        levels[k] = max(have, level)
                        break
                else:
                    levels.append(float(level))
    return [(x, z, level) for (x, z), levels in sorted(found.items())
            for level in levels]


def eyes_of(cell):
    """A cell's eye points (yalms)."""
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
                out.append(chest + away * np.array(
                    (-np.sin(t) * np.cos(tilt), -np.sin(tilt),
                     -np.cos(t) * np.cos(tilt))))
    return out


def seen_groups_here(corners, group, see_through, cells, progress=None):
    """seen_groups() in this process."""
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
        views = [look(eye, forward, up) for eye in eyes_of(cell)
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
            for f, view in enumerate(views):
                fbo.viewport = (f % ACROSS * FACE, f // ACROSS * FACE, FACE,
                                FACE)
                prog['view'].write(view)
                vao.render(moderngl.TRIANGLES)
            got = np.frombuffer(ids.read(), np.uint32)
            got = np.unique(got[got > 0]) - 1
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
    return out


def seen_chunk(job):
    """One piece of seen_groups()'s cells, in a worker process."""
    return seen_groups_here(*job)


def seen_groups(corners, group, see_through, cells, progress=None):
    """For each cell, the groups (numbers in group, one a triangle) seen
    from it, as a sorted array. PVS_WORKERS processes share the cells."""
    workers = int(os.environ.get('PVS_WORKERS', '1'))
    if workers <= 1 or len(cells) < workers * 16:
        return seen_groups_here(corners, group, see_through, cells, progress)
    pieces = np.array_split(np.arange(len(cells)), workers * 4)
    jobs = [(corners, group, see_through, [cells[i] for i in piece])
            for piece in pieces if len(piece)]
    out = []
    with concurrent.futures.ProcessPoolExecutor(workers) as pool:
        for part in pool.map(seen_chunk, jobs):
            out.extend(part)
            if progress:
                progress(len(out), len(cells))
    return out
