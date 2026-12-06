/* SPDX-License-Identifier: MIT */
/* Which kernel variants a build carries. One build per architecture carries all of its variants; the CPU decides at
 * run time (lx_cpu.c). -DLXSRC_GENERIC_ONLY builds the portable C path alone. */
#ifndef LX_VARIANTS_H
#define LX_VARIANTS_H
#define LX_HAVE_GENERIC 1
#if !defined(LXSRC_GENERIC_ONLY) && (defined(__x86_64__) || defined(_M_X64))
#define LX_X86 1
#define LX_HAVE_SSE2 1
#define LX_HAVE_AVX2 1
#else
#define LX_HAVE_SSE2 0
#define LX_HAVE_AVX2 0
#endif
#if !defined(LXSRC_GENERIC_ONLY) && (defined(__aarch64__) || defined(_M_ARM64))
#define LX_ARM64 1
#define LX_HAVE_NEON 1
#else
#define LX_HAVE_NEON 0
#endif
#endif
