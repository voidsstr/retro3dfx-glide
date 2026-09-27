/*
** h5sliaa.h - [retro3dfx SLIAA-GUARD] the SLI/AA decisions of the h5 (VSA-100)
** Glide as pure functions: no Win32, no Glide types, no hardware access. Glide
** calls these (gpci.c, gsst.c, glfb.c, minihwc.c) and the retro-agent native
** test tests/native/test_h5_sliaa_tuple.c includes this very file, so the test
** runs the code the DLL runs.
**
** Why (the V5 6000 on .124, 2026-09-26/27): SSTH3_SLI_AA_CONFIGURATION=1 froze
** the whole box on TWO different kernels (AmigaMerlin's and ours, vcr-kmd; boot
** #18 read back HWC_SLIAA a=4 b=0x102). Glide lays the AA buffers out for all
** four chips, only then applies the control panel's "single chip", and still
** names every chip in the SLI/AA request: 4 chips, SLI off, 2-sample AA,
** analog. No kernel has a video-mux branch for that - dos_mode.c, the vendor
** W2K miniport and vcr-kmd all log it and program the other registers of all
** four chips anyway. The same late ordering is in 3dfx's own Glide; it is an
** upstream defect.
**
** Every function here only REFUSES or NARROWS. None adds a hardware access; a
** refusal happens before the access it would have guarded.
*/
#ifndef H5SLIAA_H_INCLUDED
#define H5SLIAA_H_INCLUDED

/* ---- 1. SSTH3_SLI_AA_CONFIGURATION -> environment (gpci.c) -----------------
 * The 3dfx control panel's setting, unchanged from upstream:
 *   0  single chip, no AA             1  single chip, 2-sample AA
 *   2  SLI, no AA (the default)       3  2-sample AA      4  4-sample AA
 *   5  SLI, no AA                     6  2-sample AA      7  4-sample AA
 *   8  8-sample AA
 * (upstream: 0/1 for all boards, 2-4 for 2-chip boards, 5-7 for 4-chip boards,
 * not enforced). */
static __inline void
h5SliAaConfigEnv(long cfg, unsigned long *aaSample, unsigned long *forceSingleChip)
{
  *aaSample = 0;
  *forceSingleChip = 0;
  switch (cfg) {
  case 1:
    *aaSample = 2;
    /* fall through - 1 is 0 plus 2-sample AA */
  case 0:
    *forceSingleChip = 1;
    break;
  case 3:
  case 6:
    *aaSample = 2;
    break;
  case 4:
  case 7:
    *aaSample = 4;
    break;
  case 8:
    *aaSample = 8;
    break;
  default:
    break;
  }
}

/* ---- 2. the sample count grSstWinOpen forces onto a plain format -----------
 * gsst.c: an app that asks for 15/16/32 bpp gets the AA format of the same
 * depth whose sample count the environment asks for, when the board has the
 * chips for it. Returns 1, 2, 4 or 8. */
static __inline unsigned long
h5SliAaForcedSample(unsigned long aaSample, unsigned long chipCount)
{
  if (aaSample == 8 && chipCount > 2)   /* 8xaa */
    return 8;
  if (aaSample == 4 && chipCount > 1)
    return 4;
  if (aaSample == 2)
    return 2;
  return 1;
}

/* ---- 3. the per-board SLI/AA layout (gsst.c grSstWinOpen) ------------------ */
typedef struct {
  unsigned long sliCount;       /* SLI units */
  unsigned long samplesPerChip; /* 2 = each chip holds a secondary (AA) buffer */
  unsigned long offsetIndex;    /* row of the AA jitter tables */
  int           filterD;        /* 1: the video filter still works, so a
                                 * RGB565U/RGB1555U overlay becomes ...D */
} h5SliAaLayoutT;

/* Upstream's switch, row for row. Returns 0 where upstream assigns nothing
 * (2 chips with 8 samples, 1 chip with 4 or 8, 4 chips with a sample count
 * that is not 1/2/4/8): the caller then leaves its fields as they were, as
 * upstream did. */
static __inline int
h5SliAaLayout(unsigned long chipCount, unsigned long pixelSample, long forceOldAA,
              h5SliAaLayoutT *l)
{
  l->filterD = 0;
  switch (chipCount) {
  case 4:
    switch (pixelSample) {
    case 8:  l->sliCount = 1; l->samplesPerChip = 2; l->offsetIndex = 9; return 1;
    case 4:  l->sliCount = 1; l->samplesPerChip = 1; l->offsetIndex = 8; return 1;
    case 2:
      if (!forceOldAA) {        /* 2-way SLI, 1 sample per SLI unit */
        l->sliCount = 2; l->samplesPerChip = 1; l->offsetIndex = 7; l->filterD = 1;
      } else {                  /* 4-way SLI, 2 samples per unit ("doesn't work yet") */
        l->sliCount = 4; l->samplesPerChip = 2; l->offsetIndex = 7;
      }
      return 1;
    case 1:  l->sliCount = 4; l->samplesPerChip = 1; l->offsetIndex = 0; return 1;
    }
    return 0;
  case 2:
    switch (pixelSample) {
    case 4:  l->sliCount = 1; l->samplesPerChip = 2; l->offsetIndex = 3; return 1;
    case 2:
      if (!forceOldAA) {        /* no SLI, 1 sample per chip */
        l->sliCount = 1; l->samplesPerChip = 1; l->offsetIndex = 2; l->filterD = 1;
      } else {                  /* 2 samples per SLI pair */
        l->sliCount = 2; l->samplesPerChip = 2; l->offsetIndex = 1;
      }
      return 1;
    case 1:  l->sliCount = 2; l->samplesPerChip = 1; l->offsetIndex = 0; return 1;
    }
    return 0;
  case 1:
    switch (pixelSample) {
    case 2:  l->sliCount = 1; l->samplesPerChip = 2; l->offsetIndex = 1; return 1;
    case 1:  l->sliCount = 1; l->samplesPerChip = 1; l->offsetIndex = 0; return 1;
    }
    return 0;
  default:
    l->sliCount = 1; l->samplesPerChip = 1; l->offsetIndex = 0;
    return 1;
  }
}

/* ---- 4. "single chip" with AA on a board of more than two chips ------------
 * Upstream applies forceSingleChip AFTER the layout above was chosen for the
 * whole board: on the V5 6000 cfg 1 lays 2-sample AA out as two SLI units of
 * one sample each, then drops Glide to one chip, and hwcInitVideo still sends
 * {4 chips, no SLI, 2-sample AA, analog} - the request that froze .124 on both
 * kernels. Refused here, before any buffer or hardware work.
 *
 * Refusing is the smaller, safer change than moving forceSingleChip ahead of
 * the layout: that would make cfg 1 real single-chip AA on the master of a
 * 4-chip board (Glide's per-chip PCI_OP writes of cfgVideoCtrl0/1/2 and the AA
 * LFB registers) - hardware state no Glide has ever set on this board. A
 * refusal sets nothing. 2-chip boards are unchanged (their cfg 1 request,
 * {2, no SLI, 2-sample, digital}, has a kernel branch). */
static __inline int
h5SliAaSingleChipOk(unsigned long numChips, unsigned long forceSingleChip,
                    unsigned long pixelSample)
{
  return !(forceSingleChip && pixelSample > 1 && numChips > 2);
}

/* ---- 5. analog SLI is forced on 4-way boards (minihwc.c hwcInitVideo) ------
 * Otherwise the value is left exactly as it was, as upstream left it. */
static __inline unsigned long
h5SliAaAnalog(unsigned long numChips, unsigned long analogSli)
{
  return numChips >= 4 ? 1 : analogSli;
}

/* ---- 6. does this open send HWCEXT_SLI_AA_REQUEST? (minihwc.c) -------------
 * On a Napalm board: more than one chip, and SLI, or more than 2 samples, or 2
 * samples spread over chips (no secondary buffer). Single-chip 2-sample AA
 * (a secondary buffer in one chip) is programmed by Glide's own PCI_OP loop
 * instead. */
static __inline int
h5SliAaRequestNeeded(unsigned long numChips, unsigned long nwaySli,
                     unsigned long pixelSample, unsigned long enable2ndbuffer)
{
  return numChips > 1 &&
         (nwaySli > 1 || pixelSample > 2 || (pixelSample == 2 && !enable2ndbuffer));
}

/* ---- 7. the request's chip/SLI/AA tuple -------------------------------------
 * Exactly the fields hwcInitVideo puts in ctxReq.optData.sliAAReq.ChipInfo:
 * dwChips = pciInfo.numChips, dwsliEn = nwaySli > 1, dwaaEn = pixelSample > 1,
 * dwaaSampleHigh = 1 for 4 samples, 2 for 8, dwsliAaAnalog. */
typedef struct {
  unsigned long chips, sli, aa, high, analog;
} h5SliAaTuple;

static __inline h5SliAaTuple
h5SliAaRequestTuple(unsigned long numChips, unsigned long nwaySli,
                    unsigned long pixelSample, unsigned long analog)
{
  h5SliAaTuple t;
  t.chips = numChips;
  t.sli = nwaySli > 1;
  t.aa = pixelSample > 1;
  t.high = pixelSample == 4 ? 1 : pixelSample == 8 ? 2 : 0;
  t.analog = analog;
  return t;
}

/* ---- 8. the combinations a kernel can actually program ---------------------
 * One row per video-mux branch of vcr-kmd's video_mux()
 * (voodoo-cleanroom/vcr-kmd/miniport/vcrmp_sli.c), which ports dos_mode.c
 * hwcSetSLIAAMode (D: lines below) and matches the vendor W2K miniport's list.
 * A tuple with no row gets no cfgVideoCtrl0/1/2 from ANY of them, while every
 * other SLI/AA register of every chip is still programmed.
 *
 * Normalised as the kernel reads a request: the sample field only counts with
 * AA, and a request with neither SLI nor AA is a disable, never a mode.
 *
 * NARROWER than video_mux() by the kernel safety net's input checks
 * (vcr_sli_combo_ok, vcr-kmd 412b03c), so Glide and the kernel it runs on agree
 * shape for shape:
 *   - 1 chip: 2-sample AA only (the branch ignores the sample field, so a
 *     4/8-sample request would be programmed as 2-sample);
 *   - 2 chips without SLI: 2 or 4 samples, never 8 (the 4-sample branches test
 *     the field as a boolean, so 8 would be programmed as 4 samples over a
 *     buffer layout Glide never chose - upstream's per-board switch has no
 *     2-chip 8-sample row).
 * Glide sends none of those six from any control-panel setting; the table
 * only refuses them. The retro-agent test test_h5_sliaa_tuple.c runs
 * vcrmp_sli.c itself over every tuple: it requires this table to equal the
 * kernel's set when the kernel carries vcr_sli_combo_ok, and before that to be
 * video_mux()'s set minus exactly those six. */
#define H5SLIAA_ANY     0xffUL     /* any value */

static __inline int
hwcSliAaTupleSupported(unsigned long chips, unsigned long sli, unsigned long aa,
                       unsigned long high, unsigned long analog)
{
  static const unsigned char rows[][5] = {
    /* chips sli aa  high  analog        kernel branch (dos_mode.c) */
    { 1, 0, 1, 0, 0xff },       /* D:928-939   1 chip, 2-sample AA */
    { 2, 0, 1, 1, 0 },          /* D:940-967   2 chips, 4-sample digital AA */
    { 2, 0, 1, 1, 1 },          /* D:968-991   2 chips, 4-sample analog AA */
    { 2, 1, 0, 0, 0 },          /* D:992-1018  2-way digital SLI */
    { 2, 1, 0, 0, 1 },          /* D:1019-1044 2-way analog SLI */
    { 4, 1, 0, 0, 1 },          /* D:1019-1044 4-way analog SLI */
    { 2, 1, 1, 0, 0 },          /* D:1045-1072 2-sample AA + 2-way digital SLI */
    { 2, 1, 1, 0, 1 },          /* D:1073-1100 2-sample AA + 2-way analog SLI */
    { 4, 1, 1, 0, 1 },          /* D:1101-1139 4 chips, 2-sample AA, 2 analog SLI units */
    { 4, 0, 1, 1, 1 },          /* D:1140-1187 4 chips, 4-sample AA, analog */
    { 4, 0, 1, 2, 1 },          /* D:1188-1238 4 chips, 8-sample AA, analog */
    { 2, 0, 1, 0, 0 },          /* D:1239-1264 2 chips, 2-sample AA, digital */
    { 2, 0, 1, 0, 1 },          /* D:1265-1286 2 chips, 2-sample AA, analog */
    { 4, 1, 0, 0, 0 },          /* D:1287-1314 4-way digital SLI */
    { 4, 1, 1, 0, 0 },          /* D:1315-1343 2-sample AA + 4-way digital SLI */
    { 4, 1, 1, 1, 0 },          /* D:1344-1385 2-way analog SLI + 4-sample digital AA */
    { 4, 1, 1, 1, 1 },          /* D:1386-1428 2-way analog SLI + 4-sample analog AA */
  };
  unsigned long i;

  sli = sli ? 1 : 0;
  aa = aa ? 1 : 0;
  analog = analog ? 1 : 0;
  if (!aa)
    high = 0;
  if (!sli && !aa)
    return 0;                   /* a disable request, not a mode */
  if (high > 2)
    return 0;                   /* every kernel refuses it */
  for (i = 0; i < sizeof rows / sizeof rows[0]; i++)
    if (rows[i][0] == chips && rows[i][1] == sli && rows[i][2] == aa &&
        rows[i][3] == high &&
        (rows[i][4] == H5SLIAA_ANY || rows[i][4] == analog))
      return 1;
  return 0;
}

/* ---- 9. the request never names more chips than Glide drives ---------------
 * On a board of more than two chips, a request is sent only when Glide renders
 * on every chip it names. With 4 in place no control-panel setting reaches
 * this; FX_GLIDE_AA_SAMPLE=4 or 8 together with single chip (cfg 0) would.
 * chipsDriven 0 = unknown (a caller that never set it) and is not refused. */
static __inline int
h5SliAaChipsDrivenOk(unsigned long numChips, unsigned long chipsDriven)
{
  return !(numChips > 2 && chipsDriven != 0 && chipsDriven != numChips);
}

/* ---- 10. single-chip AA's own PCI_OP loop: only the chips Glide drives ------
 * The loop writes cfgSliLfbCtrl, cfgAALfbCtrl, the AA depth aperture and
 * cfgVideoCtrl0/1/2 (ENHANCED_VIDEO | LOCALMUX | DIVIDE_BY_2) for single-chip
 * 2-sample AA. Upstream ran it over every chip on the board, which would give
 * the slaves the master's video mux (and drop their sync tristate). */
static __inline unsigned long
h5SliAaPciOpChips(unsigned long numChips, unsigned long chipsDriven)
{
  return (chipsDriven >= 1 && chipsDriven < numChips) ? chipsDriven : numChips;
}

/* ---- 11. a READ lock in a multi-chip AA mode -------------------------------
 * With more than one sample spread over several chips, an LFB read goes
 * through the chips' SLI/AA read hand-off. On the V5 6000 in cfg 3 the first
 * such read froze the box (glidelab bands: the step log ends at
 * grLfbReadRegion; aa_cfg3 bands). Refused unless the caller opts in
 * (RETRO_GLIDE_AA_LFB_READ=1, process environment only). A failed lock is
 * legal Glide behaviour. */
static __inline int
h5SliAaLfbReadOk(unsigned long pixelSample, unsigned long chipCount, int optIn)
{
  return optIn || pixelSample <= 1 || chipCount <= 1;
}

/* ---- 12. the idle wait's master reset --------------------------------------
 * hwcIdleHardwareWithTimeout resets the master through miscInit0/1 when the
 * board stays busy. With SLI or AA on a multi-chip board the slaves snoop the
 * master's init registers, so the reset reaches them as well - a never-
 * exercised action that can turn a busy board into a frozen one (upstream
 * spun in user mode instead). There it is skipped and the wait reports
 * failure: the open fails cleanly, the close skips its register restore and
 * still releases exclusive mode. That includes cfg 5 (4-way SLI) and 2-chip
 * SLI: a close whose board is still busy past the bound skips the SLI/AA
 * DISABLE escape too (it is not sent to a board that never went idle) - on
 * vcr-kmd the release's mode restore turns SLI/AA off in the kernel instead
 * (IOCTL_VCR_RESTORE_MODE -> VcrHwSetMode -> VcrSliOff); another kernel may
 * leave it programmed until its next mode set. hwcRestoreVideo says so (trace
 * + RETRO_GLIDE_MAPLOG). Under 215a9e7 the master reset and its re-check could
 * still reach the disable; upstream spun forever instead. */
static __inline int
h5SliAaIdleResetOk(unsigned long numChips, unsigned long nwaySli,
                   unsigned long pixelSample)
{
  return numChips <= 1 || (nwaySli <= 1 && pixelSample <= 1);
}

#endif /* H5SLIAA_H_INCLUDED */
