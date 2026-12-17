/* SPDX-License-Identifier: MIT */
/* lxio - file readers of the lxsrc command-line tool: FLAC, WAV (RIFF, RF64/BW64, WAVE_FORMAT_EXTENSIBLE, integer
 * and float) and AIFF/AIFF-C. Plain C, no library and no operating-system decoder; ported from the readers of my
 * codec LX-VOXEL (src/io/flac_decoder.cpp, src/io/wav_aiff.cpp, src/io/audio_input.cpp). They are part of the tool,
 * not of liblxsrc.
 *
 * A whole file held in memory is decoded to interleaved double at the file's own rate and channel count. Integer
 * samples are scaled so that full scale is 1 (an n-bit sample v becomes v / 2^(n-1)); double holds every integer
 * and float sample of these formats exactly. */
#ifndef LXIO_H
#define LXIO_H
#include <stddef.h>
#include <stdint.h>

typedef struct lxio_pcm {
    const char *format;    /* "FLAC", "WAV", "AIFF" */
    uint32_t rate;
    int channels;          /* 1 or 2; files with more channels are refused */
    int bits;              /* bits per sample in the file */
    int is_float;          /* the file stores floating-point samples */
    double *x;             /* interleaved, frames * channels values */
    size_t frames;
    char err[200];         /* reason when a function returns -1 */
    /* Optional free room around the audio, so a caller can continue both ends in place (zero the struct before
     * decoding; then there is none). room() is called once rate and channels are known and returns the frames
     * wanted before and after; pad says how many there are: x - pad * channels and x + frames * channels each
     * have pad * channels values of uninitialised room. The block is base (malloc); lxio_free releases it. */
    size_t (*room)(const struct lxio_pcm *pcm, void *user);
    void *room_user;
    size_t pad;
    double *base;
} lxio_pcm;

/* Picks the reader from the first bytes (FLAC also behind an ID3v2 tag). 0 = ok, -1 = error (pcm->err). */
int  lxio_decode(const uint8_t *data, size_t size, lxio_pcm *pcm);
int  lxio_decode_flac(const uint8_t *data, size_t size, lxio_pcm *pcm);
int  lxio_decode_wav(const uint8_t *data, size_t size, lxio_pcm *pcm);
int  lxio_decode_aiff(const uint8_t *data, size_t size, lxio_pcm *pcm);
void lxio_free(lxio_pcm *pcm);

/* Streaming (1.5.1). lxio_locate() finds the samples of a WAV or AIFF/AIFF-C file in the first bytes of the input,
 * so a caller can convert while it reads: 0 = found (format, rate, channels, bits, is_float of pcm and the span
 * are set), 1 = more bytes needed, -1 = not streamable this way (FLAC, an unusual chunk order, an error):
 * decode the whole input with lxio_decode() instead, which also gives the error message. The samples are the
 * min(limit, bytes up to the end of the input) bytes from offset on, whole frames only, exactly the samples
 * lxio_decode() gives for the complete input. lxio_span_decode() turns count samples into double like it. */
#define LXIO_OPEN UINT64_MAX
typedef struct {
    size_t offset;          /* first byte of the samples, from the start of the input */
    uint64_t limit;         /* bytes of samples the header allows; LXIO_OPEN = up to the end of the input */
    int bytes, big_endian, kind;
} lxio_span;
int  lxio_locate(const uint8_t *data, size_t size, lxio_pcm *pcm, lxio_span *sp);
void lxio_span_decode(const lxio_span *sp, const uint8_t *src, size_t count, double *dst);

/* internal: layout check shared by the readers (mono or stereo, rate 1 Hz .. 2^31-1) */
int  lxio_check_layout(lxio_pcm *pcm, const char *format, unsigned channels, double rate);
/* internal: frames of room the caller wants (pcm->room, at most 1 GiB of values) */
size_t lxio_room(const lxio_pcm *pcm);
#endif
