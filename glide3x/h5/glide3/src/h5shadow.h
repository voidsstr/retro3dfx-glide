/*
** h5shadow.h - [retro3dfx SHADOWFIFO] FX_GLIDE_SHADOWFIFO: the shadow
** command FIFO of the clean-room lane's h5 Glide (094m, phase P1).
**
** Pure C: no #include, no Win32, no Glide types. fxglide.h defines
** H5SF_WORD (FxU32) and includes this for the state in GrGC; shadowfifo.c
** (the glue: environment, mirror allocation, log file) defines
** H5SHADOW_IMPL first and so compiles the policy functions; the retro-agent
** repo's tests/native/test_h5_shadow_policy.c compiles the same functions
** on the host. The transport engine that moves the bytes is h5shadowx.h.
**
** WHAT IT DOES. On .124 every FIFO command is written straight into the
** card's write-combined FIFO across PCI. With the shadow armed, the packet
** writers write a cached MIRROR at the card's offsets instead; fifoStart,
** fifoEnd, fifoPtr and lastFence point into the mirror, fifoRead is
** translated by the same delta, and the room logic is unchanged (it only
** takes differences of pointers in one ring). The bytes reach the card in
** order, exactly once, at:
**   - every sync point (an uncached read, a direct write, an LFB access):
**     the whole backlog [copyPtr, fifoPtr), then a fence on the card side;
**   - the cap: a room check that finds more than `cap` bytes not yet copied
**     copies all of them, to fifoPtr (a packet's end: fifoPtr is published
**     only there, so no part of a packet reaches the card ahead of its
**     rest), no fence;
**   - every packet end while an LFB lock is held (the write-through), and
**     in mode 3 at every packet end;
**   - the wrap: the backlog, a fence, the jump at the card's address, a fence.
** A card-side fence also comes before fenceLimit dwords have been copied
** since the last one (the hole counter's 64K rule, as GR_CHECK_FOR_FENCE). A lost context discards: nothing is copied, and
** a writer that keeps writing (MakeRoom makes no room then) is kept inside the
** ring, where direct mode would run on past the FIFO into card memory.
**
** THE ALIASED MIRROR (default). One 64 KB section mapped back to back over
** the ring, plus one view past its end (slack, not a guard: it maps the same
** section): the cache sees 64 KB, the pointers see the ring. The bytes not
** yet copied and the packet being written must fit in the 64 KB window; the
** room check drains first when they would not, and a packet larger than the
** window turns the shadow off for the rest of that open (logged).
** FX_GLIDE_SHADOWFIFO_ALIAS=0 maps a plain ring instead.
**
** THE SWITCH (read once per process):
**   FX_GLIDE_SHADOWFIFO        unset, empty or 0 in any spelling (0, 00,
**                              0x0) off (direct mode, the card stores of
**                              094k); 2 shadow (copies at sync points and
**                              the cap); 3 shadow + a drain at every packet
**                              end (bisect); 1 the trickle - P2, NOT in this
**                              build: refused and logged, the context runs
**                              direct; anything else (4, "2 ", x) is
**                              refused as badvalue and logged
**   FX_GLIDE_SHADOWFIFO_CAP    bytes, default 16384, whole lines
**   FX_GLIDE_SHADOWFIFO_SLICE  bytes, default 896, whole lines (at least one
**                              line): the trickle's lead - P2's. P1 reads
**                              and logs it and does not use it: its cap
**                              copies the whole backlog
**   FX_GLIDE_SHADOWFIFO_ALIAS  1 (default) aliased mirror, 0 plain
**   FX_GLIDE_SHADOWFIFO_LOG    a file: for every open of a fullscreen context
**                              that asked for the shadow, one line at the
**                              open (at=open: armed or the refusal, the
**                              knobs) and one at its close (at=close or
**                              reopen: the counters). Nothing when off.
*/
#ifndef H5SHADOW_H
#define H5SHADOW_H

#ifndef H5SF_WORD
#define H5SF_WORD unsigned int   /* fxglide.h defines it as FxU32 */
#endif

typedef unsigned long long h5sf_u64;

#define H5SF_VERSION      1
#define H5SF_LINE         64ul          /* bytes in a write-combining line */
#define H5SF_WINDOW       0x10000ul     /* the aliased section: XP's allocation granularity */
#define H5SF_GUARD_VIEWS  1ul           /* views mapped past the ring's end (slack: nothing faults there) */
#define H5SF_DEF_CAP      16384ul
#define H5SF_DEF_SLICE    896ul         /* L: 14 lines, under the ~940 B measured on .124 */
#define H5SF_MIN_FENCE    16l           /* a FX_GLIDE_FENCE_LIMIT below this is clamped up */
#define H5SF_ALIAS_TRIES  16            /* address ranges tried for the aliased views */

/* modes (FX_GLIDE_SHADOWFIFO) */
#define H5SF_MODE_OFF     0
#define H5SF_MODE_TRICKLE 1             /* P2: refused here */
#define H5SF_MODE_SHADOW  2
#define H5SF_MODE_BISECT  3

/* drain types: where bytes reached the card. CAP and ALIAS are forced by
 * the room check; every other type is a site. */
#define H5SF_D_CAP        0   /* the room check: backlog over the cap */
#define H5SF_D_ALIAS      1   /* the room check: the aliased window would overlap */
#define H5SF_D_PACKET     2   /* mode 3: a packet end */
#define H5SF_D_LOCKWT     3   /* a packet end while an LFB lock is held */
#define H5SF_D_ROOM       4   /* MakeRoom, before it polls the read pointers */
#define H5SF_D_WRAP       5   /* the wrap: backlog, fence, jump, fence */
#define H5SF_D_SWAP       6   /* grBufferSwap's end */
#define H5SF_D_PENDING    7   /* _grBufferNumPending */
#define H5SF_D_HWPTR      8   /* _grHwFifoPtr / _grHwFifoPtrSlave */
#define H5SF_D_STATUS     9   /* _grSstStatus */
#define H5SF_D_BUSY       10  /* _grSstIsBusy, after its nop */
#define H5SF_D_FLUSH      11  /* grFlush, after its nop */
#define H5SF_D_LOCK       12  /* _grLfbLock: entry, and after its own packets */
#define H5SF_D_UNLOCK     13  /* _grLfbUnlock: entry, and after its own packets */
#define H5SF_D_GET        14  /* grGet's register reads, _grGet32 */
#define H5SF_D_GAMMA      15  /* the DAC: hwcGamma*, hwcGetGammaTable */
#define H5SF_D_STATE      16  /* grGlideGetState / grGlideSetState */
#define H5SF_D_CLOSE      17  /* close, reopen, detach: the shadow comes off */
#define H5SF_D_DISARM     18  /* off at run time (a packet over the window, the transport handed out) */
#define H5SF_D_N          19

/* why a context that asked for the shadow runs direct (0: armed) */
#define H5SF_R_NONE       0
#define H5SF_R_BADVALUE   1   /* FX_GLIDE_SHADOWFIFO is not 0-3 */
#define H5SF_R_TRICKLE    2   /* mode 1 is P2 */
#define H5SF_R_ASM        3   /* the asm triangle setup keeps its own FIFO pointer */
#define H5SF_R_WINDOWED   4
#define H5SF_R_BUMP       5   /* FX_GLIDE_BUMP: autoBump off */
#define H5SF_R_AA         6   /* grPixelSample > 1: the AA swap does direct I/O */
#define H5SF_R_AAF        7   /* the AA filter (hwcAafOn) */
#define H5SF_R_NOHW       8   /* FX_GLIDE_NO_HW */
#define H5SF_R_FENCE      9   /* fenceLimit already taken (FIFOSTAT, another context) */
#define H5SF_R_FIFO       10  /* the FIFO's size or alignment does not fit the mirror */
#define H5SF_R_KERNEL32   11  /* a mapping call is missing */
#define H5SF_R_SECTION    12  /* CreateFileMapping failed */
#define H5SF_R_VIEWS      13  /* no address range took every view */
#define H5SF_R_PROOF      14  /* the views did not alias */
#define H5SF_R_PLAIN      15  /* VirtualAlloc of the plain mirror failed */
#define H5SF_R_N          16

/* why an armed shadow went off before its close */
#define H5SF_X_NONE       0
#define H5SF_X_PACKET     1   /* a packet larger than the aliased window */
#define H5SF_X_TRANSPORT  2   /* grCommandTransportInfoExt2 handed the FIFO to the application */
#define H5SF_X_CLOSE      3   /* close / reopen / detach */
#define H5SF_X_N          4

/* the knobs, parsed */
typedef struct {
  int requested;              /* FX_GLIDE_SHADOWFIFO set to anything but "" or a 0 */
  int mode;                   /* 0-3, or -1: not a mode */
  unsigned long cap;          /* bytes, whole lines */
  unsigned long slice;        /* bytes, whole lines */
  int alias;                  /* 1 aliased mirror, 0 plain */
  int badKnob;                /* a CAP/SLICE/ALIAS value that did not parse: its default is used */
} h5sf_cfg;

/* what the eligibility test reads */
typedef struct {
  int cTriSetup, windowed, autoBump, pixelSample, aaf, noHW;
  long fenceLimit;            /* _GlideRoot.environment.fenceLimit, dwords */
  unsigned long fifoSize;     /* bytes */
  unsigned long cardStart;    /* the card's fifoStart, as an address */
} h5sf_env;

/* the state, one per GrGC (gc->sf) */
typedef struct {
  /* hot: every room check and packet end */
  int on;                     /* armed (mode 2 or 3) */
  int wtAlways;               /* mode 3: drain at every packet end */
  H5SF_WORD *copyPtr;         /* mirror: every byte before it is on the card */
  long delta;                 /* card address - mirror address, bytes */
  unsigned long cap;          /* bytes */
  unsigned long keep;         /* bytes the cap leaves behind: P1 arms 0 (everything, to a packet's end) */
  unsigned long slice;        /* bytes, at least a line: P2's, logged only in P1 */
  unsigned long window;       /* aliased: H5SF_WINDOW; plain: 0 */
  long fenceLimit;            /* the real FX_GLIDE_FENCE_LIMIT, dwords: the card-side 64K rule */
  long sinceFence;            /* dwords stored on the card since its last fence */
  int unfenced;               /* a card store since the last card fence */
  /* the mirror and what it replaced */
  H5SF_WORD *cardStart;       /* the card's fifoStart */
  H5SF_WORD *mirror;          /* the mirror's fifoStart */
  void *viewBase;             /* where the mapping starts (the first view, or the plain block) */
  unsigned long views;        /* aliased views mapped (0: plain) */
  long savedFenceLimit;       /* fenceLimit before arming */
  /* this open, for the log line */
  int requested, mode, refused, disarm, logPending;
  unsigned long opens;        /* opens of this context that asked for the shadow */
  h5sf_u64 bytes[H5SF_D_N];   /* bytes copied, by drain type (the wrap's jump included) */
  unsigned long drains[H5SF_D_N];
  h5sf_u64 discardBytes;      /* bytes a lost context threw away */
  unsigned long discards, recycles, fences, wraps;
  unsigned long maxBacklog;   /* bytes, at a room check */
  unsigned long maxPacket;    /* bytes, the largest room check */
} h5sf_state;

#ifdef H5SHADOW_IMPL

static const char *const h5sfDrainName[H5SF_D_N] = {
  "cap", "alias", "packet", "lockwt", "room", "wrap", "swap", "pending", "hwptr", "status",
  "busy", "flush", "lock", "unlock", "get", "gamma", "state", "close", "disarm"
};
static const char *const h5sfRefuseName[H5SF_R_N] = {
  "-", "badvalue", "trickle-is-p2", "asm-build", "windowed", "bump", "aa", "aaf", "nohw",
  "fence-taken", "fifo", "kernel32", "section", "views", "alias-proof", "plain-alloc"
};
static const char *const h5sfDisarmName[H5SF_X_N] = { "-", "packet-over-window", "transport", "close" };

/* "" / NULL: absent. Decimal or 0x hex, nothing after it. */
static int h5sfParseU(const char *s, unsigned long *out)
{
  unsigned long v = 0;
  int base = 10, digits = 0;
  if (!s || !*s) return 0;
  if (s[0] == '0' && (s[1] == 'x' || s[1] == 'X')) { base = 16; s += 2; }
  for (; *s; s++) {
    int d;
    if (*s >= '0' && *s <= '9') d = *s - '0';
    else if (base == 16 && *s >= 'a' && *s <= 'f') d = *s - 'a' + 10;
    else if (base == 16 && *s >= 'A' && *s <= 'F') d = *s - 'A' + 10;
    else return 0;
    if (v > (0xFFFFFFFFul - (unsigned long) d) / (unsigned long) base) return 0;
    v = v * (unsigned long) base + (unsigned long) d;
    digits++;
  }
  if (!digits) return 0;
  *out = v;
  return 1;
}

static void h5sfConfigure(h5sf_cfg *c, const char *mode, const char *slice, const char *cap,
                          const char *alias)
{
  unsigned long v;
  c->requested = 0; c->mode = 0; c->badKnob = 0;
  c->cap = H5SF_DEF_CAP; c->slice = H5SF_DEF_SLICE; c->alias = 1;
  if (mode && *mode) {
    if (!h5sfParseU(mode, &v)) {
      c->requested = 1;                 /* not a number: asked for, refused (badvalue) */
      c->mode = -1;
    } else if (v != 0) {                /* 0 in any spelling (0, 00, 0x0) is off */
      c->requested = 1;
      c->mode = (v <= 3) ? (int) v : -1;
    }
  }
  if (cap && *cap) { if (h5sfParseU(cap, &v)) c->cap = v; else c->badKnob = 1; }
  if (slice && *slice) { if (h5sfParseU(slice, &v)) c->slice = v; else c->badKnob = 1; }
  if (alias && *alias) { if (h5sfParseU(alias, &v) && v <= 1) c->alias = (int) v; else c->badKnob = 1; }
  c->cap &= ~(H5SF_LINE - 1);
  c->slice &= ~(H5SF_LINE - 1);
}

/* the largest cap the ring allows: §4.5 (cap + 2 packets < fifoSize - 32) and, aliased,
 * cap + a packet inside the window. Half of either leaves room for both packets. */
static unsigned long h5sfCapMax(unsigned long fifoSize, unsigned long window)
{
  unsigned long m = (fifoSize / 2) & ~(H5SF_LINE - 1);
  if (window && window / 2 < m) m = window / 2;
  return m;
}

/* views of the aliased section: the ring, rounded up, and one past its end */
static unsigned long h5sfViews(unsigned long fifoSize, unsigned long window)
{
  return (fifoSize + window - 1) / window + H5SF_GUARD_VIEWS;
}

/* 0: arm. Otherwise the reason, first match. */
static int h5sfRefusal(const h5sf_cfg *c, const h5sf_env *e)
{
  if (c->mode < 0) return H5SF_R_BADVALUE;
  if (c->mode == H5SF_MODE_TRICKLE) return H5SF_R_TRICKLE;
  if (c->mode != H5SF_MODE_SHADOW && c->mode != H5SF_MODE_BISECT) return H5SF_R_BADVALUE;
  if (!e->cTriSetup) return H5SF_R_ASM;
  if (e->windowed) return H5SF_R_WINDOWED;
  if (!e->autoBump) return H5SF_R_BUMP;
  if (e->pixelSample != 1) return H5SF_R_AA;
  if (e->aaf) return H5SF_R_AAF;
  if (e->noHW) return H5SF_R_NOHW;
  if (e->fenceLimit <= 0) return H5SF_R_FENCE;
  if (e->fifoSize < 2 * H5SF_WINDOW || (e->fifoSize & (H5SF_LINE - 1)) ||
      (e->cardStart & (H5SF_LINE - 1)))
    return H5SF_R_FIFO;
  return H5SF_R_NONE;
}

/* The cap at a room check. [copy, fp) is the backlog (addresses). Returns the new copy
 * position: copy itself when the backlog is within the cap; fp when keep is 0 - P1 arms
 * with keep 0, so its cap copies everything, to fifoPtr, a packet's end; else (P2's
 * trickle) the last line boundary that leaves at least `keep` bytes behind - never past fp,
 * never before copy, and possibly inside a packet. With keep = cap - slice and slice at
 * least a line, what is left is under keep + a line, so within the cap. */
static unsigned long h5sfCapEnd(unsigned long copy, unsigned long fp, unsigned long cap,
                                unsigned long keep)
{
  unsigned long end;
  if (fp - copy <= cap) return copy;
  if (!keep) return fp;
  end = (fp - keep) & ~(H5SF_LINE - 1);
  return (end > copy) ? end : copy;
}

/* aliased: the bytes not yet copied plus the packet must fit in the window */
static int h5sfAliasDrain(unsigned long backlog, unsigned long writeSize, unsigned long window)
{
  return window && backlog + writeSize > window;
}

static int h5sfAliasTooBig(unsigned long writeSize, unsigned long window)
{
  return window && writeSize > window;
}

/* the log line, no libc */
typedef struct { char *p; unsigned left; } h5sf_out;
static void h5sfPutS(h5sf_out *o, const char *s) { while (*s && o->left > 1) { *o->p++ = *s++; o->left--; } }
static void h5sfPutU(h5sf_out *o, h5sf_u64 v)
{
  char t[24]; int n = 0;
  do { t[n++] = (char) ('0' + (int) (v % 10u)); v /= 10u; } while (v && n < 23);
  while (n && o->left > 1) { *o->p++ = t[--n]; o->left--; }
}
static void h5sfPutKV(h5sf_out *o, const char *k, h5sf_u64 v) { h5sfPutS(o, " "); h5sfPutS(o, k); h5sfPutS(o, "="); h5sfPutU(o, v); }

/* One line, newline-terminated; returns its length. `why` names the moment: close, reopen,
 * detach. Bytes "sites" are every drain type but cap and alias, "forced" those two. */
static unsigned h5sfFormat(char *buf, unsigned size, const h5sf_state *s, const h5sf_cfg *c,
                           const char *why, unsigned long pid)
{
  h5sf_out o;
  h5sf_u64 sites = 0, forced = 0;
  int i;
  if (!size) return 0;
  o.p = buf; o.left = size;
  for (i = 0; i < H5SF_D_N; i++) {
    if (i == H5SF_D_CAP || i == H5SF_D_ALIAS) forced += s->bytes[i]; else sites += s->bytes[i];
  }
  h5sfPutS(&o, "h5shadow v"); h5sfPutU(&o, H5SF_VERSION);
  h5sfPutKV(&o, "pid", pid);
  h5sfPutS(&o, " at="); h5sfPutS(&o, why ? why : "-");
  h5sfPutKV(&o, "open", s->opens);
  h5sfPutS(&o, " mode="); if (c->mode < 0) h5sfPutS(&o, "bad"); else h5sfPutU(&o, (h5sf_u64) c->mode);
  h5sfPutKV(&o, "armed", (h5sf_u64) (s->refused == H5SF_R_NONE));
  h5sfPutS(&o, " refused="); h5sfPutS(&o, h5sfRefuseName[(s->refused >= 0 && s->refused < H5SF_R_N) ? s->refused : 0]);
  h5sfPutS(&o, " disarm="); h5sfPutS(&o, h5sfDisarmName[(s->disarm >= 0 && s->disarm < H5SF_X_N) ? s->disarm : 0]);
  h5sfPutKV(&o, "alias", (h5sf_u64) c->alias);
  h5sfPutKV(&o, "views", s->views);
  h5sfPutKV(&o, "cap", s->cap ? s->cap : c->cap);
  h5sfPutKV(&o, "slice", s->slice ? s->slice : c->slice);
  h5sfPutKV(&o, "fence", (h5sf_u64) (s->fenceLimit > 0 ? s->fenceLimit : 0));
  h5sfPutKV(&o, "badknob", (h5sf_u64) c->badKnob);
  h5sfPutKV(&o, "bytes_sites", sites);
  h5sfPutKV(&o, "bytes_forced", forced);
  for (i = 0; i < H5SF_D_N; i++) {
    if (!s->drains[i] && !s->bytes[i]) continue;
    h5sfPutS(&o, " d_"); h5sfPutS(&o, h5sfDrainName[i]); h5sfPutS(&o, "=");
    h5sfPutU(&o, s->drains[i]); h5sfPutS(&o, "/"); h5sfPutU(&o, s->bytes[i]);
  }
  h5sfPutKV(&o, "maxbacklog", s->maxBacklog);
  h5sfPutKV(&o, "maxpacket", s->maxPacket);
  h5sfPutKV(&o, "fences", s->fences);
  h5sfPutKV(&o, "wraps", s->wraps);
  h5sfPutKV(&o, "discards", s->discards);
  h5sfPutKV(&o, "discard_bytes", s->discardBytes);
  h5sfPutKV(&o, "recycles", s->recycles);
  h5sfPutS(&o, "\r\n");
  *o.p = 0;
  return (unsigned) (o.p - buf);
}

#endif /* H5SHADOW_IMPL */
#endif /* H5SHADOW_H */
