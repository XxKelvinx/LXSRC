/* SPDX-License-Identifier: MIT */
/* LXSRC - spectral audio resampler (block-wise trigonometric reconstruction with a Planck taper).
 *
 * Stereo float32 interleaved in and out. Streaming with any chunk size gives the same bits as the offline
 * functions, with any number of threads. The default build also gives the same bits on every CPU path
 * (generic C, SSE2, AVX2, NEON) and with every compiler that keeps IEEE semantics (no -ffast-math, no FMA
 * contraction).
 *
 * Precision: double by default (about 150 dB, the float32 limit of the output). With -DLXSRC_F32 the transforms
 * run in single precision (faster, about 135 dB). */
#ifndef LXSRC_H
#define LXSRC_H
#ifdef __cplusplus
extern "C" {
#endif

#define LXSRC_VERSION_MAJOR 1
#define LXSRC_VERSION_MINOR 1
#define LXSRC_VERSION_PATCH 0
#define LXSRC_HAVE_CPU_API 1

typedef struct lxsrc lxsrc;

typedef struct {
    double passband_hz;   /* exact up to here, Planck taper up to min(fs)/2. 0 = min(fs)/2 - 250 Hz */
    double guard_ms;      /* block edge guard; 0 = derived from the taper width */
    long   core_out;      /* output frames per block (latency vs. speed). 0 = 16384 */
} lxsrc_cfg;

/* Returns NULL on invalid rates (<= 0), a passband outside (0, min(fs)/2) or when memory runs out. */
lxsrc *lxsrc_create(long fs_in, long fs_out, const lxsrc_cfg *cfg);
void   lxsrc_destroy(lxsrc *s);                       /* NULL is allowed */
/* Pushes nin frames, writes the finished frames to y (room: lxsrc_max_out(s, nin) frames). Returns their count. */
long   lxsrc_push(lxsrc *s, const float *x, long nin, float *y);
/* Ends the stream; total output = floor(N_in * fs_out / fs_in). y needs room for lxsrc_max_out(s, 0) frames. */
long   lxsrc_flush(lxsrc *s, float *y);
long   lxsrc_latency_in(const lxsrc *s);              /* input frames between push and output */
long   lxsrc_max_out(const lxsrc *s, long nin);
/* Block geometry: FFT input length, guard on each side (input frames), output frames per block. */
void   lxsrc_dimensions(const lxsrc *s, long *window, long *guard, long *core);

/* Offline over a whole buffer, blocks spread over 'threads' threads (native threads; 1 = calling thread). */
long   lxsrc_offline(long fs_in, long fs_out, const lxsrc_cfg *cfg, const float *x, long nin, float *y, int threads);
/* Offline in pieces, for callers that bring their own threads. The blocks are independent:
 * lxsrc_offline_range() for disjoint ranges [b0, b1) of 0 .. lxsrc_offline_blocks() may run at the same time on
 * one instance and together give exactly lxsrc_offline_frames() frames, bit-identical to lxsrc_offline(). */
long   lxsrc_offline_frames(const lxsrc *s, long nin);
long   lxsrc_offline_blocks(const lxsrc *s, long nin);
void   lxsrc_offline_range(const lxsrc *s, const float *x, long nin, float *y, long b0, long b1);

/* CPU paths. One build carries every path its architecture can use and picks the best one at run time.
 * All paths give the same output bits. The environment variable LXSRC_CPU (generic, sse2, avx2, neon) or
 * lxsrc_set_cpu() force a path for instances created afterwards; both are meant for testing. */
enum { LXSRC_CPU_AUTO = 0, LXSRC_CPU_GENERIC = 1, LXSRC_CPU_SSE2 = 2, LXSRC_CPU_AVX2 = 3, LXSRC_CPU_NEON = 4 };
int         lxsrc_cpu_supported(int path);            /* 1 if compiled in and the CPU has it */
int         lxsrc_set_cpu(int path);                  /* 0 = ok, -1 = not available; LXSRC_CPU_AUTO resets */
int         lxsrc_set_cpu_by_name(const char *name);  /* "auto", "generic", "sse2", "avx2", "neon" */
int         lxsrc_cpu_active(void);                   /* path that new instances use */
int         lxsrc_cpu_of(const lxsrc *s);             /* path an instance uses */
const char *lxsrc_cpu_name(int path);
const char *lxsrc_build_info(void);                   /* precision and compiled-in paths, for logs */
#ifdef __cplusplus
}
#endif
#endif
