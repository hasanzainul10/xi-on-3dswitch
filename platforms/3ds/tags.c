/*
 * Names over heads (tags.h). The texture is ATLAS_W by ATLAS_H texels of
 * LA4, cut into slots SLOT_W by SLOT_H. A name takes one slot, or two
 * side by side when it is wider. A name not drawn lately gives up its
 * slots to a new one.
 *
 * The letters come from ui.pak's "font" texture (RGBA4). Its glyphs are
 * a black outline round a grey to white middle, so the luminance and
 * alpha nibbles are copied as they are, and the vertex colour tints
 * them. Both textures are in the PICA200's layout, rows bottom first in
 * 8x8 tiles, as tools/zone3ds.py's tile() writes them.
 */
#include "tags.h"
#include "ui.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

#include "../../host/ui/datui.h"

#define ATLAS_W 512
#define ATLAS_H 512
#define SLOT_W 128
#define SLOT_H 16
#define ROW_SLOTS (ATLAS_W / SLOT_W)
#define SLOTS (ROW_SLOTS * (ATLAS_H / SLOT_H))
#define TRACK 2.75f /* texels between letters, as the HUD spaced them */
#define NAME_MAX 24
#define QUADS 192 /* two eyes' names */
#define VERTEX 16
#define POS_SUB 64.0f /* vertex positions are view-space units times this */
#define UV_SUB 8.0f

struct name {
	char s[NAME_MAX];
	u32 hash, used;
	u16 slot, width; /* its first slot, and its width in texels */
	u8 slots; /* 0 when the entry is free */
};

static C3D_Tex g_atlas;
static struct name g_name[SLOTS];
static s16 g_owner[SLOTS]; /* the entry in each slot, or -1 */
static u8 *g_vbuf;
static int g_u_view, g_u_uv, g_u_place, g_open, g_quads, g_drawn;
static u32 g_frame = 1;

static u32 hash_of(const char *s)
{
	u32 h = 2166136261u;

	for (; *s; ++s)
		h = (h ^ (u8)*s) * 16777619u;
	return h;
}

/* where texel x, y is in a w by h texture, as texels from its start */
static u32 tiled(u32 x, u32 y, u32 w, u32 h)
{
	u32 yb = h - 1 - y;
	u32 in_tile = (x & 1) | (yb & 1) << 1 | (x & 2) << 1 | (yb & 2) << 2 |
		      (x & 4) << 2 | (yb & 4) << 3;

	return ((yb >> 3) * (w >> 3) + (x >> 3)) * 64 + in_tile;
}

void tags_forget(void)
{
	memset(g_name, 0, sizeof(g_name));
	for (int i = 0; i < SLOTS; ++i)
		g_owner[i] = -1;
}

int tags_open(int u_view, int u_uv, int u_place)
{
	g_u_view = u_view;
	g_u_uv = u_uv;
	g_u_place = u_place;
	g_vbuf = linearAlloc(QUADS * 6 * VERTEX);
	if (!g_vbuf || !C3D_TexInit(&g_atlas, ATLAS_W, ATLAS_H, GPU_LA4))
		return 0;
	memset(g_atlas.data, 0, g_atlas.size);
	C3D_TexFlush(&g_atlas);
	C3D_TexSetFilter(&g_atlas, GPU_LINEAR, GPU_LINEAR);
	C3D_TexSetWrap(&g_atlas, GPU_CLAMP_TO_EDGE, GPU_CLAMP_TO_EDGE);
	tags_forget();
	g_open = 1;
	return 1;
}

/* the name's width in the font's texels, as ui_spaced_width() measures */
static float width_of(const char *s)
{
	float w = 0.0f;

	for (; *s; ++s) {
		const UiGlyph *g = ui_menu_glyph(*s);

		w += (g ? g->w - 1 : 4) + TRACK;
	}
	return w > TRACK ? w - TRACK : 0.0f;
}

/*
 * the slot for n slots side by side, those of the name drawn least
 * lately; -1 when every choice holds one drawn this frame
 */
static int free_slots(int n)
{
	int best = -1;
	u32 best_used = 0;

	for (int s = 0; s + n <= SLOTS; s += n) {
		u32 used = 0;
		int ok = 1;

		for (int k = 0; k < n; ++k) {
			int o = g_owner[s + k];

			if (o < 0)
				continue;
			if (g_name[o].used == g_frame)
				ok = 0;
			used = g_name[o].used > used ? g_name[o].used : used;
		}
		if (ok && (best < 0 || used < best_used)) {
			best = s;
			best_used = used;
			if (!used)
				break;
		}
	}
	return best;
}

static void give_up(int entry)
{
	struct name *e = &g_name[entry];

	for (int k = 0; k < e->slots; ++k)
		g_owner[e->slot + k] = -1;
	e->slots = 0;
}

/* the name's letters into its slots, which are cleared first */
static void put_letters(const struct name *e)
{
	C3D_Tex *font = ui_image_texture("font");
	u32 x0 = (e->slot % ROW_SLOTS) * SLOT_W;
	u32 y0 = (e->slot / ROW_SLOTS) * SLOT_H;
	u32 w = e->slots * SLOT_W;
	u8 *out = g_atlas.data;
	float x = 1.0f;

	for (u32 y = 0; y < SLOT_H; ++y)
		for (u32 i = 0; i < w; ++i)
			out[tiled(x0 + i, y0 + y, ATLAS_W, ATLAS_H)] = 0;
	for (const char *s = e->s; font && *s; ++s) {
		const UiGlyph *g = ui_menu_glyph(*s);
		const u16 *in = font->data;
		int at;

		if (!g) {
			x += 4 + TRACK;
			continue;
		}
		at = (int)(x + 0.5f);
		for (int r = 0; r < g->h; ++r) {
			u32 y = (u32)(g->v - g->top + r);

			if (y >= SLOT_H)
				continue;
			for (int c = 0; c < g->w; ++c) {
				u16 t;
				u8 *o, la;

				if (at + c >= (int)w)
					break;
				t = in[tiled(g->u + c, g->v + r, font->width,
					     font->height)];
				la = (u8)((t >> 12) << 4 | (t & 15));
				o = &out[tiled(x0 + at + c, y0 + y, ATLAS_W,
					       ATLAS_H)];
				/* letters touch: the more solid texel stays */
				if ((la & 15) > (*o & 15) ||
				    ((la & 15) == (*o & 15) && la > *o))
					*o = la;
			}
		}
		x += g->w - 1 + TRACK;
	}
	/* a slot row is two tile rows, ATLAS_W * SLOT_H bytes together */
	GSPGPU_FlushDataCache(out + tiled(0, y0 + SLOT_H - 1, ATLAS_W, ATLAS_H),
			      ATLAS_W * SLOT_H);
}

/* the entry holding name, put into the texture when it is new; or -1 */
static int entry_of(const char *s)
{
	u32 h = hash_of(s);
	float wide = width_of(s) + 2.0f;
	int n, slot, entry = -1;
	struct name *e;

	for (int i = 0; i < SLOTS; ++i) {
		if (g_name[i].slots && g_name[i].hash == h &&
		    !strcmp(g_name[i].s, s))
			return i;
		if (!g_name[i].slots && entry < 0)
			entry = i;
	}
	n = wide > SLOT_W ? 2 : 1;
	slot = free_slots(n);
	if (slot < 0)
		return -1;
	for (int k = 0; k < n; ++k)
		if (g_owner[slot + k] >= 0)
			give_up(g_owner[slot + k]);
	if (entry < 0) {
		for (int i = 0; i < SLOTS && entry < 0; ++i)
			if (!g_name[i].slots)
				entry = i;
		if (entry < 0)
			return -1;
	}
	e = &g_name[entry];
	snprintf(e->s, sizeof(e->s), "%s", s);
	e->hash = h;
	e->slot = (u16)slot;
	e->slots = (u8)n;
	e->width = (u16)fminf(wide, n * SLOT_W);
	for (int k = 0; k < n; ++k)
		g_owner[slot + k] = (s16)entry;
	put_letters(e);
	return entry;
}

void tags_begin(void)
{
	++g_frame;
	g_quads = 0;
	g_drawn = 0;
}

static void put(u8 *v, float x, float y, float z, float u, float t,
		const u8 rgba[4])
{
	s16 p[6] = { (s16)(x * POS_SUB), (s16)(y * POS_SUB),
		     (s16)(z * POS_SUB), 1,
		     (s16)(u * UV_SUB),	 (s16)(t * UV_SUB) };

	memcpy(v, p, 12);
	memcpy(v + 12, rgba, 4);
}

void tags_add(const char *name, const float at[3], float unit, u32 rgba)
{
	int i = g_open && name[0] && g_quads < QUADS ? entry_of(name) : -1;
	struct name *e;
	float x0, x1, y0, y1, u0, u1, v0, v1;
	u8 c[4] = { (u8)(rgba >> 24), (u8)(rgba >> 16), (u8)(rgba >> 8),
		    (u8)rgba };
	u8 *v;

	if (i < 0)
		return;
	e = &g_name[i];
	e->used = g_frame;
	x0 = at[0] - e->width * unit / 2.0f;
	x1 = at[0] + e->width * unit / 2.0f;
	y0 = at[1] + SLOT_H * unit;
	y1 = at[1];
	u0 = (e->slot % ROW_SLOTS) * SLOT_W;
	u1 = u0 + e->width;
	v0 = (e->slot / ROW_SLOTS) * SLOT_H;
	v1 = v0 + SLOT_H;
	v = g_vbuf + g_quads++ * 6 * VERTEX;
	put(v, x0, y0, at[2], u0, v0, c);
	put(v + VERTEX, x0, y1, at[2], u0, v1, c);
	put(v + 2 * VERTEX, x1, y0, at[2], u1, v0, c);
	put(v + 3 * VERTEX, x1, y0, at[2], u1, v0, c);
	put(v + 4 * VERTEX, x0, y1, at[2], u0, v1, c);
	put(v + 5 * VERTEX, x1, y1, at[2], u1, v1, c);
}

void tags_draw(void)
{
	C3D_TexEnv *env;
	C3D_BufInfo *buf;
	C3D_Mtx mv;

	if (g_quads == g_drawn)
		return;
	GSPGPU_FlushDataCache(g_vbuf + g_drawn * 6 * VERTEX,
			      (g_quads - g_drawn) * 6 * VERTEX);
	Mtx_Identity(&mv);
	Mtx_Scale(&mv, 1.0f / POS_SUB, 1.0f / POS_SUB, 1.0f / POS_SUB);
	C3D_FVUnifMtx4x4(GPU_VERTEX_SHADER, g_u_view, &mv);
	C3D_FVUnifSet(GPU_VERTEX_SHADER, g_u_place, 0, 0, 0, 1);
	C3D_FVUnifSet(GPU_VERTEX_SHADER, g_u_uv, 1.0f / (UV_SUB * ATLAS_W),
		      1.0f / (UV_SUB * ATLAS_H), 0.0f, 0.0f);
	C3D_TexBind(0, &g_atlas);
	env = C3D_GetTexEnv(0);
	C3D_TexEnvInit(env);
	C3D_TexEnvSrc(env, C3D_Both, GPU_TEXTURE0, GPU_PRIMARY_COLOR, 0);
	C3D_TexEnvFunc(env, C3D_Both, GPU_MODULATE);
	C3D_TexEnvInit(C3D_GetTexEnv(1));
	C3D_DepthMap(true, -1.0f, 0.0f);
	C3D_DepthTest(true, GPU_GEQUAL, GPU_WRITE_COLOR);
	C3D_AlphaTest(true, GPU_GREATER, 0);
	C3D_AlphaBlend(GPU_BLEND_ADD, GPU_BLEND_ADD, GPU_SRC_ALPHA,
		       GPU_ONE_MINUS_SRC_ALPHA, GPU_ONE,
		       GPU_ONE_MINUS_SRC_ALPHA);
	buf = C3D_GetBufInfo();
	BufInfo_Init(buf);
	BufInfo_Add(buf, g_vbuf, VERTEX, 4, 0x2130);
	C3D_DrawArrays(GPU_TRIANGLES, g_drawn * 6, (g_quads - g_drawn) * 6);
	g_drawn = g_quads;
	C3D_AlphaTest(false, GPU_ALWAYS, 0);
}
