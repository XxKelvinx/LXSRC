# SPDX-License-Identifier: MIT
# LXSRC - plain Makefile (GCC or Clang, x86-64 / AArch64 / anything else with the generic path).
#
#   make              library, self test and benchmark, double precision    -> build/f64/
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
endif
ifeq (,$(findstring mingw,$(UNAME_M)))
ifeq (,$(findstring windows,$(UNAME_M)))
LDLIBS  += -lpthread
SHLIB   := liblxsrc.so
else
SHLIB   := lxsrc.dll
EXE     := .exe
endif
else
SHLIB   := lxsrc.dll
EXE     := .exe
endif

SRC_COMMON := src/lxsrc.c src/lxfft.c src/lx_cpu.c src/lx_math.c src/lx_kern_generic.c src/lx_kern_neon.c
OBJ := $(patsubst src/%.c,$(BUILD)/%.o,$(SRC_COMMON)) $(BUILD)/lx_kern_sse2.o $(BUILD)/lx_kern_avx2.o
HDR := include/lxsrc.h src/lxfft.h src/lx_kernels.h src/lx_kernels_simd.h src/lx_simd.h src/lx_variants.h

all: $(BUILD)/liblxsrc.a $(BUILD)/lxsrc_selftest$(EXE) $(BUILD)/lxsrc_bench$(EXE)

$(BUILD):
	mkdir -p $(BUILD)

$(BUILD)/%.o: src/%.c $(HDR) | $(BUILD)
	$(CC) $(CFLAGS_ALL) -fPIC -c $< -o $@

$(BUILD)/lx_kern_sse2.o: src/lx_kern_sse2.c $(HDR) | $(BUILD)
	$(CC) $(CFLAGS_ALL) $(FLAGS_SSE2) -fPIC -c $< -o $@

$(BUILD)/lx_kern_avx2.o: src/lx_kern_avx2.c $(HDR) | $(BUILD)
	$(CC) $(CFLAGS_ALL) $(FLAGS_AVX2) -fPIC -c $< -o $@

$(BUILD)/liblxsrc.a: $(OBJ)
	$(AR) rcs $@ $^

$(BUILD)/lxsrc_selftest$(EXE): tests/lxsrc_selftest.c tests/golden_f64.inc tests/golden_f32.inc tests/golden_in64_f64.inc tests/golden_in64_f32.inc tests/golden_max64.inc $(BUILD)/liblxsrc.a
	$(CC) $(CFLAGS_ALL) -Itests $< $(BUILD)/liblxsrc.a -o $@ $(LDLIBS)

$(BUILD)/lxsrc_bench$(EXE): bench/lxsrc_bench.c $(BUILD)/liblxsrc.a
	$(CC) $(CFLAGS_ALL) $< $(BUILD)/liblxsrc.a -o $@ $(LDLIBS)

shared: $(BUILD)/$(SHLIB)
$(BUILD)/$(SHLIB): $(OBJ)
	$(CC) -shared $^ -o $@ $(LDLIBS)

test:
	$(MAKE) PREC=f64 all && build/f64/lxsrc_selftest$(EXE)
	$(MAKE) PREC=f32 all && build/f32/lxsrc_selftest$(EXE)

fast:
	$(MAKE) BUILD=build/fast OPT="-O3 -march=native" EXTRA_CFLAGS="-ffast-math -ffp-contract=fast -DLXSRC_FAST_BUILD" all

clean:
	rm -rf build/f64 build/f32 build/fast

.PHONY: all shared test fast clean
