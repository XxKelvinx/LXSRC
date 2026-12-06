# SPDX-License-Identifier: MIT
cmake_minimum_required(VERSION 3.16)
project(lxsrc VERSION 1.1.0 LANGUAGES C)

option(LXSRC_F32 "Single-precision transforms (faster, about 135 dB)" OFF)
option(LXSRC_GENERIC_ONLY "Build only the portable C path (no SIMD variants)" OFF)
option(LXSRC_BUILD_TESTS "Build the self test" ON)
option(LXSRC_BUILD_BENCH "Build the benchmark tool" ON)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE Release CACHE STRING "" FORCE)
endif()

set(LXSRC_SOURCES
  src/lxsrc.c src/lxfft.c src/lx_cpu.c src/lx_math.c
  src/lx_kern_generic.c src/lx_kern_sse2.c src/lx_kern_avx2.c src/lx_kern_neon.c)
add_library(lxsrc ${LXSRC_SOURCES})
target_include_directories(lxsrc PUBLIC $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include> $<INSTALL_INTERFACE:include>
                                 PRIVATE src)
set_target_properties(lxsrc PROPERTIES C_STANDARD 11 C_STANDARD_REQUIRED ON POSITION_INDEPENDENT_CODE ON
                                       WINDOWS_EXPORT_ALL_SYMBOLS ON)
if(LXSRC_F32)
  target_compile_definitions(lxsrc PUBLIC LXSRC_F32)
endif()
if(LXSRC_GENERIC_ONLY)
  target_compile_definitions(lxsrc PRIVATE LXSRC_GENERIC_ONLY)
endif()

# IEEE semantics are part of the bit-identity guarantee: no fast-math, no FMA contraction.
if(MSVC)
  target_compile_options(lxsrc PRIVATE /fp:precise)
  target_compile_definitions(lxsrc PRIVATE _CRT_SECURE_NO_WARNINGS)
else()
  target_compile_options(lxsrc PRIVATE -ffp-contract=off -fno-fast-math -Wall -Wextra)
endif()

# Per-file instruction sets for the x86-64 variants (the CPU is checked at run time before they are used).
if(CMAKE_SYSTEM_PROCESSOR MATCHES "^(x86_64|AMD64|amd64|x64)$")
  if(MSVC)
    set_source_files_properties(src/lx_kern_avx2.c PROPERTIES COMPILE_OPTIONS "/arch:AVX2")
  else()
    set_source_files_properties(src/lx_kern_sse2.c PROPERTIES COMPILE_OPTIONS "-msse2")
    set_source_files_properties(src/lx_kern_avx2.c PROPERTIES COMPILE_OPTIONS "-mavx2")
  endif()
endif()

if(NOT WIN32)
  find_package(Threads REQUIRED)
  target_link_libraries(lxsrc PRIVATE Threads::Threads)
  find_library(LXSRC_LIBM m)
  if(LXSRC_LIBM)
    target_link_libraries(lxsrc PUBLIC ${LXSRC_LIBM})
  endif()
endif()

if(LXSRC_BUILD_TESTS)
  enable_testing()
  add_executable(lxsrc_selftest tests/lxsrc_selftest.c)
  target_include_directories(lxsrc_selftest PRIVATE tests)
  target_link_libraries(lxsrc_selftest PRIVATE lxsrc)
  if(NOT MSVC)
    target_compile_options(lxsrc_selftest PRIVATE -ffp-contract=off)
  endif()
  add_test(NAME lxsrc_selftest COMMAND lxsrc_selftest)
endif()

if(LXSRC_BUILD_BENCH)
  add_executable(lxsrc_bench bench/lxsrc_bench.c)
  target_link_libraries(lxsrc_bench PRIVATE lxsrc)
endif()

include(GNUInstallDirs)
install(TARGETS lxsrc ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR} LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}
        RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
install(FILES include/lxsrc.h DESTINATION ${CMAKE_INSTALL_INCLUDEDIR})
