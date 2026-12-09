/* SPDX-License-Identifier: MIT */
/* Deterministic sin/cos/exp for the tables of LXSRC.
 *
 * libm results differ between platforms by up to an ulp or so (glibc, UCRT, Apple, musl...), and the window,
 * taper and twiddle tables are computed with them. That alone would break bit-identical output across systems.
 * These functions use only +, -, *, / and exact power-of-two scaling, which IEEE 754 defines exactly, so they give
 * the same bits everywhere as long as the compiler keeps IEEE semantics (no -ffast-math, no FMA contraction,
 * no x87 excess precision). Accuracy is about 1 ulp, far below anything the resampler can show.
 *
 * With -DLXSRC_LIBM_TABLES the library uses libm instead, which reproduces the output bits of LXSRC 1.0. */
#include "lxfft.h"
#include <string.h>
#include <float.h>
#include <math.h>   /* HUGE_VAL only */

#if defined(FLT_EVAL_METHOD) && FLT_EVAL_METHOD != 0 && !defined(LXSRC_ALLOW_EXCESS_PRECISION)
#error "LXSRC needs FLT_EVAL_METHOD == 0 (SSE2 or NEON floating point, no x87) for its bit-identity guarantee"
#endif

/* sin(t) and cos(t) for 0 <= t <= pi/4, Taylor series to t^17 / t^18 (truncation error < 1e-19). */
static void sincos_oct(double t, double *c, double *s)
{
    const double t2 = t * t;
    /* sin: t - t^3/3! + t^5/5! - ... + t^17/17! */
    double sn = 1.0 / 355687428096000.0;                  /* 1/17! */
    sn = -1.0 / 1307674368000.0 + t2 * sn;                /* 1/15! */
    sn = 1.0 / 6227020800.0 + t2 * sn;                    /* 1/13! */
    sn = -1.0 / 39916800.0 + t2 * sn;                     /* 1/11! */
    sn = 1.0 / 362880.0 + t2 * sn;                        /* 1/9! */
    sn = -1.0 / 5040.0 + t2 * sn;                         /* 1/7! */
    sn = 1.0 / 120.0 + t2 * sn;                           /* 1/5! */
    sn = -1.0 / 6.0 + t2 * sn;                            /* 1/3! */
    *s = t + t * (t2 * sn);
    /* cos: 1 - t^2/2! + t^4/4! - ... + t^18/18! */
    double cs = -1.0 / 6402373705728000.0;                /* 1/18! */
    cs = 1.0 / 20922789888000.0 + t2 * cs;                /* 1/16! */
    cs = -1.0 / 87178291200.0 + t2 * cs;                  /* 1/14! */
    cs = 1.0 / 479001600.0 + t2 * cs;                     /* 1/12! */
    cs = -1.0 / 3628800.0 + t2 * cs;                      /* 1/10! */
    cs = 1.0 / 40320.0 + t2 * cs;                         /* 1/8! */
    cs = -1.0 / 720.0 + t2 * cs;                          /* 1/6! */
    cs = 1.0 / 24.0 + t2 * cs;                            /* 1/4! */
    cs = -0.5 + t2 * cs;                                  /* 1/2! */
    *c = 1.0 + t2 * cs;
}

void lx_sincos_frac(unsigned long long k, unsigned long long n, double *c, double *s)
{
    /* angle = 2 pi k / n = (pi/4) * (8k / n): octant o and the position inside it, both exact in integers */
    static const double PI4 = 0.78539816339744830962;
    k %= n;
    const unsigned long long k8 = 8 * k, o = k8 / n, r = k8 % n;
    double c0, s0;
    if (o & 1) sincos_oct(PI4 * ((double)(n - r) / (double)n), &c0, &s0);   /* angle = (o+1) pi/4 - phi */
    else       sincos_oct(PI4 * ((double)r / (double)n), &c0, &s0);         /* angle = o pi/4 + theta */
    switch (o) {
        case 0: *c = c0;  *s = s0;  break;
        case 1: *c = s0;  *s = c0;  break;
        case 2: *c = -s0; *s = c0;  break;
        case 3: *c = -c0; *s = s0;  break;
        case 4: *c = -c0; *s = -s0; break;
        case 5: *c = -s0; *s = -c0; break;
        case 6: *c = s0;  *s = -c0; break;
        default: *c = c0; *s = -s0; break;
    }
    if (r == 0 && (o & 1) == 0) {          /* exact values on the axes */
        if (o == 0) { *c = 1; *s = 0; } else if (o == 2) { *c = 0; *s = 1; }
        else if (o == 4) { *c = -1; *s = 0; } else if (o == 6) { *c = 0; *s = -1; }
    }
}

static double pow2i(int e)                 /* 2^e for -1022 <= e <= 1023, exact */
{
    unsigned long long b = (unsigned long long)(e + 1023) << 52;
    double d; memcpy(&d, &b, sizeof d); return d;
}

double lx_exp(double x)
{
    if (x != x) return x;
    if (x > 709.0) return HUGE_VAL;
    if (x < -708.0) return 0.0;
    static const double INV_LN2 = 1.4426950408889634074;
    static const double LN2_HI = 6.93147180369123816490e-01;  /* 0x3FE62E42FEE00000: low bits zero, k*LN2_HI exact */
    static const double LN2_LO = 1.90821492927058770002e-10;
    double kd = x * INV_LN2;
    kd = kd >= 0 ? (double)(long long)(kd + 0.5) : -(double)(long long)(0.5 - kd);
    const double r = (x - kd * LN2_HI) - kd * LN2_LO;           /* |r| <= 0.35 */
    double p = 1.0 / 6227020800.0;                               /* Taylor to r^13 */
    p = 1.0 / 479001600.0 + r * p;
    p = 1.0 / 39916800.0 + r * p;
    p = 1.0 / 3628800.0 + r * p;
    p = 1.0 / 362880.0 + r * p;
    p = 1.0 / 40320.0 + r * p;
    p = 1.0 / 5040.0 + r * p;
    p = 1.0 / 720.0 + r * p;
    p = 1.0 / 120.0 + r * p;
    p = 1.0 / 24.0 + r * p;
    p = 1.0 / 6.0 + r * p;
    p = 0.5 + r * p;
    const double e = 1.0 + (r + r * (r * p));
    int k = (int)kd;
    if (k > 1023) return e * pow2i(1023) * 2.0;
    if (k < -1022) return e * pow2i(-1022) * pow2i(k + 1022);   /* not reached for x >= -708 */
    return e * pow2i(k);
}

/* sin(x) and cos(x) for any |x| < 1e6: reduction by pi/2 in two parts (the head has 33 bits, so q * head is exact
 * for |q| < 2^20), then the octant series. */
void lx_sincos(double x, double *c, double *s)
{
    static const double INV_PIO2 = 6.36619772367581382433e-01;
    static const double PIO2_HI = 1.57079632673412561417e+00;    /* 0x3FF921FB54400000 */
    static const double PIO2_LO = 6.07710050650619224932e-11;
    double qd = x * INV_PIO2;
    qd = qd >= 0 ? (double)(long long)(qd + 0.5) : -(double)(long long)(0.5 - qd);
    const double r = (x - qd * PIO2_HI) - qd * PIO2_LO;          /* |r| <= pi/4 (+ an ulp) */
    double c0, s0;
    sincos_oct(r < 0 ? -r : r, &c0, &s0);
    if (r < 0) s0 = -s0;
    switch ((int)((long long)qd & 3)) {
        case 0: *c = c0;  *s = s0;  break;
        case 1: *c = -s0; *s = c0;  break;
        case 2: *c = -c0; *s = -s0; break;
        default: *c = s0; *s = -c0; break;
    }
}

/* erf(x) for x >= 0 by the series (2 / sqrt(pi)) e^{-x^2} sum 2^n x^{2n+1} / (1 * 3 * ... * (2n+1)): all terms are
 * positive, so nothing cancels. From x = 6 on erf is 1 in double. */
static double erf_pos(double x)
{
    if (x >= 6.0) return 1.0;
    const double x2 = x * x;
    double term = x, sum = x;
    for (int n = 1; n < 400; n++) {
        term *= 2.0 * x2 / (double)(2 * n + 1);
        sum += term;
        if (term < 1e-19 * sum) break;
    }
    const double r = 1.12837916709551257390 * lx_exp(-x2) * sum;
    return r > 1.0 ? 1.0 : r;
}

/* Standard normal distribution function, absolute accuracy about 1e-16. */
double lx_ndtr(double z)
{
    static const double SQRT1_2 = 0.70710678118654752440;
    return z >= 0 ? 0.5 + 0.5 * erf_pos(z * SQRT1_2) : 0.5 - 0.5 * erf_pos(-z * SQRT1_2);
}
