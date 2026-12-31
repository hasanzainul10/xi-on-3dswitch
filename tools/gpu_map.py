"""Draws a zone's map chunks on the GPU, as tools/map_nds.py's Scene
does on the CPU.

The same two layers come out: the cut one and the whole one, each a
colour and a depth along the camera for every pixel, drawn k times as
fine and shrunk. The rules are the CPU's:
  - each triangle samples its texture at one mip level, picked by how
    many texels fall on a pixel, nearest and wrapping;
  - vertex colours light up to twice the texture;
  - alpha tested materials drop texels at ALPHA_REF and under;
  - blended ones go over what is there, far to near, without hiding
    what is behind them;
  - the cut layer drops each pixel more than the cut above the floor
    under it (map_nds.Floors.height_over), looked up per pixel.

It also draws a room's two layers, as tools/rooms_nds.py's RoomScene
does: MapScene.room() swaps the cut for the room's own rules.

The zone is sent to the GPU once a process. It needs moderngl and an
OpenGL 3.3 driver, as tools/gpu_raster.py does.
"""
import math

import numpy as np

import gpu_raster

VERTEX = '''
#version 330
in vec3 place;
in vec2 uv;
in vec4 colour;
in vec3 kind;
uniform vec3 right;
uniform vec3 up;
uniform vec3 forward;
uniform vec2 start;
uniform vec2 size;
uniform float px;
uniform vec2 depths;
out vec3 v_place;
out vec2 v_uv;
out vec4 v_colour;
out float v_depth;
flat out int v_level;
flat out int v_mat;
flat out int v_shape;
void main() {
    float sx = (dot(place, right) * px - start.x);
    float sy = (-dot(place, up) * px - start.y);
    float z = dot(place, forward);
    gl_Position = vec4(sx / size.x * 2.0 - 1.0, 1.0 - sy / size.y * 2.0,
                       (z - depths.x) / (depths.y - depths.x) * 2.0 - 1.0,
                       1.0);
    v_place = place;
    v_uv = uv;
    v_colour = colour;
    v_depth = z;
    v_level = int(kind.x);
    v_mat = int(kind.y);
    v_shape = int(kind.z);
}
'''

FRAGMENT = '''
#version 330
uniform sampler2D tex;
uniform sampler2D floors;
uniform vec2 floors_at;
uniform float cut;
uniform int cutting;
uniform int blended;
uniform int alpha_test;
uniform float alpha_ref;
uniform int layer;
uniform int room;
uniform sampler2D foot_level;
uniform sampler2D foot_field;
uniform vec2 foot_at;
uniform float room_cut;
uniform float rim;
uniform float cap;
uniform float walls_out;
uniform float outside_below;
uniform float below;
uniform float outside_field;
uniform vec3 forward;
uniform vec4 hide[32];
uniform int hides;
uniform vec2 door[128];
uniform int doors;
uniform float door_reach;
uniform float span;
in vec3 v_place;
in vec2 v_uv;
in vec4 v_colour;
in float v_depth;
flat in int v_level;
flat in int v_mat;
flat in int v_shape;
layout(location = 0) out vec4 colour;
layout(location = 1) out float depth;
float level_at(vec2 xz) {
    ivec2 n = textureSize(foot_level, 0);
    ivec2 sq = clamp(ivec2(floor(xz - foot_at)), ivec2(0), n - 1);
    return texelFetch(foot_level, sq, 0).r;
}
/* scipy's map_coordinates, order 1, mode constant */
float inside_at(vec2 xz) {
    ivec2 n = textureSize(foot_field, 0);
    vec2 f = xz - foot_at - 0.5;
    if (f.x < 0.0 || f.y < 0.0 || f.x > float(n.x - 1) ||
        f.y > float(n.y - 1))
        return outside_field;
    ivec2 i = min(ivec2(floor(f)), n - 2);
    vec2 t = f - vec2(i);
    float a = texelFetch(foot_field, i, 0).r;
    float b = texelFetch(foot_field, i + ivec2(1, 0), 0).r;
    float c = texelFetch(foot_field, i + ivec2(0, 1), 0).r;
    float d = texelFetch(foot_field, i + ivec2(1, 1), 0).r;
    return mix(mix(a, b, t.x), mix(c, d, t.x), t.y);
}
/* rooms_nds.RoomScene.masks: whether the pixel is in this layer */
bool in_room() {
    vec2 xz = v_place.xz;
    float above = level_at(xz) - v_place.y;
    float deep = inside_at(xz);
    bool near;
    if (v_shape == 1)
        near = deep > -walls_out && above >= -outside_below;
    else if (v_shape == 2)
        near = deep > -1.0 && (deep > 0.0 || above >= -outside_below);
    else
        near = deep > 0.0;
    bool keep = near && above <= room_cut && above >= -below;
    for (int k = 0; k < hides; k++)
        if (xz.x >= hide[k].x && xz.x < hide[k].z && xz.y >= hide[k].y &&
            xz.y < hide[k].w)
            keep = false;
    float t = above / forward.y;
    bool hidden = inside_at(xz + t * forward.xz) > 0.0;
    if (doors > 0) {
        float gap = 1e30;
        for (int k = 0; k < doors; k++)
            gap = min(gap, distance(xz, door[k]));
        if (gap < door_reach && gap >= span)
            hidden = false;
    }
    bool edge = deep < 1.0 && hidden;
    if (edge && above > rim)
        keep = false;
    float top = edge ? rim : room_cut;
    return layer == 0 ? keep : keep && above > top - cap;
}
void main() {
    if (room != 0 && !in_room())
        discard;
    if (room == 0 && cutting != 0) {
        ivec2 n = textureSize(floors, 0);
        ivec2 sq = clamp(ivec2(v_place.xz - floors_at), ivec2(0), n - 1);
        float floor_y = texelFetch(floors, sq, 0).r;
        if (!isnan(floor_y) && floor_y - v_place.y > cut)
            discard;
    }
    ivec2 n = textureSize(tex, v_level);
    vec2 at = mod(floor(v_uv * vec2(n)), vec2(n));
    vec4 texel = texelFetch(tex, ivec2(at), v_level);
    if ((v_mat & alpha_test) != 0 && texel.a <= alpha_ref)
        discard;
    vec3 rgb = clamp(texel.rgb * v_colour.rgb / 128.0, 0.0, 255.0);
    float a = 1.0;
    if (blended != 0)
        a = clamp(texel.a * v_colour.a * 4.0 / (255.0 * 255.0), 0.0, 1.0);
    colour = vec4(rgb, a);
    depth = v_depth;
}
'''

FAR = 1e30
# the sizes of FRAGMENT's hide and door arrays
MAX_HIDE, MAX_DOORS = 32, 128


def room_fits(hide, doors):
    """Whether a room's hide boxes and door points fit FRAGMENT."""
    return (len(np.reshape(hide, (-1, 4))) <= MAX_HIDE and
            len(np.reshape(doors, (-1, 2))) <= MAX_DOORS)


def floor_grid(floors):
    """Each square's floor as height_over uses it: its lowest level,
    else in_front's, NaN for none."""
    lv = floors.levels
    lowest = np.where(np.isnan(lv), -np.inf, lv).max(axis=-1)
    grid = np.where(np.isfinite(lowest), lowest, floors.front)
    return np.ascontiguousarray(grid, np.float32)


class MapScene:
    """map_nds.Scene's draw(), on the GPU. rules are map_nds's material
    bits and alpha test (ALPHA_TEST, BLENDED, ALPHA_REF), its SKY and
    its layers."""

    def __init__(self, scene, k, rules, shared=None):
        """shared is a dict kept between scenes of one zone: its
        program and its textures are made once. The program's settings
        are the last scene's made, so draw a scene before making the
        next."""
        self.scene, self.k = scene, k
        alpha_test, blended_bit, alpha_ref, self.sky, self.layers = rules
        self.ctx, _ = gpu_raster.context()
        ctx = self.ctx
        if shared is None:
            shared = {}
        if 'program' not in shared:
            shared['program'] = ctx.program(vertex_shader=VERTEX,
                                            fragment_shader=FRAGMENT)
            shared['textures'] = {}
        self.program = shared['program']
        self.textures = shared['textures']
        keep = np.nonzero(~scene.unlit)[0]
        blended = (scene.mat[keep] & blended_bit) != 0
        solid = keep[~blended]
        solid = solid[np.argsort(scene.tex[solid], kind='stable')]
        late = keep[blended]
        late = late[np.argsort(-scene.depth[late].mean(axis=1),
                               kind='stable')]
        order = np.concatenate([solid, late])
        self.order_tex = scene.tex[order]
        self.solid = len(solid)
        # each triangle's box on the map, to pick a chunk's
        self.box = np.stack([scene.sx[order].min(1), scene.sx[order].max(1),
                             scene.sy[order].min(1), scene.sy[order].max(1)])
        levels = self.levels_of(order)
        corners = len(order) * 3
        data = np.zeros((corners, 12), np.float32)
        data[:, 0:3] = scene.corners[order].reshape(-1, 3)
        data[:, 3:5] = scene.uv[order].reshape(-1, 2)
        data[:, 5:9] = scene.colours[order].reshape(-1, 4)
        data[:, 9] = np.repeat(levels, 3)
        data[:, 10] = np.repeat(scene.mat[order], 3)
        if hasattr(scene, 'upright'):
            shape = np.where(scene.upright[order], 1,
                             np.where(scene.flat[order], 2, 0))
            data[:, 11] = np.repeat(shape, 3)
        self.vbo = ctx.buffer(data.tobytes())
        self.ibo = ctx.buffer(reserve=corners * 4)
        self.vao = ctx.vertex_array(self.program, [
            (self.vbo, '3f 2f 4f 3f', 'place', 'uv', 'colour', 'kind')],
                                    index_buffer=self.ibo,
                                    index_element_size=4)
        grid = floor_grid(scene.floors)
        self.floors = ctx.texture((grid.shape[1], grid.shape[0]), 1,
                                  grid.tobytes(), dtype='f4')
        self.floors.filter = (gpu_raster.moderngl.NEAREST,) * 2
        right, up, forward = scene.basis
        p = self.program
        p['right'].value = tuple(right)
        p['up'].value = tuple(up)
        p['forward'].value = tuple(forward)
        p['px'].value = scene.scale * k
        p['cut'].value = scene.cut
        p['floors_at'].value = (scene.floors.x0, scene.floors.z0)
        p['alpha_test'].value = alpha_test
        p['alpha_ref'].value = alpha_ref
        p['tex'].value = 0
        p['floors'].value = 1
        p['foot_level'].value = 2
        p['foot_field'].value = 3
        p['room'].value = 0
        self.foot = []
        z = scene.depth[keep]
        lo, hi = float(z.min()) - 1.0, float(z.max()) + 1.0
        p['depths'].value = (lo, hi)
        self.frames = {}

    def room(self, foot, rules):
        """Draws as rooms_nds.RoomScene.masks does: foot is the room's
        Footprint, rules (cut, rim, cap, walls_out, outside_below, below,
        hide boxes, doors, door, span)."""
        cut, rim, cap, walls_out, outside_below, below, hide, doors, \
            door, span = rules
        hide = np.array(hide, np.float32).reshape(-1, 4)
        doors = np.array(doors, np.float32).reshape(-1, 2)
        if not room_fits(hide, doors):
            raise ValueError(f'{len(hide)} hide boxes and {len(doors)} '
                             'doors are too many')
        p, ctx = self.program, self.ctx
        for grid in (foot.level, foot.field):
            grid = np.ascontiguousarray(grid, np.float32)
            tex = ctx.texture((grid.shape[1], grid.shape[0]), 1,
                              grid.tobytes(), dtype='f4')
            tex.filter = (gpu_raster.moderngl.NEAREST,) * 2
            self.foot.append(tex)
        p['foot_at'].value = (float(foot.x0), float(foot.z0))
        p['outside_field'].value = float(foot.cval)
        p['room'].value = 1
        p['room_cut'].value = cut
        p['rim'].value = rim
        p['cap'].value = cap
        p['walls_out'].value = walls_out
        p['outside_below'].value = outside_below
        p['below'].value = below
        p['hides'].value = len(hide)
        if len(hide):
            p['hide'].write(np.resize(hide, (32, 4)).tobytes())
        p['doors'].value = len(doors)
        if len(doors):
            p['door'].write(np.resize(doors, (128, 2)).tobytes())
        p['door_reach'].value = door
        p['span'].value = span

    def release(self):
        """Gives back this scene's own GPU memory, not the shared."""
        for item in (self.vao, self.vbo, self.ibo, self.floors, *self.foot):
            item.release()
        for frames in self.frames.values():
            for fbo in frames:
                for tex in (*fbo.color_attachments, fbo.depth_attachment):
                    tex.release()
                fbo.release()
        self.frames = {}

    def runs_in(self, x0, y0, w, h):
        """The triangles whose box meets the pixels from (x0, y0), w by
        h, in drawing order, written as the index buffer, and (texture,
        first, count, blended) for each stretch of them with one
        texture."""
        b = self.box
        pick = np.nonzero((b[1] >= x0) & (b[0] <= x0 + w) &
                          (b[3] >= y0) & (b[2] <= y0 + h))[0]
        if not len(pick):
            return []
        corners = (pick[:, None] * 3 + np.arange(3)).astype(np.uint32)
        self.ibo.write(corners.tobytes())
        tex = self.order_tex[pick]
        late = pick >= self.solid
        cut = np.nonzero((tex[1:] != tex[:-1]) | (late[1:] != late[:-1]))[0]
        starts = np.r_[0, cut + 1]
        ends = np.r_[cut + 1, len(pick)]
        return [(int(tex[a]), int(a), int(e - a), bool(late[a]))
                for a, e in zip(starts, ends)]

    def levels_of(self, order):
        """Each triangle's mip level, as map_nds.Scene.texels picks it."""
        s = self.scene
        k = self.k
        sx, sy = s.sx[order] * k, s.sy[order] * k
        area = np.abs((sx[:, 1] - sx[:, 0]) * (sy[:, 2] - sy[:, 0]) -
                      (sx[:, 2] - sx[:, 0]) * (sy[:, 1] - sy[:, 0]))
        uv = s.uv[order]
        uv_area = np.abs((uv[:, 1, 0] - uv[:, 0, 0]) *
                         (uv[:, 2, 1] - uv[:, 0, 1]) -
                         (uv[:, 2, 0] - uv[:, 0, 0]) *
                         (uv[:, 1, 1] - uv[:, 0, 1]))
        out = np.zeros(len(order), np.float32)
        for i, t in enumerate(s.tex[order]):
            levels = s.textures[int(t)]
            if levels is None:
                continue
            th, tw = levels[0].shape[:2]
            ratio = uv_area[i] * tw * th / max(area[i], 1e-9)
            out[i] = int(min(max(0.5 * math.log2(max(ratio, 1e-9)), 0),
                             len(levels) - 1))
        return out

    def texture(self, i):
        """A texture with the CPU's mip levels, made when first used; a
        plain grey one for a texture that does not decode."""
        if i in self.textures:
            return self.textures[i]
        levels = self.scene.textures[i]
        if levels is None:
            levels = [np.array([[[128.0, 128.0, 128.0, 255.0]]])]
        h, w = levels[0].shape[:2]
        tex = self.ctx.texture((w, h), 4, np.ascontiguousarray(
            levels[0], np.float32).tobytes(), dtype='f4')
        # the levels' room, then the CPU's own levels in it
        tex.build_mipmaps(0, len(levels) - 1)
        for n, img in enumerate(levels):
            tex.write(np.ascontiguousarray(img, np.float32).tobytes(),
                      level=n)
        tex.filter = (gpu_raster.moderngl.NEAREST_MIPMAP_NEAREST,
                      gpu_raster.moderngl.NEAREST)
        self.textures[i] = tex
        return tex

    def frame(self, fw, fh):
        """A layer's framebuffer of fw x fh: colour, depth along the
        camera, and the depth test's buffer. Two, made once a size."""
        if (fw, fh) not in self.frames:
            out = []
            for _ in range(self.layers):
                out.append(self.ctx.framebuffer(
                    color_attachments=[
                        self.ctx.texture((fw, fh), 4, dtype='f4'),
                        self.ctx.texture((fw, fh), 1, dtype='f4')],
                    depth_attachment=self.ctx.depth_texture((fw, fh))))
            self.frames[(fw, fh)] = out
        return self.frames[(fw, fh)]

    def draw(self, x0, y0, w, h, k):
        """As map_nds.Scene.draw."""
        if k != self.k:
            raise ValueError(f'drawn for supersample {self.k}, not {k}')
        return [(colour.reshape(h, k, w, k, 3).mean(axis=(1, 3)),
                 depth.reshape(h, k, w, k).min(axis=(1, 3)))
                for colour, depth in self.draw_fine(x0, y0, w, h)]

    def draw_fine(self, x0, y0, w, h):
        """The pixels from (x0, y0), w by h, at the scene's supersample:
        each layer's colours (h k, w k, 3) and depths, not shrunk."""
        ctx, p, k = self.ctx, self.program, self.k
        fw, fh = w * k, h * k
        p['start'].value = (x0 * k, y0 * k)
        p['size'].value = (fw, fh)
        self.floors.use(location=1)
        for n, tex in enumerate(self.foot):
            tex.use(location=2 + n)
        runs = self.runs_in(x0, y0, w, h)
        out = []
        for layer, fbo in enumerate(self.frame(fw, fh)):
            fbo.use()
            fbo.clear(*self.sky, 0.0, depth=1.0)
            fbo.color_attachments[1].write(
                np.full((fh, fw), FAR, np.float32).tobytes())
            p['cutting'].value = 1 if layer == 0 else 0
            p['layer'].value = layer
            ctx.enable(gpu_raster.moderngl.DEPTH_TEST)
            for tex, first, count, late in runs:
                if late:
                    ctx.enable(gpu_raster.moderngl.BLEND)
                    ctx.blend_func = (gpu_raster.moderngl.SRC_ALPHA,
                                      gpu_raster.moderngl.ONE_MINUS_SRC_ALPHA)
                    ctx.depth_mask = False
                    # what is behind a blended one keeps its depth
                    fbo.color_mask = ((True, True, True, False),
                                      (False, False, False, False))
                p['blended'].value = 1 if late else 0
                self.texture(tex).use(location=0)
                self.vao.render(first=first * 3, vertices=count * 3)
            ctx.disable(gpu_raster.moderngl.BLEND)
            ctx.depth_mask = True
            fbo.color_mask = ((True,) * 4, (True,) * 4)
            colour = np.frombuffer(
                fbo.read(components=4, dtype='f4', attachment=0),
                np.float32).reshape(fh, fw, 4)[::-1, :, :3]
            depth = np.frombuffer(
                fbo.read(components=1, dtype='f4', attachment=1),
                np.float32).reshape(fh, fw)[::-1].astype(np.float64)
            depth[depth >= FAR / 2] = np.inf
            out.append((colour.astype(np.float64), depth))
        return out


COVER_VERTEX = '''
#version 330
in vec3 place;
uniform vec2 start;
uniform vec2 size;
out float v_y;
void main() {
    vec2 at = (place.xz - start) / size * 2.0 - 1.0;
    gl_Position = vec4(at, 0.0, 1.0);
    v_y = place.y;
}
'''

COVER_FRAGMENT = '''
#version 330
uniform sampler2D low_levels;
uniform sampler2D high_levels;
uniform float low;
uniform float high;
in float v_y;
layout(location = 0) out vec4 first;
layout(location = 1) out vec4 second;
float over(float h) {
    float a = h - low, b = h - high;
    return !isnan(h) && v_y > min(a, b) && v_y < max(a, b) ? 1.0 : 0.0;
}
void main() {
    ivec2 p = ivec2(gl_FragCoord.xy);
    vec4 l0 = texelFetch(low_levels, p, 0);
    vec4 l1 = texelFetch(high_levels, p, 0);
    first = vec4(over(l0.x), over(l0.y), over(l0.z), over(l0.w));
    second = vec4(over(l1.x), over(l1.y), over(l1.z), over(l1.w));
}
'''


def covered(tris, levels, start, low, high):
    """For each square of levels (down, across, n), n 8 at most, a
    square yalm from start (x, z): which of its levels have one of tris
    (m, 3, 3) right over its middle, from low to high yalms above it
    (the game's y grows downward), as rooms_nds.hits() finds it.
    """
    ctx, _ = gpu_raster.context()
    down, across, n = levels.shape
    padded = np.full((down, across, 8), np.nan, np.float32)
    padded[..., :n] = levels
    program = ctx.program(vertex_shader=COVER_VERTEX,
                          fragment_shader=COVER_FRAGMENT)
    textures = [ctx.texture((across, down), 4,
                            np.ascontiguousarray(padded[..., k:k + 4])
                            .tobytes(), dtype='f4') for k in (0, 4)]
    targets = [ctx.texture((across, down), 4, dtype='f4') for _ in range(2)]
    fbo = ctx.framebuffer(color_attachments=targets)
    vbo = ctx.buffer(np.ascontiguousarray(tris, np.float32).tobytes())
    vao = ctx.vertex_array(program, [(vbo, '3f', 'place')])
    for k, tex in enumerate(textures):
        tex.filter = (gpu_raster.moderngl.NEAREST,) * 2
        tex.use(location=k)
    program['low_levels'].value = 0
    program['high_levels'].value = 1
    program['low'].value = low
    program['high'].value = high
    program['start'].value = tuple(map(float, start))
    program['size'].value = (float(across), float(down))
    fbo.use()
    fbo.clear(0.0, 0.0, 0.0, 0.0)
    ctx.disable(gpu_raster.moderngl.DEPTH_TEST)
    ctx.enable(gpu_raster.moderngl.BLEND)
    ctx.blend_equation = gpu_raster.moderngl.MAX
    vao.render()
    ctx.blend_equation = gpu_raster.moderngl.FUNC_ADD
    ctx.disable(gpu_raster.moderngl.BLEND)
    out = np.concatenate([
        np.frombuffer(fbo.read(components=4, dtype='f4', attachment=k),
                      np.float32).reshape(down, across, 4)
        for k in range(2)], axis=-1)[..., :n] > 0.5
    for item in (vao, vbo, fbo, program, *targets, *textures):
        item.release()
    return out


SEGMENTS = '''
#version 430
layout(local_size_x = 64) in;
layout(std430, binding = 0) readonly buffer Tris { vec4 tri[]; };
layout(std430, binding = 1) readonly buffer Starts { int start[]; };
layout(std430, binding = 2) readonly buffer Members { int member[]; };
layout(std430, binding = 3) readonly buffer Segments { vec4 seg[]; };
layout(std430, binding = 4) writeonly buffer Hits { int hit[]; };
uniform vec2 origin;
uniform float bucket;
uniform ivec2 buckets;
uniform int count;
bool crosses(vec3 a, vec3 b, int t) {
    vec3 v0 = tri[3 * t].xyz;
    vec3 e1 = tri[3 * t + 1].xyz - v0;
    vec3 e2 = tri[3 * t + 2].xyz - v0;
    vec3 d = b - a;
    vec3 p = cross(d, e2);
    float det = dot(e1, p);
    if (abs(det) <= 1e-9)
        return false;
    float inv = 1.0 / det;
    vec3 s = a - v0;
    float u = dot(s, p) * inv;
    vec3 q = cross(s, e1);
    float v = dot(d, q) * inv;
    float k = dot(e2, q) * inv;
    return u >= 0.0 && v >= 0.0 && u + v <= 1.0 && k > 0.0 && k < 1.0;
}
void main() {
    int i = int(gl_GlobalInvocationID.x);
    if (i >= count)
        return;
    vec3 a = seg[2 * i].xyz, b = seg[2 * i + 1].xyz;
    ivec2 lo = clamp(ivec2(floor((min(a.xz, b.xz) - origin) / bucket)),
                     ivec2(0), buckets - 1);
    ivec2 hi = clamp(ivec2(floor((max(a.xz, b.xz) - origin) / bucket)),
                     ivec2(0), buckets - 1);
    for (int bz = lo.y; bz <= hi.y; bz++)
        for (int bx = lo.x; bx <= hi.x; bx++) {
            int c = bz * buckets.x + bx;
            for (int m = start[c]; m < start[c + 1]; m++)
                if (crosses(a, b, member[m])) {
                    hit[i] = 1;
                    return;
                }
        }
    hit[i] = 0;
}
'''


class Segments:
    """rooms_nds.hits() for many segments at once, on the GPU: the
    triangles in square buckets, and each segment tested against those
    in the buckets its box meets."""

    def __init__(self, tris, bucket):
        self.ctx = compute_context()
        ctx = self.ctx
        self.program = ctx.compute_shader(SEGMENTS)
        xz = tris[..., [0, 2]]
        self.origin = np.floor(xz.reshape(-1, 2).min(axis=0) / bucket) * \
            bucket
        lo = np.floor((xz.min(axis=1) - self.origin) / bucket).astype(int)
        hi = np.floor((xz.max(axis=1) - self.origin) / bucket).astype(int)
        self.buckets = hi.max(axis=0) + 1
        span = hi - lo + 1
        counts = span[:, 0] * span[:, 1]
        owner = np.repeat(np.arange(len(tris)), counts)
        # each pair's place in its triangle's run of buckets
        k = np.arange(counts.sum()) - np.repeat(np.cumsum(counts) - counts,
                                                counts)
        bx = lo[owner, 0] + k % span[owner, 0]
        bz = lo[owner, 1] + k // span[owner, 0]
        cell = bz * self.buckets[0] + bx
        order = np.argsort(cell, kind='stable')
        starts = np.searchsorted(cell[order],
                                 np.arange(self.buckets.prod() + 1))
        quads = np.zeros((len(tris), 3, 4), np.float32)
        quads[..., :3] = tris
        self.inputs = [ctx.buffer(quads.tobytes()),
                       ctx.buffer(starts.astype(np.int32).tobytes()),
                       ctx.buffer(owner[order].astype(np.int32).tobytes())]
        p = self.program
        p['origin'].value = tuple(map(float, self.origin))
        p['bucket'].value = float(bucket)
        p['buckets'].value = tuple(map(int, self.buckets))

    def hits(self, a, b):
        """Whether each segment a -> b (m, 3) crosses a triangle."""
        if len(a) == 0:
            return np.zeros(0, bool)
        segs = np.zeros((len(a), 2, 4), np.float32)
        segs[:, 0, :3], segs[:, 1, :3] = a, b
        segments = self.ctx.buffer(segs.tobytes())
        out = self.ctx.buffer(reserve=4 * len(a))
        for k, buf in enumerate(self.inputs + [segments, out]):
            buf.bind_to_storage_buffer(k)
        self.program['count'].value = len(a)
        self.program.run(group_x=(len(a) + 63) // 64)
        hit = np.frombuffer(out.read(), np.int32) != 0
        segments.release()
        out.release()
        return hit


def compute_context():
    """gpu_raster's context, which must be OpenGL 4.3 for compute
    shaders."""
    ctx, _ = gpu_raster.context()
    if ctx.version_code < 430:
        raise RuntimeError(f'OpenGL {ctx.version_code} has no compute '
                           'shaders')
    return ctx


def computes():
    """Whether compute shaders can run here."""
    if not gpu_raster.available():
        return False
    try:
        compute_context()
    except RuntimeError:
        return False
    return True
