/* SPDX-License-Identifier: MIT */
/* Double-double arithmetic and FFT for the profile "fatality". See lx_dd.h.
 *
 * The FFT is the same Stockham autosort as lxfft (decimation in frequency, radix 4, 2, 3, 5, 7, generic for other
 * primes), with every addition and multiplication done in DD. Twiddles are computed in DD from the exact rational
 * angle: octant reduction in integers, then Taylor series of sin and cos on [0, pi/4] in DD. */
#include "lx_dd.h"
#include "lx_variants.h"
#include "lxsrc.h"
#include <stdlib.h>
#include <string.h>

int lx_dd_available(void)
{
#if defined(__FAST_MATH__) || defined(LXSRC_FAST_BUILD)
    return 0;
#else
    return 1;
#endif
}

typedef struct { double h, l; } dd;

static inline dd two_sum(double a, double b)
{
    const double s = a + b, bb = s - a;
    dd r = { s, (a - (s - bb)) + (b - bb) };
    return r;
}

static inline dd quick_two_sum(double a, double b)      /* |a| >= |b| */
{
    const double s = a + b;
    dd r = { s, b - (s - a) };
    return r;
}

static inline void split(double a, double *hi, double *lo)
{
    const double t = 134217729.0 * a;                     /* 2^27 + 1 */
    *hi = t - (t - a);
    *lo = a - *hi;
}

static inline dd two_prod(double a, double b)
{
    double ah, al, bh, bl;
    const double p = a * b;
    split(a, &ah, &al); split(b, &bh, &bl);
    dd r = { p, ((ah * bh - p) + ah * bl + al * bh) + al * bl };
    return r;
}

static inline dd dd_add(dd a, dd b)                      /* the "sloppy" addition of lx_dd_stages.h */
{
    dd s = two_sum(a.h, b.h);
    s.l += a.l + b.l;
    return quick_two_sum(s.h, s.l);
}

static inline dd dd_neg(dd a) { dd r = { -a.h, -a.l }; return r; }
static inline dd dd_sub(dd a, dd b) { return dd_add(a, dd_neg(b)); }

static inline dd dd_mul(dd a, dd b)
{
    dd p = two_prod(a.h, b.h);
    p.l += a.h * b.l + a.l * b.h;
    return quick_two_sum(p.h, p.l);
}

static inline dd dd_mul_d(dd a, double b)
{
    dd p = two_prod(a.h, b);
    p.l += a.l * b;
    return quick_two_sum(p.h, p.l);
}

static inline dd dd_div_d(dd a, double b)
{
    const double q1 = a.h / b;
    const dd p = two_prod(q1, b);
    dd s = two_sum(a.h, -p.h);
    s.l -= p.l;
    s.l += a.l;
    const double q2 = (s.h + s.l) / b;
    return quick_two_sum(q1, q2);
}

void lx_dd_two_prod(double a, double b, double *hi, double *lo) { dd r = two_prod(a, b); *hi = r.h; *lo = r.l; }
void lx_dd_mul_d(double *hi, double *lo, double b) { dd a = { *hi, *lo }; a = dd_mul_d(a, b); *hi = a.h; *lo = a.l; }
void lx_dd_div_d(double *hi, double *lo, double b) { dd a = { *hi, *lo }; a = dd_div_d(a, b); *hi = a.h; *lo = a.l; }

/* ---------------------------------------------------------------- twiddles */

/* cos and sin of x = 2 pi m / d with 0 <= m / d <= 1/8, by their Taylor series in DD */
static void sincos_small(unsigned long long m, unsigned long long d, dd *c, dd *s)
{
    static const dd two_pi = { 6.283185307179586232e+00, 2.449293598294706414e-16 };
    dd r = { (double)m, 0.0 };
    r = dd_div_d(r, (double)d);
    const dd x = dd_mul(two_pi, r), x2 = dd_mul(x, x);
    dd ts = x, ss = x, tc = { 1.0, 0.0 }, sc = { 1.0, 0.0 };
    for (int i = 1; i < 40; i++) {
        tc = dd_neg(dd_div_d(dd_mul(tc, x2), (double)((2 * i - 1) * (2 * i))));
        ts = dd_neg(dd_div_d(dd_mul(ts, x2), (double)((2 * i) * (2 * i + 1))));
        sc = dd_add(sc, tc);
        ss = dd_add(ss, ts);
        if ((tc.h < 0 ? -tc.h : tc.h) < 1e-40 && (ts.h < 0 ? -ts.h : ts.h) < 1e-40) break;
    }
    *c = sc; *s = ss;
}

/* e^{sign 2 pi i k / n} from the cosines and sines of 2 pi m / (4 n), 0 <= m <= n / 2 (cs[m]: c, s), or from
 * sincos_small() directly when cs is NULL */
static void unit_from(unsigned long long k, unsigned long long n, int sign, const dd *cs, double *out)
{
    k %= n;
    /* angle 2 pi k / n = quadrant * pi/2 + 2 pi a / (4 n), 0 <= a < n */
    const unsigned long long k4 = 4 * k, qd = k4 / n, a = k4 - qd * n;
    dd c, s;
    if (2 * a <= n) { if (cs) { c = cs[2 * a]; s = cs[2 * a + 1]; } else sincos_small(a, 4 * n, &c, &s); }
    else {                                                                     /* pi/2 - angle */
        if (cs) { c = cs[2 * (n - a) + 1]; s = cs[2 * (n - a)]; }
        else { dd c2, s2; sincos_small(n - a, 4 * n, &c2, &s2); c = s2; s = c2; }
    }
    dd rc, rs;
    switch (qd) {
        case 0: rc = c; rs = s; break;
        case 1: rc = dd_neg(s); rs = c; break;
        case 2: rc = dd_neg(c); rs = dd_neg(s); break;
        default: rc = s; rs = dd_neg(c); break;
    }
    if (sign < 0) rs = dd_neg(rs);
    out[0] = rc.h; out[1] = rc.l; out[2] = rs.h; out[3] = rs.l;
}

void lx_dd_unit(unsigned long long k, unsigned long long n, int sign, double *out) { unit_from(k, n, sign, NULL, out); }

/* ---------------------------------------------------------------- FFT */

typedef struct { dd r, i; } cdd;   /* scalar complex DD for lx_dd_cmul_d() and the generic large radix */

static inline cdd ld(const double *p) { cdd z = { { p[0], p[1] }, { p[2], p[3] } }; return z; }
static inline void st(double *p, cdd z) { p[0] = z.r.h; p[1] = z.r.l; p[2] = z.i.h; p[3] = z.i.l; }
static inline cdd cadd(cdd a, cdd b) { cdd z = { dd_add(a.r, b.r), dd_add(a.i, b.i) }; return z; }
static inline cdd csub(cdd a, cdd b) { cdd z = { dd_sub(a.r, b.r), dd_sub(a.i, b.i) }; return z; }
static inline dd dot2(dd a, dd b, dd c, dd d, int minus)          /* vdot2() of lx_dd_stages.h */
{
    const dd p = two_prod(a.h, b.h), q = two_prod(c.h, d.h);
    const double ea = a.h * b.l + a.l * b.h, ec = c.h * d.l + c.l * d.h;
    dd s = minus ? two_sum(p.h, -q.h) : two_sum(p.h, q.h);
    s.l += minus ? (p.l - q.l) + (ea - ec) : (p.l + q.l) + (ea + ec);
    return quick_two_sum(s.h, s.l);
}
static inline cdd cmul(cdd a, cdd b)
{
    cdd z = { dot2(a.r, b.r, a.i, b.i, 1), dot2(a.r, b.i, a.i, b.r, 0) };
    return z;
}

void lx_dd_cmul_d(double *z, double hr, double hq)
{
    const cdd a = ld(z);
    cdd r = { dd_sub(dd_mul_d(a.r, hr), dd_mul_d(a.i, hq)), dd_add(dd_mul_d(a.r, hq), dd_mul_d(a.i, hr)) };
    st(z, r);
}

static int next_factor(size_t n)
{
    static const int pref[] = { 4, 2, 3, 5, 7 };
    for (int i = 0; i < 5; i++) if (n % pref[i] == 0) return pref[i];
    for (size_t f = 11; f * f <= n; f += 2) if (n % f == 0) return (int)f;
    return (int)n;
}

lx_ddfft *lx_ddfft_create(size_t n, int sign)
{
    if (!lx_dd_available() || n < 1) return NULL;
    lx_ddfft *P = calloc(1, sizeof *P);
    dd *cs = malloc(sizeof(dd) * 2 * (n / 2 + 1));
    if (!P || !cs) { free(P); free(cs); return NULL; }
    /* every twiddle of every stage is a power of W_n, built from the angles 2 pi m / (4 n), m <= n / 2; those come
     * from m = j B + r by the addition theorem, with Taylor series only for the about 2 sqrt(n / 2) angles j B and r */
    const size_t mmax = n / 2;
    size_t B = 1;
    while (B * B < mmax + 1) B++;
    const size_t nj = mmax / B + 1;
    dd *tr = malloc(sizeof(dd) * 2 * B), *tj = malloc(sizeof(dd) * 2 * nj);
    if (!tr || !tj) { free(tr); free(tj); free(cs); free(P); return NULL; }
    const unsigned long long d4 = 4 * (unsigned long long)n;
    for (size_t r = 0; r < B; r++) sincos_small(r, d4, tr + 2 * r, tr + 2 * r + 1);
    for (size_t j = 0; j < nj; j++) sincos_small(j * B, d4, tj + 2 * j, tj + 2 * j + 1);
    for (size_t m = 0; m <= mmax; m++) {
        const dd *a = tj + 2 * (m / B), *b = tr + 2 * (m % B);     /* cos(a+b) = ca cb - sa sb, sin(a+b) = sa cb + ca sb */
        cs[2 * m] = dd_sub(dd_mul(a[0], b[0]), dd_mul(a[1], b[1]));
        cs[2 * m + 1] = dd_add(dd_mul(a[1], b[0]), dd_mul(a[0], b[1]));
    }
    free(tr); free(tj);
    P->n = n; P->sign = sign;
    size_t len = n, s = 1;
    while (len > 1) {
        if (P->ns == LX_DD_MAXST) { free(cs); lx_ddfft_destroy(P); return NULL; }
        lx_dd_stage *S = &P->st[P->ns++];
        const int p = next_factor(len);
        const size_t c = n / len, cp = n / (size_t)p;                           /* W_len = W_n^c, W_p = W_n^cp */
        S->p = p; S->n = len; S->s = s; S->m = len / p;
        S->tw = malloc(sizeof(double) * 4 * S->m * (size_t)p);
        S->wp = malloc(sizeof(double) * 4 * (size_t)p * (size_t)p);
        if (!S->tw || !S->wp) { free(cs); lx_ddfft_destroy(P); return NULL; }
        for (size_t q = 0; q < S->m; q++)
            for (int t = 0; t < p; t++)
                unit_from((unsigned long long)(((q * (size_t)t) % len) * c), (unsigned long long)n, sign, cs,
                          S->tw + 4 * (q * (size_t)p + (size_t)t));
        for (int j = 0; j < p; j++)
            for (int t = 0; t < p; t++)
                unit_from((unsigned long long)((size_t)((j * t) % p) * cp), (unsigned long long)n, sign, cs,
                          S->wp + 4 * (j * p + t));
        len /= (size_t)p; s *= (size_t)p;
    }
    free(cs);
    return P;
}

void lx_ddfft_destroy(lx_ddfft *P)
{
    if (!P) return;
    for (int i = 0; i < P->ns; i++) { free(P->st[i].tw); free(P->st[i].wp); }
    free(P);
}

/* The stages of lx_dd_stages.h with one lane, the reference for every other variant */
#define V double
#define LXDD_LANES 1
static inline double v_add(double a, double b) { return a + b; }
static inline double v_sub(double a, double b) { return a - b; }
static inline double v_mul(double a, double b) { return a * b; }
static inline double v_neg(double a) { return -a; }
static inline double v_set1(double a) { return a; }
static inline void v_two_prod(double a, double b, double *h, double *l) { const dd r = two_prod(a, b); *h = r.h; *l = r.l; }
#include "lx_dd_stages.h"
static inline vcdd v_loadc(const double *p) { vcdd z = { { p[0], p[1] }, { p[2], p[3] } }; return z; }
static inline vcdd v_load(const double *const p[1]) { return v_loadc(p[0]); }
static inline void v_store(double *const p[1], vcdd z) { double *o = p[0]; o[0] = z.r.h; o[1] = z.r.l; o[2] = z.i.h; o[3] = z.i.l; }
#undef V

/* Generic radix for large primes: O(p^2) per group, with a heap buffer instead of the stack array */
static void stagep_big(const lx_dd_stage *S, const double *x, double *y)
{
    const size_t s = S->s, m = S->m;
    const int p = S->p;
    cdd *a = malloc(sizeof(cdd) * (size_t)p);
    if (!a) return;
    for (size_t q = 0; q < m; q++) {
        for (size_t k = 0; k < s; k++) {
            for (int j = 0; j < p; j++) a[j] = ld(x + 4 * (k + s * (q + m * (size_t)j)));
            for (int t = 0; t < p; t++) {
                cdd b = a[0];
                for (int j = 1; j < p; j++) {
                    const size_t jt = ((size_t)j * (size_t)t) % (size_t)p;
                    b = cadd(b, jt ? cmul(a[j], ld(S->wp + 4 * ((size_t)p + jt))) : a[j]);   /* row 1 of wp: W_p^{jt} */
                }
                if (q && t) b = cmul(b, ld(S->tw + 4 * (q * (size_t)p + (size_t)t)));
                st(y + 4 * (k + s * (p * q + (size_t)t)), b);
            }
        }
    }
    free(a);
}

int lx_cpu_avx2_fma(void);           /* lx_cpu.c */

int lx_dd_simd_for(int cpu_path)
{
#if LX_HAVE_AVX2
    static int fma = -1;                                    /* the CPU does not change; a race writes the same value */
    if (fma < 0) fma = lx_cpu_avx2_fma();
    if (cpu_path == LXSRC_CPU_AVX2 && fma) return LX_DD_SIMD_AVX2;
#else
    (void)cpu_path;
#endif
    return LX_DD_SIMD_NONE;
}

void lx_ddfft_exec(const lx_ddfft *P, double *x, double *work, int simd)
{
    double *src = x, *dst = work;
    for (int i = 0; i < P->ns; i++) {
        const lx_dd_stage *S = &P->st[i];
        const size_t cnt = P->n / (size_t)S->p;
        size_t done = 0;
#if LX_HAVE_AVX2
        if (simd == LX_DD_SIMD_AVX2) done = lx_dd_stage_avx2(S, P->sign, src, dst, cnt);
#else
        (void)simd;
#endif
        if (!vstage(S, P->sign, src, dst, done, cnt)) stagep_big(S, src, dst);
        double *t = src; src = dst; dst = t;
    }
    if (src != x) memcpy(x, src, sizeof(double) * 4 * P->n);
}
