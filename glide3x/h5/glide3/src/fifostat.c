/*
** fifostat.c - [retro3dfx FIFOSTAT] FX_GLIDE_FIFOSTAT=<file>: the FIFO
** write-session trace's glue - the environment, the clock, the file.
**
** Clean-room lane (voodoo-cleanroom h5 Glide), a MEASUREMENT build. The
** trace's logic and its file format are in h5fifostat.h (Win32-free,
** compiled by retro-agent's tests/native/test_h5_fifostat.c); read that
** header's comment for what a session, an event and a frame are.
**
** OFF. FX_GLIDE_FIFOSTAT is read with plain getenv - the process
** environment only, never hwcGetenv's registry fallback - once, at the
** process's first successful fullscreen grSstWinOpen. Unset or empty:
** _grFifoStatOn is never set and nothing below runs again. What the hook
** sites then cost:
**   - every session: one test of _grFifoStatOn at its GR_CHECK_SIZE (fxcmd.h,
**     release builds), hinted not-taken. GR_END holds no GR_CHECK_SIZE in
**     this build (fxglide.h), so an entry point's exit pays nothing; a
**     session that only GR_END ended (grAADrawTriangle, grSstResetPerfStats
**     by a scan of the preprocessed source) is closed by the next room check
**     instead and recorded NOEND;
**   - the session start adds nothing outside GR_CHECK_FOR_FENCE's branch,
**     which is taken once per FX_GLIDE_FENCE_LIMIT dwords (64K by default)
**     and then tests _grFifoStatOn once;
**   - MakeRoom: one add to _grFifoStatMr per call, and one test before its
**     poll loop only when it is about to poll, one after it;
**   - the FIFO wrap, grBufferSwap and the sync points (grFinish, grFlush,
**     grSstStatus, grSstIsBusy, grLfbLock/Unlock/ReadRegion/WriteRegion,
**     grGet(GR_PENDING_BUFFERSWAPS)): one or two tests per call.
**
** ON. At the first fullscreen open of the process this file:
**   - refuses (with the reason written down, below) a debug build, a CPU
**     with no TSC, a path that cannot be created, or buffers that cannot be
**     allocated - it never traces with half a clock;
**   - opens <file> (created or emptied), allocates the record and frame
**     buffers (FX_GLIDE_FIFOSTAT_MAX records of 16 bytes, default 524288;
**     FX_GLIDE_FIFOSTAT_MAXFRAMES rows of 216 bytes, default 16384), reads
**     the window (FX_GLIDE_FIFOSTAT_FRAMES=<first>,<count>, default 100,100)
**     and the per-frame event cap (FX_GLIDE_FIFOSTAT_EVCAP, default 256);
**   - measures the TSC rate against QueryPerformanceCounter across a 50 ms
**     Sleep, and what one session's hooks cost (a start + end pair run 64
**     times against a scratch state, best of 4) and one rdtsc;
**   - sets _GlideRoot.environment.fenceLimit to INT_MIN, keeping the real
**     limit: every room check then takes GR_CHECK_FOR_FENCE's branch, where
**     _grFifoStatStart makes Glide's own fence test with the real limit and
**     opens the session. The limit is put back whenever the trace pauses.
** Only the opened context is traced (_grFifoStatGC); a second board or a
** windowed context adds nothing. grSstWinClose pauses the trace and writes
** the file; a later open of a fullscreen context resumes it - the frame
** counter, the window and the buffers carry on, and the FIFO stream position
** continues from where it paused.
**
** THE FILE is written whole, from offset 0, each time:
**   - once when the window's last frame ends (inside that grBufferSwap, so
**     a process that is killed later still leaves its window: the time goes
**     to the next frame's row, marked H5FS_M_WRITE);
**   - at every traced grSstWinClose, and at DLL_PROCESS_DETACH if the trace
**     was never written since - ONLY while no window copy has been written
**     whole. Once it has, the file is never rewritten: a rewrite cut short
**     (the process killed while it flushes) would leave a header naming a
**     longer file than exists, and the complete window copy would be gone.
**     What that costs: the rows of the frames after the window (no records
**     are kept for them) are not in the file.
**   WriteFile on the handle opened at the start: no C runtime lock, no
**   heap - the loader lock is held at DLL_PROCESS_DETACH.
** A process ended by TerminateProcess gets no DLL_PROCESS_DETACH: only what
** was written before survives - which is why the window is written when it
** ends.
**
** A failure is said where it can be seen without a debugger: the debugger
** output AND a line appended to fifostat.err in the current directory (else
** %TEMP%); at process exit, the debugger output only.
**
** Nothing here imports anything Glide did not import: QueryPerformance*,
** WriteFile, SetFilePointer and SetEndOfFile are resolved through
** GetProcAddress; CreateFileA, CloseHandle, FlushFileBuffers, GetLastError,
** GetModuleFileNameA, GetCurrentProcessId, Sleep, getenv, malloc and
** _snprintf were imported already.
*/
#include <stdlib.h>
#include <string.h>

#include <3dfx.h>
#include <glidesys.h>

#define FX_DLL_DEFINITION
#include <fxdll.h>
#include <glide.h>

/* the trace's functions are compiled here and nowhere else in the DLL */
#define H5FIFOSTAT_IMPL
#include "fxglide.h"

#if GLIDE_FIFOSTAT

#if GLIDE_USE_C_TRISETUP
#define FSG_TRISETUP "c-trisetup"
#define FSG_CTRI     H5FS_H_CTRISETUP
#else
#define FSG_TRISETUP "asm-trisetup"  /* grDrawTriangle is xdrawtri.asm: its packets are no sessions */
#define FSG_CTRI     0u
#endif
/* the build every trace names (run_fifostat.sh checks it) */
#define FSG_BUILD    "retro3dfx-094l-fifostat h5 glide3x " FSG_TRISETUP " v2"

#define FSG_CALIBRATE_MS 50
#define FSG_ERR_FILE     "fifostat.err"
#define FSG_CAL_N        64

FxU32 _grFifoStatOn;            /* the hook sites' test */
GrGC *_grFifoStatGC;            /* the context traced; NULL when none */
FxU32 _grFifoStatMr;            /* MakeRoom calls (fifo.c), counted always */

static h5fs_state  fsgLive;
static h5fs_state *fsgS = &fsgLive;    /* fsgLive, or the calibration's scratch state */
static h5fs_meta   fsgMeta;
static int         fsgEnv = -1;        /* -1 not read yet, 0 off for this process, 1 on */
static int         fsgStarted;         /* the state and the file exist */
static char        fsgPath[MAX_PATH + 1];
static char        fsgExe[MAX_PATH + 1];
static HANDLE      fsgFile = INVALID_HANDLE_VALUE;
static FxI32       fsgFence = 0x10000; /* the fence limit Glide uses */
static FxU32       fsgMrSeen;          /* _grFifoStatMr already accounted */
static h5fs_u64    fsgPauseT, fsgPausePos;
static int         fsgDirty;           /* 0 only when the file holds everything traced (written while paused) */
static int         fsgWindowSaved;     /* the window's copy was written whole: the file is never rewritten */

typedef BOOL (WINAPI *fsgQpcProc)(LARGE_INTEGER *);
typedef BOOL (WINAPI *fsgWriteProc)(HANDLE, LPCVOID, DWORD, LPDWORD, LPOVERLAPPED);
typedef DWORD (WINAPI *fsgSeekProc)(HANDLE, LONG, PLONG, DWORD);
typedef BOOL (WINAPI *fsgEofProc)(HANDLE);
static int          fsgApiDone;
static fsgQpcProc   fsgQpc, fsgQpf;
static fsgWriteProc fsgWrite;
static fsgSeekProc  fsgSeek;
static fsgEofProc   fsgEof;

/* kernel32 entry points Glide does not import, resolved once */
static void
fsgApi(void)
{
  HMODULE k32;

  if (fsgApiDone)
    return;
  fsgApiDone = 1;
  k32 = GetModuleHandleA("kernel32.dll");
  if (!k32)
    return;
  fsgQpc = (fsgQpcProc) GetProcAddress(k32, "QueryPerformanceCounter");
  fsgQpf = (fsgQpcProc) GetProcAddress(k32, "QueryPerformanceFrequency");
  fsgWrite = (fsgWriteProc) GetProcAddress(k32, "WriteFile");
  fsgSeek = (fsgSeekProc) GetProcAddress(k32, "SetFilePointer");
  fsgEof = (fsgEofProc) GetProcAddress(k32, "SetEndOfFile");
}

static HANDLE
fsgOpenAppend(const char *path)
{
  return CreateFileA(path, GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL,
                     OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
}

/* A failure the operator has to see without a debugger: the debugger
 * output, and the same line appended to fifostat.err in the current
 * directory (else %TEMP%). err: the Windows error, 0 = none. noFiles: at
 * process exit only the debugger output. */
static void
fsgFail(const char *what, DWORD err, int noFiles)
{
  char   msg[2 * MAX_PATH + 256];
  char   tmp[MAX_PATH + 32];
  HANDLE h;
  DWORD  done;
  int    n;

  n = _snprintf(msg, sizeof(msg) - 1,
                "glide3x h5 FX_GLIDE_FIFOSTAT: %s [file \"%s\"] [Windows error %lu] [pid %lu]\r\n",
                what, fsgPath, (unsigned long) err, (unsigned long) GetCurrentProcessId());
  msg[sizeof(msg) - 1] = '\0';
  if (n < 0)
    n = (int) strlen(msg);
  OutputDebugStringA(msg);
  if (noFiles)
    return;

  fsgApi();
  if (!fsgWrite || !fsgSeek)
    return;
  h = fsgOpenAppend(FSG_ERR_FILE);
  if (h == INVALID_HANDLE_VALUE) {
    const char *t = getenv("TEMP");

    if (t && *t && strlen(t) < MAX_PATH) {
      _snprintf(tmp, sizeof(tmp) - 1, "%s\\" FSG_ERR_FILE, t);
      tmp[sizeof(tmp) - 1] = '\0';
      h = fsgOpenAppend(tmp);
    }
  }
  if (h != INVALID_HANDLE_VALUE) {
    if (fsgSeek(h, 0, NULL, FILE_END) != INVALID_SET_FILE_POINTER || GetLastError() == NO_ERROR)
      fsgWrite(h, msg, (DWORD) strlen(msg), &done, NULL);
    CloseHandle(h);
  }
}

/* CPUID leaf 1's TSC bit, CPUID itself probed first by toggling EFLAGS.ID.
 * An rdtsc on a CPU without a TSC is #UD, not a wrong number. */
static int
fsgHaveTsc(void)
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
    return 0;
  __asm__ __volatile__("cpuid" : "=a"(a), "=b"(b), "=c"(c), "=d"(d) : "a"(0));
  if (a < 1)
    return 0;
  __asm__ __volatile__("cpuid" : "=a"(a), "=b"(b), "=c"(c), "=d"(d) : "a"(1));
  return (d >> 4) & 1;
}

static h5fs_u64
fsgQpcNow(void)
{
  LARGE_INTEGER v;

  if (fsgQpc && fsgQpc(&v) && v.QuadPart > 0)
    return (h5fs_u64) v.QuadPart;
  return 0;
}

/* a * b / c without overflowing 64 bits for the values used here */
static h5fs_u64
fsgMulDiv(h5fs_u64 a, h5fs_u64 b, h5fs_u64 c)
{
  if (!c)
    return 0;
  return (a / c) * b + ((a % c) * b) / c;
}

/* TSC ticks per second, measured against QPC across a short sleep; 0 when
 * there is no QPC. */
static h5fs_u64
fsgTscHz(void)
{
  LARGE_INTEGER f;
  h5fs_u64 q0, q1, t0, t1, qpf;

  if (!fsgQpc || !fsgQpf || !fsgQpf(&f) || f.QuadPart <= 0)
    return 0;
  qpf = (h5fs_u64) f.QuadPart;
  q0 = fsgQpcNow();
  t0 = _grFifoStatTsc();
  Sleep(FSG_CALIBRATE_MS);
  q1 = fsgQpcNow();
  t1 = _grFifoStatTsc();
  if (!q0 || q1 <= q0 || t1 <= t0)
    return 0;
  return fsgMulDiv(t1 - t0, qpf, q1 - q0);
}

/* the write pointer's byte offset from the FIFO's start */
static h5fs_u32
fsgOff(GrGC *gc)
{
  return (h5fs_u32) ((FxU32) gc->cmdTransportInfo.fifoPtr - (FxU32) gc->cmdTransportInfo.fifoStart);
}

/* MakeRoom calls not yet accounted go to the current frame. 1 = there were. */
static int
fsgTakeMr(h5fs_state *s)
{
  const FxU32 mr = _grFifoStatMr;

  if (mr == fsgMrSeen)
    return 0;
  h5fs_makeroom_calls(s, mr - fsgMrSeen);
  fsgMrSeen = mr;
  return 1;
}

/* ------------------------------------------------------------------------
** The hot hooks (fxcmd.h, fifo.c)
*/

/* GR_CHECK_FOR_FENCE while tracing (fenceLimit is INT_MIN, so every room
 * check comes here): Glide's fence test with the real limit - fenceDist is
 * the macro's own (fifoPtr + the write's dwords) - lastFence - then, for the
 * traced context, a session opens. The clock is read last. */
void
_grFifoStatStart(GrGC *gc, FxI32 fenceDist, const char *file, int line)
{
  h5fs_state *s;
  FxU32 flags = 0;

  if (fenceDist >= fsgFence) {
    P6FENCE;
    gc->cmdTransportInfo.lastFence = gc->cmdTransportInfo.fifoPtr;
    flags = H5FS_F_FENCE;
  }
  if (gc != _grFifoStatGC)
    return;
  s = fsgS;
  if (fsgTakeMr(s))
    flags |= H5FS_F_MAKEROOM;
  h5fs_session_open(s, h5fs_pos(s, fsgOff(gc)), h5fs_file_index(s, file), (h5fs_u32) line, flags);
  h5fs_session_stamp(s, _grFifoStatTsc());
}

/* GR_CHECK_SIZE while tracing: the open session ends. The clock is read
 * first; with no session open nothing is timed. */
void
_grFifoStatEnd(GrGC *gc)
{
  h5fs_state *s;
  h5fs_u64 now;

  if (gc != _grFifoStatGC)
    return;
  s = fsgS;
  if (!s->open) {
    h5fs_session_end(s, 0, 0);          /* counts an idle end */
    return;
  }
  now = _grFifoStatTsc();
  h5fs_session_end(s, now, h5fs_pos(s, fsgOff(gc)));
}

/* MakeRoom's poll loop ran from t0 to now (polls: its iterations). */
void
_grFifoStatRoomWait(GrGC *gc, h5fs_u64 t0, FxU32 polls, int wedge)
{
  const h5fs_u64 now = _grFifoStatTsc();

  if (gc != _grFifoStatGC)
    return;
  h5fs_makeroom_wait(fsgS, t0, now, polls, wedge);
}

/* MakeRoom's wrap, before the write pointer goes back to the start. */
void
_grFifoStatWrap(GrGC *gc, FxU32 jumpBytes)
{
  if (gc != _grFifoStatGC)
    return;
  h5fs_wrap(fsgS, fsgOff(gc) + jumpBytes);
}

/* ------------------------------------------------------------------------
** Events and frames
*/

/* A sync point begins (the caller tested H5FS_GC). Never returns 0: the
 * hook sites read 0 as "not traced". */
h5fs_u64
_grFifoStatEvBegin(void)
{
  h5fs_ev_begin(fsgS);
  return _grFifoStatTsc() | 1;
}

void
_grFifoStatEvEnd(FxU32 type, h5fs_u64 t0, FxU32 a)
{
  const h5fs_u64 now = _grFifoStatTsc();

  h5fs_ev_end(fsgS, type, t0, now, a);
}

static void fsgWriteFile(FxU32 why, int partial, h5fs_u64 now, h5fs_u64 pos, int processExit);

/* grBufferSwap's end: the swap event, then the frame ends. When that was
 * the window's last frame, the file is written now - once. readEnd: the
 * cycles from the swap's entry (t0) to the return of its swap-pending
 * throttle's last read of the card - the record's a. */
void
_grFifoStatSwapEnd(GrGC *gc, h5fs_u64 t0, h5fs_u64 readEnd)
{
  h5fs_state *s = fsgS;
  const h5fs_u64 now = _grFifoStatTsc();
  h5fs_u64 pos;

  if (gc != _grFifoStatGC) {
    h5fs_ev_end(s, H5FS_T_SWAP, t0, now, 0);    /* keep the nesting balanced */
    return;
  }
  fsgTakeMr(s);
  h5fs_ev_end(s, H5FS_T_SWAP, t0, now, h5fs_sat32(readEnd));
  pos = h5fs_pos(s, fsgOff(gc));
  if (h5fs_frame_end(s, now, pos)) {
    fsgWriteFile(H5FS_H_AT_WINDOW, 0, now, pos, 0);
    s->cur.marks |= H5FS_M_WRITE;
  }
}

/* ------------------------------------------------------------------------
** The file
*/

static int
fsgPut(void *ctx, const void *p, h5fs_u32 n)
{
  DWORD done = 0;

  if (!fsgWrite((HANDLE) ctx, p, (DWORD) n, &done, NULL))
    return 0;
  return done == n;
}

/* The whole file from offset 0. why: the H5FS_H_AT_* bit. partial: the
 * frame in progress goes out as a last H5FS_M_PARTIAL row. */
static void
fsgWriteFile(FxU32 why, int partial, h5fs_u64 now, h5fs_u64 pos, int processExit)
{
  DWORD err;

  if (fsgFile == INVALID_HANDLE_VALUE || !fsgWrite || !fsgSeek)
    return;
  fsgMeta.flags = FSG_CTRI | why;
  fsgMeta.writes++;
  if ((fsgSeek(fsgFile, 0, NULL, FILE_BEGIN) == INVALID_SET_FILE_POINTER &&
       GetLastError() != NO_ERROR) ||
      !h5fs_serialize(&fsgLive, &fsgMeta, partial, now, pos, fsgPut, (void *) fsgFile)) {
    err = GetLastError();
    fsgFail("the trace could not be written - IT IS INCOMPLETE OR LOST", err, processExit);
    return;
  }
  if (fsgEof && !fsgEof(fsgFile)) {
    fsgFail("the trace's end could not be set - IT MAY BE TORN", GetLastError(), processExit);
    return;
  }
  if (!FlushFileBuffers(fsgFile)) {
    fsgFail("the trace could not be flushed - IT MAY BE INCOMPLETE", GetLastError(), processExit);
    return;
  }
  if (why == H5FS_H_AT_WINDOW && fsgLive.window_done)
    fsgWindowSaved = 1;                 /* whole and flushed: never rewritten (see THE FILE above) */
  if (!_grFifoStatOn)
    fsgDirty = 0;                       /* a write while tracing (the window's end) is out of date at once */
}

/* ------------------------------------------------------------------------
** The trace's start, pause and end
*/

static int
fsgEnabled(void)
{
  if (fsgEnv < 0) {
    const int r = h5fs_env_path(getenv("FX_GLIDE_FIFOSTAT"), fsgPath, sizeof(fsgPath));

    fsgEnv = (r > 0);
    if (r < 0)
      fsgFail("the value is longer than MAX_PATH - NOT traced", 0, 0);
  }
  return fsgEnv;
}

/* What one session's hooks cost: a start + end pair run against a scratch
 * state (a 4-byte session recorded each time), best of 4 runs of
 * FSG_CAL_N; and one rdtsc. Glide's fence is never made here. */
static void
fsgCalibrate(GrGC *gc)
{
  h5fs_state cal;
  h5fs_rec   rec[FSG_CAL_N];
  h5fs_u64   t0, t1, best = ~(h5fs_u64) 0;
  const FxI32 fence = fsgFence;
  GrGC *const traced = _grFifoStatGC;
  int k, i;

  h5fs_init(&cal, rec, FSG_CAL_N, NULL, 0, 0, 1, 0, 0, 0);
  fsgS = &cal;
  _grFifoStatGC = gc;
  fsgFence = 0x7FFFFFFF;
  for (k = 0; k < 4; k++) {
    cal.rec_n = 0;
    cal.cur.rec_n = 0;
    t0 = _grFifoStatTsc();
    for (i = 0; i < FSG_CAL_N; i++) {
      _grFifoStatStart(gc, 0, __FILE__, __LINE__);   /* never fences: fsgFence is INT_MAX here */
      cal.lap += 4;
      _grFifoStatEnd(gc);
    }
    t1 = _grFifoStatTsc();
    if (t1 - t0 < best)
      best = t1 - t0;
  }
  fsgFence = fence;
  _grFifoStatGC = traced;
  fsgS = &fsgLive;
  fsgMeta.hook_cycles = h5fs_sat32(best / FSG_CAL_N);

  best = ~(h5fs_u64) 0;
  for (k = 0; k < 16; k++) {
    t0 = _grFifoStatTsc();
    t1 = _grFifoStatTsc();
    if (t1 - t0 < best)
      best = t1 - t0;
  }
  fsgMeta.rdtsc_cycles = h5fs_sat32(best);
}

/* The process's first traced open: the file, the buffers, the clock. 1 =
 * ready. */
static int
fsgStart(GrGC *gc)
{
  h5fs_rec   *rec;
  h5fs_frame *frm;
  h5fs_u32    first, count, recCap, frmCap, evCap;
  int         bad = 0;
  const char *exe, *p;
  DWORD       n;

#if GLIDE_SANITY_SIZE
  fsgFail("this is a debug (GLIDE_SANITY_SIZE) build: its GR_CHECK_SIZE has no session end - NOT traced",
          0, 0);
  return 0;
#endif
  fsgApi();
  if (!fsgWrite || !fsgSeek) {
    fsgFail("kernel32 has no WriteFile/SetFilePointer - NOT traced", 0, 0);
    return 0;
  }
  if (!fsgHaveTsc()) {
    fsgFail("the CPU has no time-stamp counter - NOT traced", 0, 0);
    return 0;
  }
  if (h5fs_parse_window(getenv("FX_GLIDE_FIFOSTAT_FRAMES"), &first, &count) < 0)
    fsgFail("FX_GLIDE_FIFOSTAT_FRAMES is not <first>,<count> - the default window is used", 0, 0);
  recCap = h5fs_env_clamped(getenv("FX_GLIDE_FIFOSTAT_MAX"), H5FS_DEF_RECORDS,
                            H5FS_MIN_RECORDS, H5FS_MAX_RECORDS, &bad);
  frmCap = h5fs_env_clamped(getenv("FX_GLIDE_FIFOSTAT_MAXFRAMES"), H5FS_DEF_FRAMES,
                            H5FS_MIN_FRAMES, H5FS_MAX_FRAMES, &bad);
  evCap = h5fs_env_clamped(getenv("FX_GLIDE_FIFOSTAT_EVCAP"), H5FS_DEF_EVCAP,
                           0, H5FS_MAX_EVCAP, &bad);
  if (bad)
    fsgFail("FX_GLIDE_FIFOSTAT_MAX / _MAXFRAMES / _EVCAP is not a number - its default is used",
            0, 0);

  /* created now (emptied if it exists): a path that cannot be written is
   * said before the run, not lost after it */
  fsgFile = CreateFileA(fsgPath, GENERIC_WRITE, FILE_SHARE_READ, NULL, CREATE_ALWAYS,
                        FILE_ATTRIBUTE_NORMAL, NULL);
  if (fsgFile == INVALID_HANDLE_VALUE) {
    fsgFail("the file cannot be created - NOT traced", GetLastError(), 0);
    return 0;
  }
  rec = (h5fs_rec *) malloc((size_t) recCap * H5FS_REC_BYTES);
  frm = (h5fs_frame *) malloc((size_t) frmCap * H5FS_FRAME_BYTES);
  if (!rec || !frm) {
    free(rec);
    free(frm);
    CloseHandle(fsgFile);
    fsgFile = INVALID_HANDLE_VALUE;
    fsgFail("the trace buffers cannot be allocated (lower FX_GLIDE_FIFOSTAT_MAX) - NOT traced", 0, 0);
    return 0;
  }

  memset(&fsgMeta, 0, sizeof(fsgMeta));
  fsgMeta.build = FSG_BUILD;
  fsgMeta.pid = (h5fs_u32) GetCurrentProcessId();
  n = GetModuleFileNameA(NULL, fsgExe, sizeof(fsgExe) - 1);
  fsgExe[(n < sizeof(fsgExe)) ? n : sizeof(fsgExe) - 1] = '\0';
  for (exe = p = fsgExe; *p; p++)
    if (*p == '\\' || *p == '/' || *p == ':')
      exe = p + 1;
  fsgMeta.exe = exe;
  fsgMeta.tsc_hz = fsgTscHz();
  fsgFence = _GlideRoot.environment.fenceLimit;
  fsgMeta.fence_limit = (h5fs_u32) fsgFence;

  fsgCalibrate(gc);
  h5fs_init(&fsgLive, rec, recCap, frm, frmCap, first, count, evCap, _grFifoStatTsc(), fsgOff(gc));
  fsgStarted = 1;
  return 1;
}

/* grSstWinOpenExt, after a successful fullscreen open: the trace starts,
 * or resumes. */
void
_grFifoStatOpen(GrGC *gc)
{
  h5fs_u64 now;

  if (!gc || gc->windowed || !fsgEnabled())
    return;
  if (_grFifoStatOn)
    return;                             /* another context is traced */
#if GLIDE_SHADOWFIFO /* [retro3dfx SHADOWFIFO] the shadow holds the fence limit: one or the other, never both */
  if (gc->sf.on) { /* [retro3dfx SHADOWFIFO] */
    fsgFail("FX_GLIDE_SHADOWFIFO armed this context (it holds the fence limit) - NOT traced", 0, 0); /* [retro3dfx SHADOWFIFO] */
    return; /* [retro3dfx SHADOWFIFO] */
  } /* [retro3dfx SHADOWFIFO] */
#endif /* [retro3dfx SHADOWFIFO] */
  if (!fsgStarted) {
    if (!fsgStart(gc)) {
      fsgEnv = 0;                       /* said in fifostat.err; off for this process */
      return;
    }
  } else {
    h5fs_rebase(&fsgLive, fsgPausePos, fsgOff(gc));
  }
  fsgMeta.opens++;
  fsgMeta.fifo_bytes = gc->cmdTransportInfo.fifoSize;
  fsgMeta.chips = gc->chipCount;
  fsgMeta.width = gc->state.screen_width;
  fsgMeta.height = gc->state.screen_height;
  fsgMeta.bpp = (h5fs_u32) gc->grPixelSize * 8;
  fsgMeta.aa = (h5fs_u32) gc->grPixelSample;

  fsgMrSeen = _grFifoStatMr;
  now = _grFifoStatTsc();
  h5fs_mark(&fsgLive, H5FS_T_OPEN, now);
  fsgDirty = 1;

  /* every room check now takes GR_CHECK_FOR_FENCE's branch */
  fsgFence = _GlideRoot.environment.fenceLimit;
  _GlideRoot.environment.fenceLimit = (FxI32) 0x80000000;
  _grFifoStatGC = gc;
  _grFifoStatOn = 1;
}

/* The trace pauses: Glide's fence limit back, the session still open closed
 * (NOEND), the stream position kept for a later open. */
static void
fsgPause(GrGC *gc, h5fs_u64 now)
{
  h5fs_state *s = &fsgLive;
  const h5fs_u64 pos = h5fs_pos(s, fsgOff(gc));

  _grFifoStatOn = 0;
  _grFifoStatGC = NULL;
  _GlideRoot.environment.fenceLimit = fsgFence;
  fsgTakeMr(s);
  if (s->open)
    h5fs_close(s, now, pos, 1);
  fsgPauseT = now;
  fsgPausePos = pos;
}

/* grSstWinClose (reopen 0) - the file is written - and the start of
 * grSstWinOpenExt for a context that is traced (reopen 1). gc is only
 * compared unless it is the one traced. */
void
_grFifoStatClose(GrGC *gc, int reopen)
{
  h5fs_u64 now;

  if (!_grFifoStatOn || !gc || gc != _grFifoStatGC)
    return;
  now = _grFifoStatTsc();
  h5fs_mark(&fsgLive, H5FS_T_CLOSE, now);
  fsgPause(gc, now);
  if (!reopen && !fsgWindowSaved)
    fsgWriteFile(H5FS_H_AT_CLOSE, 1, fsgPauseT, fsgPausePos, 0);
}

/* DllMain DLL_PROCESS_DETACH, before grGlideShutdown. processExit:
 * lpReserved was set - other threads are gone; a failure is said through
 * the debugger output only. */
void
_grFifoStatDetach(int processExit)
{
  if (!fsgStarted || fsgFile == INVALID_HANDLE_VALUE)
    return;
  if (_grFifoStatOn && _grFifoStatGC)
    fsgPause(_grFifoStatGC, _grFifoStatTsc());
  if (!fsgWindowSaved && (fsgDirty || fsgMeta.writes == 0))
    fsgWriteFile(H5FS_H_AT_DETACH, 1, fsgPauseT, fsgPausePos, processExit);
  CloseHandle(fsgFile);
  fsgFile = INVALID_HANDLE_VALUE;
}

#endif /* GLIDE_FIFOSTAT */
