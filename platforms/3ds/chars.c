/*
 * The zone viewer's characters: a pack from tools/chars3ds.py, skinned in
 * the vertex shader (chars.v.pica) from the pose of the dumped frame. Each
 * batch uploads its bone matrices, at most 28, as uniforms. A batch
 * holds one actor's triangles of one texture.
 *
 * The pack is read whole into linear memory and drawn in place. It comes
 * from sdmc:/3ds/xizone/chars.xc3 if there is one, else from the RomFS.
 */
#include "chars.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* a[4], b[4], u, v (floats), then the two bones' first uniform as bytes */
#define VERTEX 44

struct chars_head {
	char magic[8];
	u32 ntex, nbatch, tex_start, geo_start, geo_bytes;
};

struct chars_tex {
	u32 format, width, height, levels, offset, bytes;
};

struct chars_batch {
	u32 tex, flags, verts, indices, voff, ioff, slots, moff;
};

/*
 * An environment-mapped material: its texture's alpha is the strength of
 * the reflection the game adds, not its opacity, so it is not alpha tested.
 */
#define B_ENV 1

static u8 *g_pack;
static const struct chars_head *g_head;
static const struct chars_batch *g_batches;
static C3D_Tex *g_tex;
static DVLB_s *g_dvlb;
static shaderProgram_s g_prog;
static int g_u_proj, g_u_view, g_u_bones;
static int g_u_light, g_u_colour;
static int g_comb; /* the combiner set: 1 textured, 0 not, -1 not known */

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

static void load_texture(C3D_Tex *tex, const struct chars_tex *t)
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

int chars_load(void)
{
	const struct chars_tex *tt;
	size_t size = 0;
	u32 *bin;

	g_pack = read_all("sdmc:/3ds/xizone/chars.xc3", &size, 1);
	if (!g_pack)
		g_pack = read_all("romfs:/chars.xc3", &size, 1);
	bin = read_all("romfs:/chars.shbin", &size, 0);
	if (!g_pack || !bin)
		return 0;
	g_head = (const struct chars_head *)g_pack;
	if (memcmp(g_head->magic, "XC3P0002", 8)) {
		printf("not a character pack (XC3P0002)\n");
		return 0;
	}
	tt = (const struct chars_tex *)(g_head + 1);
	g_batches = (const struct chars_batch *)(tt + g_head->ntex);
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
	printf("characters: %lu batches, %lu textures\n", g_head->nbatch,
	       g_head->ntex);
	return 1;
}

static void set_attributes(void)
{
	C3D_AttrInfo *a = C3D_GetAttrInfo();

	AttrInfo_Init(a);
	AttrInfo_AddLoader(a, 0, GPU_FLOAT, 4);
	AttrInfo_AddLoader(a, 1, GPU_FLOAT, 4);
	AttrInfo_AddLoader(a, 2, GPU_FLOAT, 2);
	AttrInfo_AddLoader(a, 3, GPU_UNSIGNED_BYTE, 4);
}

/* the texture as it is: the characters are not lit yet */
static void set_combiner(int textured)
{
	C3D_TexEnv *env = C3D_GetTexEnv(0);

	C3D_TexEnvInit(env);
	if (textured) {
		C3D_TexEnvSrc(env, C3D_Both, GPU_TEXTURE0, 0, 0);
		C3D_TexEnvFunc(env, C3D_Both, GPU_REPLACE);
	} else {
		C3D_TexEnvSrc(env, C3D_Both, GPU_PRIMARY_COLOR, 0, 0);
		C3D_TexEnvFunc(env, C3D_Both, GPU_REPLACE);
	}
}

static void draw_batch(const struct chars_batch *b, u32 *tris)
{
	const u8 *geo = g_pack + g_head->geo_start;
	const float *m = (const float *)(geo + b->moff);
	C3D_FVec *u =
		C3D_FVUnifWritePtr(GPU_VERTEX_SHADER, g_u_bones, 3 * b->slots);
	C3D_BufInfo *buf = C3D_GetBufInfo();
	int textured = b->tex < g_head->ntex && g_tex[b->tex].data;

	for (u32 i = 0; i < 3 * b->slots; ++i, m += 4)
		u[i] = FVec4_New(m[0], m[1], m[2], m[3]);
	if (textured)
		C3D_TexBind(0, &g_tex[b->tex]);
	if (textured != g_comb) {
		set_combiner(textured);
		g_comb = textured;
	}
	C3D_AlphaTest(!(b->flags & B_ENV), GPU_GREATER, 0x45);
	BufInfo_Init(buf);
	BufInfo_Add(buf, geo + b->voff, VERTEX, 4, 0x3210);
	C3D_DrawElements(GPU_TRIANGLES, b->indices, C3D_UNSIGNED_SHORT,
			 geo + b->ioff);
	*tris += b->indices / 3;
}

void chars_draw(const C3D_Mtx *proj, const C3D_Mtx *view, u32 *draws, u32 *tris)
{
	if (!g_head)
		return;
	C3D_BindProgram(&g_prog);
	set_attributes();
	C3D_FVUnifMtx4x4(GPU_VERTEX_SHADER, g_u_proj, proj);
	C3D_FVUnifMtx4x4(GPU_VERTEX_SHADER, g_u_view, view);
	/* no light of its own: the textures as they are */
	C3D_FVUnifSet(GPU_VERTEX_SHADER, g_u_light, 0.0f, 0.0f, 0.0f, 0.0f);
	C3D_FVUnifSet(GPU_VERTEX_SHADER, g_u_colour, 1.0f, 1.0f, 1.0f, 1.0f);
	g_comb = -1;
	for (u32 i = 0; i < g_head->nbatch; ++i) {
		draw_batch(&g_batches[i], tris);
		++*draws;
	}
}
