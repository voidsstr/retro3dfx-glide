/*
** [retro3dfx voodoo2] v2fifo.h - FX_V2_FIFORATE: what one CMDFIFO word costs the CPU on
** this box, read once at the open.
**
**   FX_V2_FIFORATE=1    at the end of the first successful grSstWinOpen of this DLL (after
**                       the splash, before FX_V2_PROF starts sampling), Glide writes
**                       V2FIFO_WORDS (16,384) CMDFIFO packet-0 NOPs through its own FIFO and
**                       times them with RDTSC, in four patterns:
**                         b2b     the stores back to back, eight to a loop pass
**                         spread  one store between two dependent x87 operations (an fmul
**                                 and an fadd), the way an emit loop spreads its stores
**                         fp      the spread loop with its store sent to a cached word: the
**                                 x87 work alone, which spread minus fp leaves the store's
**                                 exposed cost over
**                         busy    b2b again, queued behind V2FIFO_CLEARS full-screen
**                                 grBufferClear calls the chip is still filling
**                       Every figure goes to FX_V2_TRACE - the only output, so with
**                       FX_V2_TRACE unset nothing runs - as the clocks for the 16,384
**                       words and the clocks per word to 1/100. The words go out in
**                       V2FIFO_CHUNK pieces; each piece is made room for the way every Glide
**                       packet is (_FifoMakeRoom), OUTSIDE the timed stores, and the time
**                       with those room checks is reported beside it. V2FIFO_PASSES passes;
**                       the result line takes the smaller figure of each pattern.
**   unset, empty, "0"   nothing: one GetEnvironmentVariable at the first open.
**
** A packet-0 NOP is the word 0: bits 2:0 = 000 (packet type 0), bits 5:3 = 000 (NOP), the
** rest reserved (31:29, written 0) or the jump address, which a NOP does not use (Voodoo2
** spec r1.16, 11.3.3). The chip parses it and does nothing else.
**
** WHY (2026-12-21; retro-agent voodoo-cleanroom/docs/v2-minigl-plan.md 3.3, "If the bus is
** exposed", and its risk R4): mglx's step C writes about 48,000 FIFO words a frame from its
** own emit loop, where Glide's triangle setup writes them today. Nothing measured says what a
** word costs on .243 (Pentium 166 P54C, 430HX, PCI Voodoo 2). At 6 clocks a word that is
** about 0.3M clocks a frame that step C keeps; at about 15 the loop is bus-bound. The P5's
** write buffers are a few entries deep, so stores issued back to back can stall even when the
** average rate is under the bus limit; an emit loop spreads them between FP instructions.
** This reads both, and the same stores behind work the chip is still doing.
**
** Limits of the reading: RDTSC does not wait for the write buffers, so up to their depth of
** stores per chunk can drain after the second read (under 0.2 % of a 1,024-word chunk). An
** interrupt inside a timed span is counted; the second pass shows one. "busy" overlaps the
** chip's fills only while they last: the clears are queued ahead of the stores, and nothing
** here says how long they kept the chip busy.
**
** Header-only, like v2trace.h and v2tgt.h. Everything here compiles and runs on a 64-bit
** x86 host too - the loops are written without operand-size suffixes on their register forms -
** for retro-agent's tests/python/test_voodoo2_fiforate.py. The Glide side (the room checks,
** the clears, the trace) is in glide2x/cvg/glide/src/gsst.c, _grV2FifoRate.
*/
#ifndef V2FIFO_H
#define V2FIFO_H

#define V2FIFO_WORDS  16384u   /* NOPs one pattern writes */
#define V2FIFO_CHUNK   1024u   /* words between two room checks: a multiple of 8 */
#define V2FIFO_PASSES     2u
#define V2FIFO_CLEARS     4u   /* busy: full-screen clears queued ahead of the NOPs */

/* FX_V2_FIFORATE's value: on unless empty or exactly "0" (NULL = unset = off) */
static int __attribute__((unused))
v2fifo_on(const char *s)
{
    return s && s[0] && !(s[0] == '0' && s[1] == '\0');
}

/* clocks per word, to 1/100; 0 for no words */
static unsigned long __attribute__((unused))
v2fifo_x100(unsigned long long clk, unsigned long words)
{
    return words ? (unsigned long)((clk * 100ULL) / words) : 0UL;
}

/* what a spread store adds to the x87 work around it, per word to 1/100 (never below 0) */
static unsigned long __attribute__((unused))
v2fifo_exposed_x100(unsigned long long spread, unsigned long long fp, unsigned long words)
{
    return spread > fp ? v2fifo_x100(spread - fp, words) : 0UL;
}

static unsigned long long __attribute__((unused))
v2fifo_min(unsigned long long a, unsigned long long b)
{
    return a < b ? a : b;
}

#if defined(__GNUC__) && (defined(__i386__) || defined(__x86_64__))
/* RDTSC: the P54C has it (a 486 does not - the caller checks CPUID first). The "memory"
 * clobber keeps the compiler from moving a store across it. */
static __inline__ unsigned long long
v2fifo_rdtsc(void)
{
    unsigned int lo, hi;
    __asm__ __volatile__("rdtsc" : "=a"(lo), "=d"(hi) : : "memory");
    return ((unsigned long long)hi << 32) | lo;
}

/* CPUID leaf 1's EDX: bit 4 is the time-stamp counter. Only where CPUID exists. */
static unsigned int __attribute__((unused))
v2fifo_cpuid1_edx(void)
{
    unsigned int a = 1, b, c, d;
    __asm__ __volatile__("cpuid" : "+a"(a), "=b"(b), "=c"(c), "=d"(d));
    return d;
}

static const float v2fifo_half = 0.5f;

/* n words (a multiple of 8; the rest are not written) of the NOP, one store after another.
 * Returns the clocks the stores took. */
static unsigned long long __attribute__((unused, noinline))
v2fifo_b2b(void *p, unsigned long n)
{
    unsigned long n8 = n >> 3;
    unsigned long long t0, t1;
    if (!n8) return 0;
    t0 = v2fifo_rdtsc();
    __asm__ __volatile__(
        "1:\n\t"
        "mov %%eax, 0(%0)\n\t"
        "mov %%eax, 4(%0)\n\t"
        "mov %%eax, 8(%0)\n\t"
        "mov %%eax, 12(%0)\n\t"
        "mov %%eax, 16(%0)\n\t"
        "mov %%eax, 20(%0)\n\t"
        "mov %%eax, 24(%0)\n\t"
        "mov %%eax, 28(%0)\n\t"
        "lea 32(%0), %0\n\t"
        "dec %1\n\t"
        "jnz 1b"
        : "+&r"(p), "+&r"(n8)
        : "a"(0)
        : "memory", "cc");
    t1 = v2fifo_rdtsc();
    return t1 - t0;
}

/* n words of the NOP, each store between an fmul and the fadd that needs its result
 * (x = x * 0.5 + 1.0, which stays near 2.0: no denormal, no overflow). The x87 stack is
 * left as it was found; the clobbers give the three slots the loop uses. Every walking
 * register is early-clobbered ("+&r"): without it gcc -O2 may give an input that holds the
 * same value the same register - on the host, fponly's sink and its walking pointer shared
 * one, and the stores walked up the stack. */
static unsigned long long __attribute__((unused, noinline))
v2fifo_spread(void *p, unsigned long n)
{
    unsigned long long t0, t1;
    if (!n) return 0;
    t0 = v2fifo_rdtsc();
    __asm__ __volatile__(
        "fld1\n\t"                      /* st(2): the addend, 1.0 */
        "flds %3\n\t"                   /* st(1): the factor, 0.5 */
        "fld1\n\t"                      /* st(0): x */
        "1:\n\t"
        "fmul %%st(1), %%st\n\t"
        "mov %%eax, (%0)\n\t"           /* the NOP, inside the fmul's latency */
        "fadd %%st(2), %%st\n\t"
        "lea 4(%0), %0\n\t"
        "dec %1\n\t"
        "jnz 1b\n\t"
        "fstp %%st(0)\n\t"
        "fstp %%st(0)\n\t"
        "fstp %%st(0)"
        : "+&r"(p), "+&r"(n)
        : "a"(0), "m"(v2fifo_half)
        : "memory", "cc", "st", "st(1)", "st(2)");
    t1 = v2fifo_rdtsc();
    return t1 - t0;
}

/* the spread loop, instruction for instruction, with its store sent to *sink - a word read
 * first, so the store hits the cache. The x87 work's own clocks. */
static unsigned long long __attribute__((unused, noinline))
v2fifo_fponly(volatile unsigned int *sink, unsigned long n)
{
    void *q = (void *)sink;             /* walks like spread's pointer; nothing is stored there */
    unsigned long long t0, t1;
    if (!n) return 0;
    (void)*sink;                        /* a P5 does not allocate a line on a write miss */
    t0 = v2fifo_rdtsc();
    __asm__ __volatile__(
        "fld1\n\t"
        "flds %3\n\t"
        "fld1\n\t"
        "1:\n\t"
        "fmul %%st(1), %%st\n\t"
        "mov %%eax, (%4)\n\t"
        "fadd %%st(2), %%st\n\t"
        "lea 4(%0), %0\n\t"
        "dec %1\n\t"
        "jnz 1b\n\t"
        "fstp %%st(0)\n\t"
        "fstp %%st(0)\n\t"
        "fstp %%st(0)"
        : "+&r"(q), "+&r"(n)
        : "a"(0), "m"(v2fifo_half), "r"(sink)
        : "memory", "cc", "st", "st(1)", "st(2)");
    t1 = v2fifo_rdtsc();
    return t1 - t0;
}
#endif /* __GNUC__ && x86 */

#endif /* V2FIFO_H */
