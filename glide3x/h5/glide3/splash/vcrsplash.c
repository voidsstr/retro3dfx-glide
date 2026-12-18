/*
** vcrsplash.c - [retro3dfx splash] 3dfxspl3.dll for OUR h5 glide3x: the
** voodoo-cleanroom splash. Original code and original art (vcrsplash_art.h);
** it replaces the third-party 3dfxSpl3.dll the stack used to borrow from
** AmigaMerlin 3.1, and needs no change to Glide: it implements exactly the
** interface glide3x/h5/glide3/src/gsst.c doSplash() loads.
**
**   gsst.c                                   this DLL
**   LoadLibrary("3dfxspl3.dll")              (FX_GLIDE_NO_PLUGIN=1: never loaded)
**   GetProcAddress "_fxSplashInit@24"        fxSplashInit: finds Glide, draws NOTHING
**                  "_fxSplashShutdown@0"     fxSplashShutdown: forgets Glide
**                  "_fxSplash@20"            fxSplash: the animation (via grSplash;
**                                            FX_GLIDE_NO_SPLASH: never called)
**                  "_fxSplashPlug@16"        fxSplashPlug: NULL = no corner logo
**
** Glide wraps every call into this DLL in grGlideGetState/grGlideSetState
** (gsst.c doSplash, gsplash.c grSplash), so the state the splash changes is
** put back before the game draws. The DLL leaves every buffer cleared to
** black (and the depth buffer to its far value) exactly as grSstWinOpen's
** clearBuffers() left them, so a game's first frame is unaffected. After the
** animation nothing in here runs again: fxSplashPlug is called only under
** FX_GLIDE_SHAMELESS_PLUG, and it returns NULL.
**
** Glide's entry points are looked up at run time in the module that called
** fxSplashInit (our glide3x, whatever its file name), falling back to
** "glide3x.dll" - never a static import. No C runtime: the entry point is
** our own DllMain (nothing runs at DLL_PROCESS_DETACH), and the imports are
** kernel32's GetTickCount, Sleep, GetModuleHandleA, GetProcAddress and
** DisableThreadLibraryCalls - all present on Windows 95/98 and XP SP3.
** GetModuleHandleExA (XP+) is itself looked up, not imported.
** Built for a Pentium III floor: x87 maths, no SSE2.
*/
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include "vcrsplash_art.h"

typedef unsigned long FxU32;
typedef long          FxI32;
typedef long          FxBool;
typedef FxU32         GrColor_t;

/* Glide 3 constants used here (values from 3dfx's GPL glide3x/h5 glide.h) */
#define GR_PARAM_XY       0x01
#define GR_PARAM_RGB      0x20
#define GR_PARAM_DISABLE  0x00
#define GR_PARAM_ENABLE   0x01
#define GR_COMBINE_FUNCTION_LOCAL 0x1
#define GR_COMBINE_FACTOR_NONE    0x0
#define GR_COMBINE_LOCAL_ITERATED 0x0
#define GR_COMBINE_LOCAL_CONSTANT 0x1
#define GR_COMBINE_OTHER_NONE     0x2
#define GR_CULL_DISABLE           0x0
#define GR_WINDOW_COORDS          0x00
#define GR_ORIGIN_UPPER_LEFT      0x0
#define GR_BUFFER_BACKBUFFER      0x1
#define GR_CMP_ALWAYS             0x7

/* every vertex parameter Glide 3 knows other than XY and RGB: disabled */
static const FxU32 vs_other_params[] = {
    0x02, 0x03, 0x04, 0x05,          /* Z W Q FOG_EXT */
    0x10, 0x30,                      /* A PARGB */
    0x40, 0x41, 0x42, 0x50, 0x51, 0x52 /* ST0-2 Q0-2 */
};

/* name, stdcall argument bytes, prototype */
#define VS_G3_FUNCS \
    F(void, grVertexLayout,      12, (FxU32, FxI32, FxU32)) \
    F(void, grColorCombine,      20, (FxI32, FxI32, FxI32, FxI32, FxBool)) \
    F(void, grAlphaCombine,      20, (FxI32, FxI32, FxI32, FxI32, FxBool)) \
    F(void, grDisableAllEffects,  0, (void)) \
    F(void, grDepthMask,          4, (FxBool)) \
    F(void, grDepthBufferFunction,4, (FxI32)) \
    F(void, grColorMask,          8, (FxBool, FxBool)) \
    F(void, grCullMode,           4, (FxI32)) \
    F(void, grCoordinateSpace,    4, (FxI32)) \
    F(void, grSstOrigin,          4, (FxI32)) \
    F(void, grClipWindow,        16, (FxU32, FxU32, FxU32, FxU32)) \
    F(void, grRenderBuffer,       4, (FxI32)) \
    F(void, grBufferClear,       12, (GrColor_t, FxU32, FxU32)) \
    F(void, grBufferSwap,         4, (FxU32)) \
    F(void, grDrawTriangle,      12, (const void *, const void *, const void *))

static struct {
#define F(ret, name, bytes, args) ret (__stdcall *name) args;
    VS_G3_FUNCS
#undef F
} g3;

static int      g_ok;          /* fxSplashInit found every Glide entry point */
static unsigned g_numColBuf, g_numAuxBuf;
static vs_vert  g_verts[VS_MAX_TRIS * 3];   /* static: no stack probe, no CRT */

/* gcc may emit these for structure copies; there is no C runtime here */
void *memset(void *d, int c, size_t n) { unsigned char *p = d; while (n--) *p++ = (unsigned char)c; return d; }
void *memcpy(void *d, const void *s, size_t n) { unsigned char *p = d; const unsigned char *q = s; while (n--) *p++ = *q++; return d; }

static FARPROC vs_sym(HMODULE m, const char *name, int bytes)
{
    char buf[64];
    FARPROC p;
    int i = 0, j;
    unsigned b = (unsigned)bytes;
    char num[8];
    int nn = 0;
    /* "_name@N" without a C runtime */
    buf[i++] = '_';
    for (j = 0; name[j] && i < 50; j++) buf[i++] = name[j];
    buf[i++] = '@';
    do { num[nn++] = (char)('0' + b % 10u); b /= 10u; } while (b && nn < 7);
    while (nn) buf[i++] = num[--nn];
    buf[i] = 0;
    if ((p = GetProcAddress(m, buf)) != NULL) return p;          /* _name@N */
    if ((p = GetProcAddress(m, buf + 1)) != NULL) return p;      /* name@N  */
    return GetProcAddress(m, name);                              /* name    */
}

static int vs_resolve(HMODULE m)
{
    int missing = 0;
    if (!m) return 0;
#define F(ret, name, bytes, args) \
    if ((*(FARPROC *)&g3.name = vs_sym(m, #name, bytes)) == NULL) missing++;
    VS_G3_FUNCS
#undef F
    return missing == 0;
}

/* the module that contains `addr` (our glide3x when addr is the caller) */
typedef BOOL (WINAPI *GetModuleHandleExA_t)(DWORD, LPCSTR, HMODULE *);
static HMODULE vs_module_of(const void *addr)
{
    HMODULE k = GetModuleHandleA("kernel32.dll"), m = NULL;
    GetModuleHandleExA_t gmhx = k ? (GetModuleHandleExA_t)GetProcAddress(k, "GetModuleHandleExA") : NULL;
    /* 0x4 = FROM_ADDRESS, 0x2 = UNCHANGED_REFCOUNT */
    if (gmhx && gmhx(0x4 | 0x2, (LPCSTR)addr, &m)) return m;
    return NULL;
}

__declspec(dllexport) FxBool __stdcall
fxSplashInit(FxU32 hWnd, FxU32 screenWidth, FxU32 screenHeight,
             FxU32 numColBuf, FxU32 numAuxBuf, FxU32 colorFormat)
{
    HMODULE self = vs_module_of((const void *)fxSplashInit);
    HMODULE caller = vs_module_of(__builtin_return_address(0));
    (void)hWnd; (void)screenWidth; (void)screenHeight; (void)colorFormat;
    g_ok = 0;
    if (caller && caller != self && vs_resolve(caller)) g_ok = 1;
    else if (vs_resolve(GetModuleHandleA("glide3x.dll"))) g_ok = 1;
    g_numColBuf = (unsigned)numColBuf;
    g_numAuxBuf = (unsigned)numAuxBuf;
    /* Draws nothing: Glide calls this at every grSstWinOpen, including with
     * FX_GLIDE_NO_SPLASH set. FALSE makes gsst.c unload the DLL cleanly. */
    return g_ok ? 1 : 0;
}

__declspec(dllexport) void __stdcall fxSplashShutdown(void)
{
    g_ok = 0;
}

static void vs_setup(float x, float y, float w, float h)
{
    unsigned i;
    g3.grDisableAllEffects();                 /* blend off, alpha test always, no
                                                 chroma, no depth, no fog */
    g3.grDepthMask(0);
    g3.grDepthBufferFunction(GR_CMP_ALWAYS);
    g3.grColorMask(1, 0);
    g3.grCullMode(GR_CULL_DISABLE);
    g3.grCoordinateSpace(GR_WINDOW_COORDS);
    g3.grSstOrigin(GR_ORIGIN_UPPER_LEFT);
    g3.grRenderBuffer(GR_BUFFER_BACKBUFFER);
    g3.grClipWindow((FxU32)x, (FxU32)y, (FxU32)(x + w), (FxU32)(y + h));
    g3.grColorCombine(GR_COMBINE_FUNCTION_LOCAL, GR_COMBINE_FACTOR_NONE,
                      GR_COMBINE_LOCAL_ITERATED, GR_COMBINE_OTHER_NONE, 0);
    g3.grAlphaCombine(GR_COMBINE_FUNCTION_LOCAL, GR_COMBINE_FACTOR_NONE,
                      GR_COMBINE_LOCAL_CONSTANT, GR_COMBINE_OTHER_NONE, 0);
    for (i = 0; i < sizeof vs_other_params / sizeof vs_other_params[0]; i++)
        g3.grVertexLayout(vs_other_params[i], 0, GR_PARAM_DISABLE);
    g3.grVertexLayout(GR_PARAM_XY, 0, GR_PARAM_ENABLE);
    g3.grVertexLayout(GR_PARAM_RGB, 8, GR_PARAM_ENABLE);
}

static void vs_draw(const vs_layout_t *L, unsigned t)
{
    int i, n = vs_frame(L, t, g_verts, VS_MAX_TRIS);
    for (i = 0; i < n; i++)
        g3.grDrawTriangle(&g_verts[i * 3], &g_verts[i * 3 + 1], &g_verts[i * 3 + 2]);
}

__declspec(dllexport) void __stdcall
fxSplash(float x, float y, float w, float h, FxU32 frameNumber)
{
    vs_layout_t L;
    unsigned t, t0, now, frame_start, i;
    int frames = 0;
    if (!g_ok) return;
    L = vs_layout(x, y, w, h);
    if (!vs_frame_mode((unsigned)frameNumber, &t)) {   /* one frame, app swaps */
        vs_setup(x, y, w, h);
        vs_draw(&L, t);
        return;
    }
    if (!vs_can_play(g_numColBuf) || !L.ok) return;
    vs_setup(x, y, w, h);
    t0 = GetTickCount();
    for (;;) {
        frame_start = GetTickCount();
        now = frame_start - t0;
        if (!vs_continue(now, frames)) break;
        g3.grBufferClear(0, 0, 0);
        vs_draw(&L, now);
        g3.grBufferSwap(1);
        frames++;
        t = vs_pace_sleep(GetTickCount() - frame_start);
        if (t) Sleep(t);
    }
    /* leave every colour buffer black and depth at its far value, as
     * grSstWinOpen's clearBuffers() did before the splash */
    if (g_numAuxBuf) g3.grDepthMask(1);
    for (i = 0; i < g_numColBuf && i < 4u; i++) {
        g3.grBufferClear(0, 0, 0xFFFFFFFFUL);
        g3.grBufferSwap(1);
    }
    if (g_numAuxBuf) g3.grDepthMask(0);
}

/* The "shameless plug" corner logo: none. */
__declspec(dllexport) const void * __stdcall
fxSplashPlug(FxU32 *w, FxU32 *h, FxI32 *strideInBytes, FxI32 *format)
{
    if (w) *w = 0;
    if (h) *h = 0;
    if (strideInBytes) *strideInBytes = 0;
    if (format) *format = 0;
    return NULL;
}

BOOL WINAPI DllMainCRTStartup(HINSTANCE h, DWORD reason, LPVOID reserved)
{
    (void)reserved;
    if (reason == DLL_PROCESS_ATTACH) DisableThreadLibraryCalls(h);
    return TRUE;
}
