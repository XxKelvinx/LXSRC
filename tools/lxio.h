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

typedef struct {
    const char *format;    /* "FLAC", "WAV", "AIFF" */
    uint32_t rate;
    int channels;          /* 1 or 2; files with more channels are refused */
    int bits;              /* bits per sample in the file */
    int is_float;          /* the file stores floating-point samples */
    double *x;             /* interleaved, frames * channels values (malloc) */
    size_t frames;
    char err[200];         /* reason when a function returns -1 */
} lxio_pcm;

/* Picks the reader from the first bytes (FLAC also behind an ID3v2 tag). 0 = ok, -1 = error (pcm->err). */
int  lxio_decode(const uint8_t *data, size_t size, lxio_pcm *pcm);
int  lxio_decode_flac(const uint8_t *data, size_t size, lxio_pcm *pcm);
int  lxio_decode_wav(const uint8_t *data, size_t size, lxio_pcm *pcm);
int  lxio_decode_aiff(const uint8_t *data, size_t size, lxio_pcm *pcm);
void lxio_free(lxio_pcm *pcm);

/* internal: layout check shared by the readers (mono or stereo, rate 1 Hz .. 2^31-1) */
int  lxio_check_layout(lxio_pcm *pcm, const char *format, unsigned channels, double rate);
#endif
