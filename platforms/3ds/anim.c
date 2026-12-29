/*
 * The zone viewer's animated characters: a pack from tools/char3ds.py,
 * built from the game's files. Each frame, every character in view has
 * its motion's keys blended between the two nearest frames and every
 * bone's matrix built from its rotation, offset and scale, parents
 * first (anim_pose). That needs no GPU, so it runs before the frame
 * begins, while the GPU still draws the last one. Then each batch's
 * bones go to the character shader (chars.v.pica) as uniforms
 * (anim_draw). Characters of one kind share their batches and frames.
 *
 * The pack is read whole into linear memory and drawn in place. It comes
 * from sdmc:/3ds/xizone/char.xc3 if there is one, else from the RomFS.
 */
#include "anim.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* a[4], b[4], u, v (floats), then the two bones' first uniform as bytes */
#define VERTEX 44
#define MAX_BONES 128
/* motion frames a second at speed 1: the game's 30 a second */
#define TICKS 30.0f
/* a character whose root is past this, or this far out of view, is skipped */
#define FAR 80.0f
#define REACH 2.5f
/* a batch's flag (tools/char3ds.py): the batch before's vertices and bones */
#define SAME_GROUP 0x100
/* past this, a character draws its far version (tools/charlod.py) */
#define AFAR 10.0f
/* past this, its farther version */
#define AFARTHER 20.0f
/*
 * At most this many characters are drawn, the nearest, as the game itself
 * leaves out some of a crowd
 */
#define MAX_DRAWN 60
/* where a character is this frame (g_seen): its version, near first */
#define OUT 0
#define NEAR 1
#define FAR_AWAY 2
#define FARTHER 3

int anim_far_on = 1;

struct anim_head {
	char magic[8];
	u32 ntex, nchar, nbatch, tex_start, geo_start, geo_bytes;
};

struct anim_tex {
	u32 format, width, height, levels, offset, bytes;
};

struct anim_char {
	/* each version's first batch and batches: near, far, farther */
	u32 version[3][2], nbones, frames;
	float speed, phase, root[16];
	u32 parents_at, frames_at;
};

struct anim_batch {
	u32 tex, flags, verts, indices, voff, ioff, slots, soff;
};

static u8 *g_pack;
static const struct anim_head *g_head;
static const struct anim_char *g_chars;
static const struct anim_batch *g_batches;
static C3D_Tex *g_tex;
static DVLB_s *g_dvlb;
static shaderProgram_s g_prog;
static int g_u_proj, g_u_view, g_u_bones;
static int g_u_light, g_u_colour;
static float *g_time; /* each character's, in frames */
static float g_shift[3]; /* added to every root (anim_place) */
/*
 * Each character's bones as anim_pose left them, 3 uniform rows a bone
 * (world x, y and z), from its first row in g_rows. g_seen says which
 * characters were posed this frame, to be drawn, and which version.
 */
static C3D_FVec *g_rows;
static u32 *g_first_row;
static u8 *g_seen;
/* whether g_rows holds a pose for where the characters now stand */
static u8 *g_posed;
/* where each character was last frame, and its depth this frame */
static u8 *g_was;
static float *g_depth;
static u32 g_tick; /* anim_pose calls */

static void *read_all(const char *path, size_t *size, int linear)
{
	FILE *f = fopen(path, "rb");
	void *p;
	long n;

	if (!f)
		return NULL;
	fseek(f, 0, SEEK_END);
	n = ftell(f);
	fseek(f, 0, SEEK_SET);
	p = linear ? linearAlloc(n) : malloc(n);
	/* no dirty cache lines left to land on the file later */
	if (p && linear)
		GSPGPU_FlushDataCache(p, n);
	if (p && fread(p, 1, n, f) != (size_t)n) {
		if (linear)
			linearFree(p);
		else
			free(p);
		p = NULL;
	}
	fclose(f);
	*size = n;
	return p;
}

static void load_texture(C3D_Tex *tex, const struct anim_tex *t)
{
	GPU_TEXCOLOR fmt = t->format ? GPU_RGBA4 : GPU_RGB565;
	u32 room;
	bool ok;

	if (t->levels > 1)
		ok = C3D_TexInitMipmap(tex, t->width, t->height, fmt);
	else
		ok = C3D_TexInit(tex, t->width, t->height, fmt);
	if (!ok)
		return;
	room = C3D_TexCalcTotalSize(tex->size, tex->maxLevel);
	memcpy(tex->data, g_pack + g_head->tex_start + t->offset,
	       t->bytes < room ? t->bytes : room);
	C3D_TexFlush(tex);
	C3D_TexSetFilter(tex, GPU_LINEAR, GPU_LINEAR);
	if (t->levels > 1)
		C3D_TexSetFilterMipmap(tex, GPU_LINEAR);
	C3D_TexSetWrap(tex, GPU_REPEAT, GPU_REPEAT);
}

int anim_load(void)
{
	const struct anim_tex *tt;
	size_t size = 0;
	u32 rows = 0;
	u32 *bin;

	g_pack = read_all("sdmc:/3ds/xizone/char.xc3", &size, 1);
	if (!g_pack)
		g_pack = read_all("romfs:/char.xc3", &size, 1);
	bin = read_all("romfs:/chars.shbin", &size, 0);
	if (!g_pack || !bin)
		return 0;
	g_head = (const struct anim_head *)g_pack;
	if (memcmp(g_head->magic, "XC3A0004", 8)) {
		printf("not an animated character pack (XC3A0004)\n");
		g_head = NULL;
		return 0;
	}
	tt = (const struct anim_tex *)(g_head + 1);
	g_chars = (const struct anim_char *)(tt + g_head->ntex);
	g_batches = (const struct anim_batch *)(g_chars + g_head->nchar);
	g_time = calloc(g_head->nchar, sizeof(*g_time));
	g_first_row = calloc(g_head->nchar, sizeof(*g_first_row));
	g_seen = calloc(g_head->nchar, 1);
	g_posed = calloc(g_head->nchar, 1);
	g_was = calloc(g_head->nchar, 1);
	g_depth = calloc(g_head->nchar, sizeof(*g_depth));
	for (u32 i = 0; i < g_head->nchar; ++i) {
		if (g_chars[i].nbones > MAX_BONES) {
			printf("character %lu: %lu bones, more than %d\n", i,
			       g_chars[i].nbones, MAX_BONES);
			g_head = NULL;
			return 0;
		}
		g_time[i] = g_chars[i].phase;
		g_first_row[i] = rows;
		rows += 3 * g_chars[i].nbones;
	}
	g_rows = malloc(rows * sizeof(*g_rows));
	g_tex = calloc(g_head->ntex, sizeof(*g_tex));
	for (u32 i = 0; i < g_head->ntex; ++i)
		load_texture(&g_tex[i], &tt[i]);

	g_dvlb = DVLB_ParseFile(bin, size);
	shaderProgramInit(&g_prog);
	shaderProgramSetVsh(&g_prog, &g_dvlb->DVLE[0]);
	g_u_proj = shaderInstanceGetUniformLocation(g_prog.vertexShader,
						    "projection");
	g_u_view = shaderInstanceGetUniformLocation(g_prog.vertexShader,
						    "modelView");
	g_u_bones =
		shaderInstanceGetUniformLocation(g_prog.vertexShader, "bones");
	g_u_light =
		shaderInstanceGetUniformLocation(g_prog.vertexShader, "light");
	g_u_colour = shaderInstanceGetUniformLocation(g_prog.vertexShader,
						      "colour");
	printf("animated: %lu characters, %lu batches, %lu textures\n",
	       g_head->nchar, g_head->nbatch, g_head->ntex);
	return 1;
}

/* a times b, D3D row-major (a first) */
/*
 * A bone's local transform as 3 rows of 4 (l[4 * j + c]): parent axis j
 * of local axis c, and the offset in the fourth. It comes from the
 * rotation (x, y, z, w), offset and scale, blended between two frames
 * by a, the rotation by normalized lerp. With f1 NULL, f0 is taken as it
 * is.
 */
static void local_of(float *l, const float *f0, const float *f1, float a)
{
	float q[4], t[3], s[3], x, y, z, w;

	if (f1) {
		float n = 0.0f, dot = 0.0f;

		for (int i = 0; i < 4; ++i)
			dot += f0[i] * f1[i];
		for (int i = 0; i < 4; ++i) {
			q[i] = f0[i] +
			       a * ((dot < 0.0f ? -f1[i] : f1[i]) - f0[i]);
			n += q[i] * q[i];
		}
		n = n > 0.0f ? 1.0f / sqrtf(n) : 1.0f;
		for (int i = 0; i < 4; ++i)
			q[i] *= n;
		for (int i = 0; i < 3; ++i) {
			t[i] = f0[4 + i] + a * (f1[4 + i] - f0[4 + i]);
			s[i] = f0[7 + i] + a * (f1[7 + i] - f0[7 + i]);
		}
	} else {
		memcpy(q, f0, sizeof(q));
		memcpy(t, f0 + 4, sizeof(t));
		memcpy(s, f0 + 7, sizeof(s));
	}
	x = q[0];
	y = q[1];
	z = q[2];
	w = q[3];
	l[0] = (1 - 2 * (y * y + z * z)) * s[0];
	l[1] = 2 * (x * y - z * w) * s[1];
	l[2] = 2 * (x * z + y * w) * s[2];
	l[3] = t[0];
	l[4] = 2 * (x * y + z * w) * s[0];
	l[5] = (1 - 2 * (x * x + z * z)) * s[1];
	l[6] = 2 * (y * z - x * w) * s[2];
	l[7] = t[1];
	l[8] = 2 * (x * z - y * w) * s[0];
	l[9] = 2 * (y * z + x * w) * s[1];
	l[10] = (1 - 2 * (x * x + y * y)) * s[2];
	l[11] = t[2];
}

/*
 * Every bone's 3 uniform rows, parents first: a bone's rows are its
 * parent's times its local transform. blend 0 takes the nearest frame.
 */
static void pose(const struct anim_char *c, float time, int blend,
		 C3D_FVec *rows)
{
	const u8 *geo = g_pack + g_head->geo_start;
	const u32 *parents = (const u32 *)(geo + c->parents_at);
	const float *frames = (const float *)(geo + c->frames_at);
	u32 nb = c->nbones, f0 = (u32)time, f1 = (f0 + 1) % c->frames;
	float a = time - (float)f0, l[12];
	C3D_FVec root[3];

	if (!blend && a >= 0.5f)
		f0 = f1;
	for (int r = 0; r < 3; ++r)
		root[r] = FVec4_New(c->root[r], c->root[4 + r], c->root[8 + r],
				    c->root[12 + r] + g_shift[r]);
	for (u32 k = 0; k < nb; ++k) {
		const C3D_FVec *p = k ? rows + 3 * parents[k] : root;

		local_of(l, frames + 10 * (f0 * nb + k),
			 blend ? frames + 10 * (f1 * nb + k) : NULL, a);
		for (int r = 0; r < 3; ++r)
			rows[3 * k + r] = FVec4_New(
				p[r].x * l[0] + p[r].y * l[4] + p[r].z * l[8],
				p[r].x * l[1] + p[r].y * l[5] + p[r].z * l[9],
				p[r].x * l[2] + p[r].y * l[6] + p[r].z * l[10],
				p[r].x * l[3] + p[r].y * l[7] + p[r].z * l[11] +
					p[r].w);
	}
}

/* whether a character's root is near enough and near the view */
/* which version a character draws, OUT when out of view; *w its depth */
static int in_view(const C3D_Mtx *pv, const struct anim_char *c, float *w)
{
	C3D_FVec p = Mtx_MultiplyFVec4(pv, FVec4_New(c->root[12] + g_shift[0],
						     c->root[13] + g_shift[1],
						     c->root[14] + g_shift[2],
						     1.0f));

	*w = p.w;
	if (p.w <= -REACH || p.w >= FAR || fabsf(p.x) >= p.w + REACH ||
	    fabsf(p.y) >= p.w + REACH)
		return OUT;
	if (!anim_far_on || p.w <= AFAR)
		return NEAR;
	return p.w > AFARTHER ? FARTHER : FAR_AWAY;
}

static int by_depth(const void *a, const void *b)
{
	float d = *(const float *)a - *(const float *)b;

	return (d > 0.0f) - (d < 0.0f);
}

/* the characters past the nearest MAX_DRAWN in view are left out */
static void keep_nearest(void)
{
	static float w[MAX_DRAWN + 1];
	u32 n = 0;
	float cut;

	for (u32 i = 0; i < g_head->nchar; ++i)
		n += g_seen[i] != OUT;
	if (n <= MAX_DRAWN)
		return;
	/* the MAX_DRAWN nearest depths, kept sorted */
	n = 0;
	for (u32 i = 0; i < g_head->nchar; ++i) {
		if (g_seen[i] == OUT)
			continue;
		if (n < MAX_DRAWN) {
			w[n++] = g_depth[i];
			if (n == MAX_DRAWN)
				qsort(w, n, sizeof(*w), by_depth);
		} else if (g_depth[i] < w[MAX_DRAWN - 1]) {
			u32 k = MAX_DRAWN - 1;

			while (k && w[k - 1] > g_depth[i]) {
				w[k] = w[k - 1];
				--k;
			}
			w[k] = g_depth[i];
		}
	}
	cut = w[MAX_DRAWN - 1];
	for (u32 i = 0; i < g_head->nchar; ++i)
		if (g_seen[i] != OUT && g_depth[i] > cut)
			g_seen[i] = OUT;
}

/* the combiner and texture last set, so a batch changes only what differs */
static int g_textured = -1;
static const C3D_Tex *g_bound;

static void set_combiner(int textured)
{
	C3D_TexEnv *env = C3D_GetTexEnv(0);

	if (textured == g_textured)
		return;
	g_textured = textured;
	C3D_TexEnvInit(env);
	C3D_TexEnvSrc(env, C3D_Both,
		      textured ? GPU_TEXTURE0 : GPU_PRIMARY_COLOR, 0, 0);
	C3D_TexEnvFunc(env, C3D_Both, GPU_REPLACE);
}

/*
 * A batch that is a further part of its group keeps the group's bones
 * and vertices, and only its texture and indices change.
 */
static void draw_batch(const struct anim_char *c, const C3D_FVec *rows,
		       const struct anim_batch *b, u32 *tris)
{
	const u8 *geo = g_pack + g_head->geo_start;
	int textured = b->tex < g_head->ntex && g_tex[b->tex].data;

	if (!(b->flags & SAME_GROUP)) {
		const u8 *slot = geo + b->soff;
		C3D_FVec *u = C3D_FVUnifWritePtr(GPU_VERTEX_SHADER, g_u_bones,
						 3 * b->slots);
		C3D_BufInfo *buf = C3D_GetBufInfo();

		for (u32 i = 0; i < b->slots; ++i)
			memcpy(u + 3 * i,
			       rows + 3 * (slot[i] < c->nbones ? slot[i] : 0),
			       3 * sizeof(*u));
		BufInfo_Init(buf);
		BufInfo_Add(buf, geo + b->voff, VERTEX, 4, 0x3210);
	}
	if (textured && g_bound != &g_tex[b->tex]) {
		g_bound = &g_tex[b->tex];
		C3D_TexBind(0, &g_tex[b->tex]);
	}
	set_combiner(textured);
	C3D_DrawElements(GPU_TRIANGLES, b->indices, C3D_UNSIGNED_SHORT,
			 geo + b->ioff);
	*tris += b->indices / 3;
}

void anim_place(const float *at)
{
	float mid[3] = { 0.0f, 0.0f, 0.0f };

	if (!g_head || !g_head->nchar)
		return;
	for (u32 i = 0; i < g_head->nchar; ++i)
		for (int k = 0; k < 3; k += 2)
			mid[k] += g_chars[i].root[12 + k] / g_head->nchar;
	g_shift[0] = at[0] - mid[0];
	g_shift[2] = at[2] - mid[2];
	memset(g_posed, 0, g_head->nchar);
}

void anim_pose(const C3D_Mtx *proj, const C3D_Mtx *view, float dt)
{
	C3D_Mtx pv;

	if (!g_head)
		return;
	Mtx_Multiply(&pv, proj, view);
	++g_tick;
	for (u32 i = 0; i < g_head->nchar; ++i) {
		const struct anim_char *c = &g_chars[i];

		g_was[i] = g_seen[i];
		g_time[i] = fmodf(g_time[i] + dt * c->speed * TICKS,
				  (float)c->frames);
		g_seen[i] = in_view(&pv, c, &g_depth[i]);
	}
	keep_nearest();
	for (u32 i = 0; i < g_head->nchar; ++i) {
		const struct anim_char *c = &g_chars[i];

		/*
		 * A character far away is posed every second frame, without
		 * blending, half of them each frame. In between it keeps its
		 * last pose.
		 */
		if (g_seen[i] > NEAR && g_was[i] != OUT && g_posed[i] &&
		    (i + g_tick) & 1)
			continue;
		g_posed[i] = g_seen[i] != OUT;
		if (g_posed[i])
			pose(c, g_time[i], g_seen[i] == NEAR,
			     g_rows + g_first_row[i]);
	}
}

void anim_draw(const C3D_Mtx *proj, const C3D_Mtx *view, u32 *draws, u32 *tris)
{
	C3D_AttrInfo *a;

	if (!g_head)
		return;
	C3D_BindProgram(&g_prog);
	a = C3D_GetAttrInfo();
	AttrInfo_Init(a);
	AttrInfo_AddLoader(a, 0, GPU_FLOAT, 4);
	AttrInfo_AddLoader(a, 1, GPU_FLOAT, 4);
	AttrInfo_AddLoader(a, 2, GPU_FLOAT, 2);
	AttrInfo_AddLoader(a, 3, GPU_UNSIGNED_BYTE, 4);
	C3D_FVUnifMtx4x4(GPU_VERTEX_SHADER, g_u_proj, proj);
	C3D_FVUnifMtx4x4(GPU_VERTEX_SHADER, g_u_view, view);
	/* no light of its own: the textures as they are */
	C3D_FVUnifSet(GPU_VERTEX_SHADER, g_u_light, 0.0f, 0.0f, 0.0f, 0.0f);
	C3D_FVUnifSet(GPU_VERTEX_SHADER, g_u_colour, 1.0f, 1.0f, 1.0f, 1.0f);
	C3D_AlphaTest(true, GPU_GREATER, 0x45);
	/* the zone and chars.c set their own in between */
	g_textured = -1;
	g_bound = NULL;
	for (u32 i = 0; i < g_head->nchar; ++i) {
		const struct anim_char *c = &g_chars[i];
		u32 first, n;

		if (g_seen[i] == OUT)
			continue;
		first = c->version[g_seen[i] - NEAR][0];
		n = c->version[g_seen[i] - NEAR][1];
		for (u32 k = 0; k < n; ++k) {
			draw_batch(c, g_rows + g_first_row[i],
				   &g_batches[first + k], tris);
			++*draws;
		}
	}
}
