/* SPDX-License-Identifier: MIT */
/* LXSRC self test. Needs no input files; all signals are synthetic.
 *
 * Checks
 *   1. output length: offline and streaming give floor(N_in * fs_out / fs_in) frames
 *   2. streaming (random chunk sizes, also single frames) == offline == multi-thread == hand-split ranges, bitwise
 *   3. every CPU path this machine has gives the same bits as the generic C path
 *   4. golden hashes: the output bits match the reference values recorded for this precision, so builds on other
 *      compilers, operating systems and CPUs can be compared (prints the hashes with -v)
 *   5. accuracy against the exact band-limited reference: tones inside the passband, output compared with the
 *      analytic tones at the output rate (SNR), and tones above the output Nyquist (alias rejection)
 *   6. 64-bit input (1.2): float32 values passed as double give the bits of the float32 API; real double input
 *      checked like 2-4 (golden hashes of its float32 output)
 *   7. profile "max 64 bit" (double build): 64-bit in and out, checks 1-5 with its own golden hashes and an
 *      accuracy floor of 180 dB; the other profiles refuse 64-bit output
 *
 * Exit code 0 = all passed. Options: -v (verbose, print hashes), -q (quick: skip the accuracy part). */
#include "lxsrc.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

static int fails = 0, verbose = 0;
#define CHECK(cond, ...) do { if (!(cond)) { fails++; printf("FAIL: "); printf(__VA_ARGS__); printf("\n"); } } while (0)

static unsigned long long fnv(const void *p, size_t n, unsigned long long h)
{
    const unsigned char *b = p;
    for (size_t i = 0; i < n; i++) { h ^= b[i]; h *= 1099511628211ULL; }
    return h;
}

/* Deterministic test signal from integer noise and a one-pole filter: only +, * on exact inputs -> the same
 * float bits on every IEEE platform. */
static void noise_signal(float *x, long n, unsigned seed)
{
    unsigned r = seed; double a = 0, b = 0;
    for (long i = 0; i < n; i++) {
        r = r * 1664525u + 1013904223u; const double u = (double)(int)(r >> 9) / 8388608.0 - 0.5;
        r = r * 1664525u + 1013904223u; const double v = (double)(int)(r >> 9) / 8388608.0 - 0.5;
        a = 0.96875 * a + 0.0625 * u;                       /* low-pass part */
        b = 0.5 * b + 0.25 * v;
        x[2 * i] = (float)(a + 0.25 * u);
        x[2 * i + 1] = (float)(0.75 * a - b);
    }
}

/* The same generator kept in double: values that float32 cannot hold (real 64-bit input). */
static void noise_signal_d(double *x, long n, unsigned seed)
{
    unsigned r = seed; double a = 0, b = 0;
    for (long i = 0; i < n; i++) {
        r = r * 1664525u + 1013904223u; const double u = (double)(int)(r >> 9) / 8388608.0 - 0.5;
        r = r * 1664525u + 1013904223u; const double v = (double)(int)(r >> 9) / 8388608.0 - 0.5;
        a = 0.96875 * a + 0.0625 * u;
        b = 0.5 * b + 0.25 * v;
        x[2 * i] = a + 0.25 * u + v * (1.0 / 1048576.0);       /* low bits beyond float32 */
        x[2 * i + 1] = 0.75 * a - b;
    }
}

typedef struct { long fi, fo; int mode; } pair;   /* mode 0 default, 1 short, 2 max, 3 max64 */
static const char *mode_name[] = { "default", "short", "max", "max64" };

static lxsrc_cfg mkcfg(long fi, long fo, int mode)
{
    lxsrc_cfg c; memset(&c, 0, sizeof c);
    const double fn = 0.5 * (double)(fi < fo ? fi : fo);
    if (mode == 1) { c.passband_hz = fn - 1050 < 21000 ? fn - 1050 : 21000; c.core_out = 1024; }
    if (mode == 2) c.passband_hz = fn - 40;
    lxsrc_cfg p;                                   /* the library's profile table must give the same values */
    if (mode <= 2 && (lxsrc_profile_cfg(mode, fi, fo, &p) != 0 || memcmp(&p, &c, sizeof c) != 0)) {
        fails++; printf("FAIL: lxsrc_profile_cfg(%d) differs from the documented values\n", mode);
    }
    return c;
}

/* Streaming with pseudo-random chunk sizes (1 .. maxchunk frames). */
static long stream(long fi, long fo, const lxsrc_cfg *c, const float *x, long n, float *y, long maxchunk, unsigned seed)
{
    lxsrc *s = lxsrc_create(fi, fo, c);
    if (!s) return -1;
    float *tmp = malloc(sizeof(float) * 2 * (size_t)lxsrc_max_out(s, maxchunk));
    long i = 0, got = 0; unsigned r = seed;
    while (i < n) {
        r = r * 1103515245u + 12345u;
        long k = 1 + (long)((r >> 8) % (unsigned)maxchunk);
        if ((r >> 4) % 7 == 0) k = 1;
        if (k > n - i) k = n - i;
        const long g = lxsrc_push(s, x + 2 * i, k, tmp);
        memcpy(y + 2 * got, tmp, sizeof(float) * 2 * (size_t)g); got += g; i += k;
    }
    float *tail = malloc(sizeof(float) * 2 * (size_t)lxsrc_max_out(s, 0));
    const long g = lxsrc_flush(s, tail);
    memcpy(y + 2 * got, tail, sizeof(float) * 2 * (size_t)g); got += g;
    free(tmp); free(tail); lxsrc_destroy(s);
    return got;
}

static const pair cases[] = {
    { 44100, 48000, 0 }, { 48000, 44100, 0 }, { 48000, 96000, 0 }, { 96000, 48000, 0 }, { 88200, 48000, 0 },
    { 8000, 48000, 0 }, { 192000, 48000, 0 }, { 48000, 44000, 0 }, { 44100, 32000, 0 }, { 22050, 48000, 0 },
    { 44100, 48000, 1 }, { 48000, 44100, 1 }, { 44100, 48000, 2 }, { 96000, 44100, 2 },
};
#define NCASES ((int)(sizeof cases / sizeof cases[0]))

/* Reference hashes of the output bits per case (x86-64 GCC, generic path). Same values expected everywhere. */
#ifdef LXSRC_F32
static const unsigned long long golden[NCASES] = {
#include "golden_f32.inc"
};
#else
static const unsigned long long golden[NCASES] = {
#include "golden_f64.inc"
};
#endif

static void test_consistency(void)
{
    const int paths[] = { LXSRC_CPU_GENERIC, LXSRC_CPU_SSE2, LXSRC_CPU_AVX2, LXSRC_CPU_NEON };
    int golden_ok = 0, golden_known = 0;
    for (int ci = 0; ci < NCASES; ci++) {
        const pair P = cases[ci];
        const lxsrc_cfg c = mkcfg(P.fi, P.fo, P.mode);
        const long n = P.fi * 3 + 12345;                       /* ~3 s, odd length */
        float *x = malloc(sizeof(float) * 2 * (size_t)n);
        noise_signal(x, n, 7u + (unsigned)ci);
        const long expect = (long)((long long)n * P.fo / P.fi);
        const size_t cap = 2 * (size_t)expect + 64;
        float *ref = calloc(cap, sizeof(float)), *y = calloc(cap, sizeof(float));
        unsigned long long h0 = 0;
        lxsrc_set_cpu(LXSRC_CPU_GENERIC);
        long m = lxsrc_offline(P.fi, P.fo, &c, x, n, ref, 1);
        CHECK(m == expect, "%ld->%ld %s: offline length %ld, expected %ld", P.fi, P.fo, mode_name[P.mode], m, expect);
        h0 = fnv(ref, sizeof(float) * 2 * (size_t)expect, 1469598103934665603ULL);
        for (int pi = 1; pi < 4; pi++) {                         /* 3. CPU paths */
            if (!lxsrc_cpu_supported(paths[pi])) continue;
            lxsrc_set_cpu(paths[pi]);
            memset(y, 0, cap * sizeof(float));
            m = lxsrc_offline(P.fi, P.fo, &c, x, n, y, 1);
            CHECK(m == expect && !memcmp(ref, y, sizeof(float) * 2 * (size_t)expect),
                  "%ld->%ld %s: path %s differs from generic", P.fi, P.fo, mode_name[P.mode], lxsrc_cpu_name(paths[pi]));
        }
        lxsrc_set_cpu(LXSRC_CPU_AUTO);
        /* 2. streaming, threads, hand-split ranges (on the automatically chosen path) */
        memset(y, 0, cap * sizeof(float));
        m = stream(P.fi, P.fo, &c, x, n, y, 3000, 99u + (unsigned)ci);
        CHECK(m == expect && !memcmp(ref, y, sizeof(float) * 2 * (size_t)expect),
              "%ld->%ld %s: streaming differs (len %ld)", P.fi, P.fo, mode_name[P.mode], m);
        memset(y, 0, cap * sizeof(float));
        m = lxsrc_offline(P.fi, P.fo, &c, x, n, y, 3);
        CHECK(m == expect && !memcmp(ref, y, sizeof(float) * 2 * (size_t)expect),
              "%ld->%ld %s: 3 threads differ", P.fi, P.fo, mode_name[P.mode]);
        {
            lxsrc *s = lxsrc_create(P.fi, P.fo, &c);
            const long nb = lxsrc_offline_blocks(s, n);
            memset(y, 0, cap * sizeof(float));
            const long cut1 = nb / 3, cut2 = nb - 1 > cut1 ? nb - 1 : cut1;
            lxsrc_offline_range(s, x, n, y, cut2, nb);           /* out of order on purpose */
            lxsrc_offline_range(s, x, n, y, 0, cut1);
            lxsrc_offline_range(s, x, n, y, cut1, cut2);
            CHECK(lxsrc_offline_frames(s, n) == expect && !memcmp(ref, y, sizeof(float) * 2 * (size_t)expect),
                  "%ld->%ld %s: offline_range split differs", P.fi, P.fo, mode_name[P.mode]);
            lxsrc_destroy(s);
        }
        if (golden[ci]) {
            golden_known++;
            if (golden[ci] == h0) golden_ok++;
            else {
#ifdef LXSRC_FAST_BUILD   /* -ffast-math build: different bits are expected, only reported */
                printf("note: %ld->%ld %s: hash %016llx differs from the IEEE reference (fast build)\n", P.fi, P.fo, mode_name[P.mode], h0);
#else
                fails++; printf("FAIL: %ld->%ld %s: hash %016llx, reference %016llx\n", P.fi, P.fo, mode_name[P.mode], h0, golden[ci]);
#endif
            }
        }
        if (verbose) printf("  0x%016llxULL, /* %ld -> %ld %s */\n", h0, P.fi, P.fo, mode_name[P.mode]);
        free(x); free(ref); free(y);
    }
    printf("consistency: %d cases, paths compared:", NCASES);
    for (int pi = 0; pi < 4; pi++) if (lxsrc_cpu_supported(paths[pi])) printf(" %s", lxsrc_cpu_name(paths[pi]));
    printf("; golden hashes %d/%d match\n", golden_ok, golden_known);
}

/* 5. accuracy against analytic tones */
static void test_accuracy(void)
{
    static const pair acc[] = {
        { 44100, 48000, 0 }, { 48000, 44100, 0 }, { 48000, 96000, 0 }, { 96000, 48000, 0 }, { 88200, 48000, 0 },
        { 8000, 48000, 0 }, { 192000, 48000, 0 }, { 48000, 44000, 0 }, { 44100, 48000, 1 }, { 44100, 48000, 2 },
    };
#ifdef LXSRC_F32
    const double min_snr = 125.0;
#else
    const double min_snr = 140.0;
#endif
    for (int ci = 0; ci < (int)(sizeof acc / sizeof acc[0]); ci++) {
        const pair P = acc[ci];
        const lxsrc_cfg c = mkcfg(P.fi, P.fo, P.mode);
        const double fn = 0.5 * (double)(P.fi < P.fo ? P.fi : P.fo);
        const double fp = c.passband_hz > 0 ? c.passband_hz : fn - 250;
        const double rel[6] = { 0.0123, 0.137, 0.3101, 0.4719, 0.8311, 0.9917 };
        const double amp[6] = { 0.2, 0.15, 0.12, 0.1, 0.1, 0.08 };
        const long n = P.fi * 4;
        float *x = malloc(sizeof(float) * 2 * (size_t)n);
        const long nout = (long)((long long)n * P.fo / P.fi);
        float *y = malloc(sizeof(float) * 2 * (size_t)nout);
        /* passband tones: L gets all six, R gets them with other phases */
        for (long i = 0; i < n; i++) {
            double l = 0, r = 0;
            for (int t = 0; t < 6; t++) {
                const double ph = 2 * M_PI * rel[t] * fp * (double)i / P.fi;
                l += amp[t] * sin(ph + 0.3 * t); r += amp[t] * cos(ph + 0.7 * t);
            }
            x[2 * i] = (float)l; x[2 * i + 1] = (float)r;
        }
        lxsrc_offline(P.fi, P.fo, &c, x, n, y, 1);
        double es = 0, ee = 0;
        const long skip = P.fo / 4;                           /* edges: the signal starts and stops abruptly */
        for (long i = skip; i < nout - skip; i++) {
            double l = 0, r = 0;
            for (int t = 0; t < 6; t++) {
                const double ph = 2 * M_PI * rel[t] * fp * (double)i / P.fo;
                l += amp[t] * sin(ph + 0.3 * t); r += amp[t] * cos(ph + 0.7 * t);
            }
            es += l * l + r * r;
            ee += (y[2 * i] - l) * (y[2 * i] - l) + (y[2 * i + 1] - r) * (y[2 * i + 1] - r);
        }
        const double snr = 10 * log10(es / ee);
        /* alias rejection: when downsampling, tones between the output Nyquist and the input Nyquist must vanish */
        double alias_db = -999;
        if (P.fo < P.fi) {
            const double fo2 = 0.5 * P.fo, fi2 = 0.5 * P.fi;
            const double fa[3] = { fo2 + 0.05 * (fi2 - fo2) + 3, fo2 + 0.5 * (fi2 - fo2), fo2 + 0.95 * (fi2 - fo2) };
            for (long i = 0; i < n; i++) {
                double l = 0;
                for (int t = 0; t < 3; t++) l += 0.25 * sin(2 * M_PI * fa[t] * (double)i / P.fi + t);
                x[2 * i] = x[2 * i + 1] = (float)l;
            }
            lxsrc_offline(P.fi, P.fo, &c, x, n, y, 1);
            double e = 0; const double ein = 3 * 0.25 * 0.25 / 2;
            for (long i = skip; i < nout - skip; i++) e += 0.5 * ((double)y[2 * i] * y[2 * i] + (double)y[2 * i + 1] * y[2 * i + 1]);
            e /= (double)(nout - 2 * skip);
            alias_db = 10 * log10(e / ein + 1e-30);
        }
        printf("accuracy %6ld -> %6ld %-7s: passband SNR %6.1f dB (tones up to %.0f Hz)", P.fi, P.fo, mode_name[P.mode], snr, rel[5] * fp);
        if (P.fo < P.fi) printf(", alias residue %6.1f dB", alias_db);
        printf("\n");
        CHECK(snr >= min_snr, "%ld->%ld %s: SNR %.1f dB below %.0f dB", P.fi, P.fo, mode_name[P.mode], snr, min_snr);
        if (P.fo < P.fi) CHECK(alias_db <= -min_snr, "%ld->%ld: alias residue %.1f dB", P.fi, P.fo, alias_db);
        free(x); free(y);
    }
}

/* ------------------------------------------------------------------ 6. 64-bit input, float32 output */
typedef long (*push_d_fn)(lxsrc *, const double *, long, void *);
static long push_d2f(lxsrc *s, const double *x, long n, void *y) { return lxsrc_push_f64(s, x, n, (float *)y); }
static long flush_f(lxsrc *s, void *y) { return lxsrc_flush(s, (float *)y); }
#ifndef LXSRC_F32
static long push_d2d(lxsrc *s, const double *x, long n, void *y) { return lxsrc_push_f64_f64(s, x, n, (double *)y); }
static long flush_d(lxsrc *s, void *y) { return lxsrc_flush_f64(s, (double *)y); }
#endif

/* Streaming with 64-bit input and pseudo-random chunk sizes; output element size es (4 or 8 bytes). */
static long stream_d(lxsrc *s, push_d_fn push, long (*flush)(lxsrc *, void *), size_t es, const double *x, long n,
                     void *y, long maxchunk, unsigned seed)
{
    char *tmp = malloc(es * 2 * (size_t)lxsrc_max_out(s, maxchunk)), *tail = malloc(es * 2 * (size_t)lxsrc_max_out(s, 0));
    long i = 0, got = 0; unsigned r = seed;
    while (i < n) {
        r = r * 1103515245u + 12345u;
        long k = 1 + (long)((r >> 8) % (unsigned)maxchunk);
        if ((r >> 4) % 7 == 0) k = 1;
        if (k > n - i) k = n - i;
        const long g = push(s, x + 2 * i, k, tmp);
        if (g < 0) { got = -1; break; }
        memcpy((char *)y + es * 2 * (size_t)got, tmp, es * 2 * (size_t)g); got += g; i += k;
    }
    if (got >= 0) {
        const long g = flush(s, tail);
        if (g < 0) got = -1;
        else { memcpy((char *)y + es * 2 * (size_t)got, tail, es * 2 * (size_t)g); got += g; }
    }
    free(tmp); free(tail);
    return got;
}

static const pair cases_in64[] = { { 44100, 48000, 0 }, { 48000, 44100, 1 }, { 96000, 44100, 2 } };
#define NIN64 ((int)(sizeof cases_in64 / sizeof cases_in64[0]))
#ifdef LXSRC_F32
static const unsigned long long golden_in64[NIN64] = {
#include "golden_in64_f32.inc"
};
#else
static const unsigned long long golden_in64[NIN64] = {
#include "golden_in64_f64.inc"
};
#endif

static void test_input64(void)
{
    int golden_ok = 0;
    for (int ci = 0; ci < NIN64; ci++) {
        const pair P = cases_in64[ci];
        const lxsrc_cfg c = mkcfg(P.fi, P.fo, P.mode);
        const long n = P.fi * 2 + 777;
        const long expect = (long)((long long)n * P.fo / P.fi);
        const size_t cap = 2 * (size_t)expect + 64;
        float *xf = malloc(sizeof(float) * 2 * (size_t)n);
        double *xd = malloc(sizeof(double) * 2 * (size_t)n);
        float *ref = calloc(cap, sizeof(float)), *y = calloc(cap, sizeof(float));
        /* (a) float32 values passed as double: the bits of the float32 API, offline and streaming */
        noise_signal(xf, n, 31u + (unsigned)ci);
        for (long i = 0; i < 2 * n; i++) xd[i] = xf[i];
        long m = lxsrc_offline(P.fi, P.fo, &c, xf, n, ref, 1);
        long m2 = lxsrc_offline_f64(P.fi, P.fo, &c, xd, n, y, 2);
        CHECK(m == expect && m2 == expect && !memcmp(ref, y, sizeof(float) * 2 * (size_t)expect),
              "%ld->%ld %s: double input of float values differs from the float32 API", P.fi, P.fo, mode_name[P.mode]);
        {
            lxsrc *s = lxsrc_create(P.fi, P.fo, &c);
            memset(y, 0, cap * sizeof(float));
            m2 = stream_d(s, push_d2f, flush_f, sizeof(float), xd, n, y, 2500, 5u + (unsigned)ci);
            CHECK(m2 == expect && !memcmp(ref, y, sizeof(float) * 2 * (size_t)expect),
                  "%ld->%ld %s: lxsrc_push_f64 of float values differs from lxsrc_offline", P.fi, P.fo, mode_name[P.mode]);
            lxsrc_destroy(s);
        }
        /* (b) real double input: paths, streaming, threads, ranges; golden hash of the float32 output */
        noise_signal_d(xd, n, 77u + (unsigned)ci);
        lxsrc_set_cpu(LXSRC_CPU_GENERIC);
        m = lxsrc_offline_f64(P.fi, P.fo, &c, xd, n, ref, 1);
        CHECK(m == expect, "%ld->%ld %s: f64 offline length %ld", P.fi, P.fo, mode_name[P.mode], m);
        const unsigned long long h0 = fnv(ref, sizeof(float) * 2 * (size_t)expect, 1469598103934665603ULL);
        const int paths[] = { LXSRC_CPU_SSE2, LXSRC_CPU_AVX2, LXSRC_CPU_NEON };
        for (int pi = 0; pi < 3; pi++) {
            if (!lxsrc_cpu_supported(paths[pi])) continue;
            lxsrc_set_cpu(paths[pi]); memset(y, 0, cap * sizeof(float));
            m = lxsrc_offline_f64(P.fi, P.fo, &c, xd, n, y, 1);
            CHECK(m == expect && !memcmp(ref, y, sizeof(float) * 2 * (size_t)expect),
                  "%ld->%ld %s: f64 input, path %s differs from generic", P.fi, P.fo, mode_name[P.mode], lxsrc_cpu_name(paths[pi]));
        }
        lxsrc_set_cpu(LXSRC_CPU_AUTO);
        {
            lxsrc *s = lxsrc_create(P.fi, P.fo, &c);
            memset(y, 0, cap * sizeof(float));
            m = stream_d(s, push_d2f, flush_f, sizeof(float), xd, n, y, 3000, 11u + (unsigned)ci);
            CHECK(m == expect && !memcmp(ref, y, sizeof(float) * 2 * (size_t)expect),
                  "%ld->%ld %s: f64 streaming differs", P.fi, P.fo, mode_name[P.mode]);
            const long nb = lxsrc_offline_blocks(s, n);
            memset(y, 0, cap * sizeof(float));
            lxsrc_offline_range_f64(s, xd, n, y, nb / 2, nb);
            lxsrc_offline_range_f64(s, xd, n, y, 0, nb / 2);
            CHECK(!memcmp(ref, y, sizeof(float) * 2 * (size_t)expect), "%ld->%ld %s: f64 range split differs", P.fi, P.fo, mode_name[P.mode]);
            lxsrc_destroy(s);
        }
        memset(y, 0, cap * sizeof(float));
        m = lxsrc_offline_f64(P.fi, P.fo, &c, xd, n, y, 3);
        CHECK(m == expect && !memcmp(ref, y, sizeof(float) * 2 * (size_t)expect), "%ld->%ld %s: f64 input, 3 threads differ", P.fi, P.fo, mode_name[P.mode]);
        if (golden_in64[ci] == h0) golden_ok++;
        else {
#ifdef LXSRC_FAST_BUILD
            printf("note: %ld->%ld %s f64 input: hash %016llx differs from the IEEE reference (fast build)\n", P.fi, P.fo, mode_name[P.mode], h0);
#else
            fails++; printf("FAIL: %ld->%ld %s f64 input: hash %016llx, reference %016llx\n", P.fi, P.fo, mode_name[P.mode], h0, golden_in64[ci]);
#endif
        }
        if (verbose) printf("  0x%016llxULL, /* %ld -> %ld %s, f64 input */\n", h0, P.fi, P.fo, mode_name[P.mode]);
        free(xf); free(xd); free(ref); free(y);
    }
    printf("64-bit input: %d cases (float values bit-identical to the float32 API); golden hashes %d/%d match\n", NIN64, golden_ok, NIN64);
}

/* ------------------------------------------------------------------ 7. profile "max 64 bit" */
#ifndef LXSRC_F32
static const pair cases_max64[] = {
    { 44100, 48000, 3 }, { 48000, 44100, 3 }, { 96000, 44100, 3 }, { 44100, 96000, 3 }, { 192000, 48000, 3 }, { 8000, 48000, 3 },
};
#define NMAX64 ((int)(sizeof cases_max64 / sizeof cases_max64[0]))
static const unsigned long long golden_max64[NMAX64] = {
#include "golden_max64.inc"
};

static void test_max64(int quick)
{
    const int paths[] = { LXSRC_CPU_GENERIC, LXSRC_CPU_SSE2, LXSRC_CPU_AVX2, LXSRC_CPU_NEON };
    int golden_ok = 0;
    for (int ci = 0; ci < NMAX64; ci++) {
        const pair P = cases_max64[ci];
        const long n = P.fi * 3 + 4321;
        const long expect = (long)((long long)n * P.fo / P.fi);
        const size_t cap = 2 * (size_t)expect + 64;
        double *x = malloc(sizeof(double) * 2 * (size_t)n);
        double *ref = calloc(cap, sizeof(double)), *y = calloc(cap, sizeof(double));
        noise_signal_d(x, n, 101u + (unsigned)ci);
        lxsrc_set_cpu(LXSRC_CPU_GENERIC);
        long m = lxsrc_offline_f64_f64(P.fi, P.fo, LXSRC_PROFILE_MAX64, x, n, ref, 1);
        CHECK(m == expect, "%ld->%ld max64: offline length %ld, expected %ld", P.fi, P.fo, m, expect);
        const unsigned long long h0 = fnv(ref, sizeof(double) * 2 * (size_t)expect, 1469598103934665603ULL);
        for (int pi = 1; pi < 4; pi++) {
            if (!lxsrc_cpu_supported(paths[pi])) continue;
            lxsrc_set_cpu(paths[pi]); memset(y, 0, cap * sizeof(double));
            m = lxsrc_offline_f64_f64(P.fi, P.fo, LXSRC_PROFILE_MAX64, x, n, y, 1);
            CHECK(m == expect && !memcmp(ref, y, sizeof(double) * 2 * (size_t)expect),
                  "%ld->%ld max64: path %s differs from generic", P.fi, P.fo, lxsrc_cpu_name(paths[pi]));
        }
        lxsrc_set_cpu(LXSRC_CPU_AUTO);
        lxsrc *s = lxsrc_create_profile(P.fi, P.fo, LXSRC_PROFILE_MAX64);
        CHECK(s && lxsrc_profile_of(s) == LXSRC_PROFILE_MAX64, "max64: lxsrc_create_profile failed");
        if (s) {
            memset(y, 0, cap * sizeof(double));
            m = stream_d(s, push_d2d, flush_d, sizeof(double), x, n, y, 5000, 202u + (unsigned)ci);
            CHECK(m == expect && !memcmp(ref, y, sizeof(double) * 2 * (size_t)expect), "%ld->%ld max64: streaming differs (len %ld)", P.fi, P.fo, m);
            lxsrc_destroy(s);
            s = lxsrc_create_profile(P.fi, P.fo, LXSRC_PROFILE_MAX64);
            memset(y, 0, cap * sizeof(double));
            m = stream_d(s, push_d2d, flush_d, sizeof(double), x, n, y, 1, 0);          /* single frames */
            CHECK(m == expect && !memcmp(ref, y, sizeof(double) * 2 * (size_t)expect), "%ld->%ld max64: single-frame streaming differs", P.fi, P.fo);
            const long nb = lxsrc_offline_blocks(s, n), cut = nb / 3;
            memset(y, 0, cap * sizeof(double));
            CHECK(lxsrc_offline_range_f64_f64(s, x, n, y, cut, nb) == 0 && lxsrc_offline_range_f64_f64(s, x, n, y, 0, cut) == 0
                  && !memcmp(ref, y, sizeof(double) * 2 * (size_t)expect), "%ld->%ld max64: range split differs", P.fi, P.fo);
            lxsrc_destroy(s);
        }
        memset(y, 0, cap * sizeof(double));
        m = lxsrc_offline_f64_f64(P.fi, P.fo, LXSRC_PROFILE_MAX64, x, n, y, 3);
        CHECK(m == expect && !memcmp(ref, y, sizeof(double) * 2 * (size_t)expect), "%ld->%ld max64: 3 threads differ", P.fi, P.fo);
        if (golden_max64[ci] == h0) golden_ok++;
        else {
#ifdef LXSRC_FAST_BUILD
            printf("note: %ld->%ld max64: hash %016llx differs from the IEEE reference (fast build)\n", P.fi, P.fo, h0);
#else
            fails++; printf("FAIL: %ld->%ld max64: hash %016llx, reference %016llx\n", P.fi, P.fo, h0, golden_max64[ci]);
#endif
        }
        if (verbose) printf("  0x%016llxULL, /* %ld -> %ld max64 */\n", h0, P.fi, P.fo);
        free(x); free(ref); free(y);
    }
    printf("max64: %d cases, 64-bit in and out, paths compared:", NMAX64);
    for (int pi = 0; pi < 4; pi++) if (lxsrc_cpu_supported(paths[pi])) printf(" %s", lxsrc_cpu_name(paths[pi]));
    printf("; streaming (random chunks and single frames), threads and ranges bit-identical; golden hashes %d/%d match\n", golden_ok, NMAX64);
    if (quick) return;

    /* accuracy: the tone test of 5. with 64-bit input and output, compared in double */
    static const pair acc[] = { { 44100, 48000, 3 }, { 48000, 44100, 3 }, { 96000, 44100, 3 }, { 48000, 96000, 3 }, { 192000, 48000, 3 } };
    const double min_snr = 180.0;
    for (int ci = 0; ci < (int)(sizeof acc / sizeof acc[0]); ci++) {
        const pair P = acc[ci];
        lxsrc_cfg c; lxsrc_profile_cfg(LXSRC_PROFILE_MAX64, P.fi, P.fo, &c);
        const double fp = c.passband_hz;
        const double rel[6] = { 0.0123, 0.137, 0.3101, 0.4719, 0.8311, 0.9917 };
        const double amp[6] = { 0.2, 0.15, 0.12, 0.1, 0.1, 0.08 };
        const long n = P.fi * 4;
        double *x = malloc(sizeof(double) * 2 * (size_t)n);
        const long nout = (long)((long long)n * P.fo / P.fi);
        double *y = malloc(sizeof(double) * 2 * (size_t)nout);
        for (long i = 0; i < n; i++) {
            double l = 0, r = 0;
            for (int t = 0; t < 6; t++) {
                const double ph = 2 * M_PI * rel[t] * fp * (double)i / P.fi;
                l += amp[t] * sin(ph + 0.3 * t); r += amp[t] * cos(ph + 0.7 * t);
            }
            x[2 * i] = l; x[2 * i + 1] = r;
        }
        lxsrc_offline_f64_f64(P.fi, P.fo, LXSRC_PROFILE_MAX64, x, n, y, 2);
        double es = 0, ee = 0;
        const long skip = P.fo;                               /* 1 s: the guard of this profile is 400 ms */
        for (long i = skip; i < nout - skip; i++) {
            double l = 0, r = 0;
            for (int t = 0; t < 6; t++) {
                const double ph = 2 * M_PI * rel[t] * fp * (double)i / P.fo;
                l += amp[t] * sin(ph + 0.3 * t); r += amp[t] * cos(ph + 0.7 * t);
            }
            es += l * l + r * r;
            ee += (y[2 * i] - l) * (y[2 * i] - l) + (y[2 * i + 1] - r) * (y[2 * i + 1] - r);
        }
        const double snr = 10 * log10(es / (ee + 1e-300));
        double alias_db = -999;
        if (P.fo < P.fi) {
            const double fo2 = 0.5 * P.fo, fi2 = 0.5 * P.fi;
            const double fa[3] = { fo2 + 0.05 * (fi2 - fo2) + 3, fo2 + 0.5 * (fi2 - fo2), fo2 + 0.95 * (fi2 - fo2) };
            for (long i = 0; i < n; i++) {
                double l = 0;
                for (int t = 0; t < 3; t++) l += 0.25 * sin(2 * M_PI * fa[t] * (double)i / P.fi + t);
                x[2 * i] = x[2 * i + 1] = l;
            }
            lxsrc_offline_f64_f64(P.fi, P.fo, LXSRC_PROFILE_MAX64, x, n, y, 2);
            double e = 0; const double ein = 3 * 0.25 * 0.25 / 2;
            for (long i = skip; i < nout - skip; i++) e += 0.5 * (y[2 * i] * y[2 * i] + y[2 * i + 1] * y[2 * i + 1]);
            e /= (double)(nout - 2 * skip);
            alias_db = 10 * log10(e / ein + 1e-300);
        }
        printf("accuracy %6ld -> %6ld max64  : passband SNR %6.1f dB (tones up to %.0f Hz)", P.fi, P.fo, snr, rel[5] * fp);
        if (P.fo < P.fi) printf(", alias residue %6.1f dB", alias_db);
        printf("\n");
        CHECK(snr >= min_snr, "%ld->%ld max64: SNR %.1f dB below %.0f dB", P.fi, P.fo, snr, min_snr);
        if (P.fo < P.fi) CHECK(alias_db <= -min_snr, "%ld->%ld max64: alias residue %.1f dB", P.fi, P.fo, alias_db);
        free(x); free(y);
    }
}
#endif

static void test_api(void)
{
    CHECK(lxsrc_create(0, 48000, NULL) == NULL, "fs_in = 0 accepted");
    CHECK(lxsrc_create(44100, -1, NULL) == NULL, "fs_out < 0 accepted");
    lxsrc_cfg c; memset(&c, 0, sizeof c); c.passband_hz = 30000;
    CHECK(lxsrc_create(44100, 48000, &c) == NULL, "passband above Nyquist accepted");
    lxsrc_destroy(NULL);
    lxsrc *s = lxsrc_create(44100, 48000, NULL);
    long w, g, k; lxsrc_dimensions(s, &w, &g, &k);
    CHECK(w > 2 * g && k > 0 && lxsrc_latency_in(s) == w - g, "dimensions inconsistent");
    float out[2 * 4] = { 0 };
    CHECK(lxsrc_flush(s, out) == 0, "flush of an empty stream gives output");
    lxsrc_destroy(s);
    /* 1.2: profiles and the 64-bit output rule */
    s = lxsrc_create(44100, 48000, NULL);
    double dx[2 * 64] = { 0 };
    double *dy = malloc(sizeof(double) * 2 * 2000000);      /* room for lxsrc_max_out() of every instance below */
    float *fy = malloc(sizeof(float) * 2 * 2000000);
    CHECK(lxsrc_profile_of(s) == LXSRC_PROFILE_DEFAULT, "profile of lxsrc_create(NULL) is not DEFAULT");
    CHECK(lxsrc_push_f64_f64(s, dx, 64, dy) == -1, "64-bit output accepted without the max64 profile");
    CHECK(lxsrc_flush_f64(s, dy) == -1, "lxsrc_flush_f64 accepted without the max64 profile");
    CHECK(lxsrc_offline_range_f64_f64(s, dx, 64, dy, 0, 1) == -1, "range 64-bit output accepted without the max64 profile");
    CHECK(lxsrc_push_f64(s, dx, 64, fy) == 0 && lxsrc_flush(s, fy) == (long)(64LL * 48000 / 44100), "f64 in / f32 out failed");
    lxsrc_destroy(s);
    lxsrc_cfg cc; memset(&cc, 0, sizeof cc); cc.passband_hz = 20000;
    s = lxsrc_create(44100, 48000, &cc);
    CHECK(lxsrc_profile_of(s) == LXSRC_PROFILE_CUSTOM && lxsrc_push_f64_f64(s, dx, 64, dy) == -1, "custom cfg allows 64-bit output");
    lxsrc_destroy(s);
    for (int p = LXSRC_PROFILE_DEFAULT; p <= LXSRC_PROFILE_MAX; p++) {
        s = lxsrc_create_profile(48000, 44100, p);
        CHECK(s && lxsrc_profile_of(s) == p && lxsrc_push_f64_f64(s, dx, 64, dy) == -1, "profile %d allows 64-bit output", p);
        lxsrc_destroy(s);
        CHECK(lxsrc_offline_f64_f64(48000, 44100, p, dx, 64, dy, 1) == -1, "lxsrc_offline_f64_f64 accepted profile %d", p);
    }
    CHECK(lxsrc_create_profile(48000, 44100, 99) == NULL, "unknown profile accepted");
    CHECK(lxsrc_profile_cfg(99, 48000, 44100, &cc) == -1, "unknown profile cfg accepted");
#ifdef LXSRC_F32
    CHECK(lxsrc_create_profile(48000, 44100, LXSRC_PROFILE_MAX64) == NULL, "max64 profile in a float32 build");
    CHECK(lxsrc_offline_f64_f64(48000, 44100, LXSRC_PROFILE_MAX64, dx, 64, dy, 1) == -1, "max64 offline in a float32 build");
#else
    s = lxsrc_create_profile(48000, 44100, LXSRC_PROFILE_MAX64);
    CHECK(s && lxsrc_push_f64_f64(s, dx, 64, dy) == 0 && lxsrc_flush_f64(s, dy) == (long)(64LL * 44100 / 48000),
          "max64 profile refuses 64-bit output");
    CHECK(!s || lxsrc_max_out(s, 0) <= 2000000, "max64 block larger than the test buffer");
    lxsrc_destroy(s);
#endif
    free(dy); free(fy);
    CHECK(lxsrc_set_cpu(99) == -1, "unknown path accepted");
    CHECK(lxsrc_set_cpu_by_name("generic") == 0 && lxsrc_cpu_active() == LXSRC_CPU_GENERIC, "forcing generic failed");
    lxsrc_set_cpu(LXSRC_CPU_AUTO);
}

int main(int argc, char **argv)
{
    int quick = 0;
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "-v")) verbose = 1;
        if (!strcmp(argv[i], "-q")) quick = 1;
    }
    printf("%s; automatic path: %s\n", lxsrc_build_info(), lxsrc_cpu_name(lxsrc_cpu_active()));
    test_api();
    test_consistency();
    test_input64();
#ifndef LXSRC_F32
    test_max64(quick);
#else
    printf("max64: not available in a float32 build (checked: lxsrc_create_profile returns NULL)\n");
#endif
    if (!quick) test_accuracy();
    printf(fails ? "SELFTEST FAILED (%d)\n" : "SELFTEST PASSED\n", fails);
    return fails ? 1 : 0;
}
