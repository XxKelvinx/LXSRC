/* SPDX-License-Identifier: MIT */
/* Kernel variant "sse2", see lx_kernels.h. Build flags for this file: see CMakeLists.txt / Makefile. */
#include "lxsrc.h"
#include "lx_variants.h"
#if LX_HAVE_SSE2
#define LX_KNAME sse2
#define LX_KID LXSRC_CPU_SSE2
#define LX_SIMD_SSE 1
#include "lx_kernels_simd.h"
#else
typedef int lx_kern_sse2_unused;
#endif
