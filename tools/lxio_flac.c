/* SPDX-License-Identifier: MIT */
/* FLAC decoder (RFC 9639): every subframe type, all stereo decorrelations, wasted bits, both Rice codings with
 * escape partitions, 4 to 32 bits per sample, fixed and variable block size. The header CRC-8 and the CRC-16 of
 * every frame are checked, so a damaged file is refused instead of converted. C port of the decoder of LX-VOXEL
 * (src/io/flac_decoder.cpp); errors leave through longjmp instead of exceptions, samples are kept in 64 bits. */
#include "lxio.h"
#include <setjmp.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#if defined(_MSC_VER) && !defined(__clang__)
#include <intrin.h>
#endif

typedef struct {
    jmp_buf jb;
    lxio_pcm *pcm;
    int64_t *work;           /* channels * 65536 samples */
    double *out;
    size_t n, cap;           /* values in out */
    size_t front;            /* values of room before the audio (pcm->room) */
} flac_ctx;

static void bad(flac_ctx *c, const char *what)
{
    snprintf(c->pcm->err, sizeof c->pcm->err, "FLAC input: %s", what);
    longjmp(c->jb, 1);
}

static uint8_t crc8_tab[256];
static uint16_t crc16_tab[8][256];     /* slicing by 8: [t][i] = CRC of byte i followed by t zero bytes */
static int crc_ready;

static void crc_init(void)
{
    if (crc_ready) return;
    for (unsigned i = 0; i < 256; i++) {
        unsigned a = i;
        for (int k = 0; k < 8; k++) a = (a & 0x80U) ? ((a << 1) ^ 0x07U) : (a << 1);
        crc8_tab[i] = (uint8_t)a;
        unsigned b = i << 8;
        for (int k = 0; k < 8; k++) b = (b & 0x8000U) ? ((b << 1) ^ 0x8005U) : (b << 1);
        crc16_tab[0][i] = (uint16_t)b;
    }
    for (int t = 1; t < 8; t++)
        for (unsigned i = 0; i < 256; i++) {
            const unsigned x = crc16_tab[t - 1][i];
            crc16_tab[t][i] = (uint16_t)((x << 8) ^ crc16_tab[0][x >> 8]);
        }
    crc_ready = 1;
}

static uint8_t crc8(const uint8_t *p, size_t n)
{
    uint8_t c = 0;
    while (n--) c = crc8_tab[c ^ *p++];
    return c;
}

static uint16_t crc16(const uint8_t *p, size_t n)
{
    unsigned c = 0;
    while (n >= 8) {
        c ^= ((unsigned)p[0] << 8) | p[1];
        c = (unsigned)crc16_tab[7][c >> 8] ^ crc16_tab[6][c & 0xFFU] ^ crc16_tab[5][p[2]] ^ crc16_tab[4][p[3]]
          ^ crc16_tab[3][p[4]] ^ crc16_tab[2][p[5]] ^ crc16_tab[1][p[6]] ^ crc16_tab[0][p[7]];
        p += 8; n -= 8;
    }
    while (n--) c = ((c << 8) & 0xFFFFU) ^ crc16_tab[0][((c >> 8) ^ *p++) & 0xFFU];
    return (uint16_t)c;
}

static int clz64(uint64_t v)          /* v != 0 */
{
#if defined(__GNUC__) || defined(__clang__)
    return __builtin_clzll(v);
#elif defined(_MSC_VER) && (defined(_M_X64) || defined(_M_ARM64))
    unsigned long i;
    _BitScanReverse64(&i, v);
    return 63 - (int)i;
#else
    int n = 0;
    while (!(v & 0x8000000000000000ULL)) { v <<= 1; n++; }
    return n;
#endif
}

static uint64_t load_be64(const uint8_t *p)
{
    return ((uint64_t)p[0] << 56) | ((uint64_t)p[1] << 48) | ((uint64_t)p[2] << 40) | ((uint64_t)p[3] << 32)
         | ((uint64_t)p[4] << 24) | ((uint64_t)p[5] << 16) | ((uint64_t)p[6] << 8) | (uint64_t)p[7];
}

/* MSB-first bit reader. `left` bits at the top of `buf` are valid; whatever lies below them is either zero or a
 * copy of the bits that the next refill puts there, so a refill may OR over it. */
typedef struct {
    const uint8_t *p, *end;
    uint64_t buf;
    int left;
    unsigned over;           /* zero bytes taken from behind the end */
    flac_ctx *c;
} bits;

static void br_refill(bits *b)
{
    if (b->end - b->p >= 8) {
        b->buf |= load_be64(b->p) >> b->left;
        b->p += (63 - b->left) >> 3;
        b->left |= 56;
    } else {
        while (b->left <= 56) {
            uint64_t byte = 0;
            if (b->p < b->end) byte = *b->p++;
            else if (++b->over > 64) bad(b->c, "file ends inside a frame");
            b->buf |= byte << (56 - b->left);
            b->left += 8;
        }
    }
}

static uint32_t br_read(bits *b, int n)       /* 0..32 bits */
{
    if (n == 0) return 0;
    if (b->left < n) br_refill(b);
    const uint32_t v = (uint32_t)(b->buf >> (64 - n));
    b->buf <<= n; b->left -= n;
    return v;
}

static int64_t br_read_signed(bits *b, int n)  /* 1..33 bits, two's complement */
{
    uint64_t v;
    if (n > 32) { v = (uint64_t)br_read(b, n - 32) << 32; v |= br_read(b, 32); }
    else v = br_read(b, n);
    return (int64_t)(v << (64 - n)) >> (64 - n);
}

static uint32_t br_unary(bits *b)              /* zero bits before the next one bit; the one bit is consumed */
{
    uint32_t q = 0;
    for (;;) {
        const int zeros = b->buf ? clz64(b->buf) : 64;
        if (zeros < b->left) {
            b->buf <<= zeros; b->buf <<= 1; b->left -= zeros + 1;
            return q + (uint32_t)zeros;
        }
        q += (uint32_t)b->left;
        b->buf = 0; b->left = 0;
        br_refill(b);
    }
}

static int64_t br_rice(bits *b, int k)         /* unary quotient, k low bits, zigzag sign; k = 0..30 */
{
    if (b->left < 48) br_refill(b);
    const int zeros = b->buf ? clz64(b->buf) : 64;
    uint64_t v;
    if (zeros + 1 + k <= b->left) {            /* the whole code is in the buffer (nearly always) */
        const uint64_t rest = b->buf << zeros << 1;
        v = ((uint64_t)zeros << k) | ((rest >> 1) >> (63 - k));
        b->buf = rest << k; b->left -= zeros + 1 + k;
    } else {
        const uint64_t q = br_unary(b);
        v = (q << k) | br_read(b, k);
    }
    return (int64_t)(v >> 1) ^ -(int64_t)(v & 1);
}

static void br_align(bits *b) { const int k = b->left & 7; b->buf <<= k; b->left -= k; }
/* After br_align(): offset of the byte after the last bit read, from `base`. Near the end of the file a refill
 * takes zero bytes from behind it (counted in over); they only matter if bits of them were consumed. */
static int br_overrun(const bits *b) { return b->over > (unsigned)(b->left >> 3); }
static size_t br_offset(const bits *b, const uint8_t *base)
{
    return (size_t)(b->p - base) + b->over - (size_t)(b->left >> 3);
}

typedef struct { uint32_t rate; int channels, bps; uint64_t total; } stream_info;
typedef struct { uint32_t blocksize, rate; int assignment, channels, bps; size_t header_bytes; } frame_hdr;

/* 0 if `d` does not start with a well-formed frame header (sync, reserved bits, CRC-8). */
static int parse_frame_header(const uint8_t *d, size_t avail, const stream_info *info, frame_hdr *f)
{
    if (avail < 6) return 0;
    if (d[0] != 0xFF || (d[1] & 0xFE) != 0xF8) return 0;
    const int bs_code = d[2] >> 4, sr_code = d[2] & 15, ch_code = d[3] >> 4, ss_code = (d[3] >> 1) & 7;
    if ((d[3] & 1) != 0 || bs_code == 0 || sr_code == 15 || ch_code > 10 || ss_code == 3) return 0;
    size_t pos = 4;
    const uint8_t lead = d[pos];
    int extra;
    if (lead < 0x80) extra = 0;
    else if (lead < 0xC0) return 0;
    else if (lead < 0xE0) extra = 1;
    else if (lead < 0xF0) extra = 2;
    else if (lead < 0xF8) extra = 3;
    else if (lead < 0xFC) extra = 4;
    else if (lead < 0xFE) extra = 5;
    else if (lead == 0xFE) extra = 6;
    else return 0;
    if (pos + 1 + (size_t)extra + 5 > avail) return 0;   /* room for the optional fields and the CRC */
    for (int k = 1; k <= extra; k++) if ((d[pos + (size_t)k] & 0xC0) != 0x80) return 0;
    pos += 1 + (size_t)extra;

    switch (bs_code) {
        case 1: f->blocksize = 192; break;
        case 2: case 3: case 4: case 5: f->blocksize = 576U << (bs_code - 2); break;
        case 6: f->blocksize = (uint32_t)d[pos] + 1; pos += 1; break;
        case 7: f->blocksize = (((uint32_t)d[pos] << 8) | d[pos + 1]) + 1; pos += 2; break;
        default: f->blocksize = 256U << (bs_code - 8); break;
    }
    static const uint32_t rates[12] = { 0, 88200, 176400, 192000, 8000, 16000, 22050, 24000, 32000, 44100, 48000, 96000 };
    if (sr_code < 12) f->rate = sr_code ? rates[sr_code] : info->rate;
    else if (sr_code == 12) { f->rate = (uint32_t)d[pos] * 1000U; pos += 1; }
    else {
        f->rate = ((uint32_t)d[pos] << 8) | d[pos + 1]; pos += 2;
        if (sr_code == 14) f->rate *= 10U;
    }
    if (crc8(d, pos) != d[pos]) return 0;
    f->header_bytes = pos + 1;
    f->channels = ch_code < 8 ? ch_code + 1 : 2;
    f->assignment = ch_code < 8 ? 0 : ch_code - 7;
    static const int sizes[8] = { 0, 8, 12, 0, 16, 20, 24, 32 };
    f->bps = ss_code ? sizes[ss_code] : info->bps;
    return 1;
}

static int matches(const frame_hdr *f, const stream_info *info)
{
    return f->channels == info->channels && f->bps == info->bps && f->rate == info->rate;
}

static void read_residual(bits *br, int64_t *out, int blocksize, int order)
{
    const int method = (int)br_read(br, 2);
    if (method > 1) bad(br->c, "reserved residual coding");
    const int param_bits = method ? 5 : 4;
    const int escape = (1 << param_bits) - 1;
    const int partition_order = (int)br_read(br, 4);
    const int per = blocksize >> partition_order;
    if ((per << partition_order) != blocksize && partition_order != 0) bad(br->c, "block size does not fit its partitions");
    if (per < order) bad(br->c, "partition shorter than the predictor");
    int i = order;
    for (int part = 0; part < (1 << partition_order); part++) {
        const int count = per - (part == 0 ? order : 0);
        const int k = (int)br_read(br, param_bits);
        if (k == escape) {
            const int raw_bits = (int)br_read(br, 5);
            for (int t = 0; t < count; t++) out[i++] = raw_bits ? br_read_signed(br, raw_bits) : 0;
        } else {
            for (int t = 0; t < count; t++) out[i++] = br_rice(br, k);
        }
    }
}

/* wrapping arithmetic: the true results fit, intermediates need not */
#define U64(v) ((uint64_t)(v))
static void fixed_restore(int64_t *s, int n, int order)
{
    switch (order) {
        case 1: for (int i = 1; i < n; i++) s[i] = (int64_t)(U64(s[i]) + U64(s[i - 1])); break;
        case 2: for (int i = 2; i < n; i++) s[i] = (int64_t)(U64(s[i]) + 2 * U64(s[i - 1]) - U64(s[i - 2])); break;
        case 3: for (int i = 3; i < n; i++)
                    s[i] = (int64_t)(U64(s[i]) + 3 * U64(s[i - 1]) - 3 * U64(s[i - 2]) + U64(s[i - 3]));
                break;
        case 4: for (int i = 4; i < n; i++)
                    s[i] = (int64_t)(U64(s[i]) + 4 * U64(s[i - 1]) - 6 * U64(s[i - 2]) + 4 * U64(s[i - 3]) - U64(s[i - 4]));
                break;
        default: break;
    }
}

/* LPC synthesis. 32-bit arithmetic when the largest possible sum of products fits 32 bits (wide = 0), else 64. */
static void lpc_restore(int64_t *s, int n, int order, const int32_t *c, int shift, int wide)
{
    if (!wide) {
        uint32_t k[32];
        for (int j = 0; j < order; j++) k[j] = (uint32_t)c[j];
        for (int i = order; i < n; i++) {
            uint32_t sum = 0;
            for (int j = 0; j < order; j++) sum += k[j] * (uint32_t)(int32_t)s[i - 1 - j];
            s[i] = (int64_t)(U64(s[i]) + U64((int64_t)((int32_t)sum >> shift)));
        }
    } else {
        uint64_t k[32];
        for (int j = 0; j < order; j++) k[j] = U64((int64_t)c[j]);
        for (int i = order; i < n; i++) {
            uint64_t sum = 0;
            for (int j = 0; j < order; j++) sum += k[j] * U64(s[i - 1 - j]);
            s[i] = (int64_t)(U64(s[i]) + U64((int64_t)sum >> shift));
        }
    }
}

static void read_subframe(bits *br, int64_t *s, int n, int bps)
{
    if (br_read(br, 1)) bad(br->c, "damaged subframe header");
    const int type = (int)br_read(br, 6);
    int wasted = 0;
    if (br_read(br, 1)) {
        wasted = (int)br_unary(br) + 1;
        if (wasted <= 0 || wasted >= bps) bad(br->c, "damaged subframe header");
        bps -= wasted;
    }
    if (type == 0) {
        const int64_t v = br_read_signed(br, bps);
        for (int i = 0; i < n; i++) s[i] = v;
    } else if (type == 1) {
        for (int i = 0; i < n; i++) s[i] = br_read_signed(br, bps);
    } else if (type >= 8 && type <= 12) {
        const int order = type - 8;
        if (order > n) bad(br->c, "predictor longer than the block");
        for (int i = 0; i < order; i++) s[i] = br_read_signed(br, bps);
        read_residual(br, s, n, order);
        fixed_restore(s, n, order);
    } else if (type >= 32) {
        const int order = type - 31;
        if (order > n) bad(br->c, "predictor longer than the block");
        for (int i = 0; i < order; i++) s[i] = br_read_signed(br, bps);
        const int precision = (int)br_read(br, 4) + 1;
        if (precision == 16) bad(br->c, "reserved predictor precision");
        const int shift = (int)br_read_signed(br, 5);
        if (shift < 0) bad(br->c, "negative predictor shift");
        int32_t coef[32];
        for (int j = 0; j < order; j++) coef[j] = (int32_t)br_read_signed(br, precision);
        read_residual(br, s, n, order);
        /* 32-bit arithmetic is exact if the largest possible sum of products fits; samples have `bps` bits */
        uint64_t weight = 0;
        for (int j = 0; j < order; j++) weight += (uint64_t)(coef[j] < 0 ? -(int64_t)coef[j] : (int64_t)coef[j]);
        lpc_restore(s, n, order, coef, shift, (weight << (bps - 1)) > 0x7FFFFFFFULL || bps > 32);
    } else {
        bad(br->c, "reserved subframe type");
    }
    if (wasted) for (int i = 0; i < n; i++) s[i] = (int64_t)(U64(s[i]) << wasted);
}

static void out_reserve(flac_ctx *c, size_t more)
{
    if (c->cap - c->n >= more) return;
    size_t cap = c->cap ? c->cap : 65536;
    while (cap - c->n < more) {
        if (cap > ((size_t)-1) / 2 / sizeof(double)) bad(c, "out of memory");
        cap *= 2;
    }
    double *p = realloc(c->out, cap * sizeof(double));
    if (!p) bad(c, "out of memory");
    c->out = p; c->cap = cap;
}

static void decode_frames(flac_ctx *c, const uint8_t *d, size_t size, size_t pos, const stream_info *info)
{
    const int nch = info->channels;
    const double scale = ldexp(1.0, -(info->bps - 1));
    uint64_t done = 0;
    frame_hdr f;
    while (pos < size && (info->total == 0 || done < info->total)) {
        if (!parse_frame_header(d + pos, size - pos, info, &f)) {
            /* Not a frame: tags appended to the file end the audio; a frame further on means lost data. */
            for (size_t q = pos + 1; q + 6 <= size; q++)
                if (d[q] == 0xFF && parse_frame_header(d + q, size - q, info, &f) && matches(&f, info))
                    bad(c, "damaged data between two frames");
            break;
        }
        if (!matches(&f, info)) bad(c, "sample rate, channel count or sample size changes inside the file");
        const int n = (int)f.blocksize;
        bits br = { d + pos + f.header_bytes, d + size, 0, 0, 0, c };
        for (int ch = 0; ch < nch; ch++) {
            const int side = (f.assignment == 1 && ch == 1) || (f.assignment == 2 && ch == 0) || (f.assignment == 3 && ch == 1);
            read_subframe(&br, c->work + (size_t)ch * 65536, n, f.bps + (side ? 1 : 0));
        }
        br_align(&br);
        if (br_overrun(&br)) bad(c, "file ends inside a frame");
        const size_t frame_end = br_offset(&br, d);
        if (frame_end > size || size - frame_end < 2) bad(c, "file ends inside a frame");
        if (crc16(d + pos, frame_end - pos) != (((unsigned)d[frame_end] << 8) | d[frame_end + 1]))
            bad(c, "frame checksum mismatch (the file is damaged)");
        pos = frame_end + 2;

        out_reserve(c, (size_t)n * (size_t)nch);
        double *o = c->out + c->n;
        if (nch == 2) {
            int64_t *a = c->work, *b = c->work + 65536;
            if (f.assignment == 1) {            /* left, side */
                for (int i = 0; i < n; i++) b[i] = a[i] - b[i];
            } else if (f.assignment == 2) {     /* side, right */
                for (int i = 0; i < n; i++) a[i] = a[i] + b[i];
            } else if (f.assignment == 3) {     /* mid, side */
                for (int i = 0; i < n; i++) {
                    const int64_t sd = b[i];
                    const int64_t md = (int64_t)(U64(a[i]) << 1) | (sd & 1);
                    a[i] = (md + sd) >> 1;
                    b[i] = (md - sd) >> 1;
                }
            }
            for (int i = 0; i < n; i++) { o[2 * i] = (double)a[i] * scale; o[2 * i + 1] = (double)b[i] * scale; }
        } else {
            const int64_t *a = c->work;
            for (int i = 0; i < n; i++) o[i] = (double)a[i] * scale;
        }
        c->n += (size_t)n * (size_t)nch;
        done += (uint64_t)n;
    }
    if (info->total) {
        if (done < info->total) bad(c, "the file is shorter than its header says (truncated)");
        c->n = c->front + (size_t)info->total * (size_t)nch;
    }
}

int lxio_decode_flac(const uint8_t *d, size_t size, lxio_pcm *pcm)
{
    /* on the heap: its members change between setjmp and longjmp, which C allows only for non-automatic objects */
    flac_ctx *ctx = calloc(1, sizeof *ctx);
    pcm->format = "FLAC";
    if (!ctx) { snprintf(pcm->err, sizeof pcm->err, "FLAC input: out of memory"); return -1; }
    ctx->pcm = pcm;
    crc_init();
    if (setjmp(ctx->jb)) {
        free(ctx->work); free(ctx->out); free(ctx);
        return -1;
    }
    if (size < 8 || memcmp(d, "fLaC", 4) != 0) bad(ctx, "not a native FLAC stream");
    size_t pos = 4;
    stream_info info = { 0, 0, 0, 0 };
    int have_info = 0;
    for (int last = 0; !last;) {
        if (size - pos < 4) bad(ctx, "truncated metadata");
        last = (d[pos] & 0x80) != 0;
        const int type = d[pos] & 0x7F;
        const size_t length = ((size_t)d[pos + 1] << 16) | ((size_t)d[pos + 2] << 8) | d[pos + 3];
        pos += 4;
        if (length > size - pos) bad(ctx, "truncated metadata");
        if (type == 0) {
            if (length < 34) bad(ctx, "damaged STREAMINFO block");
            const uint8_t *b = d + pos;
            info.rate = ((uint32_t)b[10] << 12) | ((uint32_t)b[11] << 4) | (b[12] >> 4);
            info.channels = ((b[12] >> 1) & 7) + 1;
            info.bps = (((b[12] & 1) << 4) | (b[13] >> 4)) + 1;
            info.total = ((uint64_t)(b[13] & 15) << 32) | ((uint64_t)b[14] << 24) | ((uint64_t)b[15] << 16)
                       | ((uint64_t)b[16] << 8) | b[17];
            have_info = 1;
        }
        pos += length;
    }
    if (!have_info) bad(ctx, "no STREAMINFO block");
    if (info.bps < 4) bad(ctx, "unsupported sample size");
    if (lxio_check_layout(pcm, "FLAC", (unsigned)info.channels, (double)info.rate) != 0) longjmp(ctx->jb, 1);
    pcm->rate = info.rate;
    pcm->channels = info.channels;
    pcm->bits = info.bps;
    pcm->is_float = 0;
    const size_t pad = lxio_room(pcm);
    ctx->front = pad * (size_t)info.channels;
    out_reserve(ctx, ctx->front);
    ctx->n = ctx->front;
    if (info.total) {
        if (info.total > ((uint64_t)1 << 36)) bad(ctx, "damaged STREAMINFO block");
        /* the header is not trusted with more memory than the file could plausibly fill */
        uint64_t want = info.total * (uint64_t)info.channels;
        if (want > (uint64_t)size * 16) want = (uint64_t)size * 16;
        if (want > 0) out_reserve(ctx, (size_t)want);
    }
    ctx->work = malloc(sizeof(int64_t) * 65536 * (size_t)info.channels);
    if (!ctx->work) bad(ctx, "out of memory");
    decode_frames(ctx, d, size, pos, &info);
    free(ctx->work);
    ctx->work = NULL;
    out_reserve(ctx, ctx->front);                       /* the room after the audio */
    pcm->base = ctx->out;
    pcm->pad = pad;
    pcm->x = ctx->out + ctx->front;
    pcm->frames = (ctx->n - ctx->front) / (size_t)info.channels;
    free(ctx);
    return 0;
}
