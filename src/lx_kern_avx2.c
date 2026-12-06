/* SPDX-License-Identifier: MIT */
/* Kernel variant "avx2", see lx_kernels.h. Build flags for this file: see CMakeLists.txt / Makefile. */
#include "lxsrc.h"
#include "lx_variants.h"
#if LX_HAVE_AVX2
#define LX_KNAME avx2
#define LX_KID LXSRC_CPU_AVX2
#define LX_SIMD_AVX2 1
#include "lx_kernels_simd.h"
#else
typedef int lx_kern_avx2_unused;
#endif
