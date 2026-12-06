/* SPDX-License-Identifier: MIT */
/* Kernel variant "neon", see lx_kernels.h. Build flags for this file: see CMakeLists.txt / Makefile. */
#include "lxsrc.h"
#include "lx_variants.h"
#if LX_HAVE_NEON
#define LX_KNAME neon
#define LX_KID LXSRC_CPU_NEON
#define LX_SIMD_NEON 1
#include "lx_kernels_simd.h"
#else
typedef int lx_kern_neon_unused;
#endif
