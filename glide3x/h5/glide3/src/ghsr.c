/*
** ghsr.c - [retro3dfx HSR] the DLL side of the hidden-geometry culler.
**
** Clean-room lane (voodoo-cleanroom h5 Glide, fork branch retro3dfx-hsr).
** The model and the decisions are in ghsr.h (Win32-free, compiled by
** retro-agent's tests/native/test_h5_glide_hsr.c); this file is the glue:
** the environment, the GC the grid belongs to, the hook entry points, and the
** statistics line.
**
** SWITCHES (process environment only - plain getenv, never hwcGetenv's
** registry fallback, so a value left under the 3dfx key cannot turn it on for
** every Glide application on the box):
**   FX_GLIDE_HSR=<level>       0 / unset / anything else: OFF - every hook site
**                              is one load-and-branch on _grHsrLevel, and the
**                              only call this file ever gets is _grHsrEnv()
**                              once from _GlideInitEnvironment.
**                              1: test only large primitives (sample rectangle
**                                 >= FX_GLIDE_HSR_MINAREA pixels, default 1024)
**                              2: test every primitive
**                              3: as 2, and two consecutive drawn occluders
**                                 that share an edge also bound the tiles
**                                 inside their union (a quad's diagonal) -
**                                 one more assumption, ghsr.h M6
**                              Occluders are recorded at every level.
**   FX_GLIDE_HSR_SLI=1         also run with SLI (more than one chip, no AA).
**                              Unset: an SLI session is left alone.
**   FX_GLIDE_HSR_MINAREA=<px>  level 1's threshold.
**   FX_GLIDE_HSR_STATS=<file>  one JSON line per fullscreen session appended
**                              to <file>: triangles and strips/fans seen,
**                              tested, dropped, recorded; tiles; grid resets
**                              by reason; the CPU time spent in the culler
**                              (rdtsc, converted with QueryPerformanceCounter
**                              over the session). Unset: nothing is timed.
**
** Nothing here imports anything glide3x.dll did not import already:
** QueryPerformanceCounter/Frequency and WriteFile come through GetProcAddress,
** the line is formatted without printf, and the file is opened with the
** already-imported CreateFileA at the session's start (so a bad path is
** reported before the run, and DLL_PROCESS_DETACH creates no file).
*/
#include <stdlib.h>
#include <string.h>

#include <3dfx.h>
#include <glidesys.h>

#define FX_DLL_DEFINITION
#include <fxdll.h>
#include <glide.h>

#include "fxglide.h"
#include "fxcmd.h"
#include "ghsr.h"

/* ghsr.h's copies of the register bits and API values are h3defs.h's / glide.h's */
typedef char ghsr_pin_fbz[(GHSR_FBZ_ENRECTCLIP == SST_ENRECTCLIP &&
                           GHSR_FBZ_ENCHROMAKEY == SST_ENCHROMAKEY &&
                           GHSR_FBZ_ENSTIPPLE == SST_ENSTIPPLE &&
                           GHSR_FBZ_WBUFFER == SST_WBUFFER &&
                           GHSR_FBZ_ENDEPTHBUFFER == SST_ENDEPTHBUFFER &&
                           GHSR_FBZ_ZFUNC_SHIFT == SST_ZFUNC_SHIFT &&
                           GHSR_FBZ_ZAWRMASK == SST_ZAWRMASK &&
                           GHSR_FBZ_ENSTIPPLEPATTERN == SST_ENSTIPPLEPATTERN &&
                           GHSR_FBZ_ENALPHAMASK == SST_ENALPHAMASK &&
                           GHSR_FBZ_ENZBIAS == SST_ENZBIAS &&
                           GHSR_FBZ_YORIGIN == SST_YORIGIN &&
                           GHSR_FBZ_ENALPHABUFFER == SST_ENALPHABUFFER &&
                           GHSR_FBZ_ZCMP_ZACOLOR == SST_ZCOMPARE_TO_ZACOLOR &&
                           GHSR_FBZ_DEPTH_FLOAT_SEL == SST_DEPTH_FLOAT_SEL) ? 1 : -1];
typedef char ghsr_pin_other[(GHSR_AM_ENALPHAFUNC == SST_ENALPHAFUNC &&
                             GHSR_AM_ALPHAFUNC_SHIFT == SST_ALPHAFUNC_SHIFT &&
                             GHSR_AM_ENALPHABLEND == SST_ENALPHABLEND &&
                             GHSR_SM_ENABLE == SST_STENCIL_ENABLE &&
                             GHSR_SM_WMASK == SST_STENCIL_WMASK &&
                             GHSR_CR_ENCHROMARANGE == SST_ENCHROMARANGE &&
                             GHSR_TC_ENCHROMAKEY_TMU == SST_ENCHROMAKEY_TMU &&
                             GHSR_ZA_DEPTH == SST_ZACOLOR_DEPTH &&
                             GHSR_RM_3D_MODE == SST_RM_3D_MODE &&
                             GHSR_RM_32BPP == SST_RM_32BPP &&
                             GHSR_RM_YORIGIN_TOP == SST_RM_YORIGIN_TOP) ? 1 : -1];
typedef char ghsr_pin_api[(GHSR_CMP_NEVER == GR_CMP_NEVER && GHSR_CMP_LESS == GR_CMP_LESS &&
                           GHSR_CMP_LEQUAL == GR_CMP_LEQUAL && GHSR_CMP_ALWAYS == GR_CMP_ALWAYS &&
                           GHSR_CULL_DISABLE == GR_CULL_DISABLE &&
                           GHSR_CULL_NEGATIVE == GR_CULL_NEGATIVE &&
                           GHSR_CULL_POSITIVE == GR_CULL_POSITIVE &&
                           GR_VTX_PTR_ARRAY == 1 && GR_VTX_PTR == 0 &&
                           kSetupFan == 1 && kSetupStrip == 0 &&
                           sizeof(float *) == sizeof(float)) ? 1 : -1];

/* where a failure is written for the operator: the current directory, else %TEMP% */
#define HSR_ERR_FILE "glidehsr.err"

FxI32 _grHsrLevel;              /* the hook sites' test: 0 = off */

static ghsr_t *hsr;             /* allocated at the first fullscreen open with HSR on */
static GrGC   *hsrGC;           /* the fullscreen GC whose frames the grid follows */
static int     hsrTail;         /* inside the tail packet of a dropped strip/fan */
static int     hsrLevelEnv, hsrMinArea = 1024, hsrAllowSli;

/* statistics */
static int      hsrStats;       /* FX_GLIDE_HSR_STATS given */
static char     hsrPath[MAX_PATH + 1];
static HANDLE   hsrFile = INVALID_HANDLE_VALUE;
static ghsr_u64 hsrCycTri, hsrCycList, hsrCycOther, hsrTsc0, hsrQpc0, hsrQpf;
static int      hsrSessionOpen;

typedef BOOL (WINAPI *hsrQpcProc)(LARGE_INTEGER *);
typedef BOOL (WINAPI *hsrWriteProc)(HANDLE, LPCVOID, DWORD, LPDWORD, LPOVERLAPPED);
static int          hsrApiDone;
static hsrQpcProc   hsrQpc, hsrQpfProc;
static hsrWriteProc hsrWrite;

static __inline ghsr_u64
hsrTsc(void)
{
  unsigned int lo, hi;
  __asm__ __volatile__("rdtsc" : "=a"(lo), "=d"(hi));
  return ((ghsr_u64) hi << 32) | lo;
}

static void
hsrApi(void)
{
  HMODULE k32;

  if (hsrApiDone)
    return;
  hsrApiDone = 1;
  k32 = GetModuleHandleA("kernel32.dll");
  if (!k32)
    return;
  hsrQpc = (hsrQpcProc) GetProcAddress(k32, "QueryPerformanceCounter");
  hsrQpfProc = (hsrQpcProc) GetProcAddress(k32, "QueryPerformanceFrequency");
  hsrWrite = (hsrWriteProc) GetProcAddress(k32, "WriteFile");
}

static ghsr_u64
hsrQpcNow(void)
{
  LARGE_INTEGER v;
  if (hsrQpc && hsrQpc(&v))
    return (ghsr_u64) v.QuadPart;
  return 0;
}

/* ---- a tiny formatter (no printf: also safe at DLL_PROCESS_DETACH) -------- */

typedef struct { char *p; char *end; } hsrBuf;

static void
hsrPuts(hsrBuf *b, const char *s)
{
  while (*s && b->p < b->end)
    *b->p++ = *s++;
}

static void
hsrPutU(hsrBuf *b, ghsr_u64 v)
{
  char t[24];
  int n = 0;
  do { t[n++] = (char) ('0' + (int) (v % 10u)); v /= 10u; } while (v && n < 23);
  while (n > 0 && b->p < b->end)
    *b->p++ = t[--n];
}

/* v >= 0 with three decimals */
static void
hsrPutF(hsrBuf *b, double v)
{
  ghsr_u64 m;
  if (!(v >= 0.0)) v = 0.0;
  if (v > 1.0e15) v = 1.0e15;
  m = (ghsr_u64) (v * 1000.0 + 0.5);
  hsrPutU(b, m / 1000u);
  hsrPuts(b, ".");
  hsrPutU(b, (m / 100u) % 10u);
  hsrPutU(b, (m / 10u) % 10u);
  hsrPutU(b, m % 10u);
}

static void
hsrKeyU(hsrBuf *b, const char *k, ghsr_u64 v)
{
  hsrPuts(b, ",\"");
  hsrPuts(b, k);
  hsrPuts(b, "\":");
  hsrPutU(b, v);
}

static void
hsrKeyF(hsrBuf *b, const char *k, double v)
{
  hsrPuts(b, ",\"");
  hsrPuts(b, k);
  hsrPuts(b, "\":");
  hsrPutF(b, v);
}

/* JSON string: the path characters that need it escaped */
static void
hsrPutStr(hsrBuf *b, const char *s)
{
  hsrPuts(b, "\"");
  for (; *s && b->p < b->end; s++) {
    if (*s == '\\' || *s == '"') {
      if (b->p + 1 < b->end) { *b->p++ = '\\'; *b->p++ = *s; }
    } else if ((unsigned char) *s >= 0x20) {
      *b->p++ = *s;
    }
  }
  hsrPuts(b, "\"");
}

/* A failure the operator must see without a debugger: the debugger output,
 * and (unless at process exit) the same text appended to glidehsr.err in the
 * current directory, else %TEMP%. */
static void
hsrFail(const char *what, DWORD err, int noFiles)
{
  char msg[2 * MAX_PATH + 160];
  hsrBuf b;
  HANDLE h;

  b.p = msg;
  b.end = msg + sizeof(msg) - 1;
  hsrPuts(&b, "glide3x h5 FX_GLIDE_HSR: ");
  hsrPuts(&b, what);
  if (hsrPath[0]) {
    hsrPuts(&b, " [file \"");
    hsrPuts(&b, hsrPath);
    hsrPuts(&b, "\"]");
  }
  if (err) {
    hsrPuts(&b, " [Windows error ");
    hsrPutU(&b, err);
    hsrPuts(&b, "]");
  }
  hsrPuts(&b, "\r\n");
  *b.p = '\0';
  OutputDebugStringA(msg);
  GDBG_INFO(0, "%s", msg);
  if (noFiles)
    return;
  hsrApi();
  h = CreateFileA(HSR_ERR_FILE, FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL,
                  OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
  if (h == INVALID_HANDLE_VALUE) {
    const char *t = getenv("TEMP");
    char tmp[MAX_PATH + 32];
    if (t && *t && strlen(t) < MAX_PATH) {
      hsrBuf tb;
      tb.p = tmp;
      tb.end = tmp + sizeof(tmp) - 1;
      hsrPuts(&tb, t);
      hsrPuts(&tb, "\\" HSR_ERR_FILE);
      *tb.p = '\0';
      h = CreateFileA(tmp, FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL,
                      OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    }
  }
  if (h != INVALID_HANDLE_VALUE) {
    DWORD done = 0;
    if (hsrWrite)
      hsrWrite(h, msg, (DWORD) strlen(msg), &done, NULL);
    CloseHandle(h);
  }
}

/* "  1 " -> 1; anything that is not a plain non-negative integer -> -1 */
static int
hsrEnvInt(const char *e)
{
  long v = 0;
  int digits = 0;

  if (!e)
    return -1;
  while (*e == ' ' || *e == '\t' || *e == '"')
    e++;
  while (*e >= '0' && *e <= '9' && digits < 9) {
    v = v * 10 + (*e - '0');
    e++;
    digits++;
  }
  while (*e == ' ' || *e == '\t' || *e == '"')
    e++;
  if (!digits || *e)
    return -1;
  return (int) v;
}

/* ---- the switch: once, from _GlideInitEnvironment ------------------------- */

void
_grHsrEnv(void)
{
  const char *e = getenv("FX_GLIDE_HSR");
  int v;

  if (!e)
    return;                      /* unset: off, and nothing else happens */
  v = hsrEnvInt(e);
  if (v <= 0) {
    if (v < 0)
      hsrFail("FX_GLIDE_HSR is not 0, 1, 2 or 3 - left OFF", 0, 0);
    return;
  }
  hsrLevelEnv = v > 3 ? 3 : v;
  v = hsrEnvInt(getenv("FX_GLIDE_HSR_MINAREA"));
  if (v >= 0)
    hsrMinArea = v;
  hsrAllowSli = hsrEnvInt(getenv("FX_GLIDE_HSR_SLI")) == 1;
  e = getenv("FX_GLIDE_HSR_STATS");
  if (e) {
    const char *b, *t;
    size_t n;
    for (b = e; *b == ' ' || *b == '\t' || *b == '"'; b++)
      ;
    for (t = b + strlen(b); t > b && (t[-1] == ' ' || t[-1] == '\t' || t[-1] == '"'); t--)
      ;
    n = (size_t) (t - b);
    if (n > 0 && n <= MAX_PATH) {
      memcpy(hsrPath, b, n);
      hsrPath[n] = '\0';
      hsrStats = 1;
    }
  }
  _grHsrLevel = hsrLevelEnv;
}

/* ---- the session ------------------------------------------------------------ */

static void
hsrWriteLine(const char *end, int atExit)
{
  static char line[2048];
  hsrBuf b;
  const ghsr_count *n = &hsr->n;
  ghsr_u64 tsc1 = hsrTsc(), qpc1 = hsrQpcNow(), cyc;
  double secs = 0.0, hz = 0.0, ms = 0.0;
  char exe[MAX_PATH + 1];
  const char *base = exe;
  DWORD done = 0;

  if (hsrFile == INVALID_HANDLE_VALUE)
    return;
  if (hsrQpf && qpc1 > hsrQpc0)
    secs = (double) (qpc1 - hsrQpc0) / (double) hsrQpf;
  if (secs > 0.0 && tsc1 > hsrTsc0)
    hz = (double) (tsc1 - hsrTsc0) / secs;
  cyc = hsrCycTri + hsrCycList + hsrCycOther;
  if (hz > 0.0)
    ms = (double) cyc * 1000.0 / hz;
  exe[0] = '\0';
  if (!atExit && GetModuleFileNameA(NULL, exe, MAX_PATH) > 0) {
    char *s;
    exe[MAX_PATH] = '\0';
    for (s = exe; *s; s++)
      if (*s == '\\' || *s == '/')
        base = s + 1;
  }

  b.p = line;
  b.end = line + sizeof(line) - 3;
  hsrPuts(&b, "{\"glide_hsr\":1");
  hsrKeyU(&b, "level", (ghsr_u64) hsr->level);
  hsrPuts(&b, ",\"exe\":");
  hsrPutStr(&b, base);
  hsrPuts(&b, ",\"end\":");
  hsrPutStr(&b, end);
  hsrKeyU(&b, "width", (ghsr_u64) hsr->scrW);
  hsrKeyU(&b, "height", (ghsr_u64) hsr->scrH);
  hsrKeyU(&b, "bpp", (ghsr_u64) (hsrGC ? hsrGC->grPixelSize * 8 : 0));
  hsrKeyU(&b, "chips", (ghsr_u64) (hsrGC ? hsrGC->sliCount : 0));
  hsrKeyU(&b, "allow_sli", (ghsr_u64) hsrAllowSli);
  hsrKeyU(&b, "min_area", (ghsr_u64) hsr->minArea);
  hsrKeyU(&b, "frames", n->frames);
  hsrKeyF(&b, "secs", secs);
  hsrKeyU(&b, "tri_seen", n->triSeen);
  hsrKeyU(&b, "tri_off", n->triOff);
  hsrKeyU(&b, "tri_backface", n->triBack);
  hsrKeyU(&b, "tri_tested", n->triTested);
  hsrKeyU(&b, "tri_dropped", n->triDropped);
  hsrKeyU(&b, "tri_recorded", n->triRecorded);
  hsrKeyU(&b, "list_seen", n->listSeen);
  hsrKeyU(&b, "list_off", n->listOff);
  hsrKeyU(&b, "list_tested", n->listTested);
  hsrKeyU(&b, "list_dropped", n->listDropped);
  hsrKeyU(&b, "list_tris_dropped", n->listTriDropped);
  hsrKeyU(&b, "list_recorded", n->listRecorded);
  hsrKeyU(&b, "tail_verts", n->tailVerts);
  hsrKeyU(&b, "tiles_recorded", n->tilesRecorded);
  hsrKeyU(&b, "pairs_recorded", n->pairRecorded);
  hsrKeyU(&b, "pair_tiles", n->pairTiles);
  hsrKeyF(&b, "covered_tiles_per_frame",
          n->frames ? (double) n->coveredTileFrames / (double) n->frames : 0.0);
  hsrKeyU(&b, "tiles", (ghsr_u64) (hsr->tilesX * hsr->tilesY));
  hsrKeyU(&b, "reset_clear", n->resets[GHSR_WHY_CLEAR]);
  hsrKeyU(&b, "reset_swap", n->resets[GHSR_WHY_SWAP]);
  hsrKeyU(&b, "reset_state", n->resets[GHSR_WHY_STATE]);
  hsrKeyU(&b, "reset_sig", n->resets[GHSR_WHY_SIG]);
  hsrKeyU(&b, "reset_lfb", n->resets[GHSR_WHY_LFB]);
  hsrKeyU(&b, "reset_other", n->resets[GHSR_WHY_OTHER]);
  hsrKeyU(&b, "cyc_tri", hsrCycTri);
  hsrKeyU(&b, "cyc_list", hsrCycList);
  hsrKeyU(&b, "cyc_other", hsrCycOther);
  hsrKeyF(&b, "tsc_mhz", hz / 1.0e6);
  hsrKeyF(&b, "cpu_ms", ms);
  hsrKeyF(&b, "cpu_us_per_frame", n->frames ? ms * 1000.0 / (double) n->frames : 0.0);
  hsrKeyF(&b, "cpu_pct", secs > 0.0 ? ms / (secs * 10.0) : 0.0);
  hsrPuts(&b, "}");
  b.end += 2;
  hsrPuts(&b, "\r\n");

  if (!hsrWrite || !hsrWrite(hsrFile, line, (DWORD) (b.p - line), &done, NULL) ||
      done != (DWORD) (b.p - line))
    hsrFail("could not write the stats line", GetLastError(), atExit);
  else if (!atExit)
    FlushFileBuffers(hsrFile);
}

static void
hsrSessionEnd(const char *end, int atExit)
{
  if (hsrSessionOpen && hsr) {
    if (hsrStats)
      hsrWriteLine(end, atExit);
    if (hsrFile != INVALID_HANDLE_VALUE && !atExit) {
      CloseHandle(hsrFile);
      hsrFile = INVALID_HANDLE_VALUE;
    }
  }
  hsrSessionOpen = 0;
  hsrGC = NULL;
}

/* grSstWinOpenExt succeeded on gc */
void
_grHsrOpen(GrGC *gc)
{
  if (!_grHsrLevel || !gc)
    return;
  if (hsrSessionOpen)
    hsrSessionEnd("reopen", 0);
  if (gc->windowed)
    return;
  if (!hsr) {
    hsr = (ghsr_t *) malloc(sizeof(*hsr));
    if (!hsr) {
      hsrFail("out of memory - HSR stays OFF", 0, 0);
      _grHsrLevel = 0;
      return;
    }
    ghsr_init(hsr, hsrLevelEnv, hsrMinArea, hsrAllowSli);
  }
  if (!ghsr_screen(hsr, (int) gc->state.screen_width, (int) gc->state.screen_height)) {
    hsrFail("screen larger than the grid - this session is not culled", 0, 0);
    return;
  }
  memset(&hsr->n, 0, sizeof(hsr->n));
  hsrCycTri = hsrCycList = hsrCycOther = 0;
  hsrGC = gc;
  hsrSessionOpen = 1;
  if (hsrStats) {
    hsrApi();
    if (hsrFile == INVALID_HANDLE_VALUE) {
      hsrFile = CreateFileA(hsrPath, FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL,
                            OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
      if (hsrFile == INVALID_HANDLE_VALUE)
        hsrFail("could not open the stats file", GetLastError(), 0);
    }
    hsrQpf = 0;
    if (hsrQpfProc) {
      LARGE_INTEGER f;
      if (hsrQpfProc(&f))
        hsrQpf = (ghsr_u64) f.QuadPart;
    }
    hsrQpc0 = hsrQpcNow();
    hsrTsc0 = hsrTsc();
  }
  if (gc->sliCount > 1 && !hsrAllowSli)
    hsrFail("SLI session - not culled (FX_GLIDE_HSR_SLI=1 allows it)", 0, 0);
  _grHsrValidate(gc);
}

/* grSstWinClose(gc) */
void
_grHsrClose(GrGC *gc, const char *why)
{
  if (hsrSessionOpen && gc == hsrGC)
    hsrSessionEnd(why, 0);
}

/* DLL_PROCESS_DETACH: atExit = the process is exiting (other threads are gone) */
void
_grHsrDetach(FxI32 atExit)
{
  if (hsrSessionOpen)
    hsrSessionEnd("detach", atExit != 0);
}

/* ---- the state ---------------------------------------------------------------- */

/* end of _grValidateState (and of the open): classify what was just sent */
void
_grHsrValidate(GrGC *gc)
{
  ghsr_regs r;
  ghsr_u64 t0 = 0;

  if (!hsr || gc != hsrGC)
    return;
  if (hsrStats)
    t0 = hsrTsc();
  r.fbzMode = gc->state.shadow.fbzMode;
  r.alphaMode = gc->state.shadow.alphaMode;
  r.stencilMode = gc->state.shadow.stencilMode;
  r.chromaRange = gc->state.shadow.chromaRange;
  r.zaColor = gc->state.shadow.zaColor;
  r.renderMode = gc->state.shadow.renderMode;
  r.clipLeftRight = gc->state.shadow.clipLeftRight;
  r.clipBottomTop = gc->state.shadow.clipBottomTop;
  r.auxBufferAddr = gc->state.shadow.auxBufferAddr;
  r.auxBufferStride = gc->state.shadow.auxBufferStride;
  r.zOffset = (int) gc->state.vData.zInfo.offset;
  r.zEnabled = gc->state.vData.zInfo.mode == GR_PARAM_ENABLE;
  r.xyOffset = (int) gc->state.vData.vertexInfo.offset;
  r.pixelSample = gc->grPixelSample;
  r.sliCount = (int) gc->sliCount;
  r.taa = _GlideRoot.environment.taaEnabled != 0;
  r.windowed = gc->windowed != 0;
  r.textureBuffer = gc->textureBuffer.on != 0;
  r.windowCoords = gc->state.grCoordinateSpaceArgs.coordinate_space_mode == GR_WINDOW_COORDS;
  r.auxBuffer = gc->grAuxBuf != 0;
  ghsr_classify(hsr, &r);
  if (hsrStats)
    hsrCycOther += hsrTsc() - t0;
}

/* empty the grid: render/aux/texture buffer changes, state restores,
 * context selects */
void
_grHsrReset(GrGC *gc)
{
  if (hsr && gc == hsrGC)
    ghsr_reset(hsr, GHSR_WHY_OTHER);
}

/* grBufferSwap */
void
_grHsrSwap(GrGC *gc)
{
  if (!hsr || gc != hsrGC)
    return;
  hsr->n.frames++;
  if (hsrStats)
    hsr->n.coveredTileFrames += (ghsr_u64) ghsr_covered(hsr);
  ghsr_reset(hsr, GHSR_WHY_SWAP);
}

/* grEnable / grDisable: GR_AA_MULTI_SAMPLE writes the AA jitter into aaCtrl
 * even with one sample - the sample points move: hands off for this session */
void
_grHsrEnable(GrGC *gc, FxU32 mode)
{
  if (!hsr || gc != hsrGC)
    return;
  if (mode == GR_AA_MULTI_SAMPLE) {
    ghsr_reset(hsr, GHSR_WHY_OTHER);
    hsr->tainted = 1;
    hsr->cull = hsr->record = 0;
  }
}

/* grBufferClear / grBufferClearExt */
void
_grHsrClear(GrGC *gc)
{
  if (hsr && gc == hsrGC)
    ghsr_reset(hsr, GHSR_WHY_CLEAR);
}

/* _grLfbLock / _grLfbUnlock: a write lock empties the grid and stops the
 * culler until its unlock (the application writes the buffers directly) */
void
_grHsrLfb(GrGC *gc, FxI32 type, FxI32 unlock)
{
  if (!hsr || gc != hsrGC)
    return;
  if ((type & ~GR_LFB_NOIDLE) == GR_LFB_READ_ONLY)
    return;
  ghsr_reset(hsr, GHSR_WHY_LFB);
  hsr->lfbLock = unlock ? 0 : 1;
}

/* ---- the draws --------------------------------------------------------------- */

/* the draw-time conditions the class cannot see (they change the chip without
 * a validation): chip write mask, texture chroma key */
static int
hsrRecordOk(GrGC *gc)
{
  int t;

  if (gc->chipmask != SST_CHIP_MASK_ALL_CHIPS)
    return 0;
  for (t = 0; t < GLIDE_NUM_TMU; t++)
    if ((gc->state.shadow.tmuState[t].texchromaRange | gc->state.tmuShadow[t].texchromaRange) &
        SST_ENCHROMAKEY_TMU)
      return 0;
  return 1;
}

static __inline int
hsrLive(GrGC *gc)
{
  return hsr && gc && gc == hsrGC && gc->contextP &&
         !(gc->lostContext && *gc->lostContext) &&
         !_GlideRoot.environment.taaEnabled &&     /* toggled at a swap, no validation */
         gc->state.grCoordinateSpaceArgs.coordinate_space_mode == GR_WINDOW_COORDS;
}

/* grDrawTriangle, before TRISETUP: 1 = hidden, do not set it up */
FxI32
_grHsrDrawTri(GrGC *gc, const void *a, const void *b, const void *c)
{
  FxI32 r;
  ghsr_u64 t0 = 0;

  if (!hsrLive(gc))
    return 0;
  /* the validation TRISETUP would do first, done before the test reads the class */
  GR_FLUSH_STATE();
  if (hsrStats)
    t0 = hsrTsc();
  r = ghsr_tri(hsr, (const float *) a, (const float *) b, (const float *) c,
               (int) gc->state.cull_mode, hsr->record ? hsrRecordOk(gc) : 0);
  if (hsrStats)
    hsrCycTri += hsrTsc() - t0;
  return r;
}

/* _grDrawVertexList, after GR_FLUSH_STATE: 1 = the whole strip/fan was
 * hidden and only its tail went out */
FxI32
_grHsrDrawList(GrGC *gc, FxU32 pktype, FxU32 type, FxI32 mode, FxI32 count, void *pointers)
{
  FxI32 r;
  ghsr_u64 t0 = 0;

  if (hsrTail || !hsrLive(gc))
    return 0;
  if (hsrStats)
    t0 = hsrTsc();
  r = ghsr_list(hsr, (type & kSetupFan) != 0, pktype != SSTCP_PKT3_BDDDDD, (int) count, pointers,
                mode != GR_VTX_PTR, (int) gc->state.vData.vStride, (int) gc->state.cull_mode,
                hsr->record ? hsrRecordOk(gc) : 0);
  if (r) {
    /* leave the setup unit as the whole primitive would have left it */
    const float *v[3];
    int idx[3], i, nt;

    nt = ghsr_tail((type & kSetupFan) != 0, (int) count, idx);
    for (i = 0; i < nt; i++)
      v[i] = ghsr_vtx(pointers, mode != GR_VTX_PTR, (int) gc->state.vData.vStride, idx[i]);
    hsr->n.tailVerts += (ghsr_u64) nt;
    hsrTail = 1;
    (*gc->archDispatchProcs.drawVertexList)(pktype, type, GR_VTX_PTR_ARRAY, nt, (void *) v);
    hsrTail = 0;
  }
  if (hsrStats)
    hsrCycList += hsrTsc() - t0;
  return r;
}
