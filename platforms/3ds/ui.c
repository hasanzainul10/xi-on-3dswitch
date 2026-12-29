/*
 * Menus of our own on the bottom screen, from the game's art (ui.h).
 *
 * ui.pak's sprite sheets are the game's chunks, read with
 * host/ui/datui.c as the PC's sign-in screen reads them; its images are
 * textures already, loaded into linear memory the first time a quad uses
 * one. A picture is a list of quads, drawn into a render target of its
 * own when it changes: the bottom screen keeps the last one it was given.
 * The top screen's picture is drawn over the world every frame instead.
 *
 * The quads go through the zone's shader: positions in quarter pixels,
 * texture coordinates in eighths of a texel, scaled by uvxf, and a
 * vertex colour that multiplies the texel, as the game's sheets have it.
 * A quad with no image is its colour alone.
 */
#include "ui.h"

#include <citro3d.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../../host/ui/datui.h"

#define UI_MAGIC "XU3U0002"
#define HEAD 20
#define FONT_WIDTHS 96
#define IMAGES 128
#define SHEETS 8
#define QUADS 1024
#define TOP_QUADS 1536
#define MAP_QUADS 2048
#define VERTEX 16
#define POS_SUB 4.0f
#define UV_SUB 8.0f
#define TRANSFER_FLAGS                                         \
	(GX_TRANSFER_FLIP_VERT(0) | GX_TRANSFER_OUT_TILED(0) | \
	 GX_TRANSFER_RAW_COPY(0) |                             \
	 GX_TRANSFER_IN_FORMAT(GX_TRANSFER_FMT_RGBA8) |        \
	 GX_TRANSFER_OUT_FORMAT(GX_TRANSFER_FMT_RGB565) |      \
	 GX_TRANSFER_SCALING(GX_TRANSFER_SCALE_NO))

struct image {
	char name[9];
	u32 format, width, height, offset, bytes;
	C3D_Tex *tex;
	int failed, outside; /* outside: ui_texture()'s, not ui.pak's */
};

struct sheet {
	char name[9];
	DatSheet sheet;
	int ok;
};

static FILE *g_file;
static DatFile g_dat;
static UiFont g_font;
static struct image g_image[IMAGES];
static u32 g_nimages;
static struct sheet g_sheet[SHEETS];
static u32 g_nsheets;
/* a screen's picture: its quads, and their vertices for the GPU */
struct picture {
	UiQuad *quad;
	u32 n, max;
	u8 *vbuf;
	int dirty;
};

static UiQuad g_quads[QUADS], g_top_quads[TOP_QUADS], g_map_quads[MAP_QUADS];
static struct picture g_pic[3] = {
	{ g_quads, 0, QUADS, NULL, 0 },
	{ g_top_quads, 0, TOP_QUADS, NULL, 0 },
	{ g_map_quads, 0, MAP_QUADS, NULL, 0 },
};
static struct picture *g_cur = &g_pic[UI_BOTTOM];
static C3D_RenderTarget *g_target;
static int g_u_proj, g_u_view, g_u_uv, g_u_place, g_shown;

static void colour(u8 out[4], u32 rgba);

static u16 rd16(const u8 *p)
{
	return (u16)(p[0] | p[1] << 8);
}

static u32 rd32(const u8 *p)
{
	return (u32)p[0] | (u32)p[1] << 8 | (u32)p[2] << 16 | (u32)p[3] << 24;
}

/* the font, the image table and the sheets' DAT of g_file */
static int read_pak(void)
{
	u8 head[HEAD + FONT_WIDTHS], row[24];
	u32 dat_at, dat_size, n;

	if (fread(head, 1, sizeof(head), g_file) != sizeof(head) ||
	    memcmp(head, UI_MAGIC, 8))
		return 0;
	dat_at = rd32(head + 8);
	dat_size = rd32(head + 12);
	n = rd32(head + 16);
	g_font.image = "moji";
	g_font.cell = 16;
	memcpy(g_font.advance, head + HEAD, sizeof(g_font.advance));
	for (u32 i = 0; i < n && g_nimages < IMAGES; ++i) {
		struct image *im = &g_image[g_nimages++];

		if (fread(row, 1, sizeof(row), g_file) != sizeof(row))
			return 0;
		memset(im, 0, sizeof(*im));
		memcpy(im->name, row, 8);
		im->name[8] = 0;
		im->format = rd16(row + 8);
		im->width = rd16(row + 10);
		im->height = rd16(row + 12);
		im->offset = rd32(row + 16);
		im->bytes = rd32(row + 20);
	}
	g_dat.data = malloc(dat_size);
	g_dat.size = dat_size;
	return g_dat.data && !fseek(g_file, dat_at, SEEK_SET) &&
	       fread(g_dat.data, 1, dat_size, g_file) == dat_size;
}

int ui_open(const char *path, int u_proj, int u_view, int u_uv, int u_place)
{
	g_u_proj = u_proj;
	g_u_view = u_view;
	g_u_uv = u_uv;
	g_u_place = u_place;
	g_file = fopen(path, "rb");
	if (!g_file)
		return 0;
	if (!read_pak())
		goto fail;
	for (int i = 0; i < 3; ++i)
		g_pic[i].vbuf = linearAlloc(g_pic[i].max * 6 * VERTEX);
	g_target = C3D_RenderTargetCreate(240, 320, GPU_RB_RGBA8,
					  GPU_RB_DEPTH24_STENCIL8);
	if (!g_pic[0].vbuf || !g_pic[1].vbuf || !g_pic[2].vbuf || !g_target)
		goto fail;
	return 1;
fail:
	fclose(g_file);
	g_file = NULL;
	free(g_dat.data);
	g_dat.data = NULL;
	g_nimages = 0;
	return 0;
}

int ui_reopen(const char *path)
{
	u32 kept = 0;

	for (u32 i = 0; i < g_nimages; ++i) {
		struct image *im = &g_image[i];

		if (im->outside) {
			g_image[kept++] = *im;
		} else if (im->tex) {
			C3D_TexDelete(im->tex);
			free(im->tex);
		}
	}
	g_nimages = kept;
	for (u32 i = 0; i < g_nsheets; ++i)
		if (g_sheet[i].ok)
			dat_sheet_free(&g_sheet[i].sheet);
	g_nsheets = 0;
	for (int i = 0; i < 3; ++i)
		g_pic[i].n = 0;
	if (g_file)
		fclose(g_file);
	free(g_dat.data);
	g_dat.data = NULL;
	g_file = fopen(path, "rb");
	if (g_file && read_pak())
		return 1;
	if (g_file)
		fclose(g_file);
	g_file = NULL;
	free(g_dat.data);
	g_dat.data = NULL;
	g_nimages = kept;
	return 0;
}

static C3D_Tex *texture(const char *name, const struct image **out)
{
	struct image *im = NULL;

	for (u32 i = 0; i < g_nimages && !im; ++i)
		if (!strcmp(g_image[i].name, name))
			im = &g_image[i];
	if (!im || im->failed)
		return NULL;
	*out = im;
	if (im->tex)
		return im->tex;
	im->tex = calloc(1, sizeof(*im->tex));
	if (!im->tex || !C3D_TexInit(im->tex, im->width, im->height,
				     im->format ? GPU_RGBA4 : GPU_RGB565)) {
		free(im->tex);
		im->tex = NULL;
		im->failed = 1;
		return NULL;
	}
	if (fseek(g_file, im->offset, SEEK_SET) ||
	    fread(im->tex->data, 1,
		  im->bytes < im->tex->size ? im->bytes : im->tex->size,
		  g_file) == 0) {
		C3D_TexDelete(im->tex);
		free(im->tex);
		im->tex = NULL;
		im->failed = 1;
		return NULL;
	}
	C3D_TexFlush(im->tex);
	C3D_TexSetFilter(im->tex, GPU_NEAREST, GPU_NEAREST);
	C3D_TexSetWrap(im->tex, GPU_REPEAT, GPU_REPEAT);
	return im->tex;
}

C3D_Tex *ui_image_texture(const char *name)
{
	const struct image *im;

	return texture(name, &im);
}

static const DatSheet *sheet(const char *name)
{
	struct sheet *s;

	for (u32 i = 0; i < g_nsheets; ++i)
		if (!strcmp(g_sheet[i].name, name))
			return g_sheet[i].ok ? &g_sheet[i].sheet : NULL;
	if (g_nsheets == SHEETS)
		return NULL;
	s = &g_sheet[g_nsheets++];
	snprintf(s->name, sizeof(s->name), "%s", name);
	s->ok = dat_sheet(&g_dat, name, &s->sheet);
	return s->ok ? &s->sheet : NULL;
}

void ui_screen(int screen)
{
	g_cur = &g_pic[screen];
}

static struct image *find_image(const char *name)
{
	for (u32 i = 0; i < g_nimages; ++i)
		if (!strcmp(g_image[i].name, name))
			return &g_image[i];
	return NULL;
}

int ui_has_image(const char *name)
{
	const struct image *im = find_image(name);

	return im && !im->failed;
}

void ui_image_free(const char *name)
{
	struct image *im = find_image(name);

	if (!im || im->outside || !im->tex)
		return;
	C3D_TexDelete(im->tex);
	free(im->tex);
	im->tex = NULL;
}

void ui_texture(const char *name, C3D_Tex *tex, u32 width, u32 height)
{
	struct image *im = NULL;

	for (u32 i = 0; i < g_nimages && !im; ++i)
		if (!strcmp(g_image[i].name, name))
			im = &g_image[i];
	if (!im && g_nimages < IMAGES) {
		im = &g_image[g_nimages++];
		snprintf(im->name, sizeof(im->name), "%s", name);
	}
	if (!im)
		return;
	im->tex = tex;
	im->width = width;
	im->height = height;
	im->failed = !tex;
	im->outside = 1;
}

void ui_image(float x0, float y0, float x1, float y1, const char *name,
	      float u0, float v0, float u1, float v1)
{
	ui_image_tint(x0, y0, x1, y1, name, u0, v0, u1, v1, UI_WHITE);
}

void ui_image_tint(float x0, float y0, float x1, float y1, const char *name,
		   float u0, float v0, float u1, float v1, u32 rgba)
{
	UiQuad *q;

	if (g_cur->n == g_cur->max)
		return;
	q = &g_cur->quad[g_cur->n++];
	memset(q, 0, sizeof(*q));
	q->x0 = x0;
	q->y0 = y0;
	q->x1 = x1;
	q->y1 = y1;
	q->u0 = u0;
	q->v0 = v0;
	q->u1 = u1;
	q->v1 = v1;
	q->image = name;
	for (int v = 0; v < 4; ++v)
		colour(q->color[v], rgba);
	q->blend = UI_BLEND_ALPHA;
}

void ui_clear(void)
{
	g_cur->n = 0;
	g_cur->dirty = 1;
}

void ui_frame(float x, float y, float w, float h, float scale, int lit)
{
	const DatSheet *win00 = sheet("win00");

	if (win00 && g_cur->n + UI_WINDOW_QUADS <= g_cur->max)
		g_cur->n += ui_window(win00, x, y, w, h, scale, lit,
				      g_cur->quad + g_cur->n);
}

static void colour(u8 out[4], u32 rgba)
{
	out[0] = (u8)(rgba >> 24);
	out[1] = (u8)(rgba >> 16);
	out[2] = (u8)(rgba >> 8);
	out[3] = (u8)rgba;
}

void ui_fill(float x0, float y0, float x1, float y1, u32 rgba)
{
	UiQuad *q;

	if (g_cur->n == g_cur->max)
		return;
	q = &g_cur->quad[g_cur->n++];
	memset(q, 0, sizeof(*q));
	q->x0 = x0;
	q->y0 = y0;
	q->x1 = x1;
	q->y1 = y1;
	for (int v = 0; v < 4; ++v)
		colour(q->color[v], rgba);
	q->blend = UI_BLEND_ALPHA;
}

float ui_print(float x, float y, const char *s, u32 rgba)
{
	u8 c[4];

	colour(c, rgba);
	g_cur->n += ui_text(&g_font, s, x, y, 1.0f, c, g_cur->quad + g_cur->n,
			    g_cur->max - g_cur->n);
	return ui_text_width(&g_font, s, 1.0f);
}

float ui_print_width(const char *s)
{
	return ui_text_width(&g_font, s, 1.0f);
}

float ui_char_width(char c)
{
	return c >= ' ' && c <= '~' ? g_font.advance[c - ' '] : 0.0f;
}

float ui_print_small(float x, float y, const char *s, u32 rgba)
{
	float from = x;
	u8 c[4];

	colour(c, rgba);
	for (; *s; ++s) {
		const UiGlyph *g = ui_menu_glyph(*s);
		UiQuad *q;

		if (!g) {
			x += 4;
			continue;
		}
		if (g_cur->n < g_cur->max) {
			q = &g_cur->quad[g_cur->n++];
			memset(q, 0, sizeof(*q));
			q->x0 = x;
			q->y0 = y + g->v - g->top;
			q->x1 = x + g->w;
			q->y1 = q->y0 + g->h;
			q->u0 = g->u;
			q->v0 = g->v;
			q->u1 = g->u + g->w;
			q->v1 = g->v + g->h;
			for (int v = 0; v < 4; ++v)
				memcpy(q->color[v], c, 4);
			q->image = "font";
			q->blend = UI_BLEND_ALPHA;
		}
		x += g->w - 1;
	}
	return x - from;
}

float ui_small_width(const char *s)
{
	return (float)ui_menu_text_width(s);
}

float ui_print_spaced(float x, float y, const char *s, float scale, float track,
		      u32 rgba)
{
	float from = x;
	u8 c[4];

	colour(c, rgba);
	for (; *s; ++s) {
		const UiGlyph *g = ui_menu_glyph(*s);
		UiQuad *q;

		if (!g) {
			x += 4 * scale + track;
			continue;
		}
		if (g_cur->n < g_cur->max) {
			q = &g_cur->quad[g_cur->n++];
			memset(q, 0, sizeof(*q));
			q->x0 = x;
			q->y0 = y + (g->v - g->top) * scale;
			q->x1 = x + g->w * scale;
			q->y1 = q->y0 + g->h * scale;
			q->u0 = g->u;
			q->v0 = g->v;
			q->u1 = g->u + g->w;
			q->v1 = g->v + g->h;
			for (int v = 0; v < 4; ++v)
				memcpy(q->color[v], c, 4);
			q->image = "font";
			q->blend = UI_BLEND_ALPHA;
		}
		x += (g->w - 1) * scale + track;
	}
	return x - from;
}

float ui_spaced_width(const char *s, float scale, float track)
{
	float w = 0.0f;

	for (; *s; ++s) {
		const UiGlyph *g = ui_menu_glyph(*s);

		w += (g ? g->w - 1 : 4) * scale + track;
	}
	return w;
}

void ui_hand(float x, float y, float h)
{
	const DatSheet *s = sheet("yubi");
	u32 first = g_cur->n;
	float right = -1e9f, top = 1e9f, bottom = -1e9f;

	if (!s || !s->nsprites)
		return;
	g_cur->n += ui_sprite(&s->sprites[0], 0, 0, 1.0f,
			      g_cur->quad + g_cur->n, g_cur->max - g_cur->n);
	for (u32 i = first; i < g_cur->n; ++i) {
		const UiQuad *q = &g_cur->quad[i];

		right = q->x1 > right ? q->x1 : right;
		top = q->y0 < top ? q->y0 : top;
		bottom = q->y1 > bottom ? q->y1 : bottom;
	}
	for (u32 i = first; i < g_cur->n; ++i) {
		float dx = x - right;
		float dy = y + (h - (bottom - top)) / 2.0f - top;

		g_cur->quad[i].x0 += dx;
		g_cur->quad[i].x1 += dx;
		g_cur->quad[i].y0 += dy;
		g_cur->quad[i].y1 += dy;
	}
}

void ui_show(int on)
{
	if (!g_target || on == g_shown)
		return;
	g_shown = on;
	g_pic[UI_BOTTOM].dirty = 1;
	C3D_RenderTargetSetOutput(on ? g_target : NULL, GFX_BOTTOM, GFX_LEFT,
				  on ? TRANSFER_FLAGS : 0);
}

int ui_shown(void)
{
	return g_shown;
}

static void put(u8 *v, float x, float y, float u, float t, const u8 rgba[4])
{
	s16 p[6] = { (s16)(x * POS_SUB), (s16)(y * POS_SUB), 0, 1,
		     (s16)(u * UV_SUB),	 (s16)(t * UV_SUB) };

	memcpy(v, p, 12);
	memcpy(v + 12, rgba, 4);
}

/*
 * how a run of quads is drawn: shape quads and quads with no image take
 * their colour, the others the texel times it
 */
static void combine(int textured, int shape, int blend)
{
	C3D_TexEnv *env = C3D_GetTexEnv(0);

	C3D_TexEnvInit(env);
	if (!textured) {
		C3D_TexEnvSrc(env, C3D_Both, GPU_PRIMARY_COLOR, 0, 0);
		C3D_TexEnvFunc(env, C3D_Both, GPU_REPLACE);
	} else {
		if (shape)
			C3D_TexEnvSrc(env, C3D_RGB, GPU_PRIMARY_COLOR, 0, 0);
		else
			C3D_TexEnvSrc(env, C3D_RGB, GPU_TEXTURE0,
				      GPU_PRIMARY_COLOR, 0);
		C3D_TexEnvFunc(env, C3D_RGB,
			       shape ? GPU_REPLACE : GPU_MODULATE);
		C3D_TexEnvSrc(env, C3D_Alpha, GPU_TEXTURE0, GPU_PRIMARY_COLOR,
			      0);
		C3D_TexEnvFunc(env, C3D_Alpha, GPU_MODULATE);
	}
	C3D_AlphaBlend(blend == UI_BLEND_SUBTRACT ? GPU_BLEND_REVERSE_SUBTRACT :
						    GPU_BLEND_ADD,
		       GPU_BLEND_ADD, GPU_SRC_ALPHA,
		       blend == UI_BLEND_ALPHA ? GPU_ONE_MINUS_SRC_ALPHA :
						 GPU_ONE,
		       GPU_ONE, GPU_ONE_MINUS_SRC_ALPHA);
}

static int same_run(const UiQuad *a, const UiQuad *b)
{
	if (!a->image != !b->image || (a->image && strcmp(a->image, b->image)))
		return 0;
	return a->shape == b->shape && a->blend == b->blend;
}

/* a picture's quads into the target being drawn on, w by h pixels */
static void draw_picture(struct picture *p, float w, float h)
{
	C3D_Mtx proj, view;
	C3D_BufInfo *buf;
	u32 first = 0;

	if (p->dirty) {
		p->dirty = 0;
		for (u32 i = 0; i < p->n; ++i) {
			const UiQuad *q = &p->quad[i];
			u8 *v = p->vbuf + i * 6 * VERTEX;

			put(v, q->x0 + q->skew, q->y0, q->u0, q->v0,
			    q->color[0]);
			put(v + VERTEX, q->x0, q->y1, q->u0, q->v1,
			    q->color[2]);
			put(v + 2 * VERTEX, q->x1 + q->skew, q->y0, q->u1,
			    q->v0, q->color[1]);
			put(v + 3 * VERTEX, q->x1 + q->skew, q->y0, q->u1,
			    q->v0, q->color[1]);
			put(v + 4 * VERTEX, q->x0, q->y1, q->u0, q->v1,
			    q->color[2]);
			put(v + 5 * VERTEX, q->x1, q->y1, q->u1, q->v1,
			    q->color[3]);
		}
		GSPGPU_FlushDataCache(p->vbuf, p->n * 6 * VERTEX);
	}
	Mtx_OrthoTilt(&proj, 0.0f, w, h, 0.0f, 1.0f, -1.0f, true);
	Mtx_Identity(&view);
	Mtx_Scale(&view, 1.0f / POS_SUB, 1.0f / POS_SUB, 1.0f);
	C3D_FVUnifMtx4x4(GPU_VERTEX_SHADER, g_u_proj, &proj);
	C3D_FVUnifMtx4x4(GPU_VERTEX_SHADER, g_u_view, &view);
	C3D_FVUnifSet(GPU_VERTEX_SHADER, g_u_place, 0, 0, 0, 1);
	C3D_DepthTest(false, GPU_ALWAYS, GPU_WRITE_COLOR);
	C3D_AlphaTest(false, GPU_ALWAYS, 0);
	C3D_CullFace(GPU_CULL_NONE);
	buf = C3D_GetBufInfo();
	BufInfo_Init(buf);
	BufInfo_Add(buf, p->vbuf, VERTEX, 4, 0x2130);

	/* a draw for each run of quads of one image and one way of drawing */
	for (u32 i = 1; i <= p->n; ++i) {
		const UiQuad *a = &p->quad[first];
		const struct image *im = NULL;
		C3D_Tex *tex = NULL;

		if (i < p->n && same_run(a, &p->quad[i]))
			continue;
		if (a->image)
			tex = texture(a->image, &im);
		if (tex) {
			C3D_TexBind(0, tex);
			C3D_FVUnifSet(GPU_VERTEX_SHADER, g_u_uv,
				      1.0f / (UV_SUB * im->width),
				      1.0f / (UV_SUB * im->height), 0.0f, 0.0f);
		}
		if (tex || !a->image) {
			combine(!!tex, a->shape, a->blend);
			C3D_DrawArrays(GPU_TRIANGLES, (int)(first * 6),
				       (int)((i - first) * 6));
		}
		first = i;
	}
}

void ui_render(void)
{
	struct picture *p = &g_pic[UI_BOTTOM];

	if (!g_shown || !p->dirty)
		return;
	C3D_RenderTargetClear(g_target, C3D_CLEAR_ALL, 0x000000FF, 0);
	C3D_FrameDrawOn(g_target);
	draw_picture(p, (float)UI_W, (float)UI_H);
}

void ui_render_map(C3D_RenderTarget *target)
{
	struct picture *p = &g_pic[UI_MAP];

	if (!g_target)
		return;
	C3D_RenderTargetClear(target, C3D_CLEAR_ALL, 0x000000FF, 0);
	C3D_FrameDrawOn(target);
	draw_picture(p, (float)UI_W, (float)UI_H);
}

void ui_render_top(C3D_RenderTarget *top)
{
	struct picture *p = &g_pic[UI_TOP];

	if (!g_target || !p->n)
		return;
	C3D_FrameDrawOn(top);
	draw_picture(p, (float)UI_TOP_W, (float)UI_H);
}
