/* SPDX-License-Identifier: MIT */
/* LXSRC - spectral audio resampler (block-wise trigonometric reconstruction with a Planck taper).
 *
 * Mono or stereo (interleaved L R L R ...), chosen when an instance is created; the functions without a channel
 * argument are stereo, as before 1.3. A frame is one sample (mono) or two (stereo). Input float32 or float64 (every profile), output float32 (every profile) or float64 (only
 * the profiles LXSRC_PROFILE_MAX64, "max 64 bit", and LXSRC_PROFILE_FATALITY). Streaming with any chunk size gives the same bits as the offline
 * functions, with any number of threads. The default build also gives the same bits on every CPU path
 * (generic C, SSE2, AVX2, NEON) and with every compiler that keeps IEEE semantics (no -ffast-math, no FMA
 * contraction).
 *
 * Precision: double transforms by default (about 150 dB with float32 output, the limit of the format). The profile
 * "max 64 bit" keeps the whole path in double from 64-bit input to 64-bit output and a longer guard, so its error
 * stays below -180 dB (see README for the measured numbers and the price in latency and speed). With -DLXSRC_F32
 * the transforms run in single precision (faster, about 135 dB); that build has no "max 64 bit" profile. */
#ifndef LXSRC_H
#define LXSRC_H
#ifdef __cplusplus
extern "C" {
#endif

#define LXSRC_VERSION_MAJOR 1
#define LXSRC_VERSION_MINOR 6
#define LXSRC_VERSION_PATCH 0
#define LXSRC_HAVE_CPU_API 1
#define LXSRC_HAVE_F64_API 1
#define LXSRC_HAVE_MONO_API 1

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
/* Ends the stream; total output = N_in * fs_out / fs_in rounded to the nearest integer (1.6; before: floor). y needs room for lxsrc_max_out(s, 0) frames. */
long   lxsrc_flush(lxsrc *s, float *y);
long   lxsrc_latency_in(const lxsrc *s);              /* input frames between push and output */
long   lxsrc_max_out(const lxsrc *s, long nin);
/* Block geometry: FFT input length, guard on each side (input frames), output frames per block. */
void   lxsrc_dimensions(const lxsrc *s, long *window, long *guard, long *core);

/* Profiles. lxsrc_create(fs_in, fs_out, NULL) is LXSRC_PROFILE_DEFAULT; lxsrc_create() with an own cfg gives
 * LXSRC_PROFILE_CUSTOM. Only LXSRC_PROFILE_MAX64 and LXSRC_PROFILE_FATALITY allow 64-bit output;
 * since 1.6 both use the same complex filter (Kaiser taper 47.5 Hz with a phase advance at the band edge, see
 * README), MAX64 in double, FATALITY in double-double; neither exists in -DLXSRC_F32 builds
 * (lxsrc_create_profile() returns NULL there). */
enum { LXSRC_PROFILE_CUSTOM = -1, LXSRC_PROFILE_DEFAULT = 0, LXSRC_PROFILE_SHORT = 1, LXSRC_PROFILE_MAX = 2,
       LXSRC_PROFILE_MAX64 = 3, LXSRC_PROFILE_FATALITY = 4 };
/* Filter parameters of a profile for these rates (0 = ok, -1 = unknown profile). For MAX64 this gives only the
 * filter; the 64-bit output needs an instance from lxsrc_create_profile(). */
int    lxsrc_profile_cfg(int profile, long fs_in, long fs_out, lxsrc_cfg *cfg);
lxsrc *lxsrc_create_profile(long fs_in, long fs_out, int profile);   /* NULL: as lxsrc_create, or unknown profile */
int    lxsrc_profile_of(const lxsrc *s);

/* 64-bit input, float32 output: every profile. Same semantics as lxsrc_push(); end the stream with lxsrc_flush().
 * float32 and float64 pushes may be mixed on one stream. */
long   lxsrc_push_f64(lxsrc *s, const double *x, long nin, float *y);
/* 64-bit input and output: only instances from lxsrc_create_profile(..., LXSRC_PROFILE_MAX64 or _FATALITY). Any other instance
 * returns -1 and nothing is consumed or written. lxsrc_flush_f64() ends such a stream with 64-bit output. */
long   lxsrc_push_f64_f64(lxsrc *s, const double *x, long nin, double *y);
long   lxsrc_flush_f64(lxsrc *s, double *y);

/* Offline over a whole buffer, blocks spread over 'threads' threads (native threads; 1 = calling thread). */
long   lxsrc_offline(long fs_in, long fs_out, const lxsrc_cfg *cfg, const float *x, long nin, float *y, int threads);
/* Offline in pieces, for callers that bring their own threads. The blocks are independent:
 * lxsrc_offline_range() for disjoint ranges [b0, b1) of 0 .. lxsrc_offline_blocks() may run at the same time on
 * one instance and together give exactly lxsrc_offline_frames() frames, bit-identical to lxsrc_offline(). */
long   lxsrc_offline_frames(const lxsrc *s, long nin);
long   lxsrc_offline_blocks(const lxsrc *s, long nin);
void   lxsrc_offline_range(const lxsrc *s, const float *x, long nin, float *y, long b0, long b1);
/* The same with 64-bit input (float32 output, every profile) ... */
long   lxsrc_offline_f64(long fs_in, long fs_out, const lxsrc_cfg *cfg, const double *x, long nin, float *y, int threads);
void   lxsrc_offline_range_f64(const lxsrc *s, const double *x, long nin, float *y, long b0, long b1);
/* ... and with 64-bit input and output: profile must be LXSRC_PROFILE_MAX64 or LXSRC_PROFILE_FATALITY (else -1),
 * the instance must come from lxsrc_create_profile() with one of them (else -1, nothing written). */
long   lxsrc_offline_f64_f64(long fs_in, long fs_out, int profile, const double *x, long nin, double *y, int threads);
int    lxsrc_offline_range_f64_f64(const lxsrc *s, const double *x, long nin, double *y, long b0, long b1);

/* Channels (1.3): 1 = mono, 2 = stereo, 0 = stereo. Anything else gives NULL / -1. The instance keeps its channel
 * count; lxsrc_push*(), lxsrc_flush*(), lxsrc_max_out() and lxsrc_offline_range*() then count frames of that many
 * samples. Mono runs one real channel through half-length transforms: about half the work and memory of stereo.
 * It is the same filter, but its bits differ from the left channel of a stereo run in the last place now and
 * then (the stereo result depends on the bits of both channels); see README. Mono is bit-identical across
 * streaming, offline, threads and CPU paths like stereo. */
lxsrc *lxsrc_create_ch(long fs_in, long fs_out, const lxsrc_cfg *cfg, int channels);
lxsrc *lxsrc_create_profile_ch(long fs_in, long fs_out, int profile, int channels);
int    lxsrc_channels(const lxsrc *s);
long   lxsrc_offline_ch(long fs_in, long fs_out, const lxsrc_cfg *cfg, int channels, const float *x, long nin,
                        float *y, int threads);
long   lxsrc_offline_f64_ch(long fs_in, long fs_out, const lxsrc_cfg *cfg, int channels, const double *x, long nin,
                            float *y, int threads);
long   lxsrc_offline_f64_f64_ch(long fs_in, long fs_out, int profile, int channels, const double *x, long nin,
                                double *y, int threads);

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
