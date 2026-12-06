/* SPDX-License-Identifier: MIT */
/* Thin vector layer for the hand-written FFT stages (lx_kernels_simd.h).
 *
 * A vector V holds VW complex numbers, interleaved (re, im, re, im, ...). Only operations that are exact per
 * element in IEEE arithmetic are used: add, sub, mul, sign flips, lane moves. The complex products are
 *   re = ar br - ai bi,  im = ai br + ar bi
 * which are the same bits as the scalar CMUL_RE/CMUL_IM in lx_kernels.h (IEEE addition is commutative, and
 * x + (-y) is x - y exactly). Select the set with LX_SIMD_SSE, LX_SIMD_AVX2 or LX_SIMD_NEON. */
#ifndef LX_SIMD_H
#define LX_SIMD_H
#include "lxfft.h"

#if defined(LX_SIMD_AVX2)
#include <immintrin.h>
#ifdef LXSRC_F32
typedef __m256 V;
#define VW 4
#define V_LD(p) _mm256_loadu_ps(p)
#define V_ST(p, v) _mm256_storeu_ps((p), (v))
#define V_ADD _mm256_add_ps
#define V_SUB _mm256_sub_ps
#define V_MUL _mm256_mul_ps
#define V_SET1(x) _mm256_set1_ps(x)
#define V_SWAP(v) _mm256_permute_ps((v), 0xB1)
#define V_ADDSUB(a, b) _mm256_addsub_ps((a), (b))
#define V_NEGRE(v) _mm256_xor_ps((v), _mm256_setr_ps(-0.f, 0.f, -0.f, 0.f, -0.f, 0.f, -0.f, 0.f))
#define V_DUPRE(w) _mm256_moveldup_ps(w)
#define V_DUPIM(w) _mm256_movehdup_ps(w)
/* b0..b3 hold VW consecutive q; store y[4q + t] for those q (4 x 4 transpose of 64-bit complex values) */
#define V_STORE_T4(y, b0, b1, b2, b3) do { \
    const __m256d t0 = _mm256_unpacklo_pd(_mm256_castps_pd(b0), _mm256_castps_pd(b1)); \
    const __m256d t1 = _mm256_unpackhi_pd(_mm256_castps_pd(b0), _mm256_castps_pd(b1)); \
    const __m256d t2 = _mm256_unpacklo_pd(_mm256_castps_pd(b2), _mm256_castps_pd(b3)); \
    const __m256d t3 = _mm256_unpackhi_pd(_mm256_castps_pd(b2), _mm256_castps_pd(b3)); \
    _mm256_storeu_pd((double *)(void *)(y),      _mm256_permute2f128_pd(t0, t2, 0x20)); \
    _mm256_storeu_pd((double *)(void *)(y) + 4,  _mm256_permute2f128_pd(t1, t3, 0x20)); \
    _mm256_storeu_pd((double *)(void *)(y) + 8,  _mm256_permute2f128_pd(t0, t2, 0x31)); \
    _mm256_storeu_pd((double *)(void *)(y) + 12, _mm256_permute2f128_pd(t1, t3, 0x31)); } while (0)
#else
typedef __m256d V;
#define VW 2
#define V_LD(p) _mm256_loadu_pd(p)
#define V_ST(p, v) _mm256_storeu_pd((p), (v))
#define V_ADD _mm256_add_pd
#define V_SUB _mm256_sub_pd
#define V_MUL _mm256_mul_pd
#define V_SET1(x) _mm256_set1_pd(x)
#define V_SWAP(v) _mm256_permute_pd((v), 0x5)
#define V_ADDSUB(a, b) _mm256_addsub_pd((a), (b))
#define V_NEGRE(v) _mm256_xor_pd((v), _mm256_setr_pd(-0.0, 0.0, -0.0, 0.0))
#define V_DUPRE(w) _mm256_movedup_pd(w)
#define V_DUPIM(w) _mm256_permute_pd((w), 0xF)
#define V_STORE_T4(y, b0, b1, b2, b3) do { \
    _mm256_storeu_pd((y),      _mm256_permute2f128_pd((b0), (b1), 0x20)); \
    _mm256_storeu_pd((y) + 4,  _mm256_permute2f128_pd((b2), (b3), 0x20)); \
    _mm256_storeu_pd((y) + 8,  _mm256_permute2f128_pd((b0), (b1), 0x31)); \
    _mm256_storeu_pd((y) + 12, _mm256_permute2f128_pd((b2), (b3), 0x31)); } while (0)
#endif

#elif defined(LX_SIMD_SSE)
#include <emmintrin.h>
#if defined(__SSE3__)
#include <pmmintrin.h>
#endif
#ifdef LXSRC_F32
typedef __m128 V;
#define VW 2
#define V_LD(p) _mm_loadu_ps(p)
#define V_ST(p, v) _mm_storeu_ps((p), (v))
#define V_ADD _mm_add_ps
#define V_SUB _mm_sub_ps
#define V_MUL _mm_mul_ps
#define V_SET1(x) _mm_set1_ps(x)
#define V_SWAP(v) _mm_shuffle_ps((v), (v), _MM_SHUFFLE(2, 3, 0, 1))
#define V_NEGRE(v) _mm_xor_ps((v), _mm_setr_ps(-0.f, 0.f, -0.f, 0.f))
#if defined(__SSE3__)
#define V_ADDSUB(a, b) _mm_addsub_ps((a), (b))
#define V_DUPRE(w) _mm_moveldup_ps(w)
#define V_DUPIM(w) _mm_movehdup_ps(w)
#else
#define V_ADDSUB(a, b) _mm_add_ps((a), V_NEGRE(b))
#define V_DUPRE(w) _mm_shuffle_ps((w), (w), _MM_SHUFFLE(2, 2, 0, 0))
#define V_DUPIM(w) _mm_shuffle_ps((w), (w), _MM_SHUFFLE(3, 3, 1, 1))
#endif
#define V_STORE_T4(y, b0, b1, b2, b3) do { \
    _mm_storeu_ps((y),      _mm_movelh_ps((b0), (b1))); \
    _mm_storeu_ps((y) + 4,  _mm_movelh_ps((b2), (b3))); \
    _mm_storeu_ps((y) + 8,  _mm_movehl_ps((b1), (b0))); \
    _mm_storeu_ps((y) + 12, _mm_movehl_ps((b3), (b2))); } while (0)
#else
typedef __m128d V;
#define VW 1
#define V_LD(p) _mm_loadu_pd(p)
#define V_ST(p, v) _mm_storeu_pd((p), (v))
#define V_ADD _mm_add_pd
#define V_SUB _mm_sub_pd
#define V_MUL _mm_mul_pd
#define V_SET1(x) _mm_set1_pd(x)
#define V_SWAP(v) _mm_shuffle_pd((v), (v), 1)
#define V_NEGRE(v) _mm_xor_pd((v), _mm_setr_pd(-0.0, 0.0))
#if defined(__SSE3__)
#define V_ADDSUB(a, b) _mm_addsub_pd((a), (b))
#else
#define V_ADDSUB(a, b) _mm_add_pd((a), V_NEGRE(b))
#endif
#define V_DUPRE(w) _mm_unpacklo_pd((w), (w))
#define V_DUPIM(w) _mm_unpackhi_pd((w), (w))
#define V_STORE_T4(y, b0, b1, b2, b3) do { \
    _mm_storeu_pd((y), (b0)); _mm_storeu_pd((y) + 2, (b1)); _mm_storeu_pd((y) + 4, (b2)); _mm_storeu_pd((y) + 6, (b3)); } while (0)
#endif

#elif defined(LX_SIMD_NEON)
#include <arm_neon.h>
#ifdef LXSRC_F32
typedef float32x4_t V;
#define VW 2
#define V_LD(p) vld1q_f32(p)
#define V_ST(p, v) vst1q_f32((p), (v))
#define V_ADD vaddq_f32
#define V_SUB vsubq_f32
#define V_MUL vmulq_f32
#define V_SET1(x) vdupq_n_f32(x)
#define V_SWAP(v) vrev64q_f32(v)
static inline V lx_negre(V v)
{
    static const uint32_t m[4] = { 0x80000000u, 0, 0x80000000u, 0 };
    return vreinterpretq_f32_u32(veorq_u32(vreinterpretq_u32_f32(v), vld1q_u32(m)));
}
#define V_NEGRE(v) lx_negre(v)
#define V_ADDSUB(a, b) vaddq_f32((a), lx_negre(b))
#define V_DUPRE(w) vtrn1q_f32((w), (w))
#define V_DUPIM(w) vtrn2q_f32((w), (w))
#define V_STORE_T4(y, b0, b1, b2, b3) do { \
    vst1q_f32((y),      vcombine_f32(vget_low_f32(b0), vget_low_f32(b1))); \
    vst1q_f32((y) + 4,  vcombine_f32(vget_low_f32(b2), vget_low_f32(b3))); \
    vst1q_f32((y) + 8,  vcombine_f32(vget_high_f32(b0), vget_high_f32(b1))); \
    vst1q_f32((y) + 12, vcombine_f32(vget_high_f32(b2), vget_high_f32(b3))); } while (0)
#else
typedef float64x2_t V;
#define VW 1
#define V_LD(p) vld1q_f64(p)
#define V_ST(p, v) vst1q_f64((p), (v))
#define V_ADD vaddq_f64
#define V_SUB vsubq_f64
#define V_MUL vmulq_f64
#define V_SET1(x) vdupq_n_f64(x)
#define V_SWAP(v) vextq_f64((v), (v), 1)
static inline V lx_negre(V v)
{
    static const uint64_t m[2] = { 0x8000000000000000ull, 0 };
    return vreinterpretq_f64_u64(veorq_u64(vreinterpretq_u64_f64(v), vld1q_u64(m)));
}
#define V_NEGRE(v) lx_negre(v)
#define V_ADDSUB(a, b) vaddq_f64((a), lx_negre(b))
#define V_DUPRE(w) vdupq_laneq_f64((w), 0)
#define V_DUPIM(w) vdupq_laneq_f64((w), 1)
#define V_STORE_T4(y, b0, b1, b2, b3) do { \
    vst1q_f64((y), (b0)); vst1q_f64((y) + 2, (b1)); vst1q_f64((y) + 4, (b2)); vst1q_f64((y) + 6, (b3)); } while (0)
#endif
#else
#error "select LX_SIMD_SSE, LX_SIMD_AVX2 or LX_SIMD_NEON"
#endif

/* v * (wr + i wi) with wr, wi broadcast */
#define V_CMULC(v, wr, wi) V_ADDSUB(V_MUL((v), (wr)), V_MUL(V_SWAP(v), (wi)))
/* v * w with one twiddle per lane */
#define V_CMULV(v, w) V_ADDSUB(V_MUL((v), V_DUPRE(w)), V_MUL(V_SWAP(v), V_DUPIM(w)))
/* i v = (-vi, vr) */
#define V_MULI(v) V_NEGRE(V_SWAP(v))

#endif
