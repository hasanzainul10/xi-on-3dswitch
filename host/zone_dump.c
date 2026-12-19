/*
 * The zone as the game holds it, for the 3DS viewer's converter
 * (tools/zone3ds.py). Set FFXI_ZONE_DUMP to a folder. Once a zone's
 * instances have stayed the same for ten seconds, one file is written for
 * it: the view, every instance of both slots with its world matrix and
 * flags, the vertex buffers of its nearest and its farthest model (FVF
 * 0x152: 36-byte vertices), and each texture's largest level that holds
 * its texels in memory, up to 256 wide and tall.
 *
 * It reads the zone manager (CTsZoneMap) with scene.c's layout. Builds
 * with an address for it in builds.json (FFXI_SCENE_MGR) use that. In
 * the others the game's data is searched once for it, by its shape.
 *
 * zone_<key>.xizd, little-endian 32-bit words unless said:
 *   "XIZD0002", view[16] (floats), the counts of instances, vertex
 *   buffers and textures, then
 *   each texture: D3D format, width, height, bytes, the bytes
 *   each vertex buffer: bytes, the bytes
 *   each instance: world[16] (floats), flags, the near model's
 *   submeshes, the far model's (0 when it has only one model), then
 *     each submesh, near first: vb, tex (~0 for none), prim (D3D), count,
 *     flags
 * Instance flags: 1 alpha test, 2 clamped, 4 mirrored, 8 translucent.
 * Submesh flags: 1 blended, 2 two-sided.
 */
#include "zone_dump.h"

#include <stdio.h>
#include <stdlib.h>

#include "build.h"
#include "../runtime/portable/winapi/d3d8.h"
#include "gwin.h"
#include "runtime.h"

#define DUMP_MAX_TEX 256u
#define SETTLE_FRAMES 600u
#define PRIM_LIST 4u
#define PRIM_STRIP 5u

/* CTsZoneMap and its instances, models and submeshes (scene.c) */
enum {
	MGR_VIEW = 0x38d9c,
	SLOT_BASE = 0x60,
	SLOT_SIZE = 0x78,
	SLOT_COUNT = 0x24,
	SLOT_INSTS = 0x28,
	INST_SIZE = 0x16c,
	INST_STATE = 0x08,
	INST_DEFERRED = 0x0f,
	INST_FAR = 0x10,
	INST_MID = 0x14,
	INST_NEAR = 0x18,
	INST_WORLD = 0x40,
	INST_MIRRORED = 0xd4,
	INST_MODE = 0xd6,
	MODEL_KIND = 0x1c,
	MODEL_PRIM = 0x2c,
	MODEL_NGROUPS = 0x44,
	MODEL_GROUPS = 0x60,
	SUB_TEX = 0x04,
	SUB_PRIMS = 0x18,
	SUB_BLEND = 0x20,
	SUB_TWOSIDED = 0x24,
	SUB_VB = 0x28,
};

/* where FFXiMain is loaded, in every build */
#define IMAGE_BASE 0x10000000u

struct dump_sub {
	uint32_t vb, tex, prim, count, flags;
};

struct dump_inst {
	float world[16];
	uint32_t flags, first, nnear, nfar;
};

static struct {
	const char *dir;
	uint32_t mgr_ptr; /* the global holding the manager */
	uint32_t key, since, frame, done;
	struct dump_inst *inst;
	struct dump_sub *sub;
	uint32_t ninst, nsub, cap_inst, cap_sub;
	uint32_t *ids; /* the vertex buffers, then the textures */
	uint32_t nids, cap_ids;
} g_dump;

static void read_mat(float *m, uint32_t a)
{
	for (int i = 0; i < 16; ++i)
		m[i] = rdf32(a + 4u * i);
}

/* a pointer to live memory whose slots look like slots */
static int has_slots(uint32_t p)
{
	if (!p || !gwin_is_committed(p) || !gwin_is_committed(p + MGR_VIEW))
		return 0;
	for (uint32_t s = 0; s < 2; ++s) {
		uint32_t slot = p + SLOT_BASE + s * SLOT_SIZE;

		if (rd32(slot) > 3 || rd32(slot + SLOT_COUNT) > 65536)
			return 0;
	}
	return 1;
}

#ifdef FFXI_SCENE_MGR
static uint32_t find_mgr(void)
{
	uint32_t p = rd32(FFXI_SCENE_MGR);

	if (!has_slots(p))
		return 0;
	g_dump.mgr_ptr = FFXI_SCENE_MGR;
	return p;
}
#else
/* a view matrix: a rotation, then a move, the last column 0 0 0 1 */
static int is_view(uint32_t a)
{
	float m[16];

	read_mat(m, a);
	if (m[3] != 0.0f || m[7] != 0.0f || m[11] != 0.0f || m[15] != 1.0f)
		return 0;
	for (int r = 0; r < 3; ++r) {
		float len = m[r * 4] * m[r * 4] + m[r * 4 + 1] * m[r * 4 + 1] +
			    m[r * 4 + 2] * m[r * 4 + 2];

		if (!(len > 0.98f && len < 1.02f))
			return 0;
	}
	return 1;
}

/*
 * FFXiMain's .data section, from its headers: the search's range. The
 * code and constants are below it.
 */
static int data_range(uint32_t *lo, uint32_t *hi)
{
	uint32_t pe, sec, n;

	if (!gwin_is_committed(IMAGE_BASE) || rd16(IMAGE_BASE) != 0x5a4d)
		return 0;
	pe = IMAGE_BASE + rd32(IMAGE_BASE + 0x3c);
	if (!gwin_is_committed(pe) || rd32(pe) != 0x4550)
		return 0;
	n = rd16(pe + 6);
	sec = pe + 24 + rd16(pe + 20);
	for (uint32_t i = 0; i < n && i < 32; ++i, sec += 40) {
		if (rd32(sec) == 0x7461642e && rd16(sec + 4) == 0x61 &&
		    rd8(sec + 6) == 0) { /* ".data" */
			*lo = IMAGE_BASE + rd32(sec + 12);
			*hi = *lo + rd32(sec + 8);
			return 1;
		}
	}
	return 0;
}

/*
 * The manager by its shape, so no build's vtable address is needed: a
 * vtable in the game's code or constants, slots that look like slots,
 * one of them holding a zone, and the camera's view.
 */
static int is_mgr(uint32_t p, uint32_t data_lo)
{
	uint32_t vt, live = 0;

	if (!has_slots(p))
		return 0;
	vt = rd32(p);
	if (vt <= IMAGE_BASE || vt >= data_lo || !is_view(p + MGR_VIEW))
		return 0;
	for (uint32_t s = 0; s < 2; ++s) {
		uint32_t slot = p + SLOT_BASE + s * SLOT_SIZE;
		uint32_t arr = rd32(slot + SLOT_INSTS);

		if ((rd32(slot) == 1 || rd32(slot) == 2) &&
		    rd32(slot + SLOT_COUNT) && arr && gwin_is_committed(arr))
			live = 1;
	}
	return live;
}

static uint32_t find_mgr(void)
{
	uint32_t lo, hi;

	if (g_dump.mgr_ptr && has_slots(rd32(g_dump.mgr_ptr)))
		return rd32(g_dump.mgr_ptr);
	if (!data_range(&lo, &hi))
		return 0;
	for (uint32_t a = lo; a < hi; a += 4) {
		if (!gwin_is_committed(a))
			continue;
		if (is_mgr(rd32(a), lo)) {
			g_dump.mgr_ptr = a;
			rt_log("[recomp] zone dump: the zone manager is at %08x, held at %08x\n",
			       rd32(a), a);
			return rd32(a);
		}
	}
	return 0;
}
#endif

/* both slots' instance arrays: it changes when the zone does */
static uint32_t zone_key(uint32_t mgr)
{
	uint32_t k = 0;

	for (uint32_t s = 0; s < 2; ++s) {
		uint32_t slot = mgr + SLOT_BASE + s * SLOT_SIZE;

		k = k * 31u + rd32(slot) * 7u + rd32(slot + SLOT_COUNT) * 131u +
		    rd32(slot + SLOT_INSTS);
	}
	return k;
}

/* index of iface among the ids from `from` on, added if new; ~0 if none */
static uint32_t dump_id(uint32_t iface, uint32_t from)
{
	if (!iface)
		return ~0u;
	for (uint32_t i = from; i < g_dump.nids; ++i)
		if (g_dump.ids[i] == iface)
			return i - from;
	if (g_dump.nids == g_dump.cap_ids) {
		g_dump.cap_ids = g_dump.cap_ids ? g_dump.cap_ids * 2 : 1024;
		g_dump.ids = realloc(g_dump.ids,
				     g_dump.cap_ids * sizeof(*g_dump.ids));
	}
	g_dump.ids[g_dump.nids++] = iface;
	return g_dump.nids - 1 - from;
}

static void dump_sub_add(const struct dump_sub *s)
{
	if (g_dump.nsub == g_dump.cap_sub) {
		g_dump.cap_sub = g_dump.cap_sub ? g_dump.cap_sub * 2 : 4096;
		g_dump.sub = realloc(g_dump.sub,
				     g_dump.cap_sub * sizeof(*g_dump.sub));
	}
	g_dump.sub[g_dump.nsub++] = *s;
}

static void dump_inst_add(const struct dump_inst *d)
{
	if (g_dump.ninst == g_dump.cap_inst) {
		g_dump.cap_inst = g_dump.cap_inst ? g_dump.cap_inst * 2 : 4096;
		g_dump.inst = realloc(g_dump.inst,
				      g_dump.cap_inst * sizeof(*g_dump.inst));
	}
	g_dump.inst[g_dump.ninst++] = *d;
}

/* a submesh's vertex buffer, if it holds the vertices the draw reads */
static uint32_t dump_vb(uint32_t sb, uint32_t prim, uint32_t count)
{
	uint32_t vb = rd32(sb + SUB_VB), size = 0;
	uint32_t need = prim == PRIM_STRIP ? count + 2 : count * 3;

	if (!vb || !count || !d3d8_world_vmem(vb, &size) || size % 36 ||
	    size < need * 36u)
		return 0;
	return vb;
}

/* a model's submeshes, added to the list: how many */
static uint32_t dump_model(uint32_t model)
{
	uint32_t prim = rd32(model + MODEL_PRIM);
	uint32_t ngroups = rd32(model + MODEL_NGROUPS);
	uint32_t groups = rd32(model + MODEL_GROUPS);
	uint32_t first = g_dump.nsub;

	if (rd32(model + MODEL_KIND) == 2 || !groups || ngroups > 64 ||
	    (prim != PRIM_LIST && prim != PRIM_STRIP))
		return 0;
	for (uint32_t gi = 0; gi < ngroups; ++gi) {
		uint32_t g = groups + gi * 0x24, nsub = rd32(g);
		uint32_t subs = rd32(g + 4);

		for (uint32_t si = 0; subs && si < nsub && nsub < 4096; ++si) {
			uint32_t sb = subs + si * 0xc0;
			uint32_t texo = rd32(sb + SUB_TEX);
			struct dump_sub s;

			s.prim = prim;
			s.count = rd32(sb + SUB_PRIMS);
			s.vb = dump_vb(sb, prim, s.count);
			if (!s.vb)
				continue;
			s.tex = texo ? rd32(texo + 0x40) : 0;
			if (texo && !s.tex)
				s.tex = rd32(texo + 0x44);
			s.flags = (rd16(sb + SUB_BLEND) ? 1u : 0u) |
				  (rd16(sb + SUB_TWOSIDED) ? 2u : 0u);
			dump_sub_add(&s);
		}
	}
	return g_dump.nsub - first;
}

static void dump_instance(uint32_t inst)
{
	struct dump_inst d;
	uint32_t mode = rd16(inst + INST_MODE);
	uint32_t near = rd32(inst + INST_NEAR), far = rd32(inst + INST_FAR);

	if (!near)
		near = rd32(inst + INST_MID);
	if (!near)
		near = far;
	if (!near)
		return;
	read_mat(d.world, inst + INST_WORLD);
	d.flags = (mode == 1 ? 1u : 0u) | (mode == 2 ? 2u : 0u) |
		  (rd16(inst + INST_MIRRORED) ? 4u : 0u) |
		  (rd8(inst + INST_DEFERRED) ? 8u : 0u);
	d.first = g_dump.nsub;
	d.nnear = dump_model(near);
	d.nfar = far && far != near ? dump_model(far) : 0;
	if (d.nnear)
		dump_inst_add(&d);
	else
		g_dump.nsub = d.first;
}

static void dump_gather(uint32_t mgr)
{
	g_dump.ninst = 0;
	g_dump.nsub = 0;
	g_dump.nids = 0;
	for (uint32_t s = 0; s < 2; ++s) {
		uint32_t slot = mgr + SLOT_BASE + s * SLOT_SIZE;
		uint32_t state = rd32(slot), count = rd32(slot + SLOT_COUNT);
		uint32_t arr = rd32(slot + SLOT_INSTS);

		if (!state || state == 3 || !arr || count > 65536)
			continue;
		for (uint32_t k = 0; k < count; ++k) {
			uint32_t inst = arr + k * INST_SIZE;

			if (rd32(inst + INST_STATE) != 1)
				dump_instance(inst);
		}
	}
}

static void dump_write(uint32_t mgr)
{
	char path[600];
	float view[16];
	uint32_t nvb, ntex, tex0, n;
	FILE *f;

	dump_gather(mgr);
	for (uint32_t i = 0; i < g_dump.nsub; ++i)
		g_dump.sub[i].vb = dump_id(g_dump.sub[i].vb, 0);
	nvb = g_dump.nids;
	tex0 = g_dump.nids;
	for (uint32_t i = 0; i < g_dump.nsub; ++i) {
		uint32_t fmt, w, h, bytes, iface = g_dump.sub[i].tex;

		if (iface && !d3d8_world_texmem(iface, DUMP_MAX_TEX, &fmt, &w,
						&h, &bytes))
			iface = 0;
		g_dump.sub[i].tex = dump_id(iface, tex0);
	}
	ntex = g_dump.nids - tex0;

	snprintf(path, sizeof(path), "%s/zone_%08x.xizd", g_dump.dir,
		 g_dump.key);
	f = fopen(path, "wb");
	if (!f) {
		rt_log("[recomp] zone dump: cannot write %s\n", path);
		return;
	}
	read_mat(view, mgr + MGR_VIEW);
	fwrite("XIZD0002", 8, 1, f);
	fwrite(view, sizeof(view), 1, f);
	fwrite(&g_dump.ninst, 4, 1, f);
	fwrite(&nvb, 4, 1, f);
	fwrite(&ntex, 4, 1, f);
	for (uint32_t i = 0; i < ntex; ++i) {
		uint32_t hd[4], mem;

		mem = d3d8_world_texmem(g_dump.ids[tex0 + i], DUMP_MAX_TEX,
					&hd[0], &hd[1], &hd[2], &hd[3]);
		fwrite(hd, sizeof(hd), 1, f);
		fwrite(GUEST_PTR(mem), 1, hd[3], f);
	}
	for (uint32_t i = 0; i < nvb; ++i) {
		uint32_t mem = d3d8_world_vmem(g_dump.ids[i], &n);

		fwrite(&n, 4, 1, f);
		fwrite(GUEST_PTR(mem), 1, n, f);
	}
	for (uint32_t i = 0; i < g_dump.ninst; ++i) {
		const struct dump_inst *d = &g_dump.inst[i];

		fwrite(d->world, sizeof(d->world), 1, f);
		fwrite(&d->flags, 4, 1, f);
		fwrite(&d->nnear, 4, 1, f);
		fwrite(&d->nfar, 4, 1, f);
		fwrite(&g_dump.sub[d->first], sizeof(struct dump_sub),
		       d->nnear + d->nfar, f);
	}
	fclose(f);
	rt_log("[recomp] zone dump: %s: %u instances, %u submeshes, %u vertex buffers, %u textures\n",
	       path, g_dump.ninst, g_dump.nsub, nvb, ntex);
}

void zone_dump_frame(void)
{
	static int checked;
	uint32_t mgr, key;

	if (!checked) {
		checked = 1;
		g_dump.dir = getenv("FFXI_ZONE_DUMP");
	}
	if (!g_dump.dir)
		return;
	++g_dump.frame;
	/* a search of the game's data: once a second until it is found */
	if (!g_dump.mgr_ptr && g_dump.frame % 60)
		return;
	mgr = find_mgr();
	if (!mgr)
		return;
	key = zone_key(mgr);
	if (key != g_dump.key) {
		g_dump.key = key;
		g_dump.since = g_dump.frame;
		g_dump.done = 0;
	} else if (key && !g_dump.done &&
		   g_dump.frame - g_dump.since >= SETTLE_FRAMES) {
		/* key 0: no zone yet, its slots still empty */
		g_dump.done = 1;
		dump_write(mgr);
	}
}
