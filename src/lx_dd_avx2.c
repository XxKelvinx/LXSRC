/* SPDX-License-Identifier: MIT */
/* Double-double FFT stages with 4 lanes (AVX2 + FMA), see lx_dd_stages.h. Build flags for this file: see
 * CMakeLists.txt / Makefile. The CPU is checked (lx_dd_simd_for()) before anything here runs.
 *
 * Only explicit intrinsics are used, and the build keeps FMA contraction off, so the one fused operation is the
 * error term of two_prod, which equals Dekker's result of the scalar code (see lx_dd_stages.h). */
#include "lx_dd.h"
#include "lx_variants.h"
#if LX_HAVE_AVX2
#include <immintrin.h>

#define V __m256d
#define LXDD_LANES 4
static inline V v_add(V a, V b) { return _mm256_add_pd(a, b); }
static inline V v_sub(V a, V b) { return _mm256_sub_pd(a, b); }
static inline V v_mul(V a, V b) { return _mm256_mul_pd(a, b); }
static inline V v_neg(V a) { return _mm256_xor_pd(a, _mm256_set1_pd(-0.0)); }
static inline V v_set1(double a) { return _mm256_set1_pd(a); }
static inline void v_two_prod(V a, V b, V *h, V *l)
{
    const V p = _mm256_mul_pd(a, b);
    *h = p;
    *l = _mm256_fmsub_pd(a, b, p);
}
#include "lx_dd_stages.h"

/* rows r0..r3 (one complex DD per lane: re.hi re.lo im.hi im.lo) <-> columns (one component for all lanes) */
static inline void transpose4(V *a, V *b, V *c, V *d)
{
    const V t0 = _mm256_unpacklo_pd(*a, *b), t1 = _mm256_unpackhi_pd(*a, *b);
    const V t2 = _mm256_unpacklo_pd(*c, *d), t3 = _mm256_unpackhi_pd(*c, *d);
    *a = _mm256_permute2f128_pd(t0, t2, 0x20);
    *b = _mm256_permute2f128_pd(t1, t3, 0x20);
    *c = _mm256_permute2f128_pd(t0, t2, 0x31);
    *d = _mm256_permute2f128_pd(t1, t3, 0x31);
}

static inline vcdd v_load(const double *const p[4])
{
    V a = _mm256_loadu_pd(p[0]), b = _mm256_loadu_pd(p[1]), c = _mm256_loadu_pd(p[2]), d = _mm256_loadu_pd(p[3]);
    transpose4(&a, &b, &c, &d);
    vcdd z = { { a, b }, { c, d } };
    return z;
}

static inline vcdd v_loadc(const double *p)
{
    V a = _mm256_loadu_pd(p), b = _mm256_loadu_pd(p + 4), c = _mm256_loadu_pd(p + 8), d = _mm256_loadu_pd(p + 12);
    transpose4(&a, &b, &c, &d);
    vcdd z = { { a, b }, { c, d } };
    return z;
}

static inline void v_store(double *const p[4], vcdd z)
{
    V a = z.r.h, b = z.r.l, c = z.i.h, d = z.i.l;
    transpose4(&a, &b, &c, &d);
    _mm256_storeu_pd(p[0], a); _mm256_storeu_pd(p[1], b); _mm256_storeu_pd(p[2], c); _mm256_storeu_pd(p[3], d);
}

size_t lx_dd_stage_avx2(const lx_dd_stage *S, int sign, const double *x, double *y, size_t n)
{
    const size_t n4 = n - n % 4;
    return n4 && vstage(S, sign, x, y, 0, n4) ? n4 : 0;
}
#else
typedef int lx_dd_avx2_unused;
#endif
