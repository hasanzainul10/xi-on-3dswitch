/* xi-on-anything: uam as a library. One GLSL stage in, its DKSH (as uam's -o writes it) out, in memory.
 * uam's front end keeps global state (glsl_frontend_init/exit in DekoCompiler's constructor and destructor):
 * one compile at a time. */
#include "compiler_iface.h"
#include "uam_api.h"
#include <stdlib.h>

extern "C" int uam_compile(int stage, const char* glsl, void** dksh, size_t* size)
{
	*dksh = NULL;
	*size = 0;
	if (stage < (int)pipeline_stage_vertex || stage > (int)pipeline_stage_compute || !glsl)
		return 0;
	/* FFXI_DK_OPT=0-3 (a test; 3, uam's own, by default): nv50_ir's optimization level, for whether a wrong
	 * result is its optimizer's. Use it with a cache folder of its own (FFXI_DK_CACHE): the cache isn't keyed by it. */
	static int opt = -1;
	if (opt < 0)
	{
		const char* e = getenv("FFXI_DK_OPT");
		opt = e && *e >= '0' && *e <= '3' ? *e - '0' : 3;
	}
	DekoCompiler c((pipeline_stage)stage, opt);
	if (!c.CompileGlsl(glsl))
		return 0;
	*size = c.OutputDkshMem(dksh);
	return *size != 0;
}
