/* SPDX-License-Identifier: MIT */
/* Kernel variant "generic", see lx_kernels.h. Build flags for this file: see CMakeLists.txt / Makefile. */
#include "lxsrc.h"
#include "lx_variants.h"
#if LX_HAVE_GENERIC
#define LX_KNAME generic
#define LX_KID LXSRC_CPU_GENERIC
#include "lx_kernels.h"
#else
typedef int lx_kern_generic_unused;
#endif
