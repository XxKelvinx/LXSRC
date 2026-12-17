# SPDX-License-Identifier: MIT
# LXSRC 1.6.0 - plain Makefile (GCC or Clang, x86-64 / AArch64 / anything else with the generic path).
#
#   make              library, self test, benchmark, the lxsrc tool, double precision -> build/f64/
#   make PREC=f32     the same with single-precision transforms (-DLXSRC_F32) -> build/f32/
#   make test         build and run the self test for f64 and f32
#   make shared       shared library (lxsrc.dll / liblxsrc.so) for use from other languages
#   make fast         opt-in: -march=native -ffast-math, NOT bit-identical  -> build/fast/
#   make clean
#
# On Windows with MinGW use mingw32-make.
#
# The default flags keep IEEE semantics: no -ffast-math and -ffp-contract=off. Both are required for the
# bit-identity guarantee (FMA contraction would change the rounding of a*b+c).

VERSION := 1.6.0

ifeq ($(origin CC),default)
CC      := gcc
endif
PREC    ?= f64
BUILD   ?= build/$(PREC)
CSTD    ?= -std=c11
OPT     ?= -O3
WARN    ?= -Wall -Wextra
DEFS    :=
ifeq ($(PREC),f32)
DEFS    += -DLXSRC_F32
endif
CFLAGS_ALL = $(OPT) $(CSTD) -ffp-contract=off -fno-fast-math $(WARN) -Iinclude -Isrc $(DEFS) $(EXTRA_CFLAGS)
LDLIBS  ?= -lm

UNAME_M := $(shell $(CC) -dumpmachine)
ifneq (,$(findstring x86_64,$(UNAME_M)))
FLAGS_SSE2 := -msse2
FLAGS_AVX2 := -mavx2
FLAGS_AVX2_FMA := -mavx2 -mfma
endif
ifeq (,$(findstring mingw,$(UNAME_M)))
ifeq (,$(findstring windows,$(UNAME_M)))
LDLIBS  += -lpthread
SHLIB   := liblxsrc.so
else
SHLIB   := lxsrc.dll
EXE     := .exe
TOOL_LIBS := -lshell32
endif
else
SHLIB   := lxsrc.dll
EXE     := .exe
TOOL_LIBS := -lshell32
endif

SRC_COMMON := src/lxsrc.c src/lx_dd.c src/lxfft.c src/lx_cpu.c src/lx_math.c src/lx_kern_generic.c src/lx_kern_neon.c
OBJ := $(patsubst src/%.c,$(BUILD)/%.o,$(SRC_COMMON)) $(BUILD)/lx_kern_sse2.o $(BUILD)/lx_kern_avx2.o $(BUILD)/lx_dd_avx2.o
HDR := include/lxsrc.h src/lxfft.h src/lx_kernels.h src/lx_kernels_simd.h src/lx_simd.h src/lx_variants.h src/lx_dd.h src/lx_dd_stages.h
# the command-line tool and its file readers (not part of the library)
TOOL_SRC := tools/lxsrc_tool.c tools/lxio_flac.c tools/lxio_pcm.c
LXIO_SRC := tools/lxio_flac.c tools/lxio_pcm.c

all: $(BUILD)/liblxsrc.a $(BUILD)/lxsrc_selftest$(EXE) $(BUILD)/lxsrc_bench$(EXE) $(BUILD)/lxsrc$(EXE) $(BUILD)/lxio_fuzz$(EXE)

$(BUILD):
	mkdir -p $(BUILD)

$(BUILD)/%.o: src/%.c $(HDR) | $(BUILD)
	$(CC) $(CFLAGS_ALL) -fPIC -c $< -o $@

$(BUILD)/lx_kern_sse2.o: src/lx_kern_sse2.c $(HDR) | $(BUILD)
	$(CC) $(CFLAGS_ALL) $(FLAGS_SSE2) -fPIC -c $< -o $@

$(BUILD)/lx_kern_avx2.o: src/lx_kern_avx2.c $(HDR) | $(BUILD)
	$(CC) $(CFLAGS_ALL) $(FLAGS_AVX2) -fPIC -c $< -o $@

$(BUILD)/lx_dd_avx2.o: src/lx_dd_avx2.c $(HDR) | $(BUILD)
	$(CC) $(CFLAGS_ALL) $(FLAGS_AVX2_FMA) -fPIC -c $< -o $@

$(BUILD)/liblxsrc.a: $(OBJ)
	$(AR) rcs $@ $^

$(BUILD)/lxsrc_selftest$(EXE): tests/lxsrc_selftest.c tests/golden_f64.inc tests/golden_f32.inc tests/golden_in64_f64.inc tests/golden_in64_f32.inc tests/golden_max64.inc tests/golden_mono_f64.inc tests/golden_mono_f32.inc tests/golden_mono_max64.inc tests/golden_fatality.inc tests/golden_mono_fatality.inc $(BUILD)/liblxsrc.a
	$(CC) $(CFLAGS_ALL) -Itests $< $(BUILD)/liblxsrc.a -o $@ $(LDLIBS)

$(BUILD)/lxsrc_bench$(EXE): bench/lxsrc_bench.c $(BUILD)/liblxsrc.a
	$(CC) $(CFLAGS_ALL) $< $(BUILD)/liblxsrc.a -o $@ $(LDLIBS)

$(BUILD)/lxsrc$(EXE): $(TOOL_SRC) tools/lxio.h $(BUILD)/liblxsrc.a
	$(CC) $(CFLAGS_ALL) -Itools $(TOOL_SRC) $(BUILD)/liblxsrc.a -o $@ $(LDLIBS) $(TOOL_LIBS)

$(BUILD)/lxio_fuzz$(EXE): tests/lxio_fuzz.c $(LXIO_SRC) tools/lxio.h | $(BUILD)
	$(CC) $(CFLAGS_ALL) -Itools tests/lxio_fuzz.c $(LXIO_SRC) -o $@ $(LDLIBS)

shared: $(BUILD)/$(SHLIB)
$(BUILD)/$(SHLIB): $(OBJ)
	$(CC) -shared $^ -o $@ $(LDLIBS)

test:
	$(MAKE) PREC=f64 all && build/f64/lxsrc_selftest$(EXE)
	$(MAKE) PREC=f32 all && build/f32/lxsrc_selftest$(EXE)

# the readers of the tool against ffmpeg (needs ffmpeg and Python 3; everything stays in memory)
test-readers:
	$(MAKE) PREC=f64 all && python3 tests/check_readers.py --tool build/f64/lxsrc$(EXE) --fuzz build/f64/lxio_fuzz$(EXE)

fast:
	$(MAKE) BUILD=build/fast OPT="-O3 -march=native" EXTRA_CFLAGS="-ffast-math -ffp-contract=fast -DLXSRC_FAST_BUILD" all

clean:
	rm -rf build/f64 build/f32 build/fast

.PHONY: all shared test test-readers fast clean
