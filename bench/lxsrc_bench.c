/* SPDX-License-Identifier: MIT */
/* lxsrc_bench - speed and consistency check on a raw file or a synthetic signal.
 *
 *   lxsrc_bench [options] fs_in fs_out
 *     -i FILE     raw float32 input at fs_in, stereo interleaved or mono with -n 1 (default: synthetic signal)
 *     -s SEC      length of the synthetic signal in seconds (default 60)
 *     -o FILE     write the offline output as raw stereo float32, float64 with -m max64/fatality (default: nothing)
 *     -t N        threads for the multi-thread run (default 2)
 *     -r N        repetitions, the best time counts (default 5)
 *     -m MODE     default | short | max | max64 | fatality (the last two 64-bit in and out: the input is widened to double first,
 *                 the time counts the double-in/double-out call only)
 *     -c PATH     force a CPU path: generic | sse2 | avx2 | neon
 *     -n CH       channels: 2 (default) or 1 (mono: the left channel of the synthetic signal)
 *     -q          one line of output (for scripts)
 *
 * Reports times realtime for offline with 1 thread, offline with N threads and streaming with random chunk
 * sizes, and whether all three give the same bits. */
#include "lxsrc.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
static double now(void)
{
    LARGE_INTEGER f, c; QueryPerformanceFrequency(&f); QueryPerformanceCounter(&c);
    return (double)c.QuadPart / (double)f.QuadPart;
}
#else
#include <time.h>
static double now(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec + 1e-9 * t.tv_nsec; }
#endif

static unsigned long long fnv(const void *p, size_t n)
{
    const unsigned char *b = p; unsigned long long h = 1469598103934665603ULL;
    for (size_t i = 0; i < n; i++) { h ^= b[i]; h *= 1099511628211ULL; }
    return h;
}

/* Synthetic test signal: a few tones plus low-level noise, no libm needed for reproducibility. */
static void synth(float *x, long n, long fs)
{
    unsigned int r = 12345u;
    double s1 = 0, c1 = 1, s2 = 0, c2 = 1;
    const double a1 = 2 * 3.14159265358979323846 * 997.0 / fs, a2 = 2 * 3.14159265358979323846 * 6113.0 / fs;
    const double d1s = sin(a1), d1c = cos(a1), d2s = sin(a2), d2c = cos(a2);
    for (long i = 0; i < n; i++) {
        r = r * 1664525u + 1013904223u; double nz = ((double)(r >> 8) / 16777216.0 - 0.5) * 0.02;
        x[2 * i] = (float)(0.4 * s1 + 0.2 * s2 + nz);
        x[2 * i + 1] = (float)(0.3 * s2 - 0.25 * s1 + nz);
        double t = s1 * d1c + c1 * d1s; c1 = c1 * d1c - s1 * d1s; s1 = t;
        t = s2 * d2c + c2 * d2s; c2 = c2 * d2c - s2 * d2s; s2 = t;
    }
}

int main(int argc, char **argv)
{
    const char *in = NULL, *out = NULL, *mode = "default", *cpu = NULL;
    double sec = 60; int threads = 2, reps = 5, quiet = 0, ai = 1, ch = 2;
    while (ai < argc && argv[ai][0] == '-' && argv[ai][1]) {
        char o = argv[ai][1];
        if (o == 'q') { quiet = 1; ai++; continue; }
        if (ai + 1 >= argc) break;
        const char *v = argv[ai + 1];
        if (o == 'i') in = v; else if (o == 'o') out = v; else if (o == 's') sec = atof(v);
        else if (o == 't') threads = atoi(v); else if (o == 'r') reps = atoi(v); else if (o == 'm') mode = v;
        else if (o == 'c') cpu = v; else if (o == 'n') ch = atoi(v);
        ai += 2;
    }
    if (argc - ai < 2) { fprintf(stderr, "usage: lxsrc_bench [-i in.f32] [-s sec] [-o out.f32] [-t threads] [-r reps] [-m default|short|max|max64|fatality] [-c cpu] [-n 1|2] [-q] fs_in fs_out\n"); return 2; }
    if (ch != 1 && ch != 2) { fprintf(stderr, "-n: 1 or 2 channels\n"); return 2; }
    long fi = atol(argv[ai]), fo = atol(argv[ai + 1]);
    lxsrc_cfg c; memset(&c, 0, sizeof c);
    double fnq = 0.5 * (double)(fi < fo ? fi : fo);
    if (!strcmp(mode, "short")) { c.passband_hz = fnq - 1050 < 21000 ? fnq - 1050 : 21000; c.core_out = 1024; }
    else if (!strcmp(mode, "max")) c.passband_hz = fnq - 40;
#ifdef LXSRC_HAVE_CPU_API
    if (cpu && lxsrc_set_cpu_by_name(cpu) != 0) { fprintf(stderr, "CPU path '%s' not available here\n", cpu); return 3; }
    const char *pathname = lxsrc_cpu_name(lxsrc_cpu_active());
#else
    (void)cpu; const char *pathname = "legacy";
#endif
    float *x; long n;
    if (in) {
        FILE *f = fopen(in, "rb"); if (!f) { perror(in); return 2; }
        fseek(f, 0, SEEK_END); n = ftell(f) / (4 * ch); fseek(f, 0, SEEK_SET);
        x = malloc(4 * (size_t)ch * (size_t)n); if (fread(x, 4 * (size_t)ch, (size_t)n, f) != (size_t)n) return 2; fclose(f);
    } else {
        n = (long)(sec * fi); x = malloc(8 * (size_t)n); synth(x, n, fi);
        if (ch == 1) for (long i = 0; i < n; i++) x[i] = x[2 * i];
    }
    const char *chname = ch == 1 ? "mono" : "stereo";
    long cap = (long)((long long)n * fo / fi) + 4 * 1048576;
#ifdef LXSRC_HAVE_F64_API
    if (!strcmp(mode, "max64") || !strcmp(mode, "fatality")) {     /* 64-bit in and out */
        const int prof = !strcmp(mode, "fatality") ? LXSRC_PROFILE_FATALITY : LXSRC_PROFILE_MAX64;
        double *xd = malloc(sizeof(double) * (size_t)ch * (size_t)n);
        for (long i = 0; i < ch * n; i++) xd[i] = x[i];
        double *d1 = calloc(2 * (size_t)cap, 8), *d2 = calloc(2 * (size_t)cap, 8), *d3 = calloc(2 * (size_t)cap, 8);
        double b1 = 1e30, b2 = 1e30, b3 = 1e30; long m = 0, got = 0, lat = 0;
        for (int r = 0; r < reps; r++) {
            double t0 = now(); m = lxsrc_offline_f64_f64_ch(fi, fo, prof, ch, xd, n, d1, 1); double t1 = now();
            lxsrc_offline_f64_f64_ch(fi, fo, prof, ch, xd, n, d2, threads); double t2 = now();
            if (m < 0) { fprintf(stderr, "max64 profile not available in this build\n"); return 3; }
            if (t1 - t0 < b1) b1 = t1 - t0;
            if (t2 - t1 < b2) b2 = t2 - t1;
        }
        for (int r = 0; r < (reps < 3 ? reps : 3); r++) {
            lxsrc *s = lxsrc_create_profile_ch(fi, fo, prof, ch);
            double *tmp = malloc(sizeof(double) * 2 * (size_t)lxsrc_max_out(s, 4800));
            long i = 0; unsigned int rr = 1; got = 0;
            double t3 = now();
            while (i < n) {
                rr = rr * 1103515245u + 12345u; long k = 1 + (long)((rr >> 8) % 4800u); if (k > n - i) k = n - i;
                long g = lxsrc_push_f64_f64(s, xd + ch * i, k, tmp); memcpy(d3 + ch * got, tmp, 8 * (size_t)ch * (size_t)g); got += g; i += k;
            }
            double *tail = malloc(sizeof(double) * 2 * (size_t)lxsrc_max_out(s, 0));
            long g = lxsrc_flush_f64(s, tail); memcpy(d3 + ch * got, tail, 8 * (size_t)ch * (size_t)g); got += g;
            double t4 = now();
            if (t4 - t3 < b3) b3 = t4 - t3;
            lat = lxsrc_latency_in(s);
            free(tmp); free(tail); lxsrc_destroy(s);
        }
        double dur = (double)n / fi;
        const size_t fb = 8 * (size_t)ch;
        int same2 = got == m && !memcmp(d1, d2, fb * (size_t)m), same3 = got == m && !memcmp(d1, d3, fb * (size_t)m);
        unsigned long long h = fnv(d1, fb * (size_t)m);
        if (quiet)
            printf("%s %ld %ld %s %s 1T=%.1f %dT=%.1f stream=%.1f lat_ms=%.1f same=%d%d out=%ld hash=%016llx\n", pathname, fi, fo, mode,
                   chname, dur / b1, threads, dur / b2, dur / b3, 1e3 * lat / fi, same2, same3, m, h);
        else
            printf("path %s | %ld -> %ld Hz, mode %s (64-bit in and out), %s, %.1f s input\n"
                   "offline 1 thread: %.1fx realtime (%.2f ns per output frame)\n"
                   "offline %d threads: %.1fx realtime\n"
                   "streaming (random chunks): %.1fx realtime, latency %.1f ms\n"
                   "output %ld frames (stream %ld), bit-identical offline/%dT: %s, offline/stream: %s, hash %016llx\n",
                   pathname, fi, fo, mode, chname, dur, dur / b1, 1e9 * b1 / (double)m, threads, dur / b2, dur / b3, 1e3 * lat / fi,
                   m, got, threads, same2 ? "yes" : "NO", same3 ? "yes" : "NO", h);
        if (out) { FILE *g = fopen(out, "wb"); fwrite(d1, fb, (size_t)m, g); fclose(g); }
        free(x); free(xd); free(d1); free(d2); free(d3);
        return same2 && same3 ? 0 : 1;
    }
#endif
    float *y1 = calloc(2 * (size_t)cap, 4), *y2 = calloc(2 * (size_t)cap, 4), *y3 = calloc(2 * (size_t)cap, 4);
    double b1 = 1e30, b2 = 1e30, b3 = 1e30; long m = 0, got = 0, lat = 0;
    for (int r = 0; r < reps; r++) {
        double t0 = now(); m = lxsrc_offline_ch(fi, fo, &c, ch, x, n, y1, 1); double t1 = now();
        lxsrc_offline_ch(fi, fo, &c, ch, x, n, y2, threads); double t2 = now();
        if (t1 - t0 < b1) b1 = t1 - t0;
        if (t2 - t1 < b2) b2 = t2 - t1;
    }
    for (int r = 0; r < (reps < 3 ? reps : 3); r++) {
        lxsrc *s = lxsrc_create_ch(fi, fo, &c, ch);
        float *tmp = malloc(sizeof(float) * 2 * (size_t)lxsrc_max_out(s, 4800));
        long i = 0; unsigned int rr = 1; got = 0;
        double t3 = now();
        while (i < n) {
            rr = rr * 1103515245u + 12345u; long k = 1 + (long)((rr >> 8) % 4800u); if (k > n - i) k = n - i;
            long g = lxsrc_push(s, x + ch * i, k, tmp); memcpy(y3 + ch * got, tmp, 4 * (size_t)ch * (size_t)g); got += g; i += k;
        }
        float *tail = malloc(sizeof(float) * 2 * (size_t)lxsrc_max_out(s, 0));
        long g = lxsrc_flush(s, tail); memcpy(y3 + ch * got, tail, 4 * (size_t)ch * (size_t)g); got += g;
        double t4 = now();
        if (t4 - t3 < b3) b3 = t4 - t3;
        lat = lxsrc_latency_in(s);
        free(tmp); free(tail); lxsrc_destroy(s);
    }
    double dur = (double)n / fi;
    const size_t fb = 4 * (size_t)ch;
    int same2 = got == m && !memcmp(y1, y2, fb * (size_t)m), same3 = got == m && !memcmp(y1, y3, fb * (size_t)m);
    unsigned long long h = fnv(y1, fb * (size_t)m);
    if (quiet)
        printf("%s %ld %ld %s %s 1T=%.1f %dT=%.1f stream=%.1f lat_ms=%.1f same=%d%d out=%ld hash=%016llx\n", pathname, fi, fo, mode,
               chname, dur / b1, threads, dur / b2, dur / b3, 1e3 * lat / fi, same2, same3, m, h);
    else
        printf("path %s | %ld -> %ld Hz, mode %s, %s, %.1f s input\n"
               "offline 1 thread: %.1fx realtime (%.2f ns per output frame)\n"
               "offline %d threads: %.1fx realtime\n"
               "streaming (random chunks): %.1fx realtime, latency %.1f ms\n"
               "output %ld frames (stream %ld), bit-identical offline/%dT: %s, offline/stream: %s, hash %016llx\n",
               pathname, fi, fo, mode, chname, dur, dur / b1, 1e9 * b1 / (double)m, threads, dur / b2, dur / b3, 1e3 * lat / fi,
               m, got, threads, same2 ? "yes" : "NO", same3 ? "yes" : "NO", h);
    if (out) { FILE *g = fopen(out, "wb"); fwrite(y1, fb, (size_t)m, g); fclose(g); }
    free(x); free(y1); free(y2); free(y3);
    return same2 && same3 ? 0 : 1;
}
