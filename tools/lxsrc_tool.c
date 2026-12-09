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
#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <shellapi.h>
#include <fcntl.h>
#include <io.h>
#else
#include <unistd.h>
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

/* The whole input in memory (file or stdin). */
static int read_all(const char *name, uint8_t **data, size_t *size)
{
    const int is_stdin = !strcmp(name, "-");
    FILE *f = is_stdin ? stdin : open_utf8(name, "rb");
    if (!f) return -1;
#if defined(_WIN32)
    if (is_stdin) _setmode(_fileno(stdin), _O_BINARY);
#endif
    size_t cap = (size_t)1 << 20, n = 0;
    uint8_t *buf = malloc(cap);
    if (!buf) { if (!is_stdin) fclose(f); return -2; }
    for (;;) {
        if (n == cap) {
            if (cap > ((size_t)-1) / 2) { free(buf); if (!is_stdin) fclose(f); return -2; }
            uint8_t *p = realloc(buf, cap * 2);
            if (!p) { free(buf); if (!is_stdin) fclose(f); return -2; }
            buf = p; cap *= 2;
        }
        const size_t got = fread(buf + n, 1, cap - n, f);
        n += got;
        if (got == 0) break;
    }
    const int err = ferror(f);
    if (!is_stdin) fclose(f);
    if (err) { free(buf); return -1; }
    *data = buf; *size = n;
    return 0;
}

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
 * reflection coefficients stay below 1 in magnitude, so the prediction cannot grow. An end that is digital silence
 * is continued with silence, as before. --no-extend switches this off. */
#define EXT_ORDER 32
#define EXT_FIT 16384

static void burg(const double *x, long n, int m, double *a, double *f, double *b)   /* a[0..m], a[0] = 1 */
{
    for (int i = 0; i <= m; i++) a[i] = i == 0;
    for (long i = 0; i < n; i++) f[i] = b[i] = x[i];
    for (int k = 0; k < m; k++) {
        double num = 0.0, den = 0.0;
        for (long i = k + 1; i < n; i++) { num += f[i] * b[i - 1]; den += f[i] * f[i] + b[i - 1] * b[i - 1]; }
        if (!(den > 0.0)) break;
        const double mu = -2.0 * num / den;
        for (int i = 0; i <= (k + 1) / 2; i++) {
            const double lo = a[i], hi = a[k + 1 - i];
            a[i] = lo + mu * hi;
            if (i != k + 1 - i) a[k + 1 - i] = hi + mu * lo;
        }
        for (long i = n - 1; i >= k + 1; i--) { const double t = f[i]; f[i] = t + mu * b[i - 1]; b[i] = b[i - 1] + mu * t; }
    }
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
    double a[EXT_ORDER + 1];
    burg(h + n - fit, fit, m, a, work, work + fit);
    for (long t = 0; t < P; t++) {
        double s = 0.0;
        for (int k = 1; k <= m; k++) { const long j = t - k; s -= a[k] * (j >= 0 ? e[j] : h[n + j]); }
        e[t] = s;
    }
    const long half = P / 2;
    for (long t = half; t < P; t++) {                         /* raised-cosine fade over the outer half */
        const double r = (double)(t - half + 1) / (double)(P - half + 1);
        e[t] *= 0.5 + 0.5 * cos(3.14159265358979323846 * r);
    }
}

/* x (n frames, ch channels) -> xe with P extrapolated frames before and after; NULL if out of memory */
static double *extend_edges(const double *x, long n, int ch, long P)
{
    const long ne = n + 2 * P;
    double *xe = malloc(sizeof(double) * (size_t)ch * (size_t)ne);
    const long fit = n < EXT_FIT ? n : EXT_FIT;
    double *h = malloc(sizeof(double) * (size_t)(fit > 0 ? fit : 1)), *e = malloc(sizeof(double) * (size_t)(P > 0 ? P : 1));
    double *work = malloc(sizeof(double) * 2 * (size_t)(fit > 0 ? fit : 1));
    if (!xe || !h || !e || !work) { free(xe); free(h); free(e); free(work); return NULL; }
    memcpy(xe + (size_t)ch * P, x, sizeof(double) * (size_t)ch * (size_t)n);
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
    uint8_t *bytes = NULL; size_t nbytes = 0;
    const int rr = read_all(in, &bytes, &nbytes);
    if (rr != 0) { fprintf(stderr, TOOL_NAME ": %s: %s\n", in, rr == -2 ? "out of memory" : "cannot read the file"); return 1; }
    lxio_pcm pcm;
    memset(&pcm, 0, sizeof pcm);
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
        uint8_t *buf = malloc(8 * 65536);
        const size_t total = pcm.frames * (size_t)ch;
        for (size_t i = 0; buf && ok && i < total; i += 65536) {
            const size_t k = total - i < 65536 ? total - i : 65536;
            const size_t nb = convert(&sf, NULL, pcm.x + i, k, buf);
            ok = fwrite(buf, 1, nb, fo) == nb;
        }
        ok = ok && buf;
        free(buf);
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
    long nout;
    if (fo_rate == fi) {                                /* same rate: nothing to convert */
        yd = pcm.x; nout = nin;
    } else {
        const long long n64 = (long long)nin * fo_rate / fi;
        if (n64 > LONG_MAX) { lxio_free(&pcm); fprintf(stderr, TOOL_NAME ": the output would be too long for this build\n"); return 1; }
        lxsrc *probe = lxsrc_create_profile_ch(fi, fo_rate, profile, ch);
        if (!probe) {
            lxio_free(&pcm);
            fprintf(stderr, TOOL_NAME ": cannot create a resampler for %ld -> %ld Hz, profile %s%s\n", fi, fo_rate,
                    profile_name(profile), is64(profile) ? " (needs the double build)" : "");
            return 1;
        }
        long guard = 0;
        lxsrc_dimensions(probe, NULL, &guard, NULL);
        lxsrc_destroy(probe);
        nout = (long)n64;
        /* edge extrapolation: P input frames at each end, a multiple of the input step of the rate ratio, so the
         * output of the extended signal contains the output of the file exactly, Po frames in */
        long ga = fi, gb = fo_rate;
        while (gb) { const long gt = ga % gb; ga = gb; gb = gt; }
        const long qs = fi / ga, P = extend && nin > 0 ? (guard + qs - 1) / qs * qs : 0;
        const long Po = (long)((long long)P * fo_rate / fi);
        const long nine = nin + 2 * P;
        const long long ne64 = (long long)nine * fo_rate / fi;
        double *xe = P ? extend_edges(pcm.x, nin, ch, P) : pcm.x;
        long got = -2;
        if (xe && ne64 <= LONG_MAX) {
            const long noute = (long)ne64;
            if (is64(profile)) {                 /* any output format: the 64-bit result is converted when written */
                yd = malloc(sizeof(double) * (size_t)ch * (size_t)(noute > 0 ? noute : 1));
                got = yd ? lxsrc_offline_f64_f64_ch(fi, fo_rate, profile, ch, xe, nine, yd, threads) : -2;
                if (got == noute && Po) memmove(yd, yd + (size_t)ch * Po, sizeof(double) * (size_t)ch * (size_t)nout);
            } else {
                lxsrc_cfg cfg;
                lxsrc_profile_cfg(profile, fi, fo_rate, &cfg);
                yf = malloc(sizeof(float) * (size_t)ch * (size_t)(noute > 0 ? noute : 1));
                got = yf ? lxsrc_offline_f64_ch(fi, fo_rate, profile == LXSRC_PROFILE_DEFAULT ? NULL : &cfg, ch, xe, nine, yf, threads) : -2;
                if (got == noute && Po) memmove(yf, yf + (size_t)ch * Po, sizeof(float) * (size_t)ch * (size_t)nout);
            }
            if (got == noute) got = nout;
        }
        if (xe && xe != pcm.x) free(xe);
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
    uint8_t *buf = malloc(8 * 65536);
    const size_t total = (size_t)nout * (size_t)ch;
    for (size_t i = 0; buf && ok && i < total; i += 65536) {
        const size_t k = total - i < 65536 ? total - i : 65536;
        const size_t nb = convert(&sf, yf ? yf + i : NULL, yd ? yd + i : NULL, k, buf);
        ok = fwrite(buf, 1, nb, fo) == nb;
    }
    if (ok && (data_bytes & 1)) ok = fputc(0, fo) != EOF;    /* pad byte of an odd data chunk */
    ok = ok && buf;
    free(buf);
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
