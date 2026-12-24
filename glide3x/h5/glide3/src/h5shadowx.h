/*
** h5shadowx.h - [retro3dfx SHADOWFIFO] the shadow FIFO's transport engine:
** the copy-out, the drains, the cap, the alias window, the wrap, the lost
** context, arming/disarming and (mode 1, 094n) the trickle and its model.
** See h5shadow.h for what it does and why.
**
** Pure C: no #include, no Win32. It is written against Glide's own names -
** GrGC, gc->cmdTransportInfo, gc->lostContext, gc->sf,
** _GlideRoot.environment.fenceLimit, FIFO_END_ADJUST - and included ONLY by
** shadowfifo.c (after fxglide.h) and by the retro-agent repo's host harness
** tests/native/harness/h5_shadowfifo.c (after its own GrGC with those
** fields), so the harness runs this exact code against a simulated chip.
**
** H5SF_CARD_STORE(p, v) and H5SF_CARD_FENCE() are the only card accesses.
** The defaults are a volatile 32-bit store and a locked xchg on a cached
** variable with a "memory" clobber, so the compiler can move no card store
** across a fence (stock P6FENCE has no clobber; nothing here relies on it).
** H5SF_TSC() is mode 1's clock: rdtsc (Pentium and later; the glue refuses
** mode 1 where CPUID reports no TSC), read only while the trickle is armed.
** A host harness defines all three first, to record them and to run a
** simulated clock, and may define H5SF_TRICKLE_BEGIN/END and H5SF_COPY_TIMED
** (empty here) to watch each trickle copy and each timed copy.
*/
#ifndef H5SHADOWX_H
#define H5SHADOWX_H

#ifndef H5SF_CARD_STORE
#define H5SF_CARD_STORE(__p, __v) (*(volatile H5SF_WORD *) (__p) = (__v))
#endif
#ifndef H5SF_CARD_FENCE
static volatile long h5sfFencer;
#define H5SF_CARD_FENCE() \
  do { long __h5sfT = 0; \
       __asm__ __volatile__("xchgl %0, %1" : "+r" (__h5sfT), "+m" (h5sfFencer) : : "memory"); \
  } while (0)
#endif
#ifndef H5SF_TSC
#define H5SF_TSC() ((h5sf_u64) __builtin_ia32_rdtsc())
#endif
#ifndef H5SF_TRICKLE_BEGIN
#define H5SF_TRICKLE_BEGIN(__gc, __budget, __out, __now) do { } while (0)
#endif
#ifndef H5SF_TRICKLE_END
#define H5SF_TRICKLE_END(__gc, __bytes) do { } while (0)
#endif
#ifndef H5SF_COPY_TIMED
#define H5SF_COPY_TIMED(__gc, __t0, __t1, __bytes, __before, __slow) do { } while (0)
#endif

/* contexts armed now; every hook tests this first, so off costs a load and a branch */
unsigned long _grShadowArmed;

#define H5SF_CARD_OF(__gc, __p) ((H5SF_WORD *) ((char *) (__p) + (__gc)->sf.delta))

static int h5sfLost(GrGC *gc)
{
  return gc->lostContext && *gc->lostContext;
}

static void h5sfFence(GrGC *gc)
{
  H5SF_CARD_FENCE();
  gc->sf.fences++;
  gc->sf.sinceFence = 0;
  gc->sf.unfenced = 0;
}

/* Copy [copyPtr, end) to the card in order, once. The hole counter's rule, as Glide's own
 * GR_CHECK_FOR_FENCE keeps it: fewer than fenceLimit dwords between two fences, so a fence
 * comes after every fenceLimit - 1 - the only fence a trickle copy can make. end is never past
 * fifoPtr (the callers pass fifoPtr, or a packet end below it). Returns the bytes copied. */
static unsigned long h5sfCopyOut(GrGC *gc, H5SF_WORD *end)
{
  H5SF_WORD *p = gc->sf.copyPtr;
  const long most = gc->sf.fenceLimit - 1;
  unsigned long total = 0;
  while (p < end) {
    long n = (long) (end - p);
    long room = most - gc->sf.sinceFence;
    H5SF_WORD *c = H5SF_CARD_OF(gc, p);
    long i;
    if (room <= 0) { h5sfFence(gc); room = most; }
    if (n > room) n = room;
    for (i = n; i >= 8; i -= 8) {
      H5SF_CARD_STORE(c + 0, p[0]); H5SF_CARD_STORE(c + 1, p[1]);
      H5SF_CARD_STORE(c + 2, p[2]); H5SF_CARD_STORE(c + 3, p[3]);
      H5SF_CARD_STORE(c + 4, p[4]); H5SF_CARD_STORE(c + 5, p[5]);
      H5SF_CARD_STORE(c + 6, p[6]); H5SF_CARD_STORE(c + 7, p[7]);
      c += 8; p += 8;
    }
    for (; i > 0; i--) { H5SF_CARD_STORE(c, *p); c++; p++; }
    gc->sf.sinceFence += n;
    gc->sf.unfenced = 1;
    total += (unsigned long) n;
    if (gc->sf.sinceFence >= most) h5sfFence(gc);
  }
  gc->sf.copyPtr = end;
  return total << 2;
}

/* mode 1: the model learns of a copy that began at t0 (design 5.2, with the feedback); the
 * cycles it took are summed for the log line, the trickle's apart from the rest */
static void h5sfModelCopy(GrGC *gc, h5sf_u64 t0, unsigned long bytes, int trickle)
{
  const h5sf_u64 t1 = H5SF_TSC();
  const h5sf_u64 before = gc->sf.tDrain;
  const h5sf_u64 took = (t1 > t0) ? t1 - t0 : 0;
  int slow;
  if (trickle) gc->sf.cycTrickle += took; else gc->sf.cycOther += took;
  gc->sf.timedCopies++;
  gc->sf.tDrain = h5sfAfterCopy(before, t0, t1, bytes, gc->sf.cpb16, gc->sf.leadCyc, &slow);
  gc->sf.tReady = h5sfReady(gc->sf.tDrain, gc->sf.leadCyc, gc->sf.lineCyc);
  if (slow) gc->sf.slowCopies++;
  H5SF_COPY_TIMED(gc, t0, t1, bytes, before, slow);
}

/* Every copy but the trickle's own (the cap, the alias window, a sync point, the wrap): in
 * mode 1 timed, so the model counts every byte sent; in modes 2 and 3 the plain copy. */
static unsigned long h5sfCopy(GrGC *gc, H5SF_WORD *end)
{
  h5sf_u64 t0;
  unsigned long b;
  if (!gc->sf.trickle) return h5sfCopyOut(gc, end);
  t0 = H5SF_TSC();
  b = h5sfCopyOut(gc, end);
  h5sfModelCopy(gc, t0, b, 0);
  return b;
}

/* a lost context: the card may be the desktop's now - nothing is copied */
static void h5sfDiscard(GrGC *gc)
{
  H5SF_WORD *fp = gc->cmdTransportInfo.fifoPtr;
  if (fp != gc->sf.copyPtr) {
    gc->sf.discardBytes += (h5sf_u64) ((char *) fp - (char *) gc->sf.copyPtr);
    gc->sf.discards++;
  }
  gc->sf.copyPtr = fp;
}

/* everything to the card, then a fence (none if nothing was stored since the last one) */
static void h5sfDrainAll(GrGC *gc, int type)
{
  unsigned long b = 0;
  int fenced = 0;
  if (gc->sf.copyPtr != gc->cmdTransportInfo.fifoPtr) b = h5sfCopy(gc, gc->cmdTransportInfo.fifoPtr);
  if (gc->sf.unfenced) { h5sfFence(gc); fenced = 1; }
  if (b || fenced) { gc->sf.bytes[type] += b; gc->sf.drains[type]++; }
}

/* a sync point: the next access sees every byte written so far */
void _grShadowDrain(GrGC *gc, int type)
{
  if (!gc || !gc->sf.on) return;
  if (h5sfLost(gc)) { h5sfDiscard(gc); return; }
  h5sfDrainAll(gc, type);
}

/* GR_CHECK_SIZE (and so GR_END, GR_RETURN), when mode 3 or an LFB lock is held */
void _grShadowPacketEnd(GrGC *gc)
{
  if (!gc || !gc->sf.on) return;
  if (h5sfLost(gc)) { h5sfDiscard(gc); return; }
  h5sfDrainAll(gc, gc->sf.wtAlways ? H5SF_D_PACKET : H5SF_D_LOCKWT);
}

/* Back to direct mode for the rest of this open: drain (or discard), move every FIFO
 * pointer back to the card, give fenceLimit back. The mirror stays mapped until the
 * close frees it, so nothing that still holds an address into it can fault. */
void _grShadowDisarm(GrGC *gc, int why)
{
  long d;
  if (!gc || !gc->sf.on) return;
  if (h5sfLost(gc)) h5sfDiscard(gc); else h5sfDrainAll(gc, why == H5SF_X_CLOSE ? H5SF_D_CLOSE : H5SF_D_DISARM);
  d = gc->sf.delta;
  gc->cmdTransportInfo.fifoPtr   = H5SF_CARD_OF(gc, gc->cmdTransportInfo.fifoPtr);
  gc->cmdTransportInfo.fifoStart = H5SF_CARD_OF(gc, gc->cmdTransportInfo.fifoStart);
  gc->cmdTransportInfo.fifoEnd   = H5SF_CARD_OF(gc, gc->cmdTransportInfo.fifoEnd);
  gc->cmdTransportInfo.lastFence = gc->cmdTransportInfo.fifoPtr;
  gc->cmdTransportInfo.fifoRead  = (unsigned long) ((long) gc->cmdTransportInfo.fifoRead + d);
  gc->sf.copyPtr = gc->cmdTransportInfo.fifoPtr;
  gc->sf.delta = 0;
  _GlideRoot.environment.fenceLimit = gc->sf.savedFenceLimit;
  gc->sf.on = 0;
  gc->sf.wtAlways = 0;
  gc->sf.trickle = 0;
  h5sfRingClear(&gc->sf);
  if (why != H5SF_X_CLOSE) gc->sf.disarm = why;
  if (_grShadowArmed) _grShadowArmed--;
}

/* Mode 1's site (design 5.1-5.3), at a room check: fp is a packet's end. Record it; then, when
 * the model has a line of room, copy whole packets - copyPtr to the last packet end inside the
 * budget (whole lines, at most a slice, never more than L outstanding by the model). The fast
 * path costs at most one rdtsc. No card fence but the 64K rule's inside h5sfCopyOut (3.3). */
static void h5sfTrickle(GrGC *gc, H5SF_WORD *fp)
{
  char *const base = (char *) gc->cmdTransportInfo.fifoStart;
  const unsigned long copyOff = (unsigned long) ((char *) gc->sf.copyPtr - base);
  const unsigned long fpOff = (unsigned long) ((char *) fp - base);
  unsigned long out, budget, endOff, b;
  h5sf_u64 now;
  h5sfRingPush(&gc->sf, copyOff, fpOff);
  if (fpOff - copyOff < H5SF_LINE) return;              /* under a line: nothing to send yet */
  if (h5sfRingFirst(&gc->sf, fpOff) - copyOff > gc->sf.slice) {
    gc->sf.trickleMisses++;                             /* the next packet is larger than a slice: */
    return;                                             /* the cap or a sync point copies it */
  }
  now = H5SF_TSC();
  if (now < gc->sf.tReady) return;                      /* the model has no line of room yet */
  out = h5sfOut(gc->sf.tDrain, now, gc->sf.leadCyc, gc->sf.bpc16);
  budget = h5sfBudget(gc->sf.lead, gc->sf.slice, out, fpOff - copyOff);
  if (!budget) return;
  endOff = h5sfRingTake(&gc->sf, copyOff, fpOff, budget);
  if (endOff <= copyOff) {                              /* no packet ends inside the budget */
    gc->sf.trickleMisses++;
    return;
  }
  H5SF_TRICKLE_BEGIN(gc, budget, out, now);
  b = h5sfCopyOut(gc, (H5SF_WORD *) (base + endOff));
  H5SF_TRICKLE_END(gc, b);
  h5sfModelCopy(gc, now, b, 1);
  h5sfRingDrop(&gc->sf, endOff);
  gc->sf.bytes[H5SF_D_TRICKLE] += b;
  gc->sf.drains[H5SF_D_TRICKLE]++;
}

/* The room check's half (GR_CHECK_FOR_FENCE's branch, after any MakeRoom, before the
 * packet's stores): the alias window, then (mode 1) the trickle, then the cap. The writer
 * never fences the mirror. */
void _grShadowRoom(GrGC *gc, long writeSize)
{
  H5SF_WORD *fp = gc->cmdTransportInfo.fifoPtr;
  unsigned long backlog, end;
  if (h5sfLost(gc)) {
    /* Nothing more reaches the card. The writer does not stop: MakeRoom returns at its
     * GR_BEGIN_NOFIFOCHECK when the context is lost (GLIDE_ALT_TAB) and only grSelectContext
     * clears contextP, so the packets keep coming with no room made. In direct mode they run
     * on past the FIFO into the card's memory; here they would run off the mirror's mapping.
     * Keep them inside the ring: back to its start when this packet would pass its end. */
    h5sfDiscard(gc);
    if ((char *) fp + writeSize > (char *) gc->cmdTransportInfo.fifoEnd - FIFO_END_ADJUST ||
        fp < gc->cmdTransportInfo.fifoStart) {
      gc->cmdTransportInfo.fifoPtr = gc->cmdTransportInfo.fifoStart;
      gc->cmdTransportInfo.lastFence = gc->cmdTransportInfo.fifoStart;
      gc->sf.copyPtr = gc->cmdTransportInfo.fifoStart;
      gc->sf.recycles++;
      h5sfRingClear(&gc->sf);
    }
    return;
  }
  backlog = (unsigned long) ((char *) fp - (char *) gc->sf.copyPtr);
  if (backlog > gc->sf.maxBacklog) gc->sf.maxBacklog = backlog;
  if ((unsigned long) writeSize > gc->sf.maxPacket) gc->sf.maxPacket = (unsigned long) writeSize;
  if (h5sfAliasDrain(backlog, (unsigned long) writeSize, gc->sf.window)) {
    h5sfDrainAll(gc, H5SF_D_ALIAS);
    if (h5sfAliasTooBig((unsigned long) writeSize, gc->sf.window)) {
      _grShadowDisarm(gc, H5SF_X_PACKET);
      return;
    }
    return;
  }
  if (gc->sf.trickle) h5sfTrickle(gc, fp);
  end = h5sfCapEnd((unsigned long) gc->sf.copyPtr, (unsigned long) fp, gc->sf.cap, gc->sf.keep);
  if (end != (unsigned long) gc->sf.copyPtr) {
    gc->sf.bytes[H5SF_D_CAP] += h5sfCopy(gc, (H5SF_WORD *) end);
    gc->sf.drains[H5SF_D_CAP]++;
  }
}

/* MakeRoom's wrap, instead of its own fence-jump-fence: the lap's tail, a fence, the jump
 * at the card's address for fifoPtr (and in the mirror), a fence. The writer then resets
 * fifoPtr and lastFence to fifoStart; copyPtr goes there with it. MakeRoom's own P6FENCE
 * after its wrap block still runs: a third CPU fence once a lap, left so the off path's
 * code stays 094k's. */
void _grShadowWrap(GrGC *gc)
{
  H5SF_WORD *fp = gc->cmdTransportInfo.fifoPtr;
  const H5SF_WORD jmp = gc->cmdTransportInfo.fifoJmpHdr[0];
  if (h5sfLost(gc)) {
    h5sfDiscard(gc);
    *fp = jmp;
  } else {
    unsigned long b = 0;
    if (gc->sf.copyPtr != fp) b = h5sfCopy(gc, fp);
    h5sfFence(gc);
    H5SF_CARD_STORE(H5SF_CARD_OF(gc, fp), jmp);
    *fp = jmp;
    h5sfFence(gc);
    gc->sf.bytes[H5SF_D_WRAP] += b + sizeof(H5SF_WORD);
    gc->sf.drains[H5SF_D_WRAP]++;
  }
  gc->sf.wraps++;
  gc->sf.copyPtr = gc->cmdTransportInfo.fifoStart;
  h5sfRingClear(&gc->sf);                               /* the lap's packet ends are all copied */
}

/* Install a mirror the glue (or a harness) has allocated: `mirror` holds fifoSize bytes
 * at the card's offsets (aliased: `window` > 0). Called at the end of grSstWinOpenExt
 * (_grShadowOpen), after the open's own commands went to the card direct: fifoPtr can be
 * anywhere in the ring, so the pointers move by the delta and copyPtr starts at fifoPtr.
 * Mode 1 trickles only when the caller has set gc->sf.lead, cpb16, bpc16, leadCyc, lineCyc
 * and ring (the glue: from the measured TSC rate); otherwise it runs as mode 2 would. */
void _grShadowArm(GrGC *gc, H5SF_WORD *mirror, unsigned long window, int mode,
                  unsigned long cap, unsigned long slice)
{
  H5SF_WORD *card = gc->cmdTransportInfo.fifoStart;
  const long d = (long) ((char *) card - (char *) mirror);
  unsigned long capMax = h5sfCapMax(gc->cmdTransportInfo.fifoSize, window);
  gc->sf.cardStart = card;
  gc->sf.mirror = mirror;
  gc->sf.delta = d;
  gc->sf.window = window;
  gc->sf.cap = (cap > capMax) ? capMax : cap;
  if (slice < H5SF_LINE) slice = H5SF_LINE;
  gc->sf.slice = slice;   /* mode 1's largest trickle copy; read and logged, not used, in modes 2 and 3 */
  /* keep 0, every mode: the cap copies the whole backlog, to fifoPtr. fifoPtr is published
   * only at a packet's end, so the card never holds part of a packet whose rest waits in the
   * mirror (a header arriving long before its payload: the design's "hole counting with gaps").
   * A keep > 0 (h5sfCapEnd: down to cap - slice, whole lines) can end inside a packet; mode 1's
   * trickle does not use it - it ends on the packet ends its ring records. */
  gc->sf.keep = 0;
  gc->sf.savedFenceLimit = _GlideRoot.environment.fenceLimit;
  gc->sf.fenceLimit = (_GlideRoot.environment.fenceLimit < H5SF_MIN_FENCE)
                        ? H5SF_MIN_FENCE : _GlideRoot.environment.fenceLimit;
  gc->sf.sinceFence = 0;
  gc->sf.unfenced = 0;
  gc->cmdTransportInfo.fifoStart = mirror;
  gc->cmdTransportInfo.fifoEnd   = (H5SF_WORD *) ((char *) gc->cmdTransportInfo.fifoEnd - d);
  gc->cmdTransportInfo.fifoPtr   = (H5SF_WORD *) ((char *) gc->cmdTransportInfo.fifoPtr - d);
  gc->cmdTransportInfo.lastFence = (H5SF_WORD *) ((char *) gc->cmdTransportInfo.lastFence - d);
  gc->cmdTransportInfo.fifoRead  = (unsigned long) ((long) gc->cmdTransportInfo.fifoRead - d);
  gc->sf.copyPtr = gc->cmdTransportInfo.fifoPtr;
  /* every room check takes GR_CHECK_FOR_FENCE's branch, as FIFOSTAT's trace does */
  _GlideRoot.environment.fenceLimit = (long) (-2147483647L - 1L);
  gc->sf.mode = mode;
  gc->sf.wtAlways = (mode == H5SF_MODE_BISECT);
  gc->sf.refused = H5SF_R_NONE;
  gc->sf.disarm = H5SF_X_NONE;
  h5sfRingClear(&gc->sf);
  gc->sf.trickle = (mode == H5SF_MODE_TRICKLE && gc->sf.ring && gc->sf.lead && gc->sf.cpb16 &&
                    gc->sf.bpc16 && gc->sf.leadCyc && gc->sf.lineCyc);
  /* the card has had up to fenceLimit - 1 dwords since Glide's own last fence: start the
   * card-side count from a fence of our own */
  h5sfFence(gc);
  if (gc->sf.trickle) {
    /* the open's own commands may still be draining: the model starts full */
    gc->sf.tDrain = H5SF_TSC() + gc->sf.leadCyc;
    gc->sf.tReady = h5sfReady(gc->sf.tDrain, gc->sf.leadCyc, gc->sf.lineCyc);
  }
  gc->sf.on = 1;
  _grShadowArmed++;
}

#endif /* H5SHADOWX_H */
