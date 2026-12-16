/*
** THIS SOFTWARE IS SUBJECT TO COPYRIGHT PROTECTION AND IS OFFERED ONLY
** PURSUANT TO THE 3DFX GLIDE GENERAL PUBLIC LICENSE. THERE IS NO RIGHT
** TO USE THE GLIDE TRADEMARK WITHOUT PRIOR WRITTEN PERMISSION OF 3DFX
** INTERACTIVE, INC. A COPY OF THIS LICENSE MAY BE OBTAINED FROM THE
** DISTRIBUTOR OR BY CONTACTING 3DFX INTERACTIVE INC(info@3dfx.com).
** THIS PROGRAM IS PROVIDED "AS IS" WITHOUT WARRANTY OF ANY KIND, EITHER
** EXPRESSED OR IMPLIED. SEE THE 3DFX GLIDE GENERAL PUBLIC LICENSE FOR A
** FULL TEXT OF THE NON-WARRANTY PROVISIONS.
**
** hwcaaf.c - [retro3dfx AAF] the hardware half of the anti-aliasing resolve
** filters (FX_GLIDE_AA_FILTER = qx_sharp / qx_smooth, FX_GLIDE_AA_LOD_BIAS,
** FX_GLIDE_AA8_ROOKS). The decisions - which chips, which jitter, which words -
** are h5aafilter.h's pure functions; this file reads the switches, checks the
** chips, writes the scalers, reads them back, rolls back, restores, and logs
** every value it wrote and read.
**
** The scaler programming is a port of Quincunx 1.1 (GPL Glide patch for the
** Voodoo5 5500, github.com/mikepedo/Quincunx-Anti-Aliasing-for-3dfx-Voodoo5-5500
** @ 13d24aa, hwcQuincunxApply / hwcQuincunxRestore), generalised from "the
** slave" to the FEEDER chips of the 4-chip V5 6000 (research doom3-v5/r08,
** section 12.1 - Glide owns the jitter and, in this first stage, the scaler).
** Where it departs from Quincunx 1.1 it says so:
**   - nothing here writes geometry: a feeder that does not already scan out
**     the master's picture (vcr-kmd copies it at the SLI/AA enable) is
**     refused, not "fixed";
**   - the video processor is not pulsed by default: only the scaler bits,
**     the DDA steps and the start phases change, the registers Glide itself
**     writes live on the master in hwcInitVideo (FX_GLIDE_AA_FILTER_PULSE=1
**     gives Quincunx 1.1's off/on pulse back);
**   - vidPixelBufThold is left as the kernel wrote it (0x10410 on vcr-kmd)
**     unless FX_GLIDE_AA_FILTER_THOLD asks (r08 12.2: an A/B, not a default);
**   - the restore writes back only what the filter changed - the scaler bits
**     of vidProcCfg and the phase bits of vidOverlayDudxOffsetSrcWidth - over
**     the register's current contents;
**   - grDisable(GR_AA_MULTI_SAMPLE) takes the filter off, grEnable puts it
**     back, at the next buffer swap (Quincunx 1.2's roadmap item 1).
**
** Why a missed restore (a killed process, a lost context, a board that never
** went idle) is not left on screen: vcr-kmd's every SLI/AA enable re-copies
** vidProcCfg, vidOverlayDudx, vidOverlayDudxOffsetSrcWidth and vidMaxRGBDelta
** from the master into every slave and sets vidPixelBufThold (copy_video,
** miniport/vcrmp_sli.c), and its disable turns the slaves' video processors
** off (sli_disable_video). vidOverlayDvdy/DvdyOffset survive, and only matter
** with vertical scaling on, which that same copy of vidProcCfg turns off.
*/
#include <stddef.h>
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <stdarg.h>

#include <3dfx.h>
#include <glide.h>

#ifdef HWC_EXT_INIT
#include "hwcext.h"
#else
#include <fxpci.h>
#endif
#include <h3cinit.h>
#include <minihwc.h>
#include "hwcio.h"

#ifdef __WIN32__
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#endif

#include "h5aafilter.h"
#include "hwcaaf.h"

/* h5aafilter.h restates the register fields it decides on; they must be
 * h3defs.h's, bit for bit */
#define AAF_SAME(name, a, b) typedef char name[((unsigned long) (a) == (unsigned long) (b)) ? 1 : -1]
AAF_SAME(aafChkEn,     H5AAF_VPC_VIDEO_PROCESSOR_EN, SST_VIDEO_PROCESSOR_EN);
AAF_SAME(aafChkStereo, H5AAF_VPC_STEREO_EN,          SST_OVERLAY_STEREO_EN);
AAF_SAME(aafChkIntl,   H5AAF_VPC_INTERLACED_EN,      SST_INTERLACED_EN);
AAF_SAME(aafChkHalf,   H5AAF_VPC_HALF_MODE,          SST_HALF_MODE);
AAF_SAME(aafChkChroma, H5AAF_VPC_CHROMA_EN,          SST_CHROMA_EN);
AAF_SAME(aafChkOvl,    H5AAF_VPC_OVERLAY_EN,         SST_OVERLAY_EN);
AAF_SAME(aafChkHs,     H5AAF_VPC_HSCALE_EN,          SST_OVERLAY_HORIZ_SCALE_EN);
AAF_SAME(aafChkVs,     H5AAF_VPC_VSCALE_EN,          SST_OVERLAY_VERT_SCALE_EN);
AAF_SAME(aafChkFm,     H5AAF_VPC_FILTER_MASK,        SST_OVERLAY_FILTER_MODE);
AAF_SAME(aafChkFs,     H5AAF_VPC_FILTER_SHIFT,       SST_OVERLAY_FILTER_MODE_SHIFT);
AAF_SAME(aafChkBil,    H5AAF_FILTER_BILINEAR << H5AAF_VPC_FILTER_SHIFT, SST_OVERLAY_FILTER_BILINEAR);
AAF_SAME(aafChkPf,     H5AAF_VPC_PIXFMT_MASK,        SST_OVERLAY_PIXEL_FORMAT);
AAF_SAME(aafChkTiled,  H5AAF_VPC_OVERLAY_TILED,      SST_OVERLAY_TILED_EN);
AAF_SAME(aafCh2x,      H5AAF_VPC_2X_MODE,            SST_VIDEO_2X_MODE_EN);
AAF_SAME(aafChkD,      H5AAF_DELTA,                  SST_OVERLAY_DELTA);
AAF_SAME(aafChkDo,     H5AAF_DELTA_OFFSET,           SST_OVERLAY_DELTA_OFFSET);
AAF_SAME(aafChkAaEn,   H5AAF_AACTRL_AA_ENABLE,       SST_AA_CONTROL_AA_ENABLE);
AAF_SAME(aafChkAaDf,   H5AAF_AACTRL_DISABLE_FIRST,   SST_AA_CONTROL_AA_DISABLE_FIRST);

/* What this build implements, for the 3dfx Control Panel (retro-agent
 * scripts/3dfx/3dfxctl): the Glide twin of the ICD's fxcaps.h, format 1.
 *   RETRO3DFX_CAPS 1                     this Glide declares capabilities
 *   RETRO3DFX_CAP:<VARIABLE>=<value>     this build implements <value>
 *   RETRO3DFX_CAP:<VARIABLE>=*           any value of the documented type
 *   RETRO3DFX_DEFAULT:<VARIABLE>=<value> what this build does when it is absent
 * The panel takes a marker only as a WHOLE C string - a NUL before it, a NUL
 * after it - of [A-Za-z0-9_.:=*+- ]. Separate literals are not enough: the
 * linker put one straight after h5aafilter.h's tables (a 0xff before it, so
 * it was invisible), which is why the markers are ONE blob that starts with a
 * NUL and separates every marker with one. `used` keeps it in the image; the
 * AA log prints it once per process. No other literal of this Glide starts
 * with these prefixes. */
static const char hwcAafCaps[]
#ifdef __GNUC__
  __attribute__((used))
#endif
  =
  "\0RETRO3DFX_CAPS 1"
  "\0RETRO3DFX_CAP:FX_GLIDE_AA_FILTER=stock"
  "\0RETRO3DFX_CAP:FX_GLIDE_AA_FILTER=qx_sharp"
  "\0RETRO3DFX_CAP:FX_GLIDE_AA_FILTER=qx_smooth"
  "\0RETRO3DFX_DEFAULT:FX_GLIDE_AA_FILTER=stock"
  "\0RETRO3DFX_CAP:FX_GLIDE_AA_LOD_BIAS=0"
  "\0RETRO3DFX_CAP:FX_GLIDE_AA_LOD_BIAS=auto"
  "\0RETRO3DFX_CAP:FX_GLIDE_AA_LOD_BIAS=-0.25"
  "\0RETRO3DFX_CAP:FX_GLIDE_AA_LOD_BIAS=-0.5"
  "\0RETRO3DFX_CAP:FX_GLIDE_AA_LOD_BIAS=-0.75"
  "\0RETRO3DFX_CAP:FX_GLIDE_AA_LOD_BIAS=-1.0"
  "\0RETRO3DFX_CAP:FX_GLIDE_AA_LOD_BIAS=-1.5"
  "\0RETRO3DFX_CAP:FX_GLIDE_AA_LOD_BIAS=-2.0"
  "\0RETRO3DFX_CAP:FX_GLIDE_AA_LOD_BIAS=*"
  "\0RETRO3DFX_DEFAULT:FX_GLIDE_AA_LOD_BIAS=0"
  "\0RETRO3DFX_CAP:FX_GLIDE_AA8_ROOKS=0"
  "\0RETRO3DFX_CAP:FX_GLIDE_AA8_ROOKS=1"
  "\0RETRO3DFX_DEFAULT:FX_GLIDE_AA8_ROOKS=0"
  "\0";                              /* + the literal's own NUL: the blob ends in two */

FxU32 hwcAafOn;

/* the switches as read once (hwcAafEnv) */
#define AAF_RAW 48
static char aafRawFilter[AAF_RAW], aafRawLod[AAF_RAW], aafRawRooks[AAF_RAW];
static int  aafFilter, aafFilterKnown, aafLodMode, aafLodKnown, aafRooks, aafRooksKnown;
static long aafLodNumber;
static char aafLogPath[260];       /* FX_GLIDE_AA_LOG, "" = no file */
static char aafMapPath[260];       /* RETRO_GLIDE_MAPLOG as the process started, "" = none */
static unsigned long aafLogLines;
static int  aafCapsLogged;
#define AAF_LOG_MAX_LINES 4000UL   /* per process: a game that reopens forever cannot fill the disk */
AAF_SAME(aafChkMax, AAF_LOG_MAX_LINES, 4000UL);   /* the "stop" line below says 4000 */

/* a copy of a hwcGetenv answer (it lives in one static buffer); "" = unset */
static void
aafCopy(char *dst, unsigned long size, const char *src)
{
  unsigned long i = 0;
  if (src)
    for (; src[i] && i + 1 < size; i++)
      dst[i] = src[i];
  dst[i] = '\0';
}

static const char *
aafShown(const char *raw)
{
  return h5AafUnset(raw) ? "(unset)" : raw;
}

/* two Windows paths that name one file (case does not count) */
static int
aafSamePath(const char *a, const char *b)
{
  for (; *a && *b; a++, b++) {
    char x = *a, y = *b;
    if (x >= 'A' && x <= 'Z') x = (char) (x - 'A' + 'a');
    if (y >= 'A' && y <= 'Z') y = (char) (y - 'A' + 'a');
    if (x == '/') x = '\\';
    if (y == '/') y = '\\';
    if (x != y)
      return 0;
  }
  return *a == *b;
}

/* ---- the log: C:\glideaa.log (FX_GLIDE_AA_LOG) and RETRO_GLIDE_MAPLOG ----------
 * hwcRestoreVideo - and with it the close's lines - also runs at
 * DLL_PROCESS_DETACH (grGlideShutdown), under the loader lock and after
 * ExitProcess has killed every other thread wherever it stood. A C runtime
 * fopen there waits forever on a stream-table lock a killed thread held, and
 * the game hangs at exit with SLI/AA still programmed. So the log takes no C
 * runtime lock after the open: both files are opened by hwcAafOpen (never at
 * process exit - nothing is created then) and written with WriteFile on those
 * handles; RETRO_GLIDE_MAPLOG is read once, at init; a line is formatted with
 * msvcrt's _vsnprintf into a stack buffer (no lock, no heap). WriteFile,
 * SetFilePointer and _vsnprintf are resolved through GetProcAddress, so the
 * DLL imports nothing it did not import before (CreateFileA, FlushFileBuffers,
 * GetLastError, OutputDebugStringA were imported already).
 *
 * A register-write step (aafTraceStep: before and after each chip's writes,
 * at the open, the close and the first H5AAF_TOGGLES_LOGGED toggles) is also
 * a line here, pushed to the disk with FlushFileBuffers before the writes it
 * names: after a hard freeze the log's last line names the chip that was
 * being written, with or without FX_GLIDE_TRACE. */
#ifdef __WIN32__
typedef int   (__cdecl *aafVsnProc)(char *, size_t, const char *, va_list);
typedef BOOL  (WINAPI *aafWriteProc)(HANDLE, LPCVOID, DWORD, LPDWORD, LPOVERLAPPED);
typedef DWORD (WINAPI *aafSeekProc)(HANDLE, LONG, PLONG, DWORD);
static int          aafApiDone;
static aafVsnProc   aafVsn;
static aafWriteProc aafWrite;
static aafSeekProc  aafSeek;
static HANDLE       aafLogH = INVALID_HANDLE_VALUE, aafMapH = INVALID_HANDLE_VALUE;
static int          aafLogSaid;            /* a file that could not be opened was reported */

/* the entry points Glide does not import, resolved once (at an open) */
static void
aafApi(void)
{
  HMODULE m;
  if (aafApiDone)
    return;
  aafApiDone = 1;
  if ((m = GetModuleHandleA("kernel32.dll")) != NULL) {
    aafWrite = (aafWriteProc) GetProcAddress(m, "WriteFile");
    aafSeek = (aafSeekProc) GetProcAddress(m, "SetFilePointer");
  }
  if ((m = GetModuleHandleA("msvcrt.dll")) != NULL)
    aafVsn = (aafVsnProc) GetProcAddress(m, "_vsnprintf");
  if (!aafWrite || !aafSeek || !aafVsn)
    OutputDebugStringA("glide3x h5 AAF: WriteFile/SetFilePointer/_vsnprintf not found - "
                       "NO C:\\glideaa.log and no RETRO_GLIDE_MAPLOG lines this process\n");
}

static HANDLE
aafOpenAppend(const char *path)
{
  return CreateFileA(path, GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_ALWAYS,
                     FILE_ATTRIBUTE_NORMAL, NULL);
}

/* n bytes at the end of h; flush = pushed to the disk before returning */
static void
aafPut(HANDLE h, const char *p, DWORD n, int flush)
{
  DWORD done = 0;
  if (h == INVALID_HANDLE_VALUE || !aafWrite || !aafSeek)
    return;
  if (aafSeek(h, 0, NULL, FILE_END) == INVALID_SET_FILE_POINTER && GetLastError() != NO_ERROR)
    return;
  if (aafWrite(h, p, n, &done, NULL) && flush)
    FlushFileBuffers(h);
}

/* the files, opened at an open (hwcAafOpen) - a failure is said once, on the
 * debugger output and in the other file */
static void
aafLogFiles(void)
{
  char msg[400];
  DWORD err = 0;
  aafApi();
  if (aafMapH == INVALID_HANDLE_VALUE && aafMapPath[0])
    aafMapH = aafOpenAppend(aafMapPath);
  if (aafLogH == INVALID_HANDLE_VALUE && aafLogPath[0]) {
    aafLogH = aafOpenAppend(aafLogPath);
    if (aafLogH == INVALID_HANDLE_VALUE)
      err = GetLastError();
  }
  if (err && !aafLogSaid) {
    aafLogSaid = 1;
    _snprintf(msg, sizeof msg, "aaf: glide3x h5 AAF: cannot open %s (error %lu) - the AA filter "
              "lines go to RETRO_GLIDE_MAPLOG only%s\r\n", aafLogPath, (unsigned long) err,
              aafMapH == INVALID_HANDLE_VALUE ? ", and it is not set: NO LOG" : "");
    msg[sizeof msg - 1] = '\0';
    OutputDebugStringA(msg + 5);
    aafPut(aafMapH, msg, (DWORD) strlen(msg), 0);
  }
}

/* one line: "<time> pid=<n> <text>" to the AA log, "aaf: <text>" to the maplog */
static void
aafEmit(int flush, const char *fmt, va_list ap)
{
  char line[1024];
  SYSTEMTIME st;
  size_t pre, n;
  if (!aafVsn)
    return;
  GetLocalTime(&st);
  _snprintf(line, sizeof line, "%04u-%02u-%02u %02u:%02u:%02u.%03u pid=%lu ", (unsigned) st.wYear,
            (unsigned) st.wMonth, (unsigned) st.wDay, (unsigned) st.wHour, (unsigned) st.wMinute,
            (unsigned) st.wSecond, (unsigned) st.wMilliseconds,
            (unsigned long) GetCurrentProcessId());
  line[sizeof line - 1] = '\0';
  pre = strlen(line);
  aafVsn(line + pre, sizeof line - pre - 3, fmt, ap);     /* -1 and no NUL when cut short */
  line[sizeof line - 3] = '\0';
  n = strlen(line);
  line[n++] = '\r';
  line[n++] = '\n';
  aafPut(aafLogH, line, (DWORD) n, flush);
  if (aafMapH != INVALID_HANDLE_VALUE) {
    aafPut(aafMapH, "aaf: ", 5, 0);
    aafPut(aafMapH, line + pre, (DWORD) (n - pre), flush && aafLogH == INVALID_HANDLE_VALUE);
  }
}
#endif /* __WIN32__ */

/* One line, to C:\glideaa.log (FX_GLIDE_AA_LOG) and - as Glide's other opt-in
 * lines go (minihwc.c hwcLogLine) - to RETRO_GLIDE_MAPLOG when that was set
 * in the process environment, prefixed "aaf: " (the bench's all-ours titles
 * set it and keep its tail with a failed cell). */
static void
aafLogV(int flush, const char *fmt, va_list ap)
{
  if (!hwcAafOn || aafLogLines > AAF_LOG_MAX_LINES)
    return;
#ifdef __WIN32__
  if (++aafLogLines > AAF_LOG_MAX_LINES) {
    static const char stop[] = "glideaa: 4000 lines this process - the log stops here\r\n";
    aafPut(aafLogH, stop, (DWORD) (sizeof stop - 1), 0);
    return;
  }
  aafEmit(flush, fmt, ap);
#else
  (void) flush;
  (void) fmt;
  (void) ap;
#endif
}

void
hwcAafLog(const char *fmt, ...)
{
  va_list ap;
  va_start(ap, fmt);
  aafLogV(0, fmt, ap);
  va_end(ap);
}

/* a line pushed to the disk before the caller touches the hardware */
static void
aafLogFlushed(const char *fmt, ...)
{
  va_list ap;
  va_start(ap, fmt);
  aafLogV(1, fmt, ap);
  va_end(ap);
}

void
hwcAafEnv(void)
{
  char logRaw[sizeof aafLogPath];

  aafCopy(aafRawFilter, sizeof aafRawFilter, hwcGetenv("FX_GLIDE_AA_FILTER"));
  aafCopy(aafRawLod, sizeof aafRawLod, hwcGetenv("FX_GLIDE_AA_LOD_BIAS"));
  aafCopy(aafRawRooks, sizeof aafRawRooks, hwcGetenv("FX_GLIDE_AA8_ROOKS"));
  aafFilter = h5AafFilterParse(aafRawFilter, &aafFilterKnown);
  aafLodMode = h5AafLodParse(aafRawLod, &aafLodKnown, &aafLodNumber);
  aafRooks = h5AafOnOff(aafRawRooks, 0, &aafRooksKnown);
  /* set at all - known or not: an unknown word is logged, never ignored silently */
  hwcAafOn = (!h5AafUnset(aafRawFilter) || !h5AafUnset(aafRawLod) || !h5AafUnset(aafRawRooks))
             ? 1 : 0;
  aafLogPath[0] = '\0';
  aafMapPath[0] = '\0';
  if (!hwcAafOn)
    return;
  /* FX_GLIDE_AA_LOG: unset = C:\glideaa.log (written only because one of the
   * switches above asked for an AA quality feature); 0/off = no file */
  aafCopy(logRaw, sizeof logRaw, hwcGetenv("FX_GLIDE_AA_LOG"));
  if (h5AafUnset(logRaw))
    aafCopy(aafLogPath, sizeof aafLogPath, "C:\\glideaa.log");
  else if (!h5AafOffWord(logRaw))
    aafCopy(aafLogPath, sizeof aafLogPath, logRaw);
  /* RETRO_GLIDE_MAPLOG: the process environment only, as minihwc.c reads it -
   * read HERE, once: never a getenv (a C runtime lock) at process exit */
  aafCopy(aafMapPath, sizeof aafMapPath, getenv("RETRO_GLIDE_MAPLOG"));
  if (h5AafUnset(aafMapPath) || aafSamePath(aafMapPath, aafLogPath))
    aafMapPath[0] = '\0';          /* never the same file twice */
}

/* HKLM\SYSTEM\CurrentControlSet\Services\vcrmp\Diag\AaFilter (REG_DWORD):
 * returns 1 and *val when present */
static int
aafDiagAaFilter(unsigned long *val)
{
#ifdef __WIN32__
  HKEY h;
  DWORD type = 0, v = 0, sz = sizeof(v);
  int present = 0;
  if (RegOpenKeyA(HKEY_LOCAL_MACHINE, "SYSTEM\\CurrentControlSet\\Services\\vcrmp\\Diag", &h) ==
      ERROR_SUCCESS) {
    if (RegQueryValueExA(h, "AaFilter", NULL, &type, (LPBYTE) &v, &sz) == ERROR_SUCCESS &&
        type == REG_DWORD && sz == sizeof(v)) {
      present = 1;
      *val = (unsigned long) v;
    }
    RegCloseKey(h);
  }
  return present;
#else
  (void) val;
  return 0;
#endif
}

/* ---- the chips: the accessor h5aafilter.h's sequence runs over --------------- */

typedef struct {
  FxU32      decided;           /* hwcAafOpen ran for the open in progress */
  FxU32      jitter;            /* st.lay's jitter row is this open's */
  h5AafState st;
} aafBoard;

static aafBoard aafB[HWC_MAX_BOARDS];

static aafBoard *
aafBoardOf(hwcBoardInfo *b)
{
  return (b && b->boardNum < HWC_MAX_BOARDS) ? &aafB[b->boardNum] : NULL;
}

/* chip 0 = the master's register page, chip c = slave c's (slaveIOBase[c - 1],
 * the page HWCEXT_GET_SLAVE_REGS mapped - the one the "pig" loop in
 * hwcInitVideo reads lfbMemoryConfig through) */
static SstIORegs *
aafIo(hwcBoardInfo *b, unsigned long chip)
{
  return (SstIORegs *) (chip ? b->regInfo.slaveIOBase[chip - 1] : b->regInfo.ioMemBase);
}

static unsigned long
aafRd(void *ctx, unsigned long chip, int reg)
{
  SstIORegs *io = aafIo((hwcBoardInfo *) ctx, chip);
  switch (reg) {
  case H5AAF_R_PROCCFG: return io->vidProcCfg;
  case H5AAF_R_SIZE:    return io->vidScreenSize;
  case H5AAF_R_START:   return io->vidOverlayStartCoords;
  case H5AAF_R_END:     return io->vidOverlayEndScreenCoord;
  case H5AAF_R_STRIDE:  return io->vidDesktopOverlayStride;
  case H5AAF_R_DUDXOFS: return io->vidOverlayDudxOffsetSrcWidth;
  case H5AAF_R_DUDX:    return io->vidOverlayDudx;
  case H5AAF_R_DVDY:    return io->vidOverlayDvdy;
  case H5AAF_R_DVDYOFS: return io->vidOverlayDvdyOffset;
  case H5AAF_R_THOLD:   return io->vidPixelBufThold;
  }
  return 0;
}

/* the scaler's five registers and the threshold - the only ones the sequence
 * writes; there is no case for a geometry register */
static void
aafWr(void *ctx, unsigned long chip, int reg, unsigned long v)
{
  SstIORegs *io = aafIo((hwcBoardInfo *) ctx, chip);
  switch (reg) {
  case H5AAF_R_PROCCFG: io->vidProcCfg = v; break;
  case H5AAF_R_DUDXOFS: io->vidOverlayDudxOffsetSrcWidth = v; break;
  case H5AAF_R_DUDX:    io->vidOverlayDudx = v; break;
  case H5AAF_R_DVDY:    io->vidOverlayDvdy = v; break;
  case H5AAF_R_DVDYOFS: io->vidOverlayDvdyOffset = v; break;
  case H5AAF_R_THOLD:   io->vidPixelBufThold = v; break;
  default:              break;
  }
}

static void
aafLogLine(void *ctx, const char *line)
{
  (void) ctx;
  hwcAafLog("%s", line);
}

/* Before and after each chip's register writes (h5aafilter.h passes this only
 * for the open, the close and the first H5AAF_TOGGLES_LOGGED toggles): a line
 * in the AA log pushed to the disk, and the [retro3dfx AA-TRACE] step when
 * FX_GLIDE_TRACE is on - so a freeze in the writes is attributable either way */
static void
aafTraceStep(void *ctx, const char *step, unsigned long chip, unsigned long val)
{
  (void) ctx;
  aafLogFlushed("step: %s chip=%lu val=%08lx", step, chip, val);
  hwcTrace(step, (FxU32) chip, (FxU32) val);
}

static h5AafIo
aafIoOf(hwcBoardInfo *b)
{
  h5AafIo io;
  io.ctx = b;
  io.rd = aafRd;
  io.wr = aafWr;
  io.log = aafLogLine;
  io.trace = aafTraceStep;
  return io;
}

static void
aafLogCapsOnce(void)
{
  char caps[1024];
  unsigned long used = 0, n, i;
  if (aafCapsLogged)
    return;
  aafCapsLogged = 1;
  caps[0] = '\0';
  /* the blob: a NUL, then NUL-separated markers, ended by an empty one */
  for (i = 1; i < sizeof hwcAafCaps && hwcAafCaps[i]; i += n + 1) {
    n = (unsigned long) strlen(hwcAafCaps + i);
    if (used + n + 2 >= sizeof caps)
      break;
    if (used)
      caps[used++] = ' ';
    memcpy(caps + used, hwcAafCaps + i, n + 1);
    used += n;
  }
  hwcAafLog("caps: %s", caps);
}

/* the diagnostics, read only once a filter is about to be written */
static void
aafDiagnostics(h5AafState *st)
{
  char raw[AAF_RAW];
  unsigned long v;
  int known;

  aafCopy(raw, sizeof raw, hwcGetenv("FX_GLIDE_AA_FILTER_MODE"));
  st->filterMode = h5AafFilterModeParse(raw, &known);
  if (!known)
    hwcAafLog("open: FX_GLIDE_AA_FILTER_MODE=%s unknown - bilinear", raw);
  aafCopy(raw, sizeof raw, hwcGetenv("FX_GLIDE_AA_FILTER_PULSE"));
  st->pulse = (unsigned long) h5AafOnOff(raw, 0, &known);
  if (!known)
    hwcAafLog("open: FX_GLIDE_AA_FILTER_PULSE=%s unknown - off", raw);
  aafCopy(raw, sizeof raw, hwcGetenv("FX_GLIDE_AA_FILTER_THOLD"));
  st->tholdWant = h5AafTholdParse(raw, &known);
  if (!known)
    hwcAafLog("open: FX_GLIDE_AA_FILTER_THOLD=%s unknown - left as the kernel wrote it", raw);
  st->phaseX = st->phaseY = -1;
  aafCopy(raw, sizeof raw, hwcGetenv("FX_GLIDE_AA_FILTER_PHASE_X"));
  if (!h5AafUnset(raw)) {
    if (h5AafUnsigned(raw, &v))
      st->phaseX = (long) (v & H5AAF_DELTA_OFFSET);
    else
      hwcAafLog("open: FX_GLIDE_AA_FILTER_PHASE_X=%s unknown - 0x40000 + width/2", raw);
  }
  aafCopy(raw, sizeof raw, hwcGetenv("FX_GLIDE_AA_FILTER_PHASE_Y"));
  if (!h5AafUnset(raw)) {
    if (h5AafUnsigned(raw, &v))
      st->phaseY = (long) (v & H5AAF_DELTA_OFFSET);
    else
      hwcAafLog("open: FX_GLIDE_AA_FILTER_PHASE_Y=%s unknown - 0x40000 + height/2", raw);
  }
}

FxU32
hwcAafOpen(hwcBoardInfo *b, FxU32 chips, FxU32 pixelSample, FxU32 sliCount,
           FxU32 samplesPerChip, FxU32 lowerLeft, FxU32 taaArmed, hwcAafOpenT *out)
{
  aafBoard *s = aafBoardOf(b);
  h5AafState *st;
  h5AafIo io;
  unsigned long diag = 1, analog, i, mapped;
  int diagPresent;
  char buf[200], why[200];
  const char *w;

  memset(out, 0, sizeof(*out));
  if (!hwcAafOn || !s)
    return 0;
#ifdef __WIN32__
  aafLogFiles();                /* here, never at process exit */
#endif
  aafLogCapsOnce();
  if (s->decided)
    /* an open of this board that never closed: the SLI/AA enable of THIS open
     * has re-copied the video registers, so those saved values are stale */
    hwcAafLog("open: board %lu still held the state of an open that never closed - dropped, "
              "nothing written back", (unsigned long) b->boardNum);
  memset(s, 0, sizeof(*s));
  s->decided = 1;
  st = &s->st;
  st->xRes = b->vidInfo.xRes;
  st->yRes = b->vidInfo.yRes;
  io = aafIoOf(b);
  analog = b->h3analogSli ? 1 : 0;
  diagPresent = aafDiagAaFilter(&diag);
  hwcTrace("aafilter: open (reg=filter<<8|rooks<<4|kill val=lod mode<<8|lod quarters&0xff)",
           ((FxU32) aafFilter << 8) | ((FxU32) aafRooks << 4) |
           (h5AafKilled(diagPresent, diag) ? 1u : 0u),
           ((FxU32) aafLodMode << 8) | ((FxU32) aafLodNumber & 0xffu));

  hwcAafLog("open: FX_GLIDE_AA_FILTER=%s%s FX_GLIDE_AA_LOD_BIAS=%s%s FX_GLIDE_AA8_ROOKS=%s%s "
            "Diag\\AaFilter=%s%lu | board %lu: %lu chips (board %lu), %lu samples, SLI %lu, "
            "%lu sample(s)/chip, analog %lu, %lux%lu, origin %s",
            aafShown(aafRawFilter), aafFilterKnown ? "" : " [unknown word: stock merge]",
            aafShown(aafRawLod), aafLodKnown ? "" : " [unknown value: no bias]",
            aafShown(aafRawRooks), aafRooksKnown ? "" : " [unknown value: off]",
            diagPresent ? "" : "(absent)", diagPresent ? diag : 0UL,
            (unsigned long) b->boardNum, (unsigned long) chips,
            (unsigned long) b->pciInfo.numChips, (unsigned long) pixelSample,
            (unsigned long) sliCount, (unsigned long) samplesPerChip, analog, st->xRes, st->yRes,
            lowerLeft ? "lower-left" : "upper-left");

  if (h5AafKilled(diagPresent, diag)) {
    hwcAafLog("open: REFUSED - Diag\\AaFilter = 0 (the kill switch): no scaler write, stock jitter");
    goto lod;
  }
  if (taaArmed) {
    hwcAafLog("open: REFUSED - temporal AA is armed (FX_GLIDE_TAA_TOGGLE_KEY): it alternates "
              "the jitter rows every swap");
    goto lod;
  }
  if (chips != b->pciInfo.numChips) {
    hwcAafLog("open: REFUSED - Glide renders on %lu of the board's %lu chips",
              (unsigned long) chips, (unsigned long) b->pciInfo.numChips);
    goto lod;
  }

  if (aafFilter != H5AAF_STOCK) {
    if (!h5AaFilterLayout(chips, pixelSample, sliCount, samplesPerChip, analog, aafFilter,
                          lowerLeft ? 1 : 0, &st->lay)) {
      hwcAafLog("open: %s REFUSED - %s; the stock merge stays",
                aafFilter == H5AAF_QX_SHARP ? "qx_sharp" : "qx_smooth", st->lay.why);
    } else {
      aafDiagnostics(st);
      mapped = 1;                       /* the master: hwcMapBoard refused a zero base */
      for (i = 1; i < st->lay.chips && i < 4; i++)
        if (b->regInfo.slaveIOBase[i - 1])
          mapped |= 1UL << i;
      w = h5AafCheckAndSave(&io, st, mapped, why, sizeof why);
      if (w) {
        hwcAafLog("open: %s REFUSED - %s; nothing written, the stock merge stays", st->lay.name, w);
        for (i = 0; i < st->lay.chips; i++)
          if (mapped & (1UL << i))
            hwcAafLog("open: chip%lu %s as found %s", i, h5AafRole(st->lay.chips, i),
                      h5AafFmt(buf, sizeof buf, &st->saved[i]));
      } else {
        unsigned long first = (st->lay.filterMask & 1UL) ? 0 : 1;
        for (i = 0; i < st->lay.chips; i++)
          hwcAafLog("open: chip%lu %s found %s", i, h5AafRole(st->lay.chips, i),
                    h5AafFmt(buf, sizeof buf, &st->saved[i]));
        hwcAafLog("open: %s - filtered chips 0x%lx, filter %s, phase x %05lx y %05lx, step %05lx, "
                  "pulse %s, thold %s", st->lay.name, st->lay.filterMask,
                  st->filterMode == H5AAF_FILTER_BILINEAR ? "bilinear" : "POINT (diagnostic)",
                  st->sc[first].phaseX, st->sc[first].phaseY, H5AAF_DDA_STEP,
                  st->pulse ? "on (Quincunx 1.1)" : "off",
                  st->tholdWant == H5AAF_THOLD_LEAVE ? "left as the kernel wrote it"
                  : st->tholdWant == H5AAF_THOLD_MASTER ? "the master's" : "explicit");
        if (h5AafWriteAll(&io, st, st->pulse, "open", 1)) {
          st->active = 1;
          s->jitter = 1;
          hwcAafLog("open: ACTIVE %s (%lu register writes)", st->lay.name, st->writes);
        } else
          hwcAafLog("open: %s NOT active - %s", st->lay.name,
                    st->boardChanged ? "BOARD STATE CHANGED (see above): set Diag\\AaFilter=0 and "
                                       "reboot before another AA round"
                                     : "rolled back to the stock merge");
      }
    }
  }
  if (!s->jitter && aafRooks) {
    if (h5Aa8RooksLayout(chips, pixelSample, sliCount, samplesPerChip, analog,
                         lowerLeft ? 1 : 0, &st->lay)) {
      s->jitter = 1;
      hwcAafLog("open: ACTIVE %s - no scaler write", st->lay.name);
    } else
      hwcAafLog("open: FX_GLIDE_AA8_ROOKS REFUSED - %s", st->lay.why);
  }

lod:
  if (s->jitter) {
    out->jitter = 1;
    out->filterActive = st->active ? 1 : 0;
    out->chips = st->lay.chips;
    out->samples = st->lay.samples;
    for (i = 0; i < 8; i++) {
      out->rowX[i] = st->lay.rowX[i];
      out->rowY[i] = st->lay.rowY[i];
    }
  }
  out->lodQuarters = (FxI32) h5AafLodQuarters(aafLodMode, aafLodNumber,
                                               h5AafLodAuto(pixelSample, s->jitter ? &st->lay : 0),
                                               pixelSample);
  if (aafLodMode != H5AAF_LOD_NONE || !aafLodKnown)
    hwcAafLog("open: FX_GLIDE_AA_LOD_BIAS=%s -> %s%ld.%02ld (%ld quarter steps)%s",
              aafShown(aafRawLod), out->lodQuarters < 0 ? "-" : "",
              (long) (-out->lodQuarters) / 4, (long) ((-out->lodQuarters) % 4) * 25,
              (long) out->lodQuarters,
              pixelSample > 1 ? " added inside every grTexLodBiasValue while this open renders AA"
                              : " - this open renders 1 sample: none added");
  if (out->lodQuarters && getenv("RETROGL_AA_LOD_BIAS"))
    hwcAafLog("open: note - RETROGL_AA_LOD_BIAS (our ICD's own AA bias) is set as well: "
              "the two ADD");
  return (out->jitter || out->lodQuarters) ? 1 : 0;
}

void
hwcAafRestore(hwcBoardInfo *b, const char *why)
{
  aafBoard *s = aafBoardOf(b);
  h5AafIo io;
  if (!s || !s->decided)
    return;
  io = aafIoOf(b);
  h5AafClose(&io, &s->st, why);
  memset(s, 0, sizeof(*s));
}

void
hwcAafRestoreSkipped(hwcBoardInfo *b, const char *why)
{
  aafBoard *s = aafBoardOf(b);
  if (!s || !s->decided)
    return;
  if (s->st.active && !s->st.suspended)
    hwcAafLog("close: %s - the filtered chips were NOT restored. The kernel's next SLI/AA "
              "enable re-copies vidProcCfg / vidOverlayDudx / DudxOffsetSrcWidth from the "
              "master (vcr-kmd copy_video) and its disable turns the slaves' video off; "
              "vidOverlayDvdy/DvdyOffset stay (unused without vertical scaling)", why);
  memset(s, 0, sizeof(*s));
}

void
hwcAafSwap(hwcBoardInfo *b, FxU32 wantOn)
{
  aafBoard *s = aafBoardOf(b);
  h5AafIo io;
  if (!s || !s->st.active)
    return;
  io = aafIoOf(b);
  h5AafSwap(&io, &s->st, wantOn ? 1 : 0);
}

/* grSstOrigin after the open: the table's y offsets were negated for the
 * open's origin (v_y = +s_y lower-left, -s_y upper-left); the same samples
 * for the new origin. Returns 1 (and out's row) when this board's open put a
 * table in the jitter row; the scaler is not touched - the filtered chip's
 * sample stays on the pixel's corner either way. */
FxU32
hwcAafRelayout(hwcBoardInfo *b, FxU32 lowerLeft, hwcAafOpenT *out)
{
  aafBoard *s = aafBoardOf(b);
  unsigned long i;
  memset(out, 0, sizeof(*out));
  if (!s || !s->decided || !s->jitter)
    return 0;
  h5AafFillRow(&s->st.lay, lowerLeft ? 1 : 0);
  out->jitter = 1;
  out->filterActive = (s->st.active && !s->st.suspended) ? 1 : 0;
  out->chips = s->st.lay.chips;
  out->samples = s->st.lay.samples;
  for (i = 0; i < 8; i++) {
    out->rowX[i] = s->st.lay.rowX[i];
    out->rowY[i] = s->st.lay.rowY[i];
  }
  return 1;
}

/* [retro3dfx AAD] begin - the per-chip AA sample dump (glide3/src/gaadump.c,
 * RETRO_GLIDE_AA_DUMP) writes its lines into this same log. With no AAF
 * switch set hwcAafOn is 0 and hwcAafEnv left the paths empty: the dump sets
 * them here, at Glide's init, the same way. Nothing below runs unless the
 * dump asked (gaadump.c calls it only while RETRO_GLIDE_AA_DUMP is set). */
static int aafForDump;              /* the dump asked for the log */

void
hwcAafLogForDump(void)
{
  char logRaw[sizeof aafLogPath];
  aafForDump = 1;
  if (hwcAafOn)
    return;                         /* hwcAafEnv set the paths already */
  aafCopy(logRaw, sizeof logRaw, hwcGetenv("FX_GLIDE_AA_LOG"));
  if (h5AafUnset(logRaw))
    aafCopy(aafLogPath, sizeof aafLogPath, "C:\\glideaa.log");
  else if (!h5AafOffWord(logRaw))
    aafCopy(aafLogPath, sizeof aafLogPath, logRaw);
  aafCopy(aafMapPath, sizeof aafMapPath, getenv("RETRO_GLIDE_MAPLOG"));
  if (h5AafUnset(aafMapPath) || aafSamePath(aafMapPath, aafLogPath))
    aafMapPath[0] = '\0';
}

/* at an open, never at process exit: the files */
void
hwcAafLogFilesForDump(void)
{
#ifdef __WIN32__
  if (aafForDump)
    aafLogFiles();
#endif
}

/* one dump line (flush = pushed to the disk before the caller touches the
 * hardware); the same 4000-line cap as the filters' lines */
void
hwcAafLogDump(int flush, const char *fmt, ...)
{
#ifdef __WIN32__
  va_list ap;
  if (!aafForDump || aafLogLines > AAF_LOG_MAX_LINES)
    return;
  if (++aafLogLines > AAF_LOG_MAX_LINES) {
    static const char stop[] = "glideaa: 4000 lines this process - the log stops here\r\n";
    aafPut(aafLogH, stop, (DWORD) (sizeof stop - 1), 0);
    return;
  }
  va_start(ap, fmt);
  aafEmit(flush, fmt, ap);
  va_end(ap);
#else
  (void) flush;
  (void) fmt;
#endif
}

/* 1 while a resolve filter may be running on this board: active and not
 * cleanly suspended, or a board whose state the filter could not put back */
int
hwcAafFilterRunning(hwcBoardInfo *b)
{
  aafBoard *s = aafBoardOf(b);
  if (!s || !s->decided)
    return 0;
  return (s->st.active && (!s->st.suspended || s->st.restoreFailed)) || s->st.boardChanged;
}
/* [retro3dfx AAD] end */
