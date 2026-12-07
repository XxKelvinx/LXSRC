/* SPDX-License-Identifier: MIT */
/* Kernel template: FFT stages and the element-wise loops of a resampler block.
 *
 * Included by lx_kern_generic.c, lx_kern_sse42.c, lx_kern_avx2.c and lx_kern_neon.c, each compiled with its own
 * instruction-set flags, with LX_KNAME set to the variant name. The code is plain C on interleaved (re, im)
 * arrays; the inner loops run over contiguous memory, so the compiler vectorises them for the target set.
 * Bit-identity across variants: every element goes through the same IEEE operations in the same order, in each
 * variant. Vectorisation only computes several elements at once; it does not change those operations as long as
 * the compiler does not reassociate or contract (no -ffast-math, -ffp-contract=off). Hand-written SIMD, where a
 * variant has it, follows the same rule (see LX_SIMD_* below).
 *
 * Stockham autosort, decimation in frequency. Stage with radix p, current length n, stride s, m = n / p:
 *   a_j = x[k + s (q + m j)],  b_t = sum_j a_j W_p^{j t},  y[k + s (p q + t)] = b_t W_n^{q t}
 * for q < m, k < s. Result in natural order. */
#include "lxfft.h"
#include <string.h>

#define LX_CAT2(a, b) a##_##b
#define LX_CAT(a, b) LX_CAT2(a, b)
#define LX_F(name) LX_CAT(name, LX_KNAME)

typedef lxfft_real R;

/* Complex multiply (ar + i ai)(br + i bi) = (ar br - ai bi) + i (ar bi + ai br): the same operation order as the
 * C99 complex multiply of LXSRC 1.0, so the bits match it. */
#define CMUL_RE(ar, ai, br, bi) ((ar) * (br) - (ai) * (bi))
#define CMUL_IM(ar, ai, br, bi) ((ar) * (bi) + (ai) * (br))

static void LX_F(st2)(const lxfft_stage *S, const R *LX_RESTRICT x, R *LX_RESTRICT y)
{
    const size_t s = S->s, m = S->m;
    for (size_t q = 0; q < m; q++) {
        const R wr = S->tw[2 * (q * 2 + 1)], wi = S->tw[2 * (q * 2 + 1) + 1];
        const R *LX_RESTRICT a0 = x + 2 * s * q, *LX_RESTRICT a1 = x + 2 * s * (q + m);
        R *LX_RESTRICT y0 = y + 2 * s * (2 * q), *LX_RESTRICT y1 = y0 + 2 * s;
        for (size_t k = 0; k < s; k++) {
            const R ur = a0[2 * k], ui = a0[2 * k + 1], vr = a1[2 * k], vi = a1[2 * k + 1];
            const R dr = ur - vr, di = ui - vi;
            y0[2 * k] = ur + vr; y0[2 * k + 1] = ui + vi;
            y1[2 * k] = CMUL_RE(dr, di, wr, wi); y1[2 * k + 1] = CMUL_IM(dr, di, wr, wi);
        }
    }
}

/* sg * i * (dr + i di) = (-sg di) + i (sg dr); sg = +-1, so these are exact sign flips. */
static void LX_F(st4)(const lxfft_stage *S, const R *LX_RESTRICT x, R *LX_RESTRICT y, const R sg)
{
    const size_t s = S->s, m = S->m;
    for (size_t q = 0; q < m; q++) {
        const R *tw = S->tw + 2 * (q * 4);
        const R w1r = tw[2], w1i = tw[3], w2r = tw[4], w2i = tw[5], w3r = tw[6], w3i = tw[7];
        const R *LX_RESTRICT a0 = x + 2 * s * q, *LX_RESTRICT a1 = x + 2 * s * (q + m),
                *LX_RESTRICT a2 = x + 2 * s * (q + 2 * m), *LX_RESTRICT a3 = x + 2 * s * (q + 3 * m);
        R *LX_RESTRICT y0 = y + 2 * s * (4 * q), *LX_RESTRICT y1 = y0 + 2 * s, *LX_RESTRICT y2 = y1 + 2 * s,
          *LX_RESTRICT y3 = y2 + 2 * s;
        for (size_t k = 0; k < s; k++) {
            const R t0r = a0[2 * k] + a2[2 * k], t0i = a0[2 * k + 1] + a2[2 * k + 1];
            const R t1r = a0[2 * k] - a2[2 * k], t1i = a0[2 * k + 1] - a2[2 * k + 1];
            const R t2r = a1[2 * k] + a3[2 * k], t2i = a1[2 * k + 1] + a3[2 * k + 1];
            const R dr = a1[2 * k] - a3[2 * k], di = a1[2 * k + 1] - a3[2 * k + 1];
            const R t3r = sg * -di, t3i = sg * dr;
            const R b1r = t1r + t3r, b1i = t1i + t3i, b2r = t0r - t2r, b2i = t0i - t2i, b3r = t1r - t3r, b3i = t1i - t3i;
            y0[2 * k] = t0r + t2r; y0[2 * k + 1] = t0i + t2i;
            y1[2 * k] = CMUL_RE(b1r, b1i, w1r, w1i); y1[2 * k + 1] = CMUL_IM(b1r, b1i, w1r, w1i);
            y2[2 * k] = CMUL_RE(b2r, b2i, w2r, w2i); y2[2 * k + 1] = CMUL_IM(b2r, b2i, w2r, w2i);
            y3[2 * k] = CMUL_RE(b3r, b3i, w3r, w3i); y3[2 * k + 1] = CMUL_IM(b3r, b3i, w3r, w3i);
        }
    }
}

static void LX_F(st3)(const lxfft_stage *S, const R *LX_RESTRICT x, R *LX_RESTRICT y, const R sg)
{
    const size_t s = S->s, m = S->m;
    const R c1 = (R)-0.5, s1 = sg * (R)0.86602540378443864676;          /* W_3 = -1/2 + sg i sqrt(3)/2 */
    for (size_t q = 0; q < m; q++) {
        const R *tw = S->tw + 2 * (q * 3);
        const R w1r = tw[2], w1i = tw[3], w2r = tw[4], w2i = tw[5];
        const R *LX_RESTRICT a0 = x + 2 * s * q, *LX_RESTRICT a1 = x + 2 * s * (q + m), *LX_RESTRICT a2 = x + 2 * s * (q + 2 * m);
        R *LX_RESTRICT y0 = y + 2 * s * (3 * q), *LX_RESTRICT y1 = y0 + 2 * s, *LX_RESTRICT y2 = y1 + 2 * s;
        for (size_t k = 0; k < s; k++) {
            const R x0r = a0[2 * k], x0i = a0[2 * k + 1];
            const R ur = a1[2 * k] + a2[2 * k], ui = a1[2 * k + 1] + a2[2 * k + 1];
            const R vr = a1[2 * k] - a2[2 * k], vi = a1[2 * k + 1] - a2[2 * k + 1];
            const R br = x0r + c1 * ur, bi = x0i + c1 * ui;
            const R rr = s1 * -vi, ri = s1 * vr;
            const R p1r = br + rr, p1i = bi + ri, p2r = br - rr, p2i = bi - ri;
            y0[2 * k] = x0r + ur; y0[2 * k + 1] = x0i + ui;
            y1[2 * k] = CMUL_RE(p1r, p1i, w1r, w1i); y1[2 * k + 1] = CMUL_IM(p1r, p1i, w1r, w1i);
            y2[2 * k] = CMUL_RE(p2r, p2i, w2r, w2i); y2[2 * k + 1] = CMUL_IM(p2r, p2i, w2r, w2i);
        }
    }
}

static void LX_F(st5)(const lxfft_stage *S, const R *LX_RESTRICT x, R *LX_RESTRICT y, const R sg)
{
    const size_t s = S->s, m = S->m;
    const R c1 = (R)0.30901699437494742410, c2 = (R)-0.80901699437494742410;    /* cos(2pi/5), cos(4pi/5) */
    const R s1 = sg * (R)0.95105651629515357212, s2 = sg * (R)0.58778525229247312917;
    for (size_t q = 0; q < m; q++) {
        const R *tw = S->tw + 2 * (q * 5);
        const R w1r = tw[2], w1i = tw[3], w2r = tw[4], w2i = tw[5], w3r = tw[6], w3i = tw[7], w4r = tw[8], w4i = tw[9];
        const R *LX_RESTRICT a0 = x + 2 * s * q, *LX_RESTRICT a1 = x + 2 * s * (q + m), *LX_RESTRICT a2 = x + 2 * s * (q + 2 * m),
                *LX_RESTRICT a3 = x + 2 * s * (q + 3 * m), *LX_RESTRICT a4 = x + 2 * s * (q + 4 * m);
        R *LX_RESTRICT y0 = y + 2 * s * (5 * q), *LX_RESTRICT y1 = y0 + 2 * s, *LX_RESTRICT y2 = y1 + 2 * s,
          *LX_RESTRICT y3 = y2 + 2 * s, *LX_RESTRICT y4 = y3 + 2 * s;
        for (size_t k = 0; k < s; k++) {
            const R x0r = a0[2 * k], x0i = a0[2 * k + 1];
            const R p1r = a1[2 * k] + a4[2 * k], p1i = a1[2 * k + 1] + a4[2 * k + 1];
            const R m1r = a1[2 * k] - a4[2 * k], m1i = a1[2 * k + 1] - a4[2 * k + 1];
            const R p2r = a2[2 * k] + a3[2 * k], p2i = a2[2 * k + 1] + a3[2 * k + 1];
            const R m2r = a2[2 * k] - a3[2 * k], m2i = a2[2 * k + 1] - a3[2 * k + 1];
            const R b1r = x0r + c1 * p1r + c2 * p2r, b1i = x0i + c1 * p1i + c2 * p2i;
            const R b2r = x0r + c2 * p1r + c1 * p2r, b2i = x0i + c2 * p1i + c1 * p2i;
            const R e1r = s1 * m1r + s2 * m2r, e1i = s1 * m1i + s2 * m2i;
            const R e2r = s2 * m1r - s1 * m2r, e2i = s2 * m1i - s1 * m2i;
            const R r1r = -e1i, r1i = e1r, r2r = -e2i, r2i = e2r;                  /* i e */
            const R q1r = b1r + r1r, q1i = b1i + r1i, q2r = b2r + r2r, q2i = b2i + r2i;
            const R q3r = b2r - r2r, q3i = b2i - r2i, q4r = b1r - r1r, q4i = b1i - r1i;
            y0[2 * k] = x0r + p1r + p2r; y0[2 * k + 1] = x0i + p1i + p2i;
            y1[2 * k] = CMUL_RE(q1r, q1i, w1r, w1i); y1[2 * k + 1] = CMUL_IM(q1r, q1i, w1r, w1i);
            y2[2 * k] = CMUL_RE(q2r, q2i, w2r, w2i); y2[2 * k + 1] = CMUL_IM(q2r, q2i, w2r, w2i);
            y3[2 * k] = CMUL_RE(q3r, q3i, w3r, w3i); y3[2 * k + 1] = CMUL_IM(q3r, q3i, w3r, w3i);
            y4[2 * k] = CMUL_RE(q4r, q4i, w4r, w4i); y4[2 * k + 1] = CMUL_IM(q4r, q4i, w4r, w4i);
        }
    }
}

/* Radix 7: p_j = a_j + a_{7-j}, m_j = a_j - a_{7-j} (j = 1..3).
 * b_t = a0 + sum_j p_j cos(2pi jt/7) + sg i sum_j m_j sin(2pi jt/7), b_{7-t} with -i. */
static void LX_F(st7)(const lxfft_stage *S, const R *LX_RESTRICT x, R *LX_RESTRICT y, const R sg)
{
    const size_t s = S->s, m = S->m;
    const R C1 = (R)0.62348980185873353053, C2 = (R)-0.22252093395631440429, C3 = (R)-0.90096886790241912624;
    const R S1 = sg * (R)0.78183148246802980871, S2 = sg * (R)0.97492791218182360702, S3 = sg * (R)0.43388373911755812048;
    for (size_t q = 0; q < m; q++) {
        const R *tw = S->tw + 2 * (q * 7);
        const R w1r = tw[2], w1i = tw[3], w2r = tw[4], w2i = tw[5], w3r = tw[6], w3i = tw[7];
        const R w4r = tw[8], w4i = tw[9], w5r = tw[10], w5i = tw[11], w6r = tw[12], w6i = tw[13];
        const R *LX_RESTRICT a0 = x + 2 * s * q, *LX_RESTRICT a1 = x + 2 * s * (q + m), *LX_RESTRICT a2 = x + 2 * s * (q + 2 * m),
                *LX_RESTRICT a3 = x + 2 * s * (q + 3 * m), *LX_RESTRICT a4 = x + 2 * s * (q + 4 * m),
                *LX_RESTRICT a5 = x + 2 * s * (q + 5 * m), *LX_RESTRICT a6 = x + 2 * s * (q + 6 * m);
        R *LX_RESTRICT y0 = y + 2 * s * (7 * q), *LX_RESTRICT y1 = y0 + 2 * s, *LX_RESTRICT y2 = y1 + 2 * s,
          *LX_RESTRICT y3 = y2 + 2 * s, *LX_RESTRICT y4 = y3 + 2 * s, *LX_RESTRICT y5 = y4 + 2 * s, *LX_RESTRICT y6 = y5 + 2 * s;
        for (size_t k = 0; k < s; k++) {
            const R x0r = a0[2 * k], x0i = a0[2 * k + 1];
            const R p1r = a1[2 * k] + a6[2 * k], p1i = a1[2 * k + 1] + a6[2 * k + 1];
            const R m1r = a1[2 * k] - a6[2 * k], m1i = a1[2 * k + 1] - a6[2 * k + 1];
            const R p2r = a2[2 * k] + a5[2 * k], p2i = a2[2 * k + 1] + a5[2 * k + 1];
            const R m2r = a2[2 * k] - a5[2 * k], m2i = a2[2 * k + 1] - a5[2 * k + 1];
            const R p3r = a3[2 * k] + a4[2 * k], p3i = a3[2 * k + 1] + a4[2 * k + 1];
            const R m3r = a3[2 * k] - a4[2 * k], m3i = a3[2 * k + 1] - a4[2 * k + 1];
            const R r1r = x0r + C1 * p1r + C2 * p2r + C3 * p3r, r1i = x0i + C1 * p1i + C2 * p2i + C3 * p3i;
            const R r2r = x0r + C2 * p1r + C3 * p2r + C1 * p3r, r2i = x0i + C2 * p1i + C3 * p2i + C1 * p3i;
            const R r3r = x0r + C3 * p1r + C1 * p2r + C2 * p3r, r3i = x0i + C3 * p1i + C1 * p2i + C2 * p3i;
            const R e1r = S1 * m1r + S2 * m2r + S3 * m3r, e1i = S1 * m1i + S2 * m2i + S3 * m3i;
            const R e2r = S2 * m1r - S3 * m2r - S1 * m3r, e2i = S2 * m1i - S3 * m2i - S1 * m3i;
            const R e3r = S3 * m1r - S1 * m2r + S2 * m3r, e3i = S3 * m1i - S1 * m2i + S2 * m3i;
            const R i1r = -e1i, i1i = e1r, i2r = -e2i, i2i = e2r, i3r = -e3i, i3i = e3r;
            R tr, ti;
            y0[2 * k] = x0r + p1r + p2r + p3r; y0[2 * k + 1] = x0i + p1i + p2i + p3i;
            tr = r1r + i1r; ti = r1i + i1i; y1[2 * k] = CMUL_RE(tr, ti, w1r, w1i); y1[2 * k + 1] = CMUL_IM(tr, ti, w1r, w1i);
            tr = r1r - i1r; ti = r1i - i1i; y6[2 * k] = CMUL_RE(tr, ti, w6r, w6i); y6[2 * k + 1] = CMUL_IM(tr, ti, w6r, w6i);
            tr = r2r + i2r; ti = r2i + i2i; y2[2 * k] = CMUL_RE(tr, ti, w2r, w2i); y2[2 * k + 1] = CMUL_IM(tr, ti, w2r, w2i);
            tr = r2r - i2r; ti = r2i - i2i; y5[2 * k] = CMUL_RE(tr, ti, w5r, w5i); y5[2 * k + 1] = CMUL_IM(tr, ti, w5r, w5i);
            tr = r3r + i3r; ti = r3i + i3i; y3[2 * k] = CMUL_RE(tr, ti, w3r, w3i); y3[2 * k + 1] = CMUL_IM(tr, ti, w3r, w3i);
            tr = r3r - i3r; ti = r3i - i3i; y4[2 * k] = CMUL_RE(tr, ti, w4r, w4i); y4[2 * k + 1] = CMUL_IM(tr, ti, w4r, w4i);
        }
    }
}

/* Generic radix p (other prime factors): b_t = sum_j a_j W_p^{jt}. */
static void LX_F(stg)(const lxfft_stage *S, const R *LX_RESTRICT x, R *LX_RESTRICT y)
{
    const size_t s = S->s, m = S->m; const int p = S->p;
    for (size_t q = 0; q < m; q++) {
        const R *tw = S->tw + 2 * (q * (size_t)p);
        for (int t = 0; t < p; t++) {
            R *LX_RESTRICT yt = y + 2 * s * (p * q + t);
            const R wtr = tw[2 * t], wti = tw[2 * t + 1];
            for (size_t k = 0; k < 2 * s; k++) yt[k] = 0;
            for (int j = 0; j < p; j++) {
                const R pr = S->wp[2 * (j * p + t)], pi = S->wp[2 * (j * p + t) + 1];
                const R cr = CMUL_RE(pr, pi, wtr, wti), ci = CMUL_IM(pr, pi, wtr, wti);
                const R *LX_RESTRICT aj = x + 2 * s * (q + m * j);
                for (size_t k = 0; k < s; k++) {
                    const R ar = aj[2 * k], ai = aj[2 * k + 1];
                    yt[2 * k] = yt[2 * k] + CMUL_RE(cr, ci, ar, ai);
                    yt[2 * k + 1] = yt[2 * k + 1] + CMUL_IM(cr, ci, ar, ai);
                }
            }
        }
    }
}

#ifndef LX_NO_TABLE
static void LX_F(fft)(const lxfft *P, R *LX_RESTRICT x, R *LX_RESTRICT work)
{
    R *a = x, *b = work;
    const R sg = (R)P->sign;
    for (int i = 0; i < P->ns; i++) {
        const lxfft_stage *S = &P->st[i];
        switch (S->p) {                                   /* one branch per stage, not per sample */
            case 2: LX_F(st2)(S, a, b); break;
            case 3: LX_F(st3)(S, a, b, sg); break;
            case 4: LX_F(st4)(S, a, b, sg); break;
            case 5: LX_F(st5)(S, a, b, sg); break;
            case 7: LX_F(st7)(S, a, b, sg); break;
            default: LX_F(stg)(S, a, b); break;
        }
        R *t = a; a = b; b = t;
    }
    if (a != x) memcpy(x, a, sizeof(R) * 2 * P->n);
}
#endif

static void LX_F(window)(R *LX_RESTRICT z, const R *LX_RESTRICT w, const float *LX_RESTRICT x, long n)
{
    for (long i = 0; i < n; i++) z[i] = w[i] * (R)x[i];
}

static void LX_F(mul)(R *LX_RESTRICT z, const R *LX_RESTRICT h, const R *LX_RESTRICT x, long n)
{
    for (long i = 0; i < n; i++) z[i] = h[i] * x[i];
}

static void LX_F(to_float)(float *LX_RESTRICT y, const R *LX_RESTRICT x, long n)
{
    for (long i = 0; i < n; i++) y[i] = (float)x[i];
}

/* 64-bit input: one rounding to R (none in the double build), then the same product as window(). Float input
 * widened to double first gives exactly the bits of window(). */
static void LX_F(window_d)(R *LX_RESTRICT z, const R *LX_RESTRICT w, const double *LX_RESTRICT x, long n)
{
    for (long i = 0; i < n; i++) z[i] = w[i] * (R)x[i];
}

static void LX_F(to_double)(double *LX_RESTRICT y, const R *LX_RESTRICT x, long n)
{
    for (long i = 0; i < n; i++) y[i] = (double)x[i];
}

/* Mono split steps (see block_mono() in lxsrc.c). Element-wise over k with the mirrored index M-k (P-k); the
 * same operations for every k on every path. Forward, with A = C[k] + conj(C[M-k]), B = C[k] - conj(C[M-k]):
 * X[k] = (A + W^k (-i B)) / 2, Y[k] = H[k] X[k]. */
static void LX_F(rsplit_f)(R *LX_RESTRICT Y, const R *LX_RESTRICT C, const R *LX_RESTRICT tw, const R *LX_RESTRICT h,
                           long M, long k0, long k1)
{
    for (long k = k0; k < k1; k++) {
        const long j = M - k;
        const R cr = C[2 * k], ci = C[2 * k + 1], dr = C[2 * j], di = C[2 * j + 1];
        const R ar = cr + dr, ai = ci - di, br = cr - dr, bi = ci + di;
        const R wr = tw[2 * k], wi = tw[2 * k + 1], nbr = -br;
        const R tr = CMUL_RE(wr, wi, bi, nbr), ti = CMUL_IM(wr, wi, bi, nbr);
        Y[2 * k] = h[2 * k] * ((R)0.5 * (ar + tr));
        Y[2 * k + 1] = h[2 * k + 1] * ((R)0.5 * (ai + ti));
    }
}

/* Inverse: E = Y[k] + conj(Y[P-k]), O = (Y[k] - conj(Y[P-k])) V^k, D[k] = E + i O. */
static void LX_F(rsplit_b)(R *LX_RESTRICT D, const R *LX_RESTRICT Y, const R *LX_RESTRICT tw, long P, long k0, long k1)
{
    for (long k = k0; k < k1; k++) {
        const long j = P - k;
        const R yr = Y[2 * k], yi = Y[2 * k + 1], vr = Y[2 * j], vi = Y[2 * j + 1];
        const R er = yr + vr, ei = yi - vi, fr = yr - vr, fi = yi + vi;
        const R wr = tw[2 * k], wi = tw[2 * k + 1];
        const R orr = CMUL_RE(fr, fi, wr, wi), oi = CMUL_IM(fr, fi, wr, wi);
        D[2 * k] = er - oi; D[2 * k + 1] = ei + orr;
    }
}

#ifndef LX_NO_TABLE
const lx_kernels LX_F(lx_kernels) = {
    LX_KID, LX_F(fft), LX_F(window), LX_F(mul), LX_F(to_float), LX_F(window_d), LX_F(to_double),
    LX_F(rsplit_f), LX_F(rsplit_b)
};
#endif
