/* SPDX-License-Identifier: MIT */
/* LXSRC - spectral resampler. See lxsrc.h.
 *
 * Per block (grids aligned rationally, p/q = fs_out/fs_in):
 *   z[i] = w[i] (L[i] + j R[i])                       i < Nin   (stereo as one complex sequence)
 *   Z    = DFT_Nin(z)
 *   Y[k] = H(|k|) Z[k]  for |k| < K, else 0            (Nyquist bin exactly 0)
 *   y    = IDFT_Nout(Y) / Nin                          (1/Nin folded into w)
 * The map is real-linear, so Re (left) and Im (right) stay separate.
 * Mono (1.3) computes one real channel with half-length transforms instead (see block_mono()).
 * H is a Planck taper between fp and fn = min(fs)/2. It is C-infinity, so its time kernel decays faster than any
 * power; the guard only has to cover its effective length. w = 1 in the core and the inner half of the guard,
 * a Hann edge only in the outer half. */
#include "lxsrc.h"
#include "lxfft.h"
#include "lx_dd.h"
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include <math.h>
#include <stddef.h>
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
/* Profile "fatality": the stop band may start this far below fn (0 = at fn) */
#ifndef LXSRC_FAT_GAP_HZ
#define LXSRC_FAT_GAP_HZ 0.0
#endif
/* fatality: early release of the band edge. The group delay falls from 0 to -ADVANCE_MS in a Gaussian step
 * centred CENTRE_HZ below the Nyquist frequency (standard deviation SIGMA_HZ): the last few dozen Hz leave the
 * filter up to ADVANCE_MS early, so the ringing of the band edge sits before the event instead of around it.
 * The magnitude is untouched; below about CENTRE_HZ + 5 SIGMA_HZ under Nyquist the phase is zero.
 * 1.6: only when downsampling. Upsampling has no aliasing to hide at the band edge, and there the advance only
 * moves tones just below the input Nyquist frequency in time (the 22 kHz hold of the site's 44.1 -> 48 kHz sweep
 * arrived up to 40 ms early); upsampling keeps the filter linear phase, as the ideal one. */
#ifndef LXSRC_FAT_ADVANCE_MS
#define LXSRC_FAT_ADVANCE_MS 63.7
#endif
#ifndef LXSRC_FAT_CENTRE_HZ
#define LXSRC_FAT_CENTRE_HZ 45.5
#endif
#ifndef LXSRC_FAT_SIGMA_HZ
#define LXSRC_FAT_SIGMA_HZ 13.5
#endif

struct lxsrc {
    long p, q, Nin, Nout, Gi, Go, Li, Lo, K;
    real *w2, *Hp2, *Hn2;               /* tables duplicated per channel -> plain element-wise loops (mono: w2 once) */
    real *tf, *tb;                      /* mono only: split twiddles e^{-2 pi i k/Nin} (k < K), e^{+2 pi i k/Nout} (k < Nout/2) */
    real *zi, *zo, *wk;                 /* work buffers (streaming), wk = FFT scratch */
    fftplan fw, bw;
    const lx_kernels *kern;
    double *buf; long have;             /* streaming: input window of Nin frames (float input widens exactly) */
    long long tin, tout;                /* total frames in / out */
    int profile, out64;                 /* LXSRC_PROFILE_*, 1 = 64-bit output allowed (profile "max 64 bit") */
    int ch;                             /* 1 = mono, 2 = stereo */
    int fat;                            /* 1.6: complex H (phase advance at the band edge), complex transforms also
                                           for mono: profiles "max 64 bit" (block_fat()) and "fatality" (block_dd()) */
    int dd;                             /* 1.5: profile "fatality", double-double transforms (block_dd()) */
    int ddsimd;                         /* lane variant of the DD transforms (LX_DD_SIMD_*), same bits as scalar */
    double *Hq;                         /* imaginary part of H per bin (NULL = zero phase) */
    lx_ddfft *dfw, *dbw;                /* DD plans: complex, Nin and Nout points, for mono and stereo */
    double *wd;                         /* DD path: window without the 1/Nin factor (1 in the core) */
};

enum { T_F32 = 0, T_F64 = 1 };          /* sample types of the internal entry points */
#define TSIZE(t) ((t) == T_F64 ? sizeof(double) : sizeof(float))

/* Lengths of the work buffers in reals. Stereo: one complex sequence of Nin / Nout values. Mono: the real block
 * packed into Nin/2 (Nout/2) complex values; the scratch also holds the half spectrum Y[0 .. Nout/2]. */
static long zi_len(const lxsrc *s) { return s->dd ? 4 * s->Nin : s->fat ? 2 * s->Nin : s->ch == 2 ? 2 * s->Nin : s->Nin; }
static long zo_len(const lxsrc *s) { return s->dd ? 4 * s->Nout : s->fat ? 2 * s->Nout : s->ch == 2 ? 2 * s->Nout : s->Nout; }
static long wk_len(const lxsrc *s)
{
    const long m = s->Nin > s->Nout ? s->Nin : s->Nout;
    return s->dd ? 4 * m : s->fat ? 2 * m : s->ch == 2 ? 2 * m : m + 2;
}

/* e^{sign 2 pi i k / n} in double, rounded once to real (the same construction as the FFT twiddles) */
static void unit_tw(long k, long n, int sign, real *out)
{
#ifdef LXSRC_LIBM_TABLES
    const double a = sign * 2.0 * M_PI * (double)k / (double)n;
    out[0] = (real)cos(a); out[1] = (real)sin(a);
#else
    double c, sn;
    lx_sincos_frac((unsigned long long)k, (unsigned long long)n, &c, &sn);
    out[0] = (real)c; out[1] = (real)(sign * sn);
#endif
}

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

/* Kaiser taper (1.4, profile "max 64 bit"): H(u) = 1 - C(u) / C(1), C(u) = integral_0^u I0(2 beta sqrt(v (1-v))) dv,
 * the integral of a Kaiser window over the transition. Its time kernel is the sinc times the transform of that
 * window: it falls to the window's sidelobe level (about -8.7 beta dB) within beta / (pi df) seconds, far faster
 * than the Planck taper, whose kernel only decays like exp(-sqrt(t)). I0 by its power series in
 * (z/2)^2 = beta^2 v (1-v) (only + * /), the integrals by Gauss-Legendre per bin interval: the integrand is entire,
 * so 24 nodes on an interval of one bin reach the last bit. Nodes by Newton on the Legendre recurrence. */
#define KAISER_GL 24
static double kaiser_i0(double v, double b2)              /* I0(2 beta sqrt(v (1 - v))), b2 = beta^2 */
{
    const double x = b2 * v * (1.0 - v);
    double term = 1.0, sum = 1.0;
    for (int k = 1; k < 500; k++) {
        term *= x / ((double)k * (double)k);
        sum += term;
        if (term < 1e-18 * sum) break;
    }
    return sum;
}

static void gl_nodes(double *x, double *w)             /* Gauss-Legendre on [-1, 1], KAISER_GL nodes */
{
    const int n = KAISER_GL;
    for (int i = 0; i < n; i++) {
        double c, s, z;
        lx_sincos_frac((unsigned long long)(4 * i + 3), (unsigned long long)(8 * n + 4), &c, &s);  /* cos(pi (i+0.75)/(n+0.5)) */
        (void)s;
        z = c;
        double pp = 1.0;
        for (int it = 0; it < 100; it++) {
            double p0 = 1.0, p1 = z;
            for (int k = 2; k <= n; k++) { const double p2 = ((2.0 * k - 1.0) * z * p1 - (k - 1.0) * p0) / k; p0 = p1; p1 = p2; }
            pp = n * (z * p1 - p0) / (z * z - 1.0);
            const double dz = p1 / pp;
            z -= dz;
            if (dz < 1e-17 && dz > -1e-17) break;
        }
        x[i] = z;
        w[i] = 2.0 / ((1.0 - z * z) * pp * pp);
    }
}

static double kaiser_int(double a, double b, double b2, const double *gx, const double *gw)
{
    if (b <= a) return 0.0;
    const double m = 0.5 * (a + b), h = 0.5 * (b - a);
    double s = 0.0;
    for (int i = 0; i < KAISER_GL; i++) s += gw[i] * kaiser_i0(m + h * gx[i], b2);
    return s * h;
}

/* H at the positions u[0..n-1] (ascending, inside (0, 1)); small values computed from the top, so they keep their
 * relative accuracy (no 1 - (1 - tiny)). */
static void kaiser_taper(const double *u, long n, double beta, double *h)
{
    double gx[KAISER_GL], gw[KAISER_GL];
    gl_nodes(gx, gw);
    const double b2 = beta * beta;
    double *piece = malloc(sizeof(double) * (size_t)(n + 1));      /* piece[i] = integral over [u[i-1], u[i]] */
    if (!piece) { for (long i = 0; i < n; i++) h[i] = u[i] < 0.5 ? 1.0 : 0.0; return; }
    for (long i = 0; i <= n; i++) piece[i] = kaiser_int(i ? u[i - 1] : 0.0, i < n ? u[i] : 1.0, b2, gx, gw);
    double total = 0.0;
    for (long i = 0; i <= n; i++) total += piece[i];
    double lo = 0.0;
    for (long i = 0; i < n; i++) { lo += piece[i]; if (u[i] < 0.5) h[i] = 1.0 - lo / total; }
    double hi = 0.0;
    for (long i = n - 1; i >= 0; i--) { hi += piece[i + 1]; if (u[i] >= 0.5) h[i] = hi / total; }
    free(piece);
}

/* Phase of the fatality filter at f (radians): -2 pi times the integral of the group delay
 * tau(f) = -a Phi(z), z = (f - (fn - centre)) / sigma, which is 2 pi a sigma (z Phi(z) + phi(z)). */
static double edge_phase(double f, double fn)
{
    const double z = (f - (fn - LXSRC_FAT_CENTRE_HZ)) / LXSRC_FAT_SIGMA_HZ;
    if (z < -9.0) return 0.0;                                              /* below 1e-19 rad */
    return 6.283185307179586477 * (1e-3 * LXSRC_FAT_ADVANCE_MS) * LXSRC_FAT_SIGMA_HZ
           * (z * lx_ndtr(z) + 0.39894228040143267794 * lx_exp(-0.5 * z * z));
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
static lxsrc *create_impl(long fi, long fo, const lxsrc_cfg *cfg, long edge_div, int smooth, int ch, double kbeta,
                          int fat, int dd)
{
    if (fi <= 0 || fo <= 0 || (ch != 1 && ch != 2)) return NULL;
    if (dd && !lx_dd_available()) return NULL;
    lxsrc *s = calloc(1, sizeof *s);
    if (!s) return NULL;
    s->ch = ch; s->fat = fat || dd; s->dd = dd;
    fat = s->fat;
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

    /* Nin and Nout are even (n is even in both block-length rules), so mono can pack them into Nin/2, Nout/2 */
    const long P = s->Nout / 2;
    s->w2 = LX_ALLOC(sizeof(real) * (size_t)ch * s->Nin);
    s->Hp2 = LX_ALLOC(sizeof(real) * 2 * s->K);
    s->Hn2 = LX_ALLOC(sizeof(real) * 2 * (ch == 2 && s->K > 1 ? s->K - 1 : 1));
    s->zi = LX_ALLOC(sizeof(real) * (size_t)zi_len(s));
    s->zo = LX_ALLOC(sizeof(real) * (size_t)zo_len(s));
    s->wk = LX_ALLOC(sizeof(real) * (size_t)wk_len(s));
    s->buf = calloc((size_t)ch * (size_t)s->Nin, sizeof(double));
    if (ch == 1 && !fat) { s->tf = LX_ALLOC(sizeof(real) * 2 * s->K); s->tb = LX_ALLOC(sizeof(real) * 2 * P); }
    if (dd) s->wd = malloc(sizeof(double) * (size_t)s->Nin);
    s->profile = cfg ? LXSRC_PROFILE_CUSTOM : LXSRC_PROFILE_DEFAULT;
    s->kern = lx_kernels_for(LXSRC_CPU_AUTO);
    if (!s->w2 || !s->Hp2 || !s->Hn2 || !s->zi || !s->zo || !s->wk || !s->buf || (ch == 1 && !fat && (!s->tf || !s->tb))
        || (dd && !s->wd)) {
        lxsrc_destroy(s); return NULL;
    }
#ifdef LXSRC_F32
    if (fat) { lxsrc_destroy(s); return NULL; }                            /* needs the double build */
#endif
    if (dd) {
        s->ddsimd = lx_dd_simd_for(s->kern->id);
        s->dfw = lx_ddfft_create((size_t)s->Nin, -1);
        s->dbw = lx_ddfft_create((size_t)s->Nout, +1);
        if (!s->dfw || !s->dbw) { lxsrc_destroy(s); return NULL; }
    } else {
        const long pk = fat ? 1 : 3 - ch;                                  /* mono packs two real values per complex one */
        s->fw = FFT_MAKE(s->Nin / pk, s->zi, -1, s->kern->id);
        s->bw = FFT_MAKE(s->Nout / pk, s->zo, +1, s->kern->id);
        if (!s->fw || !s->bw) { lxsrc_destroy(s); return NULL; }
    }

    const long Gt = s->Gi / edge_div > 0 ? s->Gi / edge_div : 1;
    for (long i = 0; i < s->Nin; i++) {
        long a = i < s->Nin - 1 - i ? i : s->Nin - 1 - i;                  /* distance to the edge */
        const double he = hann_edge(a, Gt);
        if (dd) s->wd[i] = he;
        double w = he / (double)s->Nin;
        if (ch == 2) s->w2[2 * i] = s->w2[2 * i + 1] = (real)w;
        else s->w2[i] = (real)w;
    }
    double *ht = NULL, *ut = NULL;
    const double kgap = fat ? LXSRC_FAT_GAP_HZ : 0.0;                       /* fatality: stop band starts below fn */
    long k0 = s->K, nt = 0;                                                /* bins k0 .. k0+nt-1 inside the taper */
    if (kbeta > 0) {
        for (long k = 0; k < s->K; k++) if ((double)k * fi / s->Nin > fp) { k0 = k; break; }
        nt = s->K - k0;
        for (long k = k0; k < s->K; k++) if ((double)k * fi / s->Nin >= fn - kgap) { nt = k - k0; break; }
        ht = malloc(sizeof(double) * (size_t)(nt + 1)); ut = malloc(sizeof(double) * (size_t)(nt + 1));
        if (!ht || !ut) { free(ht); free(ut); lxsrc_destroy(s); return NULL; }
        for (long i = 0; i < nt; i++) ut[i] = ((double)(k0 + i) * fi / s->Nin - fp) / (fn - kgap - fp);
        if (nt > 0) kaiser_taper(ut, nt, kbeta, ht);
    }
    for (long k = 0; k < s->K; k++) {
        real h;
        if (kbeta > 0) h = k < k0 ? (real)1.0 : k - k0 < nt ? (real)ht[k - k0] : (real)0.0;
        else {
            double u = fmin(fmax(((double)k * fi / s->Nin - fp) / (fn - fp), 1e-12), 1.0 - 1e-12);
            h = (real)planck(u);
        }
        s->Hp2[2 * k] = s->Hp2[2 * k + 1] = h;
        if (k > 0 && ch == 2) { long j = s->K - 1 - k; s->Hn2[2 * j] = s->Hn2[2 * j + 1] = h; }   /* bins -K+1..-1 ascending */
    }
    free(ht); free(ut);
    if (fat && LXSRC_FAT_ADVANCE_MS != 0.0 && fo < fi) {          /* H = |H| e^{i phase}: Hp2 real part, Hq imaginary */
        s->Hq = calloc((size_t)s->K, sizeof(double));
        if (!s->Hq) { lxsrc_destroy(s); return NULL; }
        for (long k = 0; k < s->K; k++) {
            const double ph = edge_phase((double)k * fi / s->Nin, fn);
            if (ph == 0.0) continue;
            double c, sn;
            lx_sincos(ph, &c, &sn);
            const double h = (double)s->Hp2[2 * k];
            s->Hp2[2 * k] = s->Hp2[2 * k + 1] = (real)(h * c);
            s->Hq[k] = h * sn;
        }
    }
    if (dd)                                    /* keep the transforms out of the subnormal range (lx_dd_stages.h) */
        for (long k = 0; k < s->K; k++) {
            if (fabs((double)s->Hp2[2 * k]) < 0x1p-300) s->Hp2[2 * k] = s->Hp2[2 * k + 1] = 0.0;
            if (s->Hq && fabs(s->Hq[k]) < 0x1p-300) s->Hq[k] = 0.0;
        }
    if (ch == 1 && !fat) {
        for (long k = 0; k < s->K; k++) unit_tw(k, s->Nin, -1, s->tf + 2 * k);
        for (long k = 0; k < P; k++) unit_tw(k, s->Nout, +1, s->tb + 2 * k);
    }
    s->have = s->Gi;                                                       /* lead-in: zero guard */
    return s;
}

static int norm_ch(int ch) { return ch == 0 ? 2 : ch; }   /* 0 = stereo; anything but 1 or 2 is refused later */

lxsrc *lxsrc_create(long fi, long fo, const lxsrc_cfg *cfg) { return create_impl(fi, fo, cfg, 2, 0, 2, 0.0, 0, 0); }
lxsrc *lxsrc_create_ch(long fi, long fo, const lxsrc_cfg *cfg, int channels)
{
    return create_impl(fi, fo, cfg, 2, 0, norm_ch(channels), 0.0, 0, 0);
}

/* Profile "max 64 bit" (1.6): the filter of "fatality" (Kaiser taper 47.5 Hz, beta 27.1, early release of the
 * band edge, see LXSRC_FAT_ADVANCE_MS) computed in double (block_fat()). Guard 20 taper cycles (421 ms): at
 * 96 -> 44.1 kHz the block becomes 512 * 320 input frames, a power of two times the rate step, and its rounding
 * noise keeps the site's impulse test at 99.81 % (other lengths: 99.68-99.75 %). Short Hann edge (1/8 of the
 * guard), 5-smooth block length (see create_impl). Up to 1.5 this profile was linear phase with a Kaiser taper of
 * 40 Hz (beta 32) and a guard of 400 ms. */
#ifndef LXSRC_MAX64_TRANSITION_HZ
#define LXSRC_MAX64_TRANSITION_HZ 47.5
#endif
#ifndef LXSRC_MAX64_CYCLES
#define LXSRC_MAX64_CYCLES 20.0
#endif
#ifndef LXSRC_MAX64_BETA
#define LXSRC_MAX64_BETA 27.1
#endif
#ifndef LXSRC_MAX64_CORE
#define LXSRC_MAX64_CORE 32768
#endif
#ifndef LXSRC_MAX64_EDGE_DIV
#define LXSRC_MAX64_EDGE_DIV 8
#endif
/* Profile "fatality" (1.5): Kaiser taper 47.5 Hz, beta 27.1, early release of the band edge (see
 * LXSRC_FAT_ADVANCE_MS), transforms in double-double (block_dd()). The numbers come from a search against the
 * Octave scripts of src.hydrogenaudio.org (spectrogram + bandwidth, with the impulse test as a constraint); the
 * guard of 0.4 s holds the whole response: main lobe 0.18 s plus the advance. */
#ifndef LXSRC_FAT_TRANSITION_HZ
#define LXSRC_FAT_TRANSITION_HZ 47.5
#endif
#ifndef LXSRC_FAT_CYCLES
#define LXSRC_FAT_CYCLES 19.0
#endif
#ifndef LXSRC_FAT_BETA
#define LXSRC_FAT_BETA 27.1
#endif
#ifndef LXSRC_FAT_CORE
#define LXSRC_FAT_CORE 196608              /* 1.6: longer blocks, less guard overhead (1.5: 32768, as max 64 bit);
                                           the impulse test of the site gives 100 % with it (131072: 99.99 %) */
#endif
#ifndef LXSRC_FAT_EDGE_DIV
#define LXSRC_FAT_EDGE_DIV LXSRC_MAX64_EDGE_DIV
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
        case LXSRC_PROFILE_FATALITY: {
            const double df = LXSRC_FAT_TRANSITION_HZ;
            c->passband_hz = fn - df - LXSRC_FAT_GAP_HZ;
            c->guard_ms = 1e3 * LXSRC_FAT_CYCLES / df;
            c->core_out = LXSRC_FAT_CORE;
            return 0;
        }
        default: return -1;
    }
}

lxsrc *lxsrc_create_profile(long fi, long fo, int profile) { return lxsrc_create_profile_ch(fi, fo, profile, 2); }

lxsrc *lxsrc_create_profile_ch(long fi, long fo, int profile, int channels)
{
    lxsrc_cfg c;
#ifdef LXSRC_F32
    if (profile == LXSRC_PROFILE_MAX64 || profile == LXSRC_PROFILE_FATALITY) return NULL;   /* needs the double build */
#endif
    if (lxsrc_profile_cfg(profile, fi, fo, &c) != 0) return NULL;
    const int m64 = profile == LXSRC_PROFILE_MAX64, fat = profile == LXSRC_PROFILE_FATALITY;
    lxsrc *s = fat ? create_impl(fi, fo, &c, LXSRC_FAT_EDGE_DIV, 1, norm_ch(channels), LXSRC_FAT_BETA, 1, 1)
                   : create_impl(fi, fo, &c, m64 ? LXSRC_MAX64_EDGE_DIV : 2, m64, norm_ch(channels),
                                 m64 ? LXSRC_MAX64_BETA : 0.0, m64, 0);
    if (!s) return NULL;
    s->profile = profile;
    s->out64 = m64 || fat;
    return s;
}

int lxsrc_profile_of(const lxsrc *s) { return s->profile; }
int lxsrc_channels(const lxsrc *s) { return s->ch; }

void lxsrc_destroy(lxsrc *s)
{
    if (!s) return;
    if (s->fw) FFT_FREE(s->fw);
    if (s->bw) FFT_FREE(s->bw);
    lx_ddfft_destroy(s->dfw); lx_ddfft_destroy(s->dbw); free(s->wd);
    if (s->w2) LX_FREE(s->w2);
    if (s->Hp2) LX_FREE(s->Hp2);
    free(s->Hq);
    if (s->Hn2) LX_FREE(s->Hn2);
    if (s->zi) LX_FREE(s->zi);
    if (s->zo) LX_FREE(s->zo);
    if (s->wk) LX_FREE(s->wk);
    if (s->tf) LX_FREE(s->tf);
    if (s->tb) LX_FREE(s->tb);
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

/* Mono block: the real block x (Nin values) is packed as c[m] = x[2m] + i x[2m+1] and transformed with one
 * complex FFT of length M = Nin/2. Its spectrum is X[k] = (A + W^k (-i B)) / 2 with A = C[k] + conj(C[M-k]),
 * B = C[k] - conj(C[M-k]), W = e^{-2 pi i/Nin}. Y[k] = H[k] X[k] for k < K, 0 up to P = Nout/2 (the negative
 * bins are conj(Y[k]) implicitly). The real inverse of length Nout is one complex IFFT of length P of
 * D[k] = E[k] + i O[k], E = Y[k] + conj(Y[P-k]), O = (Y[k] - conj(Y[P-k])) V^k, V = e^{+2 pi i/Nout}; its
 * re/im parts are the even/odd output samples. The same map as the stereo block on one channel, at half the
 * transform work; the rounding differs, so mono is not bit-identical to the left channel of a stereo run
 * (that one depends on the bits of the right channel too). The split loops are plain C here, compiled once for
 * every CPU path, so all paths still give the same bits. */
#define RCMUL_RE(ar, ai, br, bi) ((ar) * (br) - (ai) * (bi))
#define RCMUL_IM(ar, ai, br, bi) ((ar) * (bi) + (ai) * (br))
static void block_mono(const lxsrc *s, const void *LX_RESTRICT xs, int xt, real *LX_RESTRICT zi, real *LX_RESTRICT zo,
                       real *LX_RESTRICT wk, void *LX_RESTRICT y, int yt)
{
    const lx_kernels *K = s->kern;
    const long M = s->Nin / 2, P = s->Nout / 2, Kb = s->K;
    if (xt == T_F64) K->window_d(zi, s->w2, (const double *)xs, s->Nin);
    else K->window(zi, s->w2, (const float *)xs, s->Nin);
    FFT_EXEC(s->fw, zi, wk);
    real *LX_RESTRICT Y = wk;                                               /* Y[0 .. P] */
    {                                                                       /* k = 0: C[M] = C[0] */
        const real cr = zi[0], ci = zi[1], br = cr - cr, nbr = -br, bi = ci + ci;
        const real tr = RCMUL_RE(s->tf[0], s->tf[1], bi, nbr), ti = RCMUL_IM(s->tf[0], s->tf[1], bi, nbr);
        Y[0] = s->Hp2[0] * ((real)0.5 * ((cr + cr) + tr));
        Y[1] = s->Hp2[1] * ((real)0.5 * ((ci - ci) + ti));
    }
    K->rsplit_f(Y, zi, s->tf, s->Hp2, M, 1, Kb);
    memset(Y + 2 * Kb, 0, sizeof(real) * (size_t)(2 * (P + 1 - Kb)));
    /* D[k] is zero where Y[k] and Y[P-k] both are: Kb <= k <= P - Kb */
    {
        const real yr = Y[0], yi = Y[1], vr = Y[2 * P], vi = Y[2 * P + 1];   /* k = 0 */
        const real er = yr + vr, ei = yi - vi, fr = yr - vr, fi = yi + vi;
        zo[0] = er - RCMUL_IM(fr, fi, s->tb[0], s->tb[1]);
        zo[1] = ei + RCMUL_RE(fr, fi, s->tb[0], s->tb[1]);
    }
    if (P - Kb >= Kb) {
        K->rsplit_b(zo, Y, s->tb, P, 1, Kb);
        memset(zo + 2 * Kb, 0, sizeof(real) * (size_t)(2 * (P - 2 * Kb + 1)));
        K->rsplit_b(zo, Y, s->tb, P, P - Kb + 1, P);
    } else {
        K->rsplit_b(zo, Y, s->tb, P, 1, P);
    }
    FFT_EXEC(s->bw, zo, wk);
    if (yt == T_F64) K->to_double((double *)y, zo + s->Go, s->Lo);
    else K->to_float((float *)y, zo + s->Go, s->Lo);
}

/* Profiles "max 64 bit" and (in double-double, block_dd()) "fatality": the same map as block() with a complex H
 * (the early release of the band edge), in double.
 * Mono puts the channel into the real part and zero into the imaginary part of the complex transforms; stereo
 * packs left and right as in block(). Plain C loops around the FFTs, so every CPU path gives the same bits.
 * The rounding noise of double is far below anything the profile is measured with except the site's impulse
 * test, which it passes at 99.81 % (fatality in double-double: 100 %). */
#ifndef LXSRC_F32
static void block_fat(const lxsrc *s, const void *LX_RESTRICT xs, int xt, double *LX_RESTRICT z,
                      double *LX_RESTRICT o, double *LX_RESTRICT wk, void *LX_RESTRICT y, int yt)
{
    const long N = s->Nin, M = s->Nout, K = s->K, ch = s->ch;
    for (long i = 0; i < N; i++) {
        double l, r;
        if (xt == T_F64) { const double *x = (const double *)xs; l = x[ch * i]; r = ch == 2 ? x[2 * i + 1] : 0.0; }
        else { const float *x = (const float *)xs; l = x[ch * i]; r = ch == 2 ? x[2 * i + 1] : 0.0f; }
        const double w = s->w2[ch == 2 ? 2 * i : i];
        z[2 * i] = w * l; z[2 * i + 1] = w * r;
    }
    FFT_EXEC(s->fw, z, wk);
    memset(o, 0, sizeof(double) * 2 * (size_t)M);
    for (long k = 0; k < K; k++) {                                          /* H(-f) = conj H(f) */
        const double hr = s->Hp2[2 * k], hq = s->Hq ? s->Hq[k] : 0.0;
        const double ar = z[2 * k], ai = z[2 * k + 1];
        o[2 * k] = ar * hr - ai * hq; o[2 * k + 1] = ar * hq + ai * hr;
        if (k > 0) {
            const long j = N - k, m = M - k;
            const double br = z[2 * j], bi = z[2 * j + 1];
            o[2 * m] = br * hr + bi * hq; o[2 * m + 1] = bi * hr - br * hq;
        }
    }
    FFT_EXEC(s->bw, o, wk);
    for (long i = 0; i < s->Lo; i++) {
        const long t = 2 * (s->Go + i);
        if (yt == T_F64) {
            double *v = (double *)y;
            if (ch == 2) { v[2 * i] = o[t]; v[2 * i + 1] = o[t + 1]; } else v[i] = o[t];
        } else {
            float *v = (float *)y;
            if (ch == 2) { v[2 * i] = (float)o[t]; v[2 * i + 1] = (float)o[t + 1]; } else v[i] = (float)o[t];
        }
    }
}
#endif

#ifndef LXSRC_F32
/* Profile "fatality" (1.5): the same map as block(), in double-double (lx_dd.c). The windowed input is exact
 * (product of two doubles as DD); the spectrum is multiplied by the double taper H, the 1/Nin is a DD division at
 * the end, and each output sample is rounded once to double. Mono puts the channel into the real part and zero
 * into the imaginary part of the same complex transforms; stereo packs left and right as in block(). */
static void block_dd(const lxsrc *s, const void *LX_RESTRICT xs, int xt, double *LX_RESTRICT a, double *LX_RESTRICT b,
                     double *LX_RESTRICT wk, void *LX_RESTRICT y, int yt)
{
    const long N = s->Nin, M = s->Nout, K = s->K, ch = s->ch;
    int simd = s->ddsimd;
    for (long i = 0; i < N; i++) {
        double l, r;
        if (xt == T_F64) { const double *x = (const double *)xs; l = x[ch * i]; r = ch == 2 ? x[2 * i + 1] : 0.0; }
        else { const float *x = (const float *)xs; l = x[ch * i]; r = ch == 2 ? x[2 * i + 1] : 0.0f; }
        lx_dd_two_prod(l, s->wd[i], a + 4 * i, a + 4 * i + 1);
        lx_dd_two_prod(r, s->wd[i], a + 4 * i + 2, a + 4 * i + 3);
        if ((a[4 * i] != 0.0 && fabs(a[4 * i]) < 0x1p-500) || (a[4 * i + 2] != 0.0 && fabs(a[4 * i + 2]) < 0x1p-500))
            simd = LX_DD_SIMD_NONE;            /* near-subnormal input: scalar code, where Dekker's product decides */
    }
    lx_ddfft_exec(s->dfw, a, wk, simd);
    memset(b, 0, sizeof(double) * 4 * (size_t)M);
    for (long k = 0; k < K; k++) {
        const double h = s->Hp2[2 * k];
        double *d = b + 4 * k;
        const double *c = a + 4 * k;
        const double q = s->Hq ? s->Hq[k] : 0.0;
        d[0] = c[0]; d[1] = c[1]; d[2] = c[2]; d[3] = c[3];
        if (s->Hq) lx_dd_cmul_d(d, h, q);
        else { lx_dd_mul_d(d, d + 1, h); lx_dd_mul_d(d + 2, d + 3, h); }
        if (k > 0) {
            double *e = b + 4 * (M - k);
            const double *f = a + 4 * (N - k);
            e[0] = f[0]; e[1] = f[1]; e[2] = f[2]; e[3] = f[3];
            if (s->Hq) lx_dd_cmul_d(e, h, -q);                             /* H(-f) = conj H(f) */
            else { lx_dd_mul_d(e, e + 1, h); lx_dd_mul_d(e + 2, e + 3, h); }
        }
    }
    lx_ddfft_exec(s->dbw, b, wk, simd);
    const double dn = (double)N;
    for (long i = 0; i < s->Lo; i++) {
        double *v = b + 4 * (s->Go + i);
        lx_dd_div_d(v, v + 1, dn);
        if (ch == 2) lx_dd_div_d(v + 2, v + 3, dn);
        if (yt == T_F64) {
            double *o = (double *)y;
            if (ch == 2) { o[2 * i] = v[0]; o[2 * i + 1] = v[2]; } else o[i] = v[0];
        } else {
            float *o = (float *)y;
            if (ch == 2) { o[2 * i] = (float)v[0]; o[2 * i + 1] = (float)v[2]; } else o[i] = (float)v[0];
        }
    }
}
#endif

static void run_block(const lxsrc *s, const void *xs, int xt, real *zi, real *zo, real *wk, void *y, int yt)
{
#ifndef LXSRC_F32
    if (s->dd) block_dd(s, xs, xt, (double *)zi, (double *)zo, (double *)wk, y, yt);
    else if (s->fat) block_fat(s, xs, xt, zi, zo, wk, y, yt);
    else
#endif
    if (s->ch == 2) block(s, xs, xt, zi, zo, wk, y, yt);
    else block_mono(s, xs, xt, zi, zo, wk, y, yt);
}

static long push_any(lxsrc *s, const void *x, int xt, long nin, void *y, int yt)
{
    long made = 0, off = 0;
    const long ch = s->ch;
    s->tin += nin;
    while (nin > 0) {
        long take = s->Nin - s->have < nin ? s->Nin - s->have : nin;
        double *d = s->buf + ch * s->have;
        if (xt == T_F64) memcpy(d, (const double *)x + ch * off, sizeof(double) * (size_t)(ch * take));
        else { const float *f = (const float *)x + ch * off; for (long i = 0; i < ch * take; i++) d[i] = f[i]; }
        s->have += take; off += take; nin -= take;
        if (s->have == s->Nin) {                                          /* block boundary, not a signal value */
            run_block(s, s->buf, T_F64, s->zi, s->zo, s->wk, (char *)y + TSIZE(yt) * (size_t)(ch * made), yt);
            made += s->Lo;
            memmove(s->buf, s->buf + ch * s->Li, sizeof(double) * (size_t)(ch * (s->Nin - s->Li)));
            s->have = s->Nin - s->Li;
        }
    }
    s->tout += made;
    return made;
}

/* Output frames for n input frames: n p / q rounded to the nearest integer (1.6; before: rounded down). Output
 * frame k sits at input position k q / p; rounding keeps every frame inside the input span [0, n) and drops none
 * that is nearer to it than half a frame, so a file cut into pieces joins with at most half an output frame of
 * timing error at each cut (rounding down: up to one frame early). */
static long long out_count(long long n, long p, long q) { return (2 * n * p + q) / (2 * (long long)q); }

static long flush_any(lxsrc *s, void *y, int yt)
{
    /* 64-bit: tin * p overflows a 32-bit long after a few minutes at 44.1 -> 48 kHz (Windows has 32-bit long) */
    const long long target = out_count(s->tin, s->p, s->q);
    const long ch = s->ch;
    long made = 0;
    while (s->tout + made < target) {
        memset(s->buf + ch * s->have, 0, sizeof(double) * (size_t)(ch * (s->Nin - s->have)));
        run_block(s, s->buf, T_F64, s->zi, s->zo, s->wk, (char *)y + TSIZE(yt) * (size_t)(ch * made), yt);
        made += s->Lo;
        memmove(s->buf, s->buf + ch * s->Li, sizeof(double) * (size_t)(ch * (s->Nin - s->Li)));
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

long lxsrc_offline_frames(const lxsrc *s, long nin) { return (long)out_count(nin, s->p, s->q); }
long lxsrc_offline_blocks(const lxsrc *s, long nin) { return (lxsrc_offline_frames(s, nin) + s->Lo - 1) / s->Lo; }

static void range_any(const lxsrc *s, const void *x, int xt, long nin, void *y, int yt, long b0, long b1)
{
    if (b1 <= b0) return;
    const long nout = lxsrc_offline_frames(s, nin);
    const size_t xs_ = TSIZE(xt) * (size_t)s->ch, ys_ = TSIZE(yt) * (size_t)s->ch;   /* bytes per frame */
    /* scratch once per call; blocks at the edges read beyond the input -> zero-padded copy only there */
    real *zi = LX_ALLOC(sizeof(real) * (size_t)zi_len(s)), *zo = LX_ALLOC(sizeof(real) * (size_t)zo_len(s));
    real *wk = LX_ALLOC(sizeof(real) * (size_t)wk_len(s));
    char *stage = malloc(xs_ * (size_t)s->Nin), *yb = malloc(ys_ * (size_t)s->Lo);
    if (zi && zo && wk && stage && yb) {
        for (long b = b0; b < b1; b++) {
            long s0 = b * s->Li - s->Gi;                                  /* first input frame of the block */
            const char *xs = (const char *)x + (ptrdiff_t)xs_ * s0;
            if (!(s0 >= 0 && s0 + s->Nin <= nin)) {
                long a = s0 < 0 ? -s0 : 0, e = s0 + s->Nin > nin ? nin - s0 : s->Nin;
                memset(stage, 0, xs_ * (size_t)s->Nin);
                if (e > a) memcpy(stage + xs_ * a, (const char *)x + xs_ * (s0 + a), xs_ * (size_t)(e - a));
                xs = stage;
            }
            long L = nout - b * s->Lo < s->Lo ? nout - b * s->Lo : s->Lo;
            char *dst = L == s->Lo ? (char *)y + ys_ * (size_t)b * s->Lo : yb;
            run_block(s, xs, xt, zi, zo, wk, dst, yt);
            if (dst == yb) memcpy((char *)y + ys_ * (size_t)b * s->Lo, yb, ys_ * (size_t)L);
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

long lxsrc_offline_ch(long fi, long fo, const lxsrc_cfg *cfg, int channels, const float *x, long nin, float *y,
                      int threads)
{
    lxsrc *s = lxsrc_create_ch(fi, fo, cfg, channels);
    if (!s) return -1;
    const long n = offline_any(s, x, T_F32, nin, y, T_F32, threads);
    lxsrc_destroy(s);
    return n;
}

long lxsrc_offline_f64_ch(long fi, long fo, const lxsrc_cfg *cfg, int channels, const double *x, long nin, float *y,
                          int threads)
{
    lxsrc *s = lxsrc_create_ch(fi, fo, cfg, channels);
    if (!s) return -1;
    const long n = offline_any(s, x, T_F64, nin, y, T_F32, threads);
    lxsrc_destroy(s);
    return n;
}

long lxsrc_offline_f64_f64_ch(long fi, long fo, int profile, int channels, const double *x, long nin, double *y,
                              int threads)
{
    if (profile != LXSRC_PROFILE_MAX64 && profile != LXSRC_PROFILE_FATALITY) return -1;
    lxsrc *s = lxsrc_create_profile_ch(fi, fo, profile, channels);
    if (!s) return -1;
    const long n = offline_any(s, x, T_F64, nin, y, T_F64, threads);
    lxsrc_destroy(s);
    return n;
}

long lxsrc_offline(long fi, long fo, const lxsrc_cfg *cfg, const float *x, long nin, float *y, int threads)
{
    return lxsrc_offline_ch(fi, fo, cfg, 2, x, nin, y, threads);
}

long lxsrc_offline_f64(long fi, long fo, const lxsrc_cfg *cfg, const double *x, long nin, float *y, int threads)
{
    return lxsrc_offline_f64_ch(fi, fo, cfg, 2, x, nin, y, threads);
}

long lxsrc_offline_f64_f64(long fi, long fo, int profile, const double *x, long nin, double *y, int threads)
{
    return lxsrc_offline_f64_f64_ch(fi, fo, profile, 2, x, nin, y, threads);
}
