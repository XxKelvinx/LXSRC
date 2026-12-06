# Changelog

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
