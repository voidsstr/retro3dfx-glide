/*
** gstats.c - [retro3dfx STATS] FX_GLIDE_STATS=<file>: one line of JSON per
** fullscreen session, appended to <file>.
**
** Clean-room lane (voodoo-cleanroom h5 Glide). The counters, the FIFO byte
** accounting and the line itself are in gstats.h (Win32-free, compiled by
** retro-agent's tests/native/test_glide_stats.c). This file is the glue:
** the environment, the session's begin and end, the clock, the file.
**
** FX_GLIDE_STATS is read with plain getenv - the process environment only,
** never hwcGetenv's registry fallback (a value left under the glide key would
** make every Glide app on the box write the file) - once, at the process's
** first grSstWinOpen. Absent or empty: off for the life of the process, and
** _grStatsOn, the word every hook site tests, is never set. Set: each
** successful fullscreen grSstWinOpen starts a session, its grSstWinClose
** writes the line ("end":"close"); a session still open at
** DLL_PROCESS_DETACH is written there ("end":"detach"); a GC re-opened without
** a close writes the old one first ("end":"reopen"). One session at a time: a
** second board opened while one is counted is not counted.
**
** Nothing here imports anything Glide did not already import: QueryPerformance*
** are resolved through GetProcAddress, the file goes through msvcrt's
** fopen/fwrite/fclose, and the line is formatted without printf.
*/
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <3dfx.h>
#include <glidesys.h>

#define FX_DLL_DEFINITION
#include <fxdll.h>
#include <glide.h>

/* the formatter is compiled here and nowhere else in the DLL */
#define GRST_IMPLEMENTATION
#include "fxglide.h"

#if GLIDE_STATS

/* the mode mirror in gstats.h, pinned to glide.h */
typedef char grst_mode_pin[(GRST_MODE_POINTS == GR_POINTS &&
                            GRST_MODE_LINE_STRIP == GR_LINE_STRIP &&
                            GRST_MODE_LINES == GR_LINES &&
                            GRST_MODE_POLYGON == GR_POLYGON &&
                            GRST_MODE_TRIANGLE_STRIP == GR_TRIANGLE_STRIP &&
                            GRST_MODE_TRIANGLE_FAN == GR_TRIANGLE_FAN &&
                            GRST_MODE_TRIANGLES == GR_TRIANGLES &&
                            GRST_MODE_TRIANGLE_STRIP_CONTINUE == GR_TRIANGLE_STRIP_CONTINUE &&
                            GRST_MODE_TRIANGLE_FAN_CONTINUE == GR_TRIANGLE_FAN_CONTINUE)
                           ? 1 : -1];

/* how long the open-time rdtsc calibration sleeps */
#define GRST_CALIBRATE_MS 50

FxU32        _grStatsOn;        /* the hook sites' test: a session is being counted */
GrStatsState _grStats;          /* its counters */

static int          grstEnv = -1;            /* -1 not read yet, 0 off, 1 on */
static char         grstPath[MAX_PATH + 1];
static GrGC        *grstGC;                  /* the GC being counted */
static grst_report  grstRep;
static char         grstExe[MAX_PATH + 1];
static grst_u64     grstQpf;                 /* QPC ticks per second, 0 = no QPC */
static grst_u64     grstQ0, grstT0;          /* QPC and rdtsc at the session's start */
static DWORD        grstTick0;
static char         grstLine[GRST_LINE_MAX];

typedef BOOL (WINAPI *grstQpcProc)(LARGE_INTEGER *);
static grstQpcProc  grstQpc, grstQpfProc;

/* A failure must be seen: debugger output and GDBG (the line is lost, the
 * app is not). */
static void
grstSay(const char *msg)
{
  OutputDebugStringA(msg);
  GDBG_INFO(0, "%s", msg);
}

static int
grstEnabled(void)
{
  if (grstEnv < 0) {
    const char *e = getenv("FX_GLIDE_STATS");

    grstEnv = 0;
    if (e && *e) {
      if (strlen(e) < sizeof(grstPath)) {
        strcpy(grstPath, e);
        grstEnv = 1;
      } else {
        grstSay("glide3x h5: FX_GLIDE_STATS is longer than MAX_PATH - STATS OFF\n");
      }
    }
  }
  return grstEnv;
}

static grst_u64
grstQpcNow(void)
{
  LARGE_INTEGER v;

  if (grstQpc && grstQpc(&v) && v.QuadPart > 0)
    return (grst_u64) v.QuadPart;
  return 0;
}

/* CPUID leaf 1's TSC bit, CPUID itself probed first by toggling EFLAGS.ID
 * (what GCC's <cpuid.h> does on i386 - Glide's own incsrc/cpuid.h shadows
 * that header here). Every host a Napalm board fits has a TSC, but an rdtsc
 * on a CPU without one is #UD, not a wrong number. */
static int
grstHaveTsc(void)
{
  unsigned int f0, f1, a, b, c, d;

  __asm__ __volatile__("pushfl\n\t"
                       "pushfl\n\t"
                       "popl %0\n\t"
                       "movl %0, %1\n\t"
                       "xorl $0x200000, %0\n\t"
                       "pushl %0\n\t"
                       "popfl\n\t"
                       "pushfl\n\t"
                       "popl %0\n\t"
                       "popfl\n\t"
                       : "=&r"(f0), "=&r"(f1) : : "cc");
  if (!((f0 ^ f1) & 0x200000))
    return 0;                           /* no CPUID */
  __asm__ __volatile__("cpuid" : "=a"(a), "=b"(b), "=c"(c), "=d"(d) : "a"(0));
  if (a < 1)
    return 0;
  __asm__ __volatile__("cpuid" : "=a"(a), "=b"(b), "=c"(c), "=d"(d) : "a"(1));
  return (d >> 4) & 1;
}

/* QueryPerformance* through GetProcAddress (kernel32 has them on every
 * Windows Glide runs on, but a static import would still be a new one), and
 * whether rdtsc may be executed - without a TSC the times are 0. */
static void
grstClockInit(void)
{
  HMODULE k32 = GetModuleHandleA("kernel32.dll");

  if (k32 && !grstQpc) {
    grstQpc = (grstQpcProc) GetProcAddress(k32, "QueryPerformanceCounter");
    grstQpfProc = (grstQpcProc) GetProcAddress(k32, "QueryPerformanceFrequency");
  }
  grstQpf = 0;
  if (grstQpc && grstQpfProc) {
    LARGE_INTEGER f;
    if (grstQpfProc(&f) && f.QuadPart > 0)
      grstQpf = (grst_u64) f.QuadPart;
  }
  _grStats.tscOk = grstHaveTsc();
}

/* rdtsc ticks per second, measured against QPC across a short sleep. */
static grst_u64
grstCalibrate(void)
{
  grst_u64 q0, q1, t0, t1;

  if (!_grStats.tscOk || !grstQpf)
    return 0;
  q0 = grstQpcNow();
  t0 = grst_rdtsc();
  Sleep(GRST_CALIBRATE_MS);
  q1 = grstQpcNow();
  t1 = grst_rdtsc();
  if (!q0 || q1 <= q0 || t1 <= t0)
    return 0;
  return grst_muldiv(t1 - t0, grstQpf, q1 - q0);
}

static unsigned long
grstRefreshHz(int refresh)
{
  switch (refresh) {
  case GR_REFRESH_60Hz:  return 60;
  case GR_REFRESH_70Hz:  return 70;
  case GR_REFRESH_72Hz:  return 72;
  case GR_REFRESH_75Hz:  return 75;
  case GR_REFRESH_80Hz:  return 80;
  case GR_REFRESH_85Hz:  return 85;
  case GR_REFRESH_90Hz:  return 90;
  case GR_REFRESH_100Hz: return 100;
  case GR_REFRESH_120Hz: return 120;
  default:               return 0;
  }
}

/* Writes the session's line and ends it. */
static void
grstFinish(const char *end)
{
  GrGC    *gc = grstGC;
  grst_u64 q1, t1;
  DWORD    tick1;
  int      n;
  FILE    *f;

  /* nothing below is counted, whatever it calls */
  _grStatsOn = 0;
  grstGC = NULL;
  if (!gc)
    return;

  t1 = _grStats.tscOk ? grst_rdtsc() : 0;
  q1 = grstQpcNow();
  tick1 = GetTickCount();

  grstRep.end = end;
  grstRep.fifoBytes = grst_fifo_total(&_grStats, (grst_uptr) gc->cmdTransportInfo.fifoPtr);
  grst_session_end(&_grStats);

  if (grstQpf && grstQ0 && q1 > grstQ0) {
    grstRep.wallUs = grst_muldiv(q1 - grstQ0, 1000000, grstQpf);
    if (_grStats.tscOk && t1 > grstT0)
      grstRep.tscHzSession = grst_muldiv(t1 - grstT0, grstQpf, q1 - grstQ0);
  } else {
    grstRep.wallUs = (grst_u64) (DWORD) (tick1 - grstTick0) * 1000;
  }

  n = grst_format_line(grstLine, sizeof(grstLine), &grstRep, &_grStats);
  if (n < 0) {
    strcpy(grstLine, "{\"glide_stats\":1,\"error\":\"line too long\"}\n");
    n = (int) strlen(grstLine);
  }

  f = fopen(grstPath, "ab");
  if (!f) {
    char     msg[MAX_PATH + 96];
    grst_buf b;

    b.p = msg;
    b.left = sizeof(msg);
    b.overflow = 0;
    msg[0] = '\0';
    grst_puts(&b, "glide3x h5: FX_GLIDE_STATS file \"");
    grst_puts(&b, grstPath);
    grst_puts(&b, "\" cannot be opened - STATS LOST\n");
    grstSay(msg);
    return;
  }
  if (fwrite(grstLine, 1, (size_t) n, f) != (size_t) n)
    grstSay("glide3x h5: FX_GLIDE_STATS short write - the line is incomplete\n");
  fclose(f);
}

/* grSstWinOpenExt, after a successful fullscreen open. */
void
_grStatsOpen(GrGC *gc)
{
  SYSTEMTIME st;
  const char *exe, *p;
  DWORD n;

  if (!gc || !grstEnabled())
    return;
  if (_grStatsOn) {
    if (gc != grstGC)
      return;                   /* another board's session is being counted */
    grstFinish("reopen");       /* normally ended at the open's start already */
  }

  memset(&_grStats, 0, sizeof(_grStats));
  memset(&grstRep, 0, sizeof(grstRep));

  grstClockInit();
  grstRep.tscHz = grstCalibrate();

  grstRep.pid = (unsigned long) GetCurrentProcessId();
  n = GetModuleFileNameA(NULL, grstExe, sizeof(grstExe) - 1);
  grstExe[(n < sizeof(grstExe)) ? n : sizeof(grstExe) - 1] = '\0';
  /* the file name after the last separator (no strrchr: not imported) */
  for (exe = p = grstExe; *p; p++)
    if (*p == '\\' || *p == '/' || *p == ':')
      exe = p + 1;
  grstRep.exe = (n > 0) ? exe : NULL;
  GetLocalTime(&st);
  grstRep.year = st.wYear;
  grstRep.month = st.wMonth;
  grstRep.day = st.wDay;
  grstRep.hour = st.wHour;
  grstRep.minute = st.wMinute;
  grstRep.second = st.wSecond;
#if GLIDE_USE_C_TRISETUP
  grstRep.trisetup = "c";
#else
  grstRep.trisetup = "asm";     /* grDrawTriangle is xdrawtri.asm: not counted */
#endif

  grstRep.width = gc->state.screen_width;
  grstRep.height = gc->state.screen_height;
  grstRep.bpp = (unsigned long) gc->grPixelSize * 8;
  grstRep.aaSamples = (unsigned long) gc->grPixelSample;
  grstRep.chips = gc->chipCount;
  grstRep.sli = gc->sliCount;
  grstRep.buffers = gc->state.num_buffers;
  grstRep.refreshHz = grstRefreshHz(gc->grSstRefresh);
  grstRep.fifoSize = gc->cmdTransportInfo.fifoSize;

  grst_fifo_start(&_grStats, (grst_uptr) gc->cmdTransportInfo.fifoPtr);
  grstTick0 = GetTickCount();
  grstQ0 = grstQpcNow();
  grstT0 = _grStats.tscOk ? grst_rdtsc() : 0;

  grstGC = gc;
  _grStatsOn = 1;
}

/* grSstWinClose ("close"), before the close's own flush and idle wait - gc
 * may be any pointer the app passed, it is only compared - and the start of
 * grSstWinOpenExt ("reopen"), before the open re-inits the FIFO pointer. */
void
_grStatsClose(GrGC *gc, const char *end)
{
  if (_grStatsOn && gc && gc == grstGC)
    grstFinish(end);
}

/* grDrawTriangle while a session is counted: the setup call it makes when
 * off, then what the proc's answer (sent / zero area / backfacing) and the
 * context read after it (anything written at all?) say happened. */
void
_grStatsDrawTriangle(GrGC *gc, const void *a, const void *b, const void *c)
{
  const FxI32 r = TRISETUP(a, b, c);

  grst_tri_result(&_grStats, r, gc->contextP, gc->state.vData.vSize);
}

/* DllMain DLL_PROCESS_DETACH, before grGlideShutdown closes what is open. */
void
_grStatsDetach(void)
{
  if (_grStatsOn && grstGC)
    grstFinish("detach");
}

#endif /* GLIDE_STATS */
