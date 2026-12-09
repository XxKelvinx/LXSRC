/* SPDX-License-Identifier: MIT */
/* Double-double arithmetic and a double-double FFT for the profile "fatality" (LXSRC 1.5). Internal header.
 *
 * A double-double (DD) value is the unevaluated sum hi + lo of two doubles with |lo| <= ulp(hi)/2, about 106
 * bits of precision. Everything is built from IEEE double + - * / only (error-free transforms after Knuth and
 * Dekker, no FMA), so with -ffp-contract=off the bits are the same on every platform. Under -ffast-math the error
 * terms would be optimised away; the profile then does not exist (lx_dd_available() returns 0).
 *
 * Complex DD data is stored as 4 doubles per value: re.hi, re.lo, im.hi, im.lo. */
#ifndef LX_DD_H
#define LX_DD_H
#include <stddef.h>

#define LX_DD_MAXST 64

typedef struct {
    int p;                    /* radix */
    size_t n, s, m;           /* current length, stride, n / p */
    double *tw;               /* W_n^{q t}, complex DD, index q * p + t */
    double *wp;               /* W_p^{j t}, complex DD, index j * p + t (radices other than 2 and 4) */
} lx_dd_stage;

typedef struct lx_ddfft {
    size_t n;
    int ns, sign;
    lx_dd_stage st[LX_DD_MAXST];
} lx_ddfft;

int        lx_dd_available(void);
lx_ddfft  *lx_ddfft_create(size_t n, int sign);
void       lx_ddfft_destroy(lx_ddfft *p);
/* Unnormalised, in place in x (4n doubles); work must hold 4n doubles. simd: LX_DD_SIMD_NONE or a lane variant
 * the CPU supports (lx_dd_simd_for()); every variant gives the same bits. */
enum { LX_DD_SIMD_NONE = 0, LX_DD_SIMD_AVX2 = 1 };
void       lx_ddfft_exec(const lx_ddfft *p, double *x, double *work, int simd);
/* The lane variant for a kernel path (LXSRC_CPU_*): AVX2 needs FMA as well */
int        lx_dd_simd_for(int cpu_path);
/* lx_dd_avx2.c: iterations [0, n - n % 4) of a stage with 4 lanes; returns how many it did (0 = radix not there) */
size_t     lx_dd_stage_avx2(const lx_dd_stage *S, int sign, const double *x, double *y, size_t n);

/* e^{sign 2 pi i k / n} in DD: out[0..3] = re.hi, re.lo, im.hi, im.lo */
void       lx_dd_unit(unsigned long long k, unsigned long long n, int sign, double *out);

/* Exact product of two doubles as DD (hi, lo) */
void       lx_dd_two_prod(double a, double b, double *hi, double *lo);
/* (hi, lo) * b and (hi, lo) / b for a double b, result in (hi, lo) */
void       lx_dd_mul_d(double *hi, double *lo, double b);
void       lx_dd_div_d(double *hi, double *lo, double b);
/* complex DD z (4 doubles) times the complex double hr + i hq, in place */
void       lx_dd_cmul_d(double *z, double hr, double hq);

#endif
