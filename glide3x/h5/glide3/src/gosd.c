/*
** gosd.c - [retro3dfx OSD] the DLL side of the on-screen statistics overlay.
**
** Clean-room lane (voodoo-cleanroom h5 Glide, fork branch retro3dfx-osd, from
** 104fa84). Every decision is in gosd.h (Win32-free, compiled by retro-agent's
** tests/native/test_h5_glide_osd.c); this file is the glue: the switches, the
** session, the timer and hotkey, the FIFO writes, the log lines.
**
** SWITCHES (read once, by _GlideInitEnvironment, through GETENV = hwcGetenv:
** the process environment, then HKCU and HKLM <glide key> - the store of the
** 3dfx Control Panel's Glide rows):
**   FX_GLIDE_OSD       0/off/absent: OFF. Every hook site is one test of a
**                      global that stays 0: grBufferSwap's _grOsdMode, the C
**                      triangle setup's _grOsdTriCount (GR_OSD_TRI), and the
**                      open/close hooks' _grOsdMode. _grOsdEnv() is the only
**                      call this file ever gets.
**                      fps (1): the frame rate. full (2): frame rate, average
**                      and longest frame time, triangles and texture downloads
**                      (count and KB) per frame, chips/SLI/AA, the mode.
**   FX_GLIDE_OSD_KEY   a virtual-key code (decimal or 0x-hex) that shows and
**                      hides it; polled with GetAsyncKeyState once per swap -
**                      its "pressed since" bit too, so a press and release
**                      between two swaps (UIKEY, a quick tap) toggles it.
**   FX_GLIDE_OSD_POS   tl (default) / tr / bl / br.
**
** WHAT A FRAME COSTS when on (gosd.h's header says why it is not an LFB write):
** one QueryPerformanceCounter read, one GetAsyncKeyState when a key is set,
** and - unless the frame is skipped (hidden, front-buffer, texture-buffer, an
** LFB lock held across the swap, colour writes masked) - 21 to 43 dwords of
** register writes (84-172 bytes of FIFO, gosd_reg_bytes) and one 36-byte
** packet-3 fan per rectangle (the panel plus a few per character: 35 for
** "FPS 147.9", ~310 for the full panel), queued after the game's last draw.
** The text is rebuilt only when the statistics window (500 ms) closes. The
** game's software state (gc->state) is never written; every register the
** overlay sets is put back from Glide's own shadow of it, and only registers
** whose shadow equals the hardware in a non-AA session outside an LFB lock
** are touched. Under anti-aliasing the session is refused.
**
** LOG: the lines are built without the CRT (no printf, no locale), so the
** close line is also safe from DllMain's detach through grGlideShutdown, and
** go to OutputDebugStringA, the opt-in RETRO_GLIDE_MAPLOG file (appended with
** the already-imported CreateFileA; WriteFile comes through GetProcAddress)
** and the FX_GLIDE_TRACE step trace (hwcTrace, as every Glide step). One line
** for the switches at init when any is set, one for the capability table, one
** per session at its open, one with the totals at its close. Nothing here
** imports anything glide3x.dll did not import already.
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
#include "gosd.h"
/* the build's ONE capability table is defined here and nowhere else
 * (gcaps.h): every other reader - minihwc/hwcaaf.c - sees an extern */
#define GCAPS_DEFINE
#include "gcaps.h"

/* gosd.h's copies of the register bits and API values are h3defs.h's / glide.h's */
typedef char gosd_pin_fbz[(GOSD_FBZ_ENRECTCLIP == SST_ENRECTCLIP &&
                           GOSD_FBZ_ENCHROMAKEY == SST_ENCHROMAKEY &&
                           GOSD_FBZ_ENSTIPPLE == SST_ENSTIPPLE &&
                           GOSD_FBZ_WBUFFER == SST_WBUFFER &&
                           GOSD_FBZ_ENDEPTHBUFFER == SST_ENDEPTHBUFFER &&
                           GOSD_FBZ_ZFUNC_SHIFT == SST_ZFUNC_SHIFT &&
                           GOSD_FBZ_ZFUNC == SST_ZFUNC &&
                           GOSD_FBZ_RGBWRMASK == SST_RGBWRMASK &&
                           GOSD_FBZ_ZAWRMASK == SST_ZAWRMASK &&
                           GOSD_FBZ_ENSTIPPLEPATTERN == SST_ENSTIPPLEPATTERN &&
                           GOSD_FBZ_ENALPHAMASK == SST_ENALPHAMASK &&
                           GOSD_FBZ_ENZBIAS == SST_ENZBIAS &&
                           GOSD_FBZ_YORIGIN == SST_YORIGIN &&
                           GOSD_FBZ_ENALPHABUFFER == SST_ENALPHABUFFER &&
                           GOSD_FBZ_ZCMP_ZACOLOR == SST_ZCOMPARE_TO_ZACOLOR &&
                           GOSD_FBZ_DEPTH_FLOAT_SEL == SST_DEPTH_FLOAT_SEL &&
                           GOSD_CMP_ALWAYS == GR_CMP_ALWAYS) ? 1 : -1];
typedef char gosd_pin_fcp[(GOSD_FCP_RGBSELECT_SHIFT == SST_RGBSELECT_SHIFT &&
                           GOSD_FCP_ASELECT_SHIFT == SST_ASELECT_SHIFT &&
                           GOSD_FCP_LOCALSELECT == SST_LOCALSELECT &&
                           GOSD_FCP_LOCALSELECT ==
                             ((FxU32) GR_COMBINE_LOCAL_CONSTANT << SST_LOCALSELECT_SHIFT) &&
                           GOSD_FCP_ALOCAL_C0 == SST_ALOCAL_C0 &&
                           GOSD_FCP_ALOCAL_C0 ==
                             ((FxU32) GR_COMBINE_LOCAL_CONSTANT << SST_ALOCALSELECT_SHIFT) &&
                           GOSD_FCP_CC_ZERO_OTHER == SST_CC_ZERO_OTHER &&
                           GOSD_FCP_CC_ADD_CLOCAL == SST_CC_ADD_CLOCAL &&
                           GOSD_FCP_CCA_ZERO_OTHER == SST_CCA_ZERO_OTHER &&
                           GOSD_FCP_CCA_ADD_ALOCAL == SST_CCA_ADD_ALOCAL &&
                           GOSD_FCP_PARMADJUST == SST_PARMADJUST &&
                           GOSD_FCP_ENTEXTUREMAP == SST_ENTEXTUREMAP &&
                           GOSD_FCP_RGBAZ_CLAMP == SST_RGBAZ_CLAMP &&
                           GOSD_FCP_COLUMN_BAND == (3u << SST_TRIANGLE_ITERATOR_COLUMN_BAND_CONTROL_SHIFT) &&
                           GOSD_OTHER_CONSTANT == GR_COMBINE_OTHER_CONSTANT) ? 1 : -1];
typedef char gosd_pin_other[(GOSD_FOG_ENFOGGING == SST_ENFOGGING &&
                             GOSD_FOG_FOGADD == SST_FOGADD &&
                             GOSD_FOG_FOGMULT == SST_FOGMULT &&
                             GOSD_FOG_ALPHA == SST_FOG_ALPHA &&
                             GOSD_FOG_Z == SST_FOG_Z &&
                             GOSD_FOG_CONSTANT == SST_FOG_CONSTANT &&
                             GOSD_FOG_RGB_BLEND_REVERSE == SST_RGB_BLEND_REVERSE &&
                             GOSD_FOG_RGB_BLEND_SUB == SST_RGB_BLEND_SUB &&
                             GOSD_FOG_A_BLEND_REVERSE == SST_A_BLEND_REVERSE &&
                             GOSD_FOG_A_BLEND_SUB == SST_A_BLEND_SUB &&
                             GOSD_AM_ENALPHABLEND == SST_ENALPHABLEND &&
                             GOSD_AM_RGBSRCFACT_SHIFT == SST_RGBSRCFACT_SHIFT &&
                             GOSD_AM_RGBDSTFACT_SHIFT == SST_RGBDSTFACT_SHIFT &&
                             GOSD_AM_ASRCFACT_SHIFT == SST_ASRCFACT_SHIFT &&
                             GOSD_AM_ADSTFACT_SHIFT == SST_ADSTFACT_SHIFT &&
                             GOSD_BLEND_ZERO == GR_BLEND_ZERO &&
                             GOSD_BLEND_SRC_ALPHA == GR_BLEND_SRC_ALPHA &&
                             GOSD_BLEND_ONE == GR_BLEND_ONE &&
                             GOSD_BLEND_ONE_MINUS_SRC_ALPHA == GR_BLEND_ONE_MINUS_SRC_ALPHA &&
                             GOSD_SM_ENABLE == SST_STENCIL_ENABLE &&
                             GOSD_CM_USE_COMBINE_MODE == SST_CM_USE_COMBINE_MODE &&
                             GOSD_RM_RGB_WMASK == SST_RM_RGB_WMASK &&
                             GOSD_CLIPLEFT_SHIFT == SST_CLIPLEFT_SHIFT &&
                             GOSD_CLIPRIGHT_SHIFT == SST_CLIPRIGHT_SHIFT &&
                             GOSD_CLIPBOTTOM_SHIFT == SST_CLIPBOTTOM_SHIFT &&
                             GOSD_CLIPTOP_SHIFT == SST_CLIPTOP_SHIFT &&
                             GOSD_RECT_BYTES == sizeof(FxU32) + 4 * 2 * sizeof(float)) ? 1 : -1];

/* ---- the hooks' tests (fxglide.h) ---------------------------------------- */
FxU32 _grOsdMode;               /* FX_GLIDE_OSD's mode; 0 = off */
FxU32 _grOsdTriCount;           /* a full-mode session is live: GR_OSD_TRI counts */

/* ---- the switches, as read ----------------------------------------------- */
#define OSD_RAW 32
static struct {
  int      mode, modeKnown, keyKnown, pos, posKnown;
  unsigned key;
  char     modeRaw[OSD_RAW], keyRaw[OSD_RAW], posRaw[OSD_RAW]; /* "" = absent */
  int      modeSet, keySet, posSet;
  char     logPath[MAX_PATH + 1];   /* RETRO_GLIDE_MAPLOG, read once at init */
  int      capsLogged;
} osdEnv;

/* ---- the session ----------------------------------------------------------- */
static struct {
  GrGC          *gc;            /* the live session's GC; NULL = none */
  int            visible, keyDown;
  gosd_stats_t   st;
  gosd_view_t    view;
  gosd_layout_t  lay;
  int            nrects;        /* the panel at [0] and the text */
  gosd_u32       swaps, drawn, why[GOSD_FRAME_NREASONS], toggles, rebuilds;
  gosd_u64       rectsQueued, regBytesQueued;
} osd;
static gosd_rect_t osdRects[GOSD_MAXRECTS];

/* ---- timer: QueryPerformanceCounter through GetProcAddress ---------------- */
typedef BOOL (WINAPI *osdQpcProc)(LARGE_INTEGER *);
typedef BOOL (WINAPI *osdWriteProc)(HANDLE, LPCVOID, DWORD, LPDWORD, LPOVERLAPPED);
static osdQpcProc   osdQpc;
static osdWriteProc osdWrite;
static gosd_u64     osdFreq;
static int          osdApiDone;

static void
osdApi(void)
{
  HMODULE k32;
  osdQpcProc qpf;
  LARGE_INTEGER f;

  if (osdApiDone)
    return;
  osdApiDone = 1;
  osdFreq = 1000;               /* GetTickCount, unless the counter answers */
  k32 = GetModuleHandleA("kernel32.dll");
  if (!k32)
    return;
  osdWrite = (osdWriteProc) GetProcAddress(k32, "WriteFile");
  osdQpc = (osdQpcProc) GetProcAddress(k32, "QueryPerformanceCounter");
  qpf = (osdQpcProc) GetProcAddress(k32, "QueryPerformanceFrequency");
  if (osdQpc && qpf && qpf(&f) && f.QuadPart > 0)
    osdFreq = (gosd_u64) f.QuadPart;
  else
    osdQpc = NULL;
}

static gosd_u64
osdNow(void)
{
  LARGE_INTEGER v;
  if (osdQpc)
    return osdQpc(&v) ? (gosd_u64) v.QuadPart : 0;
  return (gosd_u64) GetTickCount();
}

/* ---- log lines, without the CRT -------------------------------------------- */
typedef struct {
  char b[1024];
  int  n;
} osdStr;

static void
osdS(osdStr *s, const char *t)
{
  while (t && *t && s->n < (int) sizeof(s->b) - 3)
    s->b[s->n++] = *t++;
  s->b[s->n] = 0;
}

static void
osdU(osdStr *s, unsigned long v)
{
  char d[12];
  int i = 0;
  do {
    d[i++] = (char) ('0' + v % 10);
    v /= 10;
  } while (v && i < 11);
  while (i > 0 && s->n < (int) sizeof(s->b) - 3)
    s->b[s->n++] = d[--i];
  s->b[s->n] = 0;
}

/* a raw switch value as given: "absent", or quoted */
static void
osdRaw(osdStr *s, int set, const char *raw)
{
  if (!set) {
    osdS(s, "(absent)");
    return;
  }
  osdS(s, "\"");
  osdS(s, raw);
  osdS(s, "\"");
}

static void
osdLog(osdStr *s)
{
  HANDLE h;

  hwcTrace(s->b, 0, 0);
  s->b[s->n++] = '\r';          /* osdS/osdU keep three bytes free; CRLF as */
  s->b[s->n++] = '\n';          /* minihwc's text-mode lines in the same file */
  s->b[s->n] = 0;
  OutputDebugStringA(s->b);
  if (!osdEnv.logPath[0])
    return;
  osdApi();
  if (!osdWrite)
    return;
  h = CreateFileA(osdEnv.logPath, FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE,
                  NULL, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
  if (h != INVALID_HANDLE_VALUE) {
    DWORD done = 0;
    osdWrite(h, s->b, (DWORD) s->n, &done, NULL);
    CloseHandle(h);
  }
}

static const char *
osdModeName(int mode)
{
  return mode == GOSD_FULL ? "full" : mode == GOSD_FPS ? "fps" : "0";
}

static const char *
osdPosName(int pos)
{
  return pos == GOSD_POS_TR ? "tr" : pos == GOSD_POS_BL ? "bl" : pos == GOSD_POS_BR ? "br" : "tl";
}

/* the switches as read and what each became */
static void
osdLogSwitches(const char *when)
{
  osdStr s;
  s.n = 0;
  osdS(&s, "glide3x h5 OSD (");
  osdS(&s, when);
  osdS(&s, "): FX_GLIDE_OSD=");
  osdRaw(&s, osdEnv.modeSet, osdEnv.modeRaw);
  osdS(&s, " -> ");
  osdS(&s, osdModeName(osdEnv.mode));
  if (!osdEnv.modeKnown)
    osdS(&s, " [not 0/off/fps/1/full/2: the overlay is OFF]");
  osdS(&s, ", FX_GLIDE_OSD_KEY=");
  osdRaw(&s, osdEnv.keySet, osdEnv.keyRaw);
  osdS(&s, " -> ");
  if (osdEnv.key)
    osdU(&s, osdEnv.key);
  else
    osdS(&s, "no key");
  if (!osdEnv.keyKnown)
    osdS(&s, " [not a virtual-key code 1..254, decimal or 0x hex]");
  osdS(&s, ", FX_GLIDE_OSD_POS=");
  osdRaw(&s, osdEnv.posSet, osdEnv.posRaw);
  osdS(&s, " -> ");
  osdS(&s, osdPosName(osdEnv.pos));
  if (!osdEnv.posKnown)
    osdS(&s, " [not tl/tr/bl/br: top left]");
  osdLog(&s);
}

/* the capability table (gcaps.h): referenced here, so it stays in the image.
 * One NUL-led blob; its markers run from r3dfx_caps_blob + 1 to an empty one.
 * A marker that would not fit the line starts a new one: none is ever cut. */
static void
osdLogCaps(void)
{
  osdStr s;
  const char *m;
  s.n = 0;
  osdS(&s, "glide3x h5 caps:");
  for (m = r3dfx_caps_blob + 1; *m; ) {
    int len = 0;
    while (m[len])
      len++;
    if (s.n + 1 + len > (int) sizeof(s.b) - 3) {
      osdLog(&s);
      s.n = 0;
      osdS(&s, "glide3x h5 caps (more):");
    }
    osdS(&s, " ");
    osdS(&s, m);
    m += len + 1;               /* past this marker's NUL */
  }
  osdLog(&s);
}

static void
osdCopy(char *dst, int *set, const char *src)
{
  int i = 0;
  *set = (src != NULL);
  if (src)
    for (; src[i] && i < OSD_RAW - 1; i++)
      dst[i] = src[i];
  dst[i] = 0;
}

/* ---- _GlideInitEnvironment: the one call made when the overlay is off ------ */
void
_grOsdEnv(void)
{
  const char *e;

  /* GETENV may hand back one static buffer (a registry value): copy each value
   * before the next read */
  osdCopy(osdEnv.modeRaw, &osdEnv.modeSet, GETENV("FX_GLIDE_OSD"));
  osdCopy(osdEnv.keyRaw, &osdEnv.keySet, GETENV("FX_GLIDE_OSD_KEY"));
  osdCopy(osdEnv.posRaw, &osdEnv.posSet, GETENV("FX_GLIDE_OSD_POS"));
  osdEnv.mode = gosd_parse_mode(osdEnv.modeSet ? osdEnv.modeRaw : NULL, &osdEnv.modeKnown);
  osdEnv.key = gosd_parse_key(osdEnv.keySet ? osdEnv.keyRaw : NULL, &osdEnv.keyKnown);
  osdEnv.pos = gosd_parse_pos(osdEnv.posSet ? osdEnv.posRaw : NULL, &osdEnv.posKnown);
  e = getenv("RETRO_GLIDE_MAPLOG");     /* the process environment, as minihwc reads it */
  osdEnv.logPath[0] = 0;
  if (e && *e && strlen(e) <= MAX_PATH)
    strcpy(osdEnv.logPath, e);
  _grOsdMode = (FxU32) osdEnv.mode;
  GDBG_INFO(80, "               osd: %s (FX_GLIDE_OSD), key %u, pos %s\n",
            osdModeName(osdEnv.mode), osdEnv.key, osdPosName(osdEnv.pos));
  if (osdEnv.modeSet || osdEnv.keySet || osdEnv.posSet)
    osdLogSwitches("init");
}

/* ---- the text -------------------------------------------------------------- */
static void
osdRebuild(void)
{
  char lines[GOSD_MAXLINES][GOSD_MAXCOLS + 1];
  int n;

  osd.view.valid = osd.st.valid;
  osd.view.fps10 = osd.st.fps10;
  osd.view.ms10 = osd.st.ms10;
  osd.view.max10 = osd.st.max10;
  osd.view.tris = osd.st.tris;
  osd.view.texdl = osd.st.texdl;
  osd.view.texkb = osd.st.texkb;
  n = gosd_format(osdEnv.mode, &osd.view, lines);
  osd.nrects = gosd_build(lines, n, osd.view.width, osd.view.height, osdEnv.pos,
                          osdRects, GOSD_MAXRECTS, &osd.lay);
  osd.rebuilds++;
}

/* ---- open / close ------------------------------------------------------------ */
static void
osdTotals(const char *why)
{
  osdStr s;
  int i;

  s.n = 0;
  osdS(&s, "glide3x h5 OSD totals (");
  osdS(&s, why);
  osdS(&s, "): ");
  osdU(&s, osd.swaps);
  osdS(&s, " swaps, ");
  osdU(&s, osd.drawn);
  osdS(&s, " drawn");
  for (i = 1; i < GOSD_FRAME_NREASONS; i++) {
    osdS(&s, ", ");
    osdS(&s, gosd_frame_name(i));
    osdS(&s, " ");
    osdU(&s, osd.why[i]);
  }
  osdS(&s, "; ");
  osdU(&s, osd.toggles);
  osdS(&s, " key toggles, ");
  osdU(&s, osd.rebuilds);
  osdS(&s, " text rebuilds, ");
  osdU(&s, osd.st.windows);
  osdS(&s, " windows");
  if (osd.drawn) {
    const gosd_u64 perFrame = osd.rectsQueued / osd.drawn;
    osdS(&s, ", ");
    osdU(&s, (unsigned long) perFrame);
    osdS(&s, " rectangles a drawn frame (");
    osdU(&s, (unsigned long) (perFrame * GOSD_RECT_BYTES));
    osdS(&s, " FIFO bytes + ");
    osdU(&s, (unsigned long) (osd.regBytesQueued / osd.drawn));
    osdS(&s, " of register writes)");
  }
  osdLog(&s);
}

void
_grOsdOpen(GrGC *gc)
{
  osdStr s;
  int why;

  if (osd.gc)                   /* a second open without a close */
    osdTotals("superseded by a new open");
  memset(&osd, 0, sizeof(osd));
  _grOsdTriCount = 0;
  if (!osdEnv.capsLogged) {
    osdEnv.capsLogged = 1;
    osdLogCaps();
  }
  why = gosd_session(gc->grPixelSample, gc->windowed);

  osd.view.chips = gc->chipCount;
  osd.view.sli = gc->sliCount;
  osd.view.samples = gc->grPixelSample;
  osd.view.width = gc->state.screen_width;
  osd.view.height = gc->state.screen_height;
  osd.view.bpp = gc->grPixelSize * 8;

  s.n = 0;
  osdS(&s, "glide3x h5 OSD session: FX_GLIDE_OSD=");
  osdS(&s, osdModeName(osdEnv.mode));
  osdS(&s, " key ");
  osdU(&s, osdEnv.key);
  osdS(&s, " pos ");
  osdS(&s, osdPosName(osdEnv.pos));
  osdS(&s, " - ");
  osdU(&s, osd.view.width);
  osdS(&s, "x");
  osdU(&s, osd.view.height);
  osdS(&s, "x");
  osdU(&s, osd.view.bpp);
  osdS(&s, ", ");
  osdU(&s, osd.view.chips);
  osdS(&s, " chip(s), SLI ");
  osdU(&s, osd.view.sli);
  osdS(&s, ", ");
  osdU(&s, osd.view.samples);
  osdS(&s, " sample(s): ");
  osdS(&s, gosd_session_name(why));
  if (why == GOSD_SESSION_DRAW) {
    osdApi();
    gosd_stats_init(&osd.st, osdFreq);
    osd.gc = gc;
    osd.visible = 1;
    if (osdEnv.key)             /* a press from before the session is not one in it */
      gosd_key_prime(&osd.keyDown, (unsigned short) GetAsyncKeyState((int) osdEnv.key));
    osdRebuild();
    _grOsdTriCount = (osdEnv.mode == GOSD_FULL);
    osdS(&s, " (timer ");
    osdS(&s, osdQpc ? "QueryPerformanceCounter" : "GetTickCount");
    osdS(&s, ", scale ");
    osdU(&s, osd.lay.scale);
    osdS(&s, ", panel ");
    osdU(&s, osd.lay.px1 - osd.lay.px0);
    osdS(&s, "x");
    osdU(&s, osd.lay.py1 - osd.lay.py0);
    osdS(&s, " at ");
    osdU(&s, osd.lay.px0);
    osdS(&s, ",");
    osdU(&s, osd.lay.py0);
    osdS(&s, ", ");
    osdU(&s, osd.nrects);
    osdS(&s, " rectangles in the first text)");
  }
  osdLog(&s);
}

void
_grOsdClose(GrGC *gc)
{
  if (!osd.gc || gc != osd.gc)
    return;
  osdTotals("close");
  osd.gc = NULL;
  _grOsdTriCount = 0;
}

/* ---- the FIFO writes ------------------------------------------------------------ */
static void
osdNop(GrGC *gc, SstRegs *hw)
{
#define FN_NAME "_grOsdNop"
  GR_SET_EXPECTED_SIZE(sizeof(FxU32), 1);
  GR_SET(BROADCAST_ID, hw, nopCMD, 0);
  GR_CHECK_SIZE();
#undef FN_NAME
}

static void
osdColor(GrGC *gc, SstRegs *hw, FxU32 argb0, FxU32 argb1)
{
#define FN_NAME "_grOsdColor"
  REG_GROUP_BEGIN(BROADCAST_ID, c0, 2, 0x03);
  {
    REG_GROUP_SET(hw, c0, argb0);
    REG_GROUP_SET(hw, c1, argb1);
  }
  REG_GROUP_END();
#undef FN_NAME
}

/* fbzColorPath, alphaMode, fbzMode, clipLeftRight, clipBottomTop: one packet */
static void
osdMain(GrGC *gc, SstRegs *hw, FxU32 fcp, FxU32 am, FxU32 fbz, FxU32 clr, FxU32 cbt)
{
#define FN_NAME "_grOsdMain"
  REG_GROUP_BEGIN(BROADCAST_ID, fbzColorPath, 5, 0x6D);
  {
    REG_GROUP_SET(hw, fbzColorPath, fcp);
    REG_GROUP_SET(hw, alphaMode, am);
    REG_GROUP_SET(hw, fbzMode, fbz);
    REG_GROUP_SET(hw, clipLeftRight, clr);
    REG_GROUP_SET(hw, clipBottomTop, cbt);
  }
  REG_GROUP_END();
#undef FN_NAME
}

/* the guard-band clip pair, as _grValidateState writes it with FX_GLIDE_GBC */
static void
osdClip1(GrGC *gc, SstRegs *hw, FxU32 clr1, FxU32 cbt1)
{
#define FN_NAME "_grOsdClip1"
  REG_GROUP_BEGIN(BROADCAST_ID, clipLeftRight1, 2, 0x03);
  {
    REG_GROUP_SET(hw, clipLeftRight1, clr1);
    REG_GROUP_SET(hw, clipBottomTop1, cbt1);
  }
  REG_GROUP_END();
#undef FN_NAME
}

/* the Napalm registers the overlay may change, written only when it does */
static void
osdExtra(GrGC *gc, SstRegs *hw, int doFog, FxU32 fog, int doStencil, FxU32 stencil,
         int doCombine, FxU32 combine)
{
#define FN_NAME "_grOsdExtra"
  if (doFog) {
    REG_GROUP_BEGIN(eChipFBI, fogMode, 1, 0x01);
    REG_GROUP_SET(hw, fogMode, fog);
    REG_GROUP_END();
  }
  if (doStencil) {
    REG_GROUP_BEGIN(BROADCAST_ID, stencilMode, 1, 0x01);
    REG_GROUP_SET(hw, stencilMode, stencil);
    REG_GROUP_END();
  }
  if (doCombine) {
    REG_GROUP_BEGIN(eChipFBI, combineMode, 1, 0x01);
    REG_GROUP_SET(hw, combineMode, combine);
    REG_GROUP_END();
  }
#undef FN_NAME
}

/* n rectangles, each a 4-vertex fan of x,y (no other parameter), as
 * _grTriFill's two-triangle variant sends it; room is reserved per batch */
#define OSD_BATCH 64
static void
osdFans(GrGC *gc, const gosd_rect_t *r, int n, unsigned h, int lowerLeft)
{
#define FN_NAME "_grOsdFans"
  while (n > 0) {
    const int k = n > OSD_BATCH ? OSD_BATCH : n;
    int i;

    GR_SET_EXPECTED_SIZE(k * 4 * 2 * sizeof(float), k);
    for (i = 0; i < k; i++, r++) {
      const float x0 = (float) r->x0, x1 = (float) r->x1;
      const float y0 = (float) gosd_hw_y(r->y0, h, lowerLeft);
      const float y1 = (float) gosd_hw_y(r->y1, h, lowerLeft);

      TRI_PACKET_BEGIN(kSetupFan, 0x00UL, 4, 2 * sizeof(float), SSTCP_PKT3_BDDDDD);
      {
        TRI_SETF(x0);
        TRI_SETF(y0);
        TRI_SETF(x1);
        TRI_SETF(y0);
        TRI_SETF(x1);
        TRI_SETF(y1);
        TRI_SETF(x0);
        TRI_SETF(y1);
      }
      TRI_END;
    }
    GR_CHECK_SIZE();
    n -= k;
  }
#undef FN_NAME
}

/* One frame's overlay. Everything it sets is put back from Glide's shadows,
 * which equal the hardware in a non-AA session; gc->state is not written. */
static void
osdDraw(GrGC *gc, SstRegs *hw)
{
  const FxU32 fcp0 = gc->state.shadow.fbzColorPath;
  const FxU32 am0 = gc->state.shadow.alphaMode;
  const FxU32 fbz0 = gc->state.shadow.fbzMode;
  const FxU32 clr0 = gc->state.shadow.clipLeftRight;
  const FxU32 cbt0 = gc->state.shadow.clipBottomTop;
  const FxU32 col0 = gc->state.shadow.color0;
  const FxU32 col1 = gc->state.shadow.color1;
  const FxU32 fog0 = gc->state.shadow.fogMode;
  const FxU32 clr1_0 = gc->state.shadow.clipLeftRight1;
  const FxU32 cbt1_0 = gc->state.shadow.clipBottomTop1;
  const int gbc = _GlideRoot.environment.guardbandclipping ? 1 : 0;
  const int napalm = IS_NAPALM(gc->bInfo->pciInfo.deviceID) ? 1 : 0;
  const FxU32 stencil0 = napalm ? gc->state.shadow.stencilMode : 0;
  const FxU32 combine0 = napalm ? gc->state.shadow.combineMode : 0;
  const unsigned h = gc->state.screen_height;
  const int lowerLeft = (fbz0 & SST_YORIGIN) != 0;
  gosd_u32 fog = 0, stencil = 0, combine = 0, clr, cbt, clr1, cbt1;
  int doFog, doStencil, doCombine;

  doFog = gosd_fogmode(fog0, &fog);
  doStencil = napalm && gosd_stencilmode(stencil0, &stencil);
  doCombine = napalm && gosd_combinemode(combine0, &combine);
  osd.regBytesQueued += gosd_reg_bytes(gosd_tex_on(fcp0), gbc, doFog, doStencil, doCombine);
  gosd_clip(gc->state.screen_width, h, &clr, &cbt);
  gosd_clip1(gc->state.screen_width, h, &clr1, &cbt1);

  /* set: out of texturing takes a nopCMD first (distate.c's rule) */
  if (gosd_tex_on(fcp0))
    osdNop(gc, hw);
  osdMain(gc, hw, gosd_fbzcolorpath(fcp0), gosd_alphamode(), gosd_fbzmode(fbz0), clr, cbt);
  if (gbc)
    osdClip1(gc, hw, clr1, cbt1);
  osdExtra(gc, hw, doFog, fog, doStencil, stencil, doCombine, combine);

  /* draw: the panel, then the text */
  osdColor(gc, hw, GOSD_PANEL_ARGB, GOSD_PANEL_ARGB);
  osdFans(gc, osdRects, 1, h, lowerLeft);
  osdColor(gc, hw, GOSD_TEXT_ARGB, GOSD_TEXT_ARGB);
  osdFans(gc, osdRects + 1, osd.nrects - 1, h, lowerLeft);
  /* Glide's own triangles stay out of grGet(GR_STATS_TRIANGLES_OUT), which is
   * fbiTrianglesOut - othertrisDrawn: two per rectangle, as gaa.c and gdraw.c
   * book theirs (Glide bookkeeping, not the game's state) */
  gc->stats.othertrisDrawn += 2 * (FxU32) osd.nrects;

  /* restore, from the shadows */
  osdColor(gc, hw, col0, col1);
  osdExtra(gc, hw, doFog, fog0, doStencil, stencil0, doCombine, combine0);
  if (gbc)
    osdClip1(gc, hw, clr1_0, cbt1_0);
  if (gosd_tex_on(fcp0))
    osdNop(gc, hw);
  osdMain(gc, hw, fcp0, am0, fbz0, clr0, cbt0);
}

/* ---- grBufferSwap, after the game's last draw, before the swap command ------- */
void
_grOsdSwap(void)
{
#define FN_NAME "_grOsdSwap"
  int why;

  GR_BEGIN_NOFIFOCHECK(FN_NAME, 86);
  if (osd.gc == NULL || gc != osd.gc) {
    GR_END();
    return;
  }
  osd.swaps++;
  if (osdEnv.key) {
    /* both bits: a press and release between two swaps (UIKEY) sets only the low one */
    const unsigned ks = (unsigned short) GetAsyncKeyState((int) osdEnv.key);
    if (gosd_key_poll(&osd.keyDown, ks)) {
      osd.visible = !osd.visible;
      osd.toggles++;
    }
  }
  if (gosd_stats_frame(&osd.st, osdNow(), gc->stats.trisProcessed,
                       gc->stats.texDownloads, gc->stats.texBytes))
    osdRebuild();
  /* the back buffer only: a single-buffered session has front = back = cur = 0
   * (gsst.c), so `num_buffers < 2` decided nothing but the tbext states - and a
   * swap right after leaving tbext with no draw since (curBuffer 0xffffffff,
   * colBufferAddr still the texture's) was drawn: the panel into texture memory */
  why = gosd_frame(osd.visible,
                   gc->curBuffer == gc->backBuffer,
                   gc->textureBuffer.on ? 1 : 0,
                   gc->cmdTransportInfo.lfbLockCount,
                   IS_NAPALM(gc->bInfo->pciInfo.deviceID) ? 1 : 0,
                   gc->state.shadow.renderMode);
  osd.why[why]++;
  if (why == GOSD_FRAME_DRAW && osd.nrects > 1) {
    osdDraw(gc, hw);
    osd.drawn++;
    osd.rectsQueued += (gosd_u64) osd.nrects;
  }
  GR_END();
#undef FN_NAME
}
