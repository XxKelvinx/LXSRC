/* SPDX-License-Identifier: MIT */
/* lxio_fuzz - damaged and truncated files against the readers of the lxsrc tool (tools/lxio_*.c).
 *
 *   lxio_fuzz [-c CUTS] [-m MUTATIONS] [-s SEED] < file
 *
 * Reads one good file from stdin and decodes, in this process, (1) the file cut off after every length up to 1024
 * bytes and after CUTS more lengths spread over the whole file, (2) MUTATIONS copies with 1 to 8 bytes overwritten
 * (half of them in the first 4 KiB, where the headers are). Every copy is placed so that it ends directly in front
 * of a page the process may not read, so a read past the end crashes instead of going unnoticed. Prints the number
 * of cases, how many decoded and how many were refused; exit code 0 unless the good file itself fails. A crash
 * ends the process with a non-zero code the calling script reports. */
#include "lxio.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <fcntl.h>
#include <io.h>
#else
#include <sys/mman.h>
#include <unistd.h>
#endif

static size_t page_size(void)
{
#if defined(_WIN32)
    SYSTEM_INFO si; GetSystemInfo(&si); return si.dwPageSize;
#else
    return (size_t)sysconf(_SC_PAGESIZE);
#endif
}

/* n readable bytes followed by one page without access; returns the start of the n bytes */
typedef struct { unsigned char *base; size_t len; } guarded;
static unsigned char *guard_alloc(guarded *g, size_t n)
{
    const size_t ps = page_size(), body = (n + ps - 1) / ps * ps;
    g->len = body + ps;
#if defined(_WIN32)
    g->base = VirtualAlloc(NULL, g->len, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
    if (!g->base) return NULL;
    DWORD old;
    VirtualProtect(g->base + body, ps, PAGE_NOACCESS, &old);
#else
    void *p = mmap(NULL, g->len, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (p == MAP_FAILED) return NULL;
    g->base = p;
    mprotect(g->base + body, ps, PROT_NONE);
#endif
    return g->base + body - n;
}
static void guard_free(guarded *g)
{
#if defined(_WIN32)
    VirtualFree(g->base, 0, MEM_RELEASE);
#else
    munmap(g->base, g->len);
#endif
}

static long ok_count = 0, refused = 0;
/* every other decode asks for room around the audio (as the tool does for its edge extrapolation); the room is
 * written below, so a reader that gives less than it reports damages the heap */
static size_t some_room(const struct lxio_pcm *pcm, void *user) { (void)user; return 5 + pcm->rate % 11; }
static void try_decode(const unsigned char *src, size_t n)
{
    guarded g;
    unsigned char *p = guard_alloc(&g, n > 0 ? n : 1);
    if (!p) { fprintf(stderr, "lxio_fuzz: out of memory\n"); exit(3); }
    p += (n > 0 ? 0 : 1);
    if (n) memcpy(p, src, n);
    lxio_pcm pcm;
    memset(&pcm, 0, sizeof pcm);
    static unsigned flip = 0;
    if (++flip & 1) pcm.room = some_room;
    if (lxio_decode(p, n, &pcm) == 0) {
        ok_count++;
        const size_t room = pcm.pad * (size_t)pcm.channels, count = pcm.frames * (size_t)pcm.channels;
        if (pcm.room && pcm.pad != some_room(&pcm, NULL)) { fprintf(stderr, "lxio_fuzz: room %u not given\n", (unsigned)pcm.pad); exit(4); }
        if (room) { memset(pcm.x - room, 0x55, room * sizeof(double)); memset(pcm.x + count, 0x55, room * sizeof(double)); }
        double acc = 0;                                 /* touch the samples */
        for (size_t i = 0; i < pcm.frames * (size_t)pcm.channels; i++) acc += pcm.x[i];
        if (acc != acc) ok_count += 0;
        lxio_free(&pcm);
    } else {
        refused++;
    }
    guard_free(&g);
}

int main(int argc, char **argv)
{
    long cuts = 200, muts = 1000; unsigned seed = 1;
    for (int i = 1; i + 1 < argc; i += 2) {
        if (!strcmp(argv[i], "-c")) cuts = atol(argv[i + 1]);
        else if (!strcmp(argv[i], "-m")) muts = atol(argv[i + 1]);
        else if (!strcmp(argv[i], "-s")) seed = (unsigned)atol(argv[i + 1]);
    }
#if defined(_WIN32)
    _setmode(_fileno(stdin), _O_BINARY);
#endif
    size_t cap = 1 << 20, n = 0, got;
    unsigned char *d = malloc(cap);
    while (d && (got = fread(d + n, 1, cap - n, stdin)) > 0) {
        n += got;
        if (n == cap) { unsigned char *q = realloc(d, cap * 2); if (!q) { free(d); d = NULL; break; } d = q; cap *= 2; }
    }
    if (!d) return 3;
    lxio_pcm pcm;
    memset(&pcm, 0, sizeof pcm);
    if (lxio_decode(d, n, &pcm) != 0) { fprintf(stderr, "lxio_fuzz: the good file fails: %s\n", pcm.err); return 2; }
    lxio_free(&pcm);
    long cases = 0;
    for (size_t k = 0; k < n && k <= 1024; k++, cases++) try_decode(d, k);
    for (long c = 1; c <= cuts; c++, cases++) try_decode(d, (size_t)((double)n * (double)c / (double)(cuts + 1)));
    unsigned char *m = malloc(n);
    unsigned r = seed * 2654435761u + 1;
    for (long t = 0; m && t < muts; t++, cases++) {
        memcpy(m, d, n);
        r = r * 1664525u + 1013904223u;
        const int count = 1 + (int)((r >> 24) % 8);
        for (int k = 0; k < count; k++) {
            r = r * 1664525u + 1013904223u;
            const size_t lim = (t & 1) && n > 4096 ? 4096 : n;
            const size_t at = (size_t)(((unsigned long long)r * 0x9E3779B97F4A7C15ULL >> 20) % lim);
            r = r * 1664525u + 1013904223u;
            m[at] = (unsigned char)(r >> 24);
        }
        try_decode(m, n);
    }
    free(m); free(d);
    printf("cases %ld decoded %ld refused %ld\n", cases, ok_count, refused);
    return 0;
}
