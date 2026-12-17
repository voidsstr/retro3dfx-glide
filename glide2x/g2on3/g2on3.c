/*
** g2on3.c - [retro3dfx g2on3] glide2x.dll for the Voodoo 4/5: the Glide 2 API
** carried by OUR Glide 3 (glide3x/h5), not by a second hardware layer.
**
** Clean-room lane (voodoo-cleanroom), fork voidsstr/retro3dfx-glide, branch
** retro3dfx-g2on3. GPL, like the 3dfx Glide release it is built from.
** Design, evidence and test plan: voodoo-cleanroom/docs/glide2-h5-plan.md.
** Every translation decision is in g2on3.h (pure C, unit-tested); this file
** is the glue: load glide3x.dll, keep a small shadow of Glide 2 state that
** Glide 3 does not have, and forward.
**
** THE HOT PATH COPIES NOTHING. grSstWinOpen describes Glide 2's GrVertex to
** Glide 3 with grVertexLayout, so grDrawTriangle/Line/Point hand the game's
** own vertex pointers to Glide 3 (one indirect jump), and grDrawPolygonVertex
** List is one grDrawVertexArrayContiguous over the game's array.
**
** WHAT IS NOT DONE YET is refused LOUDLY (g2_unsupported: the game's error
** callback with fatal = FALSE, and the log), never faked: the guTex* memory
** manager, gu3df*, the clip utilities, ConvertAndDownloadRle,
** guTexCreateColorMipMap. No staged title imports any of them (plan §2).
**
** Environment:
**   FX_G2ON3_GLIDE3=<path>  the glide3x.dll to load (default: the one beside
**                           this DLL, then the system directory - never the
**                           game's directory first: a game-local nGlide
**                           glide3x.dll must not capture us)
**   FX_G2ON3_LOG=<path>     append a log of the load and of every refusal
*/
#include <windows.h>
#include <stdio.h>
#include <stdarg.h>
#include <string.h>
#include <stdlib.h>
#include <stddef.h>

#include <glide.h>          /* Glide 2 (glide2x/h3/glide/src): our exports are checked against it */
#include <glideutl.h>
#include "g2on3.h"

/* ---- compile-time agreement between g2on3.h and the Glide 2 header ------ */
typedef char g2chk_vertex[(sizeof(GrVertex) == G2_VERTEX_SIZE) ? 1 : -1];
typedef char g2chk_state[(sizeof(GrState) == G2_STATE_SIZE) ? 1 : -1];
typedef char g2chk_hwcfg[(sizeof(GrHwConfiguration) == sizeof(g2_hwconfig)) ? 1 : -1];
typedef char g2chk_tag[(sizeof(g2s_tag) <= G2_STATE_SIZE) ? 1 : -1];
typedef char g2chk_off_oow[(offsetof(GrVertex, oow) == G2V_OFF_OOW) ? 1 : -1];
typedef char g2chk_off_ooz[(offsetof(GrVertex, ooz) == G2V_OFF_OOZ) ? 1 : -1];
typedef char g2chk_off_a[(offsetof(GrVertex, a) == G2V_OFF_A) ? 1 : -1];
typedef char g2chk_off_r[(offsetof(GrVertex, r) == G2V_OFF_RGB) ? 1 : -1];
typedef char g2chk_off_st0[(offsetof(GrVertex, tmuvtx[0].sow) == G2V_OFF_ST0) ? 1 : -1];
typedef char g2chk_off_q0[(offsetof(GrVertex, tmuvtx[0].oow) == G2V_OFF_Q0) ? 1 : -1];
typedef char g2chk_off_st1[(offsetof(GrVertex, tmuvtx[1].sow) == G2V_OFF_ST1) ? 1 : -1];
typedef char g2chk_off_q1[(offsetof(GrVertex, tmuvtx[1].oow) == G2V_OFF_Q1) ? 1 : -1];
typedef char g2chk_texinfo[(sizeof(GrTexInfo) == 4 * sizeof(FxI32) + sizeof(void *)) ? 1 : -1];
typedef char g2chk_lfbinfo[(sizeof(GrLfbInfo_t) == 20) ? 1 : -1];

/* ---- the Glide 3 entry points we call ----------------------------------- */
typedef FxU32 g3ctx_t;
#define G3_FUNCS \
  F(void,   grGlideInit, 0, (void)) \
  F(void,   grGlideShutdown, 0, (void)) \
  F(void,   grSstSelect, 4, (int)) \
  F(g3ctx_t,grSstWinOpen, 28, (FxU32, FxI32, FxI32, FxI32, FxI32, int, int)) \
  F(FxBool, grSstWinClose, 4, (g3ctx_t)) \
  F(void,   grSstOrigin, 4, (FxI32)) \
  F(FxU32,  grGet, 12, (FxU32, FxU32, FxI32 *)) \
  F(const char *, grGetString, 4, (FxU32)) \
  F(FxBool, grReset, 4, (FxU32)) \
  F(void,   grEnable, 4, (FxU32)) \
  F(void,   grDisable, 4, (FxU32)) \
  F(void,   grCoordinateSpace, 4, (FxU32)) \
  F(void,   grVertexLayout, 12, (FxU32, FxI32, FxU32)) \
  F(void,   grGlideGetState, 4, (void *)) \
  F(void,   grGlideSetState, 4, (const void *)) \
  F(void,   grDrawPoint, 4, (const void *)) \
  F(void,   grDrawLine, 8, (const void *, const void *)) \
  F(void,   grDrawTriangle, 12, (const void *, const void *, const void *)) \
  F(void,   grDrawVertexArray, 12, (FxU32, FxU32, void *)) \
  F(void,   grDrawVertexArrayContiguous, 16, (FxU32, FxU32, void *, FxU32)) \
  F(void,   grAADrawTriangle, 24, (const void *, const void *, const void *, FxBool, FxBool, FxBool)) \
  F(void,   grBufferClear, 12, (FxU32, FxU32, FxU32)) \
  F(void,   grBufferSwap, 4, (FxU32)) \
  F(void,   grRenderBuffer, 4, (FxI32)) \
  F(void,   grFinish, 0, (void)) \
  F(void,   grErrorSetCallback, 4, (GrErrorCallbackFnc_t)) \
  F(void,   grClipWindow, 16, (FxU32, FxU32, FxU32, FxU32)) \
  F(void,   grAlphaBlendFunction, 16, (FxI32, FxI32, FxI32, FxI32)) \
  F(void,   grAlphaCombine, 20, (FxI32, FxI32, FxI32, FxI32, FxBool)) \
  F(void,   grAlphaControlsITRGBLighting, 4, (FxBool)) \
  F(void,   grAlphaTestFunction, 4, (FxI32)) \
  F(void,   grAlphaTestReferenceValue, 4, (FxU32)) \
  F(void,   grChromakeyMode, 4, (FxI32)) \
  F(void,   grChromakeyValue, 4, (FxU32)) \
  F(void,   grColorCombine, 20, (FxI32, FxI32, FxI32, FxI32, FxBool)) \
  F(void,   grColorMask, 8, (FxBool, FxBool)) \
  F(void,   grConstantColorValue, 4, (FxU32)) \
  F(void,   grCullMode, 4, (FxI32)) \
  F(void,   grDepthBiasLevel, 4, (FxI32)) \
  F(void,   grDepthBufferFunction, 4, (FxI32)) \
  F(void,   grDepthBufferMode, 4, (FxI32)) \
  F(void,   grDepthMask, 4, (FxBool)) \
  F(void,   grDisableAllEffects, 0, (void)) \
  F(void,   grDitherMode, 4, (FxI32)) \
  F(void,   grFogColorValue, 4, (FxU32)) \
  F(void,   grFogMode, 4, (FxU32)) \
  F(void,   grFogTable, 4, (const GrFog_t *)) \
  F(void,   grCheckForRoom, 4, (FxI32)) \
  F(void,   grSplash, 20, (float, float, float, float, FxU32)) \
  F(FxBool, grLfbLock, 24, (FxI32, FxI32, FxI32, FxI32, FxBool, GrLfbInfo_t *)) \
  F(FxBool, grLfbUnlock, 8, (FxI32, FxI32)) \
  F(FxBool, grLfbReadRegion, 28, (FxI32, FxU32, FxU32, FxU32, FxU32, FxU32, void *)) \
  F(FxBool, grLfbWriteRegion, 36, (FxI32, FxU32, FxU32, FxI32, FxU32, FxU32, FxBool, FxI32, void *)) \
  F(void,   grLfbConstantAlpha, 4, (FxU32)) \
  F(void,   grLfbConstantDepth, 4, (FxU32)) \
  F(void,   grLfbWriteColorFormat, 4, (FxI32)) \
  F(void,   grLfbWriteColorSwizzle, 8, (FxBool, FxBool)) \
  F(FxU32,  grTexCalcMemRequired, 16, (FxI32, FxI32, FxI32, FxI32)) \
  F(FxU32,  grTexTextureMemRequired, 8, (FxU32, GrTexInfo *)) \
  F(FxU32,  grTexMinAddress, 4, (FxI32)) \
  F(FxU32,  grTexMaxAddress, 4, (FxI32)) \
  F(void,   grTexSource, 16, (FxI32, FxU32, FxU32, GrTexInfo *)) \
  F(void,   grTexClampMode, 12, (FxI32, FxI32, FxI32)) \
  F(void,   grTexFilterMode, 12, (FxI32, FxI32, FxI32)) \
  F(void,   grTexMipMapMode, 12, (FxI32, FxI32, FxBool)) \
  F(void,   grTexLodBiasValue, 8, (FxI32, float)) \
  F(void,   grTexCombine, 28, (FxI32, FxI32, FxI32, FxI32, FxI32, FxBool, FxBool)) \
  F(void,   grTexDetailControl, 16, (FxI32, int, FxU8, float)) \
  F(void,   grTexDownloadMipMap, 16, (FxI32, FxU32, FxU32, GrTexInfo *)) \
  F(void,   grTexDownloadMipMapLevel, 32, (FxI32, FxU32, FxI32, FxI32, FxI32, FxI32, FxU32, void *)) \
  F(FxBool, grTexDownloadMipMapLevelPartial, 40, (FxI32, FxU32, FxI32, FxI32, FxI32, FxI32, FxU32, void *, int, int)) \
  F(void,   grTexDownloadTable, 8, (FxU32, void *)) \
  F(void,   grTexDownloadTablePartial, 16, (FxU32, void *, int, int)) \
  F(void,   grTexNCCTable, 4, (FxU32)) \
  F(void,   grTexMultibase, 8, (FxI32, FxBool)) \
  F(void,   grTexMultibaseAddress, 20, (FxI32, FxU32, FxU32, FxU32, GrTexInfo *)) \
  F(void,   guGammaCorrectionRGB, 12, (float, float, float)) \
  F(void,   guFogGenerateExp, 8, (GrFog_t *, float)) \
  F(void,   guFogGenerateExp2, 8, (GrFog_t *, float)) \
  F(void,   guFogGenerateLinear, 12, (GrFog_t *, float, float)) \
  F(float,  guFogTableIndexToW, 4, (int)) \
  F(int,    guEncodeRLE16, 16, (void *, void *, FxU32, FxU32))

static struct {
#define F(ret, name, bytes, args) ret (__stdcall *name) args;
    G3_FUNCS
#undef F
} g3;

/* ---- our shadow of the Glide 2 state Glide 3 does not keep ------------- */
typedef struct {
    FxU32 stwhints;
    int   tmu_local[2];        /* grTexCombine: does the TMU use its own texture */
    g2_layout layout;          /* what grVertexLayout currently says */
    int   layout_valid;
    FxI32 cformat;             /* grSstWinOpen's colour format */
    FxI32 res;                 /* grSstWinOpen's resolution */
} g2_shadow;

static HMODULE   g_self, g_g3dll;
static int       g_loaded = -1;     /* -1 never tried, 0 failed, 1 ok */
static int       g_inited, g_inited_by_us;
static g3ctx_t   g_ctx;
static g2_shadow g_sh;
static GrErrorCallbackFnc_t g_app_cb;
static g2s_table g_st;
static void     *g_st_blob[G2S_MAX_SLOTS];
static FxU32     g_g3_state_size;
static unsigned  g_refusals;

/* ---- logging and loud refusals ------------------------------------------ */
static void g2log(const char *fmt, ...)
{
    static FILE *f; static int tried;
    va_list ap;
    if (!tried) {
        const char *p = getenv("FX_G2ON3_LOG");
        tried = 1;
        if (p && *p) f = fopen(p, "a");
    }
    if (!f) return;
    va_start(ap, fmt); vfprintf(f, fmt, ap); va_end(ap);
    fputc('\n', f); fflush(f);
}

static void g2_unsupported(const char *what)
{
    char msg[160];
    g_refusals++;
    _snprintf(msg, sizeof msg, "glide2x (g2on3): %s is not supported yet - refused", what);
    msg[sizeof msg - 1] = 0;
    g2log("REFUSED %s (refusal #%u)", what, g_refusals);
    OutputDebugStringA(msg);
    if (g_app_cb) g_app_cb(msg, FXFALSE);
}

/* ---- loading glide3x.dll ------------------------------------------------ */
static FARPROC g3_sym(const char *name, int bytes)
{
    char buf[96]; FARPROC p;
    _snprintf(buf, sizeof buf, "_%s@%d", name, bytes); buf[sizeof buf - 1] = 0;
    if ((p = GetProcAddress(g_g3dll, buf)) != NULL) return p;
    if ((p = GetProcAddress(g_g3dll, buf + 1)) != NULL) return p;       /* name@N */
    return GetProcAddress(g_g3dll, name);
}

static HMODULE g3_open(char *used, size_t usedsz)
{
    char path[MAX_PATH]; const char *env = getenv("FX_G2ON3_GLIDE3"); char *slash;
    HMODULE h;
    if (env && *env) {
        lstrcpynA(used, env, (int)usedsz);
        return LoadLibraryA(env);
    }
    if (GetModuleFileNameA(g_self, path, sizeof path) && (slash = strrchr(path, '\\')) != NULL) {
        lstrcpyA(slash + 1, "glide3x.dll");
        if ((h = LoadLibraryA(path)) != NULL) { lstrcpynA(used, path, (int)usedsz); return h; }
    }
    if (GetSystemDirectoryA(path, sizeof path - 16)) {
        lstrcatA(path, "\\glide3x.dll");
        if ((h = LoadLibraryA(path)) != NULL) { lstrcpynA(used, path, (int)usedsz); return h; }
    }
    lstrcpynA(used, "(none)", (int)usedsz);
    return NULL;
}

static int g3_load(void)
{
    char used[MAX_PATH]; int missing = 0;
    if (g_loaded >= 0) return g_loaded;
    g_g3dll = g3_open(used, sizeof used);
    if (!g_g3dll) {
        g2log("glide3x.dll NOT FOUND (beside glide2x.dll, system dir, FX_G2ON3_GLIDE3) - every call fails");
        return g_loaded = 0;
    }
#define F(ret, name, bytes, args) \
    if ((*(FARPROC *)&g3.name = g3_sym(#name, bytes)) == NULL) { g2log("glide3x lacks %s@%d", #name, bytes); missing++; }
    G3_FUNCS
#undef F
    if (missing) {
        g2log("%s: %d Glide 3 entry point(s) missing - refusing to run on it", used, missing);
        return g_loaded = 0;
    }
    g2log("g2on3 %s over %s", G2ON3_VERSION, used);
    return g_loaded = 1;
}

static int g3_ready(void)
{
    if (g3_load() != 1) return 0;
    if (!g_inited) { g3.grGlideInit(); g_inited = g_inited_by_us = 1; }
    return 1;
}

/* ---- the vertex layout ---------------------------------------------------- */
static void apply_layout(int force)
{
    g2_layout l = g2_layout_plan(g_sh.stwhints, g_sh.tmu_local[0], g_sh.tmu_local[1]);
    if (!force && g_sh.layout_valid &&
        l.st1 == g_sh.layout.st1 && l.q0 == g_sh.layout.q0 && l.q1 == g_sh.layout.q1)
        return;
    if (force) {
        g3.grCoordinateSpace(G3_WINDOW_COORDS);
        g3.grVertexLayout(G3_PARAM_XY,  G2V_OFF_XY,  G3_PARAM_ENABLE);
        g3.grVertexLayout(G3_PARAM_RGB, G2V_OFF_RGB, G3_PARAM_ENABLE);
        g3.grVertexLayout(G3_PARAM_A,   G2V_OFF_A,   G3_PARAM_ENABLE);
        g3.grVertexLayout(G3_PARAM_Z,   G2V_OFF_OOZ, G3_PARAM_ENABLE);
        g3.grVertexLayout(G3_PARAM_Q,   G2V_OFF_OOW, G3_PARAM_ENABLE);
        g3.grVertexLayout(G3_PARAM_ST0, G2V_OFF_ST0, G3_PARAM_ENABLE);
    }
    g3.grVertexLayout(G3_PARAM_ST1, G2V_OFF_ST1, l.st1 ? G3_PARAM_ENABLE : G3_PARAM_DISABLE);
    g3.grVertexLayout(G3_PARAM_Q0,  G2V_OFF_Q0,  l.q0  ? G3_PARAM_ENABLE : G3_PARAM_DISABLE);
    g3.grVertexLayout(G3_PARAM_Q1,  G2V_OFF_Q1,  l.q1  ? G3_PARAM_ENABLE : G3_PARAM_DISABLE);
    g_sh.layout = l; g_sh.layout_valid = 1;
}

static void tex_enums(const GrTexInfo *in, GrTexInfo *out, const char *who)
{
    g2_texinfo_enums a, b;
    a.smallLod = in->smallLod; a.largeLod = in->largeLod;
    a.aspect = in->aspectRatio; a.format = in->format;
    if (g2_texinfo_to_g3(&a, &b)) g2log("%s: LOD/aspect out of range (%d %d %d)", who, a.smallLod, a.largeLod, a.aspect);
    out->smallLod = b.smallLod; out->largeLod = b.largeLod;
    out->aspectRatio = b.aspect; out->format = b.format; out->data = in->data;
}

/* ===================================================================== */
/*                         the Glide 2 entry points                     */
/* ===================================================================== */

/* ---- init, boards, windows ---- */
void FX_CALL grGlideInit(void)
{
    if (g3_load() != 1) return;
    if (!g_inited) { g3.grGlideInit(); g_inited = 1; }
    g_inited_by_us = 0;
}

void FX_CALL grGlideShutdown(void)
{
    int i;
    if (g_loaded != 1) return;
    if (g_ctx) { g3.grSstWinClose(g_ctx); g_ctx = 0; }
    if (g_inited) g3.grGlideShutdown();
    g_inited = g_inited_by_us = 0;
    for (i = 0; i < G2S_MAX_SLOTS; i++) { free(g_st_blob[i]); g_st_blob[i] = NULL; }
    g2s_reset(&g_st);
    memset(&g_sh, 0, sizeof g_sh);
}

void FX_CALL grGlideGetVersion(char version[80])
{
    const char *v3 = (g3_load() == 1) ? g3.grGetString(G3_VERSION) : NULL;
    _snprintf(version, 80, "%s (glide3 %s)", G2_VERSION_PREFIX, v3 ? v3 : "absent");
    version[79] = 0;
}

FxBool FX_CALL grSstQueryBoards(GrHwConfiguration *hwc)
{
    FxI32 n = 0;
    memset(hwc, 0, sizeof *hwc);
    if (g3_load() != 1) return FXFALSE;
    g3.grGet(G3_NUM_BOARDS, sizeof n, &n);
    hwc->num_sst = n;
    return n > 0;
}

FxBool FX_CALL grSstQueryHardware(GrHwConfiguration *hwc)
{
    g2_hwfacts f; FxI32 v;
    memset(hwc, 0, sizeof *hwc);
    if (!g3_ready()) return FXFALSE;
#define Q(pn, field) v = 0; g3.grGet(pn, sizeof v, &v); f.field = (g2_u32)v
    Q(G3_NUM_BOARDS, num_boards); Q(G3_NUM_TMU, num_tmu);
    Q(G3_MEMORY_FB, fb_bytes);    Q(G3_MEMORY_TMU, tmu_bytes);
    Q(G3_REVISION_FB, rev_fb);    Q(G3_REVISION_TMU, rev_tmu);
#undef Q
    f.sli = 0;
    g2_hwconfig_fill((g2_hwconfig *)hwc, &f);
    return f.num_boards > 0;
}

void FX_CALL grSstSelect(int which)                { if (g3_load() == 1) g3.grSstSelect(which); }

FxBool FX_CALL grSstWinOpen(FxU32 hWnd, GrScreenResolution_t res, GrScreenRefresh_t ref,
                            GrColorFormat_t cformat, GrOriginLocation_t org, int ncol, int naux)
{
    if (!g3_ready()) return FXFALSE;
    if (g_ctx) { g2log("grSstWinOpen while open - closing the old context first"); g3.grSstWinClose(g_ctx); g_ctx = 0; }
    g_ctx = g3.grSstWinOpen(hWnd, res, ref, cformat, org, ncol, naux);
    g2log("grSstWinOpen(hwnd %08lx, res %ld, ref %ld, cf %ld, org %ld, %d+%d) -> ctx %08lx",
          (unsigned long)hWnd, (long)res, (long)ref, (long)cformat, (long)org, ncol, naux, (unsigned long)g_ctx);
    if (!g_ctx) return FXFALSE;
    g_sh.cformat = cformat; g_sh.res = res;
    apply_layout(1);
    return FXTRUE;
}

void FX_CALL grSstWinClose(void)
{
    if (g_loaded == 1 && g_ctx) { g3.grSstWinClose(g_ctx); g2log("grSstWinClose ctx %08lx", (unsigned long)g_ctx); }
    g_ctx = 0; g_sh.layout_valid = 0;
}

FxBool FX_CALL grSstControl(FxU32 code)            { (void)code; return FXTRUE; }   /* 3dfx's h3 glide2x: #if 0 */
/* grSstControlMode is a Glide 2.4x name absent from the h3 glide.h; 3dfx's XP-era
** V4/5 glide2x exports it, so we do, with grSstControl's answer. */
FxBool FX_CALL grSstControlMode(FxU32 mode);
FxBool FX_CALL grSstControlMode(FxU32 mode)        { (void)mode; return FXTRUE; }
void   FX_CALL grSstOrigin(GrOriginLocation_t o)   { g3.grSstOrigin(o); }
void   FX_CALL grSstIdle(void)                     { g3.grFinish(); }
FxBool FX_CALL grSstIsBusy(void)                   { FxI32 b = 0; g3.grGet(G3_IS_BUSY, sizeof b, &b); return b != 0; }

FxU32 FX_CALL grSstScreenWidth(void)
{
    FxI32 vp[4] = {0,0,0,0}; g2_i32 w = 0, h = 0;
    if (g3.grGet(G3_VIEWPORT, sizeof vp, vp) && vp[2] > 0) return (FxU32)vp[2];
    return g2_res_size(g_sh.res, &w, &h) ? (FxU32)w : 0;
}
FxU32 FX_CALL grSstScreenHeight(void)
{
    FxI32 vp[4] = {0,0,0,0}; g2_i32 w = 0, h = 0;
    if (g3.grGet(G3_VIEWPORT, sizeof vp, vp) && vp[3] > 0) return (FxU32)vp[3];
    return g2_res_size(g_sh.res, &w, &h) ? (FxU32)h : 0;
}

/* Glide 3 has no status register or video line; these report what it does say. */
FxU32  FX_CALL grSstVideoLine(void)  { FxI32 p[2] = {0,0}; g3.grGet(G3_VIDEO_POSITION, sizeof p, p); return (FxU32)p[1]; }
FxBool FX_CALL grSstVRetraceOn(void) { return grSstVideoLine() == 0; }
FxU32  FX_CALL grSstStatus(void)
{
    FxI32 busy = 0, fifo = 0;
    g3.grGet(G3_IS_BUSY, sizeof busy, &busy);
    g3.grGet(G3_FIFO_FULLNESS, sizeof fifo, &fifo);
    /* SST-1 status layout: bits 0-5 PCI FIFO free, 6 vretrace, 7-9 busy */
    return (busy ? (0x7u << 7) : 0) | (grSstVRetraceOn() ? 0x40u : 0) | 0x3fu;
}

void FX_CALL grSstPerfStats(GrSstPerfStats_t *s)
{
    FxI32 v;
#define Q(pn, field) v = 0; g3.grGet(pn, sizeof v, &v); s->field = (FxU32)v
    Q(G3_STATS_PIXELS_IN, pixelsIn);       Q(G3_STATS_PIXELS_CHROMA_FAIL, chromaFail);
    Q(G3_STATS_PIXELS_DEPTHFUNC_FAIL, zFuncFail); Q(G3_STATS_PIXELS_AFUNC_FAIL, aFuncFail);
    Q(G3_STATS_PIXELS_OUT, pixelsOut);
#undef Q
}
void FX_CALL grSstResetPerfStats(void)             { g3.grReset(G3_STATS_PIXELS); }
void FX_CALL grResetTriStats(void)                 { g3.grReset(G3_STATS_TRIANGLES); }
void FX_CALL grTriStats(FxU32 *in, FxU32 *out)
{
    FxI32 a = 0, b = 0;
    g3.grGet(G3_STATS_TRIANGLES_IN, sizeof a, &a); g3.grGet(G3_STATS_TRIANGLES_OUT, sizeof b, &b);
    if (in) *in = (FxU32)a;
    if (out) *out = (FxU32)b;
}

void FX_CALL grErrorSetCallback(GrErrorCallbackFnc_t fn)
{
    g_app_cb = fn;
    if (g3_load() == 1) g3.grErrorSetCallback(fn);
}

/* ---- state save/restore (g2on3.h section 9) ---- */
void FX_CALL grGlideGetState(GrState *state)
{
    int slot; g2s_tag tag;
    if (!g_g3_state_size) {
        FxI32 n = 0; g3.grGet(G3_GLIDE_STATE_SIZE, sizeof n, &n);
        g_g3_state_size = (FxU32)n;
        g2log("Glide 3 state size %ld bytes (Glide 2's GrState is %d)", (long)n, G2_STATE_SIZE);
    }
    slot = g2s_slot_for_save(&g_st, (unsigned long long)(size_t)state);
    if (slot < 0) { g2_unsupported("grGlideGetState into more than 64 distinct buffers"); return; }
    if (!g_st_blob[slot] && !(g_st_blob[slot] = malloc(g_g3_state_size + sizeof(g2_shadow)))) {
        g2_unsupported("grGlideGetState (out of memory)"); return;
    }
    g3.grGlideGetState(g_st_blob[slot]);
    memcpy((char *)g_st_blob[slot] + g_g3_state_size, &g_sh, sizeof g_sh);
    tag = g2s_saved(&g_st, slot);
    memset(state, 0, sizeof *state);
    memcpy(state, &tag, sizeof tag);
}

void FX_CALL grGlideSetState(const GrState *state)
{
    g2s_tag tag; int slot;
    memcpy(&tag, state, sizeof tag);
    slot = g2s_slot_for_restore(&g_st, &tag);
    if (slot < 0) { g2_unsupported("grGlideSetState from a GrState this DLL cannot restore"); return; }
    g3.grGlideSetState(g_st_blob[slot]);
    memcpy(&g_sh, (char *)g_st_blob[slot] + g_g3_state_size, sizeof g_sh);
}

/* ---- drawing: the game's vertices, untouched ---- */
void FX_CALL grDrawPoint(const GrVertex *p)                                   { g3.grDrawPoint(p); }
void FX_CALL grDrawLine(const GrVertex *a, const GrVertex *b)                 { g3.grDrawLine(a, b); }
void FX_CALL grDrawTriangle(const GrVertex *a, const GrVertex *b, const GrVertex *c) { g3.grDrawTriangle(a, b, c); }

void FX_CALL grDrawPolygonVertexList(int n, const GrVertex vlist[])
{
    if (n >= 3) g3.grDrawVertexArrayContiguous(G3_POLYGON, (FxU32)n, (void *)vlist, sizeof(GrVertex));
}
void FX_CALL grDrawPlanarPolygonVertexList(int n, const GrVertex vlist[])  { grDrawPolygonVertexList(n, vlist); }

void FX_CALL grDrawPolygon(int n, const int ilist[], const GrVertex vlist[])
{
    const void *ptr[G2_POLY_MAX]; int i;
    if (!g2_poly_count_ok(n)) { if (n > G2_POLY_MAX) g2_unsupported("grDrawPolygon with more than 256 vertices"); return; }
    for (i = 0; i < n; i++) ptr[i] = &vlist[ilist[i]];
    g3.grDrawVertexArray(G3_POLYGON, (FxU32)n, (void *)ptr);
}
void FX_CALL grDrawPlanarPolygon(int n, const int ilist[], const GrVertex vlist[]) { grDrawPolygon(n, ilist, vlist); }

/* Glide 2's AA primitives: Glide 3 antialiases while GR_AA_ORDERED is on. A
** Glide 2 application never turns it on itself, so it is on for the call only. */
void FX_CALL grAADrawPoint(const GrVertex *p)  { g3.grEnable(G3_AA_ORDERED); g3.grDrawPoint(p); g3.grDisable(G3_AA_ORDERED); }
void FX_CALL grAADrawLine(const GrVertex *a, const GrVertex *b)
{
    g3.grEnable(G3_AA_ORDERED); g3.grDrawLine(a, b); g3.grDisable(G3_AA_ORDERED);
}
void FX_CALL grAADrawTriangle(const GrVertex *a, const GrVertex *b, const GrVertex *c, FxBool ab, FxBool bc, FxBool ca)
{
    g3.grAADrawTriangle(a, b, c, ab, bc, ca);
}
void FX_CALL grAADrawPolygonVertexList(const int n, const GrVertex vlist[])
{
    if (n < 3) return;
    g3.grEnable(G3_AA_ORDERED);
    g3.grDrawVertexArrayContiguous(G3_POLYGON, (FxU32)n, (void *)vlist, sizeof(GrVertex));
    g3.grDisable(G3_AA_ORDERED);
}
void FX_CALL grAADrawPolygon(const int n, const int ilist[], const GrVertex vlist[])
{
    g3.grEnable(G3_AA_ORDERED); grDrawPolygon(n, ilist, vlist); g3.grDisable(G3_AA_ORDERED);
}

/* ---- buffers ---- */
void FX_CALL grBufferClear(GrColor_t color, GrAlpha_t alpha, FxU16 depth) { g3.grBufferClear(color, alpha, depth); }
void FX_CALL grBufferSwap(int interval)          { g3.grBufferSwap((FxU32)interval); }
int  FX_CALL grBufferNumPending(void)            { FxI32 n = 0; g3.grGet(G3_PENDING_BUFFERSWAPS, sizeof n, &n); return n; }
void FX_CALL grRenderBuffer(GrBuffer_t b)        { g3.grRenderBuffer(b); }
void FX_CALL grClipWindow(FxU32 a, FxU32 b, FxU32 c, FxU32 d) { g3.grClipWindow(a, b, c, d); }

/* ---- rendering state (same numbers in both APIs) ---- */
void FX_CALL grAlphaBlendFunction(GrAlphaBlendFnc_t a, GrAlphaBlendFnc_t b, GrAlphaBlendFnc_t c, GrAlphaBlendFnc_t d) { g3.grAlphaBlendFunction(a, b, c, d); }
void FX_CALL grAlphaCombine(GrCombineFunction_t f, GrCombineFactor_t x, GrCombineLocal_t l, GrCombineOther_t o, FxBool i) { g3.grAlphaCombine(f, x, l, o, i); }
void FX_CALL grAlphaControlsITRGBLighting(FxBool e) { g3.grAlphaControlsITRGBLighting(e); }
void FX_CALL grAlphaTestFunction(GrCmpFnc_t f)      { g3.grAlphaTestFunction(f); }
void FX_CALL grAlphaTestReferenceValue(GrAlpha_t v) { g3.grAlphaTestReferenceValue(v); }
void FX_CALL grChromakeyMode(GrChromakeyMode_t m)   { g3.grChromakeyMode(m); }
void FX_CALL grChromakeyValue(GrColor_t v)          { g3.grChromakeyValue(v); }
void FX_CALL grColorCombine(GrCombineFunction_t f, GrCombineFactor_t x, GrCombineLocal_t l, GrCombineOther_t o, FxBool i) { g3.grColorCombine(f, x, l, o, i); }
void FX_CALL grColorMask(FxBool rgb, FxBool a)      { g3.grColorMask(rgb, a); }
void FX_CALL grConstantColorValue(GrColor_t v)      { g3.grConstantColorValue(v); }
void FX_CALL grConstantColorValue4(float a, float r, float g, float b) { g3.grConstantColorValue(g2_pack_color(g_sh.cformat, a, r, g, b)); }
void FX_CALL grCullMode(GrCullMode_t m)             { g3.grCullMode(m); }
void FX_CALL grDepthBiasLevel(FxI16 level)          { g3.grDepthBiasLevel((FxI32)level); }   /* sign-extended from Glide 2's 16 bits */
void FX_CALL grDepthBufferFunction(GrCmpFnc_t f)    { g3.grDepthBufferFunction(f); }
void FX_CALL grDepthBufferMode(GrDepthBufferMode_t m) { g3.grDepthBufferMode(m); }
void FX_CALL grDepthMask(FxBool m)                  { g3.grDepthMask(m); }
void FX_CALL grDisableAllEffects(void)              { g3.grDisableAllEffects(); }
void FX_CALL grDitherMode(GrDitherMode_t m)         { g3.grDitherMode(m); }
void FX_CALL grFogColorValue(GrColor_t c)           { g3.grFogColorValue(c); }
void FX_CALL grFogMode(GrFogMode_t m)               { g3.grFogMode(g2_fogmode_to_g3((g2_u32)m)); }
void FX_CALL grFogTable(const GrFog_t ft[])         { g3.grFogTable(ft); }
void FX_CALL grGammaCorrectionValue(float v)        { g3.guGammaCorrectionRGB(v, v, v); }
void FX_CALL grCheckForRoom(FxI32 n)                { g3.grCheckForRoom(n); }
void FX_CALL grSplash(float x, float y, float w, float h, FxU32 frame) { g3.grSplash(x, y, w, h, frame); }
void FX_CALL grGlideShamelessPlug(const FxBool on)  { if (on) g3.grEnable(G3_SHAMELESS_PLUG); else g3.grDisable(G3_SHAMELESS_PLUG); }

void FX_CALL grHints(GrHint_t type, FxU32 mask)
{
    switch (type) {
    case G2_HINT_STWHINT:
        g_sh.stwhints = mask;
        if (g_ctx) apply_layout(0);
        break;
    case G2_HINT_ALLOW_MIPMAP_DITHER:
        if (mask) g3.grEnable(G3_ALLOW_MIPMAP_DITHER); else g3.grDisable(G3_ALLOW_MIPMAP_DITHER);
        break;
    default:            /* FIFOCHECKHINT, FPUPRECISION: Glide 3 manages both itself */
        break;
    }
}

/* ---- combine utilities (g2on3.h section 7) ---- */
void FX_CALL grTexCombine(GrChipID_t tmu, GrCombineFunction_t rf, GrCombineFactor_t rx,
                          GrCombineFunction_t af, GrCombineFactor_t ax, FxBool ri, FxBool ai)
{
    g3.grTexCombine(tmu, rf, rx, af, ax, ri, ai);
    if (tmu >= 0 && tmu < 2) {
        g_sh.tmu_local[tmu] = g2_tmu_uses_local(rf, rx, af, ax);
        if (g_ctx) apply_layout(0);
    }
}
void FX_CALL guTexCombineFunction(GrChipID_t tmu, GrTextureCombineFnc_t fnc)
{
    g2_tc_args t = g2_tex_combine_fn(fnc);
    if (!t.valid) { g2_unsupported("guTexCombineFunction with an unknown function"); return; }
    grTexCombine(tmu, t.rgb_fn, t.rgb_factor, t.a_fn, t.a_factor, t.rgb_inv, t.a_inv);
}
void FX_CALL grTexCombineFunction(GrChipID_t tmu, GrTextureCombineFnc_t fnc) { guTexCombineFunction(tmu, fnc); }
void FX_CALL guColorCombineFunction(GrColorCombineFnc_t fnc)
{
    int delta0 = 0; g2_cc_args a = g2_color_combine_fn(fnc, &delta0);
    if (!a.valid) { g2_unsupported("guColorCombineFunction with an unknown function"); return; }
    if (delta0) g2log("guColorCombineFunction(%ld): ITRGB_DELTA0 drawn as iterated RGB", (long)fnc);
    g3.grColorCombine(a.fn, a.factor, a.local, a.other, a.invert);
}
void FX_CALL guAlphaSource(GrAlphaSource_t mode)
{
    g2_cc_args a = g2_alpha_source(mode);
    if (!a.valid) { g2_unsupported("guAlphaSource with an unknown mode"); return; }
    g3.grAlphaCombine(a.fn, a.factor, a.local, a.other, a.invert);
}

/* ---- textures (LOD/aspect converted, g2on3.h section 3) ---- */
FxU32 FX_CALL grTexCalcMemRequired(GrLOD_t lmin, GrLOD_t lmax, GrAspectRatio_t asp, GrTextureFormat_t fmt)
{
    return g3.grTexCalcMemRequired(g2_lod_to_g3(lmin, NULL), g2_lod_to_g3(lmax, NULL), g2_aspect_to_g3(asp, NULL), fmt);
}
FxU32 FX_CALL grTexTextureMemRequired(FxU32 evenOdd, GrTexInfo *info)
{
    GrTexInfo t; tex_enums(info, &t, "grTexTextureMemRequired");
    return g3.grTexTextureMemRequired(evenOdd, &t);
}
FxU32 FX_CALL grTexMinAddress(GrChipID_t tmu) { return g3.grTexMinAddress(tmu); }
FxU32 FX_CALL grTexMaxAddress(GrChipID_t tmu) { return g3.grTexMaxAddress(tmu); }
void FX_CALL grTexSource(GrChipID_t tmu, FxU32 start, FxU32 evenOdd, GrTexInfo *info)
{
    GrTexInfo t; tex_enums(info, &t, "grTexSource");
    g3.grTexSource(tmu, start, evenOdd, &t);
}
void FX_CALL grTexDownloadMipMap(GrChipID_t tmu, FxU32 start, FxU32 evenOdd, GrTexInfo *info)
{
    GrTexInfo t; tex_enums(info, &t, "grTexDownloadMipMap");
    g3.grTexDownloadMipMap(tmu, start, evenOdd, &t);
}
void FX_CALL grTexDownloadMipMapLevel(GrChipID_t tmu, FxU32 start, GrLOD_t thisLod, GrLOD_t largeLod,
                                      GrAspectRatio_t asp, GrTextureFormat_t fmt, FxU32 evenOdd, void *data)
{
    g3.grTexDownloadMipMapLevel(tmu, start, g2_lod_to_g3(thisLod, NULL), g2_lod_to_g3(largeLod, NULL),
                                g2_aspect_to_g3(asp, NULL), fmt, evenOdd, data);
}
void FX_CALL grTexDownloadMipMapLevelPartial(GrChipID_t tmu, FxU32 start, GrLOD_t thisLod, GrLOD_t largeLod,
                                             GrAspectRatio_t asp, GrTextureFormat_t fmt, FxU32 evenOdd,
                                             void *data, int s, int e)
{
    g3.grTexDownloadMipMapLevelPartial(tmu, start, g2_lod_to_g3(thisLod, NULL), g2_lod_to_g3(largeLod, NULL),
                                       g2_aspect_to_g3(asp, NULL), fmt, evenOdd, data, s, e);
}
void FX_CALL grTexMultibaseAddress(GrChipID_t tmu, GrTexBaseRange_t range, FxU32 start, FxU32 evenOdd, GrTexInfo *info)
{
    GrTexInfo t; tex_enums(info, &t, "grTexMultibaseAddress");
    g3.grTexMultibaseAddress(tmu, range, start, evenOdd, &t);
}
void FX_CALL grTexMultibase(GrChipID_t tmu, FxBool e)                 { g3.grTexMultibase(tmu, e); }
void FX_CALL grTexClampMode(GrChipID_t tmu, GrTextureClampMode_t s, GrTextureClampMode_t t) { g3.grTexClampMode(tmu, s, t); }
void FX_CALL grTexFilterMode(GrChipID_t tmu, GrTextureFilterMode_t mn, GrTextureFilterMode_t mg) { g3.grTexFilterMode(tmu, mn, mg); }
void FX_CALL grTexMipMapMode(GrChipID_t tmu, GrMipMapMode_t m, FxBool blend) { g3.grTexMipMapMode(tmu, m, blend); }
void FX_CALL grTexLodBiasValue(GrChipID_t tmu, float bias)            { g3.grTexLodBiasValue(tmu, bias); }
void FX_CALL grTexDetailControl(GrChipID_t tmu, int lod_bias, FxU8 scale, float dmax) { g3.grTexDetailControl(tmu, lod_bias, scale, dmax); }
/* Glide 3 keeps one palette / NCC table for the board; Glide 2 names a TMU. */
void FX_CALL grTexDownloadTable(GrChipID_t tmu, GrTexTable_t type, void *data) { (void)tmu; g3.grTexDownloadTable(type, data); }
void FX_CALL grTexDownloadTablePartial(GrChipID_t tmu, GrTexTable_t type, void *data, int s, int e) { (void)tmu; g3.grTexDownloadTablePartial(type, data, s, e); }
void FX_CALL grTexNCCTable(GrChipID_t tmu, GrNCCTable_t table)        { (void)tmu; g3.grTexNCCTable(table); }

/* ---- linear frame buffer ---- */
FxBool FX_CALL grLfbLock(GrLock_t type, GrBuffer_t buf, GrLfbWriteMode_t wm, GrOriginLocation_t org, FxBool pp, GrLfbInfo_t *info)
{
    return g3.grLfbLock(type, buf, wm, org, pp, info);
}
FxBool FX_CALL grLfbUnlock(GrLock_t type, GrBuffer_t buf) { return g3.grLfbUnlock(type, buf); }
FxBool FX_CALL grLfbReadRegion(GrBuffer_t b, FxU32 x, FxU32 y, FxU32 w, FxU32 h, FxU32 stride, void *dst)
{
    return g3.grLfbReadRegion(b, x, y, w, h, stride, dst);
}
FxBool FX_CALL grLfbWriteRegion(GrBuffer_t b, FxU32 x, FxU32 y, GrLfbSrcFmt_t fmt, FxU32 w, FxU32 h, FxI32 stride, void *src)
{
    return g3.grLfbWriteRegion(b, x, y, fmt, w, h, FXFALSE, stride, src);   /* Glide 2: no pixel pipeline */
}
void FX_CALL grLfbConstantAlpha(GrAlpha_t a)                 { g3.grLfbConstantAlpha(a); }
void FX_CALL grLfbConstantDepth(FxU16 d)                     { g3.grLfbConstantDepth(d); }
void FX_CALL grLfbWriteColorFormat(GrColorFormat_t f)        { g3.grLfbWriteColorFormat(f); }
void FX_CALL grLfbWriteColorSwizzle(FxBool sb, FxBool sw)    { g3.grLfbWriteColorSwizzle(sb, sw); }

/* ---- utilities ---- */
float FX_CALL guFogTableIndexToW(int i)                      { return g3.guFogTableIndexToW(i); }
void  FX_CALL guFogGenerateExp(GrFog_t t[], float d)         { g3.guFogGenerateExp(t, d); }
void  FX_CALL guFogGenerateExp2(GrFog_t t[], float d)        { g3.guFogGenerateExp2(t, d); }
void  FX_CALL guFogGenerateLinear(GrFog_t t[], float n, float f) { g3.guFogGenerateLinear(t, n, f); }
int   FX_CALL guEncodeRLE16(void *dst, void *src, FxU32 w, FxU32 h) { return g3.guEncodeRLE16(dst, src, w, h); }
FxU32 FX_CALL guEndianSwapWords(FxU32 v)  { return ((v & 0xFFFF0000u) >> 16) | (v << 16); }
FxU16 FX_CALL guEndianSwapBytes(FxU16 v)  { return (FxU16)(((v & 0xFF00) >> 8) | (v << 8)); }

/* ---- not yet: refused loudly (plan §2: no staged title imports these) ---- */
GrMipMapId_t FX_CALL guTexAllocateMemory(GrChipID_t a, FxU8 b, int c, int d, GrTextureFormat_t e, GrMipMapMode_t f,
    GrLOD_t g, GrLOD_t h, GrAspectRatio_t i, GrTextureClampMode_t j, GrTextureClampMode_t k,
    GrTextureFilterMode_t l, GrTextureFilterMode_t m, float n, FxBool o)
{ (void)a;(void)b;(void)c;(void)d;(void)e;(void)f;(void)g;(void)h;(void)i;(void)j;(void)k;(void)l;(void)m;(void)n;(void)o;
  g2_unsupported("guTexAllocateMemory"); return GR_NULL_MIPMAP_HANDLE; }
FxBool FX_CALL guTexChangeAttributes(GrMipMapId_t a, int b, int c, GrTextureFormat_t d, GrMipMapMode_t e, GrLOD_t f,
    GrLOD_t g, GrAspectRatio_t h, GrTextureClampMode_t i, GrTextureClampMode_t j, GrTextureFilterMode_t k, GrTextureFilterMode_t l)
{ (void)a;(void)b;(void)c;(void)d;(void)e;(void)f;(void)g;(void)h;(void)i;(void)j;(void)k;(void)l;
  g2_unsupported("guTexChangeAttributes"); return FXFALSE; }
GrMipMapId_t FX_CALL guTexGetCurrentMipMap(GrChipID_t t) { (void)t; g2_unsupported("guTexGetCurrentMipMap"); return GR_NULL_MIPMAP_HANDLE; }
GrMipMapInfo *FX_CALL guTexGetMipMapInfo(GrMipMapId_t m) { (void)m; g2_unsupported("guTexGetMipMapInfo"); return NULL; }
FxU32 FX_CALL guTexMemQueryAvail(GrChipID_t t)           { (void)t; g2_unsupported("guTexMemQueryAvail"); return 0; }
void  FX_CALL guTexMemReset(void)                        { g2_unsupported("guTexMemReset"); }
void  FX_CALL guTexDownloadMipMap(GrMipMapId_t m, const void *s, const GuNccTable *t) { (void)m;(void)s;(void)t; g2_unsupported("guTexDownloadMipMap"); }
void  FX_CALL guTexDownloadMipMapLevel(GrMipMapId_t m, GrLOD_t l, const void **s)     { (void)m;(void)l;(void)s; g2_unsupported("guTexDownloadMipMapLevel"); }
void  FX_CALL guTexSource(GrMipMapId_t id)               { (void)id; g2_unsupported("guTexSource"); }
FxU16 *FX_CALL guTexCreateColorMipMap(void)              { g2_unsupported("guTexCreateColorMipMap"); return NULL; }
FxBool FX_CALL gu3dfGetInfo(const char *f, Gu3dfInfo *i) { (void)f;(void)i; g2_unsupported("gu3dfGetInfo"); return FXFALSE; }
FxBool FX_CALL gu3dfLoad(const char *f, Gu3dfInfo *i)    { (void)f;(void)i; g2_unsupported("gu3dfLoad"); return FXFALSE; }
void  FX_CALL guDrawTriangleWithClip(const GrVertex *a, const GrVertex *b, const GrVertex *c)   { (void)a;(void)b;(void)c; g2_unsupported("guDrawTriangleWithClip"); }
void  FX_CALL guAADrawTriangleWithClip(const GrVertex *a, const GrVertex *b, const GrVertex *c) { (void)a;(void)b;(void)c; g2_unsupported("guAADrawTriangleWithClip"); }
void  FX_CALL guDrawPolygonVertexListWithClip(int n, const GrVertex v[]) { (void)n;(void)v; g2_unsupported("guDrawPolygonVertexListWithClip"); }
void  FX_CALL ConvertAndDownloadRle(GrChipID_t a, FxU32 b, GrLOD_t c, GrLOD_t d, GrAspectRatio_t e, GrTextureFormat_t f,
    FxU32 g, FxU8 *h, long i, FxU32 j, FxU32 k, FxU32 l, FxU32 m, FxU32 n, FxU32 o, FxU16 *p)
{ (void)a;(void)b;(void)c;(void)d;(void)e;(void)f;(void)g;(void)h;(void)i;(void)j;(void)k;(void)l;(void)m;(void)n;(void)o;(void)p;
  g2_unsupported("ConvertAndDownloadRle"); }

BOOL WINAPI DllMain(HINSTANCE h, DWORD why, LPVOID r)
{
    (void)r;
    if (why == DLL_PROCESS_ATTACH) { g_self = h; DisableThreadLibraryCalls(h); }
    return TRUE;
}
