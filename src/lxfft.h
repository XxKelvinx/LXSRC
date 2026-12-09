/* SPDX-License-Identifier: MIT */
/* lxfft - complex mixed-radix FFT (Stockham) for LXSRC. Internal header.
 *
 * Any length; fast butterflies for 2, 3, 4, 5, 7, a generic path for other prime factors. Complex data is stored
 * interleaved (re, im) in plain real arrays, so no C99 complex type is needed and MSVC can build it.
 * Execution does not allocate: the caller passes a work buffer of n complex values. A plan is immutable once
 * created and may be used by several threads at the same time.
 *
 * Precision: double by default, float with -DLXSRC_F32. Twiddle factors are always computed in double from
 * exact rational angles with the library's own sin/cos (lx_math.c) and rounded once, so the tables are the same
 * bits on every platform and libm. */
#ifndef LXFFT_H
#define LXFFT_H
#include <stddef.h>

#ifdef LXSRC_F32
typedef float lxfft_real;
#else
typedef double lxfft_real;
#endif

#if defined(_MSC_VER) && !defined(__clang__)
#define LX_RESTRICT __restrict
#else
#define LX_RESTRICT restrict
#endif

#define LXFFT_MAXST 64

typedef struct {
    int p;                    /* radix */
    size_t n, s, m;           /* current length, stride (product of earlier radices), n / p */
    lxfft_real *tw;           /* W_n^{q t}, complex, index q * p + t */
    lxfft_real *wp;           /* W_p^{j t}, complex, index j * p + t (generic radix only) */
    lxfft_real *twt;          /* first radix-4 stage only: W_n^{q t} for t = 1..3, index (t - 1) * m + q */
} lxfft_stage;

struct lx_kernels;

typedef struct lxfft {
    size_t n;
    int ns, sign;
    lxfft_stage st[LXFFT_MAXST];
    const struct lx_kernels *k;
} lxfft;

/* sign = -1: e^{-2 pi i jk/n} (forward), +1: backward. Uses the CPU path given by cpu (an LXSRC_CPU_* value). */
lxfft *lxfft_create(size_t n, int sign, int cpu);
void   lxfft_destroy(lxfft *p);
/* Unnormalised, in place in x (2n reals, interleaved); work must hold 2n reals. */
void   lxfft_exec(const lxfft *p, lxfft_real *x, lxfft_real *work);

/* Per-CPU-path kernels: the FFT stages and the element-wise loops of a resampler block. All variants are compiled
 * from the same source (lx_kernels.h) and perform the same IEEE operations in the same order. */
typedef struct lx_kernels {
    int id;
    void (*fft)(const lxfft *p, lxfft_real *LX_RESTRICT x, lxfft_real *LX_RESTRICT work);
    void (*window)(lxfft_real *LX_RESTRICT z, const lxfft_real *LX_RESTRICT w, const float *LX_RESTRICT x, long n);
    void (*mul)(lxfft_real *LX_RESTRICT z, const lxfft_real *LX_RESTRICT h, const lxfft_real *LX_RESTRICT x, long n);
    void (*to_float)(float *LX_RESTRICT y, const lxfft_real *LX_RESTRICT x, long n);
    /* 1.2: 64-bit input and output (element-wise, the same operations on every path) */
    void (*window_d)(lxfft_real *LX_RESTRICT z, const lxfft_real *LX_RESTRICT w, const double *LX_RESTRICT x, long n);
    void (*to_double)(double *LX_RESTRICT y, const lxfft_real *LX_RESTRICT x, long n);
    /* 1.3: mono. Spectrum of a real block from its half-length FFT C (M values): Y[k] = H[k] X[k] for k0 <= k < k1
     * (k0 >= 1), and the packed half-length inverse input D[k] for k0 <= k < k1 (k0 >= 1) from Y[0 .. P]. */
    void (*rsplit_f)(lxfft_real *LX_RESTRICT Y, const lxfft_real *LX_RESTRICT C, const lxfft_real *LX_RESTRICT tw,
                     const lxfft_real *LX_RESTRICT h, long M, long k0, long k1);
    void (*rsplit_b)(lxfft_real *LX_RESTRICT D, const lxfft_real *LX_RESTRICT Y, const lxfft_real *LX_RESTRICT tw,
                     long P, long k0, long k1);
} lx_kernels;

/* CPU dispatch (lx_cpu.c) */
const lx_kernels *lx_kernels_for(int cpu);          /* LXSRC_CPU_AUTO picks the forced or detected path */
int lx_cpu_resolve(int cpu);

/* Deterministic math from basic IEEE operations only (lx_math.c) */
void   lx_sincos_frac(unsigned long long k, unsigned long long n, double *c, double *s);   /* angle 2 pi k / n */
void   lx_sincos(double x, double *c, double *s);                                             /* any |x| < 1e6 */
double lx_ndtr(double z);                                                                    /* normal distribution function */
double lx_exp(double x);

#endif
