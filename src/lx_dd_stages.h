/* SPDX-License-Identifier: MIT */
/* Double-double FFT stages, written once over a lane type V and included by lx_dd.c (V = double, 1 lane) and
 * lx_dd_avx2.c (V = __m256d, 4 lanes). Internal header.
 *
 * Every lane runs exactly the operation sequence of the scalar code, so all variants give the same bits. The only
 * operation the variants may implement differently is two_prod (exact product of two doubles as hi + lo): Dekker's
 * splitting without FMA, or p = a * b, e = fma(a, b, -p) with FMA. Both return the exact error a * b - p as long as
 * no product falls into the subnormal range (exponent sum >= -970, Dekker 1971 / Boldo 2006). lxsrc.c keeps the
 * transforms far away from that: blocks whose input has a nonzero sample below 2^-500 go through the scalar code,
 * and taper values below 2^-300 are zero.
 *
 * The including file defines before inclusion:
 *   V, LXDD_LANES                       lane type and lane count
 *   v_add, v_sub, v_mul, v_neg          IEEE + - * and a sign flip (not 0 - x: the sign of zero must match)
 *   v_set1(double)                      broadcast
 *   v_two_prod(a, b, &h, &l)            exact product
 * and after inclusion (declared here, they need the types below):
 *   v_load(const double *const p[])     complex DD of each lane from p[l] (4 doubles: re.hi re.lo im.hi im.lo)
 *   v_store(double *const p[], vcdd)    the reverse
 *   v_loadc(const double *p)            LXDD_LANES consecutive complex DD values from p */
#ifndef LX_DD_STAGES_BODY
#define LX_DD_STAGES_BODY

typedef struct { V h, l; } vdd;
typedef struct { vdd r, i; } vcdd;

static inline vcdd v_load(const double *const p[LXDD_LANES]);
static inline void v_store(double *const p[LXDD_LANES], vcdd z);
static inline vcdd v_loadc(const double *p);

static inline vdd vtwo_sum(V a, V b)
{
    const V s = v_add(a, b), bb = v_sub(s, a);
    vdd r = { s, v_add(v_sub(a, v_sub(s, bb)), v_sub(b, bb)) };
    return r;
}

static inline vdd vquick_two_sum(V a, V b)
{
    const V s = v_add(a, b);
    vdd r = { s, v_sub(b, v_sub(s, a)) };
    return r;
}

/* a + b, with an error below about 2^-104 (|a| + |b|) ("sloppy" addition: one two_sum of the high parts, the low
 * parts added in double). That bound is relative to the operands, not to the sum, which is exactly the bound the
 * error analysis of an FFT needs; 1.6: replaces the addition with two two_sums, 1.25 times as fast overall. */
static inline vdd vdd_add(vdd a, vdd b)
{
    vdd s = vtwo_sum(a.h, b.h);
    s.l = v_add(s.l, v_add(a.l, b.l));
    return vquick_two_sum(s.h, s.l);
}

static inline vdd vdd_neg(vdd a) { vdd r = { v_neg(a.h), v_neg(a.l) }; return r; }
static inline vdd vdd_sub(vdd a, vdd b) { return vdd_add(a, vdd_neg(b)); }

static inline vdd vdd_mul(vdd a, vdd b)
{
    vdd p;
    v_two_prod(a.h, b.h, &p.h, &p.l);
    p.l = v_add(p.l, v_add(v_mul(a.h, b.l), v_mul(a.l, b.h)));
    return vquick_two_sum(p.h, p.l);
}

static inline vcdd vcadd(vcdd a, vcdd b) { vcdd z = { vdd_add(a.r, b.r), vdd_add(a.i, b.i) }; return z; }
static inline vcdd vcsub(vcdd a, vcdd b) { vcdd z = { vdd_sub(a.r, b.r), vdd_sub(a.i, b.i) }; return z; }
/* a b - c d (minus) or a b + c d in one step: two exact products, one two_sum of their high parts, all error
 * terms added in double, one renormalisation (1.6; before: two DD products and a DD addition) */
static inline vdd vdot2(vdd a, vdd b, vdd c, vdd d, int minus)
{
    vdd p, q;
    v_two_prod(a.h, b.h, &p.h, &p.l);
    v_two_prod(c.h, d.h, &q.h, &q.l);
    const V ea = v_add(v_mul(a.h, b.l), v_mul(a.l, b.h)), ec = v_add(v_mul(c.h, d.l), v_mul(c.l, d.h));
    vdd s = minus ? vtwo_sum(p.h, v_neg(q.h)) : vtwo_sum(p.h, q.h);
    s.l = v_add(s.l, minus ? v_add(v_sub(p.l, q.l), v_sub(ea, ec)) : v_add(v_add(p.l, q.l), v_add(ea, ec)));
    return vquick_two_sum(s.h, s.l);
}
static inline vcdd vcmul(vcdd a, vcdd b)
{
    vcdd z = { vdot2(a.r, b.r, a.i, b.i, 1), vdot2(a.r, b.i, a.i, b.r, 0) };
    return z;
}
static inline vcdd vcmul_r(vcdd a, vdd c) { vcdd z = { vdd_mul(a.r, c), vdd_mul(a.i, c) }; return z; }
static inline vdd vdd_const(const double *p) { vdd r = { v_set1(p[0]), v_set1(p[1]) }; return r; }

/* Lane addresses of one group of LXDD_LANES iterations i .. i + LANES - 1 of a stage: iteration i is (q, k) with
 * i = q * s + k; the twiddles of q start at tw + 4 p q, the outputs at y + 4 (s p q + k). */
typedef struct { const double *tw[LXDD_LANES]; double *yo[LXDD_LANES]; } lanes_t;

static inline void lanes_at(const lx_dd_stage *S, double *y, size_t i, lanes_t *L)
{
    const size_t s = S->s, p = (size_t)S->p;
    size_t q = i / s, k = i - q * s;
    for (int l = 0; l < LXDD_LANES; l++) {
        L->tw[l] = S->tw + 4 * p * q;
        L->yo[l] = y + 4 * (s * p * q + k);
        if (++k == s) { k = 0; q++; }
    }
}

static inline vcdd lane_tw(const lanes_t *L, int t)
{
    const double *p[LXDD_LANES];
    for (int l = 0; l < LXDD_LANES; l++) p[l] = L->tw[l] + 4 * t;
    return v_load(p);
}

static inline void lane_st(const lanes_t *L, size_t off, vcdd z)
{
    double *p[LXDD_LANES];
    for (int l = 0; l < LXDD_LANES; l++) p[l] = L->yo[l] + off;
    v_store(p, z);
}

/* Iterations [i0, i1) of a radix-2 stage; i1 - i0 is a multiple of LXDD_LANES */
static void vstage2(const lx_dd_stage *S, const double *x, double *y, size_t i0, size_t i1)
{
    const size_t s = S->s, sm = S->s * S->m;
    for (size_t i = i0; i < i1; i += LXDD_LANES) {
        lanes_t L; lanes_at(S, y, i, &L);
        const vcdd u = v_loadc(x + 4 * i), v = v_loadc(x + 4 * (i + sm));
        lane_st(&L, 0, vcadd(u, v));
        lane_st(&L, 4 * s, vcmul(vcsub(u, v), lane_tw(&L, 1)));
    }
}

static void vstage4(const lx_dd_stage *S, const double *x, double *y, int sg, size_t i0, size_t i1)
{
    const size_t s = S->s, sm = S->s * S->m;
    for (size_t i = i0; i < i1; i += LXDD_LANES) {
        lanes_t L; lanes_at(S, y, i, &L);
        const vcdd b0 = v_loadc(x + 4 * i), b1 = v_loadc(x + 4 * (i + sm)), b2 = v_loadc(x + 4 * (i + 2 * sm)),
                   b3 = v_loadc(x + 4 * (i + 3 * sm));
        const vcdd t0 = vcadd(b0, b2), t1 = vcsub(b0, b2), t2 = vcadd(b1, b3), d = vcsub(b1, b3);
        vcdd t3;                                                  /* sg * i * d, exact */
        if (sg > 0) { t3.r = vdd_neg(d.i); t3.i = d.r; } else { t3.r = d.i; t3.i = vdd_neg(d.r); }
        lane_st(&L, 0, vcadd(t0, t2));
        lane_st(&L, 4 * s, vcmul(vcadd(t1, t3), lane_tw(&L, 1)));
        lane_st(&L, 8 * s, vcmul(vcsub(t0, t2), lane_tw(&L, 2)));
        lane_st(&L, 12 * s, vcmul(vcsub(t1, t3), lane_tw(&L, 3)));
    }
}

/* Odd radix p <= LX_DD_ODDMAX: inputs j and p - j share cos and sin of the DFT matrix,
 *   y_t = a_0 + sum_j c_jt (a_j + a_{p-j}) + i sum_j b_jt (a_j - a_{p-j}),  y_{p-t} the same with - i,
 * with W_p^{jt} = c_jt + i b_jt from the table wp (b carries the sign of the transform). */
#define LX_DD_ODDMAX 63
static void vstage_odd(const lx_dd_stage *S, const double *x, double *y, size_t i0, size_t i1)
{
    const size_t s = S->s, sm = S->s * S->m;
    const int p = S->p, h = (p - 1) / 2;
    vcdd su[(LX_DD_ODDMAX - 1) / 2], di[(LX_DD_ODDMAX - 1) / 2];
    for (size_t i = i0; i < i1; i += LXDD_LANES) {
        lanes_t L; lanes_at(S, y, i, &L);
        const vcdd a0 = v_loadc(x + 4 * i);
        vcdd y0 = a0;
        for (int j = 1; j <= h; j++) {
            const vcdd aj = v_loadc(x + 4 * (i + sm * (size_t)j)), ak = v_loadc(x + 4 * (i + sm * (size_t)(p - j)));
            su[j - 1] = vcadd(aj, ak); di[j - 1] = vcsub(aj, ak);
            y0 = vcadd(y0, su[j - 1]);
        }
        lane_st(&L, 0, y0);
        for (int t = 1; t <= h; t++) {
            vcdd A = vcadd(a0, vcmul_r(su[0], vdd_const(S->wp + 4 * (p + t))));
            vcdd B = vcmul_r(di[0], vdd_const(S->wp + 4 * (p + t) + 2));
            for (int j = 2; j <= h; j++) {
                const double *w = S->wp + 4 * (j * p + t);
                A = vcadd(A, vcmul_r(su[j - 1], vdd_const(w)));
                B = vcadd(B, vcmul_r(di[j - 1], vdd_const(w + 2)));
            }
            const vcdd yt = { vdd_sub(A.r, B.i), vdd_add(A.i, B.r) }, yu = { vdd_add(A.r, B.i), vdd_sub(A.i, B.r) };
            lane_st(&L, 4 * s * (size_t)t, vcmul(yt, lane_tw(&L, t)));
            lane_st(&L, 4 * s * (size_t)(p - t), vcmul(yu, lane_tw(&L, p - t)));
        }
    }
}

/* One stage over iterations [i0, i1); 0 if the radix has no lane version here */
static int vstage(const lx_dd_stage *S, int sg, const double *x, double *y, size_t i0, size_t i1)
{
    if (S->p == 4) vstage4(S, x, y, sg, i0, i1);
    else if (S->p == 2) vstage2(S, x, y, i0, i1);
    else if ((S->p & 1) && S->p <= LX_DD_ODDMAX) vstage_odd(S, x, y, i0, i1);
    else return 0;
    return 1;
}

#endif
