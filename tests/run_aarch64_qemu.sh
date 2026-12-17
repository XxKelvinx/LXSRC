#!/bin/sh
# SPDX-License-Identifier: MIT
# Cross-build the self test for AArch64 and run it under qemu-user (correctness and bit-identity only; emulated
# timings mean nothing), plus the lxsrc tool. Needs aarch64-linux-gnu-gcc and qemu-aarch64. Run from the repository root:
#   sh tests/run_aarch64_qemu.sh [output-dir]
set -e
OUT=${1:-build/aarch64}
mkdir -p "$OUT"
CC=${CC:-aarch64-linux-gnu-gcc}
SRC="src/lxsrc.c src/lx_dd.c src/lx_dd_avx2.c src/lxfft.c src/lx_cpu.c src/lx_math.c src/lx_kern_generic.c src/lx_kern_sse2.c src/lx_kern_avx2.c src/lx_kern_neon.c"
FLAGS="-O3 -std=c11 -ffp-contract=off -fno-fast-math -Wall -Wextra -Iinclude -Isrc -Itests -static -pthread"
for prec in f64 f32; do
  D=""; [ "$prec" = f32 ] && D="-DLXSRC_F32"
  $CC $FLAGS $D tests/lxsrc_selftest.c $SRC -o "$OUT/lxsrc_selftest_$prec" -lm
  $CC $FLAGS $D -DLXSRC_GENERIC_ONLY tests/lxsrc_selftest.c $SRC -o "$OUT/lxsrc_selftest_${prec}_generic_only" -lm
  echo "== AArch64 $prec"; qemu-aarch64 "$OUT/lxsrc_selftest_$prec" "$2"
  echo "== AArch64 $prec, generic only"; qemu-aarch64 "$OUT/lxsrc_selftest_${prec}_generic_only" -q
done
# the command-line tool and the reader fuzz harness (tests/check_readers.py --runner "qemu-aarch64" checks them)
$CC $FLAGS -Itools tools/lxsrc_tool.c tools/lxio_flac.c tools/lxio_pcm.c $SRC -o "$OUT/lxsrc" -lm -lpthread
$CC $FLAGS -Itools tests/lxio_fuzz.c tools/lxio_flac.c tools/lxio_pcm.c -o "$OUT/lxio_fuzz" -lm
echo "== AArch64 tool"; qemu-aarch64 "$OUT/lxsrc" --version
