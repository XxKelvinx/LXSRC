# LXSRC

LXSRC is my spectral audio sample rate converter. It is plain C with its own FFT, no dependencies, and it does
one thing: mono or stereo audio from one fixed rate to another, as exactly as the output format allows, and fast.
Input float32 or float64; output float32, or float64 in the profiles "max 64 bit" and "fatality". Since 1.3 there is also a
command-line tool, `lxsrc`, that reads FLAC, WAV and AIFF with its own readers and writes WAV.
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
- **64 bit (1.2):** every profile takes float64 input. The profile **"max 64 bit"** keeps the whole path in double
  from float64 input to float64 output. Since 1.6 it uses the filter of "fatality" (a 47.5 Hz Kaiser taper with
  an early release of the band edge) in double: 99.86 % "Balanced" in the HydrogenAudio SRC comparison (up to
  1.5: linear phase with a 40 Hz taper, about 99.81 %). It costs 1.3 s latency and runs at about half the speed
  of the default profile (1,000x realtime at 44.1 <-> 48 kHz on one core). See [Profile "max 64 bit"](#profile-max-64-bit).
- **Mono (1.3):** one channel in, one channel out, in every profile. Mono computes only that channel and runs at
  1.85 to 2.2 times the speed of stereo (one thread, default profile; "max 64 bit" and "fatality" use complex
  transforms for their complex filter and run mono at the speed of stereo). See [Mono](#mono).
- **Fatality (1.5):** a profile built for the "Balanced" ranking of the HydrogenAudio SRC comparison, where it
  scores 99.89 %: the filter of "max 64 bit" with transforms in double-double (about 106 bits). Since 1.6 twice as
  fast (cheaper double-double steps, longer blocks), with the same score. See [Profile "fatality"](#profile-fatality).
- **Output length (1.6):** N_in * fs_out / fs_in rounded to the nearest frame instead of rounded down, so the
  tracks of a gapless album, converted one by one, join with at most half an output frame of timing error
  instead of up to one frame early.
- **Tool (1.3):** `lxsrc in.flac -r 48000 -o out.wav`. FLAC, WAV (RF64/BW64, float, EXTENSIBLE) and AIFF/AIFF-C
  in, WAV out (float32, float64, or 16/24/32-bit integer), no library. The readers decode 179 generated test
  files bit for bit like ffmpeg. Since 1.4 it continues both ends of a file by linear prediction, so a file cut
  out of a longer signal does not ring at its ends and two converted halves join cleanly. See
  [Command-line tool](#command-line-tool).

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

### Mono

Mono (1.3) does not copy the channel into a stereo pair. The block of one real channel is packed into a complex
sequence of half the length (even samples real, odd samples imaginary), transformed with one FFT of length
Nin/2, split into the spectrum of the real block, filtered with the same taper, and brought back with one inverse
FFT of length Nout/2. That is half the transform work of stereo. The split steps are small element-wise kernels
per CPU path like the others, so mono is bit-identical across streaming, offline, threads and paths, with its own
golden hashes in the self test. "max 64 bit" (since 1.6) and "fatality" are the exception: their filter is complex
(the early release of the band edge), so they put the channel into the real part of the same complex transforms
as stereo, and mono costs as much as stereo.

Times realtime, offline, one thread pinned to one performance core, AVX2 path, 60 s synthetic signal (mono: its
left channel), best of 5 runs, `lxsrc_bench -n 1` against `-n 2`:

| Build, profile | Channels | 44.1 -> 48 | 48 -> 44.1 | 96 -> 44.1 | 44.1 -> 96 |
|---|---|---:|---:|---:|---:|
| double, default | stereo | 2178 | 2171 | 1270 | 1063 |
| | **mono** | **4211** | **4240** | **2800** | **1962** |
| | mono / stereo | 1.93 | 1.95 | 2.20 | 1.85 |
| float, default | stereo | 4301 | 4312 | 2752 | 2285 |
| | **mono** | **8828** | **8764** | **5754** | **4254** |
| | mono / stereo | 2.05 | 2.03 | 2.09 | 1.86 |
| double, "max 64 bit" (1.6) | stereo | 1000 | 986 | 505 | |
| | **mono** | **1063** | **1058** | **533** | |
| | mono / stereo | 1.06 | 1.07 | 1.06 | |

Memory per instance (private bytes of 20 instances, divided by 20): default profile, double, 1.87 MB mono against
3.20 MB stereo at 44.1 -> 48 and 2.92 against 5.25 MB at 96 -> 44.1; float build 0.99 against 1.77 MB and 1.62
against 2.96 MB; "max 64 bit" of 1.5 7.18 against 11.95 MB and 10.96 against 19.61 MB. Mono needs 55-59 % of
stereo (since 1.6 not in "max 64 bit", which uses complex transforms for mono too).

Mono against the left channel of a stereo run with the same signal in both channels (self test, 10 rate pairs
and profiles, 3 s of noise each):

| Build / output | Samples that differ | Largest difference | Error re signal | For comparison: L vs. R of the stereo run |
|---|---:|---:|---:|---:|
| double, float32 out | 0 of 1,371,006 | 0 | - | 0 differ |
| double, "max 64 bit" (1.6), float64 out (3 pairs) | 389,074 of 452,914 | 2.5e-16 | -306.9 dB | 397,683 differ |
| float build, float32 out | 1,186,588 of 1,371,006 (86.5 %) | 1.5e-7 | -131.7 dB | 1,173,622 differ |

So mono is the same filter, and its rounding differs from stereo's by about as much as the left and right channel
of one stereo run differ from each other when they carry the same signal (the stereo FFT mixes both channels in
every complex product). In the double build the difference stays around 1e-16 and disappears in the rounding to
float32 output: for these signals the float32 output of mono is bit for bit the left channel of stereo, and the
self test requires that. It is not a guarantee for every signal; a difference that happens to straddle a float32
rounding boundary changes the last bit of that sample. Accuracy is the same as stereo: passband SNR 146.3-151.6 dB,
alias residue -151.6 to -157.9 dB (double build, the tone test of the self test).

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

### Profile "max 64 bit"

**1.6: the filter of "fatality" in double.** Since 1.6 "max 64 bit" is the filter of [fatality](#profile-fatality)
(Kaiser taper 47.5 Hz, beta 27.1, early release of the band edge) computed in double: complex transforms, guard
421 ms (20 cycles), the block rules below, latency 1.27-1.28 s, about the speed of 1.5. With the site's Octave
scripts it scores 99.86 % "Balanced" (spectrogram 99.68 %, bandwidth 99.83 %, impulse frequency 99.81 %, the rest
100 %, delay 0); the linear-phase filter of 1.4 and 1.5 had about 99.81 %. The guard of 20 cycles gives a block
of 512 x 320 input frames at 96 -> 44.1 kHz, whose rounding noise keeps the impulse-frequency score at 99.81 %;
other block lengths gave 99.68-99.75 %. Mono uses complex transforms as well (the channel in the real part), so
it no longer runs at twice the speed of stereo, and it is no longer bit-identical to the left channel of a
stereo run (differences up to 2.5e-16).

**The rest of this section, the HydrogenAudio-style table and the graphs further down describe "max 64 bit" as
it was in 1.4 and 1.5**: linear phase, Kaiser taper 40 Hz, beta 32. The new filter has the same passband
accuracy (219-222 dB in the self test) and the steeper, slightly early edge of "fatality".

New in 1.2, new taper in 1.4. Float64 in, float64 out, and everything in between in double: window, taper and
twiddle tables, both transforms and the streaming buffer; there is no overlap-add, every output frame comes from
exactly one block. Settings: passband up to min(fs)/2 - 40 Hz (22010 Hz at 44.1 kHz), and over those 40 Hz a
Kaiser taper (the integral of a Kaiser window, beta 32) instead of the Planck taper of the other profiles; guard
400 ms (16 cycles of the taper), Hann edge only on the outer eighth of the guard instead of the outer half, block
length the smallest even 2^a 3^b 5^c that holds four guards (instead of the next power of two).

Why the Kaiser taper (1.4): the Planck taper is smooth, but its impulse response only decays like exp(-sqrt(t)).
In 1.2 and 1.3 "max 64 bit" used it over 100 Hz, and 0.3 s from the peak its impulse response was still near
-280 dB. The scoring scripts of the HydrogenAudio SRC comparison cut every impulse response at 0.3 s on each
side, so that rest showed up there as a stopband floor (impulse frequency 83 %), and their alias-rejection test
caught the filter at -121.6 dB while a sweep passed 22.27 kHz (68 %). The impulse response of the Kaiser taper
is the sinc times the transform of a Kaiser window: it falls to that window's sidelobe level within
beta / (pi x 40 Hz) = 0.25 s and stays there. I ported those three scoring scripts and the bandwidth score to
Python and tried variants (96 -> 44.1 kHz, float64 in and out; the bandwidth score counts how much of 6-22.05 kHz
keeps the noise level):

| Taper | Width | Impulse frequency | Alias rejection | Bandwidth |
|---|---:|---:|---:|---:|
| Planck (1.2, 1.3) | 100 Hz | 82.95 % | 67.54 % | 99.63 % |
| Planck | 200 Hz | 92.58 % | 100 % | - |
| Planck | 50 Hz | 68.29 % | 99.24 % | - |
| Kaiser, beta 36 | 80 Hz | 99.43 % | 100 % | 99.72 % |
| **Kaiser, beta 32** | **40 Hz** | **99.41 %** | **100 %** | **99.85 %** |
| Kaiser, beta 30 | 30 Hz | 89.92 % | 100 % | 99.88 % |

From 40 Hz on, the impulse-frequency score sits at the rounding floor of double precision (stopband average
-336 dB; 100 % would need -338 dB), whatever the width or beta. Below 40 Hz the main lobe of the Kaiser kernel
gets longer than the 0.3 s window of the test. The guard of 400 ms holds the main lobe (0.25 s) inside the flat
part of the window, so block length, latency and speed are those of 1.2.

The guard and window edge were chosen in 1.2, with the Planck taper: with float64 in and out the remaining error
of LXSRC is the part of the taper's impulse
response that the block edges cut off. It is largest for loud tones inside the taper. Measured at 96 -> 44.1 kHz
with 22 tones at -6 dBFS from 21.5 to 22.6 kHz, error against the same Planck filter applied to the whole signal
in one FFT, dBFS:

| Taper width | Guard (taper cycles) | Hann edge | Max error | RMS error |
|---:|---:|---|---:|---:|
| 250 Hz (default) | 13 | outer half | -114.3 | -143.8 |
| 40 Hz (max) | 13 | outer half | -135.1 | -166.1 |
| 100 Hz | 20 | outer half | -135.6 | -171.6 |
| 100 Hz | 30 | outer half | -162.3 | -194.9 |
| 100 Hz | 40 | outer half | -183.5 | -216.1 |
| 100 Hz | 30 | outer eighth | -183.1 | -214.6 |
| **100 Hz** | **40** | **outer eighth** | **-208.3** | **-239.9** |

The shorter Hann edge leaves a longer flat part of the window for the same guard and is worth about 20 dB; a
rectangular window (no edge at all) was worse for noise up to 21 kHz (-246 instead of -304 dB error at 30 cycles).
For noise band-limited to 21 kHz the error of the chosen setting is -311 dB (max) and -324 dB (RMS). In music
the default profile is already far below the float32 floor; the long guard is for signals with strong content
right at Nyquist.

HydrogenAudio-style tests ("Sample Rate Conversion Comparison", all 14 tests rebuilt in RAM), 96 -> 44.1 kHz.
LXSRC default and max get float32 in and out, "max 64 bit" float64 in and out; SoX double = libsoxr through
ffmpeg, precision 33, cutoff 0.995, float64 pipes. dB; lower is better unless noted.

| Test | LXSRC default | LXSRC max | LXSRC max 64 bit | SoX double |
|---|---:|---:|---:|---:|
| 1 Bit depth: error re signal, float64 input (format noise about -327) | -150.3 | -150.3 | **-303.6** | -213.3 |
| 1 Bit depth: error re signal, int32 input (format noise -177.5) | -150.3 | -150.3 | **-212.5** | -206.6 |
| 1 Bit depth: error re signal, float32 input (format noise -152.0) | -152.0 | -152.0 | **-186.2** | -181.5 |
| 2 Delay (output samples) | 0 | 0 | 0 | 0 |
| 8 Impulse frequency: gain at 22050 Hz | -128.5 | -156.0 | **-277.8** | -201.5 |
| 8 max gain 22050-22100 Hz | -127.9 | -130.4 | **-297.4** | -210.8 |
| 8 max gain 22.1-24 kHz | -135.4 | -149.8 | **-310.4** | -216.6 |
| 8 max gain 24-30 kHz | -164.0 | -171.7 | **-313.1** | -242.4 |
| 8 max gain 30-960 kHz | -139.5 | -131.1 | **-313.7** | -214.2 |
| 8 max gain 0.96-7.06 MHz | -123.1 | -125.6 | **-310.7** | -238.9 |
| 8 median stopband 22.1-960 kHz | -180.7 | -179.1 | **-333.9** | -323.4 |
| 9 ringing above -100 dB (ms, each side) | 13.5 | 66.4 | 91.4 | **33.2** |
| 9 ringing above -140 dB (ms, each side) | 37.9 | 175.0 | 152.6 | **48.4** |
| 10 phase, max deviation to 20 kHz (degrees) | 1.7e-7 | 4.4e-8 | **2.0e-14** | 3.5e-14 |
| 11 passband ripple 20 Hz-20 kHz (dB peak-peak) | 4.6e-8 | 2.7e-8 | **5.3e-15** | 2.5e-3 |
| 12 -0.1 / -3 / -100 dB points (Hz) | 21844 / 21898 / 22030 | 22017 / 22025 / 22046 | 22022 / 22028 / 22044 | 21968 / 21988 / 22039 |
| 3 sweep to 22 kHz: strongest artefact beside the line | -169.0 | -169.3 | -205.5 | -205.5 |
| 4 sweep to 44 kHz: level 50 ms after crossing Nyquist | -119.3 | -48.5 | -32.8 | **-119.1** |
| 4 sweep to 44 kHz: level 0.21 s after crossing Nyquist | -174.3 | -99.3 | -162.3 | **-196.4** |
| 5 aliasing: alias of a 23 kHz tone at 21.1 kHz | -244.2 | -243.2 | **-273.8** | -238.3 |
| 6 Nyquist filter: noise -3 dB point (Hz) | 21921 | 22028 | 22028 | 21985 |
| 7 intermodulation: difference to ideal, RMS (dBFS) | -158.7 | -158.7 | **-235.4** | -219.0 |
| 7 intermodulation: largest spurious line (dBFS per bin) | -179.8 | -179.8 | **-245.3** | -225.2 |
| 13 gapless: stream split vs. one piece (max difference) | 0 | 0 | 0 | 0 (python-soxr VHQ) |
| 14 alias rejection: worst component re tone, all 205 tones | -128.6 | -141.9 | **-219.4** | -214.8 |
| 14 alias rejection: worst, tones 21.5-22.6 kHz left out | -161.7 | -161.7 | **-219.4** | -214.8 |
| 14 alias rejection: median | -173.7 | -173.8 | **-226.3** | -221.7 |

- Every figure of "max 64 bit" is below -180 dB except the ringing right at Nyquist (tests 4 and 9, see below),
  and all others are at or below the SoX double values. The stopband is now 76-94 dB deeper than SoX's right
  above Nyquist (-277.8 dB at 22050 Hz) and still 10 dB deeper in the median (-333.9 dB, the rounding floor of
  double precision). The side lines of tones at the band edge (test 14, 21.5-22.6 kHz, -124 to -142 dB in the
  float32 profiles) are gone: the worst component of any tone is -219.4 dB.
- In the bit-depth rows with float32 and int32 input, what is left (-186.2 and -212.5 dB) is the input's own
  rounding noise between 22.01 and 22.05 kHz, which the ideal brick-wall reference keeps and the taper removes;
  SoX shows the same. With float64 input the error is -303.6 dB.
- Where SoX is better: the ringing. The transition is only 40 Hz wide (22010-22050 Hz), and a filter that steep
  rings at its edge frequency: the impulse response stays above -100 dB for 91 ms on each side, and a sweep that
  crosses Nyquist leaves a tone at about 22.03 kHz that is -32.8 dB 50 ms later and -162.3 dB after 0.21 s
  (SoX at precision 33 and cutoff 0.995, transition about 80 Hz: -119.1 and -196.4 dB). It is a tone above
  22 kHz; the default profile (250 Hz) rings far less (-119.3 dB after 50 ms).
- The bit-depth rows with int16/int24 input are limited by the input format for every candidate and not listed.

Speed and latency (one thread, pinned to one performance core, 60 s synthetic signal, best of 7, `lxsrc_bench`,
AVX2 path; "max 64 bit" and "fatality" timed with float64 in and out):

| Profile | 44.1 -> 48 | 48 -> 44.1 | 48 -> 96 | 96 -> 48 | 96 -> 44.1 | `lxsrc_latency_in()` | Latency measured |
|---|---:|---:|---:|---:|---:|---:|---:|
| default | 2207x | 2163x | 1234x | 1231x | 1293x | 289-373 ms | 239-334 ms |
| max | 1276x | 1287x | 582x | 574x | 649x | 1040-1380 ms | 380-756 ms |
| max 64 bit (1.6) | 1000x | 986x | 520x | 512x | 505x | 1266-1283 ms | - |
| fatality (1.6) | 243x | 226x | 146x | 177x | 157x | 1648-4100 ms | - |

"Latency measured" is the streaming test of `bench/compare.py` (1 ms chunks, one impulse); the worst case is
`lxsrc_latency_in()`. "max 64 bit" runs at 0.39-0.45x the speed of the default profile and 0.78-0.89x the speed
of max. Memory per instance: about 12 MB at 44.1 <-> 48 kHz, 20 MB at 96 -> 44.1 kHz (computed from the
allocations; measured in 1.5). The "Latency measured" column of "max 64 bit" (1000 ms) was measured with the
linear-phase filter of 1.5.

### Profile "fatality"

New in 1.5. The profile for the "Balanced" ranking of the
[HydrogenAudio SRC comparison](https://src.hydrogenaudio.org/) (96 -> 44.1 kHz), and the reason for its name: it
was built to win that ranking. Its published result (1.5.0), float64 in and out; 1.6 gives the same values with
the site's own Octave scripts run locally (which reproduce the published values exactly), and "max 64 bit"
(1.6, the same filter in double) is listed for comparison:

| Test on src.hydrogenaudio.org | Weight in "Balanced" | fatality | max 64 bit (1.6) |
|---|---:|---:|---:|
| **Overall Balanced** | | **99.89 %** | **99.86 %** |
| Spectrogram of a sweep 1 to 22 kHz | 100 | 99.68 % | 99.68 % |
| Nyquist filter (bandwidth) | 100 | 99.83 % | 99.83 % |
| Aliasing | 75 | 100 % | 100 % |
| Intermodulation difference | 60 | 100 % | 100 % |
| Impulse frequency | 60 | 100 % | 99.81 % |
| Delay | 20 | 0 samples, 100 % | 0 samples, 100 % |
| Gapless | 20 | 100 % | 100 % |
| Alias rejection | 15 | 100 % | 100 % |
| Impulse response (pre-ringing) | 0 | 16.64 % | 16.64 % |

On 2026-12-09 that was the highest Balanced value listed (next: 99.87 %); the ranking shows one decimal, so the
top dozen entries all read "99.9 %". Only the first two tests separate them: everything else is at 100 % for
every good resampler. The impulse-frequency test averages the spectrum of the impulse response from 25 kHz up in
dB and gives 100 % at -338 dB, about the rounding floor of double precision: in double ("max 64 bit") the same
filter lands at -337.4 dB (99.81 %), in double-double at -338.2 dB (100 %). That 0.19 % of one test is the whole
difference between the two profiles, 0.025 points of Balanced, for 3-4 times the computing time.

What it does differently from "max 64 bit":

- **Double-double transforms.** Every value in both FFTs is a pair of doubles hi + lo, about 106 bits. The
  windowed input is formed exactly, the spectrum is multiplied by the taper, the 1/N is a double-double
  division, and each output sample is rounded to double once. The arithmetic is the error-free one of Knuth
  and Dekker built from `+ - * /`, so it gives the same bits everywhere (see [CPU paths](#cpu-paths-and-bit-identity)).
  Since 1.6 an addition renormalises once instead of twice (its error stays below about 2^-104 of the operands,
  the bound an FFT needs), and a complex product is two exact products, one two-sum and one renormalisation per
  component instead of four DD products and two DD additions.
- **Taper:** the integral of a Kaiser window, beta 27.1, over the last 47.5 Hz below Nyquist, the same as "max 64
  bit". Guard 400 ms (19 cycles); since 1.6 core blocks of 196608 output frames (1.5: 32768, as "max 64 bit"),
  so the guards take a smaller part of each transform. Latency 1.6-4.1 s (1.5: 1.2 s). With 131072 the
  impulse-frequency score was 99.99 %, with 196608 and 262144 100 %.
- **Phase at the band edge.** A steep edge rings at its own frequency, before and after every event, and the
  spectrogram test sees that ringing after the end of its sweep. Fatality releases the band edge early: the
  group delay falls in a Gaussian step (centre 45.5 Hz below Nyquist, standard deviation 13.5 Hz) to -63.7 ms,
  so the last few dozen Hz leave the filter up to 63.7 ms early and the ringing sits in front of the event. The
  magnitude stays the Kaiser taper; below about 120 Hz under Nyquist (21.93 kHz at 44.1 kHz) the phase is zero,
  as in every other profile. The price is the pre-ringing score (16.64 %, weight 0), which sees exactly that
  early energy.
- **Only when downsampling (1.6).** Upsampling keeps the filter linear phase, as the ideal one: there is no
  aliasing at the band edge to hide, and the advance would only move tones just below the input Nyquist
  frequency in time. In the site's upsampling suite (44.1 -> 48 kHz) the 22 kHz hold at the end of its sweep
  arrived up to 40 ms early with the advance (spectrogram 99.95 %); linear phase gives 99.99 %. The same holds
  for "max 64 bit", which shares the filter.
- **How the numbers were found:** a search against the site's own Octave scoring scripts (spectrogram and
  bandwidth score, with the impulse-frequency score held at 100 % as a constraint: the whole response, main
  lobe plus advance, has to fit into the 0.3 s window that script cuts). The phase step is fitted to the sweep
  of that test. On other signals the profile is simply a very steep linear-phase filter with a slightly early
  top 100 Hz. "max 64 bit" has the same filter since 1.6 and computes it 3-4 times as fast.

Accuracy in the self test (tones up to the passband edge, float64 in and out): 219-222 dB passband SNR, alias
residue -212 to -218 dB, the same as "max 64 bit": both are at the limit of float64 output there.

**Upsampling suite (44.1 -> 48 kHz), measured with the site's scripts and test signals generated by its own
generator scripts in Octave:** spectrogram 99.99 %, impulse frequency 100 % (-330.7 dB; "max 64 bit" 99.61 %),
aliasing, image rejection, intermodulation, gapless, rejection, intersample peak, DC 100 %, delay 0. The
bandwidth ("Nyquist filter") score depends on the noise of the test file, which the site made in MATLAB: the
noise alone keeps every filter below 100 % (the best entries reach 99.55-99.57 %). Calibrated against SoX
`-b 99.95` (99.57 % on the site), fatality lands at about 99.47 % there, about **99.90 %** "Balanced" ("max 64
bit" about 99.85 %); an ideal brick-wall filter would get about 99.93 %.

Speed, one thread pinned to one performance core, 60 s synthetic signal, float64 in and out, AVX2 path:

| | 44.1 -> 48 | 48 -> 44.1 | 48 -> 96 | 96 -> 48 | 96 -> 44.1 |
|---|---:|---:|---:|---:|---:|
| fatality 1.6, stereo | 243x | 226x | 146x | 177x | 157x |
| fatality 1.6, mono | 253x | 238x | 150x | 179x | 158x |
| fatality 1.5, stereo | 124x | 122x | 79x | 80x | 80x |
| "max 64 bit" 1.6, stereo | 1000x | 986x | 520x | 512x | 505x |

Of the 1.6 gain, about half is the cheaper double-double arithmetic (block length 196608: 102x -> 152x at
96 -> 44.1 kHz in my test build), the other half the longer blocks (76x -> 102x). Mono runs at the speed of
stereo, because it uses the same complex transforms. Streaming runs at the offline speed, and the result is
bit-identical for any chunk size, thread count and CPU path. The double-double FFT is the whole cost. Odd radices
use the symmetric butterfly (inputs j and p - j share cosine and sine), and the AVX2 path runs 4 lanes with FMA
for the exact product (see [CPU paths](#cpu-paths-and-bit-identity)). Memory per instance: 46 MB at 44.1 <-> 48 kHz
and 81 MB at 96 -> 44.1 kHz in stereo (1.5: 17 and 28 MB; private bytes of 5 instances, divided by 5).

### Graphs: 32 bit and 64 bit preset

The HydrogenAudio-style tests from the table above as pictures, 96 -> 44.1 kHz, for the two presets:
**32 bit** = the default profile with float32 in and out (orange), **64 bit** = the profile "max 64 bit" with
float64 in and out (cyan). Next to them libsoxr at its highest precision in double (precision 33, cutoff 0.995,
through ffmpeg; also with float32 in and out where that matters) as the reference. All signals are made and
measured in RAM; the numbers on the pictures are the ones in the table.

**Bit depth.** Error against the exact result for 16, 24 and 32-bit integer, float32 and float64 input, with the rounding noise of
each input format as the white line. The 32 bit preset sits on the float32 floor; the 64 bit preset follows the
input down to -304 dB with float64 input.

![Bit depth](docs/img/01_bit_depth.png)

**Sweep** 0 to 22 kHz and the extended sweep to 44 kHz. Nothing beside the line in either preset; above Nyquist
the 64 bit preset (40 Hz Kaiser taper) rings longer than the 32 bit preset (250 Hz taper) and than libsoxr.

![Spectrogram](docs/img/03_spectrogram.png)
![Spectrogram, extended](docs/img/04_spectrogram_extended.png)

**Aliasing and Nyquist filter.** A 23 kHz tone over -146 dBFS/Hz noise: no alias at 21.1 kHz, and where the noise
stops.

![Aliasing](docs/img/05_aliasing.png)
![Nyquist filter](docs/img/06_nyquist_filter.png)

**Intermodulation.** 64.6 Hz + 6998 Hz, and the difference to the analytic result.

![Intermodulation](docs/img/07_intermodulation.png)
![Intermodulation, difference](docs/img/07b_intermodulation_difference.png)

**Impulse.** Frequency response, impulse response, its envelope, phase, passband and transition band.

![Impulse frequency](docs/img/08_impulse_frequency.png)
![Impulse response](docs/img/09_impulse_response.png)
![Impulse ringing envelope](docs/img/09b_impulse_ringing_envelope.png)
![Impulse phase](docs/img/10_impulse_phase.png)
![Passband](docs/img/11_impulse_passband.png)
![Passband, zoom](docs/img/11b_impulse_passband_zoom.png)
![Transition band](docs/img/12_impulse_transition.png)
![Transition band, deep](docs/img/12b_impulse_transition_deep.png)

**Gapless.** A 997 Hz sine cut at input sample 96137 into two files: each resampled alone and joined (pictures),
and as one running stream, which gives exactly the one-piece output in both presets. The pictures show the
library on its own, which takes the signal as silent outside the samples it gets, so each half rings at the cut.
The command-line tool continues both ends by linear prediction before it converts (since 1.4, see
[Command-line tool](#command-line-tool)): on the gapless test of the HydrogenAudio comparison (two tones split
into two files) the join error drops from -12.0 dB to -89.6 dB.

![Gapless sine](docs/img/13_gapless_sine.png)
![Gapless, frequency](docs/img/13b_gapless_frequency.png)

**Alias rejection.** 205 tones from 20 Hz to 48 kHz, worst spurious component of the whole output per tone.

![Alias rejection](docs/img/14_alias_rejection.png)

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
  which is 13 cycles of the transition width (52 ms at 250 Hz). The profile "max 64 bit" uses a Kaiser taper
  instead (since 1.4): `H = 1 - C(u) / C(1)` over the transition `u` from 0 to 1, with `C(u)` the integral of the
  Kaiser window `I0(2 beta sqrt(v (1 - v)))` from 0 to `u`, beta 32. `I0` comes from its power series and the
  integral from 24-point Gauss-Legendre per bin interval, with `+ - * /` only, like the other tables.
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
- Profile "max 64 bit" (float64 in and out): passband SNR 219-222 dB, alias residue -212 to -218 dB in the same
  self test (the tones themselves are computed with libm `sin()` from rounded phases, which limits what this test
  can show; the HydrogenAudio-style tests above go further down).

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
accuracy  44100 ->  48000 max64  : passband SNR  219.1 dB (tones up to 21827 Hz)
accuracy  48000 ->  44100 max64  : passband SNR  219.3 dB (tones up to 21827 Hz), alias residue -214.5 dB
accuracy  96000 ->  44100 max64  : passband SNR  220.5 dB (tones up to 21827 Hz), alias residue -217.5 dB
accuracy  48000 ->  96000 max64  : passband SNR  221.1 dB (tones up to 23761 Hz)
accuracy 192000 ->  48000 max64  : passband SNR  222.0 dB (tones up to 23761 Hz), alias residue -212.2 dB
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
long r = lxsrc_flush(s, tail);                          /* total output = N_in * 48000 / 44100, rounded */
lxsrc_destroy(s);

/* a whole buffer at once, on 4 threads (bit-identical to the streaming result) */
long nout = lxsrc_offline(44100, 48000, NULL, x, nin, y, 4);

/* 64-bit input, float32 output: any profile */
long n2 = lxsrc_push_f64(s, xd, chunk, y);              /* xd: double, interleaved */
long n3 = lxsrc_offline_f64(44100, 48000, NULL, xd, nin, y, 4);

/* 64-bit input and output: only the profiles "max 64 bit" and "fatality" (LXSRC_PROFILE_FATALITY) */
lxsrc *m = lxsrc_create_profile(96000, 44100, LXSRC_PROFILE_MAX64);
double *yd = malloc(sizeof(double) * 2 * lxsrc_max_out(m, chunk));
long k = lxsrc_push_f64_f64(m, xd, chunk, yd);           /* -1 on an instance of any other profile */
double *td = malloc(sizeof(double) * 2 * lxsrc_max_out(m, 0));
k = lxsrc_flush_f64(m, td);
lxsrc_destroy(m);
long n4 = lxsrc_offline_f64_f64(96000, 44100, LXSRC_PROFILE_MAX64, xd, nin, yd2, 4);

/* mono (1.3): one sample per frame; push, flush, max_out and the range functions then count mono frames */
lxsrc *mo = lxsrc_create_ch(44100, 48000, NULL, 1);      /* or lxsrc_create_profile_ch(fs_in, fs_out, profile, 1) */
long nm = lxsrc_push(mo, xm, chunk, ym);                 /* xm, ym: mono float */
long nm2 = lxsrc_offline_ch(44100, 48000, NULL, 1, xm, nin, ym, 4);
long nm3 = lxsrc_offline_f64_f64_ch(96000, 44100, LXSRC_PROFILE_MAX64, 1, xdm, nin, ydm, 4);
```

- `lxsrc_create()` returns NULL for invalid rates, a passband outside (0, Nyquist) or when memory runs out.
- `lxsrc_flush()` can write up to a whole block: give it room for `lxsrc_max_out(s, 0)` frames.
- `lxsrc_latency_in()` is the delay in input frames; `lxsrc_dimensions()` gives the block geometry.
- Callers with their own thread pool use `lxsrc_offline_frames()`, `lxsrc_offline_blocks()` and
  `lxsrc_offline_range(s, x, nin, y, b0, b1)`; disjoint block ranges may run at the same time on one instance.
- 64-bit output (`lxsrc_push_f64_f64()`, `lxsrc_flush_f64()`, `lxsrc_offline_f64_f64()`,
  `lxsrc_offline_range_f64_f64()`) exists only in the profiles "max 64 bit" and "fatality". Any other instance returns -1 and
  writes nothing; nothing is converted silently. float32 and float64 pushes may be mixed on one stream.
- Channels (1.3): `lxsrc_create_ch()` and `lxsrc_create_profile_ch()` take a channel count, 1 = mono, 2 or 0 =
  stereo; anything else gives NULL. The offline functions have `_ch` variants (`lxsrc_offline_ch()`,
  `lxsrc_offline_f64_ch()`, `lxsrc_offline_f64_f64_ch()`, -1 for a bad count). Everything else works on the
  instance and follows its channel count; `lxsrc_channels()` returns it. The functions without a channel argument
  are stereo, unchanged in behaviour and ABI.
- Profiles: `lxsrc_create_profile(fs_in, fs_out, LXSRC_PROFILE_DEFAULT | _SHORT | _MAX | _MAX64 | _FATALITY)`;
  `lxsrc_profile_cfg()` gives the settings of a profile, `lxsrc_profile_of()` the profile of an instance.
  `lxsrc_create()` with a `lxsrc_cfg` stays as it was (profile `LXSRC_PROFILE_CUSTOM`, float32 output).
- Configuration (`lxsrc_cfg`, all zero = default):
  - `passband_hz`: exact up to here; 0 = lower Nyquist - 250 Hz.
  - `guard_ms`: block edge guard; 0 = derived from the taper width (13 cycles).
  - `core_out`: output frames per block; 0 = 16384.

### Modes (profiles)

| Mode | Settings | Output | Latency (44.1 -> 48) | Passband SNR | Memory (double) |
|---|---|---|---:|---:|---:|
| default | all 0 | float32 | 373 ms | ~149 dB | ~3.2 MB |
| short / live | `passband_hz = 21000`, `core_out = 1024` | float32 | 40 ms | ~147 dB | ~0.4 MB |
| max | `passband_hz = fn - 40` (22010 Hz at 44.1 <-> 48) | float32 | 1380 ms | ~149 dB | ~12.7 MB |
| max 64 bit | `passband_hz = fn - 47.5`, Kaiser taper (beta 27.1), phase advance at the band edge, `guard_ms = 421`, `core_out = 32768`, short window edge, 5-smooth blocks, complex transforms | float32 or float64 | 1283 ms | ~219 dB | ~12 MB |
| fatality | as max 64 bit with `guard_ms = 400`, `core_out = 196608`, transforms in double-double | float32 or float64 | 3767 ms | ~219 dB | ~46 MB |

The latency column is `lxsrc_latency_in()`, the SNR column is from the self test (tones up to the passband
edge; float64 in and out for "max 64 bit" and "fatality"), memory is what one instance allocates (tables, FFT plans, buffers;
computed from the block sizes; 1.2 keeps the streaming input in double, which adds 2 * Nin * 4 bytes to every
profile; fatality measured, private bytes of 20 instances). The short mode costs speed: see the table above.
"max 64 bit" and "fatality" are only available through `lxsrc_create_profile()`, because their window edge,
block length and transforms are not `lxsrc_cfg` settings; they do not exist in the `-DLXSRC_F32` build.

## Command-line tool

```
lxsrc IN -o OUT.wav -r RATE [-p default|short|max|max64|fatality] [-b f32|f64|16|24|32] [--no-dither] [--no-extend]
      [-t N] [-q]
lxsrc in.flac -r 48000 -o out.wav                 # float32 WAV, default profile
lxsrc in.wav -r 44100 -b 16 -o out.wav            # 16 bit with TPDF dither
lxsrc in.aif -r 96000 -p max64 -o out.wav         # "max 64 bit": float64 WAV
lxsrc in.wav -r 44100 -p fatality -o out.wav      # "fatality": float64 WAV
ffmpeg -i in.mp3 -f wav - | lxsrc - -r 48000 -o - | ...   # stdin and stdout
```

- **Input:** FLAC, WAV (RIFF, RF64, BW64; 8 to 32-bit integer, 32/64-bit float, WAVE_FORMAT_EXTENSIBLE, also
  with the open length fields of a WAV written to a pipe) and AIFF/AIFF-C (NONE/twos, sowt, raw, fl32, fl64).
  The format is recognised from the first bytes, not from the name; FLAC may have an ID3v2 tag in front. `-`
  reads stdin. Mono stays mono and stereo stays stereo; files with more channels are refused with a message.
- **Output:** WAV, float32 by default; float64 only with `-p max64` or `-p fatality` (and the default there); 16, 24 or 32-bit
  integer with rounding and clipping (the number of clipped samples is reported), 16 bit with triangular dither
  of one step (`--no-dither` to switch it off). RF64 above 4 GiB. `-` writes to stdout.
- **Rate:** any positive integer rate in and out. If the output rate equals the input rate the samples are copied
  unchanged (only the sample format changes).
- **Threads:** the number of logical CPUs minus one by default (`-t`); the result does not depend on the thread
  count.
- **Streaming (1.6):** WAV and AIFF are read, converted and written at the same time. A reader thread decodes
  the input, the worker threads convert groups of blocks as soon as their input is there
  (`lxsrc_offline_range_f64*()`), the main thread writes them in order. From a regular file the output is written
  while the input is still being read; from a pipe without a length, once the end is known (the WAV header needs
  the length). The output is bit for bit the same as converting the whole file at once. FLAC, `--decode` and a
  conversion to the same rate read the whole input first.
- **Speed of the tool (1.6):** 300 s of stereo 96 kHz float32 WAV through stdin to 44.1 kHz, output to NUL,
  reading and decoding included: default 541x realtime with `-t 1` on one core (770x when the reader thread gets
  a second core) and 1871x with 23 threads, "max 64 bit" 348x on one core and 999x with 23 threads, "fatality"
  137x / 141x / 345x (1.5.0: 71x on one core, 235x with 23 threads). 1.5.0 default: 337x and 674x. Peak memory
  160 MB instead of 990 MB (default, one thread).
- Every decoded sample goes into the library as double (the `_f64` offline functions, `_f64_f64` for max64 and
  fatality), which holds every sample of these formats exactly.
- **Edge extrapolation (1.4):** a file is often cut out of a longer signal (a track of a gapless album, a test
  signal split in two) and does not start or end in silence. The library takes everything outside the samples
  it gets as silence, so the filter would ring at both ends, and two converted halves would not join cleanly
  again. The tool therefore continues each end by linear prediction: Burg's method, order 32, fitted on up to
  16384 frames next to that end, over the guard of the resampler (a multiple of the input step of the rate
  ratio, so the output of the file itself is contained exactly), faded out with a raised cosine over the outer
  half (computed from +, * and / only, so the bits are the same on every platform); only the frames of the file are written. Burg's reflection coefficients stay below 1 in magnitude, so the
  prediction cannot grow. An end that is digital silence over the whole fitted stretch is continued with
  silence, so such files give the same output as without it. On the gapless test of the HydrogenAudio comparison
  the join error of the two halves drops from -12.0 dB to -89.6 dB. `--no-extend` switches it off.
- **Output length (1.6):** N_in * fs_out / fs_in, rounded to the nearest frame. Output frame k lies at input
  position k * fs_in / fs_out, so a track converted on its own starts exactly where it should, and what can go
  wrong at a join is only the length of the track before it. Rounding down (up to 1.5) cut that length by up to
  one frame, so every following track started up to one output frame early: in the gapless test of the
  HydrogenAudio comparison the first file has 3287 frames at 96 kHz, 1509.97 at 44.1 kHz, and 1.5 wrote 1509, so
  the second file started 0.97 frames early. 1.6 writes 1510 (0.03 frames late). The samples are the same as
  in 1.5 for "default" (and were for the "max 64 bit" of 1.5); where the rounding goes up there is one more at
  the end.

The file readers (`tools/lxio_flac.c`, `tools/lxio_pcm.c`) are the ones of my codec LX-VOXEL, ported from C++
to C: no library, no operating-system decoder, the same on every platform. The FLAC decoder handles every subframe
type, all stereo modes, wasted bits, both Rice codings with escape partitions, 4 to 32 bits and variable block
sizes, and checks the CRC-8 of every frame header and the CRC-16 of every frame, so a damaged file is refused
instead of converted. They belong to the tool, not to the library: liblxsrc still has no dependencies and reads
no files.

How I checked them (`tests/check_readers.py`, everything generated by ffmpeg 8.1 into memory and passed through
pipes, nothing on disk):

- **Bit for bit against ffmpeg:** 179 files (82 FLAC, 68 WAV, 29 AIFF), 27,096,220 sample frames, decoded by
  the tool to float64 (`lxsrc - --decode -o -`) and by ffmpeg to `f64le`: all 179 identical, and rate and channel
  count agree with ffprobe. FLAC: 12 rates from 8 to 384 kHz, mono and stereo, 16, 24 and 32 bit, all four
  stereo modes, block sizes 16 to 65535, compression levels 0 to 12, every LPC type, prediction order 32 with
  exact Rice parameters, wasted bits, silence, full-scale noise, known and unknown total length, ID3v2 in
  front, ID3v1 behind. WAV: u8, s16, s24, s32, f32 and f64 at 11.025, 48 and 192 kHz, written to a pipe (open
  lengths) and with exact lengths, as WAVE_FORMAT_EXTENSIBLE, with odd-sized extra chunks (with pad byte)
  between `fmt ` and `data`, as RF64 and BW64. AIFF and AIFF-C: s8, s16, s24, s32 (big endian), sowt, fl32 and fl64, written to a
  pipe and with exact lengths.
- Three references are not ffmpeg's reading of the same bytes, because ffmpeg 8.1 gets them wrong: AIFF written
  to a pipe (ffmpeg reads none of its own such files; reference: the same file with the lengths filled in),
  BW64 (reference: the RF64 twin) and WAVE_FORMAT_EXTENSIBLE with fewer valid bits than the container (ffmpeg
  takes the valid bits as the sample size; reference: the same file with valid bits = container size). The RF64
  files are built by the script from ffmpeg's WAV, because ffmpeg's RF64 written to a pipe is not readable.
- **Refused inputs:** 3, 4 and 6 channels, Ogg, random bytes and an empty input end with exit code 1, a message
  and no output.
- **Conversion:** 15 checks of the output (lengths, channels, 16/24/32-bit integer, float32 and float64 WAV read
  back by ffmpeg). Mono against the left channel of stereo through the tool, 44.1 -> 48 kHz, 144,000 frames:
  0 samples differ in each of the four profiles.
- **Damaged files:** 505,675 copies of the 179 files, cut off at every length up to 1024 bytes and at spread
  points beyond, or with 1 to 8 bytes overwritten, each placed directly in front of an unreadable memory page
  (`tests/lxio_fuzz.c`): 323,399 decoded, 182,276 refused, no crash, no read past the end.
- **Above 4 GiB:** a 4,300,800,094-byte output written to a pipe is RF64 with the right `ds64` sample count.
- **AArch64:** the tool built for AArch64 and run under qemu decodes the 119 files of the quick set
  (8,510,482 frames) bit for bit like ffmpeg on x86-64.

## Building

CMake:

```
cmake -S . -B build/cmake -G Ninja -DCMAKE_BUILD_TYPE=Release   # -DLXSRC_F32=ON for single precision
cmake --build build/cmake
ctest --test-dir build/cmake
```

CMake builds the `lxsrc` tool as well (target `lxsrc_tool`, file name `lxsrc`); `-DLXSRC_BUILD_TOOL=OFF` leaves it out.

Plain make (GCC or Clang; on Windows with MinGW use `mingw32-make`):

```
make            # library, self test, benchmark, lxsrc tool (double) -> build/f64/
make PREC=f32   # single-precision transforms                        -> build/f32/
make test       # builds and runs the self test for both
make test-readers   # the tool's readers against ffmpeg (needs ffmpeg and Python 3)
make shared     # lxsrc.dll / liblxsrc.so
make fast       # opt-in: -march=native -ffast-math, not bit-identical
```

MSVC (Visual Studio 2022) works too, with CMake:

```
cmake -S . -B build/msvc -G "Visual Studio 17 2022" -A x64
cmake --build build/msvc --config Release        # or Debug
ctest --test-dir build/msvc -C Release
```

or by hand: `cl /O2 /std:c11 /fp:precise` for every file, with `/arch:AVX2` added for `src/lx_kern_avx2.c` and
`src/lx_dd_avx2.c` only;
the tool also needs `shell32.lib`.

To build it into another project, compile the ten files in `src/` with your flags, plus `-mavx2` (GCC/Clang)
or `/arch:AVX2` (MSVC) for `lx_kern_avx2.c`, and `-mavx2 -mfma` or `/arch:AVX2` for `lx_dd_avx2.c` (1.5). Do
not compile the whole project with those flags; the dispatch checks the CPU before it calls that code, but the
compiler may use AVX2 or FMA instructions anywhere in a file built with them.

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

The double-double transforms of "fatality" (1.5) are the one place where FMA is used, and there it does not change
the bits: their stages are written once (`src/lx_dd_stages.h`) and compiled as generic C with one lane and as
AVX2 with four lanes. Every lane runs the operation sequence of the generic code. The one fused operation is the
error term of the exact product, `fma(a, b, -a*b)`, and that is exactly the value Dekker's splitting computes in
the generic code, as long as no product is subnormal. Blocks with a nonzero input sample below 2^-500 go through
the generic code, and taper values below 2^-300 are zero, so that case cannot occur. The AVX2 variant is used
only when the CPU also reports FMA3; on AArch64 the generic code runs (NEON has no double-double variant yet).

What "bit-identical" means here, and how it is checked:

- Every path performs the same IEEE operations in the same order for every element; SIMD only does several
  elements at once. Complex products are written as `(ar br - ai bi, ai br + ar bi)` everywhere.
- The window, taper and twiddle tables are computed with my own sin/cos/exp built from `+ - * /` only
  (`src/lx_math.c`), not with the system libm, whose last bit differs between platforms.
- The self test checks streaming (random chunk sizes, including single frames) = offline = 3 threads = blocks
  processed out of order, every available path = generic C, and compares 64-bit hashes of the output of 14
  rate pairs and modes with recorded reference values (since 1.2 also 3 cases with float64 input and 6 rate
  pairs of the profile "max 64 bit" with float64 output; since 1.3 also 10 mono cases with float32 output and 3
  mono cases of "max 64 bit"; since 1.5 also 6 stereo and 3 mono cases of "fatality"). Those reference values match on:
  x86-64 with GCC 16.1 (MinGW-w64), Clang 19.1 (MinGW and MSVC targets) and MSVC 19.44 (`cl`), each
  with every path; GCC at `-O0` and with vectorisation switched off; AArch64 with GCC 14.2 and glibc (NEON
  and generic-only builds), run under qemu-user. Both the double and the float build. The 14 hashes of the
  float32 API are the same in 1.1.0, 1.2.0 and 1.3.0, and so are all hashes of 1.2.0 in 1.3.0. The mono hashes
  were checked on x86-64 with GCC 16.1 and MSVC 19.44 (generic, SSE2, AVX2) and on AArch64 under qemu (NEON and
  generic-only). In 1.4.0 the 9 hashes of "max 64 bit" are new (Kaiser taper), all others are those of 1.3; the
  new ones were checked on x86-64 with GCC 16.1 (`-O3` and `-O0`) and MSVC 19.44 (generic, SSE2, AVX2), and in
  1.5 on AArch64 with GCC 14.2 under qemu (NEON and generic-only), not yet with Clang. The 9 hashes of "fatality"
  (1.5) matched with GCC 16.1 and MSVC 19.44 on x86-64 (generic, SSE2, AVX2 with the double-double lanes) and with
  GCC 14.2 on AArch64 under qemu (NEON and generic-only builds). In 1.6 all hashes are new because the output
  length is rounded instead of rounded down (the self test feeds lengths where that adds a frame), those of
  "max 64 bit" also for its new filter and those of "fatality" for the cheaper double-double steps and longer
  blocks; checked on x86-64 with GCC 16.1 and MSVC 19.44 (generic, SSE2, AVX2, double and float build) and on
  AArch64 with GCC 14.2 under qemu (NEON and generic-only).
- Without `-ffp-contract=off`, the float32 build gives different bits (I checked: 0 of 14 hashes match with
  FMA contraction on AVX2). The double build happened to stay identical in that test because its 1-ulp
  differences in double rarely survive the rounding to float32 output, but that is luck, not a guarantee.
- `-DLXSRC_LIBM_TABLES` uses libm for the tables instead; that reproduces the output bits of LXSRC 1.0 exactly
  (checked on all three x86 paths).

## Limits

- **Mono or stereo**, float32 or float64 (64-bit output only in the profiles "max 64 bit" and "fatality"). More than two
  channels: one instance per channel or per pair; the tool refuses such files.
- **Mono is not always bit-identical to the left channel of stereo.** It runs the same filter through
  half-length real transforms, so its rounding differs; see [Mono](#mono) for how much.
- **Fixed rational rates only.** The block length is a multiple of `q = fs_in / gcd(fs_in, fs_out)` and the
  output block a multiple of `p`. For the usual rates that is fine. Pairs with a large prime in `p` or `q`
  (44100 -> 47999 has `p = 47999`) give huge blocks and fall back to a slow generic DFT stage for that prime.
  There is no variable-rate or drift-compensation mode.
- **Latency.** The default mode buffers a whole block: 0.3-0.4 s, up to 0.6 s for pairs like 44.1 -> 32 kHz.
  The short mode brings it to 17-60 ms at the cost of speed. libsoxr has a few ms at much lower memory; for a
  live chain where every millisecond counts, LXSRC is not the right tool.
- **Memory.** A few MB per instance in the default mode (double), half in the float build, 55-59 % of
  that for mono.
- **The tool works on whole files in memory:** the file, its samples decoded to double (8 bytes per sample) and
  the converted output. Fine for songs and albums, not for days of audio.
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
- **HydrogenAudio-style tests (profile "max 64 bit"):** a Python script outside this repository that rebuilds the
  14 tests of the HydrogenAudio "Sample Rate Conversion Comparison" page at 96 -> 44.1 kHz in RAM, with LXSRC
  through ctypes and libsoxr through ffmpeg (`aresample=44100:resampler=soxr:precision=33:cutoff=0.995:tsf=dblp`,
  float64 pipes) and python-soxr 1.0.0 (libsoxr 0.1.3-14, VHQ, float64).
- **Scripts:** `bench/compare.py` (comparison, writes `bench/results/*.json`), `bench/make_table.py` (tables),
  `bench/lxsrc_bench.c` (C speed and consistency tool, `-n 1` for mono), `tests/lxsrc_selftest.c`,
  `tests/run_aarch64_qemu.sh`, `tests/check_readers.py` and `tests/lxio_fuzz.c` (the readers of the tool).
- **Not measured:** ARM speed. NEON was checked for correctness and bit-identity under qemu-user only, and
  emulated timings mean nothing, so there are no ARM speed numbers here. Speed on older x86 CPUs without AVX2 is
  represented by forcing the SSE2 path on this CPU; a real old CPU will be slower in absolute terms.

## Licence

MIT, see [LICENSE](LICENSE). You can use LXSRC for anything, also commercially and in closed-source software,
as long as the copyright notice and the licence text stay with it.

The optional FFTW backend (`-DLXSRC_FFTW`, not built by default) is not part of LXSRC: FFTW itself is GPL or
commercially licensed, so a closed product that enables it needs a commercial FFTW licence.
