/* SPDX-License-Identifier: MIT */
/* LXSRC - spectral resampler. See lxsrc.h.
 *
 * Per block (grids aligned rationally, p/q = fs_out/fs_in):
 *   z[i] = w[i] (L[i] + j R[i])                       i < Nin   (stereo as one complex sequence)
 *   Z    = DFT_Nin(z)
 *   Y[k] = H(|k|) Z[k]  for |k| < K, else 0            (Nyquist bin exactly 0)
 *   y    = IDFT_Nout(Y) / Nin                          (1/Nin folded into w)
 * The map is real-linear, so Re (left) and Im (right) stay separate.
 * H is a Planck taper between fp and fn = min(fs)/2. It is C-infinity, so its time kernel decays faster than any
 * power; the guard only has to cover its effective length. w = 1 in the core and the inner half of the guard,
 * a Hann edge only in the outer half. */
#include "lxsrc.h"
#include "lxfft.h"
#include <stdlib.h>
#include <string.h>
#include <math.h>
#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif
#if defined(_WIN32)
#include <malloc.h>   /* _aligned_malloc: MinGW and MSVC have no aligned_alloc */
#endif

/* FFT backend: lxfft by default. Optional FFTW with -DLXSRC_FFTW (FFTW itself is GPL or commercially licensed!). */
#ifdef LXSRC_FFTW
#ifdef LXSRC_F32
#define LX(f) fftwf_##f
#else
#define LX(f) fftw_##f
#endif
typedef struct LX(plan_s) *LX(plan);
LX(plan) LX(plan_dft_1d)(int n, lxfft_real (*in)[2], lxfft_real (*out)[2], int sign, unsigned flags);
void     LX(execute_dft)(const LX(plan) p, lxfft_real (*in)[2], lxfft_real (*out)[2]);
void     LX(destroy_plan)(LX(plan) p);
typedef LX(plan) fftplan;
#define FFT_MAKE(n, buf, sign, cpu) LX(plan_dft_1d)((int)(n), (lxfft_real(*)[2])(buf), (lxfft_real(*)[2])(buf), (sign), 1U << 6)
#define FFT_EXEC(p, b, w) LX(execute_dft)((p), (lxfft_real(*)[2])(b), (lxfft_real(*)[2])(b))
#define FFT_FREE(p) do { if (p) LX(destroy_plan)(p); } while (0)
#else
typedef lxfft *fftplan;
#define FFT_MAKE(n, buf, sign, cpu) lxfft_create((size_t)(n), (sign), (cpu))
#define FFT_EXEC(p, b, w) (p)->k->fft((p), (b), (w))
#define FFT_FREE(p) lxfft_destroy(p)
#endif
#if defined(_WIN32)
#define LX_ALLOC(n) _aligned_malloc(((n) + 63) & ~(size_t)63, 64)
#define LX_FREE(p) _aligned_free(p)
#else
#define LX_ALLOC(n) aligned_alloc(64, ((n) + 63) & ~(size_t)63)
#define LX_FREE(p) free(p)
#endif

typedef lxfft_real real;

/* The effective length of the Planck kernel scales with 1/df (df = taper width). t*df = 13 puts the kernel
 * residue below the float32 output limit (< -150 dB, measured on music). Smaller = faster, less exact. */
#define PREC_CYCLES 13.0
/* Default taper right below Nyquist: 250 Hz. Narrower = closer to the ideal brick wall, but the guard
 * PREC_CYCLES/df grows -> more latency. */
#define LXSRC_DEFAULT_TRANSITION_HZ 250.0

struct lxsrc {
    long p, q, Nin, Nout, Gi, Go, Li, Lo, K;
    real *w2, *Hp2, *Hn2;               /* tables duplicated per channel -> plain element-wise loops */
    real *zi, *zo, *wk;                 /* work buffers (streaming), wk = FFT scratch */
    fftplan fw, bw;
    const lx_kernels *kern;
    double *buf; long have;             /* streaming: input window of Nin frames (float input widens exactly) */
    long long tin, tout;                /* total frames in / out */
    int profile, out64;                 /* LXSRC_PROFILE_*, 1 = 64-bit output allowed (profile "max 64 bit") */
};

enum { T_F32 = 0, T_F64 = 1 };          /* sample types of the internal entry points */
#define TSIZE(t) ((t) == T_F64 ? sizeof(double) : sizeof(float))

static long gcdl(long a, long b) { while (b) { long t = a % b; a = b; b = t; } return a; }

static double hann_edge(long a, long gt)  /* 0.5 - 0.5 cos(pi (a + 0.5) / gt), clamped to 1 */
{
    if (2 * a + 1 >= 2 * gt) return 1.0;
#ifdef LXSRC_LIBM_TABLES
    double r = fmin((a + 0.5) / (double)gt, 1.0);
    return 0.5 - 0.5 * cos(M_PI * r);
#else
    double c, s;
    lx_sincos_frac((unsigned long long)(2 * a + 1), (unsigned long long)(4 * gt), &c, &s);   /* pi r = 2 pi (2a+1) / (4 gt) */
    return 0.5 - 0.5 * c;
#endif
}

static double planck(double u)            /* 1 / (1 + e^{1/(1-u) - 1/u}) */
{
    const double z = 1.0 / (1.0 - u) - 1.0 / u;
#ifdef LXSRC_LIBM_TABLES
    return 1.0 / (1.0 + exp(z));
#else
    return 1.0 / (1.0 + lx_exp(z));
#endif
}

static int smooth5(long n)                /* n = 2^a 3^b 5^c with a >= 1 */
{
    if (n < 2 || n % 2) return 0;
    while (n % 2 == 0) n /= 2;
    while (n % 3 == 0) n /= 3;
    while (n % 5 == 0) n /= 5;
    return n == 1;
}

/* edge_div: the Hann edge of the window covers guard / edge_div input frames at each end (2 = outer half).
 * smooth: block length n = the smallest even 2^a 3^b 5^c that fits, instead of the next power of two (less
 * latency and memory for long guards; the FFT has fast radix-3/5 stages). */
static lxsrc *create_impl(long fi, long fo, const lxsrc_cfg *cfg, long edge_div, int smooth)
{
    if (fi <= 0 || fo <= 0) return NULL;
    lxsrc *s = calloc(1, sizeof *s);
    if (!s) return NULL;
    double fn = 0.5 * (double)(fi < fo ? fi : fo);
    double fp = cfg && cfg->passband_hz > 0 ? cfg->passband_hz : fn - LXSRC_DEFAULT_TRANSITION_HZ;
    if (!(fp > 0 && fp < fn)) { free(s); return NULL; }
    double gms = cfg && cfg->guard_ms > 0 ? cfg->guard_ms : 1e3 * PREC_CYCLES / (fn - fp);
    long core = cfg && cfg->core_out > 0 ? cfg->core_out : 16384;
    long d = gcdl(fi, fo); s->p = fo / d; s->q = fi / d;
    long gu = ((long)ceil(1e-3 * gms * fi) + s->q - 1) / s->q, n = 1;
    if (smooth) {
        n = 4 * gu > (core + s->p - 1) / s->p ? 4 * gu : (core + s->p - 1) / s->p;
        while (!smooth5(n)) n++;
    } else {
        while (n < 4 * gu || s->p * n < core) n <<= 1;
    }
    s->Nin = s->q * n; s->Nout = s->p * n; s->Gi = s->q * gu; s->Go = s->p * gu;
    s->Li = s->q * (n - 2 * gu); s->Lo = s->p * (n - 2 * gu);
    s->K = (s->Nin < s->Nout ? s->Nin : s->Nout) / 2;

    s->w2 = LX_ALLOC(sizeof(real) * 2 * s->Nin);
    s->Hp2 = LX_ALLOC(sizeof(real) * 2 * s->K);
    s->Hn2 = LX_ALLOC(sizeof(real) * 2 * (s->K > 1 ? s->K - 1 : 1));
    s->zi = LX_ALLOC(sizeof(real) * 2 * s->Nin);
    s->zo = LX_ALLOC(sizeof(real) * 2 * s->Nout);
    s->wk = LX_ALLOC(sizeof(real) * 2 * (s->Nin > s->Nout ? s->Nin : s->Nout));
    s->buf = calloc(2 * (size_t)s->Nin, sizeof(double));
    s->profile = cfg ? LXSRC_PROFILE_CUSTOM : LXSRC_PROFILE_DEFAULT;
    s->kern = lx_kernels_for(LXSRC_CPU_AUTO);
    if (!s->w2 || !s->Hp2 || !s->Hn2 || !s->zi || !s->zo || !s->wk || !s->buf) { lxsrc_destroy(s); return NULL; }
    s->fw = FFT_MAKE(s->Nin, s->zi, -1, s->kern->id);
    s->bw = FFT_MAKE(s->Nout, s->zo, +1, s->kern->id);
    if (!s->fw || !s->bw) { lxsrc_destroy(s); return NULL; }

    const long Gt = s->Gi / edge_div > 0 ? s->Gi / edge_div : 1;
    for (long i = 0; i < s->Nin; i++) {
        long a = i < s->Nin - 1 - i ? i : s->Nin - 1 - i;                  /* distance to the edge */
        double w = hann_edge(a, Gt) / (double)s->Nin;
        s->w2[2 * i] = s->w2[2 * i + 1] = (real)w;
    }
    for (long k = 0; k < s->K; k++) {
        double u = fmin(fmax(((double)k * fi / s->Nin - fp) / (fn - fp), 1e-12), 1.0 - 1e-12);
        real h = (real)planck(u);
        s->Hp2[2 * k] = s->Hp2[2 * k + 1] = h;
        if (k > 0) { long j = s->K - 1 - k; s->Hn2[2 * j] = s->Hn2[2 * j + 1] = h; }   /* bins -K+1..-1 ascending */
    }
    s->have = s->Gi;                                                       /* lead-in: zero guard */
    return s;
}

lxsrc *lxsrc_create(long fi, long fo, const lxsrc_cfg *cfg) { return create_impl(fi, fo, cfg, 2, 0); }

/* Profile "max 64 bit": passband up to min(fs)/2 - 100 Hz (99.5 % of Nyquist at 44.1 kHz), guard of 40 taper
 * cycles (400 ms) and a short Hann edge (1/8 of the guard instead of 1/2), so the kernel residue at the block
 * edges stays near -210 dB even for full-level tones inside the taper (measured, see README). The short edge
 * keeps the flat part of the window longer for the same guard: about 20 dB less block-edge error than the
 * outer-half edge at the same latency. Its block length is 5-smooth instead of a power of two (see create_impl). */
#ifndef LXSRC_MAX64_TRANSITION_HZ
#define LXSRC_MAX64_TRANSITION_HZ 100.0
#endif
#ifndef LXSRC_MAX64_CYCLES
#define LXSRC_MAX64_CYCLES 40.0
#endif
#ifndef LXSRC_MAX64_CORE
#define LXSRC_MAX64_CORE 32768
#endif
#ifndef LXSRC_MAX64_EDGE_DIV
#define LXSRC_MAX64_EDGE_DIV 8
#endif

int lxsrc_profile_cfg(int profile, long fi, long fo, lxsrc_cfg *c)
{
    if (!c) return -1;
    memset(c, 0, sizeof *c);
    const double fn = 0.5 * (double)(fi < fo ? fi : fo);
    switch (profile) {
        case LXSRC_PROFILE_DEFAULT: return 0;
        case LXSRC_PROFILE_SHORT: c->passband_hz = fn - 1050 < 21000 ? fn - 1050 : 21000; c->core_out = 1024; return 0;
        case LXSRC_PROFILE_MAX: c->passband_hz = fn - 40; return 0;
        case LXSRC_PROFILE_MAX64: {
            const double df = LXSRC_MAX64_TRANSITION_HZ;
            c->passband_hz = fn - df;
            c->guard_ms = 1e3 * LXSRC_MAX64_CYCLES / df;
            c->core_out = LXSRC_MAX64_CORE;
            return 0;
        }
        default: return -1;
    }
}

lxsrc *lxsrc_create_profile(long fi, long fo, int profile)
{
    lxsrc_cfg c;
#ifdef LXSRC_F32
    if (profile == LXSRC_PROFILE_MAX64) return NULL;       /* needs the double build: 64-bit transforms */
#endif
    if (lxsrc_profile_cfg(profile, fi, fo, &c) != 0) return NULL;
    const int m64 = profile == LXSRC_PROFILE_MAX64;
    lxsrc *s = create_impl(fi, fo, &c, m64 ? LXSRC_MAX64_EDGE_DIV : 2, m64);
    if (!s) return NULL;
    s->profile = profile;
    s->out64 = profile == LXSRC_PROFILE_MAX64;
    return s;
}

int lxsrc_profile_of(const lxsrc *s) { return s->profile; }

void lxsrc_destroy(lxsrc *s)
{
    if (!s) return;
    FFT_FREE(s->fw); FFT_FREE(s->bw);
    if (s->w2) LX_FREE(s->w2);
    if (s->Hp2) LX_FREE(s->Hp2);
    if (s->Hn2) LX_FREE(s->Hn2);
    if (s->zi) LX_FREE(s->zi);
    if (s->zo) LX_FREE(s->zo);
    if (s->wk) LX_FREE(s->wk);
    free(s->buf); free(s);
}

long lxsrc_latency_in(const lxsrc *s) { return s->Nin - s->Gi; }
long lxsrc_max_out(const lxsrc *s, long nin) { return (nin / s->Li + 2) * s->Lo; }
void lxsrc_dimensions(const lxsrc *s, long *window, long *guard, long *core)
{
    if (window) *window = s->Nin;
    if (guard) *guard = s->Gi;
    if (core) *core = s->Lo;
}
int lxsrc_cpu_of(const lxsrc *s) { return s->kern->id; }

/* One block: Nin input frames xs -> Lo output frames y. No branch on data (the types are fixed per call). */
static void block(const lxsrc *s, const void *LX_RESTRICT xs, int xt, real *LX_RESTRICT zi, real *LX_RESTRICT zo,
                  real *LX_RESTRICT wk, void *LX_RESTRICT y, int yt)
{
    const lx_kernels *K = s->kern;
    const long n2 = 2 * s->Nin, k2 = 2 * s->K, kn2 = 2 * (s->K - 1);
    if (xt == T_F64) K->window_d(zi, s->w2, (const double *)xs, n2);
    else K->window(zi, s->w2, (const float *)xs, n2);
    FFT_EXEC(s->fw, zi, wk);
    K->mul(zo, s->Hp2, zi, k2);
    memset(zo + k2, 0, sizeof(real) * (size_t)(2 * s->Nout - k2 - kn2));
    if (kn2 > 0) K->mul(zo + 2 * s->Nout - kn2, s->Hn2, zi + n2 - kn2, kn2);
    FFT_EXEC(s->bw, zo, wk);
    if (yt == T_F64) K->to_double((double *)y, zo + 2 * s->Go, 2 * s->Lo);
    else K->to_float((float *)y, zo + 2 * s->Go, 2 * s->Lo);
}

static long push_any(lxsrc *s, const void *x, int xt, long nin, void *y, int yt)
{
    long made = 0, off = 0;
    s->tin += nin;
    while (nin > 0) {
        long take = s->Nin - s->have < nin ? s->Nin - s->have : nin;
        double *d = s->buf + 2 * s->have;
        if (xt == T_F64) memcpy(d, (const double *)x + 2 * off, sizeof(double) * 2 * (size_t)take);
        else { const float *f = (const float *)x + 2 * off; for (long i = 0; i < 2 * take; i++) d[i] = f[i]; }
        s->have += take; off += take; nin -= take;
        if (s->have == s->Nin) {                                          /* block boundary, not a signal value */
            block(s, s->buf, T_F64, s->zi, s->zo, s->wk, (char *)y + TSIZE(yt) * 2 * (size_t)made, yt);
            made += s->Lo;
            memmove(s->buf, s->buf + 2 * s->Li, sizeof(double) * 2 * (size_t)(s->Nin - s->Li));
            s->have = s->Nin - s->Li;
        }
    }
    s->tout += made;
    return made;
}

static long flush_any(lxsrc *s, void *y, int yt)
{
    /* 64-bit: tin * p overflows a 32-bit long after a few minutes at 44.1 -> 48 kHz (Windows has 32-bit long) */
    const long long target = s->tin * s->p / s->q;
    long made = 0;
    while (s->tout + made < target) {
        memset(s->buf + 2 * s->have, 0, sizeof(double) * 2 * (size_t)(s->Nin - s->have));
        block(s, s->buf, T_F64, s->zi, s->zo, s->wk, (char *)y + TSIZE(yt) * 2 * (size_t)made, yt);
        made += s->Lo;
        memmove(s->buf, s->buf + 2 * s->Li, sizeof(double) * 2 * (size_t)(s->Nin - s->Li));
        s->have = s->Nin - s->Li;
    }
    made = (long)(target - s->tout);
    s->tout = target;
    return made;
}

long lxsrc_push(lxsrc *s, const float *x, long nin, float *y) { return push_any(s, x, T_F32, nin, y, T_F32); }
long lxsrc_push_f64(lxsrc *s, const double *x, long nin, float *y) { return push_any(s, x, T_F64, nin, y, T_F32); }
long lxsrc_push_f64_f64(lxsrc *s, const double *x, long nin, double *y)
{
    return s && s->out64 ? push_any(s, x, T_F64, nin, y, T_F64) : -1;
}
long lxsrc_flush(lxsrc *s, float *y) { return flush_any(s, y, T_F32); }
long lxsrc_flush_f64(lxsrc *s, double *y) { return s && s->out64 ? flush_any(s, y, T_F64) : -1; }

long lxsrc_offline_frames(const lxsrc *s, long nin) { return (long)((long long)nin * s->p / s->q); }
long lxsrc_offline_blocks(const lxsrc *s, long nin) { return (lxsrc_offline_frames(s, nin) + s->Lo - 1) / s->Lo; }

static void range_any(const lxsrc *s, const void *x, int xt, long nin, void *y, int yt, long b0, long b1)
{
    if (b1 <= b0) return;
    const long nout = lxsrc_offline_frames(s, nin);
    const size_t xs_ = TSIZE(xt), ys_ = TSIZE(yt);
    /* scratch once per call; blocks at the edges read beyond the input -> zero-padded copy only there */
    real *zi = LX_ALLOC(sizeof(real) * 2 * s->Nin), *zo = LX_ALLOC(sizeof(real) * 2 * s->Nout);
    real *wk = LX_ALLOC(sizeof(real) * 2 * (s->Nin > s->Nout ? s->Nin : s->Nout));
    char *stage = malloc(xs_ * 2 * (size_t)s->Nin), *yb = malloc(ys_ * 2 * (size_t)s->Lo);
    if (zi && zo && wk && stage && yb) {
        for (long b = b0; b < b1; b++) {
            long s0 = b * s->Li - s->Gi;                                  /* first input frame of the block */
            const char *xs = (const char *)x + xs_ * 2 * s0;
            if (!(s0 >= 0 && s0 + s->Nin <= nin)) {
                long a = s0 < 0 ? -s0 : 0, e = s0 + s->Nin > nin ? nin - s0 : s->Nin;
                memset(stage, 0, xs_ * 2 * (size_t)s->Nin);
                if (e > a) memcpy(stage + xs_ * 2 * a, (const char *)x + xs_ * 2 * (s0 + a), xs_ * 2 * (size_t)(e - a));
                xs = stage;
            }
            long L = nout - b * s->Lo < s->Lo ? nout - b * s->Lo : s->Lo;
            char *dst = L == s->Lo ? (char *)y + ys_ * 2 * (size_t)b * s->Lo : yb;
            block(s, xs, xt, zi, zo, wk, dst, yt);
            if (dst == yb) memcpy((char *)y + ys_ * 2 * (size_t)b * s->Lo, yb, ys_ * 2 * (size_t)L);
        }
    }
    if (zi) LX_FREE(zi);
    if (zo) LX_FREE(zo);
    if (wk) LX_FREE(wk);
    free(stage); free(yb);
}

void lxsrc_offline_range(const lxsrc *s, const float *x, long nin, float *y, long b0, long b1)
{
    range_any(s, x, T_F32, nin, y, T_F32, b0, b1);
}
void lxsrc_offline_range_f64(const lxsrc *s, const double *x, long nin, float *y, long b0, long b1)
{
    range_any(s, x, T_F64, nin, y, T_F32, b0, b1);
}
int lxsrc_offline_range_f64_f64(const lxsrc *s, const double *x, long nin, double *y, long b0, long b1)
{
    if (!s || !s->out64) return -1;
    range_any(s, x, T_F64, nin, y, T_F64, b0, b1);
    return 0;
}

/* Native threads for the offline functions; each thread gets one contiguous range of blocks. */
typedef struct { const lxsrc *s; const void *x; long nin; void *y; long b0, b1; int xt, yt; } job;
static void run_job(job *j) { range_any(j->s, j->x, j->xt, j->nin, j->y, j->yt, j->b0, j->b1); }

#if defined(LXSRC_NO_THREADS)
#define LX_THREADS 0
#elif defined(_WIN32)
#define LX_THREADS 1
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
static DWORD WINAPI thread_main(LPVOID a) { run_job((job *)a); return 0; }
#else
#define LX_THREADS 1
#include <pthread.h>
static void *thread_main(void *a) { run_job((job *)a); return NULL; }
#endif

static long offline_any(const lxsrc *s, const void *x, int xt, long nin, void *y, int yt, int threads)
{
    const long nout = lxsrc_offline_frames(s, nin), nblk = lxsrc_offline_blocks(s, nin);
    if (threads > nblk) threads = (int)nblk;
    if (threads > 256) threads = 256;
#if LX_THREADS
    if (threads > 1) {
        job jobs[256];
#if defined(_WIN32)
        HANDLE th[256];
#else
        pthread_t th[256];
#endif
        for (int t = 0; t < threads; t++) {
            jobs[t] = (job){ s, x, nin, y, nblk * t / threads, nblk * (t + 1) / threads, xt, yt };
            if (t == 0) continue;                                   /* the calling thread does range 0 */
#if defined(_WIN32)
            th[t] = CreateThread(NULL, 0, thread_main, &jobs[t], 0, NULL);
            if (!th[t]) { run_job(&jobs[t]); continue; }
#else
            if (pthread_create(&th[t], NULL, thread_main, &jobs[t]) != 0) { run_job(&jobs[t]); jobs[t].s = NULL; continue; }
#endif
        }
        run_job(&jobs[0]);
        for (int t = 1; t < threads; t++) {
#if defined(_WIN32)
            if (th[t]) { WaitForSingleObject(th[t], INFINITE); CloseHandle(th[t]); }
#else
            if (jobs[t].s) pthread_join(th[t], NULL);
#endif
        }
    } else
#endif
    {
        (void)threads;
        range_any(s, x, xt, nin, y, yt, 0, nblk);
    }
    return nout;
}

long lxsrc_offline(long fi, long fo, const lxsrc_cfg *cfg, const float *x, long nin, float *y, int threads)
{
    lxsrc *s = lxsrc_create(fi, fo, cfg);
    if (!s) return -1;
    const long n = offline_any(s, x, T_F32, nin, y, T_F32, threads);
    lxsrc_destroy(s);
    return n;
}

long lxsrc_offline_f64(long fi, long fo, const lxsrc_cfg *cfg, const double *x, long nin, float *y, int threads)
{
    lxsrc *s = lxsrc_create(fi, fo, cfg);
    if (!s) return -1;
    const long n = offline_any(s, x, T_F64, nin, y, T_F32, threads);
    lxsrc_destroy(s);
    return n;
}

long lxsrc_offline_f64_f64(long fi, long fo, int profile, const double *x, long nin, double *y, int threads)
{
    if (profile != LXSRC_PROFILE_MAX64) return -1;
    lxsrc *s = lxsrc_create_profile(fi, fo, profile);
    if (!s) return -1;
    const long n = offline_any(s, x, T_F64, nin, y, T_F64, threads);
    lxsrc_destroy(s);
    return n;
}
