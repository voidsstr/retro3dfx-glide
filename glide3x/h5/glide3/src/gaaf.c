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
** gaaf.c - [retro3dfx AAF] the glide3 half of the anti-aliasing resolve
** filters (FX_GLIDE_AA_FILTER, FX_GLIDE_AA_LOD_BIAS, FX_GLIDE_AA8_ROOKS; the
** decisions are minihwc/h5aafilter.h, the scalers minihwc/hwcaaf.c):
**   - this open's jitter: the table's row is written over the row Glide picked
**     for the open (gc->sampleOffsetIndex - row 5, 11 or 12), so every place
**     that programs aaCtrl from that row (the open, grEnable(GR_AA_MULTI_SAMPLE),
**     a texture-buffer render's way back) programs the filter's samples; the
**     row Glide had is put back at the close and before the next open (the
**     table is process memory: putting it back is always safe). Quincunx 1.1's
**     _grQuincunxSetup / _grQuincunxRestoreJitter did the same (GPL patch,
**     github.com/mikepedo/Quincunx-Anti-Aliasing-for-3dfx-Voodoo5-5500);
**   - FX_GLIDE_AA_CLIP off for a filtered open unless the user set it (Quincunx
**     1.1: the clip keeps row 0 and column 0 undrawn, which a corner-sampled,
**     filtered layer turns into a dark first line);
**   - the LOD bias grTexLodBiasValue adds while the open renders AA;
**   - at every buffer swap: GR_AA_MULTI_SAMPLE disabled by the application
**     takes the filter off, enabled puts it back (Quincunx 1.2's roadmap item
**     1; once per frame, so an application that toggles around its HUD every
**     frame costs a compare, and the filter follows the state at the swap).
** Unset switches: hwcAafOn is 0 and none of this runs.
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
#include "hwcaaf.h"
#include "h5aafilter.h"

FxI32 _grAafLodAdd;             /* quarter steps grTexLodBiasValue adds while AA */

#define AAF_ROWS 15             /* _GlideRoot.environment.aaXOffset[15][8] */
static FxI32  aafRow = -1;      /* the row this process wrote over, -1 none */
static FxU32  aafSavedX[8], aafSavedY[8];
static FxBool aafClipSaved, aafClipValue;

/* the row and the clip as they were before the last open that changed them */
static void
aafTablesBack(void)
{
  FxU32 i;
  if (aafRow >= 0) {
    for (i = 0; i < 8; i++) {
      _GlideRoot.environment.aaXOffset[aafRow][i] = aafSavedX[i];
      _GlideRoot.environment.aaYOffset[aafRow][i] = aafSavedY[i];
    }
    aafRow = -1;
  }
  if (aafClipSaved) {
    _GlideRoot.environment.aaClip = aafClipValue;
    aafClipSaved = FXFALSE;
  }
  _grAafLodAdd = 0;
}

/* grSstWinOpenExt, right after hwcInitVideo succeeded and before aaCtrl is
 * programmed from the row */
void
_grAafOpen(GrGC *gc)
{
  hwcAafOpenT o;
  FxU32 i, c, row, src;
  char name[32], line[600];
  unsigned long used;

  aafTablesBack();
  if (!hwcAafOpen(gc->bInfo, gc->chipCount, gc->grPixelSample, gc->sliCount,
                  gc->grSamplesPerChip, gc->state.origin == GR_ORIGIN_LOWER_LEFT,
                  _GlideRoot.environment.taaToggleKey != 0, &o))
    return;
  _grAafLodAdd = o.lodQuarters;
  if (!o.jitter)
    return;

  row = (FxU32) gc->sampleOffsetIndex;
  if (row >= AAF_ROWS || o.chips == 0) {
    /* cannot happen for the layouts h5aafilter.h covers (rows 2/5, 8/11,
     * 9/12); never write past the table, and never leave a filter running
     * on the stock samples */
    hwcAafLog("jitter: row %lu is not a table row - the filter is taken off again",
              (unsigned long) row);
    hwcAafRestore(gc->bInfo, "jitter row refused");
    return;
  }
  for (i = 0; i < 8; i++) {
    aafSavedX[i] = _GlideRoot.environment.aaXOffset[row][i];
    aafSavedY[i] = _GlideRoot.environment.aaYOffset[row][i];
  }
  aafRow = (FxI32) row;
  used = 0;
  line[0] = '\0';
  for (i = 0; i < 8; i++) {
    FxU32 x = o.rowX[i], y = o.rowY[i];
    /* the entry that decides: the sample itself (8x), else the chip's
     * primary 2c (the secondary of a one-sample-per-chip layout is never
     * enabled; it carries the same value) */
    src = o.samples == 8 ? i : 2 * ((i >> 1) % o.chips);
    /* an explicit FX_GLIDE_AA{2,4,8}_OFFSET_* (calibration, r08 3.4) wins:
     * the stock row already holds it, unflipped, exactly as Glide read it */
    if (h5AafUserVar(o.samples, o.chips, 'X', src, name, sizeof name) && GETENV(name)) {
      x = aafSavedX[src];
      if (i == src && used < sizeof line - 48) {
        _snprintf(line + used, sizeof line - used, " %s", name);
        line[sizeof line - 1] = '\0';
        used += strlen(line + used);
      }
    }
    if (h5AafUserVar(o.samples, o.chips, 'Y', src, name, sizeof name) && GETENV(name)) {
      y = aafSavedY[src];
      if (i == src && used < sizeof line - 48) {
        _snprintf(line + used, sizeof line - used, " %s", name);
        line[sizeof line - 1] = '\0';
        used += strlen(line + used);
      }
    }
    _GlideRoot.environment.aaXOffset[row][i] = x;
    _GlideRoot.environment.aaYOffset[row][i] = y;
  }
  if (used)
    hwcAafLog("jitter: user offsets kept (they win over the table):%s", line);

  /* the aaCtrl word every chip gets from this row (gsst.c _grAAOffsetValue) */
  {
    unsigned long rx[8], ry[8];
    for (i = 0; i < 8; i++) {
      rx[i] = (unsigned long) _GlideRoot.environment.aaXOffset[row][i];
      ry[i] = (unsigned long) _GlideRoot.environment.aaYOffset[row][i];
    }
    used = 0;
    line[0] = '\0';
    for (c = 0; c < gc->chipCount && c < 4; c++) {
      _snprintf(line + used, sizeof line - used, "%s chip%lu x=%02lx y=%02lx aaCtrl=%08lx",
                c ? " |" : "", (unsigned long) c, rx[(c * 2) % 8], ry[(c * 2) % 8],
                h5AafAaCtrl(rx, ry, c, 1, gc->enableSecondaryBuffer ? 1 : 0));
      line[sizeof line - 1] = '\0';
      used += strlen(line + used);
    }
  }
  hwcAafLog("jitter: row %lu now carries the table's samples (%s):%s", (unsigned long) row,
            gc->state.origin == GR_ORIGIN_LOWER_LEFT ? "lower-left origin, y flipped"
                                                     : "upper-left origin", line);

  if (o.filterActive && _GlideRoot.environment.aaClip == FXTRUE && !GETENV("FX_GLIDE_AA_CLIP")) {
    aafClipValue = _GlideRoot.environment.aaClip;
    aafClipSaved = FXTRUE;
    _GlideRoot.environment.aaClip = FXFALSE;
    hwcAafLog("jitter: FX_GLIDE_AA_CLIP off for this open (row 0 and column 0 are drawn; "
              "set FX_GLIDE_AA_CLIP to choose)");
  }
}

/* grSstWinClose, before anything else - so before its own check that the
 * context is one of Glide's: nothing of gc is read unless it is */
void
_grAafClose(GrGC *gc)
{
#if GLIDE_CHECK_CONTEXT
  /* the close takes hwcResetVideo instead of hwcRestoreVideo then: the board
   * was taken over and its registers are not this program's to touch */
  if (gc >= _GlideRoot.GCs && gc <= _GlideRoot.GCs + MAX_NUM_SST &&
      gc->open && !gc->windowed && gc->lostContext && *gc->lostContext)
    hwcAafRestoreSkipped(gc->bInfo, "a lost context (alt-tab, or another program took the "
                                    "display)");
#endif
  aafTablesBack();
}

/* grBufferSwap, once per frame */
void
_grAafSwap(GrGC *gc)
{
  hwcAafSwap(gc->bInfo, gc->state.grEnableArgs.aaMultisampleDisableCount == 0);
}
