/*
** [retro3dfx voodoo2] p5math.c - pow() for a plain Pentium (P54C).
**
** mingw-w64's libmingwex pow() is built for i686 and executes CMOV and
** FCOMI/FUCOMI, which a P54C (the Voodoo 2 box .243: family 5, no CMOV, no
** MMX) does not have - an illegal-instruction fault. sst1InitGammaRGB() calls
** pow() on every grSstWinOpen, so the whole driver would die on its first use.
** Linking this object first makes the linker take this pow() and never pull
** libmingwex's. Only the plain x87 instructions every 387+ has are used:
** fyl2x, frndint, f2xm1, fscale.
**
** The gamma code only needs pow(x, y) with 0 <= x <= 1; the general cases are
** still handled so nothing else that reaches pow() is silently wrong.
*/
#include <math.h>

static double p5_exp2(double t)
{
    double r;
    /* 2^t = 2^frac(t) * 2^int(t) */
    __asm__ ("fld %%st(0)\n\t"        /* t t           */
             "frndint\n\t"            /* i t           */
             "fxch\n\t"               /* t i           */
             /* st0 = st0 - st1. Destination st(0) on purpose: AT&T
                syntax reverses fsub/fsubr when the destination is st(i). */
             "fsub %%st(1), %%st\n\t" /* f=t-i i       */
             "f2xm1\n\t"              /* 2^f-1 i       */
             "fld1\n\t"
             "faddp\n\t"              /* 2^f i         */
             "fscale\n\t"             /* 2^f*2^i i     */
             "fstp %%st(1)"           /* result        */
             : "=t" (r) : "0" (t));
    return r;
}

static double p5_log2(double x)
{
    double r;
    __asm__ ("fld1\n\tfxch\n\tfyl2x" : "=t" (r) : "0" (x));   /* 1 * log2(x) */
    return r;
}

double pow(double x, double y)
{
    double ay, fy;
    int neg = 0;

    if (y == 0.0) return 1.0;
    if (x == 1.0) return 1.0;
    if (x == 0.0) return (y > 0.0) ? 0.0 : HUGE_VAL;
    if (x < 0.0) {
        ay = (y < 0.0) ? -y : y;
        /* an integral exponent only; anything else has no real result */
        __asm__ ("frndint" : "=t" (fy) : "0" (y));
        if (fy != y) return 0.0 / 0.0;
        if (ay < 9007199254740992.0) {
            /* odd integer -> negative result */
            double half = y * 0.5, hr;
            __asm__ ("frndint" : "=t" (hr) : "0" (half));
            neg = (hr != half);
        }
        x = -x;
    }
    {
        double r = p5_exp2(y * p5_log2(x));
        return neg ? -r : r;
    }
}
