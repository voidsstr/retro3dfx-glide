/*
** fork_pktref.c - the packet-3 words this fork's Glide 2 (Voodoo 2, cvg)
** writes for grDrawTriangle and grDrawPolygonVertexList, computed off the
** card.
**
** [retro3dfx voodoo2] A packet oracle. It links the fork's own, unmodified
** gglide.c (_grRebuildDataList and _grUpdateTriPacketHdr: the parameter
** list, paramMask, the cull/strip and independent-triangle headers),
** gxdraw.c (_trisetup_nogradients, the GLIDE_USE_C_TRISETUP triangle path)
** and gdraw.c (grDrawTriangle, grDrawPolygonVertexList), with the command
** FIFO pointed at memory. It reads directives on stdin and prints every
** FIFO dword Glide wrote. Input and output: README.md beside this file.
**
** Nothing here draws or touches hardware: _FifoMakeRoom is replaced by one
** that prints where Glide asked for room and then grants it, and the gc is
** a zeroed GrGC whose only live fields are the command transport and the
** state the draw path reads (paramIndex, cull_mode).
**
** It also holds Glide to fxV2XGetTransport's promise (gsst.c): around every
** state change it compares the three fields the transport points at
** (paramMask, cullStripHdr, the vertex size) and the state serial, prints how
** often the serial moved, and exits 3 if a field changed and it did not.
** Three routes reach those fields: _grRebuildDataList (the state directive),
** grCullMode (cull) and grGlideSetState, which recomputes the parameter set
** in _grUpdateParamIndex - the path grHints(GR_HINT_STWHINT) and
** _grValidateState take too (setstate).
**
** Same licence as the Glide source in this tree (glide_license.txt).
*/
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#if defined(_WIN32)
#include <io.h>
#include <fcntl.h>
#endif
#include <3dfx.h>
#include <glidesys.h>
#define FX_DLL_DEFINITION
#include <fxdll.h>
#include <glide.h>
#include "fxglide.h"

/* static, not malloc'd: FARRAY() casts a vertex pointer to int, so in a
 * 64-bit host build the vertices must sit below 2 GB (a non-PIE binary's
 * .bss does; build.sh links with -no-pie). */
#define PKT_WORDS  (1 << 20)
#define PKT_MAXV   32768
static FxU32    pkt_fifo[PKT_WORDS];
static GrVertex pkt_v[PKT_MAXV];
#define pkt_gc (_GlideRoot.GCs[0])        /* gpci.c's 'booting' gc, as Glide uses it */
static FxI32    pkt_refill = (1 << 20);
static FxU32*   pkt_printed;              /* words before this are printed */

struct _GlideRoot_s GR_CDECL _GlideRoot;  /* gpci.c's, not linked */
FxU32 _grV2XSerial;                       /* gsst.c's, not linked */

/* What gglide.c's other entry points reach (buffer swap, shutdown, state
 * calls): never called here. A host link drops them with its sections; a
 * PE link still wants them resolved. */
void _grSwizzleColor(GrColor_t *color) { (void)color; }
void _grDisplayStats(void) { }
FX_EXPORT void FX_CSTYLE grSstWinClose(void) { }
FX_EXPORT void FX_CSTYLE grSstSelect(int which_sst) { (void)which_sst; }
FX_EXPORT FxU32 FX_CSTYLE grSstStatus(void) { return 0; }
FX_EXPORT FxBool FX_CSTYLE
grLfbReadRegion(GrBuffer_t src_buffer, FxU32 src_x, FxU32 src_y, FxU32 src_width,
                FxU32 src_height, FxU32 dst_stride, void *dst_data)
{
  (void)src_buffer; (void)src_x; (void)src_y; (void)src_width;
  (void)src_height; (void)dst_stride; (void)dst_data;
  return FXFALSE;
}
FxU32 sst1InitSpinLimit(void) { return 0; }
void sst1InitNoteWedged(const char *where, FxU32 status, FxU32 spins)
{ (void)where; (void)status; (void)spins; }
void sst1InitClearWedged(void) { }
FX_EXPORT FxBool FX_CSTYLE sst1InitCaching(FxU32* sstBase, FxBool enableP)
{ (void)sstBase; (void)enableP; return FXFALSE; }
FX_EXPORT FxBool FX_CSTYLE sst1InitShutdown(FxU32 *sstbase) { (void)sstbase; return FXFALSE; }

static void
pkt_flush(void)
{
  while (pkt_printed < pkt_gc.cmdTransportInfo.fifoPtr)
    printf("word 0x%08lx\n", (unsigned long)*pkt_printed++);
}

/* fifo.c's waits for the chip and wraps; this one notes the request (after
 * the words already written) and grants it: room becomes `refill` bytes. */
void FX_CALL
_FifoMakeRoom(const FxI32 blockSize, const char* fName, const int fLine)
{
  pkt_flush();
  printf("makeroom %ld\n", (long)blockSize);
  pkt_gc.cmdTransportInfo.fifoRoom = (pkt_refill > blockSize) ? pkt_refill : blockSize;
  (void)fName; (void)fLine;
}

static int
pkt_die(int lineNo, const char* what, const char* tok)
{
  fprintf(stderr, "fork_pktref: line %d: %s%s%s\n", lineNo, what,
          tok ? ": " : "", tok ? tok : "");
  return 2;
}

/* a float: decimal (strtod), or @XXXXXXXX = these IEEE bits */
static int
pkt_float(const char* s, float* f)
{
  char* end;
  if (*s == '@') {
    union { FxU32 u; float f; } b;
    b.u = (FxU32)strtoul(s + 1, &end, 16);
    *f = b.f;
    return (end != s + 1) && (*end == '\0');
  }
  *f = (float)strtod(s, &end);
  return (end != s) && (*end == '\0');
}

static int
pkt_long(const char* s, long* v)
{
  char* end;
  *v = strtol(s, &end, 0);
  return (end != s) && (*end == '\0');
}

/* paramIndex: a number, or STATE_REQUIRES_* names joined by '|' */
static int
pkt_param_index(char* s, FxU32* idx)
{
  static const char* const names[] = {
    "rgb", "a", "ooz", "oow", "w0", "st0", "w1", "st1"   /* bits 0..7 */
  };
  long n;
  char* tok;
  if (pkt_long(s, &n)) { *idx = (FxU32)n; return n >= 0; }
  *idx = 0;
  for (tok = strtok(s, "|"); tok != NULL; tok = strtok(NULL, "|")) {
    int i;
    for (i = 0; i < 8; i++) if (strcmp(tok, names[i]) == 0) break;
    if (i == 8) return 0;
    *idx |= (1UL << i);
  }
  return 1;
}

/* a GrVertex field by name, as float index (glide.h's GR_VERTEX_*_OFFSET) */
static int
pkt_field(const char* name)
{
  static const char* const names[] = {
    "x", "y", "z", "r", "g", "b", "ooz", "a", "oow",
    "s0", "t0", "w0", "s1", "t1", "w1"
  };
  int i;
  for (i = 0; i < 9 + 3 * GLIDE_NUM_TMU && i < 15; i++)
    if (strcmp(name, names[i]) == 0) return i;
  return -1;
}

/* [retro3dfx voodoo2] what fxV2XGetTransport hands a caller: the three fields
 * it points at, and the serial that must move when any of them changes */
typedef struct {
  FxU32 paramMask, cullStripHdr, serial;
  FxI32 vertexBytes;
} pkt_xstate;

static void
pkt_xsnap(pkt_xstate* s)
{
  s->paramMask    = pkt_gc.cmdTransportInfo.paramMask;
  s->cullStripHdr = pkt_gc.cmdTransportInfo.cullStripHdr;
  s->vertexBytes  = _GlideRoot.curVertexSize;
  s->serial       = _grV2XSerial;
}

/* 0, or 3 with the field that changed while the serial stood still */
static int
pkt_xcheck(int lineNo, const pkt_xstate* b, const pkt_xstate* a)
{
  const char* what = NULL;
  unsigned long was = 0, now = 0;
  if (a->serial != b->serial) return 0;
  if (a->paramMask != b->paramMask)
    what = "paramMask", was = b->paramMask, now = a->paramMask;
  else if (a->cullStripHdr != b->cullStripHdr)
    what = "cullStripHdr", was = b->cullStripHdr, now = a->cullStripHdr;
  else if (a->vertexBytes != b->vertexBytes)
    what = "vertexBytes", was = (unsigned long)b->vertexBytes, now = (unsigned long)a->vertexBytes;
  if (what == NULL) return 0;
  fflush(stdout);
  fprintf(stderr, "fork_pktref: line %d: !!! %s changed 0x%08lx -> 0x%08lx and the state "
          "serial did not move (fxV2XGetTransport's stateSerial)\n", lineNo, what, was, now);
  return 3;
}

static void
pkt_layout(FxU32 idx, FxU32 moved)
{
  const int* d = pkt_gc.tsuDataList;
  printf("layout paramIndex=0x%02lx cull=%lu paramMask=0x%08lx cullStripHdr=0x%08lx"
         " triPacketHdr=0x%08lx vertexBytes=%ld triBytes=%ld dataList=",
         (unsigned long)idx, (unsigned long)pkt_gc.state.cull_mode,
         (unsigned long)pkt_gc.cmdTransportInfo.paramMask,
         (unsigned long)pkt_gc.cmdTransportInfo.cullStripHdr,
         (unsigned long)pkt_gc.cmdTransportInfo.triPacketHdr,
         (long)_GlideRoot.curVertexSize, (long)_GlideRoot.curTriSize);
  if (*d == 0) printf("-");
  for (; *d != 0; d++) printf("%s%d", (d == pkt_gc.tsuDataList) ? "" : ",", *d >> 2);
  printf(" serial=+%lu\n", (unsigned long)moved);
}

/* cull=<C> or cull <C>: a GrCullMode_t, by name or number */
static int
pkt_cull(const char* s, long* cull)
{
  if (strcmp(s, "disable") == 0) *cull = GR_CULL_DISABLE;
  else if (strcmp(s, "negative") == 0) *cull = GR_CULL_NEGATIVE;
  else if (strcmp(s, "positive") == 0) *cull = GR_CULL_POSITIVE;
  else if (!pkt_long(s, cull) || *cull < 0 || *cull > 2) return 0;
  return 1;
}

/* setstate's keys: the GrState fields _grUpdateParamIndex reads, and the cull mode */
static int
pkt_setstate_key(GrState* st, const char* key, const char* val)
{
  long n;
  if (strcmp(key, "cull") == 0) {
    if (!pkt_cull(val, &n)) return 0;
    st->cull_mode = (GrCullMode_t)n;
    return 1;
  }
  if (!pkt_long(val, &n) || n < 0) return 0;
  if (strcmp(key, "fbzColorPath") == 0) st->fbi_config.fbzColorPath = (FxU32)n;
  else if (strcmp(key, "fbzMode") == 0) st->fbi_config.fbzMode = (FxU32)n;
  else if (strcmp(key, "fogMode") == 0) st->fbi_config.fogMode = (FxU32)n;
  else if (strcmp(key, "hints") == 0) st->paramHints = (FxU32)n;
  else if (strcmp(key, "tmuMask") == 0) { if (n > 7) return 0; st->tmuMask = (FxU32)n; }
  else if (strcmp(key, "itrgb") == 0) st->cc_requires_it_rgb = (n != 0);
  else if (strcmp(key, "delta0") == 0) st->cc_delta0mode = (n != 0);
  else if (strcmp(key, "italpha") == 0) st->ac_requires_it_alpha = (n != 0);
  else return 0;
  return 1;
}

int
main(int argc, char** argv)
{
  char line[8192];
  int lineNo = 0, nv = 0, draws = 0, haveState = 0;

#if defined(_WIN32)
  _setmode(_fileno(stdout), _O_BINARY);   /* the same bytes as a host build */
#endif
  if (argc > 1) {
    fprintf(stderr, "usage: fork_pktref < directives (see README.md)\n");
    return 2;
  }
  /* gpci.c's _GlideInitEnvironment: the constant pool (the packed-colour
   * biases among it), then the gc */
  _GlideRoot.pool.f0   =   0.0F;
  _GlideRoot.pool.fHalf=   0.5F;
  _GlideRoot.pool.f1   =   1.0F;
  _GlideRoot.pool.f255 = 255.0F;
#if GLIDE_PACKED_RGB
  _GlideRoot.pool.fBiasHi = (float)(0x01 << 15);
  _GlideRoot.pool.fBiasLo = (float)(0x01 << 23);
#endif /* GLIDE_PACKED_RGB */
  _GlideRoot.curGC = &pkt_gc;
  pkt_gc.open = FXTRUE;
  pkt_gc.cmdTransportInfo.fifoStart = pkt_fifo;
  pkt_gc.cmdTransportInfo.fifoEnd = pkt_fifo + PKT_WORDS;
  pkt_gc.cmdTransportInfo.fifoSize = sizeof(pkt_fifo);
  pkt_gc.cmdTransportInfo.fifoPtr = pkt_fifo;
  pkt_gc.cmdTransportInfo.fifoRoom = (1 << 20);
  pkt_printed = pkt_fifo;

  while (fgets(line, sizeof(line), stdin) != NULL) {
    char* argv2[64];
    int argc2 = 0, i;
    char* tok;
    lineNo++;
    if (strchr(line, '#') != NULL) *strchr(line, '#') = '\0';
    for (tok = strtok(line, " \t\r\n"); tok != NULL && argc2 < 64; tok = strtok(NULL, " \t\r\n"))
      argv2[argc2++] = tok;
    if (argc2 == 0) continue;

    if (strcmp(argv2[0], "state") == 0) {
      FxU32 idx = 0;
      long cull = GR_CULL_DISABLE;
      pkt_xstate b, a;
      int bad;
      for (i = 1; i < argc2; i++) {
        char* eq = strchr(argv2[i], '=');
        if (eq == NULL) return pkt_die(lineNo, "expected key=value", argv2[i]);
        *eq++ = '\0';
        if (strcmp(argv2[i], "paramIndex") == 0) {
          if (!pkt_param_index(eq, &idx) || idx > 0xFF)
            return pkt_die(lineNo, "bad paramIndex", eq);
        } else if (strcmp(argv2[i], "cull") == 0) {
          if (!pkt_cull(eq, &cull)) return pkt_die(lineNo, "bad cull", eq);
        } else return pkt_die(lineNo, "unknown state key", argv2[i]);
      }
      pkt_xsnap(&b);
      pkt_gc.state.paramIndex = idx;
      pkt_gc.state.cull_mode = (GrCullMode_t)cull;
      _grRebuildDataList();               /* Glide's own: list, mask, headers */
      pkt_xsnap(&a);
      pkt_layout(idx, a.serial - b.serial);
      if ((bad = pkt_xcheck(lineNo, &b, &a)) != 0) return bad;
      haveState = 1;
    } else if (strcmp(argv2[0], "cull") == 0) {
      /* the public call: grCullMode sets the mode and rewrites the headers
       * through _grUpdateTriPacketHdr, keeping the parameter list */
      long cull;
      pkt_xstate b, a;
      int bad;
      if (!haveState) return pkt_die(lineNo, "a cull line before any state line", NULL);
      if ((argc2 != 2) || !pkt_cull(argv2[1], &cull))
        return pkt_die(lineNo, "expected cull disable|negative|positive", NULL);
      pkt_xsnap(&b);
      grCullMode((GrCullMode_t)cull);
      pkt_xsnap(&a);
      pkt_layout(pkt_gc.state.paramIndex, a.serial - b.serial);
      if ((bad = pkt_xcheck(lineNo, &b, &a)) != 0) return bad;
    } else if (strcmp(argv2[0], "setstate") == 0) {
      /* the public call: grGlideSetState takes a whole GrState - here the
       * gc's own, with the fields named changed - writes the state
       * registers and recomputes paramIndex from the state in
       * _grUpdateParamIndex, which rebuilds the list and the headers */
      GrState st = pkt_gc.state;
      pkt_xstate b, a;
      long words;
      int bad;
      for (i = 1; i < argc2; i++) {
        char* eq = strchr(argv2[i], '=');
        if (eq == NULL) return pkt_die(lineNo, "expected key=value", argv2[i]);
        *eq++ = '\0';
        if (!pkt_setstate_key(&st, argv2[i], eq)) return pkt_die(lineNo, "bad setstate key or value", argv2[i]);
      }
      pkt_xsnap(&b);
      grGlideSetState(&st);
      pkt_xsnap(&a);
      words = (long)(pkt_gc.cmdTransportInfo.fifoPtr - pkt_fifo);
      pkt_flush();                        /* the state registers it wrote */
      printf("setstate words=%ld room=%ld\n", words, (long)pkt_gc.cmdTransportInfo.fifoRoom);
      pkt_gc.cmdTransportInfo.fifoPtr = pkt_printed = pkt_fifo;
      pkt_layout(pkt_gc.state.paramIndex, a.serial - b.serial);
      if ((bad = pkt_xcheck(lineNo, &b, &a)) != 0) return bad;
      haveState = 1;
    } else if ((strcmp(argv2[0], "room") == 0) || (strcmp(argv2[0], "refill") == 0)) {
      long n;
      if ((argc2 != 2) || !pkt_long(argv2[1], &n) || (n < 0) || (n > (1L << 30)))
        return pkt_die(lineNo, "expected a byte count", argv2[0]);
      if (strcmp(argv2[0], "room") == 0) pkt_gc.cmdTransportInfo.fifoRoom = (FxI32)n;
      else pkt_refill = (FxI32)n;
    } else if (strcmp(argv2[0], "v") == 0) {
      float* f;
      if (nv >= PKT_MAXV) return pkt_die(lineNo, "too many vertices", NULL);
      if (argc2 < 3) return pkt_die(lineNo, "expected v x y [field=value ...]", NULL);
      memset(&pkt_v[nv], 0, sizeof(pkt_v[nv]));
      f = &pkt_v[nv].x;
      if (!pkt_float(argv2[1], &f[0]) || !pkt_float(argv2[2], &f[1]))
        return pkt_die(lineNo, "bad x or y", NULL);
      for (i = 3; i < argc2; i++) {
        char* eq = strchr(argv2[i], '=');
        int k;
        if (eq == NULL) return pkt_die(lineNo, "expected field=value", argv2[i]);
        *eq++ = '\0';
        if ((k = pkt_field(argv2[i])) < 0) return pkt_die(lineNo, "unknown vertex field", argv2[i]);
        if (!pkt_float(eq, &f[k])) return pkt_die(lineNo, "bad value", eq);
      }
      nv++;
    } else if ((strcmp(argv2[0], "tri") == 0) || (strcmp(argv2[0], "poly") == 0)) {
      const int isTri = (argv2[0][0] == 't');
      if (!haveState) return pkt_die(lineNo, "a draw before any state line", NULL);
      if (argc2 != 1) return pkt_die(lineNo, "tri and poly take no arguments", NULL);
      if (isTri && nv != 3) return pkt_die(lineNo, "tri needs exactly three v lines", NULL);
      printf("draw %d %s %d\n", ++draws, argv2[0], nv);
      if (isTri) grDrawTriangle(&pkt_v[0], &pkt_v[1], &pkt_v[2]);
      else grDrawPolygonVertexList(nv, pkt_v);
      {
        const long words = (long)(pkt_gc.cmdTransportInfo.fifoPtr - pkt_fifo);
        pkt_flush();
        printf("done %d words=%ld room=%ld\n", draws, words,
               (long)pkt_gc.cmdTransportInfo.fifoRoom);
      }
      pkt_gc.cmdTransportInfo.fifoPtr = pkt_printed = pkt_fifo;   /* room is kept */
      nv = 0;
    } else return pkt_die(lineNo, "unknown directive", argv2[0]);
  }
  if (nv != 0) return pkt_die(lineNo, "v lines after the last draw", NULL);
  return 0;
}
