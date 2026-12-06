# LXSRC

LXSRC is my spectral audio sample rate converter. It is plain C with its own FFT, no dependencies, and it does
one thing: stereo float32 from one fixed rate to another, as exactly as float32 output allows, and fast.
I wrote it for my audio codec LX-VOXEL, where every input file that is not at 48 kHz goes through it.

The short version:

- **Accuracy:** about 150 dB SNR against the exact band-limited result in the double build, which is the limit
  of float32 output. Flat to within 0.1 dB up to about 250 Hz below the lower Nyquist frequency (21.8 kHz at
  44.1 kHz), alias rejection around -150 dB.
- **Speed:** single-threaded on one performance core of a Core Ultra 7 270K Plus (AVX2 path), about 2,200x
  realtime at 44.1 <-> 48 kHz in double precision and about 4,400x in single precision; with 7 threads about
  12,000x and 22,000x. That is the speed of libsoxr's HQ setting, with 45-55 dB more accuracy below 20 kHz at
  44.1 <-> 48 kHz. At 2:1 ratios libsoxr is faster; see the tables.
- **Same bits everywhere:** streaming with any chunk size, offline, any number of threads, every CPU path
  (generic C, SSE2, AVX2, NEON) and every compiler I tried give the same output bits.
- **Cost:** latency of about 0.3-0.4 s in the default mode (40 ms in the short mode), and a few MB of memory
  per instance. If you need low latency, read [Limits](#limits) first.

## Results

All numbers in this section are my own measurements on one machine: Intel Core Ultra 7 270K Plus, 64 GB RAM,
Windows 11, LXSRC built with GCC 16.1 (MinGW-w64 UCRT), `-O3 -ffp-contract=off`. Single-thread numbers ran pinned
to one performance core. Details in [How the numbers were measured](#how-the-numbers-were-measured).

### Speed of LXSRC per CPU path

Times realtime, offline, one thread, 60 s stereo synthetic signal, best of 9 runs, C benchmark (`lxsrc_bench`).
"1.0" is the code before this release, built the way LX-VOXEL built it (`-O3 -ffp-contract=off
-fcx-limited-range`, generic x86-64); "1.0 v3" is the same with `-march=x86-64-v3`, i.e. what the compiler alone
gets out of AVX2.

| Build | 44.1 -> 48 | 48 -> 44.1 | 48 -> 96 | 96 -> 48 |
|---|---:|---:|---:|---:|
| double, 1.0 | 1229 | 1238 | 787 | 775 |
| double, 1.0 v3 (compiler AVX2) | 1417 | 1431 | 971 | 940 |
| double, 1.1 generic C | 1183 | 1207 | 723 | 722 |
| double, 1.1 SSE2 | 1726 | 1755 | 1029 | 1042 |
| **double, 1.1 AVX2** | **2166** | **2194** | **1193** | **1205** |
| double, 1.1 AVX2, `make fast` (-march=native -ffast-math) | 2155 | 2194 | 1188 | 1206 |
| float, 1.0 | 1529 | 1556 | 1113 | 1189 |
| float, 1.0 v3 (compiler AVX2) | 1903 | 1912 | 1588 | 1585 |
| float, 1.1 generic C | 1418 | 1434 | 1084 | 1098 |
| float, 1.1 SSE2 | 3359 | 3329 | 2008 | 2039 |
| **float, 1.1 AVX2** | **4452** | **4360** | **2551** | **2577** |
| float, 1.1 AVX2, `make fast` | 4421 | 4443 | 2515 | 2511 |

- A CPU without AVX2 (anything x86-64 before Haswell/Excavator) now gets the SSE2 path: 1.4x the double speed
  and 2.2x the float speed of 1.0.
- The fast-math build is not faster. Keeping the output bit-identical costs nothing measurable here.
- With 7 threads on the performance cores (`lxsrc_offline(..., 7)`, 120 s signal): double 12,260x at
  44.1 -> 48 and 7,150x at 96 -> 48 (5.7x and 5.8x the single-thread speed), float 22,400x and 14,150x.

### Comparison with other resamplers

One thread, pinned to one performance core, all in one Python process (`bench/compare.py`); LXSRC is called
through ctypes on the automatically chosen AVX2 path. Speeds here include allocating the output array, for every
resampler, which is why LXSRC is a little slower than in the C table above. The ffmpeg speeds include process
start and pipe transfer and are not comparable with the rest.

44.1 <-> 48 kHz:

| Resampler | Music SNR <= 20 kHz, min / mean | <= 18 kHz, min | Tones | +-0.1 dB up to | Alias (48000 -> 44100) | x realtime 44100 -> 48000 | x realtime 48000 -> 44100 |
|---|---:|---:|---:|---:|---:|---:|---:|
| LXSRC f64 (default) | 152.3 / 152.9 dB | 152.7 dB | 149.0 dB | 21827 Hz | -151.6 dB | 1992 | 2043 |
| LXSRC f32 (default) | 134.6 / 134.7 dB | 135.0 dB | 134.0 dB | 21827 Hz | -137.5 dB | 3601 | 3643 |
| LXSRC f64 short | 152.3 / 152.9 dB | 152.7 dB | 149.0 dB | 21166 Hz | -137.8 dB | 2151 | 2168 |
| LXSRC f64 max | 152.3 / 152.9 dB | 152.7 dB | 149.0 dB | 21993 Hz | -150.2 dB | 1211 | 1227 |
| soxr VHQ | 98.0 / 108.2 dB | 108.6 dB | 92.1 dB | 20560 Hz | -152.3 dB | 1852 | 1426 |
| soxr HQ | 95.9 / 106.1 dB | 106.6 dB | 90.0 dB | 20505 Hz | -133.5 dB | 2183 | 2161 |
| ffmpeg soxr p28 | 98.0 / 108.2 dB | 108.6 dB | 92.1 dB | 20560 Hz | -152.3 dB | 193 | 190 |
| ffmpeg swr default | 66.7 / 76.1 dB | 101.8 dB | 101.6 dB | 19238 Hz | -15.4 dB | 207 | 208 |
| torchaudio kaiser_best | 91.4 / 97.9 dB | 110.7 dB | 108.1 dB | 20009 Hz | -78.0 dB | 1438 | 1418 |
| torchaudio default | 45.0 / 54.7 dB | 54.3 dB | 36.3 dB | 0 Hz | -8.3 dB | 1759 | 1864 |
| resampy kaiser_best | 53.7 / 62.6 dB | 129.8 dB | 130.8 dB | 19073 Hz | -89.8 dB | 29 | 39 |
| scipy resample_poly | 59.6 / 63.9 dB | 63.0 dB | 59.2 dB | 18907 Hz | -9.7 dB | 1159 | 1165 |
| scipy resample (FFT) | - | - | 109.9 dB | 22048 Hz | -136.7 dB | 606 | 648 |

48 <-> 96 kHz:

| Resampler | Music SNR <= 20 kHz, min / mean | <= 18 kHz, min | Tones | +-0.1 dB up to | Alias (96000 -> 48000) | x realtime 48000 -> 96000 | x realtime 96000 -> 48000 |
|---|---:|---:|---:|---:|---:|---:|---:|
| LXSRC f64 (default) | 155.3 / 155.9 dB | 155.8 dB | 150.2 dB | 23758 Hz | -154.7 dB | 1123 | 1162 |
| LXSRC f32 (default) | 136.6 / 136.8 dB | 137.0 dB | 134.5 dB | 23758 Hz | -141.1 dB | 1950 | 2255 |
| LXSRC f64 short | 155.2 / 155.9 dB | 155.7 dB | 150.3 dB | 21479 Hz | -152.5 dB | 1733 | 1858 |
| LXSRC f64 max | 155.4 / 156.3 dB | 155.9 dB | 150.2 dB | 23938 Hz | -154.6 dB | 545 | 551 |
| soxr VHQ | 155.3 / 155.9 dB | 155.7 dB | 150.3 dB | 22378 Hz | -154.9 dB | 1861 | 2200 |
| soxr HQ | 135.5 / 136.4 dB | 135.7 dB | 134.6 dB | 22318 Hz | -142.5 dB | 2170 | 2574 |
| ffmpeg soxr p28 | 155.3 / 155.9 dB | 155.7 dB | 150.3 dB | 22378 Hz | -154.9 dB | 163 | 191 |
| ffmpeg swr default | 105.5 / 106.6 dB | 105.8 dB | 102.5 dB | 20939 Hz | -26.7 dB | 168 | 197 |
| torchaudio kaiser_best | 126.2 / 127.7 dB | 126.2 dB | 125.6 dB | 21779 Hz | -134.5 dB | 244 | 147 |
| torchaudio default | 54.8 / 62.4 dB | 64.7 dB | 36.3 dB | 0 Hz | -14.6 dB | 1049 | 1142 |
| resampy kaiser_best | 130.8 / 131.9 dB | 130.9 dB | 130.4 dB | 20759 Hz | -134.6 dB | 18 | 19 |
| scipy resample_poly | 66.4 / 70.0 dB | 66.4 dB | 59.9 dB | 20579 Hz | -17.0 dB | 595 | 713 |
| scipy resample (FFT) | - | - | 103.3 dB | 23998 Hz | -140.1 dB | 408 | 431 |

Columns:

- **Music SNR:** 10 excerpts of 20 s, stereo; output against the ideal band-limited resampling of the whole clip,
  error and signal counted up to 20 kHz (and up to 18 kHz in the next column). Min / mean over the 10 clips.
- **Tones:** six tones up to 0.79 x Nyquist (17.5 kHz at 44.1 kHz) against the analytic tones.
- **+-0.1 dB up to:** the highest frequency up to which the gain stays within 0.1 dB.
- **Alias:** downsampling only, tones between the output and the input Nyquist frequency; output power relative
  to input power.

What I read from this:

- At **44.1 <-> 48 kHz**, the case that matters most, LXSRC in double is the only one at the float32 limit
  (152 dB), with about 1.3 kHz more flat bandwidth than libsoxr VHQ, at the speed of libsoxr VHQ/HQ. The float
  build is still 26-39 dB better than libsoxr below 20 kHz and about 1.7x faster than libsoxr HQ.
- libsoxr's numbers at 44.1 <-> 48 are limited by its design, not by sloppiness: its passband ends around
  20 kHz and its tiny passband ripple/roll-off below that shows up at -90 to -110 dB. You will not hear that.
  Below 18 kHz it is 108-118 dB (VHQ).
- At **48 <-> 96 kHz** libsoxr VHQ reaches the same 152-156 dB and is **faster** than LXSRC (1.6-1.9x against the
  double build, about equal to the float build). libsoxr has cheap half-band stages for 2:1 ratios; LXSRC
  treats every ratio the same way, and at 2:1 the FFT on the 96 kHz side is twice as long.
- LXSRC's **short mode** is faster than the default mode at 48 <-> 96 (shorter blocks fit the cache better) and
  equally accurate in the passband; it gives up bandwidth (flat to 21.2 kHz at 44.1 kHz) and alias rejection
  at 44.1 <-> 48 (-138 dB).
- **Latency** (streaming, 1 ms chunks, one impulse; measured): libsoxr HQ 5-7 ms, VHQ 5-23 ms; LXSRC default
  239-334 ms in this measurement, up to `lxsrc_latency_in()` = 289-373 ms in the worst case; LXSRC short
  5-27 ms measured, 17-40 ms worst case. For live use with tight latency, libsoxr is the better choice.
- **Memory**: one LXSRC instance needs about 2.9 MB (double) or 1.5 MB (float) at 44.1 -> 48 in the default
  mode, about 0.4 MB in the short mode (computed from the allocations). libsoxr needs much less.
- The other candidates are in a different class: torchaudio with the "kaiser_best" parameters reaches
  110-126 dB below 18 kHz but only -78 dB alias rejection at 48 -> 44.1, resampy is precise below 18 kHz but
  rolls off from 19 kHz and is 50-70x slower than LXSRC, ffmpeg's default swr and scipy's `resample_poly` are 60-100 dB
  resamplers with little alias rejection.

Resamplers I did not have on this machine and therefore did not measure: libsamplerate (SRC), r8brain-free-src,
zita-resampler, SoX's command line tool (it uses libsoxr, so it should match the libsoxr rows).

### Older measurements (other machine)

These are from the 1.0 README, measured on a 2.1 GHz Xeon VM with whole songs; they are not comparable with the
tables above (other CPU, other code, file I/O included in some runs). 1.0 at 44.1 -> 48 kHz: 149.7 dB SNR
below 20 kHz, 500-650x realtime on one thread; SoX VHQ on the same songs: 104-116 dB at about 420x.

## How it works

Classic resamplers (libsoxr, libsamplerate, r8brain, ffmpeg's swr, scipy's `resample_poly`) are polyphase FIR
filters: for every output sample they compute a dot product of input samples with one phase of a long
low-pass filter. The filter length grows with the precision you want and shrinks with the width of the
transition band. For 150 dB and a few hundred Hz of transition that is a filter of well over a thousand taps
per output sample and channel, which is why the best settings of those libraries either cost a lot or give up
some precision or some bandwidth.

LXSRC does not filter in the time domain at all. It cuts the input into overlapping blocks and treats each
block as one period of a trigonometric polynomial:

```
z[i] = w[i] (L[i] + j R[i])          i < Nin     both channels as one complex signal
Z    = DFT_Nin(z)
Y[k] = H(|k|) Z[k]   for |k| < K, else 0         K = min(Nin, Nout) / 2
y    = IDFT_Nout(Y) / Nin                         evaluated on the output grid
```

- A polynomial of this kind can be evaluated exactly at any point, so the forward DFT of `Nin` input samples
  and the inverse DFT of size `Nout` evaluate it exactly on the new grid. `Nin / Nout = q / p` is the reduced
  rate ratio, so the grids line up without any phase rounding: 44.1 -> 48 kHz uses `Nin = 147 * 128`,
  `Nout = 160 * 128`.
- `H` is a Planck taper: exactly 1 up to the passband edge (default: 250 Hz below the lower Nyquist), exactly 0
  above Nyquist, and C-infinity in between. Its impulse response therefore decays faster than any power. The
  block guard only has to cover the length over which that impulse response is still above the float32 floor,
  which is 13 cycles of the transition width (52 ms at 250 Hz).
- `w` is 1 in the core of the block and in the inner half of the guard, with a short Hann edge only in the
  outer half of the guard. Only the core of each output block is kept; neighbouring blocks overlap by twice
  the guard.
- The map from input to output is real-linear, so the real part (left) and the imaginary part (right) stay
  separate even though they share one complex FFT.

That is all there is: two FFTs, two element-wise multiplications and a conversion per block. No filter
design at run time, no polyphase tables, no state between blocks except the input history.

## Why it is fast

- **Work per sample is logarithmic, not linear in the filter length.** A block costs one complex FFT of
  `Nin` and one of `Nout` points, about `5 N log2 N` flops each. At 44.1 -> 48 kHz that is about 2.8 Mflop for
  15360 output frames, roughly 90 flops per output sample and channel. A direct polyphase FIR with a similar
  specification (150 dB, 250 Hz transition) needs on the order of 1200 taps, about 2400 flops per output sample
  and channel. (These two figures are my estimate from the formulas, not a measurement. libsoxr uses FFT-based
  convolution for its long filters too, so the real gap to libsoxr is much smaller; see the measured table.)
- **Both channels in one complex FFT.** A real signal wastes half of a complex FFT. Packing left into the
  real and right into the imaginary part uses all of it, so stereo costs the same as mono.
- **Blocks are independent.** Every output block depends only on its own input window. Offline, the blocks can
  be spread over any number of threads with no communication and no change of the output bits.
- **No allocation and no branches on data while running.** Tables and FFT plans are built in
  `lxsrc_create()`. `lxsrc_push()` copies, transforms and returns; the FFT takes a caller-provided scratch
  buffer and a plan is read-only, so one plan serves all threads.
- **The FFT is the whole cost, so that is where the SIMD went.** My profile of the current code: the two FFTs
  take about 85 % of the time of a block on the SSE2 path (double), the window, taper multiplication and float
  conversion the rest. The FFT stages (radix 2, 3, 4, 5, 7, Stockham, so every stage reads and writes contiguous
  memory) have hand-written SSE2, AVX2 and NEON versions; the first radix-4 stage, where the stride is 1, is
  vectorised across butterflies with a transposing store.
- **Optional single precision.** With `-DLXSRC_F32` the transforms run in float. That doubles the SIMD width
  and halves the memory traffic, at about 135 dB instead of 150 dB.

## How good it is

In short (measured, see [Results](#results)):

- Passband SNR about 149-152 dB in double, the limit of float32 output; 134-137 dB with `-DLXSRC_F32`.
- Flat within 0.1 dB up to 21.83 kHz at 44.1 <-> 48 kHz (250 Hz below Nyquist), 23.76 kHz at 48 <-> 96 kHz.
- Alias rejection -150 to -158 dB in double (self test, tones between the two Nyquist frequencies).
- Linear phase, no delay in the offline output (lag 0 in every measurement).

The self test checks this on every build for ten rate pairs including 8 -> 48, 192 -> 48, 88.2 -> 48 and the
awkward 48 -> 44 kHz (which needs a radix-11 FFT stage):

```
accuracy  44100 ->  48000 default: passband SNR  149.0 dB (tones up to 21619 Hz)
accuracy  48000 ->  44100 default: passband SNR  149.1 dB (tones up to 21619 Hz), alias residue -151.6 dB
accuracy  48000 ->  96000 default: passband SNR  150.2 dB (tones up to 23553 Hz)
accuracy  96000 ->  48000 default: passband SNR  151.7 dB (tones up to 23553 Hz), alias residue -154.7 dB
accuracy  88200 ->  48000 default: passband SNR  150.1 dB (tones up to 23553 Hz), alias residue -154.4 dB
accuracy   8000 ->  48000 default: passband SNR  146.3 dB (tones up to 3719 Hz)
accuracy 192000 ->  48000 default: passband SNR  151.7 dB (tones up to 23553 Hz), alias residue -157.9 dB
accuracy  48000 ->  44000 default: passband SNR  149.3 dB (tones up to 21569 Hz), alias residue -151.6 dB
accuracy  44100 ->  48000 short  : passband SNR  147.1 dB (tones up to 20826 Hz)
accuracy  44100 ->  48000 max    : passband SNR  148.9 dB (tones up to 21827 Hz)
```

Whether any of this is audible compared with a good conventional resampler is a different question; at 44.1
<-> 48 the other good candidates are already 100 dB or more below the signal. What LXSRC offers is that the
resampling step drops out of the error budget completely, at a speed where that costs nothing.

## Using it

```c
#include "lxsrc.h"

/* streaming: any chunk size, same bits as offline */
lxsrc *s = lxsrc_create(44100, 48000, NULL);            /* NULL = default mode */
float *y = malloc(sizeof(float) * 2 * lxsrc_max_out(s, chunk));
for (...) {
    long n = lxsrc_push(s, x, chunk, y);                /* x: chunk stereo frames, interleaved L R L R ... */
    /* y now holds n finished stereo frames */
}
float *tail = malloc(sizeof(float) * 2 * lxsrc_max_out(s, 0));
long r = lxsrc_flush(s, tail);                          /* total output = floor(N_in * 48000 / 44100) */
lxsrc_destroy(s);

/* a whole buffer at once, on 4 threads (bit-identical to the streaming result) */
long nout = lxsrc_offline(44100, 48000, NULL, x, nin, y, 4);
```

- `lxsrc_create()` returns NULL for invalid rates, a passband outside (0, Nyquist) or when memory runs out.
- `lxsrc_flush()` can write up to a whole block: give it room for `lxsrc_max_out(s, 0)` frames.
- `lxsrc_latency_in()` is the delay in input frames; `lxsrc_dimensions()` gives the block geometry.
- Callers with their own thread pool use `lxsrc_offline_frames()`, `lxsrc_offline_blocks()` and
  `lxsrc_offline_range(s, x, nin, y, b0, b1)`; disjoint block ranges may run at the same time on one instance.
- Configuration (`lxsrc_cfg`, all zero = default):
  - `passband_hz`: exact up to here; 0 = lower Nyquist - 250 Hz.
  - `guard_ms`: block edge guard; 0 = derived from the taper width (13 cycles).
  - `core_out`: output frames per block; 0 = 16384.

### Modes

| Mode | Settings | Latency (44.1 -> 48) | Passband SNR | Memory (double) |
|---|---|---:|---:|---:|
| default | all 0 | 373 ms | ~149 dB | ~2.9 MB |
| short / live | `passband_hz = 21000`, `core_out = 1024` | 40 ms | ~147 dB | ~0.4 MB |
| max | `passband_hz = fn - 40` (22010 Hz at 44.1 <-> 48) | 1380 ms | ~149 dB | ~11.5 MB |

The latency column is `lxsrc_latency_in()`, the SNR column is from the self test (tones up to the passband
edge), memory is what one instance allocates (tables, FFT plans, buffers; computed from the block sizes).
The short mode costs speed: see the table above.

## Building

CMake:

```
cmake -S . -B build/cmake -G Ninja -DCMAKE_BUILD_TYPE=Release   # -DLXSRC_F32=ON for single precision
cmake --build build/cmake
ctest --test-dir build/cmake
```

Plain make (GCC or Clang; on Windows with MinGW use `mingw32-make`):

```
make            # library, self test, benchmark (double)  -> build/f64/
make PREC=f32   # single-precision transforms              -> build/f32/
make test       # builds and runs the self test for both
make shared     # lxsrc.dll / liblxsrc.so
make fast       # opt-in: -march=native -ffast-math, not bit-identical
```

MSVC works too (`cl /O2 /std:c11 /fp:precise`, with `/arch:AVX2` for `src/lx_kern_avx2.c` only).

To build it into another project, compile the eight files in `src/` with your flags, plus `-mavx2` (GCC/Clang)
or `/arch:AVX2` (MSVC) for `lx_kern_avx2.c` only. Do not compile the whole project with `-mavx2`; the dispatch
checks the CPU before it calls the AVX2 code, but the compiler may use AVX2 instructions anywhere in a file
built with that flag.

**Required for the bit-identity guarantee:** no `-ffast-math` and `-ffp-contract=off` (GCC and Clang contract
`a*b+c` into FMA by default when the target has FMA, AArch64 always has it). The build files set this. x87
floating point (32-bit x86 without SSE2) is refused at compile time.

## CPU paths and bit-identity

One build carries every path of its architecture and picks one when an instance is created:

| Architecture | Paths | Chosen automatically |
|---|---|---|
| x86-64 | generic C, SSE2, AVX2 | AVX2 if the CPU and OS support it, else SSE2 |
| AArch64 | generic C, NEON | NEON |
| anything else | generic C | generic C |

`LXSRC_CPU=generic|sse2|avx2|neon` in the environment or `lxsrc_set_cpu()` forces a path for testing.

The 128-bit x86 path uses SSE2 only. I tried compiling it for SSE4.2 and it was not faster (within 1-3 %),
so every x86-64 CPU ever made gets the SIMD path, including Core 2, Athlon 64 and Phenom. The AVX2 path does not
use FMA: FMA was 0-7 % faster in my measurement and would change the output bits.

What "bit-identical" means here, and how it is checked:

- Every path performs the same IEEE operations in the same order for every element; SIMD only does several
  elements at once. Complex products are written as `(ar br - ai bi, ai br + ar bi)` everywhere.
- The window, taper and twiddle tables are computed with my own sin/cos/exp built from `+ - * /` only
  (`src/lx_math.c`), not with the system libm, whose last bit differs between platforms.
- The self test checks streaming (random chunk sizes, including single frames) = offline = 3 threads = blocks
  processed out of order, every available path = generic C, and compares 64-bit hashes of the output of 14
  rate pairs and modes with recorded reference values. Those reference values match on:
  x86-64 with GCC 16.1 (MinGW-w64), Clang 19.1 (MinGW and MSVC targets) and MSVC 19.44 (`cl`), each
  with every path; GCC at `-O0` and with vectorisation switched off; AArch64 with GCC 14.2 and glibc (NEON
  and generic-only builds), run under qemu-user. Both the double and the float build.
- Without `-ffp-contract=off`, the float32 build gives different bits (I checked: 0 of 14 hashes match with
  FMA contraction on AVX2). The double build happened to stay identical in that test because its 1-ulp
  differences in double rarely survive the rounding to float32 output, but that is luck, not a guarantee.
- `-DLXSRC_LIBM_TABLES` uses libm for the tables instead; that reproduces the output bits of LXSRC 1.0 exactly
  (checked on all three x86 paths).

## Limits

- **Stereo float32 interleaved only.** Mono: copy to both channels (it costs nothing extra, the FFT is complex
  anyway), or feed a mono signal as left with silent right. More than two channels: one instance per pair.
- **Fixed rational rates only.** The block length is a multiple of `q = fs_in / gcd(fs_in, fs_out)` and the
  output block a multiple of `p`. For the usual rates that is fine. Pairs with a large prime in `p` or `q`
  (44100 -> 47999 has `p = 47999`) give huge blocks and fall back to a slow generic DFT stage for that prime.
  There is no variable-rate or drift-compensation mode.
- **Latency.** The default mode buffers a whole block: 0.3-0.4 s, up to 0.6 s for pairs like 44.1 -> 32 kHz.
  The short mode brings it to 17-60 ms at the cost of speed. libsoxr has a few ms at much lower memory; for a
  live chain where every millisecond counts, LXSRC is not the right tool.
- **Memory.** A few MB per instance in the default mode (double), half in the float build.
- **The generic C path is slower than it could be.** On x86-64 and AArch64 it is never chosen automatically,
  but on other architectures it is the only path, and it is 3-8 % slower than the C99-complex code of 1.0
  compiled the same way (see the CPU table).

## How the numbers were measured

- **Machine:** Intel Core Ultra 7 270K Plus (Arrow Lake, AVX2, no AVX-512), 64 GB RAM, Windows 11 Pro.
  Single-thread runs pinned to one performance core (`start /affinity 1000`, logical CPU 12); the multi-thread
  run used the 8 performance cores with 7 threads.
- **LXSRC:** this repository, GCC 16.1.0 (MinGW-w64 UCRT, WinLibs), `-O3 -std=c11 -ffp-contract=off`,
  per-file `-msse2` / `-mavx2`. Version 1.0 for the "before" rows: the copy from LX-VOXEL with its flags.
- **Others:** Python 3.12.10, numpy 2.4.4, soxr 1.0.0 (libsoxr 0.1.3-14), scipy 1.17.1, resampy 0.4.3,
  torch/torchaudio 2.11.0, ffmpeg 8.1 (gyan.dev full build with libsoxr). All forced to one thread
  (`torch.set_num_threads(1)`, BLAS/OpenMP/numba thread variables set to 1, process pinned to one core).
  Parameters: soxr `quality="HQ"/"VHQ"`; scipy defaults; resampy `filter="kaiser_best"`; torchaudio defaults
  and `lowpass_filter_width=64, rolloff=0.9475, resampling_method="sinc_interp_kaiser", beta=14.7697`;
  ffmpeg `-af aresample=FO` and `-af aresample=FO:resampler=soxr:precision=28`.
- **Signals:** all generated or kept in RAM; nothing temporary was written to disk. Music: 10 excerpts of
  20 s, 48 kHz stereo float32 from my own test set; the 44.1 and 96 kHz sources were made from them by ideal
  (whole-clip FFT) resampling in float64 and rounded to float32. Synthetic tones and noise for the rest.
- **Reference:** ideal band-limited resampling of the whole clip with one FFT in float64, brick wall at the
  lower Nyquist frequency. Compared on the interior (1 s skipped at each end, where the periodic reference and
  a real resampler differ), Hann-windowed spectrum of error and reference, energy summed up to 20 or 18 kHz.
  Before that, the best integer lag within +-64 samples is applied; it was 0 for every resampler.
- **Speed:** wall time of the resampling call only (input already in memory), best of 7 runs (3 for the slow
  ones), 60 s of the music at the source rate.
- **Scripts:** `bench/compare.py` (comparison, writes `bench/results/*.json`), `bench/make_table.py` (tables),
  `bench/lxsrc_bench.c` (C speed and consistency tool), `tests/lxsrc_selftest.c`,
  `tests/run_aarch64_qemu.sh`.
- **Not measured:** ARM speed. NEON was checked for correctness and bit-identity under qemu-user only, and
  emulated timings mean nothing, so there are no ARM speed numbers here. Speed on older x86 CPUs without AVX2 is
  represented by forcing the SSE2 path on this CPU; a real old CPU will be slower in absolute terms.

## Licence

MIT, see [LICENSE](LICENSE). You can use LXSRC for anything, also commercially and in closed-source software,
as long as the copyright notice and the licence text stay with it.

The optional FFTW backend (`-DLXSRC_FFTW`, not built by default) is not part of LXSRC: FFTW itself is GPL or
commercially licensed, so a closed product that enables it needs a commercial FFTW licence.
