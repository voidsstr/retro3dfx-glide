/*
** h5shadow.h - [retro3dfx SHADOWFIFO] FX_GLIDE_SHADOWFIFO: the shadow
** command FIFO of the clean-room lane's h5 Glide (094n, phase P2: the
** trickle, mode 1; P1, modes 2 and 3, was 094m).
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
**   - the wrap: the backlog, a fence, the jump at the card's address, a fence;
**   - mode 1 only, the trickle (design 5.1-5.3): at every room check, before
**     the cap, whole packets - from copyPtr to the largest packet end that
**     fits the budget - when a model of the posted-write buffer has room.
** THE TRICKLE (mode 1). The model (design 5.2) keeps one time, tDrain: the TSC
** cycle when everything it has sent will have drained, at BW bytes a
** microsecond. At a room check at time now it holds
**   out = (tDrain - now) / cycles-a-byte, at most L, and 0 once tDrain passed;
** the budget is min(SLICE, L - out, backlog), rounded down to whole 64-byte
** lines; the copy ends on the last packet end inside the budget - never inside
** a packet (5.3), so it can be less than the budget, or nothing (a packet
** larger than the budget waits for a later site, the cap or a sync point). So
** the model never has more than L bytes outstanding. No card fence per slice
** (3.3): a trickle fences only where the 64K rule below makes it. Every copy
** in mode 1 (trickle, cap, sync point, wrap) is timed with rdtsc and updates
** the model: tDrain = max(now, tDrain) + bytes x cycles-a-byte, at most
** t1 + L, and a copy that took more than a quarter of its drain time plus
** H5SF_SLOW_CYC cycles stalled on full buffers, so tDrain = t1 + L (the
** feedback). The packet ends come from a ring of byte offsets recorded at the
** room checks (fifoPtr there is a packet's end), at least a line apart. The
** fast path: a room check with less than a line not yet copied, a first
** packet larger than a slice, or rdtsc before tReady (when the model next has
** a line of room) returns with at most one rdtsc. No locked instruction and no
** system call, ever; one rdtsc a room check and two a copy, mode 1 only.
** A trickle copy ends on a packet end, so usually mid-line: its tail can wait
** in a write-combining buffer until the next copy, and the fence every sync
** drain ends with (h5sfDrainAll, whenever a card store came since the last
** fence) is what puts it on the bus before an uncached read, an LFB access, a
** swap or the close. That fence is not redundant in mode 1: it is the only
** flush a trickle's tail gets.
** The feedback cannot tell a bus stall from CPU time spent inside the copy:
** where the copy call itself is slow (the re-calibration's world B, ~600
** cycles a copy) nearly every small copy reads slow, so slow_copies against
** trickle_copies, and cyc_trickle against bytes_trickle, are themselves a
** reading of the per-copy cost (the log line carries both).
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
**                              094k); 1 shadow + the trickle (P2: copies at
**                              the room checks, sync points and the cap;
**                              needs a TSC: refused no-tsc without one or
**                              without QueryPerformanceCounter); 2 shadow
**                              (copies at sync points and the cap); 3
**                              shadow + a drain at every packet end
**                              (bisect); anything else (4, "2 ", x) is
**                              refused as badvalue and logged
**   FX_GLIDE_SHADOWFIFO_CAP    bytes, default 16384, whole lines: in every
**                              mode a room check over it copies the whole
**                              backlog, to fifoPtr (a forced drain)
**   FX_GLIDE_SHADOWFIFO_SLICE  bytes, default 896, whole lines (at least one
**                              line): mode 1's largest trickle copy. Modes 2
**                              and 3 read and log it and do not use it
**   FX_GLIDE_SHADOWFIFO_LEAD   bytes, default 940 (64-65536): mode 1's L, the
**                              posted-write lead its model may fill
**   FX_GLIDE_SHADOWFIFO_BW     bytes a microsecond, default 230 (1-10000):
**                              mode 1's BW, the rate its model drains at
**   FX_GLIDE_SHADOWFIFO_ALIAS  1 (default) aliased mirror, 0 plain
**   FX_GLIDE_SHADOWFIFO_LOG    a file: for every open of a fullscreen context
**                              that asked for the shadow, one line at the
**                              open (at=open: armed or the refusal, the
**                              knobs) and one at its close (at=close or
**                              reopen: the counters). Nothing when off.
**                              v2 (094n) appends lead= bw= tsc= (MHz,
**                              measured) bytes_trickle= bytes_sync=
**                              trickle_copies= trickle_misses= slow_copies=
**                              maxring= cyc_trickle= cyc_other=
**                              timed_copies= (TSC cycles summed over the
**                              trickle's copies and over every other timed
**                              copy, and how many copies were timed); every
**                              v1 field keeps its meaning (bytes_sites
**                              counts the trickle too).
*/
#ifndef H5SHADOW_H
#define H5SHADOW_H

#ifndef H5SF_WORD
#define H5SF_WORD unsigned int   /* fxglide.h defines it as FxU32 */
#endif

typedef unsigned long long h5sf_u64;

#define H5SF_VERSION      2             /* the log line's: v2 appends mode 1's fields (094n) */
#define H5SF_LINE         64ul          /* bytes in a write-combining line */
#define H5SF_WINDOW       0x10000ul     /* the aliased section: XP's allocation granularity */
#define H5SF_GUARD_VIEWS  1ul           /* views mapped past the ring's end (slack: nothing faults there) */
#define H5SF_DEF_CAP      16384ul
#define H5SF_DEF_SLICE    896ul         /* mode 1's largest trickle copy: 14 lines */
#define H5SF_DEF_LEAD     940ul         /* L: the posted-write lead measured on .124 (overlap2) */
#define H5SF_DEF_BW       230ul         /* BW, bytes a microsecond: the bus rate measured on .124 */
#define H5SF_MIN_LEAD     64ul          /* a line */
#define H5SF_MAX_LEAD     65536ul
#define H5SF_MAX_BW       10000ul
#define H5SF_RING         16384ul       /* packet ends mode 1 can hold (a power of 2; 64 KB of offsets) */
#define H5SF_SLOW_CYC     256ul         /* the feedback's slack, TSC cycles: rdtsc twice, a call, a miss */
#define H5SF_MIN_FENCE    16l           /* a FX_GLIDE_FENCE_LIMIT below this is clamped up */
#define H5SF_ALIAS_TRIES  16            /* address ranges tried for the aliased views */

/* modes (FX_GLIDE_SHADOWFIFO) */
#define H5SF_MODE_OFF     0
#define H5SF_MODE_TRICKLE 1             /* P2 (094n): the shadow and the trickle */
#define H5SF_MODE_SHADOW  2
#define H5SF_MODE_BISECT  3

/* drain types: where bytes reached the card. CAP and ALIAS are forced by
 * the room check; every other type is a site (v1's bytes_sites). P2's gate
 * splits them the other way: TRICKLE (mode 1's room checks) against every
 * other type (the cap, the alias window and the sync points). */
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
#define H5SF_D_TRICKLE    19  /* mode 1: a room check's trickle, whole packets (094n) */
#define H5SF_D_N          20

/* why a context that asked for the shadow runs direct (0: armed) */
#define H5SF_R_NONE       0
#define H5SF_R_BADVALUE   1   /* FX_GLIDE_SHADOWFIFO is not 0-3 */
#define H5SF_R_TRICKLE    2   /* 094m (P1) refused mode 1 so; never returned since 094n */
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
#define H5SF_R_TSC        16  /* mode 1: no TSC (CPUID), no QueryPerformanceCounter, or no sane rate */
#define H5SF_R_RING       17  /* mode 1: VirtualAlloc of the packet-end ring failed */
#define H5SF_R_N          18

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
  int badKnob;                /* a CAP/SLICE/ALIAS/LEAD/BW value that did not parse: its default is used */
  unsigned long lead;         /* mode 1's L, bytes (64-65536) */
  unsigned long bw;           /* mode 1's BW, bytes a microsecond (1-10000) */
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
  unsigned long keep;         /* bytes the cap leaves behind: every mode arms 0 (everything, to a packet's end) */
  unsigned long slice;        /* bytes, at least a line: mode 1's largest trickle copy; logged only in 2 and 3 */
  unsigned long window;       /* aliased: H5SF_WINDOW; plain: 0 */
  long fenceLimit;            /* the real FX_GLIDE_FENCE_LIMIT, dwords: the card-side 64K rule */
  long sinceFence;            /* dwords stored on the card since its last fence */
  int unfenced;               /* a card store since the last card fence */
  /* mode 1, the trickle: the model of the posted-write buffer (TSC cycles) and the packet ends.
   * The glue (or a harness) sets lead .. ring before _grShadowArm, which arms the trickle only in
   * mode 1 with all of them set. */
  int trickle;                /* mode 1, armed: the room checks trickle and every copy is timed */
  h5sf_u64 tDrain;            /* when everything the model has sent will have drained */
  h5sf_u64 tReady;            /* when the model next has a line of room: the fast path's test */
  unsigned long lead;         /* L, bytes: never more outstanding by the model */
  unsigned long bw;           /* BW, bytes a microsecond (the log line) */
  unsigned long tscMhz;       /* the TSC rate measured at the open, MHz (the log line) */
  unsigned long cpb16;        /* TSC cycles a byte, 16.16 */
  unsigned long bpc16;        /* bytes a TSC cycle, 16.16 */
  unsigned long leadCyc;      /* L in TSC cycles */
  unsigned long lineCyc;      /* a line in TSC cycles */
  unsigned int *ring;         /* packet ends not yet copied: byte offsets from fifoStart, rising */
  unsigned long ringHead, ringTail;  /* entries [head, tail), indices mod H5SF_RING */
  unsigned long ringLast;     /* the newest entry (while head != tail) */
  unsigned long trickleMisses;  /* room checks with a line to copy whose first packet end was past the budget */
  unsigned long slowCopies;   /* copies the feedback found slow (the buffers were full) */
  unsigned long maxRing;      /* the most packet ends held at once */
  h5sf_u64 cycTrickle;        /* TSC cycles, summed over the trickle's copies (t1 - t0) */
  h5sf_u64 cycOther;          /* the same over every other timed copy (cap, alias, sync, wrap) */
  unsigned long timedCopies;  /* copies timed (both kinds) */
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
  "busy", "flush", "lock", "unlock", "get", "gamma", "state", "close", "disarm", "trickle"
};
static const char *const h5sfRefuseName[H5SF_R_N] = {
  "-", "badvalue", "trickle-is-p2", "asm-build", "windowed", "bump", "aa", "aaf", "nohw",
  "fence-taken", "fifo", "kernel32", "section", "views", "alias-proof", "plain-alloc",
  "no-tsc", "ring-alloc"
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
  c->lead = H5SF_DEF_LEAD; c->bw = H5SF_DEF_BW;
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

/* mode 1's two knobs, after h5sfConfigure (which sets their defaults): L in bytes, 64-65536 (it
 * need not be whole lines: the budget is rounded, not L), and BW in bytes a microsecond, 1-10000.
 * A value that does not parse or is out of range keeps its default and sets badKnob. */
static void h5sfConfigureTrickle(h5sf_cfg *c, const char *lead, const char *bw)
{
  unsigned long v;
  if (lead && *lead) {
    if (h5sfParseU(lead, &v) && v >= H5SF_MIN_LEAD && v <= H5SF_MAX_LEAD) c->lead = v; else c->badKnob = 1;
  }
  if (bw && *bw) {
    if (h5sfParseU(bw, &v) && v >= 1 && v <= H5SF_MAX_BW) c->bw = v; else c->badKnob = 1;
  }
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
  if (c->mode != H5SF_MODE_TRICKLE && c->mode != H5SF_MODE_SHADOW && c->mode != H5SF_MODE_BISECT)
    return H5SF_R_BADVALUE;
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
 * position: copy itself when the backlog is within the cap; fp when keep is 0 - every mode
 * arms with keep 0, so the cap copies everything, to fifoPtr, a packet's end; else the last
 * line boundary that leaves at least `keep` bytes behind - never past fp, never before copy,
 * and possibly inside a packet. With keep = cap - slice and slice at least a line, what is
 * left is under keep + a line, so within the cap. No mode uses keep > 0: mode 1's trickle
 * ends on packet ends instead (h5sfRingTake). */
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

/* ---- mode 1: the model of the posted-write buffer (design 5.2), in TSC cycles ---- */

/* From the TSC rate (Hz), BW (bytes a microsecond) and L (bytes): cycles a byte and bytes a
 * cycle in 16.16, L and a line in cycles. 0 when a value is out of range or a result is 0 or
 * would not fit 31 bits: the glue then refuses the open (no-tsc), never guesses a rate.
 * .124: 2004.54 MHz, 230 B/us, L 940 -> 8.715 cycles a byte (571165), 7519, 8192 and 557. */
static int h5sfModelParams(h5sf_u64 tscHz, unsigned long bw, unsigned long lead, unsigned long *cpb16,
                           unsigned long *bpc16, unsigned long *leadCyc, unsigned long *lineCyc)
{
  h5sf_u64 bus, c, b, l, n;
  if (tscHz < 1000000ull || tscHz > 100000000000ull) return 0;
  if (bw < 1 || bw > H5SF_MAX_BW || lead < H5SF_MIN_LEAD || lead > H5SF_MAX_LEAD) return 0;
  bus = (h5sf_u64) bw * 1000000ull;                     /* bytes a second */
  c = (tscHz << 16) / bus;
  b = (bus << 16) / tscHz;
  l = ((h5sf_u64) lead * c) >> 16;
  n = ((h5sf_u64) H5SF_LINE * c) >> 16;
  if (!c || !b || !l || !n || c > 0x7FFFFFFFull || b > 0x7FFFFFFFull || l > 0x7FFFFFFFull || n > l) return 0;
  *cpb16 = (unsigned long) c;
  *bpc16 = (unsigned long) b;
  *leadCyc = (unsigned long) l;
  *lineCyc = (unsigned long) n;
  return 1;
}

/* the bytes the model still holds at `now`: what drains by tDrain, rounded up, at most L's */
static unsigned long h5sfOut(h5sf_u64 tDrain, h5sf_u64 now, unsigned long leadCyc, unsigned long bpc16)
{
  h5sf_u64 ahead;
  if (tDrain <= now) return 0;
  ahead = tDrain - now;
  if (ahead > leadCyc) ahead = leadCyc;
  return (unsigned long) ((ahead * bpc16 + 0xFFFFull) >> 16);
}

/* A site's budget: at most a slice, never more than L outstanding by the model, never more than
 * the backlog, rounded down to whole lines. 0: nothing may be copied now. */
static unsigned long h5sfBudget(unsigned long lead, unsigned long slice, unsigned long out,
                                unsigned long backlog)
{
  unsigned long n;
  if (out >= lead) return 0;
  n = lead - out;
  if (n > slice) n = slice;
  if (n > backlog) n = backlog;
  return n & ~(H5SF_LINE - 1);
}

/* The model after a copy of `bytes` that ran from t0 to t1. The bytes drain after whatever the
 * model already held: max(t0, tDrain) + bytes x cycles-a-byte, never past t1 + L (the buffers
 * hold no more). The feedback (design 5.2): a copy that took longer than a quarter of its drain
 * time plus H5SF_SLOW_CYC did not just issue its stores - it stalled on full posted buffers (the
 * chip was busy, or BW is set too high), so they are full now: t1 + L. *slow says which. */
static h5sf_u64 h5sfAfterCopy(h5sf_u64 tDrain, h5sf_u64 t0, h5sf_u64 t1, unsigned long bytes,
                              unsigned long cpb16, unsigned long leadCyc, int *slow)
{
  const h5sf_u64 busy = ((h5sf_u64) bytes * cpb16) >> 16;
  h5sf_u64 full, t;
  if (t1 < t0) t1 = t0;                                 /* a TSC never runs back; if one did, no time passed */
  full = t1 + leadCyc;
  *slow = (t1 - t0) > (busy >> 2) + H5SF_SLOW_CYC;
  if (*slow) return full;
  t = ((tDrain > t0) ? tDrain : t0) + busy;
  return (t < full) ? t : full;
}

/* the fast path's test: from this TSC time on, the model has a line of room */
static h5sf_u64 h5sfReady(h5sf_u64 tDrain, unsigned long leadCyc, unsigned long lineCyc)
{
  const h5sf_u64 d = (leadCyc > lineCyc) ? (h5sf_u64) (leadCyc - lineCyc) : 0;
  return (tDrain > d) ? tDrain - d : 0;
}

/* ---- mode 1: the packet ends not yet copied, a ring of byte offsets from fifoStart, rising,
 * every entry in (copy, fp]. A room check's fifoPtr is a packet's end (fifoPtr is published only
 * there). Entries are kept at least a line apart, so a backlog of B bytes holds at most B / 64 + 1
 * of them; a room check closer than a line to the newest entry adds none (fp itself is always a
 * candidate, below), and a full ring adds none: a coarser choice, never a wrong one. ---- */

static void h5sfRingClear(h5sf_state *s)
{
  s->ringHead = s->ringTail = 0;
  s->ringLast = 0;
}

/* drop the entries at or before `off` (copied) */
static void h5sfRingDrop(h5sf_state *s, unsigned long off)
{
  while (s->ringHead != s->ringTail && s->ring[s->ringHead & (H5SF_RING - 1)] <= off)
    s->ringHead++;
}

/* a room check: drop what is copied, record fp */
static void h5sfRingPush(h5sf_state *s, unsigned long copyOff, unsigned long fpOff)
{
  unsigned long n;
  h5sfRingDrop(s, copyOff);
  if (fpOff <= copyOff) return;
  n = s->ringTail - s->ringHead;
  if (n && (fpOff < s->ringLast + H5SF_LINE || n >= H5SF_RING)) return;
  s->ring[s->ringTail & (H5SF_RING - 1)] = (unsigned int) fpOff;
  s->ringTail++;
  s->ringLast = fpOff;
  if (n + 1 > s->maxRing) s->maxRing = n + 1;
}

/* the first packet end after copyOff (after a push with fp past copy the ring holds one) */
static unsigned long h5sfRingFirst(const h5sf_state *s, unsigned long fpOff)
{
  return (s->ringHead != s->ringTail) ? s->ring[s->ringHead & (H5SF_RING - 1)] : fpOff;
}

/* the last packet end at or before copyOff + budget - fp itself when it is inside - or 0: none */
static unsigned long h5sfRingTake(const h5sf_state *s, unsigned long copyOff, unsigned long fpOff,
                                  unsigned long budget)
{
  const unsigned long limit = copyOff + budget;
  unsigned long i, best = 0;
  if (fpOff <= limit) return fpOff;
  for (i = s->ringHead; i != s->ringTail; i++) {
    const unsigned long e = s->ring[i & (H5SF_RING - 1)];
    if (e > limit) break;
    best = e;
  }
  return best;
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
 * detach. Bytes "sites" are every drain type but cap and alias, "forced" those two (v1's
 * split, kept). v2 appends mode 1's: the knobs (lead, bw, the measured TSC MHz) and P2's
 * split - bytes_trickle (the room checks' trickle) against bytes_sync (every other site:
 * the sync points, the wrap, MakeRoom) and bytes_forced - then the trickle's counters and the
 * cycles its timed copies took. */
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
  h5sfPutKV(&o, "lead", s->lead ? s->lead : c->lead);
  h5sfPutKV(&o, "bw", s->bw ? s->bw : c->bw);
  h5sfPutKV(&o, "tsc", s->tscMhz);
  h5sfPutKV(&o, "bytes_trickle", s->bytes[H5SF_D_TRICKLE]);
  h5sfPutKV(&o, "bytes_sync", sites - s->bytes[H5SF_D_TRICKLE]);
  h5sfPutKV(&o, "trickle_copies", s->drains[H5SF_D_TRICKLE]);
  h5sfPutKV(&o, "trickle_misses", s->trickleMisses);
  h5sfPutKV(&o, "slow_copies", s->slowCopies);
  h5sfPutKV(&o, "maxring", s->maxRing);
  h5sfPutKV(&o, "cyc_trickle", s->cycTrickle);
  h5sfPutKV(&o, "cyc_other", s->cycOther);
  h5sfPutKV(&o, "timed_copies", s->timedCopies);
  h5sfPutS(&o, "\r\n");
  *o.p = 0;
  return (unsigned) (o.p - buf);
}

#endif /* H5SHADOW_IMPL */
#endif /* H5SHADOW_H */
