/*
** hwcaaf.h - [retro3dfx AAF] the anti-aliasing resolve filters' minihwc API
** (hwcaaf.c; the decisions are h5aafilter.h). Included by hwcaaf.c, minihwc.c
** (the close-time restore in hwcRestoreVideo) and glide3/src/gaaf.c (the
** jitter row, the LOD bias, the swap-time suspend/resume).
**
** Unset switches = the old code: hwcAafOn stays 0, every hook is
** `if (hwcAafOn) ...`, and no hardware is touched, no file is written.
*/
#ifndef HWCAAF_H_INCLUDED
#define HWCAAF_H_INCLUDED

/* 1 when FX_GLIDE_AA_FILTER, FX_GLIDE_AA_LOD_BIAS or FX_GLIDE_AA8_ROOKS holds
 * a value (known or not: an unknown one is logged); read by hwcAafEnv */
extern FxU32 hwcAafOn;

/* what an open gets back from hwcAafOpen */
typedef struct {
  FxU32 jitter;             /* 1: install rowX/rowY as this open's jitter row */
  FxU32 filterActive;       /* 1: a scaler runs the resolve (aaClip goes off) */
  FxU32 chips, samples;     /* the layout's (the calibration variable names) */
  FxU32 rowX[8], rowY[8];   /* the table's aaCtrl 3.4 fields, _grAAOffsetValue's order */
  FxI32 lodQuarters;        /* grTexLodBiasValue adds this while the open renders AA */
} hwcAafOpenT;

/* reads the switches (hwcGetenv: environment, HKCU, HKLM glide key) - called
 * once from _GlideInitEnvironment, where every FX_GLIDE_* switch is read */
void  hwcAafEnv(void);

/* after hwcInitVideo succeeded (the master's last video write is behind us):
 * decide (h5aafilter.h), check the chips, save, write, read back, roll back on
 * a mismatch, log. Returns 1 when out asks for anything (a jitter row or a
 * LOD bias). */
FxU32 hwcAafOpen(hwcBoardInfo *bInfo, FxU32 chips, FxU32 pixelSample, FxU32 sliCount,
                 FxU32 samplesPerChip, FxU32 lowerLeft, FxU32 taaArmed, hwcAafOpenT *out);

/* hwcRestoreVideo, before the SLI/AA disable: put back what the filter wrote,
 * reading the chips before and after (the close-time proof it was still on) */
void  hwcAafRestore(hwcBoardInfo *bInfo, const char *why);

/* a close that must not touch the board (not idle, a lost context): say so */
void  hwcAafRestoreSkipped(hwcBoardInfo *bInfo, const char *why);

/* grBufferSwap: wantOn = the application's GR_AA_MULTI_SAMPLE is enabled.
 * Takes the filter off (as the close does) while it is disabled, and puts it
 * back when it is enabled again - at a frame boundary, never per call */
void  hwcAafSwap(hwcBoardInfo *bInfo, FxU32 wantOn);

/* grSstOrigin after the open: this board's table row again, for the new
 * origin (the y offsets flip). Returns 0 when the open installed no table. */
FxU32 hwcAafRelayout(hwcBoardInfo *bInfo, FxU32 lowerLeft, hwcAafOpenT *out);

/* one line to the AA log (FX_GLIDE_AA_LOG, default C:\glideaa.log) and to
 * RETRO_GLIDE_MAPLOG - WriteFile on handles opened at an open, no C runtime
 * lock (it also runs at DLL_PROCESS_DETACH) */
void  hwcAafLog(const char *fmt, ...);

/* [retro3dfx AAD] begin - the per-chip AA sample dump's use of this log (gaadump.c) */
void  hwcAafLogForDump(void);               /* at Glide's init: the log's paths */
void  hwcAafLogFilesForDump(void);          /* at an open: the files */
void  hwcAafLogDump(int flush, const char *fmt, ...);
int   hwcAafFilterRunning(hwcBoardInfo *b); /* a resolve filter may be on this board */
/* [retro3dfx AAD] end */

#endif /* HWCAAF_H_INCLUDED */
