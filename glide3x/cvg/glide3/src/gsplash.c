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
 ** USE, DUPLICATION OR DISCLOSURE BY THE GOVERNMENT IS SUBJECT TO
 ** RESTRICTIONS AS SET FORTH IN SUBDIVISION (C)(1)(II) OF THE RIGHTS IN
 ** TECHNICAL DATA AND COMPUTER SOFTWARE CLAUSE AT DFARS 252.227-7013,
 ** AND/OR IN SIMILAR OR SUCCESSOR CLAUSES IN THE FAR, DOD OR NASA FAR
 ** SUPPLEMENT. UNPUBLISHED RIGHTS RESERVED UNDER THE COPYRIGHT LAWS OF
 ** THE UNITED STATES.  
 ** 
 ** COPYRIGHT 3DFX INTERACTIVE, INC. 1999, ALL RIGHTS RESERVED
 **
 ** Revision 1.1.1.1.8.1  2005/06/09 18:32:08  jwrdegoede
 ** Fixed all warnings with gcc4 -Wall -W -Wno-unused-parameter, except for a couple I believe to be a gcc bug. This has been reported to gcc.
 **
 ** Revision 1.1.1.1  1999/12/07 21:42:33  joseph
 ** Initial checkin into SourceForge.
 **
** 
** 1     10/08/98 11:30a Brent
** 
** 14    7/24/98 1:41p Hohn
** 
** 13    6/24/98 1:47p Atai
** code clean up; rename texute line routine
** 
** 12    5/23/98 1:36p Atai
** fix GR_PARAM_Q
** 
** 11    5/12/98 7:26p Atai
** rename fog mode
** 
** 10    2/09/98 10:28a Atai
** set grSpash default to windows coords
** 
** 9     2/06/98 4:25p Atai
** remove GrTmuVertex
** 
** 8     2/05/98 2:30p Atai
** fixed bug#1222.
** 
** 7     1/28/98 6:36p Atai
** remove z,w, min_max definition
** 
** 6     1/28/98 1:13p Peter
** Stupid swap state form gratuitous splash screen
** 
** 5     1/26/98 12:32p Atai
** glide 3 header clean up
** 
** 3     1/26/98 11:30a Atai
** update to new glide.h
** 
** 2     1/22/98 10:35a Atai
** 1. introduce GLIDE_VERSION, g3\glide.h, g3\glideutl.h, g2\glide.h,
** g2\glideutl.h
** 2. fixed grChromaRange, grSstOrigin, and grGetProcAddress
 * 
 * 1     1/16/98 4:29p Atai
 * create glide 3 src
 * 
 * 23    1/09/98 6:48p Atai
 * grTexInfo, GR_LOD_* and GR_ASPECT_*
 * 
 * 21    1/06/98 6:47p Atai
 * undo grSplash and remove gu routines
 * 
 * 20    12/18/97 2:13p Peter
 * fogTable cataclysm
 * 
 * 19    12/15/97 5:52p Atai
 * disable obsolete glide2 api for glide3
 * 
 * 18    12/09/97 10:20a Peter
 * removed extraneous cruft
 * 
 * 17    11/14/97 5:03p Peter
 * picking up the torch... removed #!@#$% c++ comments
 * 
 * 16    10/23/97 5:30p Peter
 * packed rgb happiness
 * 
 * 15    7/31/97 11:14a Peter
 * merge w/ sst1 glide tree, hopefully
 * 
 * 13    7/07/97 3:05p Dow
 * Moved fouled clears
 * 
 * 12    3/18/97 9:07p Dow
 * Got rid of #$#%#$ // comments
 * 
 * 11    3/16/97 12:42a Jdt
 * Removed watcom warning
 * 
 * 10    3/13/97 10:53p Jdt
 * Rewrote with simple optimizations.  Changed prototype for
 * multi-resolution, and running as a better shameless plug.
 * 
 * 9     3/13/97 2:52a Jdt
 * Added arguments to splash.
 * 
 * 8     3/09/97 10:31a Dow
 * Added GR_DIENTRY for di glide functions
 * 
 * 7     3/01/97 6:24p Jdt
 * Made splash force yorigin.
 * 
 * 6     1/02/97 1:06p Dow
 * Fixed state bug
 * 
 * 3     11/17/96 11:16p Garymct
 * Updated grSplash code to set all of the necessary state itself rather
 * than expecting the caller to do so.
 */
#include <3dfx.h>
#define FX_DLL_DEFINITION
#include <fxdll.h>
#include <glide.h>

#include "fxglide.h"
#include "fxinline.h"

#ifndef GLIDE_SPLASH
GR_DIENTRY(grSplash,void,(float x,float y,float w,float h,FxU32 _frame)) {
/* nothing */
}

#else /* GLIDE_SPLASH */

/*
** [retro3dfx voodoo2] THE SPLASH IS OURS. 3dfx's grSplash played the 3Dfx logo
** and power shield (splshdat.c, now deleted from this tree), and grSstWinOpen
** first tried a 3dfxspl3.dll plugin that SYSTEM or any game folder could
** supply. Both are gone: grSstWinOpen calls only this grSplash, which draws the
** voodoo-cleanroom splash - original art and timing from vcrsplash_art.h (in
** swlibs/fxmisc; byte-identical to the h5 plugin's copy, which retro-agent's
** tests/native/vcrsplash_pin.h pins) - with flat-shaded triangles: no
** texture, no blending, no depth test, no fog. FX_GLIDE_NO_SPLASH still turns
** it off (gpci.c). Clean-room lane, voodoo-cleanroom/voodoo2.
**
** The clock is QueryPerformanceCounter (Windows 95+), falling back to
** GetTickCount, whose ~55 ms steps on Windows 9x would make the animation
** visibly jerky. Every vertex the art produces lies on whole pixels, so no
** 1/16-pixel snap is needed for the triangle setup.
*/
#include "vcrsplash_art.h"

#if (GLIDE_PLATFORM & GLIDE_OS_WIN32)
#include <windows.h>
static unsigned
vs_now_ms(void)
{
  static LARGE_INTEGER freq;
  static int haveQpc = -1;
  LARGE_INTEGER t;
  if (haveQpc < 0)
    haveQpc = (QueryPerformanceFrequency(&freq) && (freq.QuadPart >= 1000)) ? 1 : 0;
  if (haveQpc && QueryPerformanceCounter(&t))
    return (unsigned)(t.QuadPart / (freq.QuadPart / 1000));
  return (unsigned)GetTickCount();
}
static void vs_sleep(unsigned ms) { if (ms) Sleep(ms); }
#else
static unsigned vs_now_ms(void) { static unsigned t; return t += 16u; }
static void vs_sleep(unsigned ms) { (void)ms; }
#endif

static vs_vert vs_verts[VS_MAX_TRIS * 3];   /* static: no 40 KB stack frame */

static void
vs_draw(const vs_layout_t *L, unsigned t_ms)
{
  int i, n = vs_frame(L, t_ms, vs_verts, VS_MAX_TRIS);
  for (i = 0; i < n; i++)
    grDrawTriangle(&vs_verts[i * 3], &vs_verts[i * 3 + 1], &vs_verts[i * 3 + 2]);
}

/* every vertex parameter other than XY and RGB: disabled */
static const FxU32 vs_off[] = {
  GR_PARAM_Z, GR_PARAM_W, GR_PARAM_Q, GR_PARAM_FOG_EXT, GR_PARAM_A, GR_PARAM_PARGB,
  GR_PARAM_ST0, GR_PARAM_ST1, GR_PARAM_ST2, GR_PARAM_Q0, GR_PARAM_Q1, GR_PARAM_Q2
};

static void
vs_setup(float x, float y, float w, float h)
{
  unsigned i;
  grDisableAllEffects();
  grSstOrigin(GR_ORIGIN_UPPER_LEFT);
  grCoordinateSpace(GR_WINDOW_COORDS);
  grDepthBufferMode(GR_DEPTHBUFFER_DISABLE);
  grDepthMask(FXFALSE);
  grDepthBufferFunction(GR_CMP_ALWAYS);
  grColorMask(FXTRUE, FXFALSE);
  grCullMode(GR_CULL_DISABLE);
  grRenderBuffer(GR_BUFFER_BACKBUFFER);
  grClipWindow((FxU32)x, (FxU32)y, (FxU32)(x + w), (FxU32)(y + h));
  grColorCombine(GR_COMBINE_FUNCTION_LOCAL, GR_COMBINE_FACTOR_NONE,
                 GR_COMBINE_LOCAL_ITERATED, GR_COMBINE_OTHER_NONE, FXFALSE);
  grAlphaCombine(GR_COMBINE_FUNCTION_LOCAL, GR_COMBINE_FACTOR_NONE,
                 GR_COMBINE_LOCAL_CONSTANT, GR_COMBINE_OTHER_NONE, FXFALSE);
  grAlphaBlendFunction(GR_BLEND_ONE, GR_BLEND_ZERO, GR_BLEND_ONE, GR_BLEND_ZERO);
  grAlphaTestFunction(GR_CMP_ALWAYS);
  grChromakeyMode(GR_CHROMAKEY_DISABLE);
  grFogMode(GR_FOG_DISABLE);
  for (i = 0; i < sizeof vs_off / sizeof vs_off[0]; i++)
    grVertexLayout(vs_off[i], 0, GR_PARAM_DISABLE);
  grVertexLayout(GR_PARAM_XY, 0, GR_PARAM_ENABLE);
  grVertexLayout(GR_PARAM_RGB, 8, GR_PARAM_ENABLE);
}

GR_DIENTRY(grSplash,void,(float x,float y,float w,float h,FxU32 _frame))
{
  GrState oldState;
  vs_layout_t L;
  unsigned t, t0, start, i;
  int frames = 0;
  FxI32 wrange[2];

  GR_BEGIN_NOFIFOCHECK("grSplash", 85);
  GDBG_INFO_MORE(gc->myLevel,"(%f,%f,%f,%f,%d)\n", x, y, w, h, _frame);

  if ((x < 0.0f) || (y < 0.0f) ||
      ((x + w) > gc->state.screen_width) ||
      ((y + h) > gc->state.screen_height))
    return;

  L = vs_layout(x, y, w, h);
  if (!L.ok) return;

  wrange[0] = 0; wrange[1] = 0xFFFF;   /* far, if grGet cannot say */
  grGet(GR_WDEPTH_MIN_MAX, 8, wrange);

  grGlideGetState(&oldState);
  if (!vs_frame_mode((unsigned)_frame, &t)) {
    /* one frame at t, into the current buffer; the application swaps */
    vs_setup(x, y, w, h);
    vs_draw(&L, t);
  } else if (vs_can_play((unsigned)gc->grColBuf)) {
    vs_setup(x, y, w, h);
    t0 = vs_now_ms();
    for (;;) {
      start = vs_now_ms();
      t = start - t0;
      if (!vs_continue(t, frames)) break;
      grBufferClear(0x00000000, 0, (FxU32)wrange[1]);
      vs_draw(&L, t);
      grBufferSwap(1);
      frames++;
      vs_sleep(vs_pace_sleep(vs_now_ms() - start));
    }
    /* leave every colour buffer black and the depth buffer at its far
     * value, as grSstWinOpen's clear left them before the splash */
    if (gc->grAuxBuf) grDepthMask(FXTRUE);
    for (i = 0; (i < (unsigned)gc->grColBuf) && (i < 4u); i++) {
      grBufferClear(0x00000000, 0, (FxU32)wrange[1]);
      grBufferSwap(1);
    }
    if (gc->grAuxBuf) grDepthMask(FXFALSE);
  }
  grGlideSetState(&oldState);

  /* grGlideSetState restores gc->state.vData; re-apply it so the vertex
   * layout the application set is in force again (3dfx's grSplash did the
   * same) */
  grVertexLayout(GR_PARAM_XY,  gc->state.vData.vertexInfo.offset,
                 gc->state.vData.vertexInfo.mode);
  if (gc->state.vData.colorType == GR_FLOAT) {
    grVertexLayout(GR_PARAM_RGB, gc->state.vData.rgbInfo.offset,
                   gc->state.vData.rgbInfo.mode);
    grVertexLayout(GR_PARAM_A,   gc->state.vData.aInfo.offset,
                   gc->state.vData.aInfo.mode);
  } else
    grVertexLayout(GR_PARAM_PARGB, gc->state.vData.pargbInfo.offset,
                   gc->state.vData.pargbInfo.mode);
  grVertexLayout(GR_PARAM_Z,   gc->state.vData.zInfo.offset,
                 gc->state.vData.zInfo.mode);
  grVertexLayout(GR_PARAM_Q,   gc->state.vData.qInfo.offset,
                 gc->state.vData.qInfo.mode);
  grVertexLayout(GR_PARAM_ST0, gc->state.vData.st0Info.offset,
                 gc->state.vData.st0Info.mode);
  grVertexLayout(GR_PARAM_Q0,  gc->state.vData.q0Info.offset,
                 gc->state.vData.q0Info.mode);
  grVertexLayout(GR_PARAM_ST1, gc->state.vData.st1Info.offset,
                 gc->state.vData.st1Info.mode);
  grVertexLayout(GR_PARAM_Q1,  gc->state.vData.q1Info.offset,
                 gc->state.vData.q1Info.mode);
}

#endif /* GLIDE_SPLASH */
