# Changelog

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
