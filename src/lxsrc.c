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
    float *buf; long have;              /* streaming: input window of Nin frames */
    long long tin, tout;                /* total frames in / out */
};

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

lxsrc *lxsrc_create(long fi, long fo, const lxsrc_cfg *cfg)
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
    while (n < 4 * gu || s->p * n < core) n <<= 1;
    s->Nin = s->q * n; s->Nout = s->p * n; s->Gi = s->q * gu; s->Go = s->p * gu;
    s->Li = s->q * (n - 2 * gu); s->Lo = s->p * (n - 2 * gu);
    s->K = (s->Nin < s->Nout ? s->Nin : s->Nout) / 2;

    s->w2 = LX_ALLOC(sizeof(real) * 2 * s->Nin);
    s->Hp2 = LX_ALLOC(sizeof(real) * 2 * s->K);
    s->Hn2 = LX_ALLOC(sizeof(real) * 2 * (s->K > 1 ? s->K - 1 : 1));
    s->zi = LX_ALLOC(sizeof(real) * 2 * s->Nin);
    s->zo = LX_ALLOC(sizeof(real) * 2 * s->Nout);
    s->wk = LX_ALLOC(sizeof(real) * 2 * (s->Nin > s->Nout ? s->Nin : s->Nout));
    s->buf = calloc(2 * (size_t)s->Nin, sizeof(float));
    s->kern = lx_kernels_for(LXSRC_CPU_AUTO);
    if (!s->w2 || !s->Hp2 || !s->Hn2 || !s->zi || !s->zo || !s->wk || !s->buf) { lxsrc_destroy(s); return NULL; }
    s->fw = FFT_MAKE(s->Nin, s->zi, -1, s->kern->id);
    s->bw = FFT_MAKE(s->Nout, s->zo, +1, s->kern->id);
    if (!s->fw || !s->bw) { lxsrc_destroy(s); return NULL; }

    const long Gt = s->Gi / 2 > 0 ? s->Gi / 2 : 1;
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

/* One block: Nin input frames xs -> Lo output frames y. No branch on data. */
static void block(const lxsrc *s, const float *LX_RESTRICT xs, real *LX_RESTRICT zi, real *LX_RESTRICT zo,
                  real *LX_RESTRICT wk, float *LX_RESTRICT y)
{
    const lx_kernels *K = s->kern;
    const long n2 = 2 * s->Nin, k2 = 2 * s->K, kn2 = 2 * (s->K - 1);
    K->window(zi, s->w2, xs, n2);
    FFT_EXEC(s->fw, zi, wk);
    K->mul(zo, s->Hp2, zi, k2);
    memset(zo + k2, 0, sizeof(real) * (size_t)(2 * s->Nout - k2 - kn2));
    if (kn2 > 0) K->mul(zo + 2 * s->Nout - kn2, s->Hn2, zi + n2 - kn2, kn2);
    FFT_EXEC(s->bw, zo, wk);
    K->to_float(y, zo + 2 * s->Go, 2 * s->Lo);
}

long lxsrc_push(lxsrc *s, const float *x, long nin, float *y)
{
    long made = 0;
    s->tin += nin;
    while (nin > 0) {
        long take = s->Nin - s->have < nin ? s->Nin - s->have : nin;
        memcpy(s->buf + 2 * s->have, x, sizeof(float) * 2 * (size_t)take);
        s->have += take; x += 2 * take; nin -= take;
        if (s->have == s->Nin) {                                          /* block boundary, not a signal value */
            block(s, s->buf, s->zi, s->zo, s->wk, y + 2 * made);
            made += s->Lo;
            memmove(s->buf, s->buf + 2 * s->Li, sizeof(float) * 2 * (size_t)(s->Nin - s->Li));
            s->have = s->Nin - s->Li;
        }
    }
    s->tout += made;
    return made;
}

long lxsrc_flush(lxsrc *s, float *y)
{
    /* 64-bit: tin * p overflows a 32-bit long after a few minutes at 44.1 -> 48 kHz (Windows has 32-bit long) */
    const long long target = s->tin * s->p / s->q;
    long made = 0;
    while (s->tout + made < target) {
        memset(s->buf + 2 * s->have, 0, sizeof(float) * 2 * (size_t)(s->Nin - s->have));
        block(s, s->buf, s->zi, s->zo, s->wk, y + 2 * made);
        made += s->Lo;
        memmove(s->buf, s->buf + 2 * s->Li, sizeof(float) * 2 * (size_t)(s->Nin - s->Li));
        s->have = s->Nin - s->Li;
    }
    made = (long)(target - s->tout);
    s->tout = target;
    return made;
}

long lxsrc_offline_frames(const lxsrc *s, long nin) { return (long)((long long)nin * s->p / s->q); }
long lxsrc_offline_blocks(const lxsrc *s, long nin) { return (lxsrc_offline_frames(s, nin) + s->Lo - 1) / s->Lo; }

void lxsrc_offline_range(const lxsrc *s, const float *x, long nin, float *y, long b0, long b1)
{
    if (b1 <= b0) return;
    const long nout = lxsrc_offline_frames(s, nin);
    /* scratch once per call; blocks at the edges read beyond the input -> zero-padded copy only there */
    real *zi = LX_ALLOC(sizeof(real) * 2 * s->Nin), *zo = LX_ALLOC(sizeof(real) * 2 * s->Nout);
    real *wk = LX_ALLOC(sizeof(real) * 2 * (s->Nin > s->Nout ? s->Nin : s->Nout));
    float *stage = malloc(sizeof(float) * 2 * (size_t)s->Nin), *yb = malloc(sizeof(float) * 2 * (size_t)s->Lo);
    if (zi && zo && wk && stage && yb) {
        for (long b = b0; b < b1; b++) {
            long s0 = b * s->Li - s->Gi;                                  /* first input frame of the block */
            const float *xs = x + 2 * s0;
            if (!(s0 >= 0 && s0 + s->Nin <= nin)) {
                long a = s0 < 0 ? -s0 : 0, e = s0 + s->Nin > nin ? nin - s0 : s->Nin;
                memset(stage, 0, sizeof(float) * 2 * (size_t)s->Nin);
                if (e > a) memcpy(stage + 2 * a, x + 2 * (s0 + a), sizeof(float) * 2 * (size_t)(e - a));
                xs = stage;
            }
            long L = nout - b * s->Lo < s->Lo ? nout - b * s->Lo : s->Lo;
            float *dst = L == s->Lo ? y + 2 * b * s->Lo : yb;
            block(s, xs, zi, zo, wk, dst);
            if (dst == yb) memcpy(y + 2 * b * s->Lo, yb, sizeof(float) * 2 * (size_t)L);
        }
    }
    if (zi) LX_FREE(zi);
    if (zo) LX_FREE(zo);
    if (wk) LX_FREE(wk);
    free(stage); free(yb);
}

/* Native threads for lxsrc_offline(); each thread gets one contiguous range of blocks. */
typedef struct { const lxsrc *s; const float *x; long nin; float *y; long b0, b1; } job;
static void run_job(job *j) { lxsrc_offline_range(j->s, j->x, j->nin, j->y, j->b0, j->b1); }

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

long lxsrc_offline(long fi, long fo, const lxsrc_cfg *cfg, const float *x, long nin, float *y, int threads)
{
    lxsrc *s = lxsrc_create(fi, fo, cfg);
    if (!s) return -1;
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
        int started = 0;
        for (int t = 0; t < threads; t++) {
            jobs[t] = (job){ s, x, nin, y, nblk * t / threads, nblk * (t + 1) / threads };
            if (t == 0) continue;                                   /* the calling thread does range 0 */
#if defined(_WIN32)
            th[t] = CreateThread(NULL, 0, thread_main, &jobs[t], 0, NULL);
            if (!th[t]) { run_job(&jobs[t]); continue; }
#else
            if (pthread_create(&th[t], NULL, thread_main, &jobs[t]) != 0) { run_job(&jobs[t]); jobs[t].s = NULL; continue; }
#endif
            started++;
        }
        run_job(&jobs[0]);
        for (int t = 1; t < threads; t++) {
#if defined(_WIN32)
            if (th[t]) { WaitForSingleObject(th[t], INFINITE); CloseHandle(th[t]); }
#else
            if (jobs[t].s) pthread_join(th[t], NULL);
#endif
        }
        (void)started;
    } else
#endif
    {
        (void)threads;
        lxsrc_offline_range(s, x, nin, y, 0, nblk);
    }
    lxsrc_destroy(s);
    return nout;
}
