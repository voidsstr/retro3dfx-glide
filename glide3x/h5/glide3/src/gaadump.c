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
** gaadump.c - [retro3dfx AAD] the per-chip AA sample dump: the inputs
** voodoo-cleanroom/tools/aaf_scanout.py needs to rebuild the V5 6000's
** scan-out picture (the analog/digital 4-chip merge and the Quincunx resolve
** filters act there, where no framebuffer read can see them). The decisions
** are minihwc/h5aadump.h's pure functions; design note
** voodoo-cleanroom/docs/research/doom3-v5/impl-aafscan.md.
**
** OFF unless BOTH RETRO_GLIDE_AA_DUMP=<local dir> and RETRO_GLIDE_AA_LFB_READ=1
** are in the process environment (plain getenv - a value left in a glide
** registry key can never arm it). Unset, _grAadOn stays 0 and every hook is
** `if (_grAadOn) ...`: the build is the AAF build (retro3dfx-quincunx
** 1addbe8) call for call.
**
** What it reads, and only that:
**   - the back buffer through the PROVEN read - the ICD's own grLfbLock
**     (READ_ONLY, BACK, ANY, UPPER_LEFT, no pipeline). lock:<k> copies inside
**     the application's k-th such lock, right after Glide granted it (no lock
**     of its own, no FIFO write); swap:<n> takes that same lock at the top of
**     the n-th grBufferSwap (the FIFO writes an ICD glReadPixels makes, no
**     more). One volatile load of the pixel's size per pixel, rows bottom-up,
**     as fxDDReadPixels8888 does;
**   - before every read, the safety precondition: cfgAALfbCtrl and
**     cfgAADepthBufferAperture of every chip (HWCEXT_PCI_OP reads, the pair
**     the pig loop reads at every SLI/AA open) must be exactly the vendor
**     recipe's for the open's shape, and what they were at the open;
**   - at the open, the master's vidProcCfg (Glide's own hwcInitVideo and
**     hwcGammaTable read it at every open): 2X mode and a running scaler are
**     refused; the slaves' vidProcCfg too, but only with vcr-kmd
**     Diag\AaDumpSlaveRegs = 1 (the lead sets it once impl-quincunx's Round B
**     read the slaves' video registers clean - nothing had before);
**   - RETRO_GLIDE_AA_DUMP_REGS (default 0 = none of these): 1 = the 10 video
**     registers per chip the AAF open reads (h5AafReadChip) and every chip's
**     cfgVideoCtrl0 - needs Diag\AaDumpSlaveRegs = 1; 2 (ATTENDED only) = +
**     vidCurrOverlayStartAddr, vidMaxRGBDelta, cfgVideoCtrl1/2, cfgSliLfbCtrl,
**     cfgSliAAMisc. Each register read is announced by its own flushed line.
** It WRITES no register: no MMIO store, no config write, no DAC address. Every
** hardware step is announced first by a disk-flushed "dump: step:" line in
** C:\glideaa.log (FX_GLIDE_AA_LOG, the AA filters' log) and a FX_GLIDE_TRACE
** step, so a freeze names the read it died in.
**
** THE GUARD. When the dump finds an AA LFB read unsafe on this open - the read
** controls are not the vendor recipe's (at the open or before a read), the
** SLI/AA shape was never read on .124, or a scaler runs on a chip - it reads
** nothing AND every READ lock of that open is released at once and refused
** (FXFALSE: a failed lock is legal Glide, as SLIAA-GUARD relies on), so the
** engine's own read (RETRO_GLIDE_AA_LFB_READ=1 is set) does not happen either.
**
** Files (in RETRO_GLIDE_AA_DUMP, never overwritten), per dump of frame F:
**   fF_glide_readback.raw/.json  the bytes the read returned = what glReadPixels
**                                returns (cfg 7/8: chip 0's primary sample;
**                                cfg 6: the owning pair's read merge)
**   fF_chip<n>.raw/.json         the same bytes as chip n's sample buffer, where
**                                the read IS one chip's buffer and chip 0 holds
**                                the sample RETRO_GLIDE_AA_DUMP_AS names
**   fF_regs.json                 every register read, the software state, the gamma
** Rows top-down (file row 0 = the top scan line), bytes as read (B, G, R, A).
*/
#include <stddef.h>
#include <stdlib.h>
#include <string.h>

#include <3dfx.h>
#include <glidesys.h>

#define FX_DLL_DEFINITION
#include <fxdll.h>
#include <glide.h>

#include "fxglide.h"
#include "fxcmd.h"
#include "hwcaaf.h"
#include "h5aafilter.h"
#include "h5aadump.h"

FxU32 _grAadOn;                   /* RETRO_GLIDE_AA_DUMP set: the hooks run (gpci.c reads it) */

/* minihwc.c: the gamma ramp of the last hwcGammaTable, and its DAC shadow */
extern FxU32 gss_red[256], gss_green[256], gss_blue[256];
extern FxU32 hwcAadDac[4];        /* called, v56kDacFix, dacBase, dacFailed */

#define AAD_DIAG   "SYSTEM\\CurrentControlSet\\Services\\vcrmp\\Diag"
#define AAD_JS_MAX 65536UL
#define AAD_CHIPS  4

/* the registers read, by tier (h5aadump.h's header) */
typedef struct {
  const char   *name;
  unsigned long off;
  int           tierMaster, tierSlave;  /* the REGS level that reads it on that chip */
} aadReg;

static const aadReg aadIoRegs[] = {
  { "vidProcCfg",                   offsetof(SstIORegs, vidProcCfg), 1, 1 },
  { "vidScreenSize",                offsetof(SstIORegs, vidScreenSize), 1, 1 },
  { "vidOverlayStartCoords",        offsetof(SstIORegs, vidOverlayStartCoords), 1, 1 },
  { "vidOverlayEndScreenCoord",     offsetof(SstIORegs, vidOverlayEndScreenCoord), 1, 1 },
  { "vidOverlayDudx",               offsetof(SstIORegs, vidOverlayDudx), 1, 1 },
  { "vidOverlayDudxOffsetSrcWidth", offsetof(SstIORegs, vidOverlayDudxOffsetSrcWidth), 1, 1 },
  { "vidOverlayDvdy",               offsetof(SstIORegs, vidOverlayDvdy), 1, 1 },
  { "vidOverlayDvdyOffset",         offsetof(SstIORegs, vidOverlayDvdyOffset), 1, 1 },
  { "vidDesktopOverlayStride",      offsetof(SstIORegs, vidDesktopOverlayStride), 1, 1 },
  { "vidPixelBufThold",             offsetof(SstIORegs, vidPixelBufThold), 1, 1 },
  { "vidCurrOverlayStartAddr",      offsetof(SstIORegs, vidCurrOverlayStartAddr), 2, 2 },
  { "vidMaxRGBDelta",               offsetof(SstIORegs, vidMaxRGBDelta), 2, 2 },
};
#define AAD_IO_N (sizeof aadIoRegs / sizeof aadIoRegs[0])

static const aadReg aadCfgRegs[] = {
  { "cfgVideoCtrl0",  offsetof(SstPCIConfigRegs, cfgVideoCtrl0), 1, 1 },
  { "cfgVideoCtrl1",  offsetof(SstPCIConfigRegs, cfgVideoCtrl1), 2, 2 },
  { "cfgVideoCtrl2",  offsetof(SstPCIConfigRegs, cfgVideoCtrl2), 2, 2 },
  { "cfgSliLfbCtrl",  offsetof(SstPCIConfigRegs, cfgSliLfbCtrl), 2, 2 },
  { "cfgSliAAMisc",   offsetof(SstPCIConfigRegs, cfgSliAAMisc), 2, 2 },
};
#define AAD_CFG_N (sizeof aadCfgRegs / sizeof aadCfgRegs[0])

typedef BOOL   (WINAPI *aadWriteProc)(HANDLE, LPCVOID, DWORD, LPDWORD, LPOVERLAPPED);
typedef DWORD  (WINAPI *aadAttrProc)(LPCSTR);
typedef BOOL   (WINAPI *aadFreeProc)(LPCSTR, PULARGE_INTEGER, PULARGE_INTEGER, PULARGE_INTEGER);
typedef LPVOID (WINAPI *aadVAllocProc)(LPVOID, SIZE_T, DWORD, DWORD);
typedef BOOL   (WINAPI *aadVFreeProc)(LPVOID, SIZE_T, DWORD);

static struct {
  /* ---- the switches, read once at Glide's init ---- */
  char          dir[H5AAD_DIR_MAX + 8];
  char          rawAt[48], rawMax[16], rawRegs[16], rawAs[32], rawAtt[16], rawEnv[16], rawFilter[48];
  char          tag[H5AAD_TAG_MAX + 1];
  int           lfbReadOptIn;
  h5AadAt       at;
  int           atOk, maxOk, regsOk, asOk, attOk, envOk;
  unsigned long max;
  int           regs, asLayout, attended, envelopeOff;
  unsigned long asChip;
  int           screenshotKey, a0ReadAbort, aafFilter;
  char          envOverlay[16], envBright[24], envContrast[24], envDacFix[16];
  /* ---- the process ---- */
  int           apiDone;
  aadWriteProc  write;
  aadAttrProc   attr;
  aadFreeProc   diskFree;
  aadVAllocProc valloc;
  aadVFreeProc  vfree;
  unsigned long dumps;            /* dumps written (or attempted) this process */
  /* ---- the guard: an open whose AA LFB read the dump found unsafe ---- */
  GrGC         *guardGc;          /* its READ locks are released and refused */
  char          guardWhy[200];
  unsigned long guardRefused;
  /* ---- the armed open ---- */
  GrGC         *gc;               /* NULL: not armed */
  int           shape;
  unsigned long w, h, bpp;        /* bpp in bytes */
  unsigned char *pix;
  unsigned long pixBytes;
  h5AadLayout   lay;
  h5AadPre      preOpen;
  unsigned long swaps;            /* grBufferSwap calls of this open, counted at their top */
  unsigned long locks;            /* ICD-shaped READ locks of the back buffer this open */
  int           inOwnLock;        /* our own grLfbLock / grLfbUnlock is in progress */
  int           slaveGate;        /* Diag\AaDumpSlaveRegs = 1 at the open */
  int           openProcRead[AAD_CHIPS];
  unsigned long openProc[AAD_CHIPS];  /* each chip's vidProcCfg as the open read it */
  /* ---- a capture waiting for its unlock ---- */
  int           pending, pendingLock;
  unsigned long frame, trigN;
  char          trigger[32];
  h5AadPre      preNow;
  int           ioRead[AAD_CHIPS][AAD_IO_N], cfgRead[AAD_CHIPS][AAD_CFG_N];
  unsigned long io[AAD_CHIPS][AAD_IO_N], cfg[AAD_CHIPS][AAD_CFG_N];
  unsigned long front, back, cur, lfbStride, lfbOff;
  unsigned long rowIdx, rowX[8], rowY[8], aaDisable;
  int           originLL, originLLOpen;
  unsigned long tick;
  SYSTEMTIME    when;
} aad;

static char aadJsBuf[AAD_JS_MAX];

/* ---- small helpers ------------------------------------------------------------ */

static void
aadCopy(char *dst, unsigned long size, const char *src)
{
  unsigned long i = 0;
  if (src)
    for (; src[i] && i + 1 < size; i++)
      dst[i] = src[i];
  dst[i] = '\0';
}

static const char *
aadShown(const char *raw)
{
  return h5AadUnset(raw) ? "(unset)" : raw;
}

/* a hardware step: a line pushed to the disk, then the FX_GLIDE_TRACE step */
static void
aadStep(const char *step, unsigned long a, unsigned long b)
{
  hwcAafLogDump(1, "dump: step: %s (%08lx %08lx)", step, a, b);
  hwcTrace(step, (FxU32) a, (FxU32) b);
}

/* the entry points Glide does not import, resolved once (at an open) */
static void
aadApi(void)
{
  HMODULE k;
  if (aad.apiDone)
    return;
  aad.apiDone = 1;
  if ((k = GetModuleHandleA("kernel32.dll")) != NULL) {
    aad.write = (aadWriteProc) GetProcAddress(k, "WriteFile");
    aad.attr = (aadAttrProc) GetProcAddress(k, "GetFileAttributesA");
    aad.diskFree = (aadFreeProc) GetProcAddress(k, "GetDiskFreeSpaceExA");
    aad.valloc = (aadVAllocProc) GetProcAddress(k, "VirtualAlloc");
    aad.vfree = (aadVFreeProc) GetProcAddress(k, "VirtualFree");
  }
}

/* HKLM ...\vcrmp\Diag\<name> (REG_DWORD): 1 and *val when present */
static int
aadDiag(const char *name, unsigned long *val)
{
  HKEY h;
  DWORD type = 0, v = 0, sz = sizeof(v);
  int present = 0;
  if (RegOpenKeyA(HKEY_LOCAL_MACHINE, AAD_DIAG, &h) == ERROR_SUCCESS) {
    if (RegQueryValueExA(h, name, NULL, &type, (LPBYTE) &v, &sz) == ERROR_SUCCESS &&
        type == REG_DWORD && sz == sizeof(v)) {
      present = 1;
      *val = (unsigned long) v;
    }
    RegCloseKey(h);
  }
  return present;
}

static void
aadDropBuffer(void)
{
  if (aad.pix && aad.vfree)
    aad.vfree(aad.pix, 0, MEM_RELEASE);
  aad.pix = NULL;
  aad.pixBytes = 0;
}

/* an IO register of one chip: chip 0 = the master's page, chip c the page
 * HWCEXT_GET_SLAVE_REGS mapped (slaveIOBase[c - 1]) - a read, never a store */
static int
aadIoRead(hwcBoardInfo *b, unsigned long chip, unsigned long off, unsigned long *v)
{
  const FxU32 base = chip ? b->regInfo.slaveIOBase[chip - 1] : b->regInfo.ioMemBase;
  if (!base)
    return 0;
  *v = (unsigned long) *(const volatile FxU32 *) ((const char *) base + off);
  return 1;
}

/* the AA read controls of every chip: two HWCEXT_PCI_OP reads each */
static void
aadReadPre(hwcBoardInfo *b, h5AadPre *p, const char *when)
{
  unsigned long c;
  p->chips = b->pciInfo.numChips > AAD_CHIPS ? AAD_CHIPS : b->pciInfo.numChips;
  aadStep(when, p->chips, 0);
  for (c = 0; c < p->chips; c++) {
    p->aaLfbCtrl[c] = hwcReadConfigRegister(b, (FxU32) c, offsetof(SstPCIConfigRegs, cfgAALfbCtrl));
    p->aaDepth[c] = hwcReadConfigRegister(b, (FxU32) c,
                                          offsetof(SstPCIConfigRegs, cfgAADepthBufferAperture));
  }
  hwcAafLogDump(1, "dump: %s - read: cfgAALfbCtrl %08lx %08lx %08lx %08lx, "
                "cfgAADepthBufferAperture %08lx %08lx %08lx %08lx", when,
                p->aaLfbCtrl[0], p->chips > 1 ? p->aaLfbCtrl[1] : 0UL,
                p->chips > 2 ? p->aaLfbCtrl[2] : 0UL, p->chips > 3 ? p->aaLfbCtrl[3] : 0UL,
                p->aaDepth[0], p->chips > 1 ? p->aaDepth[1] : 0UL, p->chips > 2 ? p->aaDepth[2] : 0UL,
                p->chips > 3 ? p->aaDepth[3] : 0UL);
}

static int
aadSamePre(const h5AadPre *a, const h5AadPre *b)
{
  unsigned long c;
  if (a->chips != b->chips)
    return 0;
  for (c = 0; c < a->chips; c++)
    if (a->aaLfbCtrl[c] != b->aaLfbCtrl[c] || a->aaDepth[c] != b->aaDepth[c])
      return 0;
  return 1;
}

/* ---- the guard ---------------------------------------------------------------------
 * The dump found an AA LFB read unsafe on this open: every READ lock of it is
 * released at once and refused from now on - the engine's own read
 * (RETRO_GLIDE_AA_LFB_READ=1) included. Cleared by this context's close or the
 * next open. */
static void
aadGuard(GrGC *gc, const char *why)
{
  const int first = aad.guardGc != gc;
  aad.guardGc = gc;
  if (first)
    aad.guardRefused = 0;
  aadCopy(aad.guardWhy, sizeof aad.guardWhy, why);
  hwcAafLogDump(1, "dump: GUARD - every READ lock of this open is released and refused (FXFALSE), the "
                "engine's own read included: %s", aad.guardWhy);
}

/* a READ lock Glide has just granted, given back and refused: the lock is
 * released through the public unlock (the writes the application's own unlock
 * would make, nothing else), so the caller sees a failed lock and reads nothing */
static FxBool
aadRefuseRead(GrBuffer_t buffer)
{
  aad.guardRefused++;
  if (aad.guardRefused <= 8)
    hwcAafLogDump(1, "dump: guard: READ lock %lu of buffer %lu released and REFUSED - %s",
                  aad.guardRefused, (unsigned long) buffer, aad.guardWhy);
  aad.inOwnLock = 1;
  grLfbUnlock(GR_LFB_READ_ONLY, buffer);
  aad.inOwnLock = 0;
  return FXFALSE;
}

/* ---- the switches ---------------------------------------------------------------- */

void
_grAadEnv(void)
{
  const char *e = getenv("RETRO_GLIDE_AA_DUMP");
  int known;

  _grAadOn = 0;
  if (h5AadUnset(e))
    return;                       /* the AAF build, call for call */
  _grAadOn = 1;
  aadCopy(aad.dir, sizeof aad.dir, e);
  e = getenv("RETRO_GLIDE_AA_LFB_READ");
  aad.lfbReadOptIn = e != NULL && strcmp(e, "1") == 0;     /* glfb.c's own test */
  aadCopy(aad.rawAt, sizeof aad.rawAt, getenv("RETRO_GLIDE_AA_DUMP_AT"));
  aadCopy(aad.rawMax, sizeof aad.rawMax, getenv("RETRO_GLIDE_AA_DUMP_MAX"));
  aadCopy(aad.rawRegs, sizeof aad.rawRegs, getenv("RETRO_GLIDE_AA_DUMP_REGS"));
  aadCopy(aad.rawAs, sizeof aad.rawAs, getenv("RETRO_GLIDE_AA_DUMP_AS"));
  aadCopy(aad.rawAtt, sizeof aad.rawAtt, getenv("RETRO_GLIDE_AA_DUMP_ATTENDED"));
  aadCopy(aad.rawEnv, sizeof aad.rawEnv, getenv("RETRO_GLIDE_AA_DUMP_ENVELOPE_OFF"));
  h5AadTag(getenv("RETRO_GLIDE_AA_DUMP_TAG"), aad.tag, sizeof aad.tag);
  aad.atOk = h5AadParseAt(aad.rawAt, &aad.at);
  aad.maxOk = h5AadParseMax(aad.rawMax, &aad.max);
  aad.regsOk = h5AadParseRegs(aad.rawRegs, &aad.regs);
  aad.asOk = h5AadParseAs(aad.rawAs, &aad.asLayout, &aad.asChip);
  aad.attended = h5AadFlag(aad.rawAtt, &known);
  aad.attOk = known;
  aad.envelopeOff = h5AadFlag(aad.rawEnv, &known);
  aad.envOk = known;
  /* the switches that lead to forbidden reads or writes: Glide reads them
   * with hwcGetenv (environment, HKCU, HKLM glide key) - so are they */
  aad.screenshotKey = GETENV("FX_GLIDE_SCREENSHOT_KEY") != NULL;
  aad.a0ReadAbort = GETENV("FX_GLIDE_A0_READ_ABORT") != NULL;
  aadCopy(aad.rawFilter, sizeof aad.rawFilter, GETENV("FX_GLIDE_AA_FILTER"));
  {
    const int f = h5AafFilterParse(aad.rawFilter, &known);
    aad.aafFilter = !h5AafUnset(aad.rawFilter) && (f != H5AAF_STOCK || !known);
  }
  /* what the register file records, read HERE: never a getenv (a C runtime
   * lock) at a close that may run at DLL_PROCESS_DETACH */
  aadCopy(aad.envOverlay, sizeof aad.envOverlay, GETENV("SSTH3_OVERLAYMODE"));
  aadCopy(aad.envBright, sizeof aad.envBright, GETENV("FX_GLIDE_BRIGHTNESS"));
  aadCopy(aad.envContrast, sizeof aad.envContrast, GETENV("FX_GLIDE_CONTRAST"));
  aadCopy(aad.envDacFix, sizeof aad.envDacFix, GETENV("FX_GLIDE_V56K_DAC_FIX"));
  hwcAafLogForDump();             /* C:\glideaa.log's paths (opened at an open) */
}

/* ---- the open ------------------------------------------------------------------- */

static void
aadForgetOpen(const char *why)
{
  if (aad.gc)
    hwcAafLogDump(0, "dump: %s - the armed open is dropped%s", why,
                  aad.pending ? " (a capture that was never written is lost)" : "");
  aadDropBuffer();
  aad.gc = NULL;
  aad.pending = 0;
}

/* the origin the frame is drawn with: the last grSstOrigin's argument (the
 * open's own until the application calls it - assertDefaultState makes that
 * call in every open), not gc->state.origin, which is the open's argument */
static int
aadOriginLL(GrGC *gc)
{
  return gc->state.stateArgs.grSstOriginArgs.origin == GR_ORIGIN_LOWER_LEFT;
}

/* grSstWinOpenExt, at the end of a successful open (after the AAF open and
 * aaCtrl from the jitter row) */
void
_grAadOpen(GrGC *gc)
{
  hwcBoardInfo *b = gc->bInfo;
  h5AadFacts f;
  const char *why;
  char buf[200], st[160];
  unsigned long v, back, c;
  int shape;

  aadApi();
  if (aad.gc)
    aadForgetOpen("open: an open that never closed");
  if (aad.guardGc == gc) {        /* this context opened again: the guard was its last open's */
    aad.guardGc = NULL;
    aad.guardRefused = 0;
  }
  hwcAafLogFilesForDump();        /* the log files, here at an open - never at exit */
  hwcAafLogDump(0, "dump: open: RETRO_GLIDE_AA_DUMP=%s RETRO_GLIDE_AA_LFB_READ=%s AT=%s MAX=%s "
                "REGS=%s AS=%s ATTENDED=%s ENVELOPE_OFF=%s TAG=%s | %lu chips, %lu samples, SLI %lu, "
                "%lu sample(s)/chip, %lux%lu, %lu bytes/pixel, origin %s, jitter row %lu",
                aad.dir, aad.lfbReadOptIn ? "1" : "(not 1)", aadShown(aad.rawAt),
                aadShown(aad.rawMax), aadShown(aad.rawRegs), aadShown(aad.rawAs),
                aadShown(aad.rawAtt), aadShown(aad.rawEnv), aad.tag[0] ? aad.tag : "(none)",
                (unsigned long) gc->chipCount, (unsigned long) gc->grPixelSample,
                (unsigned long) gc->sliCount, (unsigned long) gc->grSamplesPerChip,
                (unsigned long) gc->state.screen_width, (unsigned long) gc->state.screen_height,
                (unsigned long) b->h3pixelSize, aadOriginLL(gc) ? "lower-left" : "upper-left",
                (unsigned long) gc->sampleOffsetIndex);
  shape = h5AadShape((unsigned long) gc->chipCount, (unsigned long) gc->grPixelSample,
                     (unsigned long) gc->sliCount, (unsigned long) gc->grSamplesPerChip);
  /* an SLI/AA shape no AA LFB read ever ran on: the dump refuses below, and
   * with the read opt-in set the engine's READ locks are refused too */
  if (shape == H5AAD_SHAPE_OTHER && aad.lfbReadOptIn)
    aadGuard(gc, "no AA LFB read has run on this SLI/AA shape on .124 (proven: cfg 6, 7, 8 on 4 chips)");
  if (aad.dumps >= aad.max && aad.maxOk) {
    hwcAafLogDump(0, "dump: REFUSED - this process has made its %lu dump(s) (RETRO_GLIDE_AA_DUMP_MAX)",
                  aad.dumps);
    return;
  }

  /* the software facts first: a refusal on them touches no hardware */
  memset(&f, 0, sizeof f);
  f.dumpSet = 1;
  f.lfbReadOptIn = aad.lfbReadOptIn;
  f.dirShapeOk = h5AadDirShapeOk(aad.dir);
  f.dirExists = 0;
  if (f.dirShapeOk && aad.attr) {
    const DWORD a = aad.attr(aad.dir);
    f.dirExists = a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY) != 0;
  }
  f.atOk = aad.atOk;
  f.atKind = aad.at.kind;
  f.maxOk = aad.maxOk;
  f.regsOk = aad.regsOk;
  f.regs = aad.regs;
  f.asOk = aad.asOk;
  f.attendedOk = aad.attOk;
  f.attended = aad.attended;
  f.envelopeOffOk = aad.envOk;
  f.envelopeOff = aad.envelopeOff;
  f.screenshotKey = aad.screenshotKey;
  f.a0ReadAbort = aad.a0ReadAbort;
  f.aafFilter = aad.aafFilter;
  f.killPresent = aadDiag("AaDump", &f.kill);
  f.recipePresent = aadDiag("SliAAVendorRecipe", &f.recipe);
  f.slaveRegsPresent = aadDiag("AaDumpSlaveRegs", &f.slaveRegs);
  f.windowed = gc->windowed ? 1 : 0;
  f.forced32 = gc->state.forced32BPP ? 1 : 0;
  f.chips = (unsigned long) gc->chipCount;
  f.pixelSample = (unsigned long) gc->grPixelSample;
  f.sli = (unsigned long) gc->sliCount;
  f.samplesPerChip = (unsigned long) gc->grSamplesPerChip;
  f.xRes = (unsigned long) gc->state.screen_width;
  f.yRes = (unsigned long) gc->state.screen_height;
  f.bytesPerPixel = (unsigned long) b->h3pixelSize;
  if (_GlideRoot.environment.taaToggleKey) {
    hwcAafLogDump(0, "dump: REFUSED - temporal AA is armed (FX_GLIDE_TAA_TOGGLE_KEY): the jitter "
                  "rows alternate every swap");
    return;
  }
  if (!aad.write || !aad.valloc || !aad.vfree || !aad.attr) {
    hwcAafLogDump(0, "dump: REFUSED - WriteFile/VirtualAlloc/VirtualFree/GetFileAttributesA not "
                  "found in kernel32");
    return;
  }
  if ((why = h5AadArmWhyNot(&f)) != NULL) {
    hwcAafLogDump(0, "dump: REFUSED - %s", why);
    return;
  }

  /* the hardware facts: the master's vidProcCfg (Glide's own hwcInitVideo and
   * hwcGammaTable read it at every open) for the 2X bit and a running scaler;
   * the slaves' only once Round B proved their video registers readable */
  memset(aad.openProcRead, 0, sizeof aad.openProcRead);
  aad.slaveGate = f.slaveRegsPresent && f.slaveRegs == 1;
  aadStep("dump: open - master vidProcCfg read (2X mode, a running scaler)", 0, 0);
  if (aadIoRead(b, 0, offsetof(SstIORegs, vidProcCfg), &v)) {
    aad.openProc[0] = v;
    aad.openProcRead[0] = 1;
    f.video2x = (v & H5AAF_VPC_2X_MODE) != 0;
  }
  if (aad.slaveGate && shape != H5AAD_SHAPE_PLAIN)
    for (c = 1; c < b->pciInfo.numChips && c < AAD_CHIPS; c++) {
      _snprintf(st, sizeof st, "dump: open - chip %lu vidProcCfg read (a scaler left running; "
                "Diag\\AaDumpSlaveRegs = 1)", c);
      st[sizeof st - 1] = '\0';
      aadStep(st, c, offsetof(SstIORegs, vidProcCfg));
      if (aadIoRead(b, c, offsetof(SstIORegs, vidProcCfg), &v)) {
        aad.openProc[c] = v;
        aad.openProcRead[c] = 1;
      }
    }
  else if (shape != H5AAD_SHAPE_PLAIN)
    hwcAafLogDump(0, "dump: open - the slaves' scalers are NOT read: Diag\\AaDumpSlaveRegs is not 1 "
                  "(their video registers were never read on this board before Round B) - only "
                  "this process's own filter state is checked (no FX_GLIDE_AA_FILTER; the AAF's "
                  "hwcAafFilterRunning before every read)");
  for (c = 0; c < AAD_CHIPS; c++)
    if (aad.openProcRead[c] && (why = h5AadScalerWhyNot(aad.openProc[c])) != NULL) {
      _snprintf(buf, sizeof buf, "chip %lu: %s (vidProcCfg %08lx) - an LFB read never meets a running "
                "scaler", c, why, aad.openProc[c]);
      buf[sizeof buf - 1] = '\0';
      hwcAafLogDump(1, "dump: REFUSED - %s", buf);
      if (shape != H5AAD_SHAPE_PLAIN)
        aadGuard(gc, buf);
      return;
    }
  aad.shape = shape;
  if (aad.diskFree) {
    ULARGE_INTEGER avail, total, freeAll;
    char root[4];
    root[0] = aad.dir[0];
    root[1] = ':';
    root[2] = '\\';
    root[3] = '\0';
    if (aad.diskFree(root, &avail, &total, &freeAll)) {
      f.freeKnown = 1;
      f.freeMB = (unsigned long) (avail.QuadPart >> 20);
      f.needMB = h5AadNeedMB(f.xRes, f.yRes, f.bytesPerPixel, aad.max,
                             h5AadReadIsChip0(aad.shape, f.sli));
    }
  }
  if ((why = h5AadArmWhyNot(&f)) != NULL) {
    hwcAafLogDump(0, "dump: REFUSED - %s", why);
    return;
  }

  /* Glide's own layout: what the precondition and the headers are made of */
  back = (unsigned long) gc->backBuffer;
  memset(&aad.lay, 0, sizeof aad.lay);
  aad.lay.tileMark = (unsigned long) b->buffInfo.colBuffStart0[0];
  aad.lay.total = (unsigned long) b->h3Mem << 20;
  aad.lay.secondary = (unsigned long) b->buffInfo.colBuffStart1[0];
  if (b->buffInfo.nColBuffers < 4) {
    aad.lay.auxLfbStart = (unsigned long) b->buffInfo.lfbBuffAddr0[b->buffInfo.nColBuffers];
    aad.lay.auxLfbEnd = (unsigned long) b->buffInfo.lfbBuffAddr0End[b->buffInfo.nColBuffers];
  }
  aad.lay.backStart = back < 3 ? (unsigned long) b->buffInfo.colBuffStart0[back] : 0UL;
  aad.lay.backEnd = back < 3 ? (unsigned long) b->buffInfo.colBuffEnd0[back] : 0UL;
  aad.lay.bitsPerPixel = f.bytesPerPixel * 8UL;

  /* the precondition at the open: the same reads the pig loop made moments ago */
  if (aad.shape != H5AAD_SHAPE_PLAIN) {
    aadReadPre(b, &aad.preOpen, "open - AA read controls, config reads every chip");
    if ((why = h5AadPreWhyNot(aad.shape, &aad.preOpen, &aad.lay, buf, sizeof buf)) != NULL) {
      hwcAafLogDump(1, "dump: REFUSED - the AA read controls are not the proven state: %s", why);
      _snprintf(st, sizeof st, "the AA read controls at the open are not the vendor recipe's: %s", why);
      st[sizeof st - 1] = '\0';
      aadGuard(gc, st);
      return;
    }
  } else
    memset(&aad.preOpen, 0, sizeof aad.preOpen);

  aad.w = f.xRes;
  aad.h = f.yRes;
  aad.bpp = f.bytesPerPixel;
  aad.pixBytes = aad.w * aad.h * aad.bpp;
  aad.pix = (unsigned char *) aad.valloc(NULL, aad.pixBytes, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
  if (!aad.pix) {
    hwcAafLogDump(0, "dump: REFUSED - no memory for a %lu-byte frame", aad.pixBytes);
    return;
  }
  aad.gc = gc;
  aad.swaps = 0;
  aad.locks = 0;
  aad.pending = 0;
  aad.inOwnLock = 0;
  aad.originLLOpen = gc->state.origin == GR_ORIGIN_LOWER_LEFT;
  hwcAafLogDump(1, "dump: ARMED - %s %s, up to %lu dump(s) this process (%lu made), shape %s, "
                "REGS %d, AS %s:%lu, slave registers %s, envelope %s, %lu MB free / %lu MB needed - "
                "the read is: %s",
                aad.at.kind == H5AAD_AT_LOCK ? "inside the application's READ lock(s)"
                                             : "the dump's own READ lock at swap(s)",
                aadShown(aad.rawAt), aad.max, aad.dumps,
                aad.shape == H5AAD_SHAPE_CFG6 ? "cfg 6" : aad.shape == H5AAD_SHAPE_CFG7 ? "cfg 7" :
                aad.shape == H5AAD_SHAPE_CFG8 ? "cfg 8" : "no multi-chip AA", aad.regs,
                h5AadAsName(aad.asLayout), aad.asChip,
                aad.slaveGate ? "proven (Diag\\AaDumpSlaveRegs = 1)" : "NOT read (Diag\\AaDumpSlaveRegs not 1)",
                aad.envelopeOff ? "OFF (ATTENDED)" : "kept (32 bpp, <= 1024x768)", f.freeMB, f.needMB,
                h5AadShapeMerge(aad.shape));
}

/* ---- the capture (inside a READ lock of the back buffer) -------------------------- */

/* 1 = captured (the files wait for the unlock), 0 = refused (nothing read),
 * -1 = refused because an AA LFB read is UNSAFE here: the guard is set, and the
 * lock it was called in must be given back and refused */
#define AAD_CAPTURED  1
#define AAD_SKIPPED   0
#define AAD_UNSAFE  (-1)

static int
aadCapture(GrGC *gc, const GrLfbInfo_t *info, int lockMode, unsigned long n)
{
  hwcBoardInfo *b = gc->bInfo;
  unsigned long c, row;
  char buf[200], st[200];
  const char *why;

  aad.frame = lockMode ? aad.swaps + 1 : n;
  aad.trigN = n;
  aadCopy(aad.trigger, sizeof aad.trigger, lockMode ? "lock" : "swap");
  /* the software state first */
  if (gc->windowed || (gc->lostContext && *gc->lostContext) || gc->state.forced32BPP ||
      gc->textureBuffer.on) {
    hwcAafLogDump(0, "dump: %s:%lu frame %lu REFUSED - %s", aad.trigger, n, aad.frame,
                  gc->windowed ? "windowed" : gc->state.forced32BPP ? "forced 32 bpp"
                  : gc->textureBuffer.on ? "rendering into a texture buffer" : "the context was lost");
    return AAD_SKIPPED;
  }
  /* an LFB read never meets a filtered feeder: the arming refused any
   * FX_GLIDE_AA_FILTER and a scaler the open read running, and the AAF's own
   * state says so again here (software) */
  if (hwcAafFilterRunning(b)) {
    hwcAafLogDump(1, "dump: %s:%lu frame %lu REFUSED - an AA resolve filter is running on this "
                  "board: NOTHING READ", aad.trigger, n, aad.frame);
    if (aad.shape != H5AAD_SHAPE_PLAIN) {
      aadGuard(gc, "an AA resolve filter is running on this board (the AAF's own state)");
      return AAD_UNSAFE;
    }
    return AAD_SKIPPED;
  }
  if ((unsigned long) gc->state.screen_width != aad.w ||
      (unsigned long) gc->state.screen_height != aad.h ||
      (unsigned long) b->h3pixelSize != aad.bpp || !info->lfbPtr ||
      (unsigned long) info->strideInBytes < aad.w * aad.bpp) {
    hwcAafLogDump(0, "dump: %s:%lu frame %lu REFUSED - the frame is not the one armed (%lux%lu "
                  "x%lu, stride %lu)", aad.trigger, n, aad.frame,
                  (unsigned long) gc->state.screen_width, (unsigned long) gc->state.screen_height,
                  (unsigned long) b->h3pixelSize, (unsigned long) info->strideInBytes);
    return AAD_SKIPPED;
  }
  /* the precondition, again, before the read: exactly what the open saw, and
   * the back buffer of THIS frame (the indices cycle at every swap) inside it */
  c = (unsigned long) gc->backBuffer;
  aad.lay.backStart = c < 3 ? (unsigned long) b->buffInfo.colBuffStart0[c] : 0UL;
  aad.lay.backEnd = c < 3 ? (unsigned long) b->buffInfo.colBuffEnd0[c] : 0UL;
  if (aad.shape != H5AAD_SHAPE_PLAIN) {
    aadReadPre(b, &aad.preNow, "trigger - AA read controls, config reads every chip");
    why = h5AadPreWhyNot(aad.shape, &aad.preNow, &aad.lay, buf, sizeof buf);
    if (!why && !aadSamePre(&aad.preNow, &aad.preOpen))
      why = "they differ from the values read at the open";
    if (why) {
      hwcAafLogDump(1, "dump: %s:%lu frame %lu REFUSED - the AA read controls are not the proven "
                    "state: %s - the dump read NOTHING, and this READ lock is given back and "
                    "refused: the engine's own read does not happen either", aad.trigger, n,
                    aad.frame, why);
      _snprintf(st, sizeof st, "the AA read controls before a read are not the vendor recipe's: %s",
                why);
      st[sizeof st - 1] = '\0';
      aadGuard(gc, st);
      return AAD_UNSAFE;
    }
  } else
    memset(&aad.preNow, 0, sizeof aad.preNow);

  /* the frame: the loads fxDDReadPixels8888 makes - inside the lock nothing
   * else is read but the precondition above (the registers come after the
   * unlock, aadReadRegs) */
  memset(aad.ioRead, 0, sizeof aad.ioRead);
  memset(aad.cfgRead, 0, sizeof aad.cfgRead);
  aad.lfbStride = (unsigned long) info->strideInBytes;
  aad.lfbOff = (unsigned long) info->lfbPtr - (unsigned long) gc->rawLfb;
  aadStep("dump: LFB copy - rows bottom-up, one load per pixel (reg=lfbPtr-rawLfb val=stride)",
          aad.lfbOff, aad.lfbStride);
  h5AadCopy((const unsigned char *) info->lfbPtr, aad.lfbStride, aad.w, aad.h, aad.bpp, aad.pix);
  aadStep("dump: LFB copy done (reg=width val=height)", aad.w, aad.h);

  /* what the headers record */
  aad.front = (unsigned long) gc->frontBuffer;
  aad.back = (unsigned long) gc->backBuffer;
  aad.cur = (unsigned long) gc->curBuffer;
  aad.rowIdx = (unsigned long) gc->sampleOffsetIndex;
  for (row = 0; row < 8; row++) {
    aad.rowX[row] = (unsigned long) _GlideRoot.environment.aaXOffset[aad.rowIdx][row];
    aad.rowY[row] = (unsigned long) _GlideRoot.environment.aaYOffset[aad.rowIdx][row];
  }
  aad.aaDisable = (unsigned long) gc->state.grEnableArgs.aaMultisampleDisableCount;
  aad.originLL = aadOriginLL(gc);  /* the origin this frame was drawn with */
  aad.tick = (unsigned long) GetTickCount();
  GetLocalTime(&aad.when);
  aad.pending = 1;
  aad.pendingLock = lockMode;
  aad.dumps++;                    /* counted at the capture: a write that fails is not retried */
  return AAD_CAPTURED;
}

/* ---- the registers (REGS >= 1): after the READ lock is released, every one a
 * read - the video registers do not change within a frame ----------------------- */

static void
aadReadRegs(GrGC *gc)
{
  hwcBoardInfo *b = gc->bInfo;
  unsigned long c, i;
  char st[160];
  if (aad.regs < 1)
    return;
  if (!aad.slaveGate) {           /* the arming refused this; said again, never guessed */
    hwcAafLogDump(1, "dump: register reads SKIPPED - REGS %d without Diag\\AaDumpSlaveRegs = 1",
                  aad.regs);
    return;
  }
  for (c = 0; c < b->pciInfo.numChips && c < AAD_CHIPS; c++) {
    for (i = 0; i < AAD_IO_N; i++)
      if ((c ? aadIoRegs[i].tierSlave : aadIoRegs[i].tierMaster) <= aad.regs) {
        _snprintf(st, sizeof st, "dump: register read - chip %lu video IO %s (reg=chip val=offset)", c,
                  aadIoRegs[i].name);
        st[sizeof st - 1] = '\0';
        aadStep(st, c, aadIoRegs[i].off);
        aad.ioRead[c][i] = aadIoRead(b, c, aadIoRegs[i].off, &aad.io[c][i]);
      }
    for (i = 0; i < AAD_CFG_N; i++)
      if ((c ? aadCfgRegs[i].tierSlave : aadCfgRegs[i].tierMaster) <= aad.regs) {
        _snprintf(st, sizeof st, "dump: register read - chip %lu config %s (reg=chip val=offset)", c,
                  aadCfgRegs[i].name);
        st[sizeof st - 1] = '\0';
        aadStep(st, c, aadCfgRegs[i].off);
        aad.cfg[c][i] = hwcReadConfigRegister(b, (FxU32) c, (FxU32) aadCfgRegs[i].off);
        aad.cfgRead[c][i] = 1;
      }
  }
  hwcAafLogDump(1, "dump: register reads done (REGS %d)", aad.regs);
}

/* ---- the files ------------------------------------------------------------------- */

static int
aadPut(const char *path, const void *data, unsigned long n, char *errBuf, unsigned long errSize)
{
  HANDLE h;
  DWORD done = 0;
  int ok;
  h = CreateFileA(path, GENERIC_WRITE, FILE_SHARE_READ, NULL, CREATE_NEW, FILE_ATTRIBUTE_NORMAL,
                  NULL);
  if (h == INVALID_HANDLE_VALUE) {
    _snprintf(errBuf, errSize, "cannot create %s (error %lu)", path, (unsigned long) GetLastError());
    errBuf[errSize - 1] = '\0';
    return 0;
  }
  ok = aad.write(h, data, (DWORD) n, &done, NULL) && done == (DWORD) n;
  if (ok)
    FlushFileBuffers(h);
  else {
    _snprintf(errBuf, errSize, "wrote %lu of %lu bytes to %s (error %lu)", (unsigned long) done,
              n, path, (unsigned long) GetLastError());
    errBuf[errSize - 1] = '\0';
  }
  CloseHandle(h);
  return ok;
}

/* the fields every header carries */
static void
aadJsCommon(h5AadJs *j, GrGC *gc, const char *kind, unsigned int crc)
{
  char t[40];
  _snprintf(t, sizeof t, "%04u-%02u-%02u %02u:%02u:%02u.%03u", (unsigned) aad.when.wYear,
            (unsigned) aad.when.wMonth, (unsigned) aad.when.wDay, (unsigned) aad.when.wHour,
            (unsigned) aad.when.wMinute, (unsigned) aad.when.wSecond,
            (unsigned) aad.when.wMilliseconds);
  t[sizeof t - 1] = '\0';
  h5AadJsS(j, "format", "retro-aadump 1");
  h5AadJsS(j, "kind", kind);
  h5AadJsU(j, "frame", aad.frame);
  h5AadJsS(j, "trigger", aad.trigger);
  h5AadJsU(j, "trigger_n", aad.trigN);
  h5AadJsU(j, "swaps", aad.swaps);
  h5AadJsU(j, "locks", aad.locks);
  h5AadJsU(j, "width", aad.w);
  h5AadJsU(j, "height", aad.h);
  h5AadJsU(j, "bpp", aad.bpp * 8UL);
  h5AadJsU(j, "bytes_per_pixel", aad.bpp);
  h5AadJsS(j, "layout", aad.bpp == 4 ? "BGRA8888" : "RGB565_LE");
  h5AadJsS(j, "rows", "top_down");
  h5AadJsU(j, "stride", aad.w * aad.bpp);
  h5AadJsU(j, "lfb_stride", aad.lfbStride);
  h5AadJsX(j, "lfb_offset", aad.lfbOff);
  h5AadJsS(j, "read_order", "memory rows bottom-up (H-1 .. 0), one load per pixel");
  h5AadJsS(j, "read", "grLfbLock(GR_LFB_READ_ONLY, GR_BUFFER_BACKBUFFER, GR_LFBWRITEMODE_ANY, "
                      "GR_ORIGIN_UPPER_LEFT, FXFALSE)");
  h5AadJsS(j, "buffer", "back");
  h5AadJsU(j, "buffer_index", aad.back);
  h5AadJsU(j, "front_index", aad.front);
  h5AadJsU(j, "cfg", aad.shape == H5AAD_SHAPE_CFG6 ? 6UL : aad.shape == H5AAD_SHAPE_CFG7 ? 7UL
                     : aad.shape == H5AAD_SHAPE_CFG8 ? 8UL : 0UL);
  h5AadJsU(j, "chips", (unsigned long) gc->chipCount);
  h5AadJsU(j, "pixel_sample", (unsigned long) gc->grPixelSample);
  h5AadJsU(j, "sli", (unsigned long) gc->sliCount);
  h5AadJsU(j, "samples_per_chip", (unsigned long) gc->grSamplesPerChip);
  h5AadJsU(j, "analog", (unsigned long) gc->bInfo->h3analogSli);
  h5AadJsS(j, "origin", aad.originLL ? "lower-left" : "upper-left");      /* as drawn */
  h5AadJsS(j, "origin_at_open", aad.originLLOpen ? "lower-left" : "upper-left");
  h5AadJsS(j, "merge", h5AadShapeMerge(aad.shape));
  if (crc || !strcmp(kind, "glide_readback") || !strncmp(kind, "chip", 4)) {
    char x[12];
    _snprintf(x, sizeof x, "0x%08x", crc);
    x[sizeof x - 1] = '\0';
    h5AadJsS(j, "crc32", x);
    h5AadJsU(j, "bytes", aad.pixBytes);
  }
  h5AadJsU(j, "pid", (unsigned long) GetCurrentProcessId());
  h5AadJsS(j, "tag", aad.tag);
  h5AadJsS(j, "time", t);
  h5AadJsS(j, "glide", "retro3dfx-aafscan (gaadump.c)");
}

/* the jitter row and what chip 0 renders with */
static void
aadJsJitter(h5AadJs *j, GrGC *gc)
{
  unsigned long i, c, rx[8], ry[8];
  for (i = 0; i < 8; i++) {
    rx[i] = aad.rowX[i];
    ry[i] = aad.rowY[i];
  }
  h5AadJsOpen(j, "jitter", '{');
  h5AadJsU(j, "row", aad.rowIdx);
  h5AadJsOpen(j, "x", '[');
  for (i = 0; i < 8; i++)
    h5AadJsU(j, 0, rx[i]);
  h5AadJsClose(j, ']');
  h5AadJsOpen(j, "y", '[');
  for (i = 0; i < 8; i++)
    h5AadJsU(j, 0, ry[i]);
  h5AadJsClose(j, ']');
  h5AadJsOpen(j, "aactrl", '[');
  for (c = 0; c < (unsigned long) gc->chipCount && c < AAD_CHIPS; c++)
    h5AadJsX(j, 0, h5AafAaCtrl(rx, ry, c, 1, gc->enableSecondaryBuffer ? 1 : 0));
  h5AadJsClose(j, ']');
  h5AadJsOpen(j, "s16", '[');      /* each chip's primary sample, screen px * 16 (y down) */
  for (c = 0; c < (unsigned long) gc->chipCount && c < AAD_CHIPS; c++) {
    h5AadJsOpen(j, 0, '[');
    h5AadJsI(j, 0, h5AadS16(rx[(2 * c) % 8], 0, aad.originLL));
    h5AadJsI(j, 0, h5AadS16(ry[(2 * c) % 8], 1, aad.originLL));
    h5AadJsClose(j, ']');
  }
  h5AadJsClose(j, ']');
  h5AadJsU(j, "aa_multisample_disable_count", aad.aaDisable);
  h5AadJsB(j, "aa_clip", _GlideRoot.environment.aaClip ? 1 : 0);
  h5AadJsI(j, "aaf_lod_quarters", (long) _grAafLodAdd);
  h5AadJsClose(j, '}');
}

static void
aadWrite(GrGC *gc, int readRegs)
{
  char path[320], what[16], err[400];
  unsigned int crc;
  h5AadJs js;
  int asVerdict, ok = 1;
  unsigned long wantX, wantY, c, i;
  hwcBoardInfo *b = gc->bInfo;

  aad.pending = 0;
  if (readRegs)
    aadReadRegs(gc);
  else if (aad.regs >= 1)
    hwcAafLogDump(0, "dump: frame %lu - the registers are NOT read (written at the close: no "
                  "hardware access there)", aad.frame);
  crc = h5AadCrc32(0, aad.pix, aad.pixBytes);

  /* the read-back: always */
  h5AadName(path, sizeof path, aad.dir, aad.frame, "glide_readback", ".raw");
  if (!aadPut(path, aad.pix, aad.pixBytes, err, sizeof err)) {
    hwcAafLogDump(1, "dump: frame %lu NOT WRITTEN - %s", aad.frame, err);
    return;
  }
  hwcAafLogDump(0, "dump: wrote %s (%lu bytes, crc32 %08x)", path, aad.pixBytes, crc);
  h5AadJsInit(&js, aadJsBuf, sizeof aadJsBuf);
  h5AadJsOpen(&js, 0, '{');
  aadJsCommon(&js, gc, "glide_readback", crc);
  h5AadName(path, sizeof path, "", aad.frame, "glide_readback", ".raw");
  h5AadJsS(&js, "raw", path);
  aadJsJitter(&js, gc);
  h5AadJsClose(&js, '}');
  h5AadName(path, sizeof path, aad.dir, aad.frame, "glide_readback", ".json");
  if (js.overflow || !aadPut(path, aadJsBuf, js.len, err, sizeof err)) {
    hwcAafLogDump(1, "dump: frame %lu header NOT WRITTEN - %s", aad.frame,
                  js.overflow ? "the header overflowed its buffer" : err);
    ok = 0;
  }

  /* the chip file: where the read is one chip's buffer and chip 0 holds the
   * sample RETRO_GLIDE_AA_DUMP_AS names */
  asVerdict = h5AadAsCheck(aad.shape, (unsigned long) gc->sliCount, aad.asLayout, aad.asChip,
                           aad.originLL, aad.rowX[0], aad.rowY[0], &wantX, &wantY);
  if (asVerdict == H5AAD_AS_NOCHIP)
    hwcAafLogDump(0, "dump: frame %lu - no chip file: the read is %s", aad.frame,
                  h5AadShapeMerge(aad.shape));
  else if (asVerdict == H5AAD_AS_MISMATCH)
    hwcAafLogDump(1, "dump: frame %lu - NO chip file: RETRO_GLIDE_AA_DUMP_AS=%s:%lu wants chip 0 "
                  "at x=%02lx y=%02lx (%s origin) and it carries x=%02lx y=%02lx - set "
                  "FX_GLIDE_AA4_OFFSET_X0/_Y0 to that sample's strings", aad.frame,
                  h5AadAsName(aad.asLayout), aad.asChip, wantX, wantY,
                  aad.originLL ? "lower-left" : "upper-left", aad.rowX[0], aad.rowY[0]);
  else {
    _snprintf(what, sizeof what, "chip%lu", aad.asChip);
    what[sizeof what - 1] = '\0';
    h5AadName(path, sizeof path, aad.dir, aad.frame, what, ".raw");
    if (!aadPut(path, aad.pix, aad.pixBytes, err, sizeof err)) {
      hwcAafLogDump(1, "dump: frame %lu chip file NOT WRITTEN - %s", aad.frame, err);
      ok = 0;
    } else {
      hwcAafLogDump(0, "dump: wrote %s (%lu bytes, crc32 %08x) - stands for %s:%lu", path,
                    aad.pixBytes, crc, h5AadAsName(aad.asLayout), aad.asChip);
      h5AadJsInit(&js, aadJsBuf, sizeof aadJsBuf);
      h5AadJsOpen(&js, 0, '{');
      aadJsCommon(&js, gc, what, crc);
      h5AadName(path, sizeof path, "", aad.frame, what, ".raw");
      h5AadJsS(&js, "raw", path);
      h5AadJsU(&js, "chip", aad.asChip);
      h5AadJsU(&js, "source_chip", 0);
      {
        char sf[32];
        _snprintf(sf, sizeof sf, "%s:%lu", h5AadAsName(aad.asLayout), aad.asChip);
        sf[sizeof sf - 1] = '\0';
        h5AadJsS(&js, "stands_for", sf);
      }
      h5AadJsB(&js, "stands_for_checked", aad.asLayout != H5AAD_AS_OWN);
      h5AadJsOpen(&js, "sample", '{');
      h5AadJsU(&js, "reg_x", aad.rowX[0]);
      h5AadJsU(&js, "reg_y", aad.rowY[0]);
      h5AadJsI(&js, "s16_x", h5AadS16(aad.rowX[0], 0, aad.originLL));
      h5AadJsI(&js, "s16_y", h5AadS16(aad.rowY[0], 1, aad.originLL));
      h5AadJsClose(&js, '}');
      aadJsJitter(&js, gc);
      h5AadJsClose(&js, '}');
      h5AadName(path, sizeof path, aad.dir, aad.frame, what, ".json");
      if (js.overflow || !aadPut(path, aadJsBuf, js.len, err, sizeof err)) {
        hwcAafLogDump(1, "dump: frame %lu chip header NOT WRITTEN - %s", aad.frame,
                      js.overflow ? "the header overflowed its buffer" : err);
        ok = 0;
      }
    }
  }

  /* every register read, the layout, the gamma */
  h5AadJsInit(&js, aadJsBuf, sizeof aadJsBuf);
  h5AadJsOpen(&js, 0, '{');
  aadJsCommon(&js, gc, "regs", 0);
  h5AadJsU(&js, "regs_level", (unsigned long) aad.regs);
  aadJsJitter(&js, gc);
  h5AadJsOpen(&js, "precondition", '{');
  h5AadJsB(&js, "ok", 1);
  h5AadJsS(&js, "rule", aad.shape == H5AAD_SHAPE_CFG6 ? "cfg 6: READ_EN + DIV4 on every chip, "
           "base = tile mark, depth aperture = the aux buffer" : aad.shape == H5AAD_SHAPE_PLAIN
           ? "no multi-chip AA: none" : "cfg 7/8: READ_EN on chips 0/1 only, DIV4, depth "
           "aperture = [tile mark, total memory)");
  for (i = 0; i < 2; i++) {
    const h5AadPre *p = i ? &aad.preNow : &aad.preOpen;
    h5AadJsOpen(&js, i ? "trigger" : "open", '{');
    h5AadJsOpen(&js, "cfgAALfbCtrl", '[');
    for (c = 0; c < p->chips; c++)
      h5AadJsX(&js, 0, p->aaLfbCtrl[c]);
    h5AadJsClose(&js, ']');
    h5AadJsOpen(&js, "cfgAADepthBufferAperture", '[');
    for (c = 0; c < p->chips; c++)
      h5AadJsX(&js, 0, p->aaDepth[c]);
    h5AadJsClose(&js, ']');
    h5AadJsClose(&js, '}');
  }
  h5AadJsClose(&js, '}');
  h5AadJsB(&js, "slave_regs_gate", aad.slaveGate);
  h5AadJsOpen(&js, "chip", '[');
  for (c = 0; c < b->pciInfo.numChips && c < AAD_CHIPS; c++) {
    h5AadJsOpen(&js, 0, '{');
    h5AadJsU(&js, "chip", c);
    h5AadJsOpen(&js, "at_open", '{');   /* read by the open (the 2X / scaler checks) */
    if (aad.openProcRead[c])
      h5AadJsX(&js, "vidProcCfg", aad.openProc[c]);
    h5AadJsClose(&js, '}');
    h5AadJsOpen(&js, "io", '{');
    for (i = 0; i < AAD_IO_N; i++)
      if (aad.ioRead[c][i])
        h5AadJsX(&js, aadIoRegs[i].name, aad.io[c][i]);
    h5AadJsClose(&js, '}');
    h5AadJsOpen(&js, "cfg", '{');
    for (i = 0; i < AAD_CFG_N; i++)
      if (aad.cfgRead[c][i])
        h5AadJsX(&js, aadCfgRegs[i].name, aad.cfg[c][i]);
    if (c < aad.preNow.chips) {
      h5AadJsX(&js, "cfgAALfbCtrl", aad.preNow.aaLfbCtrl[c]);
      h5AadJsX(&js, "cfgAADepthBufferAperture", aad.preNow.aaDepth[c]);
    }
    h5AadJsClose(&js, '}');
    h5AadJsClose(&js, '}');
  }
  h5AadJsClose(&js, ']');
  h5AadJsOpen(&js, "software", '{');
  h5AadJsU(&js, "xres", (unsigned long) b->vidInfo.xRes);
  h5AadJsU(&js, "yres", (unsigned long) b->vidInfo.yRes);
  h5AadJsU(&js, "h3Mem_mb", (unsigned long) b->h3Mem);
  h5AadJsX(&js, "tile_mark", aad.lay.tileMark);
  h5AadJsX(&js, "total_memory", aad.lay.total);
  h5AadJsX(&js, "back_start", aad.lay.backStart);
  h5AadJsX(&js, "back_end", aad.lay.backEnd);
  h5AadJsX(&js, "secondary", aad.lay.secondary);
  h5AadJsX(&js, "aux_lfb_start", aad.lay.auxLfbStart);
  h5AadJsX(&js, "aux_lfb_end", aad.lay.auxLfbEnd);
  h5AadJsU(&js, "buf_stride_in_tiles", (unsigned long) b->buffInfo.bufStrideInTiles);
  h5AadJsU(&js, "buf_lfb_stride", (unsigned long) b->buffInfo.bufLfbStride);
  h5AadJsU(&js, "buf_size", (unsigned long) b->buffInfo.bufSize);
  h5AadJsU(&js, "n_col_buffers", (unsigned long) b->buffInfo.nColBuffers);
  h5AadJsU(&js, "enable_2nd_buffer", (unsigned long) b->buffInfo.enable2ndbuffer);
  h5AadJsU(&js, "cur_buffer", aad.cur);
  h5AadJsU(&js, "nway_sli", (unsigned long) b->h3nwaySli);
  h5AadJsU(&js, "sli_band_height", (unsigned long) b->h3sliBandHeight);
  h5AadJsS(&js, "origin_at_open", aad.originLLOpen ? "lower-left" : "upper-left");
  h5AadJsS(&js, "origin_drawn", aad.originLL ? "lower-left" : "upper-left");
  h5AadJsS(&js, "SSTH3_OVERLAYMODE", aad.envOverlay[0] ? aad.envOverlay : 0);
  h5AadJsB(&js, "attended", aad.attended);
  h5AadJsB(&js, "envelope_off", aad.envelopeOff);
  h5AadJsB(&js, "aaf_on", hwcAafOn ? 1 : 0);
  h5AadJsB(&js, "aaf_filter_running", hwcAafFilterRunning(b));
  h5AadJsClose(&js, '}');
  h5AadJsOpen(&js, "gamma", '{');
  h5AadJsB(&js, "loaded", hwcAadDac[0] != 0);
  h5AadJsU(&js, "v56k_dac_fix", (unsigned long) hwcAadDac[1]);
  h5AadJsU(&js, "dac_base", (unsigned long) hwcAadDac[2]);
  h5AadJsU(&js, "dac_failed", (unsigned long) hwcAadDac[3]);
  h5AadJsS(&js, "FX_GLIDE_BRIGHTNESS", aad.envBright[0] ? aad.envBright : 0);
  h5AadJsS(&js, "FX_GLIDE_CONTRAST", aad.envContrast[0] ? aad.envContrast : 0);
  h5AadJsS(&js, "FX_GLIDE_V56K_DAC_FIX", aad.envDacFix[0] ? aad.envDacFix : 0);
  for (i = 0; i < 3; i++) {
    const FxU32 *ramp = i == 0 ? gss_red : i == 1 ? gss_green : gss_blue;
    h5AadJsOpen(&js, i == 0 ? "ramp_r" : i == 1 ? "ramp_g" : "ramp_b", '[');
    for (c = 0; c < 256; c++)
      h5AadJsU(&js, 0, (unsigned long) (ramp[c] & 0xffUL));
    h5AadJsClose(&js, ']');
  }
  h5AadJsClose(&js, '}');
  h5AadJsClose(&js, '}');
  h5AadName(path, sizeof path, aad.dir, aad.frame, "regs", ".json");
  if (js.overflow || !aadPut(path, aadJsBuf, js.len, err, sizeof err)) {
    hwcAafLogDump(1, "dump: frame %lu register file NOT WRITTEN - %s", aad.frame,
                  js.overflow ? "the file overflowed its buffer" : err);
    ok = 0;
  }
  hwcAafLogDump(1, "dump: frame %lu %s (%s:%lu, %lu of %lu dump(s) this process)", aad.frame,
                ok ? "DONE" : "INCOMPLETE - see above", aad.trigger, aad.trigN, aad.dumps, aad.max);
}

/* ---- the hooks --------------------------------------------------------------------- */

/* grLfbLock, on its way out: rv is what Glide granted */
FxBool
_grAadLock(FxBool rv, GrLock_t type, GrBuffer_t buffer, GrLfbWriteMode_t writeMode,
           GrOriginLocation_t origin, FxBool pixelPipeline, GrLfbInfo_t *info)
{
  GR_DCL_GC;
  /* the guard: an open whose AA LFB read the dump found unsafe reads nothing -
   * any READ lock of it (NOIDLE too) is given back at once and refused */
  if (rv && aad.guardGc && gc == aad.guardGc && !aad.inOwnLock &&
      (type & ~GR_LFB_NOIDLE) == GR_LFB_READ_ONLY)
    return aadRefuseRead(buffer);
  if (!rv || !aad.gc || gc != aad.gc || aad.inOwnLock || !info)
    return rv;
  /* the ICD's read and nothing else: an idle READ lock of the back buffer,
   * any format, upper-left, no pixel pipeline (fxdd.c fxDDReadPixels8888) */
  if (type != GR_LFB_READ_ONLY || buffer != GR_BUFFER_BACKBUFFER ||
      writeMode != GR_LFBWRITEMODE_ANY || origin != GR_ORIGIN_UPPER_LEFT || pixelPipeline)
    return rv;
  aad.locks++;
  if (aad.at.kind != H5AAD_AT_LOCK || !h5AadAtHits(&aad.at, H5AAD_AT_LOCK, aad.locks))
    return rv;
  if (aad.pending) {
    hwcAafLogDump(0, "dump: lock:%lu - a capture is still waiting for its unlock: skipped",
                  aad.locks);
    return rv;
  }
  if (aad.dumps >= aad.max) {
    hwcAafLogDump(0, "dump: lock:%lu - %lu dump(s) made this process (RETRO_GLIDE_AA_DUMP_MAX): "
                  "skipped", aad.locks, aad.dumps);
    return rv;
  }
  if (aadCapture(gc, info, 1, aad.locks) == AAD_UNSAFE)
    return aadRefuseRead(buffer);   /* nothing was read: the engine reads nothing either */
  return rv;
}

/* grLfbUnlock, on its way out */
FxBool
_grAadUnlock(FxBool rv, GrLock_t type, GrBuffer_t buffer)
{
  GR_DCL_GC;
  if (!aad.gc || gc != aad.gc || aad.inOwnLock || !aad.pending || !aad.pendingLock)
    return rv;
  if ((type & ~GR_LFB_NOIDLE) == GR_LFB_READ_ONLY && buffer == GR_BUFFER_BACKBUFFER)
    aadWrite(gc, 1);
  return rv;
}

/* grBufferSwap, at its top: count the frame; swap:<n> dumps here */
void
_grAadSwap(GrGC *gc)
{
  GrLfbInfo_t info;
  FxBool got;

  if (!aad.gc || gc != aad.gc)
    return;
  if (aad.pending)
    aadWrite(gc, 1);              /* a lock capture whose unlock never matched */
  aad.swaps++;
  if (aad.at.kind != H5AAD_AT_SWAP || !h5AadAtHits(&aad.at, H5AAD_AT_SWAP, aad.swaps))
    return;
  if (aad.dumps >= aad.max) {
    hwcAafLogDump(0, "dump: swap:%lu - %lu dump(s) made this process (RETRO_GLIDE_AA_DUMP_MAX): "
                  "skipped", aad.swaps, aad.dumps);
    return;
  }
  if (gc->windowed || gc->lockPtrs[GR_LFB_READ_ONLY] != (unsigned long) -1 ||
      gc->lockPtrs[GR_LFB_WRITE_ONLY] != (unsigned long) -1) {
    hwcAafLogDump(0, "dump: swap:%lu REFUSED - %s", aad.swaps,
                  gc->windowed ? "windowed" : gc->lockPtrs[GR_LFB_READ_ONLY] != (unsigned long) -1
                  ? "the application holds a READ lock"
                  : "the application holds a WRITE lock (a READ lock would change the lfbMode it "
                    "writes through)");
    return;
  }
  if (aad.guardGc == gc) {
    hwcAafLogDump(0, "dump: swap:%lu REFUSED - the guard is set: %s", aad.swaps, aad.guardWhy);
    return;
  }
  /* the ICD's own lock, exactly its arguments */
  aadStep("dump: swap - grLfbLock READ BACK ANY UPPER_LEFT (the ICD's)", aad.swaps, 0);
  memset(&info, 0, sizeof info);
  info.size = sizeof(info);
  aad.inOwnLock = 1;
  got = grLfbLock(GR_LFB_READ_ONLY, GR_BUFFER_BACKBUFFER, GR_LFBWRITEMODE_ANY,
                  GR_ORIGIN_UPPER_LEFT, FXFALSE, &info);
  aad.inOwnLock = 0;
  if (!got) {
    hwcAafLogDump(1, "dump: swap:%lu REFUSED - Glide did not grant the READ lock", aad.swaps);
    return;
  }
  (void) aadCapture(gc, &info, 0, aad.swaps);   /* UNSAFE: the guard is set, the lock goes back */
  aad.inOwnLock = 1;
  grLfbUnlock(GR_LFB_READ_ONLY, GR_BUFFER_BACKBUFFER);
  aad.inOwnLock = 0;
  aadStep("dump: swap - grLfbUnlock returned", aad.swaps, 0);
  if (aad.pending)
    aadWrite(gc, 1);
}

/* grSstWinClose, before anything else: nothing of gc is read unless it is the
 * armed context (a pointer compare) */
void
_grAadClose(GrGC *gc)
{
  if (aad.guardGc && gc == aad.guardGc) {
    hwcAafLogDump(0, "dump: close - the guard refused %lu READ lock(s) of this open (%s)",
                  aad.guardRefused, aad.guardWhy);
    aad.guardGc = NULL;
    aad.guardRefused = 0;
  }
  if (!aad.gc || gc != aad.gc)
    return;
  if (aad.pending)
    aadWrite(gc, 0);              /* may be DLL_PROCESS_DETACH: no hardware access */
  hwcAafLogDump(0, "dump: close - %lu swap(s), %lu matching READ lock(s) this open; %lu dump(s) "
                "this process", aad.swaps, aad.locks, aad.dumps);
  aadDropBuffer();
  aad.gc = NULL;
  aad.pending = 0;
}
