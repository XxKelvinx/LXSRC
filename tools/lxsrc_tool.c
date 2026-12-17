/* SPDX-License-Identifier: MIT */
/* lxsrc - command-line sample rate converter on top of liblxsrc.
 *
 *   lxsrc IN -o OUT.wav -r RATE [-p default|short|max|max64|fatality] [-b 16|24|32|f32|f64] [--no-dither] [--no-extend]
 *         [-t N] [-q]
 *   lxsrc IN --decode -o OUT.f64        (the decoded input as raw float64, for checking the readers)
 *
 * IN is a FLAC, WAV (RIFF, RF64/BW64, integer or float, also WAVE_FORMAT_EXTENSIBLE) or AIFF/AIFF-C file, or "-"
 * for stdin; the format is recognised from the first bytes, not from the name. Mono stays mono, stereo stays
 * stereo; more channels are refused. OUT is a WAV file or "-" for stdout; above 4 GiB it is RF64. The readers are
 * my own (tools/lxio_*.c, ported from LX-VOXEL); nothing here needs a library. */
#if !defined(_WIN32) && !defined(_POSIX_C_SOURCE)
#define _POSIX_C_SOURCE 200809L           /* clock_gettime, sysconf */
#endif
#include "lxsrc.h"
#include "lxio.h"
#include <limits.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <sys/types.h>
#include <sys/stat.h>
#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <shellapi.h>
#include <fcntl.h>
#include <io.h>
#else
#include <unistd.h>
#include <pthread.h>
#endif

#define TOOL_NAME "lxsrc"

static void usage(FILE *f)
{
    fprintf(f,
        "usage: lxsrc IN -o OUT -r RATE [options]\n"
        "  IN               FLAC, WAV (also RF64/BW64, float, EXTENSIBLE) or AIFF/AIFF-C; - = stdin\n"
        "  -o, --output     output WAV file; - = stdout (RF64 above 4 GiB)\n"
        "  -r, --rate       output sample rate in Hz (the input rate: samples are copied unchanged)\n"
        "  -p, --profile    default | short | max | max64 (\"max 64 bit\") | fatality   [default]\n"
        "  -b, --bits       f32 | f64 | 16 | 24 | 32   [f32; f64 with max64 and fatality]\n"
        "                   f64 needs max64 or fatality; integers are clipped, 16 bit gets TPDF dither\n"
        "      --no-dither  16 bit without dither\n"
        "      --no-extend  no edge extrapolation: the file counts as silent outside its ends\n"
        "  -t, --threads    threads for the conversion [number of logical CPUs - 1]\n"
        "  -q, --quiet      no report on stderr\n"
        "      --decode     write the decoded input as raw little-endian float64 (no conversion)\n"
        "  -h, --help       this text;  --version  version and build\n"
        "Mono stays mono and stereo stays stereo; files with more channels are refused.\n");
}

/* ------------------------------------------------------------------ files, UTF-8 names on Windows */
static FILE *open_utf8(const char *name, const char *mode)
{
#if defined(_WIN32)
    wchar_t wname[4096], wmode[8];
    if (!MultiByteToWideChar(CP_UTF8, 0, name, -1, wname, 4096)) return NULL;
    if (!MultiByteToWideChar(CP_UTF8, 0, mode, -1, wmode, 8)) return NULL;
    return _wfopen(wname, wmode);
#else
    return fopen(name, mode);
#endif
}

/* The input (file or stdin): first its beginning, for lxio_locate(), then either streamed (stream_convert) or
 * read whole into memory (in_rest). */
typedef struct {
    FILE *f;
    int is_stdin, eof;
    long long fsize;           /* size of a regular file, -1 for a pipe */
    uint8_t *buf;              /* what has been read so far (before streaming: the first bytes) */
    size_t n, cap;
} input;

static int in_open(input *in, const char *name)
{
    memset(in, 0, sizeof *in);
    in->fsize = -1;
    in->is_stdin = !strcmp(name, "-");
    in->f = in->is_stdin ? stdin : open_utf8(name, "rb");
    if (!in->f) return -1;
#if defined(_WIN32)
    if (in->is_stdin) _setmode(_fileno(stdin), _O_BINARY);
    struct _stat64 st;
    if (_fstat64(_fileno(in->f), &st) == 0 && (st.st_mode & _S_IFMT) == _S_IFREG && st.st_size >= 0
        && (unsigned long long)st.st_size < (unsigned long long)((size_t)-1) / 2) in->fsize = st.st_size;
#else
    struct stat st;
    if (fstat(fileno(in->f), &st) == 0 && S_ISREG(st.st_mode) && st.st_size >= 0
        && (unsigned long long)st.st_size < (unsigned long long)((size_t)-1) / 2) in->fsize = st.st_size;
#endif
    return 0;
}

static void in_close(input *in)
{
    if (in->f && !in->is_stdin) fclose(in->f);
    in->f = NULL;
    free(in->buf);
    in->buf = NULL;
}

/* reads until at least want bytes are there or the input ends; 0 ok, -1 read error, -2 out of memory */
static int in_prefix(input *in, size_t want)
{
    if (in->cap < want) {
        uint8_t *p = realloc(in->buf, want);
        if (!p) return -2;
        in->buf = p; in->cap = want;
    }
    while (!in->eof && in->n < want) {
        const size_t got = fread(in->buf + in->n, 1, want - in->n, in->f);
        in->n += got;
        if (got == 0) in->eof = 1;
    }
    return in->eof && ferror(in->f) ? -1 : 0;
}

/* The rest of the input into memory. A regular file is read in one piece (its size plus one byte, which shows
 * that the end was reached). From a pipe, a WAV or AIFF header with its total length filled in sizes the buffer
 * at once; otherwise (FLAC, a WAV written to a pipe) it grows in large steps. 0, -1 read error, -2 memory. */
static int in_rest(input *in)
{
    int sized = 0;
    if (in->fsize >= 0 && in->cap < (size_t)in->fsize + 1) {
        uint8_t *p = realloc(in->buf, (size_t)in->fsize + 1);
        if (!p) return -2;
        in->buf = p; in->cap = (size_t)in->fsize + 1;
    }
    if (in->fsize >= 0) sized = 1;
    if (!in->buf) {
        in->cap = (size_t)64 << 10;
        if (!(in->buf = malloc(in->cap))) return -2;
    }
    while (!in->eof) {
        if (in->n == in->cap) {
            size_t want = 0;
            if (!sized && in->n >= 28) {                /* length from the header, trusted up to 64 GiB */
                const uint8_t *h = in->buf;
                unsigned long long total = 0;
                const unsigned long long l32 = (unsigned long long)h[4] | ((unsigned long long)h[5] << 8)
                                             | ((unsigned long long)h[6] << 16) | ((unsigned long long)h[7] << 24);
                if (!memcmp(h, "RIFF", 4) && l32 && l32 < 0xFFFFFFFFULL) total = l32 + 8;
                else if ((!memcmp(h, "RF64", 4) || !memcmp(h, "BW64", 4)) && !memcmp(h + 12, "ds64", 4)) {
                    for (int b = 7; b >= 0; b--) total = (total << 8) | h[20 + b];
                    if (total) total += 8;
                } else if (!memcmp(h, "FORM", 4)) {
                    const unsigned long long b32 = ((unsigned long long)h[4] << 24) | ((unsigned long long)h[5] << 16)
                                                 | ((unsigned long long)h[6] << 8) | (unsigned long long)h[7];
                    if (b32 && b32 < 0xFFFFFFFFULL) total = b32 + 8;
                }
                if (total > in->n && total <= (1ULL << 36) && total < (unsigned long long)((size_t)-1) / 2)
                    want = (size_t)total + 1;
            }
            if (!want && !sized) want = in->cap < ((size_t)16 << 20) ? (size_t)16 << 20 : 0;
            sized = 1;
            if (!want) {
                if (in->cap > ((size_t)-1) / 2) return -2;
                want = in->cap * 2;
            }
            uint8_t *p = realloc(in->buf, want);
            if (!p) return -2;
            in->buf = p; in->cap = want;
        }
        const size_t got = fread(in->buf + in->n, 1, in->cap - in->n, in->f);
        in->n += got;
        if (got == 0) in->eof = 1;
    }
    return ferror(in->f) ? -1 : 0;
}

/* Output frames of the library for n input frames: n fo / fi rounded to the nearest integer (lxsrc_offline_frames()) */
static long long out_frames(long long n, long long fo, long long fi) { return (2 * n * fo + fi) / (2 * fi); }

static int cpu_count(void)
{
#if defined(_WIN32)
    const DWORD n = GetActiveProcessorCount(ALL_PROCESSOR_GROUPS);
    return n > 0 ? (int)n : 1;
#else
    const long n = sysconf(_SC_NPROCESSORS_ONLN);
    return n > 0 ? (int)n : 1;
#endif
}

static double now(void)
{
#if defined(_WIN32)
    LARGE_INTEGER f, c; QueryPerformanceFrequency(&f); QueryPerformanceCounter(&c);
    return (double)c.QuadPart / (double)f.QuadPart;
#else
    struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (double)t.tv_sec + 1e-9 * (double)t.tv_nsec;
#endif
}

/* ------------------------------------------------------------------ WAV writer */
enum { OUT_F32 = 0, OUT_F64 = 64 };      /* or 16, 24, 32: integer PCM */

static size_t put16(uint8_t *p, uint32_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); return 2; }
static size_t put32(uint8_t *p, uint32_t v) { put16(p, v & 0xFFFFU); put16(p + 2, v >> 16); return 4; }
static size_t put64(uint8_t *p, uint64_t v) { put32(p, (uint32_t)v); put32(p + 4, (uint32_t)(v >> 32)); return 8; }
static size_t put4cc(uint8_t *p, const char *id) { memcpy(p, id, 4); return 4; }

/* Everything in front of the samples, for `frames` frames. Float gets a fact chunk; RF64 above 4 GiB. */
static size_t wav_header(uint8_t *h, int bits, unsigned ch, uint32_t rate, uint64_t frames, uint64_t *data_bytes)
{
    const int is_float = bits == OUT_F32 || bits == OUT_F64;
    const uint32_t bytes = bits == OUT_F32 ? 4U : bits == OUT_F64 ? 8U : (uint32_t)bits / 8;
    const uint32_t align = bytes * ch;
    const uint64_t data = frames * align;
    const uint32_t fmt_size = is_float ? 18 : 16;
    const uint64_t rest = 4 + (8 + fmt_size) + (is_float ? 12 : 0) + 8 + data + (data & 1);
    const int rf64 = rest + 36 > 0xFFFFFFF0ULL;
    size_t n = 0;
    n += put4cc(h + n, rf64 ? "RF64" : "RIFF");
    n += put32(h + n, rf64 ? 0xFFFFFFFFU : (uint32_t)rest);
    n += put4cc(h + n, "WAVE");
    if (rf64) {
        n += put4cc(h + n, "ds64"); n += put32(h + n, 28);
        n += put64(h + n, rest + 36); n += put64(h + n, data); n += put64(h + n, frames); n += put32(h + n, 0);
    }
    n += put4cc(h + n, "fmt "); n += put32(h + n, fmt_size);
    n += put16(h + n, is_float ? 3U : 1U);
    n += put16(h + n, ch);
    n += put32(h + n, rate);
    n += put32(h + n, rate * align);
    n += put16(h + n, align);
    n += put16(h + n, bytes * 8);
    if (is_float) {
        n += put16(h + n, 0);
        n += put4cc(h + n, "fact"); n += put32(h + n, 4); n += put32(h + n, rf64 ? 0xFFFFFFFFU : (uint32_t)frames);
    }
    n += put4cc(h + n, "data");
    n += put32(h + n, rf64 ? 0xFFFFFFFFU : (uint32_t)data);
    *data_bytes = data;
    return n;
}

typedef struct { int bits, dither; uint32_t state; unsigned long long clipped; } sample_fmt;

static uint32_t xorshift(uint32_t *s) { *s ^= *s << 13; *s ^= *s >> 17; *s ^= *s << 5; return *s; }

/* count samples (float or double source) -> little-endian bytes of the output format; returns bytes written */
static size_t convert(sample_fmt *f, const float *xf, const double *xd, size_t count, uint8_t *o)
{
    uint8_t *p = o;
    if (f->bits == OUT_F32) {
        for (size_t i = 0; i < count; i++) {
            const float v = xf ? xf[i] : (float)xd[i];
            uint32_t r; memcpy(&r, &v, 4);
            p += put32(p, r);
        }
        return (size_t)(p - o);
    }
    if (f->bits == OUT_F64) {
        for (size_t i = 0; i < count; i++) {
            const double v = xd ? xd[i] : (double)xf[i];
            uint64_t r; memcpy(&r, &v, 8);
            p += put64(p, r);
        }
        return (size_t)(p - o);
    }
    const int bytes = f->bits / 8;
    const double full = ldexp(1.0, f->bits - 1);
    for (size_t i = 0; i < count; i++) {
        double v = (xd ? xd[i] : (double)xf[i]) * full;
        if (f->bits == 16 && f->dither) {              /* triangular dither of one step */
            const double a = (double)(xorshift(&f->state) >> 8) * (1.0 / 16777216.0);
            const double b = (double)(xorshift(&f->state) >> 8) * (1.0 / 16777216.0);
            v += a - b;
        }
        v = floor(v + 0.5);
        if (!(v >= -full)) { v = -full; f->clipped++; }     /* also catches NaN */
        if (v > full - 1.0) { v = full - 1.0; f->clipped++; }
        const uint32_t raw = (uint32_t)(int32_t)v;
        for (int b = 0; b < bytes; b++) *p++ = (uint8_t)(raw >> (8 * b));
    }
    return (size_t)(p - o);
}

/* count samples to fo in the output format. Float samples of the same width go out as they are on a little-endian
 * machine (the bytes of the WAV), everything else through convert() in blocks. */
static int write_samples(FILE *fo, sample_fmt *f, const float *xf, const double *xd, size_t count)
{
    const uint16_t one = 1;
    uint8_t lo;
    memcpy(&lo, &one, 1);
    const size_t step = (size_t)1 << 20;
    if (lo && ((f->bits == OUT_F32 && xf) || (f->bits == OUT_F64 && xd))) {
        const uint8_t *b = xf ? (const uint8_t *)xf : (const uint8_t *)xd;
        const size_t total = count * (xf ? sizeof(float) : sizeof(double));
        for (size_t i = 0; i < total; i += 8 * step) {
            const size_t k = total - i < 8 * step ? total - i : 8 * step;
            if (fwrite(b + i, 1, k, fo) != k) return 0;
        }
        return 1;
    }
    uint8_t *buf = malloc(8 * step);
    if (!buf) return 0;
    int ok = 1;
    for (size_t i = 0; ok && i < count; i += step) {
        const size_t k = count - i < step ? count - i : step;
        const size_t nb = convert(f, xf ? xf + i : NULL, xd ? xd + i : NULL, k, buf);
        ok = fwrite(buf, 1, nb, fo) == nb;
    }
    free(buf);
    return ok;
}

/* ------------------------------------------------------------------ main */
static int parse_profile(const char *s)
{
    if (!strcmp(s, "default")) return LXSRC_PROFILE_DEFAULT;
    if (!strcmp(s, "short")) return LXSRC_PROFILE_SHORT;
    if (!strcmp(s, "max")) return LXSRC_PROFILE_MAX;
    if (!strcmp(s, "max64") || !strcmp(s, "max-64") || !strcmp(s, "max_64")) return LXSRC_PROFILE_MAX64;
    if (!strcmp(s, "fatality")) return LXSRC_PROFILE_FATALITY;
    return -99;
}
/* the two profiles with 64-bit transforms and 64-bit output */
static int is64(int p) { return p == LXSRC_PROFILE_MAX64 || p == LXSRC_PROFILE_FATALITY; }
static const char *profile_name(int p)
{
    return p == LXSRC_PROFILE_SHORT ? "short" : p == LXSRC_PROFILE_MAX ? "max" : p == LXSRC_PROFILE_MAX64 ? "max 64 bit"
         : p == LXSRC_PROFILE_FATALITY ? "fatality" : "default";
}

/* ------------------------------------------------------------------ edge extrapolation (1.4)
 * A file usually does not start or end in silence (a track cut from a gapless album, a test file split in two).
 * Converted on its own, the filter would see a hard step to zero at each end and ring there, and the two
 * converted halves of one signal would no longer join cleanly. So each end is continued by linear prediction
 * (Burg's method, order 32, fitted on up to 16384 frames next to that end) over the guard of the resampler and
 * faded out with a raised cosine over its outer half; only the frames of the file itself are written. Burg's
 * reflection coefficients stay below 1 in magnitude, so in exact arithmetic the prediction cannot grow; in double
 * it did up to 1.5: on noise-free tones (the gapless test files) the coefficients beyond order 2 per tone are
 * fitted to rounding noise, and the continuation grew to 1e5-1e15 within the guard; a sweep starting at 1 Hz
 * reached 1e136. 1.6: the recursion stops once the stretch is predicted to the rounding level, and if the
 * continuation still exceeds 8 times the peak of the fitted stretch, it is computed again with the poles pulled
 * inward (coefficient k times g^k, g = 0.9999, 0.999, 0.99, 0.9), or as silence if that does not help either. An
 * end that is digital silence is continued with silence, as before. --no-extend switches this off. */
#define EXT_ORDER 32
#define EXT_FIT 16384

static void burg(const double *x, long n, int m, double *a, double *f, double *b)   /* a[0..m], a[0] = 1 */
{
    for (int i = 0; i <= m; i++) a[i] = i == 0;
    for (long i = 0; i < n; i++) f[i] = b[i] = x[i];
    double den0 = 0.0;
    for (int k = 0; k < m; k++) {
        double num = 0.0, den = 0.0;
        for (long i = k + 1; i < n; i++) { num += f[i] * b[i - 1]; den += f[i] * f[i] + b[i - 1] * b[i - 1]; }
        if (k == 0) den0 = den;
        /* 1.6: stop once the stretch is predicted to the rounding level (pure tones: order 2 per tone); the
         * coefficients after that are fitted to rounding noise and let the continuation grow without bound */
        if (!(den > 0.0) || den < 1e-24 * den0) break;
        const double mu = -2.0 * num / den;
        for (int i = 0; i <= (k + 1) / 2; i++) {
            const double lo = a[i], hi = a[k + 1 - i];
            a[i] = lo + mu * hi;
            if (i != k + 1 - i) a[k + 1 - i] = hi + mu * lo;
        }
        for (long i = n - 1; i >= k + 1; i--) { const double t = f[i]; f[i] = t + mu * b[i - 1]; b[i] = b[i - 1] + mu * t; }
    }
}

/* cos(pi r) for 0 <= r <= 1 from +, * and / only: libm's cos() differs in the last bit between platforms (glibc,
 * the Windows runtime), and so did the extrapolated edges with "max 64 bit" before 1.6. cos(pi r) =
 * 1 - 2 sin^2(pi r / 2), the sine by its Taylor series (remainder below 1e-20 on [0, pi/2]). */
static double cos_pi(double r)
{
    const double x = 1.57079632679489661923 * r, x2 = x * x;
    double s = 1.0;
    for (int k = 25; k >= 3; k -= 2) s = 1.0 - s * x2 / (double)((k - 1) * k);
    s *= x;
    return 1.0 - 2.0 * s * s;
}

/* continue the sequence h[0..n-1] (oldest first) by e[0..P-1]; work holds 2n doubles */
static void predict(const double *h, long n, long P, double *e, double *work)
{
    long fit = n < EXT_FIT ? n : EXT_FIT;
    int m = EXT_ORDER;
    if (fit < 4 * m) m = (int)(fit / 4);
    int silent = 1;
    for (long i = n - fit; i < n; i++) if (h[i] != 0.0) { silent = 0; break; }
    if (silent || m < 1) { memset(e, 0, sizeof(double) * (size_t)P); return; }
    double a[EXT_ORDER + 1], peak = 0.0;
    burg(h + n - fit, fit, m, a, work, work + fit);
    for (long i = n - fit; i < n; i++) if (fabs(h[i]) > peak) peak = fabs(h[i]);
    static const double shrink[] = { 0.9999, 0.999, 0.99, 0.9 };
    for (int pass = 0;; pass++) {
        int bounded = 1;
        for (long t = 0; t < P; t++) {
            double s = 0.0;
            for (int k = 1; k <= m; k++) { const long j = t - k; s -= a[k] * (j >= 0 ? e[j] : h[n + j]); }
            e[t] = s;
            if (!(fabs(s) <= 8.0 * peak)) { bounded = 0; break; }
        }
        if (bounded) break;
        if (pass == 4) { memset(e, 0, sizeof(double) * (size_t)P); return; }
        double g = 1.0;                                     /* pull the poles inward: a_k g^k */
        for (int k = 1; k <= m; k++) { g *= shrink[pass] / (pass ? shrink[pass - 1] : 1.0); a[k] *= g; }
    }
    const long half = P / 2;
    for (long t = half; t < P; t++) {                         /* raised-cosine fade over the outer half */
        const double r = (double)(t - half + 1) / (double)(P - half + 1);
        e[t] *= 0.5 + 0.5 * cos_pi(r);
    }
}

/* x (n frames, ch channels) -> xe with P extrapolated frames before and after; NULL if out of memory. With
 * in_place, x has P frames of room on both sides (lxio_pcm.pad) and xe is x - ch * P: nothing is copied. */
static double *extend_edges(double *x, long n, int ch, long P, int in_place)
{
    const long ne = n + 2 * P;
    double *xe = in_place ? x - (size_t)ch * (size_t)P : malloc(sizeof(double) * (size_t)ch * (size_t)ne);
    const long fit = n < EXT_FIT ? n : EXT_FIT;
    double *h = malloc(sizeof(double) * (size_t)(fit > 0 ? fit : 1)), *e = malloc(sizeof(double) * (size_t)(P > 0 ? P : 1));
    double *work = malloc(sizeof(double) * 2 * (size_t)(fit > 0 ? fit : 1));
    if (!xe || !h || !e || !work) { if (!in_place) free(xe); free(h); free(e); free(work); return NULL; }
    if (!in_place) memcpy(xe + (size_t)ch * P, x, sizeof(double) * (size_t)ch * (size_t)n);
    for (int c = 0; c < ch; c++) {
        for (long i = 0; i < fit; i++) h[i] = x[(size_t)(n - fit + i) * ch + c];       /* tail, forward */
        predict(h, fit, P, e, work);
        for (long t = 0; t < P; t++) xe[(size_t)(P + n + t) * ch + c] = e[t];
        for (long i = 0; i < fit; i++) h[i] = x[(size_t)(fit - 1 - i) * ch + c];      /* head, reversed */
        predict(h, fit, P, e, work);
        for (long t = 0; t < P; t++) xe[(size_t)(P - 1 - t) * ch + c] = e[t];
    }
    free(h); free(e); free(work);
    return xe;
}

/* Frames of edge extrapolation for fi -> fo: the guard of the resampler rounded up to a multiple of the input
 * step of the rate ratio, so the output of the extended signal contains the output of the file exactly.
 * -1 if there is no resampler for these rates. */
static long edge_frames(long fi, long fo, int profile, int ch)
{
    lxsrc *probe = lxsrc_create_profile_ch(fi, fo, profile, ch);
    if (!probe) return -1;
    long guard = 0;
    lxsrc_dimensions(probe, NULL, &guard, NULL);
    lxsrc_destroy(probe);
    long ga = fi, gb = fo;
    while (gb) { const long gt = ga % gb; ga = gb; gb = gt; }
    const long qs = fi / ga;
    return (guard + qs - 1) / qs * qs;
}

typedef struct { long fo; int profile, extend, ch; long fi, P; } room_ctx;

/* asked by the reader once rate and channels are known: room for the edge extrapolation, so it needs no copy */
static size_t want_room(const lxio_pcm *pcm, void *user)
{
    room_ctx *r = user;
    r->fi = (long)pcm->rate; r->ch = pcm->channels; r->P = 0;
    if (!r->extend || r->fo == r->fi) return 0;
    r->P = edge_frames(r->fi, r->fo, r->profile, r->ch);
    return r->P > 0 ? (size_t)r->P : 0;
}

/* ------------------------------------------------------------------ streaming (1.6)
 * WAV and AIFF are converted while they are read: a reader thread decodes the input into chunks of frames, worker
 * threads convert groups of blocks as soon as their input is there (lxsrc_offline_range*(), the same blocks and
 * bits as one offline call over the whole signal), and the calling thread writes the results in order. Memory
 * stays bounded: chunks below the oldest block still needed are reused. The edge extrapolation sees the same
 * frames as before: the head once the first EXT_FIT frames (or the whole file) are in, the tail at the end.
 * Coordinates: frame g of the extended signal, g = P + i for frame i of the file. */
#if defined(_WIN32)
typedef CRITICAL_SECTION lx_mutex;
typedef CONDITION_VARIABLE lx_cond;
typedef HANDLE lx_thread;
#define THREAD_FN(name) static DWORD WINAPI name(LPVOID arg)
#define THREAD_RET return 0
static void mx_init(lx_mutex *m) { InitializeCriticalSection(m); }
static void mx_free(lx_mutex *m) { DeleteCriticalSection(m); }
static void mx_lock(lx_mutex *m) { EnterCriticalSection(m); }
static void mx_unlock(lx_mutex *m) { LeaveCriticalSection(m); }
static void cv_init(lx_cond *c) { InitializeConditionVariable(c); }
static void cv_free(lx_cond *c) { (void)c; }
static void cv_wait(lx_cond *c, lx_mutex *m) { SleepConditionVariableCS(c, m, INFINITE); }
static void cv_all(lx_cond *c) { WakeAllConditionVariable(c); }
static int th_start(lx_thread *t, LPTHREAD_START_ROUTINE fn, void *a) { *t = CreateThread(NULL, 0, fn, a, 0, NULL); return *t ? 0 : -1; }
static void th_join(lx_thread t) { WaitForSingleObject(t, INFINITE); CloseHandle(t); }
#else
typedef pthread_mutex_t lx_mutex;
typedef pthread_cond_t lx_cond;
typedef pthread_t lx_thread;
#define THREAD_FN(name) static void *name(void *arg)
#define THREAD_RET return NULL
static void mx_init(lx_mutex *m) { pthread_mutex_init(m, NULL); }
static void mx_free(lx_mutex *m) { pthread_mutex_destroy(m); }
static void mx_lock(lx_mutex *m) { pthread_mutex_lock(m); }
static void mx_unlock(lx_mutex *m) { pthread_mutex_unlock(m); }
static void cv_init(lx_cond *c) { pthread_cond_init(c, NULL); }
static void cv_free(lx_cond *c) { pthread_cond_destroy(c); }
static void cv_wait(lx_cond *c, lx_mutex *m) { pthread_cond_wait(c, m); }
static void cv_all(lx_cond *c) { pthread_cond_broadcast(c); }
static int th_start(lx_thread *t, void *(*fn)(void *), void *a) { return pthread_create(t, NULL, fn, a) ? -1 : 0; }
static void th_join(lx_thread t) { pthread_join(t, NULL); }
#endif

#define ST_CHUNK 65536L                 /* frames per storage chunk */
#define ST_RAW ((size_t)4 << 20)        /* bytes per read */
#define ST_POOL 4096                    /* chunks kept for reuse */
enum { ST_OK = 0, ST_READ = 1, ST_MEMORY = 2, ST_EMPTY = 3, ST_LONG = 4, ST_WRITE = 5 };

typedef struct { int ready; void *y; size_t yoff; long first, n; } st_slot;   /* y + yoff: output frame 'first' */

typedef struct {
    /* fixed during the run */
    lxsrc *s;
    int ch, out64, nslot;
    size_t ysz;                         /* bytes per output sample */
    long Li, Lo, Gi, Nin, K, bo, P, fi, fo;
    long ra;                            /* frames the reader may run ahead of the oldest chunk still needed */
    input *in;
    lxio_span sp;
    /* under mx */
    lx_mutex mx;
    lx_cond cv;
    double **chunk;                     /* chunk i holds frames [i * ST_CHUNK, (i + 1) * ST_CHUNK) */
    long nchunk, capchunk, freed;       /* chunks below 'freed' are back in the pool */
    double **pool;
    long npool;
    void **ypool;
    long nypool;
    size_t ybytes;
    long nfile, avail, nine, nblk, next_task, written;
    int err, head_done;
    st_slot *slot;
    double t_read;                      /* when the input ended */
} stream;

/* pointer to frame g (its chunk exists); caller holds mx or is the reader before the frame is published */
static double *st_at(stream *st, long g) { return st->chunk[g / ST_CHUNK] + (size_t)st->ch * (size_t)(g % ST_CHUNK); }

/* chunks for all frames below gend; holds mx. 0 or -1 (memory) */
static int st_ensure(stream *st, long gend)
{
    const long need = (gend + ST_CHUNK - 1) / ST_CHUNK;
    if (need > st->capchunk) {
        long cap = st->capchunk ? st->capchunk : 64;
        while (cap < need) cap *= 2;
        double **p = realloc(st->chunk, sizeof(double *) * (size_t)cap);
        if (!p) return -1;
        for (long i = st->capchunk; i < cap; i++) p[i] = NULL;
        st->chunk = p; st->capchunk = cap;
    }
    for (long i = st->nchunk; i < need; i++) {
        double *c = st->npool ? st->pool[--st->npool] : malloc(sizeof(double) * (size_t)st->ch * ST_CHUNK);
        if (!c) return -1;
        st->chunk[i] = c;
        st->nchunk = i + 1;
    }
    return 0;
}

/* channel c of frames [g0, g0 + n) to h, or from e to them; holds mx */
static void st_get(stream *st, long g0, long n, int c, double *h)
{
    for (long i = 0; i < n; i++) h[i] = st_at(st, g0 + i)[c];
}

static void st_fail(stream *st, int err) { mx_lock(&st->mx); if (!st->err) st->err = err; cv_all(&st->cv); mx_unlock(&st->mx); }

/* the extrapolated head (reversed prediction from the first frames) or tail; holds mx */
static int st_extend(stream *st, int tail)
{
    const long n = st->nfile, fit = n < EXT_FIT ? n : EXT_FIT, P = st->P;
    double *h = malloc(sizeof(double) * (size_t)(fit > 0 ? fit : 1)), *e = malloc(sizeof(double) * (size_t)P);
    double *work = malloc(sizeof(double) * 2 * (size_t)(fit > 0 ? fit : 1));
    if (!h || !e || !work) { free(h); free(e); free(work); return -1; }
    if (tail && st_ensure(st, 2 * P + n) != 0) { free(h); free(e); free(work); return -1; }
    for (int c = 0; c < st->ch; c++) {
        if (tail) {
            st_get(st, P + n - fit, fit, c, h);                               /* tail, forward */
            predict(h, fit, P, e, work);
            for (long t = 0; t < P; t++) st_at(st, P + n + t)[c] = e[t];
        } else {
            for (long i = 0; i < fit; i++) h[i] = st_at(st, P + fit - 1 - i)[c];   /* head, reversed */
            predict(h, fit, P, e, work);
            for (long t = 0; t < P; t++) st_at(st, P - 1 - t)[c] = e[t];
        }
    }
    free(h); free(e); free(work);
    return 0;
}

THREAD_FN(st_reader)
{
    stream *st = arg;
    input *in = st->in;
    const size_t fb = (size_t)st->sp.bytes * (size_t)st->ch;               /* bytes per frame */
    uint64_t left = st->sp.limit;                                          /* sample bytes the header allows */
    uint8_t *raw = malloc(ST_RAW + fb);
    size_t carry = 0, skip = 0;
    if (!raw) { st_fail(st, ST_MEMORY); THREAD_RET; }
    /* the samples already read with the header, then the rest */
    const uint8_t *pre = NULL;
    size_t npre = 0;
    if (st->sp.offset < in->n) { pre = in->buf + st->sp.offset; npre = in->n - st->sp.offset; }
    else skip = st->sp.offset - in->n;
    int eof = 0;
    while (!eof) {
        size_t got;
        if (npre) {
            got = npre < ST_RAW ? npre : ST_RAW;
            memcpy(raw + carry, pre, got);
            pre += got; npre -= got;
        } else if (in->eof) {
            got = 0;
        } else {
            got = fread(raw + carry, 1, ST_RAW, in->f);
            if (got == 0) { in->eof = 1; if (ferror(in->f)) { free(raw); st_fail(st, ST_READ); THREAD_RET; } }
            if (skip) { const size_t k = skip < got ? skip : got; memmove(raw + carry, raw + carry + k, got - k); got -= k; skip -= k; }
        }
        if (got == 0 && !npre && in->eof) eof = 1;
        if ((uint64_t)got > left) got = (size_t)left;
        left -= got;
        if (left == 0) eof = 1;
        const size_t have = carry + got;
        const long frames = (long)(have / fb);
        carry = have - (size_t)frames * fb;
        if (frames > 0) {
            mx_lock(&st->mx);                             /* bounded memory: wait while far enough ahead */
            while (!st->err && st->head_done && st->P + st->nfile - st->freed * ST_CHUNK > st->ra) cv_wait(&st->cv, &st->mx);
            const int stop = st->err != 0;
            mx_unlock(&st->mx);
            if (stop) break;
            if ((long long)st->nfile + frames > LONG_MAX / 2 - 2 * (long long)st->P
                || ((long long)st->nfile + frames + 2 * st->P) * st->fo / st->fi > LONG_MAX / 2) {
                free(raw); st_fail(st, ST_LONG); THREAD_RET;
            }
            mx_lock(&st->mx);
            const int bad = st_ensure(st, st->P + st->nfile + frames);
            mx_unlock(&st->mx);
            if (bad) { free(raw); st_fail(st, ST_MEMORY); THREAD_RET; }
            long g = st->P + st->nfile, done = 0;
            while (done < frames) {                       /* the chunks of these frames are not published yet */
                mx_lock(&st->mx);
                double *dst = st_at(st, g + done);
                mx_unlock(&st->mx);
                const long room = ST_CHUNK - (g + done) % ST_CHUNK, k = frames - done < room ? frames - done : room;
                lxio_span_decode(&st->sp, raw + (size_t)done * fb, (size_t)k * (size_t)st->ch, dst);
                done += k;
            }
            memmove(raw, raw + (size_t)frames * fb, carry);
        }
        mx_lock(&st->mx);
        st->nfile += frames;
        int bad = 0;
        if (!st->head_done && (st->nfile >= EXT_FIT || eof) && st->nfile > 0) {
            bad = st->P ? st_extend(st, 0) : 0;
            st->head_done = 1;
        }
        if (st->head_done) st->avail = st->P + st->nfile;
        if (eof && !bad) {
            st->t_read = now();
            if (st->nfile == 0) st->err = ST_EMPTY;
            else {
                if (st->P) bad = st_extend(st, 1);
                st->nine = 2 * st->P + st->nfile;
                st->nblk = lxsrc_offline_blocks(st->s, st->nine);
                st->avail = st->nine;
            }
        }
        if (bad && !st->err) st->err = ST_MEMORY;
        cv_all(&st->cv);
        mx_unlock(&st->mx);
        if (st->err) break;
    }
    free(raw);
    THREAD_RET;
}

THREAD_FN(st_worker)
{
    stream *st = arg;
    double *stage = NULL, **cp = NULL;
    size_t stage_cap = 0;
    long cp_cap = 0;
    mx_lock(&st->mx);
    for (;;) {
        if (st->err) break;
        const long t = st->next_task, B = t * st->K;
        if (st->nblk >= 0 && B >= st->nblk) break;
        long Kt = st->K;
        if (st->nblk >= 0 && B + Kt > st->nblk) Kt = st->nblk - B;
        long need = (B + Kt) * st->Li + st->Gi;
        if (st->nine >= 0 && need > st->nine) need = st->nine;
        if (st->avail < need || t - st->written >= st->nslot) { cv_wait(&st->cv, &st->mx); continue; }
        st->next_task++;
        const long boff = B < st->bo ? B : st->bo, S = (B - boff) * st->Li, nst = need - S;
        void *y = st->nypool ? st->ypool[--st->nypool] : NULL;
        const long c0 = S / ST_CHUNK, c1 = (need - 1) / ST_CHUNK;
        if (c1 - c0 + 1 > cp_cap) {
            double **p = realloc(cp, sizeof(double *) * (size_t)(c1 - c0 + 1));
            if (!p) { st->err = ST_MEMORY; cv_all(&st->cv); break; }
            cp = p; cp_cap = c1 - c0 + 1;
        }
        for (long c = c0; c <= c1; c++) cp[c - c0] = st->chunk[c];
        const long nout_e = st->nine >= 0 ? lxsrc_offline_frames(st->s, st->nine) : -1;
        mx_unlock(&st->mx);

        int bad = 0;
        if ((size_t)nst * (size_t)st->ch > stage_cap) {
            free(stage);
            stage_cap = (size_t)nst * (size_t)st->ch;
            stage = malloc(sizeof(double) * stage_cap);
        }
        if (!y) y = malloc(st->ybytes);
        if (!stage || !y) bad = 1;
        else {
            for (long g = S; g < need;) {                 /* the frames [S, need) from their chunks */
                const long c = g / ST_CHUNK, o = g % ST_CHUNK, k = need - g < ST_CHUNK - o ? need - g : ST_CHUNK - o;
                memcpy(stage + (size_t)(g - S) * (size_t)st->ch, cp[c - c0] + (size_t)o * (size_t)st->ch,
                       sizeof(double) * (size_t)k * (size_t)st->ch);
                g += k;
            }
            if (st->out64) lxsrc_offline_range_f64_f64(st->s, stage, nst, y, boff, boff + Kt);
            else lxsrc_offline_range_f64(st->s, stage, nst, y, boff, boff + Kt);
        }
        long n = Kt * st->Lo;
        if (nout_e >= 0 && B * st->Lo + n > nout_e) n = nout_e - B * st->Lo;

        mx_lock(&st->mx);
        if (bad) { free(y); if (!st->err) st->err = ST_MEMORY; cv_all(&st->cv); break; }
        st_slot *sl = &st->slot[t % st->nslot];
        sl->y = y; sl->yoff = (size_t)boff * (size_t)st->Lo * (size_t)st->ch * st->ysz; sl->first = B * st->Lo; sl->n = n;
        sl->ready = 1;
        cv_all(&st->cv);
    }
    mx_unlock(&st->mx);
    free(stage); free(cp);
    THREAD_RET;
}

/* Converts the WAV or AIFF input in found by lxio_locate() (pcm, sp) to fo; writes to out. Returns the exit code. */
static int stream_convert(input *in, const lxio_pcm *pcm, const lxio_span *sp, const char *in_name, const char *out,
                          long fo, int profile, int bits, int dither, int extend, int threads, int quiet, double t0)
{
    const int ch = pcm->channels;
    const long fi = (long)pcm->rate;
    const long P = extend ? edge_frames(fi, fo, profile, ch) : 0;
    lxsrc *s = NULL;
    if (P >= 0) {
        if (is64(profile)) s = lxsrc_create_profile_ch(fi, fo, profile, ch);
        else {
            lxsrc_cfg cfg;
            lxsrc_profile_cfg(profile, fi, fo, &cfg);
            s = lxsrc_create_ch(fi, fo, profile == LXSRC_PROFILE_DEFAULT ? NULL : &cfg, ch);
        }
    }
    if (!s) {
        fprintf(stderr, TOOL_NAME ": cannot create a resampler for %ld -> %ld Hz, profile %s%s\n", fi, fo,
                profile_name(profile), is64(profile) ? " (needs the double build)" : "");
        return 1;
    }
    stream st;
    memset(&st, 0, sizeof st);
    st.s = s; st.ch = ch; st.out64 = is64(profile); st.ysz = st.out64 ? sizeof(double) : sizeof(float);
    st.P = P; st.fi = fi; st.fo = fo; st.in = in; st.sp = *sp;
    long window = 0, guard = 0, core = 0;
    lxsrc_dimensions(s, &window, &guard, &core);
    st.Nin = window; st.Gi = guard; st.Lo = core; st.Li = window - 2 * guard;
    st.bo = (st.Gi + st.Li - 1) / st.Li;                  /* blocks in front, so a block never starts before 0 */
    /* groups of about 4 s of input (the library allocates its scratch once per call); with a known length at
     * least three groups per thread */
    long K = (4 * fi + st.Li - 1) / st.Li;
    const size_t fb = (size_t)sp->bytes * (size_t)ch;
    long long known = -1;                                 /* frames of the file, if the length is certain */
    if (in->fsize >= 0) {
        const unsigned long long avail_b = (unsigned long long)in->fsize > sp->offset ? (unsigned long long)in->fsize - sp->offset : 0;
        known = (long long)((sp->limit < avail_b ? sp->limit : avail_b) / fb);
        const long long nb = (out_frames(known + 2 * P, fo, fi) + st.Lo - 1) / st.Lo;
        const long long kmax = nb / (3LL * threads);
        if (kmax < K) K = kmax > 1 ? (long)kmax : 1;
    }
    if (K < 1) K = 1;
    st.K = K;
    st.nslot = threads + 3;
    st.ra = (st.nslot + 1) * K * st.Li + st.Nin + 2 * ST_CHUNK + EXT_FIT;
    st.ybytes = (size_t)(st.bo + K) * (size_t)st.Lo * (size_t)ch * st.ysz;
    st.nine = st.nblk = -1;
    st.slot = calloc((size_t)st.nslot, sizeof(st_slot));
    st.pool = malloc(sizeof(double *) * ST_POOL);
    st.ypool = malloc(sizeof(void *) * (size_t)st.nslot * 2);
    if (!st.slot || !st.pool || !st.ypool || (known >= 0 && out_frames(known + 2 * P, fo, fi) > LONG_MAX / 2)) {
        free(st.slot); free(st.pool); free(st.ypool); lxsrc_destroy(s);
        fprintf(stderr, TOOL_NAME ": %s\n", known >= 0 ? "the output would be too long for this build" : "out of memory");
        return 1;
    }
    mx_init(&st.mx); cv_init(&st.cv);
    mx_lock(&st.mx);
    const int pre = st_ensure(&st, P);                    /* room for the head */
    if (!P) st.head_done = 1;
    mx_unlock(&st.mx);

    /* output: written at once if the length is certain; otherwise kept until the input ends */
    const int to_stdout = !strcmp(out, "-");
    FILE *fo_ = to_stdout ? stdout : open_utf8(out, "wb");
    int ok = fo_ != NULL && pre == 0, wrote_head = 0;
#if defined(_WIN32)
    if (to_stdout) _setmode(_fileno(stdout), _O_BINARY);
#endif
    sample_fmt sf = { bits, dither, 0x12345678U, 0 };
    uint8_t head[128];
    uint64_t data_bytes = 0;
    size_t hn = 0;
    long nout = known >= 0 ? (long)out_frames(known, fo, fi) : -1;
    const long Po = (long)((long long)P * fo / fi);
    if (ok && known >= 0) {
        hn = wav_header(head, bits, (unsigned)ch, (uint32_t)fo, (uint64_t)nout, &data_bytes);
        ok = fwrite(head, 1, hn, fo_) == hn;
        wrote_head = 1;
    }

    lx_thread rd, *wk = malloc(sizeof(lx_thread) * (size_t)threads);
    int nwk = 0, have_rd = 0;
    if (ok && wk) {
        have_rd = th_start(&rd, st_reader, &st) == 0;
        if (have_rd) for (; nwk < threads; nwk++) if (th_start(&wk[nwk], st_worker, &st) != 0) break;
        ok = have_rd && nwk > 0;
    }
    if (!ok) st_fail(&st, ST_MEMORY);

    /* write the groups in order */
    st_slot *keep = NULL;
    long nkeep = 0, capkeep = 0;
    mx_lock(&st.mx);
    for (;;) {
        if (st.err) break;
        if (st.nblk >= 0 && st.written * st.K >= st.nblk) break;
        st_slot *sl = &st.slot[st.written % st.nslot];
        if (!sl->ready) { cv_wait(&st.cv, &st.mx); continue; }
        st_slot cur = *sl;
        sl->ready = 0;
        st.written++;
        /* chunks nobody needs any more: below the first frame of the next group and not among the last
         * EXT_FIT frames of the file (the tail extrapolation reads them) */
        const long nb = st.written * st.K, bo2 = nb < st.bo ? nb : st.bo;
        long keep_g = (nb - bo2) * st.Li;
        if (st.nine < 0 && st.P && keep_g > st.P + st.nfile - EXT_FIT) keep_g = st.P + st.nfile - EXT_FIT;
        while (st.freed < st.nchunk && (st.freed + 1) * ST_CHUNK <= keep_g) {
            if (st.npool < ST_POOL) st.pool[st.npool++] = st.chunk[st.freed];
            else free(st.chunk[st.freed]);
            st.chunk[st.freed++] = NULL;
        }
        cv_all(&st.cv);
        mx_unlock(&st.mx);
        if (wrote_head) {
            long a = cur.first > Po ? cur.first : Po, b = cur.first + cur.n < Po + nout ? cur.first + cur.n : Po + nout;
            if (ok && b > a) {
                const char *base = (const char *)cur.y + cur.yoff + (size_t)(a - cur.first) * (size_t)ch * st.ysz;
                ok = write_samples(fo_, &sf, st.out64 ? NULL : (const float *)base, st.out64 ? (const double *)base : NULL,
                                   (size_t)(b - a) * (size_t)ch);
                if (!ok) st_fail(&st, ST_WRITE);
            }
            mx_lock(&st.mx);
            st.ypool[st.nypool++] = cur.y;
        } else {
            if (nkeep == capkeep) {
                st_slot *p = realloc(keep, sizeof(st_slot) * (size_t)(capkeep ? 2 * capkeep : 64));
                if (!p) { free(cur.y); ok = 0; st_fail(&st, ST_MEMORY); mx_lock(&st.mx); continue; }
                keep = p; capkeep = capkeep ? 2 * capkeep : 64;
            }
            keep[nkeep++] = cur;
            mx_lock(&st.mx);
        }
    }
    const int err = st.err;
    if (err) cv_all(&st.cv);
    mx_unlock(&st.mx);
    if (have_rd) th_join(rd);
    for (int i = 0; i < nwk; i++) th_join(wk[i]);
    free(wk);
    const long nfile = st.nfile;
    const double t_read = st.t_read;

    if (!err && ok && !wrote_head) {                      /* the length is known now */
        nout = (long)out_frames(nfile, fo, fi);
        hn = wav_header(head, bits, (unsigned)ch, (uint32_t)fo, (uint64_t)nout, &data_bytes);
        ok = fwrite(head, 1, hn, fo_) == hn;
        for (long i = 0; ok && i < nkeep; i++) {
            const st_slot *k = &keep[i];
            long a = k->first > Po ? k->first : Po, b = k->first + k->n < Po + nout ? k->first + k->n : Po + nout;
            if (b <= a) continue;
            const char *base = (const char *)k->y + k->yoff + (size_t)(a - k->first) * (size_t)ch * st.ysz;
            ok = write_samples(fo_, &sf, st.out64 ? NULL : (const float *)base, st.out64 ? (const double *)base : NULL,
                               (size_t)(b - a) * (size_t)ch);
        }
    }
    if (!err && ok && (data_bytes & 1)) ok = fputc(0, fo_) != EOF;   /* pad byte of an odd data chunk */
    for (long i = 0; i < nkeep; i++) free(keep[i].y);
    free(keep);
    for (long i = 0; i < st.nslot; i++) if (st.slot[i].ready) free(st.slot[i].y);
    for (long i = 0; i < st.nypool; i++) free(st.ypool[i]);
    for (long i = st.freed; i < st.nchunk; i++) free(st.chunk[i]);
    for (long i = 0; i < st.npool; i++) free(st.pool[i]);
    free(st.chunk); free(st.pool); free(st.ypool); free(st.slot);
    cv_free(&st.cv); mx_free(&st.mx);
    lxsrc_destroy(s);
    if (fo_) { if (!to_stdout) ok = (fclose(fo_) == 0) && ok; else ok = (fflush(fo_) == 0) && ok; }
    if (err) {
        if (err == ST_EMPTY) fprintf(stderr, TOOL_NAME ": %s: %s input contains no audio\n", in_name, pcm->format);
        else if (err == ST_READ) fprintf(stderr, TOOL_NAME ": %s: cannot read the file\n", in_name);
        else if (err == ST_LONG) fprintf(stderr, TOOL_NAME ": the output would be too long for this build\n");
        else if (err == ST_WRITE) fprintf(stderr, TOOL_NAME ": %s: write error\n", out);
        else fprintf(stderr, TOOL_NAME ": out of memory\n");
        return 1;
    }
    if (!ok) { fprintf(stderr, TOOL_NAME ": %s: %s\n", out, fo_ ? "write error" : "cannot create the file"); return 1; }
    if (!quiet) {
        const double t3 = now();
        const char *bn = bits == OUT_F32 ? "float32" : bits == OUT_F64 ? "float64" : bits == 16 ? "16 bit" : bits == 24 ? "24 bit" : "32 bit";
        fprintf(stderr, TOOL_NAME ": %s: %s %ld Hz %s %d bit%s, %.2f s -> %ld Hz, profile %s, WAV %s%s%s\n",
                in_name, pcm->format, fi, ch == 1 ? "mono" : "stereo", pcm->bits, pcm->is_float ? " float" : "",
                (double)nfile / fi, fo, profile_name(profile), bn,
                bits == 16 ? (dither ? ", dither" : ", no dither") : "", data_bytes + hn > 0xFFFFFFFFULL ? ", RF64" : "");
        fprintf(stderr, TOOL_NAME ": streamed in %.2f s (%d threads; input read after %.2f s)\n", t3 - t0, threads, t_read - t0);
        if (sf.clipped) fprintf(stderr, TOOL_NAME ": %llu samples clipped\n", sf.clipped);
    }
    return 0;
}

static int run(int argc, char **argv)
{
    const char *in = NULL, *out = NULL, *bits_s = NULL;
    long rate = 0;
    int profile = LXSRC_PROFILE_DEFAULT, dither = 1, threads = 0, quiet = 0, decode = 0, extend = 1;
    for (int i = 1; i < argc; i++) {
        const char *a = argv[i];
        const int more = i + 1 < argc;
#define OPT(s, l) (!strcmp(a, s) || !strcmp(a, l))
        if (OPT("-h", "--help")) { usage(stdout); return 0; }
        else if (!strcmp(a, "--version")) { printf("%s (tool %d.%d.%d)\n", lxsrc_build_info(), LXSRC_VERSION_MAJOR, LXSRC_VERSION_MINOR, LXSRC_VERSION_PATCH); return 0; }
        else if (OPT("-o", "--output") && more) out = argv[++i];
        else if (OPT("-r", "--rate") && more) { char *e; rate = strtol(argv[++i], &e, 10); if (*e || rate <= 0) { fprintf(stderr, TOOL_NAME ": bad rate '%s'\n", argv[i]); return 2; } }
        else if (OPT("-p", "--profile") && more) { profile = parse_profile(argv[++i]); if (profile == -99) { fprintf(stderr, TOOL_NAME ": unknown profile '%s'\n", argv[i]); return 2; } }
        else if (OPT("-b", "--bits") && more) bits_s = argv[++i];
        else if (OPT("-t", "--threads") && more) { threads = atoi(argv[++i]); if (threads < 1) { fprintf(stderr, TOOL_NAME ": bad thread count\n"); return 2; } }
        else if (!strcmp(a, "--no-dither")) dither = 0;
        else if (!strcmp(a, "--no-extend")) extend = 0;
        else if (OPT("-q", "--quiet")) quiet = 1;
        else if (!strcmp(a, "--decode")) decode = 1;
        else if (a[0] == '-' && a[1]) { fprintf(stderr, TOOL_NAME ": unknown option '%s'\n", a); usage(stderr); return 2; }
        else if (!in) in = a;
        else { fprintf(stderr, TOOL_NAME ": more than one input ('%s')\n", a); return 2; }
#undef OPT
    }
    if (!in || !out) { usage(stderr); return 2; }
    if (!decode && rate <= 0) { fprintf(stderr, TOOL_NAME ": the output rate is missing (-r)\n"); return 2; }

    int bits = is64(profile) ? OUT_F64 : OUT_F32;
    if (bits_s) {
        if (!strcmp(bits_s, "f32")) bits = OUT_F32;
        else if (!strcmp(bits_s, "f64")) bits = OUT_F64;
        else if (!strcmp(bits_s, "16") || !strcmp(bits_s, "24") || !strcmp(bits_s, "32")) bits = atoi(bits_s);
        else { fprintf(stderr, TOOL_NAME ": bits must be f32, f64, 16, 24 or 32\n"); return 2; }
    }
    if (bits == OUT_F64 && !is64(profile) && !decode) {
        fprintf(stderr, TOOL_NAME ": float64 output needs the profile max64 or fatality (-p max64, -p fatality)\n"); return 2;
    }
    if (threads <= 0) { threads = cpu_count() - 1; if (threads < 1) threads = 1; }

    /* read and decode */
    const double t0 = now();
    input inp;
    if (in_open(&inp, in) != 0) { fprintf(stderr, TOOL_NAME ": %s: cannot read the file\n", in); return 1; }
    int rr = 0;
    if (!decode) {
        /* WAV and AIFF are streamed (read, converted and written at the same time): their header says where the
         * samples are. Everything else (FLAC, the same rate, an unusual header) is read whole first. */
        size_t want = (size_t)64 << 10;
        for (;;) {
            rr = in_prefix(&inp, want);
            if (rr) break;
            lxio_pcm hp;
            lxio_span sp;
            memset(&hp, 0, sizeof hp);
            const int r = lxio_locate(inp.buf, inp.n, &hp, &sp);
            if (r == 0 && (long)hp.rate != rate) {
                const int code = stream_convert(&inp, &hp, &sp, in, out, rate, profile, bits, dither, extend, threads, quiet, t0);
                in_close(&inp);
                return code;
            }
            if (r != 1 || inp.eof || want >= ((size_t)16 << 20)) break;
            want *= 2;
        }
    }
    if (!rr) rr = in_rest(&inp);
    if (rr != 0) { in_close(&inp); fprintf(stderr, TOOL_NAME ": %s: %s\n", in, rr == -2 ? "out of memory" : "cannot read the file"); return 1; }
    uint8_t *bytes = inp.buf;
    const size_t nbytes = inp.n;
    inp.buf = NULL;
    in_close(&inp);
    lxio_pcm pcm;
    memset(&pcm, 0, sizeof pcm);
    room_ctx room = { decode ? 0 : rate, profile, extend && !decode, 0, 0, -2 };
    pcm.room = want_room;
    pcm.room_user = &room;
    if (lxio_decode(bytes, nbytes, &pcm) != 0) { free(bytes); fprintf(stderr, TOOL_NAME ": %s: %s\n", in, pcm.err); return 1; }
    free(bytes);
    const int ch = pcm.channels;
    const long fi = (long)pcm.rate;
    if (pcm.frames > (size_t)LONG_MAX) { lxio_free(&pcm); fprintf(stderr, TOOL_NAME ": %s: too long for this build\n", in); return 1; }
    const long nin = (long)pcm.frames;
    const double t1 = now();

    const int to_stdout = !strcmp(out, "-");
    FILE *fo = to_stdout ? stdout : open_utf8(out, "wb");
    if (!fo) { lxio_free(&pcm); fprintf(stderr, TOOL_NAME ": %s: cannot create the file\n", out); return 1; }
#if defined(_WIN32)
    if (to_stdout) _setmode(_fileno(stdout), _O_BINARY);
#endif
    int ok = 1;
    if (decode) {                                       /* raw float64 of the decoder, for comparisons */
        sample_fmt sf = { OUT_F64, 0, 1, 0 };
        ok = write_samples(fo, &sf, NULL, pcm.x, pcm.frames * (size_t)ch);
        if (!to_stdout) ok = (fclose(fo) == 0) && ok; else ok = (fflush(fo) == 0) && ok;
        lxio_free(&pcm);
        if (!ok) { fprintf(stderr, TOOL_NAME ": %s: write error\n", out); return 1; }
        if (!quiet) fprintf(stderr, TOOL_NAME ": %s: %s, %ld Hz, %s, %d bit%s, %ld frames decoded\n", in, pcm.format, fi,
                            ch == 1 ? "mono" : "stereo", pcm.bits, pcm.is_float ? " float" : "", nin);
        return 0;
    }

    /* convert */
    const long fo_rate = rate;
    float *yf = NULL; double *yd = NULL;
    long nout, Po = 0;
    if (fo_rate == fi) {                                /* same rate: nothing to convert */
        yd = pcm.x; nout = nin;
    } else {
        const long long n64 = out_frames(nin, fo_rate, fi);
        if (n64 > LONG_MAX) { lxio_free(&pcm); fprintf(stderr, TOOL_NAME ": the output would be too long for this build\n"); return 1; }
        /* edge extrapolation: P input frames at each end (see edge_frames); the output of the file starts Po frames
         * into the output of the extended signal. The reader has usually asked for P already and left room. */
        const long Pr = room.P != -2 && room.fi == fi && room.ch == ch && extend ? room.P : edge_frames(fi, fo_rate, profile, ch);
        if (Pr < 0) {
            lxio_free(&pcm);
            fprintf(stderr, TOOL_NAME ": cannot create a resampler for %ld -> %ld Hz, profile %s%s\n", fi, fo_rate,
                    profile_name(profile), is64(profile) ? " (needs the double build)" : "");
            return 1;
        }
        nout = (long)n64;
        const long P = extend && nin > 0 ? Pr : 0;
        Po = (long)((long long)P * fo_rate / fi);
        const long nine = nin + 2 * P;
        const long long ne64 = out_frames(nine, fo_rate, fi);
        const int in_place = P && pcm.pad >= (size_t)P;
        double *xe = P ? extend_edges(pcm.x, nin, ch, P, in_place) : pcm.x;
        long got = -2;
        if (xe && ne64 <= LONG_MAX) {
            const long noute = (long)ne64;
            if (is64(profile)) {                 /* any output format: the 64-bit result is converted when written */
                yd = malloc(sizeof(double) * (size_t)ch * (size_t)(noute > 0 ? noute : 1));
                got = yd ? lxsrc_offline_f64_f64_ch(fi, fo_rate, profile, ch, xe, nine, yd, threads) : -2;

            } else {
                lxsrc_cfg cfg;
                lxsrc_profile_cfg(profile, fi, fo_rate, &cfg);
                yf = malloc(sizeof(float) * (size_t)ch * (size_t)(noute > 0 ? noute : 1));
                got = yf ? lxsrc_offline_f64_ch(fi, fo_rate, profile == LXSRC_PROFILE_DEFAULT ? NULL : &cfg, ch, xe, nine, yf, threads) : -2;

            }
            if (got == noute) got = nout;
        }
        if (xe && xe != pcm.x && !in_place) free(xe);
        lxio_free(&pcm);
        if (got != nout) {
            free(yf); free(yd);
            fprintf(stderr, TOOL_NAME ": %s\n", got == -2 ? "out of memory" : "conversion failed");
            return 1;
        }
    }
    const double t2 = now();

    /* write */
    uint8_t head[128];
    uint64_t data_bytes;
    const size_t hn = wav_header(head, bits, (unsigned)ch, (uint32_t)fo_rate, (uint64_t)nout, &data_bytes);
    ok = fwrite(head, 1, hn, fo) == hn;
    sample_fmt sf = { bits, dither, 0x12345678U, 0 };
    const size_t skip = (size_t)ch * (size_t)Po;              /* the output of the extrapolated head */
    ok = ok && write_samples(fo, &sf, yf ? yf + skip : NULL, yd ? yd + skip : NULL, (size_t)nout * (size_t)ch);
    if (ok && (data_bytes & 1)) ok = fputc(0, fo) != EOF;    /* pad byte of an odd data chunk */
    if (!to_stdout) ok = (fclose(fo) == 0) && ok; else ok = (fflush(fo) == 0) && ok;
    if (fo_rate == fi) lxio_free(&pcm); else { free(yf); free(yd); }
    if (!ok) { fprintf(stderr, TOOL_NAME ": %s: write error\n", out); return 1; }
    const double t3 = now();
    if (!quiet) {
        const char *bn = bits == OUT_F32 ? "float32" : bits == OUT_F64 ? "float64" : bits == 16 ? "16 bit" : bits == 24 ? "24 bit" : "32 bit";
        fprintf(stderr, TOOL_NAME ": %s: %s %ld Hz %s %d bit%s, %.2f s -> %ld Hz, profile %s, WAV %s%s%s\n",
                in, pcm.format, fi, ch == 1 ? "mono" : "stereo", pcm.bits, pcm.is_float ? " float" : "", (double)nin / fi,
                fo_rate, fo_rate == fi ? "- (copied, same rate)" : profile_name(profile), bn,
                bits == 16 ? (dither ? ", dither" : ", no dither") : "", data_bytes + hn > 0xFFFFFFFFULL ? ", RF64" : "");
        fprintf(stderr, TOOL_NAME ": read %.2f s, convert %.2f s (%d threads), write %.2f s\n", t1 - t0, t2 - t1, threads, t3 - t2);
        if (sf.clipped) fprintf(stderr, TOOL_NAME ": %llu samples clipped\n", sf.clipped);
    }
    return 0;
}

int main(int argc, char **argv)
{
#if defined(_WIN32)
    /* arguments as UTF-8, so that file names outside the code page work */
    int wargc = 0;
    LPWSTR *wargv = CommandLineToArgvW(GetCommandLineW(), &wargc);
    if (wargv) {
        char **u = calloc((size_t)wargc + 1, sizeof *u);
        for (int i = 0; u && i < wargc; i++) {
            const int n = WideCharToMultiByte(CP_UTF8, 0, wargv[i], -1, NULL, 0, NULL, NULL);
            u[i] = malloc(n > 0 ? (size_t)n : 1);
            if (!u[i] || !WideCharToMultiByte(CP_UTF8, 0, wargv[i], -1, u[i], n, NULL, NULL)) { u = NULL; break; }
        }
        LocalFree(wargv);
        if (u) { argc = wargc; argv = u; }
    }
#endif
    return run(argc, argv);
}
