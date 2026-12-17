# Changelog

## 1.6.0 - 2026-12-09

1.5.1 was not released on its own; its changes (the streaming tool, below) are part of 1.6.0.

### Profile "max 64 bit": the filter of "fatality" in double
- "max 64 bit" now uses the filter of "fatality" (Kaiser taper 47.5 Hz, beta 27.1, early release of the band
  edge) and computes it in double with complex transforms (mono with the channel in the real part, stereo packed
  as before). Up to 1.5 it was linear phase with a Kaiser taper of 40 Hz (beta 32).
- Guard 20 cycles of the taper (421 ms); latency 1266-1283 ms instead of 1200 ms. The impulse-frequency test of
  src.hydrogenaudio.org measures the rounding noise of the impulse response (100 % at -338 dB); in double it
  depends on the block length, and this guard (window 512 * 320 = 163840 input frames at 96 -> 44.1 kHz) gave
  the best value of the lengths tried (99.81 %; others 99.68-99.75 %).
- Result with the site's Octave scripts, float64 in and out: **99.86 %** Balanced (1.5: about 99.81 %).
  Spectrogram 99.68 %, bandwidth 99.83 %, impulse frequency 99.81 %, aliasing, intermodulation, gapless, alias
  rejection 100 %, delay 0, pre-ringing 16.64 %.
- Speed about as in 1.5 (96 -> 44.1 kHz stereo, one thread: 505x in `lxsrc_bench`). Mono no longer runs at
  twice the speed of stereo and is no longer bit-identical to the left channel of a stereo run (differences up
  to 2.5e-16, -307 dB); every CPU path, chunk size and thread count still gives the same bits. New golden hashes.

### Profile "fatality": twice as fast, same result
- Cheaper double-double steps: an addition renormalises once instead of twice (one two_sum of the high parts,
  the low parts added in double; error below about 2^-104 of the operands, the bound an FFT needs), and a
  complex product is two exact products, one two_sum and one renormalisation per component instead of four DD
  products and two DD additions. Scalar and AVX2 lanes still run the same operations (bit-identical).
- Core blocks of 196608 output frames instead of 32768: the guards take a smaller part of each transform.
  Latency 1.6-4.1 s instead of 1.2 s; memory per instance 46 MB at 44.1 <-> 48 kHz and 81 MB at
  96 -> 44.1 kHz instead of 17 and 28 MB. With
  131072 the impulse-frequency score of the site was 99.99 %, with 196608 100 %.
- Result with the site's Octave scripts unchanged: **99.89 %** Balanced (99.8894; spectrogram 99.68 %, bandwidth
  99.83 %, all others 100 %, delay 0, pre-ringing 16.64 %).
- Speed, 96 -> 44.1 kHz stereo, one thread, AVX2: 80x -> 157x realtime (`lxsrc_bench`; 44.1 -> 48 kHz 124x ->
  243x); the tool on 300 s of stereo 96 kHz WAV: 71x -> 137x on one core, 235x -> 345x with 23 threads.
- New golden hashes.

### "fatality" and "max 64 bit": linear phase when upsampling
- The early release of the band edge is used only when downsampling. Upsampling has no aliasing to hide at the
  band edge; there the advance only moved tones just below the input Nyquist frequency in time (the 22 kHz hold
  of the upsampling suite of src.hydrogenaudio.org arrived up to 40 ms early). Upsampling is linear phase now,
  as the ideal filter. Upsampling suite (44.1 -> 48 kHz) with the site's scripts: spectrogram 99.95 -> 99.99 %,
  all other scores 100 % except the bandwidth score (about 99.47 % calibrated to the site's test noise) and the
  impulse score of "max 64 bit" (99.61 %): about 99.90 % "Balanced" for fatality, 99.85 % for "max 64 bit".
  Downsampling is unchanged (99.8894 % and 99.8643 %). New golden hashes for the upsampling cases.

### Output length rounded to the nearest frame
- Total output = N_in * fs_out / fs_in rounded to the nearest integer instead of rounded down, in
  `lxsrc_flush*()`, `lxsrc_offline*()`, `lxsrc_offline_frames()` and the tool. Output frame k lies at input
  position k * fs_in / fs_out, so tracks converted one by one and played back to back are off only by the
  rounding of the length before them: rounding down made every following track start up to one output frame
  early (gapless test of the HydrogenAudio comparison: 3287 frames at 96 kHz = 1509.97 at 44.1 kHz, 1.5 wrote
  1509, the second file started 0.97 frames early), rounding gives at most half a frame (here 1510, 0.03 late).
- The samples are unchanged; where the rounding goes up there is one more frame at the end. Checked against the
  1.5 tool for "default" and the "max 64 bit" of 1.5 on the 11 input files of the comparison at 4 rates each:
  identical up to the new last frame. The golden hashes change because the self test uses lengths where a frame is added.
  `lxsrc_max_out()` is unchanged and still enough.

### Tool: edge extrapolation could blow up (fix)
- The linear prediction that continues each end of a file (1.4) grew without bound on some signals although
  Burg's method is stable in exact arithmetic: on noise-free tones the coefficients beyond order 2 per tone were
  fitted to rounding noise (gapless test files: continuation 1e5-1e15), and a sweep starting at 1 Hz (upsampling
  suite of the HydrogenAudio comparison, 44.1 -> 48 kHz) made the whole output reach 1e136 with "max 64 bit" and
  "fatality" (1.5 as well). Now the recursion stops once the fitted stretch is predicted to the rounding level,
  and if the continuation still exceeds 8 times the peak of that stretch, the poles are pulled inward step by step
  (or the end is continued with silence). The downsampling scores are unchanged (fatality 99.8894 %, max 64 bit
  99.8643 %; gapless join error now -222 dB).

### Tool: streaming (was 1.5.1)
- **Streaming:** WAV and AIFF are read, converted and written at the same time. A reader thread decodes the
  input into chunks, the worker threads (`-t`) convert groups of blocks as soon as their input is there, with
  `lxsrc_offline_range_f64*()`, and the main thread writes the results in order. Memory stays bounded: chunks
  nobody needs any more are reused, and the reader waits when it is far enough ahead. FLAC, `--decode` and a
  conversion to the same rate still read the whole input first.
- The streaming itself changes no byte: compared against the 1.5.0 tool (with the fix below) in 629 cases, all 119 reader variants of
  `tests/check_readers.py --quick` with four settings each through stdin, 73 cases of WAV, FLAC and AIFF with
  every profile and output format, and 80 cases with regular files as input (where the output is written while
  the input is still being read); GCC and MSVC.
- **Fix: the same edge extrapolation on every platform.** Its raised-cosine fade used libm's `cos()`, whose last
  bit differs between glibc and the Windows runtime, so "max 64 bit" and "fatality" gave other bits on Linux
  than on Windows for files that do not start and end in silence. The fade is now computed from +, * and /
  only; the tool gives the same bytes on x86-64 Windows and on AArch64 Linux (qemu). This changes the last bits
  of such files against 1.5.0 (by up to about 1e-15 of the fade, far below anything audible).
- `lxio_locate()` and `lxio_span_decode()` in the readers: the position of the samples from the first bytes of a
  WAV or AIFF file, with the same chunk rules as the whole-file readers.
- Smaller things on the way: the readers can leave room around the audio (`lxio_pcm.room`) so the whole-file path
  continues the edges in place instead of copying the signal; a regular file is read in one piece, a pipe with a
  WAV or AIFF length in its header into a buffer of that size; vectorisable loops for little-endian float and
  16/24/32-bit samples; float output of the same width is written without a per-sample conversion.
  `tests/lxio_fuzz.c` asks for room on every other decode and writes into it.

## 1.5.0 - 2026-12-09

1.4.0 was not released on its own; its changes (below) are part of 1.5.0.

### New profile "fatality"
- `LXSRC_PROFILE_FATALITY`, in the tool `-p fatality`: the profile for the "Balanced" ranking of the HydrogenAudio
  SRC comparison (src.hydrogenaudio.org, 96 -> 44.1 kHz). Result there, float64 in and out: **99.89 %**
  Balanced (spectrogram 99.68 %, Nyquist filter 99.83 %, aliasing, intermodulation, impulse frequency, gapless
  and alias rejection 100 %, delay 0 samples; pre-ringing 16.64 %, which has weight 0 in "Balanced").
- Transforms in double-double, about 106 bits: the windowed input is formed exactly (product of two doubles as
  hi + lo), both FFTs run in double-double arithmetic (error-free transforms after Knuth and Dekker), the 1/N
  is a double-double division, and each output sample is rounded to double once. Twiddles come from the exact
  rational angle (octant reduction in integers, Taylor series in double-double, addition theorem).
- Taper: the integral of a Kaiser window (beta 27.1) over the last 47.5 Hz below Nyquist. Guard 400 ms
  (19 cycles of the taper), block geometry as "max 64 bit", latency 1200 ms.
- Phase at the band edge: the group delay falls in a Gaussian step (centre 45.5 Hz below Nyquist, standard
  deviation 13.5 Hz) to -63.7 ms, so the last few dozen Hz leave the filter up to 63.7 ms early and the ringing
  of the steep edge sits before an event instead of around it. The magnitude is unchanged; below about 120 Hz
  under Nyquist the phase is zero (linear phase, no delay) as in every other profile.
- The parameters come from a search against the site's own Octave scoring scripts (spectrogram and bandwidth
  score, with the impulse-frequency score held at 100 % as a constraint). The phase step trades the
  pre-ringing score for the spectrogram score; for music the region concerned lies above 21.9 kHz at 44.1 kHz.
- Bit-identical on every CPU path and platform like the other profiles; 9 new golden hashes (6 stereo, 3 mono).
  Mono uses the same complex transforms as stereo and gives exactly the left channel of a stereo run.
  Double build only (`lxsrc_create_profile()` returns NULL with `-DLXSRC_F32`).

### Double-double FFT: speed
- Odd radices (3, 5, 7, ... up to 63) use the symmetric butterfly (inputs j and p - j share cosine and sine)
  instead of the O(p^2) DFT: about half the operations.
- AVX2 + FMA path with 4 lanes. Every lane runs the operation sequence of the scalar code; the one fused
  operation is the error term of the exact product (`fma(a, b, -a*b)`), which equals Dekker's splitting result
  of the generic path as long as no product is subnormal. Blocks with an input sample below 2^-500 (other than
  zero) go through the generic code, and taper values below 2^-300 are set to zero, so that case never comes up.
  The AVX2 path needs FMA3 as well (checked separately); without it the generic code runs.
- FFT plans: every twiddle of every stage is read from one table of W_n, so building the plans takes 4.5 ms
  instead of 64 ms (96 -> 44.1 kHz).
- 96 -> 44.1 kHz stereo, one thread, AVX2: 13.5x -> 80x realtime against the first version of the profile; the
  generic path went from 13.5x to 21x (odd radices). Output bits unchanged by these steps.

### Other
- `lxsrc_bench -m fatality`.
- `tests/run_aarch64_qemu.sh` builds the double-double files as well.

## 1.4.0 - 2026-12-09 (part of 1.5.0)

### Profile "max 64 bit": Kaiser taper
- The taper of "max 64 bit" is now the integral of a Kaiser window (beta 32) over 40 Hz below Nyquist instead
  of the Planck taper over 100 Hz. Its impulse response falls to the window's sidelobe level within about
  0.25 s; the Planck kernel only decays like exp(-sqrt(t)), so at 100 Hz width it was still near -280 dB where
  a 0.6 s window cuts it. The tables are computed with `+ - * /` only (I0 by its power series, the integral by
  24-point Gauss-Legendre per bin), so the output stays bit-identical across platforms and CPU paths.
- Passband up to fn - 40 Hz (22010 Hz at 44.1 kHz) instead of fn - 100 Hz. Guard 400 ms as before (16 cycles of
  the 40 Hz taper), so latency, block length and speed are unchanged.
- Measured with Python ports of the scoring scripts of the HydrogenAudio SRC comparison (96 -> 44.1 kHz,
  float64 in and out): impulse frequency 82.95 % -> 99.43 % (average stopband -280.4 -> -336.1 dB), alias
  rejection 67.54 % -> 100 % (the worst copy was -121.6 dB at the band edge; now no copy rises above the
  analysis floor, at least -189.8 dB), bandwidth 99.63 % -> 99.85 %.
- New output bits for "max 64 bit": its 9 golden hashes (6 stereo, 3 mono) are new. All other profiles give the
  same bits as 1.3.x.

### Tool: edge extrapolation
- `lxsrc` continues each end of the file by linear prediction (Burg, order 32, fitted on up to 16384 frames
  next to that end) over the guard of the resampler, faded out over its outer half, and writes only the frames
  of the file itself. A file that does not start or end in silence (a track cut from a gapless album, a signal
  split in two) no longer rings at its ends, and two converted halves join cleanly again: the gapless test of
  the HydrogenAudio comparison goes from 0.4 % (join error -12 dB) to 100 % (-89.6 dB). An end that is digital
  silence over the whole fitted stretch is continued with silence, so files with silent ends give the same
  output as before.
  `--no-extend` switches it off.
- The library is unchanged here: `lxsrc_offline*()` and streaming still treat the signal as silent outside
  the given samples.

## 1.3.1 - 2026-12-07

### Build
- CMake with MSVC: the tool `lxsrc.exe` now writes `lxsrc_tool.pdb`. Before, in a shared build
  (`-DBUILD_SHARED_LIBS=ON`, Debug or RelWithDebInfo) it and `lxsrc.dll` wrote the same `lxsrc.pdb`.
- Checked with Visual Studio 2022 (MSVC 19.44, CMake generator "Visual Studio 17 2022", x64), Release and
  Debug, static and shared, also `LXSRC_F32` and `LXSRC_GENERIC_ONLY`, and with plain `cl` as the README
  describes: every target builds without warnings, the self test passes (all golden hashes, including mono),
  `tests/check_readers.py` passes with the MSVC tool, and the tool's output is bit-identical to the GCC build
  (44.1 -> 48 kHz and 96 -> 44.1 kHz, mono and stereo, every profile).
- README: the MSVC build commands, including `shell32.lib` for the tool.

### Unchanged
- Library code and output bits; only the version (1.3.1) changes in `lxsrc_build_info()`.

## 1.3.0 - 2026-12-07

### Mono
- Mono in and out in every profile, including "max 64 bit", for float32 and float64 input, streaming, offline,
  `lxsrc_offline_range*()` and threads: `lxsrc_create_ch()`, `lxsrc_create_profile_ch()` (1 = mono, 2 or 0 =
  stereo, anything else NULL), `lxsrc_offline_ch()`, `lxsrc_offline_f64_ch()`, `lxsrc_offline_f64_f64_ch()`,
  `lxsrc_channels()`. Push, flush, max_out and the range functions follow the channel count of the instance.
  `LXSRC_HAVE_MONO_API`.
- Mono computes one channel only: the real block is packed into a complex sequence of half the length, so both
  transforms are half as long (two new element-wise split kernels per CPU path). Measured on one
  core (AVX2): 1.85-2.20x the stereo speed in the default profile (double 4211x against 2178x realtime at
  44.1 -> 48 kHz, float 8828x against 4301x), 2.00-2.57x in "max 64 bit". Memory per instance 55-59 % of stereo.
- Mono is the same filter as stereo but not bit-identical to the left channel of a stereo run by design (the
  stereo FFT mixes both channels in every complex product). Self test, same signal in L and R: double build with
  float32 output identical in all 1,371,006 samples; "max 64 bit" with float64 output at most 2.8e-16 apart
  (-305.3 dB), float build at most 1.5e-7 (-131.7 dB), the same size as the difference between L and R of the
  stereo run itself. Mono accuracy in the self test: passband SNR 146.3-151.6 dB, alias residue -151.6 to
  -157.9 dB (double build).

### Command-line tool `lxsrc`
- `lxsrc IN -o OUT.wav -r RATE [-p default|short|max|max64] [-b f32|f64|16|24|32] [--no-dither] [-t N]`.
  FLAC, WAV (RIFF, RF64, BW64, integer and float, WAVE_FORMAT_EXTENSIBLE, open lengths of a pipe) and
  AIFF/AIFF-C (NONE/twos, sowt, raw, fl32, fl64) in, recognised from the first bytes (FLAC also behind ID3v2),
  stdin and stdout with `-`. Mono stays mono, stereo stays stereo, more channels are refused. WAV out: float32
  (default), float64 (only with max64, its default), 16/24/32-bit integer with clipping (counted), 16 bit with
  TPDF dither; RF64 above 4 GiB. Same rate in and out: samples copied unchanged. Threads: logical CPUs - 1.
- The readers are the ones of LX-VOXEL, ported from C++ to C (`tools/lxio_flac.c`, `tools/lxio_pcm.c`); they
  belong to the tool, the library stays without dependencies. Additions: AIFF written to a pipe (zero lengths)
  is read to the end of the file, like such WAVs.
- `tests/check_readers.py` (`make test-readers`): 179 files generated by ffmpeg 8.1 in memory (82 FLAC, 68 WAV,
  29 AIFF, 27,096,220 frames) decoded bit-identically to ffmpeg's float64 output; 6 refused inputs; 15 output
  checks; 505,675 damaged copies in front of an unreadable page (`tests/lxio_fuzz.c`): 323,399 decoded,
  182,276 refused, no crash; one RF64 output above 4 GiB. The AArch64 tool under qemu decodes the 119 files of
  the quick set identically.

### Unchanged
- All golden hashes of 1.2.0 (14 float32 API, 3 float64 input, 6 "max 64 bit", double and float build) are
  unchanged; the stereo code path is untouched.

### Tests and tools
- Self test: mono cases (10 rate pairs and profiles, 3 of "max 64 bit"): every path, random-chunk and
  single-frame streaming, threads, ranges (float and double ranges mixed), float values as double, profile
  instances, golden hashes, comparison with the stereo left channel, mono accuracy and alias tests, API checks of
  the channel argument. Passes with GCC 16.1 on x86-64 (generic, SSE2, AVX2) and GCC 14.2 for AArch64 under qemu
  (NEON and generic-only, double and float build).
- `lxsrc_bench -n 1` (mono). `tests/check_readers.py`, `tests/lxio_fuzz.c`, `make test-readers`; the AArch64
  script builds the tool too.
- Version 1.3.0 in the header, `lxsrc_build_info()`, CMake and Makefile.

## 1.2.0 - 2026-12-07

### Documentation
- README: graphs of all 14 HydrogenAudio-style tests (96 -> 44.1 kHz) for the 32 bit preset (default, float32
  in/out) and the 64 bit preset (max 64 bit, float64 in/out) next to libsoxr, in `docs/img/`.

### 64-bit input and output
- 64-bit float input for every profile: `lxsrc_push_f64()`, `lxsrc_offline_f64()`, `lxsrc_offline_range_f64()`
  (double in, float32 out). float32 values passed as double give exactly the bits of the float32 API (self test).
- New profile `LXSRC_PROFILE_MAX64` ("max 64 bit"), the only one with 64-bit output: `lxsrc_create_profile()`,
  `lxsrc_push_f64_f64()`, `lxsrc_flush_f64()`, `lxsrc_offline_f64_f64()`, `lxsrc_offline_range_f64_f64()`.
  64-bit output on any other instance returns -1 and writes nothing; there is no silent conversion. The
  `-DLXSRC_F32` build has no such profile (`lxsrc_create_profile()` returns NULL).
- Profile "max 64 bit": passband up to min(fs)/2 - 100 Hz (21950 Hz at 44.1 kHz, the -0.1 dB point of libsoxr at
  precision 33 / cutoff 0.995), guard 400 ms (40 taper cycles instead of 13), Hann edge on the outer eighth of the
  guard instead of the outer half, block length 5-smooth instead of a power of two. Measured at 96 -> 44.1 kHz
  (HydrogenAudio-style tests, float64 in/out): resampling error -303.6 dB re signal on 64-bit noise, stopband
  -196.9 dB or lower above 22050 Hz, worst alias/spurious component -219.4 dB re tone, intermodulation
  difference -235.4 dBFS RMS; self test: passband SNR 219-223 dB, alias residue -212.2 to -217.5 dB. Price: latency
  1.2 s (`lxsrc_latency_in()`, every rate pair tested), 0.42-0.51x the speed of the default profile and
  0.84-0.90x the speed of max (AVX2, one core), about 12-20 MB per instance. Still behind libsoxr in double: the
  ringing after a sweep crosses Nyquist (-75.5 dB 50 ms later, SoX -119.1 dB) and the stopband right above
  Nyquist (-196.9 against -210.8 dB). See README.
- Profiles are part of the API now: `lxsrc_profile_cfg()` gives the parameters of DEFAULT, SHORT, MAX and MAX64
  (the same values `bench/compare.py` and the self test used before), `lxsrc_profile_of()`.
- `lxsrc_cfg` is unchanged (no ABI change for existing callers); the profile is chosen through
  `lxsrc_create_profile()` instead of a new field.

### Unchanged
- The float32 API gives the same bits as 1.1.0: all 14 golden hashes (double and float build) are unchanged.

### Internals
- The streaming input buffer is double now (float input is widened exactly), so float32 and float64 pushes can
  be mixed on one stream. One instance needs 2 * Nin * 4 bytes more (about 150 KB at 44.1 -> 48 kHz default).
- Two element-wise kernels per CPU path (`window_d`, `to_double`).

### Tests and tools
- Self test: 64-bit input (bit-identity with the float32 API, CPU paths, streaming, threads, ranges, 3 golden
  hashes per precision), profile "max 64 bit" (6 rate pairs, every path, random-chunk and single-frame
  streaming, threads, ranges, golden hashes, accuracy floor 180 dB), API checks of the 64-bit output rule.
  Passes with GCC 16.1 (-O3, -O0, without vectorisation), Clang 19.1 (MinGW and MSVC targets), MSVC 19.44 on
  x86-64 (generic, SSE2, AVX2), and GCC 14.2 for AArch64 under qemu 10.0 (NEON and generic-only builds).
- `lxsrc_bench -m max64`, `bench/compare.py` candidate "LXSRC f64 max64" (float64 synthetic signals) and its
  streaming latency.

## 1.1.0 - 2026-12-06

First release as a standalone repository.

### CPU paths
- One build carries every path of its architecture and picks one at run time: generic C, SSE2 and AVX2 on
  x86-64, NEON on AArch64, generic C everywhere else. `LXSRC_CPU=generic|sse2|avx2|neon` or `lxsrc_set_cpu()`
  force a path for testing.
- Hand-written SIMD FFT stages (radix 2/3/4/5/7, plus a transposing first radix-4 stage) through a small vector
  layer (`src/lx_simd.h`). All paths give the same output bits.
- The 128-bit x86 path needs only SSE2, so every x86-64 CPU gets it. An SSE4.2 build of the same code was measured
  and was not faster.
- No FMA in the AVX2 path: measured gain 0-7 %, and it would break bit-identity.

### Bit-identity
- Window, taper and twiddle tables come from the library's own sin/cos/exp built from basic IEEE operations
  (`src/lx_math.c`), so the output no longer depends on the platform's libm. Golden hashes in the self test are
  identical on x86-64 (GCC 16, Clang 19, MSVC 19.44) and AArch64 (GCC 14, under qemu).
- `-DLXSRC_LIBM_TABLES` reproduces the output bits of 1.0 exactly (verified on all paths).
- Builds with x87 excess precision (`FLT_EVAL_METHOD != 0`) are refused at compile time.

### Code
- C99 `complex` replaced by interleaved re/im arrays; builds with MSVC now.
- `lxsrc_create()` validates its arguments and returns NULL on bad rates, a passband outside (0, Nyquist) or
  out-of-memory (taken from the Astral copy of 1.0). `lxsrc_destroy(NULL)` is allowed.
- New: `lxsrc_dimensions()`, CPU API (`lxsrc_cpu_*`, `lxsrc_set_cpu*`), `lxsrc_build_info()`.
- `lxsrc_offline()` uses native threads (Win32 or pthreads) instead of OpenMP and gives each thread one contiguous
  range, so scratch memory is allocated once per thread instead of once per block.
- Fix: `lxsrc_flush()` computed the total output length with a 32-bit `long` on Windows and overflowed after about
  4.5 minutes of 44.1 -> 48 kHz streaming.
- Fix: the internal `MEM_FREE` macro collided with `winnt.h`; renamed.

### Repository
- `include/`, `src/`, `tests/`, `bench/`, CMake and a plain Makefile, self test without input files, file/synthetic
  benchmark tool (the old `test.c`), comparison script against other resamplers.
- MIT licence.

## 1.0.x - 2026-11 (inside LX-VOXEL)
- `-DLXSRC_F32` runs the built-in FFT in single precision (before, F32 needed FFTW).
- Block API for callers with their own threads: `lxsrc_offline_frames()`, `lxsrc_offline_blocks()`,
  `lxsrc_offline_range()`.
- `_aligned_malloc` on Windows.

## 1.0 - 2026-11-20
- Spectral block resampler with Planck taper, stereo in one complex FFT, rational grids, streaming bit-identical
  to offline, own mixed-radix FFT `lxfft`. Makefile targets `fast`, `det`, `lib`; `test.c`.
