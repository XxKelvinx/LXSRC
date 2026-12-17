/* SPDX-License-Identifier: MIT */
/* WAV (RIFF, RF64/BW64) and AIFF/AIFF-C readers: integer PCM of 8 to 32 bits and 32/64-bit float, either byte
 * order. A WAV whose length fields are open (written to a pipe) is read to the end of the data. And the choice of
 * the reader from the first bytes of the file. C port of src/io/wav_aiff.cpp and src/io/audio_input.cpp of
 * LX-VOXEL (without the text tags, which a resampler does not need). */
#include "lxio.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <stdarg.h>

static int fail(lxio_pcm *pcm, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(pcm->err, sizeof pcm->err, fmt, ap);
    va_end(ap);
    return -1;
}

int lxio_check_layout(lxio_pcm *pcm, const char *format, unsigned channels, double rate)
{
    if (channels != 1 && channels != 2)
        return fail(pcm, "%s input: only mono and stereo are supported (the file has %u channels)", format, channels);
    if (!(rate >= 1.0 && rate <= 2147483647.0))
        return fail(pcm, "%s input: unsupported sample rate", format);
    return 0;
}

static uint16_t le16(const uint8_t *p) { return (uint16_t)(p[0] | (p[1] << 8)); }
static uint32_t le32(const uint8_t *p) { return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24); }
static uint64_t le64(const uint8_t *p) { return (uint64_t)le32(p) | ((uint64_t)le32(p + 4) << 32); }
static uint16_t be16(const uint8_t *p) { return (uint16_t)((p[0] << 8) | p[1]); }
static uint32_t be32(const uint8_t *p) { return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | (uint32_t)p[3]; }
static int tag(const uint8_t *p, const char *id) { return memcmp(p, id, 4) == 0; }
static uint64_t min64(uint64_t a, uint64_t b) { return a < b ? a : b; }

enum { K_UNSIGNED, K_SIGNED, K_FLOAT };

/* `count` samples of `bytes` bytes each -> double. Integers are left-justified in 32 bits, full scale = 1. */
static void to_double(const uint8_t *src, size_t count, int bytes, int big_endian, int kind, double *dst)
{
    /* the common little-endian formats in loops the compiler can vectorise; same values as the general code */
    const uint16_t one = 1;
    uint8_t host_le;
    memcpy(&host_le, &one, 1);
    if (host_le && !big_endian) {
        if (kind == K_FLOAT && bytes == 4) {
            for (size_t i = 0; i < count; i++) { float f; memcpy(&f, src + 4 * i, 4); const double v = f; dst[i] = isfinite(v) ? v : 0.0; }
            return;
        }
        if (kind == K_FLOAT && bytes == 8) {
            for (size_t i = 0; i < count; i++) { double v; memcpy(&v, src + 8 * i, 8); dst[i] = isfinite(v) ? v : 0.0; }
            return;
        }
        if (kind == K_SIGNED && bytes == 2) {
            for (size_t i = 0; i < count; i++) { int16_t s; memcpy(&s, src + 2 * i, 2); dst[i] = (double)s * (1.0 / 32768.0); }
            return;
        }
        if (kind == K_SIGNED && bytes == 4) {
            for (size_t i = 0; i < count; i++) { int32_t s; memcpy(&s, src + 4 * i, 4); dst[i] = (double)s * (1.0 / 2147483648.0); }
            return;
        }
        if (kind == K_SIGNED && bytes == 3) {
            for (size_t i = 0; i < count; i++) {
                const uint8_t *p = src + 3 * i;
                const uint32_t raw = ((uint32_t)p[0] << 8) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 24);
                dst[i] = (double)(int32_t)raw * (1.0 / 2147483648.0);
            }
            return;
        }
    }
    if (kind == K_FLOAT) {
        for (size_t i = 0; i < count; i++, src += bytes) {
            uint64_t raw = 0;
            if (big_endian) for (int b = 0; b < bytes; b++) raw = (raw << 8) | src[b];
            else for (int b = bytes - 1; b >= 0; b--) raw = (raw << 8) | src[b];
            double v;
            if (bytes == 4) { const uint32_t r = (uint32_t)raw; float f; memcpy(&f, &r, 4); v = f; }
            else memcpy(&v, &raw, 8);
            dst[i] = isfinite(v) ? v : 0.0;
        }
        return;
    }
    const double scale = 1.0 / 2147483648.0;
    for (size_t i = 0; i < count; i++, src += bytes) {
        uint32_t raw = 0;
        if (big_endian) for (int b = 0; b < bytes; b++) raw = (raw << 8) | src[b];
        else for (int b = bytes - 1; b >= 0; b--) raw = (raw << 8) | src[b];
        raw <<= 32 - 8 * bytes;
        if (kind == K_UNSIGNED) raw ^= 0x80000000U;
        dst[i] = (double)(int32_t)raw * scale;
    }
}

static int fill(lxio_pcm *pcm, const char *format, const uint8_t *data, uint64_t frames, int bytes, int big_endian, int kind)
{
    const uint64_t count = frames * (uint64_t)pcm->channels;
    if (count == 0) return fail(pcm, "%s input contains no audio", format);
    if (count > ((size_t)-1) / sizeof(double)) return fail(pcm, "%s input: too large for this machine", format);
    const size_t pad = lxio_room(pcm), room = pad * (size_t)pcm->channels;
    if (room > (((size_t)-1) / sizeof(double) - (size_t)count) / 2) return fail(pcm, "%s input: too large for this machine", format);
    pcm->base = malloc(((size_t)count + 2 * room) * sizeof(double));
    if (!pcm->base) return fail(pcm, "%s input: out of memory", format);
    pcm->pad = pad;
    pcm->x = pcm->base + room;
    to_double(data, (size_t)count, bytes, big_endian, kind, pcm->x);
    pcm->frames = (size_t)frames;
    return 0;
}

int lxio_decode_wav(const uint8_t *d, size_t size, lxio_pcm *pcm)
{
    pcm->format = "WAV";
    if (size < 12 || !(tag(d, "RIFF") || tag(d, "RF64") || tag(d, "BW64")) || !tag(d + 8, "WAVE"))
        return fail(pcm, "WAV input: not a RIFF/WAVE file");
    const uint32_t riff_size = le32(d + 4);
    unsigned format = 0, block_align = 0, valid_bits = 0;
    int have_format = 0, have_data = 0;
    uint64_t ds64_data = 0;
    const uint8_t *data = NULL;
    uint64_t data_bytes = 0;
    size_t pos = 12;
    while (size - pos >= 8) {
        const uint8_t *id = d + pos;
        uint64_t length = le32(d + pos + 4);
        pos += 8;
        const uint64_t available = size - pos;
        if (tag(id, "data") && !have_data) {
            if (length == 0xFFFFFFFFULL) length = ds64_data ? ds64_data : available;   /* RF64, or written to a pipe */
            else if (length == 0 && (riff_size == 0 || riff_size == 0xFFFFFFFFU)) length = available;
            length = min64(length, available);
            data = d + pos; data_bytes = length; have_data = 1;
        } else {
            length = min64(length, available);
            if (tag(id, "ds64") && length >= 24) ds64_data = le64(d + pos + 8);
            else if (tag(id, "fmt ") && length >= 16) {
                const uint8_t *f = d + pos;
                format = le16(f);
                pcm->channels = le16(f + 2);
                pcm->rate = le32(f + 4);
                block_align = le16(f + 12);
                pcm->bits = le16(f + 14);
                if (format == 0xFFFE && length >= 40) {       /* WAVE_FORMAT_EXTENSIBLE: valid bits and the sub-format */
                    valid_bits = le16(f + 18);
                    format = le16(f + 24);
                }
                have_format = 1;
            }
        }
        if (length + (length & 1) >= size - pos) break;
        pos += (size_t)(length + (length & 1));
    }
    if (!have_format) return fail(pcm, "WAV input: no format chunk");
    if (!have_data) return fail(pcm, "WAV input: no audio data");
    if (format != 1 && format != 3) return fail(pcm, "WAV input: only PCM and float are supported (format tag %u)", format);
    if (lxio_check_layout(pcm, "WAV", (unsigned)pcm->channels, (double)pcm->rate) != 0) return -1;
    int bytes = (pcm->bits + 7) / 8;
    if (block_align >= (unsigned)pcm->channels && block_align % (unsigned)pcm->channels == 0)
        bytes = (int)(block_align / (unsigned)pcm->channels);
    pcm->is_float = format == 3;
    if (pcm->is_float ? (bytes != 4 && bytes != 8) : (bytes < 1 || bytes > 4))
        return fail(pcm, "WAV input: unsupported sample size (%d bits)", pcm->bits);
    if (valid_bits >= 1 && valid_bits <= (unsigned)(8 * bytes)) pcm->bits = (int)valid_bits;
    const uint64_t frames = data_bytes / ((uint64_t)bytes * (uint64_t)pcm->channels);
    return fill(pcm, "WAV", data, frames, bytes, 0, pcm->is_float ? K_FLOAT : bytes == 1 ? K_UNSIGNED : K_SIGNED);
}

int lxio_decode_aiff(const uint8_t *d, size_t size, lxio_pcm *pcm)
{
    pcm->format = "AIFF";
    if (size < 12 || !tag(d, "FORM") || !(tag(d + 8, "AIFF") || tag(d + 8, "AIFC")))
        return fail(pcm, "AIFF input: not an AIFF file");
    const int aifc = tag(d + 8, "AIFC");
    const uint32_t form_size = be32(d + 4);
    int have_format = 0, big_endian = 1, kind = K_SIGNED;
    uint64_t frames = 0;
    double rate = 0.0;
    const uint8_t *data = NULL;
    uint64_t data_bytes = 0;
    size_t pos = 12;
    while (size - pos >= 8) {
        const uint8_t *id = d + pos;
        uint64_t length = min64(be32(d + pos + 4), size - pos - 8);
        pos += 8;
        const uint8_t *c = d + pos;
        if (tag(id, "SSND") && be32(id + 4) == 0 && form_size == 0) length = size - pos;   /* written to a pipe */
        if (tag(id, "COMM") && length >= 18) {
            pcm->channels = be16(c);
            frames = be32(c + 2);
            pcm->bits = be16(c + 6);
            /* 80-bit extended: sign and 15-bit exponent, 64-bit mantissa with an explicit integer bit */
            const int exponent = (be16(c + 8) & 0x7FFF) - 16383 - 63;
            const uint64_t mantissa = ((uint64_t)be32(c + 10) << 32) | be32(c + 14);
            rate = ldexp((double)mantissa, exponent);
            if (aifc && length >= 22) {
                const uint8_t *comp = c + 18;
                if (tag(comp, "NONE") || tag(comp, "twos") || tag(comp, "in24") || tag(comp, "in32")) {}
                else if (tag(comp, "sowt")) big_endian = 0;
                else if (tag(comp, "raw ")) kind = K_UNSIGNED;
                else if (tag(comp, "fl32") || tag(comp, "FL32") || tag(comp, "fl64") || tag(comp, "FL64")) kind = K_FLOAT;
                else return fail(pcm, "AIFF input: compressed AIFF-C ('%.4s') is not supported", (const char *)comp);
            }
            have_format = 1;
        } else if (tag(id, "SSND") && length >= 8 && !data) {
            const uint64_t offset = min64(be32(c), length - 8);
            data = c + 8 + offset;
            data_bytes = length - 8 - offset;
        }
        if (length + (length & 1) >= size - pos) break;
        pos += (size_t)(length + (length & 1));
    }
    if (!have_format) return fail(pcm, "AIFF input: no format chunk");
    if (!data) return fail(pcm, "AIFF input: no audio data");
    if (lxio_check_layout(pcm, "AIFF", (unsigned)pcm->channels, rate) != 0) return -1;
    pcm->rate = (uint32_t)lround(rate);
    pcm->is_float = kind == K_FLOAT;
    const int bytes = (pcm->bits + 7) / 8;
    if (pcm->is_float ? (bytes != 4 && bytes != 8) : (bytes < 1 || bytes > 4))
        return fail(pcm, "AIFF input: unsupported sample size (%d bits)", pcm->bits);
    const uint64_t stored = data_bytes / ((uint64_t)bytes * (uint64_t)pcm->channels);
    frames = frames ? min64(frames, stored) : stored;
    return fill(pcm, "AIFF", data, frames, bytes, big_endian, kind);
}

/* Length of an ID3v2 tag in front of the audio (some taggers put one before the FLAC signature). */
static size_t id3v2_length(const uint8_t *d, size_t size)
{
    if (size < 10 || d[0] != 'I' || d[1] != 'D' || d[2] != '3') return 0;
    if ((d[6] | d[7] | d[8] | d[9]) & 0x80) return 0;
    const size_t body = ((size_t)d[6] << 21) | ((size_t)d[7] << 14) | ((size_t)d[8] << 7) | d[9];
    const size_t total = 10 + body + ((d[5] & 0x10) ? 10 : 0);
    return total <= size ? total : 0;
}

static int has(const uint8_t *d, size_t size, size_t at, const char *id) { return size >= at + 4 && memcmp(d + at, id, 4) == 0; }

int lxio_decode(const uint8_t *data, size_t size, lxio_pcm *pcm)
{
    const size_t skip = id3v2_length(data, size);
    const uint8_t *d = data + skip;
    const size_t n = size - skip;
    int r;
    if (has(d, n, 0, "fLaC")) r = lxio_decode_flac(d, n, pcm);
    else if ((has(d, n, 0, "RIFF") || has(d, n, 0, "RF64") || has(d, n, 0, "BW64")) && has(d, n, 8, "WAVE")) r = lxio_decode_wav(d, n, pcm);
    else if (has(d, n, 0, "FORM") && (has(d, n, 8, "AIFF") || has(d, n, 8, "AIFC"))) r = lxio_decode_aiff(d, n, pcm);
    else if (has(d, n, 0, "OggS")) return fail(pcm, "Ogg input is not supported; use FLAC, WAV or AIFF");
    else return fail(pcm, "unknown input format: expected FLAC, WAV or AIFF");
    if (r == 0 && pcm->frames == 0) { lxio_free(pcm); return fail(pcm, "%s input contains no audio", pcm->format); }
    return r;
}

size_t lxio_room(const lxio_pcm *pcm)
{
    const size_t limit = ((size_t)1 << 30) / sizeof(double);   /* the room is for edges, not for a second file */
    const size_t r = pcm->room ? pcm->room(pcm, pcm->room_user) : 0;
    return r < limit ? r : limit;
}

void lxio_free(lxio_pcm *pcm)
{
    free(pcm->base);
    pcm->base = pcm->x = NULL;
    pcm->frames = pcm->pad = 0;
}

/* ------------------------------------------------------------------ streaming: find the samples in the first bytes */
/* The chunk walks below follow lxio_decode_wav() and lxio_decode_aiff() up to the sample chunk; whatever they
 * cannot settle from the first bytes alone (a format chunk behind the samples, a damaged header) is left to
 * the whole-file readers (return -1). */
static int wav_locate(const uint8_t *d, size_t size, size_t base, lxio_pcm *pcm, lxio_span *sp)
{
    pcm->format = "WAV";
    if (size < 12) return 1;
    if (!(tag(d, "RIFF") || tag(d, "RF64") || tag(d, "BW64")) || !tag(d + 8, "WAVE")) return -1;
    const uint32_t riff_size = le32(d + 4);
    unsigned format = 0, block_align = 0, valid_bits = 0;
    int have_format = 0;
    uint64_t ds64_data = 0;
    size_t pos = 12;
    for (;;) {
        if (size - pos < 8) return 1;
        const uint8_t *id = d + pos;
        const uint64_t length = le32(d + pos + 4);
        pos += 8;
        if (tag(id, "data")) {
            uint64_t limit = length;
            if (length == 0xFFFFFFFFULL) limit = ds64_data ? ds64_data : LXIO_OPEN;
            else if (length == 0 && (riff_size == 0 || riff_size == 0xFFFFFFFFU)) limit = LXIO_OPEN;
            if (!have_format) return -1;
            if (format != 1 && format != 3) return -1;
            if (pcm->channels != 1 && pcm->channels != 2) return -1;
            if (!(pcm->rate >= 1 && pcm->rate <= 2147483647U)) return -1;
            int bytes = (pcm->bits + 7) / 8;
            if (block_align >= (unsigned)pcm->channels && block_align % (unsigned)pcm->channels == 0)
                bytes = (int)(block_align / (unsigned)pcm->channels);
            pcm->is_float = format == 3;
            if (pcm->is_float ? (bytes != 4 && bytes != 8) : (bytes < 1 || bytes > 4)) return -1;
            if (valid_bits >= 1 && valid_bits <= (unsigned)(8 * bytes)) pcm->bits = (int)valid_bits;
            sp->offset = base + pos;
            sp->limit = limit;
            sp->bytes = bytes;
            sp->big_endian = 0;
            sp->kind = pcm->is_float ? K_FLOAT : bytes == 1 ? K_UNSIGNED : K_SIGNED;
            return 0;
        }
        if (length + (length & 1) >= size - pos) return 1;     /* the chunk is not complete in these bytes */
        if (tag(id, "ds64") && length >= 24) ds64_data = le64(d + pos + 8);
        else if (tag(id, "fmt ") && length >= 16) {
            const uint8_t *f = d + pos;
            format = le16(f);
            pcm->channels = le16(f + 2);
            pcm->rate = le32(f + 4);
            block_align = le16(f + 12);
            pcm->bits = le16(f + 14);
            if (format == 0xFFFE && length >= 40) {
                valid_bits = le16(f + 18);
                format = le16(f + 24);
            }
            have_format = 1;
        }
        pos += (size_t)(length + (length & 1));
    }
}

static int aiff_locate(const uint8_t *d, size_t size, size_t base, lxio_pcm *pcm, lxio_span *sp)
{
    pcm->format = "AIFF";
    if (size < 12) return 1;
    if (!tag(d, "FORM") || !(tag(d + 8, "AIFF") || tag(d + 8, "AIFC"))) return -1;
    const int aifc = tag(d + 8, "AIFC");
    const uint32_t form_size = be32(d + 4);
    int have_format = 0, big_endian = 1, kind = K_SIGNED;
    uint64_t frames = 0;
    double rate = 0.0;
    size_t pos = 12;
    for (;;) {
        if (size - pos < 8) return 1;
        const uint8_t *id = d + pos;
        const uint64_t length = be32(d + pos + 4);
        pos += 8;
        const uint8_t *c = d + pos;
        if (tag(id, "SSND")) {
            const int open = length == 0 && form_size == 0;          /* written to a pipe */
            if (!have_format || (!open && length < 8)) return -1;
            if (size - pos < 8) return 1;
            uint64_t off = be32(c);
            if (!open) off = min64(off, length - 8);
            uint64_t limit = open ? LXIO_OPEN : length - 8 - off;
            if (!(rate >= 1.0 && rate <= 2147483647.0) || (pcm->channels != 1 && pcm->channels != 2)) return -1;
            pcm->rate = (uint32_t)lround(rate);
            pcm->is_float = kind == K_FLOAT;
            const int bytes = (pcm->bits + 7) / 8;
            if (pcm->is_float ? (bytes != 4 && bytes != 8) : (bytes < 1 || bytes > 4)) return -1;
            if (frames) limit = min64(limit, frames * (uint64_t)bytes * (uint64_t)pcm->channels);
            sp->offset = base + pos + 8 + (size_t)off;
            sp->limit = limit;
            sp->bytes = bytes;
            sp->big_endian = big_endian;
            sp->kind = kind;
            return 0;
        }
        if (length + (length & 1) >= size - pos) return 1;
        if (tag(id, "COMM") && length >= 18) {
            pcm->channels = be16(c);
            frames = be32(c + 2);
            pcm->bits = be16(c + 6);
            const int exponent = (be16(c + 8) & 0x7FFF) - 16383 - 63;
            const uint64_t mantissa = ((uint64_t)be32(c + 10) << 32) | be32(c + 14);
            rate = ldexp((double)mantissa, exponent);
            if (aifc && length >= 22) {
                const uint8_t *comp = c + 18;
                if (tag(comp, "NONE") || tag(comp, "twos") || tag(comp, "in24") || tag(comp, "in32")) {}
                else if (tag(comp, "sowt")) big_endian = 0;
                else if (tag(comp, "raw ")) kind = K_UNSIGNED;
                else if (tag(comp, "fl32") || tag(comp, "FL32") || tag(comp, "fl64") || tag(comp, "FL64")) kind = K_FLOAT;
                else return -1;
            }
            have_format = 1;
        }
        pos += (size_t)(length + (length & 1));
    }
}

int lxio_locate(const uint8_t *data, size_t size, lxio_pcm *pcm, lxio_span *sp)
{
    const size_t skip = id3v2_length(data, size);
    const uint8_t *d = data + skip;
    const size_t n = size - skip;
    if (has(d, n, 0, "fLaC")) return -1;
    if ((has(d, n, 0, "RIFF") || has(d, n, 0, "RF64") || has(d, n, 0, "BW64")) && has(d, n, 8, "WAVE"))
        return wav_locate(d, n, skip, pcm, sp);
    if (has(d, n, 0, "FORM") && (has(d, n, 8, "AIFF") || has(d, n, 8, "AIFC"))) return aiff_locate(d, n, skip, pcm, sp);
    return n < 12 ? 1 : -1;
}

void lxio_span_decode(const lxio_span *sp, const uint8_t *src, size_t count, double *dst)
{
    to_double(src, count, sp->bytes, sp->big_endian, sp->kind, dst);
}
