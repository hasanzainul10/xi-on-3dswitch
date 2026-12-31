"""Draws a posed character's triangles on the GPU, as
tools/sprite_nds.py's rasterize() does on the CPU.

The same picture comes out: each pixel's colour (the texture lit in
STEPS by its normal), its depth along the camera, and which triangle is
there. The camera is straight-on (no perspective), so the GPU's
interpolation across a triangle is the CPU's.

It needs moderngl and an OpenGL 3.3 driver. available() says whether it
can run; sprite_nds.py falls back to the CPU when not.
"""
import functools

import numpy as np

try:
    import moderngl
except ImportError:  # the CPU draws instead
    moderngl = None

# lists of textures on the GPU by id, the last used at the end
UPLOADED = {}
UPLOADED_MOST = 4

VERTEX = '''
#version 330
in vec3 place;
in vec3 normal;
in vec2 uv;
in int tri;
uniform vec3 right;
uniform vec3 up;
uniform vec3 forward;
uniform vec2 origin;
uniform vec2 size;
uniform float px;
uniform vec2 depths;
out vec3 v_normal;
out vec2 v_uv;
out float v_depth;
flat out int v_tri;
void main() {
    float sx = origin.x + dot(place, right) * px;
    float sy = origin.y - dot(place, up) * px;
    float z = dot(place, forward);
    gl_Position = vec4(sx / size.x * 2.0 - 1.0, 1.0 - sy / size.y * 2.0,
                       (z - depths.x) / (depths.y - depths.x) * 2.0 - 1.0,
                       1.0);
    v_normal = normal;
    v_uv = uv;
    v_depth = z;
    v_tri = tri;
}
'''

FRAGMENT = '''
#version 330
uniform sampler2D tex;
uniform vec3 forward;
uniform vec3 light;
uniform vec3 cuts;
uniform vec3 shades;
uniform float gain;
in vec3 v_normal;
in vec2 v_uv;
in float v_depth;
flat in int v_tri;
layout(location = 0) out vec4 colour;
layout(location = 1) out float depth;
layout(location = 2) out int tri;
void main() {
    ivec2 n = textureSize(tex, 0);
    vec2 at = mod(floor(v_uv * vec2(n)), vec2(n));
    vec4 texel = texelFetch(tex, ivec2(at), 0);
    // sprite_nds.ALPHA_CUT, 0x45
    if (texel.a * 255.0 <= 69.0)
        discard;
    vec3 normal = v_normal;
    if (dot(normal, forward) > 0.0)
        normal = -normal;
    float lit = dot(normal, light) / max(length(normal), 1e-9);
    float shade = lit > cuts.x ? shades.x :
                  lit > cuts.y ? shades.y :
                  lit > cuts.z ? shades.z : shades.z;
    colour = vec4(clamp(texel.rgb * 255.0 * shade * gain, 0.0, 255.0),
                  1.0);
    depth = v_depth;
    tri = v_tri;
}
'''


@functools.lru_cache(maxsize=1)
def context():
    """The one OpenGL context of the process, and the character
    program. It is 4.3 where the driver has it, for compute shaders
    (tools/gpu_map.py), else 3.3: the tools share it, as moderngl
    draws in the context used last."""
    try:
        ctx = moderngl.create_standalone_context(require=430)
    except Exception:  # pylint: disable=broad-except
        ctx = moderngl.create_standalone_context(require=330)
    program = ctx.program(vertex_shader=VERTEX, fragment_shader=FRAGMENT)
    return ctx, program


def available():
    if moderngl is None:
        return False
    try:
        context()
    except Exception:  # pylint: disable=broad-except
        return False
    return True


class Textures:
    """A character's textures on the GPU, made once."""

    def __init__(self, ctx, images):
        self.items = []
        for img in images:
            img = np.ascontiguousarray(img, np.uint8)
            h, w = img.shape[:2]
            tex = ctx.texture((w, h), 4, img.tobytes())
            tex.filter = (moderngl.NEAREST, moderngl.NEAREST)
            self.items.append(tex)

    def release(self):
        for tex in self.items:
            tex.release()


def textures_of(ch):
    """ch's textures on the GPU. The last few lists of textures drawn
    stay there, as one character is drawn many times and characters can
    share a list."""
    ctx, _ = context()
    key = id(ch.textures)
    if key in UPLOADED:
        UPLOADED[key] = UPLOADED.pop(key)
    else:
        # the list is held too, so no other one can get its id
        UPLOADED[key] = ch.textures, Textures(ctx, ch.textures)
        if len(UPLOADED) > UPLOADED_MOST:
            UPLOADED.pop(next(iter(UPLOADED)))[1].release()
    return UPLOADED[key][1]


@functools.lru_cache(maxsize=4)
def target(w, h):
    """A framebuffer of a size: colour, depth and triangle."""
    ctx, _ = context()
    return ctx.framebuffer([ctx.renderbuffer((w, h), 4, dtype='f4'),
                            ctx.renderbuffer((w, h), 1, dtype='f4'),
                            ctx.renderbuffer((w, h), 1, dtype='i4')],
                           ctx.depth_renderbuffer((w, h)))


def drawn_box(place, size, origin, px, right, up):
    """The pixels (x0, y0, x1, y1) corners can reach on a picture of a
    size, with a pixel to spare; None when they are all off it."""
    sx = origin[0] + place @ right * px
    sy = origin[1] - place @ up * px
    x0, x1 = max(int(sx.min()) - 1, 0), min(int(sx.max()) + 2, size[0])
    y0, y1 = max(int(sy.min()) - 1, 0), min(int(sy.max()) + 2, size[1])
    return (x0, y0, x1, y1) if x0 < x1 and y0 < y1 else None


def rasterize(ch, posed, size, origin, px, basis, light_gain, steps):
    """As sprite_nds.rasterize(): (colour RGBA u8, depth with inf where
    nothing is, triangle or -1), each (h, w)."""
    ctx, program = context()
    tris, normals = posed
    w, h = size
    right, up, forward = (np.asarray(v, np.float64) for v in basis)
    light = -forward * 0.5 + up * 0.7 - right * 0.5
    light /= np.linalg.norm(light)
    count = len(tris)
    z = tris.reshape(-1, 3) @ forward
    lo, hi = float(z.min()) - 1.0, float(z.max()) + 1.0
    place = tris.reshape(-1, 3).astype('f4')
    normal = normals.reshape(-1, 3).astype('f4')
    uv = np.asarray(ch.uv, 'f4').reshape(-1, 2)
    tri = np.repeat(np.arange(count, dtype='i4'), 3)
    order = np.argsort(np.asarray(ch.tex), kind='stable')
    corner = (order[:, None] * 3 + np.arange(3)).ravel()

    fbo = target(w, h)
    fbo.use()
    fbo.clear(0.0, 0.0, 0.0, 0.0, depth=1.0)
    ctx.enable(moderngl.DEPTH_TEST)
    ctx.disable(moderngl.CULL_FACE)
    for name, value in (('right', right), ('up', up), ('forward', forward),
                        ('light', light)):
        program[name].value = tuple(float(v) for v in value)
    program['origin'].value = (float(origin[0]), float(origin[1]))
    program['size'].value = (float(w), float(h))
    program['px'].value = float(px)
    program['depths'].value = (lo, hi)
    program['gain'].value = float(light_gain)
    cuts = [s[0] for s in steps] + [steps[-1][0]] * (3 - len(steps))
    shades = [s[1] for s in steps] + [steps[-1][1]] * (3 - len(steps))
    program['cuts'].value = tuple(cuts[:3])
    program['shades'].value = tuple(shades[:3])
    data = np.empty(len(corner), [('place', 'f4', 3), ('normal', 'f4', 3),
                                  ('uv', 'f4', 2), ('tri', 'i4')])
    data['place'], data['normal'] = place[corner], normal[corner]
    data['uv'], data['tri'] = uv[corner], tri[corner]
    vbo = ctx.buffer(data.tobytes())
    vao = ctx.vertex_array(program, [(vbo, '3f 3f 2f 1i', 'place',
                                      'normal', 'uv', 'tri')])
    textures = textures_of(ch)
    kinds = np.asarray(ch.tex)[order]
    start = 0
    while start < count:
        kind = kinds[start]
        end = start + int(np.searchsorted(kinds[start:], kind, 'right'))
        textures.items[kind].use(0)
        program['tex'].value = 0
        vao.render(moderngl.TRIANGLES, vertices=3 * (end - start),
                   first=3 * start)
        start = end

    out = np.zeros((h, w, 4), np.uint8)
    far = np.full((h, w), np.inf)
    ids = np.full((h, w), -1, np.int32)
    box = drawn_box(tris.reshape(-1, 3), size, origin, px, right, up)
    if box:
        x0, y0, x1, y1 = box
        part = np.s_[y0:y1, x0:x1]

        def read(attachment, components, kind):
            data = fbo.read((x0, h - y1, x1 - x0, y1 - y0), components,
                            attachment=attachment, dtype=kind)
            return np.frombuffer(data, kind).reshape(
                y1 - y0, x1 - x0, components)[::-1]
        rgb = read(0, 4, 'f4')
        drawn = rgb[..., 3] > 0
        out[part][..., :3] = rgb[..., :3].astype(np.uint8)
        out[part][..., 3] = np.where(drawn, 255, 0)
        far[part] = np.where(drawn, read(1, 1, 'f4')[..., 0], np.inf)
        ids[part] = np.where(drawn, read(2, 1, 'i4')[..., 0], -1)
    vao.release()
    vbo.release()
    return out, far, ids
