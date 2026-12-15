/*
** gstats.c - [retro3dfx STATS] FX_GLIDE_STATS=<file>: one line of JSON per
** fullscreen session, appended to <file>.
**
** Clean-room lane (voodoo-cleanroom h5 Glide). The counters, the FIFO byte
** accounting, the steady run and the line itself are in gstats.h (Win32-free,
** compiled by retro-agent's tests/native/test_glide_stats.c). This file is
** the glue: the environment, the session's begin and end, the clock, the
** file.
**
** FX_GLIDE_STATS is read with plain getenv - the process environment only,
** never hwcGetenv's registry fallback (a value left under the glide key would
** make every Glide app on the box write the file) - once, at the end of the
** process's first successful grSstWinOpen. Blanks around it and one pair of
** surrounding double quotes are removed (a batch `set X="C:\a b.jsonl"` keeps
** them). Absent or empty: off for the life of the process, and _grStatsOn,
** the word every hook site tests, is never set. Set: each successful
** fullscreen grSstWinOpen opens the file and starts a session; its
** grSstWinClose writes the line ("end":"close"); a session still open at
** DLL_PROCESS_DETACH is written there ("end":"detach"); a GC re-opened
** without a close writes the old one first ("end":"reopen"). One session at a
** time, and only its own GC (_grStatsGC) is counted: a second board, a
** windowed or a surface context adds nothing.
**
** A failure is said where it can be seen without a debugger: the debugger
** output AND a line appended to glidestats.err in the current directory (else
** %TEMP%). The file is opened when the session starts, so a bad path is said
** before the run, not lost after it - and the line is written with WriteFile
** on that open handle: no C runtime lock and no heap, which matters at
** DLL_PROCESS_DETACH, where the loader lock is held and, at process exit,
** other threads were killed wherever they stood (there no new file is
** created; a failure goes to the debugger output only).
**
** Nothing here imports anything Glide did not already import:
** QueryPerformance*, WriteFile and SetFilePointer are resolved through
** GetProcAddress; CreateFileA, CloseHandle, FlushFileBuffers and GetLastError
** were imported already; the line is formatted without printf.
**
** [retro3dfx PIXSTATS] The card's pixel counters (gstats.h): every chip's
** five, read through the same register mappings _grSstStatus reads (the
** master's gc->sstRegs, the slaves' gc->slaveSstRegs) - once when the session
** starts and once at every counted swap (_grStatsSwapEnd, which grBufferSwap
** calls only while counting its GC), never anywhere else, and never written.
** FX_GLIDE_STATS_PIXELS=0 (process environment, read at each session's start)
** leaves them alone. grReset(GR_STATS_PIXELS) by the app is counted
** (diget.c): its reset lands somewhere in a later interval.
*/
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

/* where a failure is written for the operator: the current directory, else %TEMP% */
#define GRST_ERR_FILE "glidestats.err"

FxU32        _grStatsOn;        /* the hook sites' test: a session is being counted */
GrGC        *_grStatsGC;        /* the GC it counts; NULL when none */
GrStatsState _grStats;          /* its counters */

static int          grstEnv = -1;            /* -1 not read yet, 0 off, 1 on */
static char         grstPath[MAX_PATH + 1];
static HANDLE       grstFile = INVALID_HANDLE_VALUE;   /* the session's stats file */
static grst_report  grstRep;
static char         grstExe[MAX_PATH + 1];
static grst_u64     grstQpf;                 /* QPC ticks per second, 0 = no QPC */
static grst_u64     grstQ0, grstT0;          /* QPC and rdtsc at the session's start */
static DWORD        grstTick0;
static char         grstLine[GRST_LINE_MAX];

typedef BOOL (WINAPI *grstQpcProc)(LARGE_INTEGER *);
typedef BOOL (WINAPI *grstWriteProc)(HANDLE, LPCVOID, DWORD, LPDWORD, LPOVERLAPPED);
typedef DWORD (WINAPI *grstSeekProc)(HANDLE, LONG, PLONG, DWORD);
static int           grstApiDone;
static grstQpcProc   grstQpc, grstQpfProc;
static grstWriteProc grstWrite;
static grstSeekProc  grstSeek;

/* kernel32 entry points Glide does not import, resolved once */
static void
grstApi(void)
{
  HMODULE k32;

  if (grstApiDone)
    return;
  grstApiDone = 1;
  k32 = GetModuleHandleA("kernel32.dll");
  if (!k32)
    return;
  grstQpc = (grstQpcProc) GetProcAddress(k32, "QueryPerformanceCounter");
  grstQpfProc = (grstQpcProc) GetProcAddress(k32, "QueryPerformanceFrequency");
  grstWrite = (grstWriteProc) GetProcAddress(k32, "WriteFile");
  grstSeek = (grstSeekProc) GetProcAddress(k32, "SetFilePointer");
}

static HANDLE
grstOpenAppend(const char *path)
{
  return CreateFileA(path, GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL,
                     OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
}

/* n bytes at the end of the open file h; 1 = all of them written */
static int
grstAppend(HANDLE h, const char *p, DWORD n)
{
  DWORD done = 0;

  if (h == INVALID_HANDLE_VALUE || !grstWrite || !grstSeek)
    return 0;
  if (grstSeek(h, 0, NULL, FILE_END) == INVALID_SET_FILE_POINTER &&
      GetLastError() != NO_ERROR)
    return 0;
  if (!grstWrite(h, p, n, &done, NULL))
    return 0;
  return done == n;
}

/* A failure the operator has to see without a debugger: the debugger output,
 * and the same text appended to glidestats.err in the current directory
 * (else %TEMP%). err: the Windows error, 0 = none. noFiles: at process exit
 * (DLL_PROCESS_DETACH) only the debugger output - no file is created under
 * the loader lock. */
static void
grstFail(const char *what, DWORD err, int noFiles)
{
  char     msg[2 * MAX_PATH + 256];
  char     tmp[MAX_PATH + 32];
  grst_buf b;
  HANDLE   h;
  DWORD    n;

  b.p = msg;
  b.left = sizeof(msg);
  b.overflow = 0;
  msg[0] = '\0';
  grst_puts(&b, "glide3x h5 FX_GLIDE_STATS: ");
  grst_puts(&b, what);
  if (grstPath[0]) {
    grst_puts(&b, " [file \"");
    grst_puts(&b, grstPath);
    grst_puts(&b, "\"]");
  }
  if (err) {
    grst_puts(&b, " [Windows error ");
    grst_put_u64(&b, err);
    grst_puts(&b, "]");
  }
  grst_puts(&b, " [pid ");
  grst_put_u64(&b, GetCurrentProcessId());
  grst_puts(&b, "]\r\n");

  OutputDebugStringA(msg);
  GDBG_INFO(0, "%s", msg);
  if (noFiles)
    return;

  grstApi();
  h = grstOpenAppend(GRST_ERR_FILE);
  if (h == INVALID_HANDLE_VALUE) {
    const char *t = getenv("TEMP");

    if (t && *t && strlen(t) < MAX_PATH) {
      b.p = tmp;
      b.left = sizeof(tmp);
      b.overflow = 0;
      tmp[0] = '\0';
      grst_puts(&b, t);
      grst_puts(&b, "\\" GRST_ERR_FILE);
      if (!b.overflow)
        h = grstOpenAppend(tmp);
    }
  }
  if (h != INVALID_HANDLE_VALUE) {
    n = (DWORD) strlen(msg);
    grstAppend(h, msg, n);
    CloseHandle(h);
  }
}

static int
grstEnabled(void)
{
  if (grstEnv < 0) {
    const int r = grst_env_path(getenv("FX_GLIDE_STATS"), grstPath, sizeof(grstPath));

    grstEnv = (r > 0);
    if (r < 0)
      grstFail("the value is longer than MAX_PATH - STATS OFF for this process", 0, 0);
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

/* The QPC rate, and whether rdtsc may be executed - without a TSC the times
 * are 0. */
static void
grstClockInit(void)
{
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

/* [retro3dfx PIXSTATS] FX_GLIDE_STATS_PIXELS=0: leave the pixel counters
 * alone. Plain getenv, as FX_GLIDE_STATS: the process environment only. */
static int
grstPixOff(void)
{
  return grst_pix_env_off(getenv("FX_GLIDE_STATS_PIXELS"));
}

/* The chips whose counters can be read: the master and every slave
 * grSstWinOpen mapped (gc->slaveSstRegs[chip - 1], Napalm only) - the
 * register blocks _grSstStatus reads. 0 = no 3D register mapping. */
static unsigned int
grstPixChips(GrGC *gc)
{
  unsigned int n, k;

  if (!gc->sstRegs)
    return 0;
  n = gc->chipCount ? (unsigned int) gc->chipCount : 1;
  if (n > GRST_PIX_CHIPS)
    n = GRST_PIX_CHIPS;
  for (k = 1; k < n; k++)
    if (!gc->slaveSstRegs[k - 1])
      return k;
  return n;
}

/* The five counters of each of the first `chips` chips, in SstRegs.stats
 * order. Register READS: nothing is written to the card or the FIFO. */
static void
grstPixRaw(GrGC *gc, unsigned int chips, unsigned long raw[][GRST_PIX_REGS])
{
  unsigned int k;

  for (k = 0; k < chips; k++) {
    SstRegs *regs = k ? gc->slaveSstRegs[k - 1] : (SstRegs *) gc->sstRegs;

    raw[k][GRST_PIX_IN]     = GR_GET(regs->stats.fbiPixelsIn);
    raw[k][GRST_PIX_CHROMA] = GR_GET(regs->stats.fbiChromaFail);
    raw[k][GRST_PIX_Z]      = GR_GET(regs->stats.fbiZfuncFail);
    raw[k][GRST_PIX_A]      = GR_GET(regs->stats.fbiAfuncFail);
    raw[k][GRST_PIX_OUT]    = GR_GET(regs->stats.fbiPixelsOut);
  }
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

/* Writes the session's line and ends it. processExit: DLL_PROCESS_DETACH at
 * process exit - the line still goes out (WriteFile on the handle opened at
 * the session's start: no C runtime lock, no heap), but a failure is said
 * only through the debugger output. */
static void
grstFinish(const char *end, int processExit)
{
  GrGC    *gc = _grStatsGC;
  HANDLE   f = grstFile;
  grst_u64 q1, t1;
  DWORD    tick1;
  int      n;

  /* nothing below is counted, whatever it calls */
  _grStatsOn = 0;
  _grStatsGC = NULL;
  grstFile = INVALID_HANDLE_VALUE;
  if (!gc) {
    if (f != INVALID_HANDLE_VALUE)
      CloseHandle(f);
    return;
  }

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
    grstFail("the line did not fit its buffer - an error line was written instead",
             0, processExit);
  }

  if (!grstAppend(f, grstLine, (DWORD) n)) {
    const DWORD err = GetLastError();
    grstFail("the line could not be written - this session's STATS ARE LOST", err,
             processExit);
  } else {
    FlushFileBuffers(f);
  }
  CloseHandle(f);
}

/* grSstWinOpenExt, after a successful fullscreen open. */
void
_grStatsOpen(GrGC *gc)
{
  SYSTEMTIME st;
  const char *exe, *p;
  DWORD n;
  HANDLE f;

  if (!gc || !grstEnabled())
    return;
  if (_grStatsOn) {
    if (gc != _grStatsGC)
      return;                   /* another board's session is being counted */
    grstFinish("reopen", 0);    /* normally ended at the open's start already */
  }

  grstApi();
  if (!grstWrite || !grstSeek) {
    grstFail("kernel32 has no WriteFile/SetFilePointer - this session is NOT counted", 0, 0);
    return;
  }
  /* opened now: a path that cannot be written is said before the run */
  f = grstOpenAppend(grstPath);
  if (f == INVALID_HANDLE_VALUE) {
    grstFail("the file cannot be opened - this session is NOT counted", GetLastError(), 0);
    return;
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

  grstTick0 = GetTickCount();
  grstQ0 = grstQpcNow();
  grstT0 = _grStats.tscOk ? grst_rdtsc() : 0;
  grst_session_start(&_grStats, (grst_uptr) gc->cmdTransportInfo.fifoPtr, grstT0);

  /* [retro3dfx PIXSTATS] the pixel counters' first read: the base every
   * counted swap's read is counted from */
  grstRep.samplesPerChip = (unsigned long) gc->grSamplesPerChip;
  if (grstPixOff()) {
    _grStats.pixMode = GRST_PIXM_OFF;
  } else {
    const unsigned int chips = grstPixChips(gc);

    if (!chips) {
      _grStats.pixMode = GRST_PIXM_NOREGS;
    } else {
      unsigned long raw[GRST_PIX_CHIPS][GRST_PIX_REGS];

      grstPixRaw(gc, chips, raw);
      grst_pix_start(&_grStats, chips, raw, grstT0,
                     (_grStats.tscOk && grstRep.tscHz)
                     ? grst_muldiv(grstRep.tscHz, GRST_PIX_SAFE_US, 1000000) : 0);
    }
  }

  grstFile = f;
  _grStatsGC = gc;
  _grStatsOn = 1;
}

/* grSstWinClose ("close"), before the close's own flush and idle wait - gc
 * may be any pointer the app passed, it is only compared - and the start of
 * grSstWinOpenExt ("reopen"), before the open re-inits the FIFO pointer. */
void
_grStatsClose(GrGC *gc, const char *end)
{
  if (_grStatsOn && gc && gc == _grStatsGC)
    grstFinish(end, 0);
}

/* grDrawTriangle while a session is counted: the setup call it makes when
 * off, then what the proc's answer (sent / zero area / backfacing) and the
 * proc's own lost-context test, read before the call as the proc reads it,
 * say happened. Another GC's triangle is drawn and not counted. */
void
_grStatsDrawTriangle(GrGC *gc, const void *a, const void *b, const void *c)
{
  int   lostFlag = 0;
  int   lost;
  FxI32 r;

  if (gc != _grStatsGC) {
    TRISETUP(a, b, c);
    return;
  }
#ifdef GLIDE_ALT_TAB
  /* GR_BEGIN_NOFIFOCHECK_RET's test in internal_trisetup */
  lostFlag = !gc->windowed && gc->lostContext && *gc->lostContext;
#endif
  lost = grst_context_lost(gc->contextP, lostFlag);
  r = TRISETUP(a, b, c);
  grst_tri_result(&_grStats, r, lost, gc->state.vData.vSize);
}

/* grBufferSwap, after its swap-pending throttle (spins = its swapSpins, the
 * throttle entered at _grStats.swapT0), in a counted session on its GC: the
 * frame ends. */
void
_grStatsSwapEnd(GrGC *gc, unsigned long spins)
{
  const grst_u64 now = GRST_TSC();

  grst_swap_wait(&_grStats, now - _grStats.swapT0, spins);
  /* [retro3dfx PIXSTATS] the pixel counters, read before the frame boundary's
   * snapshot so the steady run's differences hold them */
  if (_grStats.pixMode == GRST_PIXM_ON) {
    unsigned long raw[GRST_PIX_CHIPS][GRST_PIX_REGS];

    grstPixRaw(gc, _grStats.pixChips, raw);
    grst_pix_read(&_grStats, raw, now);
  }
  grst_frame_end(&_grStats, (grst_uptr) gc->cmdTransportInfo.fifoPtr, now);
}

/* DllMain DLL_PROCESS_DETACH, before grGlideShutdown closes what is open.
 * processExit: lpReserved was set - the process is exiting, other threads
 * are gone wherever they stood. */
void
_grStatsDetach(int processExit)
{
  if (_grStatsOn && _grStatsGC)
    grstFinish("detach", processExit);
}

#endif /* GLIDE_STATS */
