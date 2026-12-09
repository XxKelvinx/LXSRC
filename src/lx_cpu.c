/* SPDX-License-Identifier: MIT */
/* CPU detection and kernel dispatch.
 *
 * The choice is made when an FFT plan is created and stored in the plan, so a running resampler never looks at
 * global state. Order of precedence: lxsrc_set_cpu(), then the environment variable LXSRC_CPU (read once), then
 * the best path the CPU supports. */
#include "lxsrc.h"
#include "lxfft.h"
#include "lx_variants.h"
#include <stdlib.h>
#include <string.h>

#if LX_HAVE_GENERIC
extern const lx_kernels lx_kernels_generic;
#endif
#if LX_HAVE_SSE2
extern const lx_kernels lx_kernels_sse2;
#endif
#if LX_HAVE_AVX2
extern const lx_kernels lx_kernels_avx2;
#endif
#if LX_HAVE_NEON
extern const lx_kernels lx_kernels_neon;
#endif

#if defined(LX_X86)
#if defined(_MSC_VER) && !defined(__clang__)
#include <intrin.h>
static void cpuid(int leaf, int sub, unsigned r[4]) { int t[4]; __cpuidex(t, leaf, sub); for (int i = 0; i < 4; i++) r[i] = (unsigned)t[i]; }
static unsigned long long xgetbv0(void) { return _xgetbv(0); }
#else
#include <cpuid.h>
static void cpuid(int leaf, int sub, unsigned r[4]) { __cpuid_count(leaf, sub, r[0], r[1], r[2], r[3]); }
static unsigned long long xgetbv0(void)
{
    unsigned lo, hi;
    __asm__ volatile("xgetbv" : "=a"(lo), "=d"(hi) : "c"(0));
    return ((unsigned long long)hi << 32) | lo;
}
#endif
static int x86_avx2(void)            /* AVX2 present and the OS saves YMM state */
{
    unsigned r[4];
    cpuid(0, 0, r);
    const unsigned maxleaf = r[0];
    if (maxleaf < 7) return 0;
    cpuid(1, 0, r);
    if (!((r[2] & (1u << 27)) && (r[2] & (1u << 28)))) return 0;     /* OSXSAVE, AVX */
    if ((xgetbv0() & 6) != 6) return 0;                               /* XMM and YMM state enabled */
    cpuid(7, 0, r);
    return (r[1] & (1u << 5)) != 0;                                   /* AVX2 */
}
#endif

/* FMA3 next to AVX2, for the double-double transforms of the profile "fatality" (lx_dd.c) */
int lx_cpu_avx2_fma(void)
{
#if defined(LX_X86)
    unsigned r[4];
    if (!x86_avx2()) return 0;
    cpuid(1, 0, r);
    return (r[2] & (1u << 12)) != 0;
#else
    return 0;
#endif
}

int lxsrc_cpu_supported(int path)
{
    switch (path) {
        case LXSRC_CPU_GENERIC: return 1;
#if defined(LX_X86)
        case LXSRC_CPU_SSE2: return 1;                     /* part of the x86-64 baseline */
        case LXSRC_CPU_AVX2: return x86_avx2();
#endif
#if LX_HAVE_NEON
        case LXSRC_CPU_NEON: return 1;                     /* part of the AArch64 baseline */
#endif
        default: return 0;
    }
}

static int best_path(void)
{
#if defined(LX_X86)
    return x86_avx2() ? LXSRC_CPU_AVX2 : LXSRC_CPU_SSE2;
#endif
#if LX_HAVE_NEON
    return LXSRC_CPU_NEON;
#else
    return LXSRC_CPU_GENERIC;
#endif
}

static const char *const names[] = { "auto", "generic", "sse2", "avx2", "neon" };

const char *lxsrc_cpu_name(int path) { return path >= 0 && path <= 4 ? names[path] : "unknown"; }

static int name_to_path(const char *n)
{
    if (!n) return -1;
    for (int i = 0; i <= 4; i++) if (!strcmp(n, names[i])) return i;
    if (!strcmp(n, "scalar") || !strcmp(n, "c")) return LXSRC_CPU_GENERIC;
    return -1;
}

static volatile int forced = 0;           /* set by lxsrc_set_cpu(); 0 = none */
static volatile int env_path = -2;        /* -2 = not read yet, -1 = unset or unusable */

int lxsrc_set_cpu(int path)
{
    if (path == LXSRC_CPU_AUTO) { forced = 0; return 0; }
    if (!lxsrc_cpu_supported(path)) return -1;
    forced = path;
    return 0;
}

int lxsrc_set_cpu_by_name(const char *name)
{
    const int p = name_to_path(name);
    return p < 0 ? -1 : lxsrc_set_cpu(p);
}

int lx_cpu_resolve(int cpu)
{
    if (cpu != LXSRC_CPU_AUTO && lxsrc_cpu_supported(cpu)) return cpu;
    if (forced) return forced;
    if (env_path == -2) {
        const int p = name_to_path(getenv("LXSRC_CPU"));
        env_path = p > 0 && lxsrc_cpu_supported(p) ? p : -1;   /* an unusable value falls back to detection */
    }
    if (env_path > 0) return env_path;
    return best_path();
}

int lxsrc_cpu_active(void) { return lx_cpu_resolve(LXSRC_CPU_AUTO); }

const lx_kernels *lx_kernels_for(int cpu)
{
    switch (lx_cpu_resolve(cpu)) {
#if LX_HAVE_SSE2
        case LXSRC_CPU_SSE2: return &lx_kernels_sse2;
#endif
#if LX_HAVE_AVX2
        case LXSRC_CPU_AVX2: return &lx_kernels_avx2;
#endif
#if LX_HAVE_NEON
        case LXSRC_CPU_NEON: return &lx_kernels_neon;
#endif
        default: return &lx_kernels_generic;
    }
}

const char *lxsrc_build_info(void)
{
    return "LXSRC 1.5.0, "
#ifdef LXSRC_F32
        "float32 transforms"
#else
        "float64 transforms"
#endif
#ifdef LXSRC_LIBM_TABLES
        ", libm tables (1.0 bits)"
#endif
        ", paths: generic"
#if LX_HAVE_SSE2
        " sse2"
#endif
#if LX_HAVE_AVX2
        " avx2"
#endif
#if LX_HAVE_NEON
        " neon"
#endif
        ;
}
