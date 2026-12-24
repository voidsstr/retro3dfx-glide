/*
** shadowfifo.c - [retro3dfx SHADOWFIFO] FX_GLIDE_SHADOWFIFO: the shadow
** command FIFO's glue - the switch, the mirror, the log line.
**
** Clean-room lane (voodoo-cleanroom h5 Glide), 094n, phase P2 (mode 1, the
** trickle; P1, modes 2 and 3, was 094m). What the
** shadow does, its modes and knobs: h5shadow.h. The engine that moves the
** bytes and keeps the card in order: h5shadowx.h (compiled here, and by
** retro-agent's host harness tests/native/harness/h5_shadowfifo.c against a
** simulated chip). The sync points that drain it: fifo.c, gglide.c, gsst.c,
** glfb.c, diget.c, diglide.c (every hook is tagged [retro3dfx SHADOWFIFO]).
**
** OFF (FX_GLIDE_SHADOWFIFO unset, empty or "0"): _grShadowOpen returns at
** its first test, gc->sf stays zero, _grShadowArmed stays 0, and every hook
** is a test of _grShadowArmed or gc->sf.on that is never taken - the FIFO
** pointers, the fence limit and every card store are 094k's.
**
** ON. The switch and its knobs are read once per process, at its first
** fullscreen grSstWinOpen, through hwcGetenv (the environment, then the
** registry). The shadow arms at the END of grSstWinOpen, after the open's
** own commands (094l's FIFOSTAT hook), so the open itself runs as 094k does;
** grSstWinClose (and an open of a context already open) takes it off first,
** so the close runs direct too.
**
** WIN32. kernel32's CreateFileMappingA, MapViewOfFileEx, UnmapViewOfFile,
** VirtualAlloc, VirtualFree and WriteFile are resolved through
** GetProcAddress, so the DLL's import table is 094k's; CreateFileA,
** CloseHandle, GetCurrentProcessId and GetModuleHandleA were imported
** already. A call that fails leaves the context direct, with the reason in
** the log line - never a crash.
**
** MODE 1 (the trickle) also needs, once per process at its first eligible
** open: CPUID's TSC bit (refused no-tsc without it, so rdtsc never runs on a
** CPU without one), and the TSC's rate, measured over Sleep(50) against
** QueryPerformanceCounter/Frequency (resolved through GetProcAddress too;
** fifostat.c's method) - a missing entry or a rate that makes no sense is
** no-tsc as well. Then a 64 KB ring for the packet ends (VirtualAlloc; refused
** ring-alloc when it fails). Sleep was imported already. Modes 2 and 3 make
** none of these calls: their kernel32 calls are 094m's.
*/
#include <3dfx.h>
#include <glidesys.h>

#define FX_DLL_DEFINITION
#include <fxdll.h>
#include <glide.h>

/* the policy functions (h5shadow.h) are compiled here and nowhere else in the DLL */
#define H5SHADOW_IMPL
#include "fxglide.h"
#include "fxcmd.h"

#if GLIDE_SHADOWFIFO

#include "h5shadowx.h"

#if GLIDE_USE_C_TRISETUP
#define SFG_CTRI 1
#else
#define SFG_CTRI 0      /* the asm writers keep their own FIFO pointer: refused */
#endif

extern FxU32 hwcAafOn;

typedef HANDLE (WINAPI *sfgMapProc)(HANDLE, LPSECURITY_ATTRIBUTES, DWORD, DWORD, DWORD, LPCSTR);
typedef LPVOID (WINAPI *sfgViewProc)(HANDLE, DWORD, DWORD, DWORD, SIZE_T, LPVOID);
typedef BOOL   (WINAPI *sfgUnviewProc)(LPCVOID);
typedef LPVOID (WINAPI *sfgVallocProc)(LPVOID, SIZE_T, DWORD, DWORD);
typedef BOOL   (WINAPI *sfgVfreeProc)(LPVOID, SIZE_T, DWORD);
typedef BOOL   (WINAPI *sfgWriteProc)(HANDLE, LPCVOID, DWORD, LPDWORD, LPOVERLAPPED);

static int           sfgApiDone;
static sfgMapProc    sfgMap;
static sfgViewProc   sfgView;
static sfgUnviewProc sfgUnview;
static sfgVallocProc sfgValloc;
static sfgVfreeProc  sfgVfree;
static sfgWriteProc  sfgWrite;

typedef BOOL   (WINAPI *sfgQpcProc)(LARGE_INTEGER *);

static int        sfgTscDone;        /* mode 1: the TSC's rate was measured (once per process) */
static h5sf_u64   sfgTscHz;          /* 0: no TSC, no QueryPerformanceCounter, or no sane rate */

static int      sfgCfgRead;          /* the environment was read (once per process) */
static h5sf_cfg sfgCfg;
static char     sfgLog[MAX_PATH + 1];

#define SFG_KNOB 64                  /* the longest knob value kept, with its NUL */

static void
sfgApi(void)
{
  HMODULE k32;
  if (sfgApiDone)
    return;
  sfgApiDone = 1;
  k32 = GetModuleHandleA("kernel32.dll");
  if (!k32)
    return;
  sfgMap    = (sfgMapProc) GetProcAddress(k32, "CreateFileMappingA");
  sfgView   = (sfgViewProc) GetProcAddress(k32, "MapViewOfFileEx");
  sfgUnview = (sfgUnviewProc) GetProcAddress(k32, "UnmapViewOfFile");
  sfgValloc = (sfgVallocProc) GetProcAddress(k32, "VirtualAlloc");
  sfgVfree  = (sfgVfreeProc) GetProcAddress(k32, "VirtualFree");
  sfgWrite  = (sfgWriteProc) GetProcAddress(k32, "WriteFile");
}

/* One knob, copied out before the next hwcGetenv call. hwcGetenv answers every value it
 * reads from the registry in ONE static buffer (minihwc's strval): four calls handed to one
 * h5sfConfigure call would all point at whichever value was read last, and C does not say
 * which that is. A value too long for `buf` becomes "?" - refused (the mode) or a bad knob
 * (CAP/SLICE/ALIAS, logged as badknob=1) - never a value cut short. NULL: absent. */
static const char *
sfgKnob(const char *name, char *buf)
{
  const char *v = hwcGetenv(name);
  int i;
  if (!v)
    return NULL;
  for (i = 0; i < SFG_KNOB - 1 && v[i]; i++)   /* no strncpy: the import table stays 094k's */
    buf[i] = v[i];
  if (v[i]) {                                  /* longer than SFG_KNOB - 1 */
    buf[0] = '?';
    i = 1;
  }
  buf[i] = 0;
  return buf;
}

static void
sfgReadCfg(void)
{
  static char mode[SFG_KNOB], slice[SFG_KNOB], cap[SFG_KNOB], alias[SFG_KNOB];
  static char lead[SFG_KNOB], bw[SFG_KNOB];
  const char *m, *s, *c, *a, *l, *b, *log;
  if (sfgCfgRead)
    return;
  sfgCfgRead = 1;
  m = sfgKnob("FX_GLIDE_SHADOWFIFO", mode);
  s = sfgKnob("FX_GLIDE_SHADOWFIFO_SLICE", slice);
  c = sfgKnob("FX_GLIDE_SHADOWFIFO_CAP", cap);
  a = sfgKnob("FX_GLIDE_SHADOWFIFO_ALIAS", alias);
  h5sfConfigure(&sfgCfg, m, s, c, a);
  l = sfgKnob("FX_GLIDE_SHADOWFIFO_LEAD", lead);
  b = sfgKnob("FX_GLIDE_SHADOWFIFO_BW", bw);
  h5sfConfigureTrickle(&sfgCfg, l, b);
  /* the knobs are parsed; the log's path is the last hwcGetenv answer read */
  log = hwcGetenv("FX_GLIDE_SHADOWFIFO_LOG");
  sfgLog[0] = 0;
  if (log && *log) {
    int i;
    for (i = 0; i < MAX_PATH && log[i]; i++)
      sfgLog[i] = log[i];
    if (log[i])                                /* longer than MAX_PATH: no log, never a cut path */
      i = 0;
    sfgLog[i] = 0;
  }
}

/* one line, appended; a log that cannot be written changes nothing else */
static void
sfgWriteLine(GrGC *gc, const char *why)
{
  char line[2048];                             /* v2's line: under 1 KB with real counts */
  unsigned n;
  HANDLE h;
  DWORD done = 0;

  if (!sfgLog[0])
    return;
  sfgApi();
  if (!sfgWrite)
    return;
  n = h5sfFormat(line, sizeof(line), &gc->sf, &sfgCfg, why, (unsigned long) GetCurrentProcessId());
  h = CreateFileA(sfgLog, FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_ALWAYS,
                  FILE_ATTRIBUTE_NORMAL, NULL);
  if (h == INVALID_HANDLE_VALUE)
    return;
  sfgWrite(h, line, n, &done, NULL);
  CloseHandle(h);
}

/* every view of the aliased mirror, or the plain block, given back - and mode 1's ring */
static void
sfgFree(GrGC *gc)
{
  unsigned long i;
  if (gc->sf.ring) {
    if (sfgVfree)
      sfgVfree(gc->sf.ring, 0, MEM_RELEASE);
    gc->sf.ring = NULL;
  }
  if (gc->sf.viewBase) {
    if (gc->sf.views) {
      for (i = 0; i < gc->sf.views; i++)
        if (sfgUnview)
          sfgUnview((char *) gc->sf.viewBase + i * H5SF_WINDOW);
    } else if (sfgVfree) {
      sfgVfree(gc->sf.viewBase, 0, MEM_RELEASE);
    }
  }
  gc->sf.viewBase = NULL;
  gc->sf.views = 0;
  gc->sf.mirror = NULL;
}

#ifndef H5SF_HAVE_TSC
/* CPUID's TSC bit (leaf 1, EDX bit 4), behind the EFLAGS.ID test for CPUID itself: rdtsc on
 * a CPU without a TSC is #UD, so mode 1 is refused there rather than run. i386 only; the
 * same sequence as fifostat.c's fsgHaveTsc, which runs on .124. */
static int
sfgHaveTsc(void)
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
    return 0;                                  /* no CPUID: a 486 or older */
  __asm__ __volatile__("cpuid" : "=a"(a), "=b"(b), "=c"(c), "=d"(d) : "a"(0));
  if (a < 1)
    return 0;
  __asm__ __volatile__("cpuid" : "=a"(a), "=b"(b), "=c"(c), "=d"(d) : "a"(1));
  return (d >> 4) & 1;
}
#define H5SF_HAVE_TSC() sfgHaveTsc()
#endif

/* (a / c) * b + (a % c) * b / c: a x b / c with no 64-bit overflow for a TSC span and a QPC rate */
static h5sf_u64
sfgMulDiv(h5sf_u64 a, h5sf_u64 b, h5sf_u64 c)
{
  return (a / c) * b + ((a % c) * b) / c;
}

/* Mode 1: the TSC's rate in Hz, measured once per process over Sleep(50) against
 * QueryPerformanceFrequency (fifostat.c's method). 0: no TSC, no QueryPerformanceCounter, or
 * a measurement that makes no sense - the open is then refused no-tsc. */
static h5sf_u64
sfgTscRate(void)
{
  HMODULE k32;
  sfgQpcProc qpc, qpf;
  LARGE_INTEGER f, q0, q1;
  h5sf_u64 t0, t1;
  if (sfgTscDone)
    return sfgTscHz;
  sfgTscDone = 1;
  sfgTscHz = 0;
  if (!H5SF_HAVE_TSC())
    return 0;
  k32 = GetModuleHandleA("kernel32.dll");
  if (!k32)
    return 0;
  qpf = (sfgQpcProc) GetProcAddress(k32, "QueryPerformanceFrequency");
  qpc = (sfgQpcProc) GetProcAddress(k32, "QueryPerformanceCounter");
  if (!qpf || !qpc || !qpf(&f) || f.QuadPart <= 0 || !qpc(&q0))
    return 0;
  t0 = H5SF_TSC();
  Sleep(50);
  if (!qpc(&q1))
    return 0;
  t1 = H5SF_TSC();
  if (q1.QuadPart <= q0.QuadPart || t1 <= t0)
    return 0;
  sfgTscHz = sfgMulDiv(t1 - t0, (h5sf_u64) f.QuadPart, (h5sf_u64) (q1.QuadPart - q0.QuadPart));
  return sfgTscHz;
}

/* Mode 1: the model's constants from the TSC's rate and the knobs, and the packet-end ring.
 * 0, or a refusal (no-tsc, ring-alloc); the ring is freed by sfgFree on any later failure. */
static int
sfgTrickleSetup(GrGC *gc)
{
  unsigned long cpb16, bpc16, leadCyc, lineCyc;
  const h5sf_u64 hz = sfgTscRate();
  if (!hz || !h5sfModelParams(hz, sfgCfg.bw, sfgCfg.lead, &cpb16, &bpc16, &leadCyc, &lineCyc))
    return H5SF_R_TSC;
  gc->sf.ring = (unsigned int *) sfgValloc(NULL, H5SF_RING * sizeof(unsigned int),
                                           MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
  if (!gc->sf.ring)
    return H5SF_R_RING;
  gc->sf.lead = sfgCfg.lead;
  gc->sf.bw = sfgCfg.bw;
  gc->sf.tscMhz = (unsigned long) ((hz + 500000ull) / 1000000ull);
  gc->sf.cpb16 = cpb16;
  gc->sf.bpc16 = bpc16;
  gc->sf.leadCyc = leadCyc;
  gc->sf.lineCyc = lineCyc;
  return H5SF_R_NONE;
}

/* The aliased mirror: one 64 KB section mapped `views` times back to back. An
 * address range is reserved to find room, released, and the views are mapped
 * into it; another thread can take the range in between, so a failure is
 * undone and tried again elsewhere. 0, or a refusal.
 * The section's handle is closed before this returns, whatever happened: the
 * views hold the section (Win32 keeps a mapping object until its last view
 * and its last handle are gone, in either order). No handle outlives the open,
 * so no other context's open, refusal or close can close it or lose it. */
static int
sfgAllocAliased(GrGC *gc, unsigned long views)
{
  int tries, r = H5SF_R_VIEWS;
  unsigned long i;
  HANDLE section = sfgMap(INVALID_HANDLE_VALUE, NULL, PAGE_READWRITE, 0, H5SF_WINDOW, NULL);

  if (!section)
    return H5SF_R_SECTION;
  for (tries = 0; tries < H5SF_ALIAS_TRIES; tries++) {
    char *base = (char *) sfgValloc(NULL, views * H5SF_WINDOW, MEM_RESERVE, PAGE_NOACCESS);
    int ok = 1;
    if (!base)
      break;
    sfgVfree(base, 0, MEM_RELEASE);
    for (i = 0; i < views; i++) {
      if (sfgView(section, FILE_MAP_WRITE, 0, 0, H5SF_WINDOW, base + i * H5SF_WINDOW)
          != (LPVOID) (base + i * H5SF_WINDOW)) {
        ok = 0;
        break;
      }
    }
    if (ok) {
      volatile FxU32 *first = (volatile FxU32 *) base;
      volatile FxU32 *last  = (volatile FxU32 *) (base + (views - 1) * H5SF_WINDOW);
      volatile FxU32 *mid   = (volatile FxU32 *) (base + (views / 2) * H5SF_WINDOW);
      gc->sf.viewBase = base;
      gc->sf.views = views;
      /* the proof: what view 0 holds, every view holds (on a failure the views stay
       * recorded, and the caller's sfgFree unmaps them) */
      first[0] = 0x5AD0F1F0ul;
      first[16383] = 0x0F1F05ADul;
      if (last[0] != 0x5AD0F1F0ul || mid[16383] != 0x0F1F05ADul || last[16383] != 0x0F1F05ADul) {
        r = H5SF_R_PROOF;
      } else {
        first[0] = 0;
        first[16383] = 0;
        r = H5SF_R_NONE;
      }
      break;
    }
    while (i-- > 0)
      sfgUnview(base + i * H5SF_WINDOW);
  }
  CloseHandle(section);
  return r;
}

/* grSstWinOpen, after a successful fullscreen open and its own commands */
void
_grShadowOpen(GrGC *gc)
{
  h5sf_env e;
  int r, i;
  unsigned long views;

  if (!gc)
    return;
  sfgReadCfg();
  if (!sfgCfg.requested)
    return;                             /* off: nothing else, ever */

  /* this open's counters */
  for (i = 0; i < H5SF_D_N; i++) {
    gc->sf.bytes[i] = 0;
    gc->sf.drains[i] = 0;
  }
  gc->sf.discardBytes = 0;
  gc->sf.discards = gc->sf.recycles = gc->sf.fences = gc->sf.wraps = 0;
  gc->sf.maxBacklog = gc->sf.maxPacket = 0;
  gc->sf.cap = gc->sf.slice = 0;
  gc->sf.fenceLimit = 0;
  gc->sf.disarm = H5SF_X_NONE;
  gc->sf.trickle = 0;
  gc->sf.trickleMisses = gc->sf.slowCopies = gc->sf.maxRing = 0;
  gc->sf.cycTrickle = gc->sf.cycOther = 0;
  gc->sf.timedCopies = 0;
  gc->sf.lead = gc->sf.bw = gc->sf.tscMhz = 0;
  gc->sf.cpb16 = gc->sf.bpc16 = gc->sf.leadCyc = gc->sf.lineCyc = 0;
  gc->sf.requested = 1;
  gc->sf.mode = sfgCfg.mode;
  gc->sf.opens++;
  gc->sf.logPending = 1;

  e.cTriSetup = SFG_CTRI;
  e.windowed = gc->windowed;
  e.autoBump = gc->cmdTransportInfo.autoBump;
  e.pixelSample = (int) gc->grPixelSample;
  e.aaf = hwcAafOn != 0;
  e.noHW = _GlideRoot.environment.noHW;
  e.fenceLimit = _GlideRoot.environment.fenceLimit;
  e.fifoSize = gc->cmdTransportInfo.fifoSize;
  e.cardStart = (unsigned long) gc->cmdTransportInfo.fifoStart;
  r = h5sfRefusal(&sfgCfg, &e);
  if (r == H5SF_R_NONE) {
    sfgApi();
    if (!sfgValloc || !sfgVfree || (sfgCfg.alias && (!sfgMap || !sfgView || !sfgUnview)))
      r = H5SF_R_KERNEL32;
  }
  if (r == H5SF_R_NONE && sfgCfg.mode == H5SF_MODE_TRICKLE)
    r = sfgTrickleSetup(gc);                    /* the TSC's rate (once per process) and the ring */
  if (r == H5SF_R_NONE) {
    if (sfgCfg.alias) {
      views = h5sfViews(e.fifoSize, H5SF_WINDOW);
      r = sfgAllocAliased(gc, views);
      if (r == H5SF_R_NONE)
        gc->sf.mirror = (FxU32 *) gc->sf.viewBase;
    } else {
      /* a page-aligned block (the card FIFO at 0x18000 is page-aligned too) and one more
       * page, read-write like the rest: slack past the ring's end, not a guard */
      void *p = sfgValloc(NULL, e.fifoSize + 0x1000, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
      if (!p)
        r = H5SF_R_PLAIN;
      else {
        gc->sf.viewBase = p;
        gc->sf.views = 0;
        gc->sf.mirror = (FxU32 *) p;
      }
    }
  }
  if (r != H5SF_R_NONE) {
    sfgFree(gc);
    gc->sf.refused = r;
  } else {
    _grShadowArm(gc, gc->sf.mirror, sfgCfg.alias ? H5SF_WINDOW : 0, sfgCfg.mode,
                 sfgCfg.cap, sfgCfg.slice);
  }
  /* A line now (at=open: armed or refused, the knobs), and the counters at the close. A
   * process ended by TerminateProcess never closes; this line still proves the arm. */
  sfgWriteLine(gc, "open");
}

/* grSstWinClose (reopen 0), or grSstWinOpen of a context still open (reopen 1):
 * the shadow off first, so the rest runs direct; the mirror freed; the line. */
void
_grShadowClose(GrGC *gc, int reopen)
{
  if (!gc)
    return;
  if (gc->sf.on)
    _grShadowDisarm(gc, H5SF_X_CLOSE);
  if (gc->sf.viewBase || gc->sf.ring)
    sfgFree(gc);
  if (gc->sf.logPending) {
    gc->sf.logPending = 0;
    sfgWriteLine(gc, reopen ? "reopen" : "close");
  }
}

/* grCommandTransportInfoExt2: the FIFO is handed to the application, which writes it
 * itself - the shadow goes off for the rest of this open, with every pointer on the card */
void
_grShadowTransport(GrGC *gc)
{
  if (gc && gc->sf.on)
    _grShadowDisarm(gc, H5SF_X_TRANSPORT);
}

#endif /* GLIDE_SHADOWFIFO */
