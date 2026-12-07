/* SPDX-License-Identifier: MIT */
/* Hand-written SIMD FFT stages on top of lx_simd.h. Included by the sse2, avx2 and neon kernel files.
 *
 * Stages with stride s a multiple of VW run vectorised over k (several k per vector, one twiddle per q).
 * The first stage (s = 1, always radix 4 in LXSRC) runs vectorised over q instead, with one twiddle per lane
 * and a transpose on the store. Everything else falls back to the plain C stages of lx_kernels.h, compiled in the
 * same file. Every element sees the same IEEE operations in the same order as in lx_kernels.h. */
#define LX_NO_TABLE
#include "lx_kernels.h"
#include "lx_simd.h"

static void LX_F(vst2)(const lxfft_stage *S, const R *LX_RESTRICT x, R *LX_RESTRICT y)
{
    const size_t s = S->s, m = S->m;
    for (size_t q = 0; q < m; q++) {
        const V wr = V_SET1(S->tw[2 * (q * 2 + 1)]), wi = V_SET1(S->tw[2 * (q * 2 + 1) + 1]);
        const R *a0 = x + 2 * s * q, *a1 = x + 2 * s * (q + m);
        R *y0 = y + 2 * s * (2 * q), *y1 = y0 + 2 * s;
        for (size_t k = 0; k < 2 * s; k += 2 * VW) {
            const V u = V_LD(a0 + k), v = V_LD(a1 + k);
            V_ST(y0 + k, V_ADD(u, v));
            V_ST(y1 + k, V_CMULC(V_SUB(u, v), wr, wi));
        }
    }
}

static void LX_F(vst4)(const lxfft_stage *S, const R *LX_RESTRICT x, R *LX_RESTRICT y, const R sgr)
{
    const size_t s = S->s, m = S->m;
    const V sg = V_SET1(sgr);
    for (size_t q = 0; q < m; q++) {
        const R *tw = S->tw + 2 * (q * 4);
        const V w1r = V_SET1(tw[2]), w1i = V_SET1(tw[3]), w2r = V_SET1(tw[4]), w2i = V_SET1(tw[5]);
        const V w3r = V_SET1(tw[6]), w3i = V_SET1(tw[7]);
        const R *a0 = x + 2 * s * q, *a1 = x + 2 * s * (q + m), *a2 = x + 2 * s * (q + 2 * m), *a3 = x + 2 * s * (q + 3 * m);
        R *y0 = y + 2 * s * (4 * q), *y1 = y0 + 2 * s, *y2 = y1 + 2 * s, *y3 = y2 + 2 * s;
        for (size_t k = 0; k < 2 * s; k += 2 * VW) {
            const V x0 = V_LD(a0 + k), x1 = V_LD(a1 + k), x2 = V_LD(a2 + k), x3 = V_LD(a3 + k);
            const V t0 = V_ADD(x0, x2), t1 = V_SUB(x0, x2), t2 = V_ADD(x1, x3), d = V_SUB(x1, x3);
            const V t3 = V_MUL(V_MULI(d), sg);
            V_ST(y0 + k, V_ADD(t0, t2));
            V_ST(y1 + k, V_CMULC(V_ADD(t1, t3), w1r, w1i));
            V_ST(y2 + k, V_CMULC(V_SUB(t0, t2), w2r, w2i));
            V_ST(y3 + k, V_CMULC(V_SUB(t1, t3), w3r, w3i));
        }
    }
}

/* First stage, s = 1, radix 4: vectorised over q. twt holds W_n^{q t} for t = 1..3, t-major. */
static void LX_F(vst4_first)(const lxfft_stage *S, const R *LX_RESTRICT x, R *LX_RESTRICT y, const R sgr)
{
    const size_t m = S->m, mv = m - m % VW;
    const V sg = V_SET1(sgr);
    const R *a0 = x, *a1 = x + 2 * m, *a2 = x + 4 * m, *a3 = x + 6 * m;
    const R *tw1 = S->twt, *tw2 = S->twt + 2 * m, *tw3 = S->twt + 4 * m;
    for (size_t q = 0; q < mv; q += VW) {
        const size_t o = 2 * q;
        const V x0 = V_LD(a0 + o), x1 = V_LD(a1 + o), x2 = V_LD(a2 + o), x3 = V_LD(a3 + o);
        const V t0 = V_ADD(x0, x2), t1 = V_SUB(x0, x2), t2 = V_ADD(x1, x3), d = V_SUB(x1, x3);
        const V t3 = V_MUL(V_MULI(d), sg);
        const V b0 = V_ADD(t0, t2);
        const V b1 = V_CMULV(V_ADD(t1, t3), V_LD(tw1 + o));
        const V b2 = V_CMULV(V_SUB(t0, t2), V_LD(tw2 + o));
        const V b3 = V_CMULV(V_SUB(t1, t3), V_LD(tw3 + o));
        V_STORE_T4(y + 8 * q, b0, b1, b2, b3);
    }
    if (mv < m) {                                    /* tail: plain C on the remaining q */
        for (size_t q = mv; q < m; q++) {
            const R *tw = S->tw + 2 * (q * 4);
            const R w1r = tw[2], w1i = tw[3], w2r = tw[4], w2i = tw[5], w3r = tw[6], w3i = tw[7];
            const R *p0 = a0 + 2 * q, *p1 = a1 + 2 * q, *p2 = a2 + 2 * q, *p3 = a3 + 2 * q;
            R *yq = y + 8 * q;
            const R t0r = p0[0] + p2[0], t0i = p0[1] + p2[1], t1r = p0[0] - p2[0], t1i = p0[1] - p2[1];
            const R t2r = p1[0] + p3[0], t2i = p1[1] + p3[1], dr = p1[0] - p3[0], di = p1[1] - p3[1];
            const R t3r = sgr * -di, t3i = sgr * dr;
            const R b1r = t1r + t3r, b1i = t1i + t3i, b2r = t0r - t2r, b2i = t0i - t2i, b3r = t1r - t3r, b3i = t1i - t3i;
            yq[0] = t0r + t2r; yq[1] = t0i + t2i;
            yq[2] = CMUL_RE(b1r, b1i, w1r, w1i); yq[3] = CMUL_IM(b1r, b1i, w1r, w1i);
            yq[4] = CMUL_RE(b2r, b2i, w2r, w2i); yq[5] = CMUL_IM(b2r, b2i, w2r, w2i);
            yq[6] = CMUL_RE(b3r, b3i, w3r, w3i); yq[7] = CMUL_IM(b3r, b3i, w3r, w3i);
        }
    }
}

static void LX_F(vst3)(const lxfft_stage *S, const R *LX_RESTRICT x, R *LX_RESTRICT y, const R sgr)
{
    const size_t s = S->s, m = S->m;
    const V c1 = V_SET1((R)-0.5), s1 = V_SET1(sgr * (R)0.86602540378443864676);
    for (size_t q = 0; q < m; q++) {
        const R *tw = S->tw + 2 * (q * 3);
        const V w1r = V_SET1(tw[2]), w1i = V_SET1(tw[3]), w2r = V_SET1(tw[4]), w2i = V_SET1(tw[5]);
        const R *a0 = x + 2 * s * q, *a1 = x + 2 * s * (q + m), *a2 = x + 2 * s * (q + 2 * m);
        R *y0 = y + 2 * s * (3 * q), *y1 = y0 + 2 * s, *y2 = y1 + 2 * s;
        for (size_t k = 0; k < 2 * s; k += 2 * VW) {
            const V x0 = V_LD(a0 + k), x1 = V_LD(a1 + k), x2 = V_LD(a2 + k);
            const V u = V_ADD(x1, x2), v = V_SUB(x1, x2);
            const V b = V_ADD(x0, V_MUL(u, c1)), r = V_MUL(V_MULI(v), s1);
            V_ST(y0 + k, V_ADD(x0, u));
            V_ST(y1 + k, V_CMULC(V_ADD(b, r), w1r, w1i));
            V_ST(y2 + k, V_CMULC(V_SUB(b, r), w2r, w2i));
        }
    }
}

static void LX_F(vst5)(const lxfft_stage *S, const R *LX_RESTRICT x, R *LX_RESTRICT y, const R sgr)
{
    const size_t s = S->s, m = S->m;
    const V c1 = V_SET1((R)0.30901699437494742410), c2 = V_SET1((R)-0.80901699437494742410);
    const V s1 = V_SET1(sgr * (R)0.95105651629515357212), s2 = V_SET1(sgr * (R)0.58778525229247312917);
    for (size_t q = 0; q < m; q++) {
        const R *tw = S->tw + 2 * (q * 5);
        const V w1r = V_SET1(tw[2]), w1i = V_SET1(tw[3]), w2r = V_SET1(tw[4]), w2i = V_SET1(tw[5]);
        const V w3r = V_SET1(tw[6]), w3i = V_SET1(tw[7]), w4r = V_SET1(tw[8]), w4i = V_SET1(tw[9]);
        const R *a0 = x + 2 * s * q, *a1 = x + 2 * s * (q + m), *a2 = x + 2 * s * (q + 2 * m),
                *a3 = x + 2 * s * (q + 3 * m), *a4 = x + 2 * s * (q + 4 * m);
        R *y0 = y + 2 * s * (5 * q), *y1 = y0 + 2 * s, *y2 = y1 + 2 * s, *y3 = y2 + 2 * s, *y4 = y3 + 2 * s;
        for (size_t k = 0; k < 2 * s; k += 2 * VW) {
            const V x0 = V_LD(a0 + k), x1 = V_LD(a1 + k), x2 = V_LD(a2 + k), x3 = V_LD(a3 + k), x4 = V_LD(a4 + k);
            const V p1 = V_ADD(x1, x4), m1 = V_SUB(x1, x4), p2 = V_ADD(x2, x3), m2 = V_SUB(x2, x3);
            const V b1 = V_ADD(V_ADD(x0, V_MUL(p1, c1)), V_MUL(p2, c2));
            const V b2 = V_ADD(V_ADD(x0, V_MUL(p1, c2)), V_MUL(p2, c1));
            const V r1 = V_MULI(V_ADD(V_MUL(m1, s1), V_MUL(m2, s2)));
            const V r2 = V_MULI(V_SUB(V_MUL(m1, s2), V_MUL(m2, s1)));
            V_ST(y0 + k, V_ADD(V_ADD(x0, p1), p2));
            V_ST(y1 + k, V_CMULC(V_ADD(b1, r1), w1r, w1i));
            V_ST(y2 + k, V_CMULC(V_ADD(b2, r2), w2r, w2i));
            V_ST(y3 + k, V_CMULC(V_SUB(b2, r2), w3r, w3i));
            V_ST(y4 + k, V_CMULC(V_SUB(b1, r1), w4r, w4i));
        }
    }
}

static void LX_F(vst7)(const lxfft_stage *S, const R *LX_RESTRICT x, R *LX_RESTRICT y, const R sgr)
{
    const size_t s = S->s, m = S->m;
    const V C1 = V_SET1((R)0.62348980185873353053), C2 = V_SET1((R)-0.22252093395631440429), C3 = V_SET1((R)-0.90096886790241912624);
    const V S1 = V_SET1(sgr * (R)0.78183148246802980871), S2 = V_SET1(sgr * (R)0.97492791218182360702),
            S3 = V_SET1(sgr * (R)0.43388373911755812048);
    for (size_t q = 0; q < m; q++) {
        const R *tw = S->tw + 2 * (q * 7);
        const R *a0 = x + 2 * s * q, *a1 = x + 2 * s * (q + m), *a2 = x + 2 * s * (q + 2 * m),
                *a3 = x + 2 * s * (q + 3 * m), *a4 = x + 2 * s * (q + 4 * m),
                *a5 = x + 2 * s * (q + 5 * m), *a6 = x + 2 * s * (q + 6 * m);
        R *y0 = y + 2 * s * (7 * q), *y1 = y0 + 2 * s, *y2 = y1 + 2 * s, *y3 = y2 + 2 * s,
          *y4 = y3 + 2 * s, *y5 = y4 + 2 * s, *y6 = y5 + 2 * s;
        for (size_t k = 0; k < 2 * s; k += 2 * VW) {
            const V x0 = V_LD(a0 + k), x1 = V_LD(a1 + k), x2 = V_LD(a2 + k), x3 = V_LD(a3 + k);
            const V x4 = V_LD(a4 + k), x5 = V_LD(a5 + k), x6 = V_LD(a6 + k);
            const V p1 = V_ADD(x1, x6), m1 = V_SUB(x1, x6), p2 = V_ADD(x2, x5), m2 = V_SUB(x2, x5);
            const V p3 = V_ADD(x3, x4), m3 = V_SUB(x3, x4);
            const V r1 = V_ADD(V_ADD(V_ADD(x0, V_MUL(p1, C1)), V_MUL(p2, C2)), V_MUL(p3, C3));
            const V r2 = V_ADD(V_ADD(V_ADD(x0, V_MUL(p1, C2)), V_MUL(p2, C3)), V_MUL(p3, C1));
            const V r3 = V_ADD(V_ADD(V_ADD(x0, V_MUL(p1, C3)), V_MUL(p2, C1)), V_MUL(p3, C2));
            const V i1 = V_MULI(V_ADD(V_ADD(V_MUL(m1, S1), V_MUL(m2, S2)), V_MUL(m3, S3)));
            const V i2 = V_MULI(V_SUB(V_SUB(V_MUL(m1, S2), V_MUL(m2, S3)), V_MUL(m3, S1)));
            const V i3 = V_MULI(V_ADD(V_SUB(V_MUL(m1, S3), V_MUL(m2, S1)), V_MUL(m3, S2)));
            V_ST(y0 + k, V_ADD(V_ADD(V_ADD(x0, p1), p2), p3));
            V_ST(y1 + k, V_CMULC(V_ADD(r1, i1), V_SET1(tw[2]), V_SET1(tw[3])));
            V_ST(y6 + k, V_CMULC(V_SUB(r1, i1), V_SET1(tw[12]), V_SET1(tw[13])));
            V_ST(y2 + k, V_CMULC(V_ADD(r2, i2), V_SET1(tw[4]), V_SET1(tw[5])));
            V_ST(y5 + k, V_CMULC(V_SUB(r2, i2), V_SET1(tw[10]), V_SET1(tw[11])));
            V_ST(y3 + k, V_CMULC(V_ADD(r3, i3), V_SET1(tw[6]), V_SET1(tw[7])));
            V_ST(y4 + k, V_CMULC(V_SUB(r3, i3), V_SET1(tw[8]), V_SET1(tw[9])));
        }
    }
}

static void LX_F(vfft)(const lxfft *P, R *LX_RESTRICT x, R *LX_RESTRICT work)
{
    R *a = x, *b = work;
    const R sg = (R)P->sign;
    for (int i = 0; i < P->ns; i++) {
        const lxfft_stage *S = &P->st[i];
        if (S->s == 1 && S->p == 4 && S->twt) {
            LX_F(vst4_first)(S, a, b, sg);
        } else if (S->s % VW == 0) {
            switch (S->p) {
                case 2: LX_F(vst2)(S, a, b); break;
                case 3: LX_F(vst3)(S, a, b, sg); break;
                case 4: LX_F(vst4)(S, a, b, sg); break;
                case 5: LX_F(vst5)(S, a, b, sg); break;
                case 7: LX_F(vst7)(S, a, b, sg); break;
                default: LX_F(stg)(S, a, b); break;
            }
        } else {
            switch (S->p) {
                case 2: LX_F(st2)(S, a, b); break;
                case 3: LX_F(st3)(S, a, b, sg); break;
                case 4: LX_F(st4)(S, a, b, sg); break;
                case 5: LX_F(st5)(S, a, b, sg); break;
                case 7: LX_F(st7)(S, a, b, sg); break;
                default: LX_F(stg)(S, a, b); break;
            }
        }
        R *t = a; a = b; b = t;
    }
    if (a != x) memcpy(x, a, sizeof(R) * 2 * P->n);
}

const lx_kernels LX_F(lx_kernels) = {
    LX_KID, LX_F(vfft), LX_F(window), LX_F(mul), LX_F(to_float), LX_F(window_d), LX_F(to_double),
    LX_F(rsplit_f), LX_F(rsplit_b)
};
