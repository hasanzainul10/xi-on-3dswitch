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
in vec2 kind;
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
in vec3 v_place;
in vec2 v_uv;
in vec4 v_colour;
in float v_depth;
flat in int v_level;
flat in int v_mat;
layout(location = 0) out vec4 colour;
layout(location = 1) out float depth;
void main() {
    if (cutting != 0) {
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

    def __init__(self, scene, k, rules):
        self.scene, self.k = scene, k
        alpha_test, blended_bit, alpha_ref, self.sky, self.layers = rules
        self.ctx, _ = gpu_raster.context()
        ctx = self.ctx
        self.program = ctx.program(vertex_shader=VERTEX,
                                   fragment_shader=FRAGMENT)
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
        self.textures = {}
        levels = self.levels_of(order)
        corners = len(order) * 3
        data = np.zeros((corners, 11), np.float32)
        data[:, 0:3] = scene.corners[order].reshape(-1, 3)
        data[:, 3:5] = scene.uv[order].reshape(-1, 2)
        data[:, 5:9] = scene.colours[order].reshape(-1, 4)
        data[:, 9] = np.repeat(levels, 3)
        data[:, 10] = np.repeat(scene.mat[order], 3)
        self.vbo = ctx.buffer(data.tobytes())
        self.ibo = ctx.buffer(reserve=corners * 4)
        self.vao = ctx.vertex_array(self.program, [
            (self.vbo, '3f 2f 4f 2f', 'place', 'uv', 'colour', 'kind')],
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
        z = scene.depth[keep]
        lo, hi = float(z.min()) - 1.0, float(z.max()) + 1.0
        p['depths'].value = (lo, hi)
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
        ctx, p = self.ctx, self.program
        fw, fh = w * k, h * k
        p['start'].value = (x0 * k, y0 * k)
        p['size'].value = (fw, fh)
        self.floors.use(location=1)
        runs = self.runs_in(x0, y0, w, h)
        out = []
        for layer, fbo in enumerate(self.frame(fw, fh)):
            fbo.use()
            fbo.clear(*self.sky, 0.0, depth=1.0)
            fbo.color_attachments[1].write(
                np.full((fh, fw), FAR, np.float32).tobytes())
            p['cutting'].value = 1 if layer == 0 else 0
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
            out.append((colour.astype(np.float64)
                        .reshape(h, k, w, k, 3).mean(axis=(1, 3)),
                        depth.reshape(h, k, w, k).min(axis=(1, 3))))
        return out
