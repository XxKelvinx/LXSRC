/* SPDX-License-Identifier: MIT */
/* lxfft - plan creation. The stages themselves are in lx_kernels.h (one copy per CPU path). */
#include "lxsrc.h"
#include "lxfft.h"
#include <stdlib.h>
#include <math.h>
#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

static int next_factor(size_t n)
{
    static const int pref[] = { 4, 2, 3, 5, 7 };
    for (int i = 0; i < 5; i++) if (n % pref[i] == 0) return pref[i];
    for (size_t f = 11; f * f <= n; f += 2) if (n % f == 0) return (int)f;
    return (int)n;
}

/* e^{sign 2 pi i k / n} */
static void unit(size_t k, size_t n, int sign, lxfft_real *out)
{
#ifdef LXSRC_LIBM_TABLES
    const double a = sign * 2.0 * M_PI * (double)(k % n) / (double)n;   /* LXSRC 1.0 */
    out[0] = (lxfft_real)cos(a); out[1] = (lxfft_real)sin(a);
#else
    double c, s;
    lx_sincos_frac(k, n, &c, &s);
    out[0] = (lxfft_real)c; out[1] = (lxfft_real)(sign * s);
#endif
}

lxfft *lxfft_create(size_t n, int sign, int cpu)
{
    lxfft *P = calloc(1, sizeof *P);
    if (!P) return NULL;
    P->n = n; P->sign = sign; P->k = lx_kernels_for(cpu);
    size_t len = n, s = 1;
    while (len > 1) {
        if (P->ns == LXFFT_MAXST) { lxfft_destroy(P); return NULL; }
        lxfft_stage *S = &P->st[P->ns++];
        const int p = next_factor(len);
        S->p = p; S->n = len; S->s = s; S->m = len / p;
        S->tw = malloc(sizeof(lxfft_real) * 2 * S->m * p);           /* W_n^{q t}, index q p + t */
        S->wp = malloc(sizeof(lxfft_real) * 2 * p * p);              /* W_p^{j t}, generic radix */
        if (!S->tw || !S->wp) { lxfft_destroy(P); return NULL; }
        for (size_t q = 0; q < S->m; q++)
            for (int t = 0; t < p; t++) unit((q * (size_t)t) % len, len, sign, S->tw + 2 * (q * p + t));
        for (int j = 0; j < p; j++)
            for (int t = 0; t < p; t++) unit((size_t)((j * t) % p), (size_t)p, sign, S->wp + 2 * (j * p + t));
        if (p == 4 && s == 1) {                                       /* t-major copy for the SIMD first stage */
            S->twt = malloc(sizeof(lxfft_real) * 2 * 3 * S->m);
            if (!S->twt) { lxfft_destroy(P); return NULL; }
            for (int t = 1; t < 4; t++)
                for (size_t q = 0; q < S->m; q++) {
                    S->twt[2 * ((t - 1) * S->m + q)] = S->tw[2 * (q * 4 + t)];
                    S->twt[2 * ((t - 1) * S->m + q) + 1] = S->tw[2 * (q * 4 + t) + 1];
                }
        }
        len /= p; s *= p;
    }
    return P;
}

void lxfft_destroy(lxfft *P)
{
    if (!P) return;
    for (int i = 0; i < P->ns; i++) { free(P->st[i].tw); free(P->st[i].wp); free(P->st[i].twt); }
    free(P);
}

void lxfft_exec(const lxfft *P, lxfft_real *x, lxfft_real *work) { P->k->fft(P, x, work); }
