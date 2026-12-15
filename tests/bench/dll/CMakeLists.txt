# The benchmark kernels as a 32-bit guest DLL (bench.dll), for b32_bench.
# MinGW (tests/dll/toolchain-mingw32.cmake) or 32-bit MSVC (-A Win32).
# vec_x87.c is built for the x87 and vec_sse.c for SSE2, the way game code
# of each era was.
#
# SPDX-License-Identifier: MIT
# Copyright (c) 2026 isnotnullable
cmake_minimum_required(VERSION 3.16)
project(bridge32_bench_dll C)
set(src ${CMAKE_CURRENT_SOURCE_DIR}/..)
add_library(bench SHARED ${src}/kernels.c ${src}/vec_x87.c ${src}/vec_sse.c)
target_compile_definitions(bench PRIVATE BK_GUEST)
set_target_properties(bench PROPERTIES PREFIX "")
if(MSVC)
  set_property(TARGET bench PROPERTY MSVC_RUNTIME_LIBRARY MultiThreaded)
  target_compile_options(bench PRIVATE /O2)
  set_source_files_properties(${src}/vec_x87.c PROPERTIES COMPILE_OPTIONS "/arch:IA32")
  set_source_files_properties(${src}/vec_sse.c PROPERTIES COMPILE_OPTIONS "/arch:SSE2")
else()
  target_compile_options(bench PRIVATE -O2 -march=pentium3)
  set_source_files_properties(${src}/vec_x87.c PROPERTIES COMPILE_OPTIONS "-mfpmath=387")
  set_source_files_properties(${src}/vec_sse.c PROPERTIES COMPILE_OPTIONS "-msse2;-mfpmath=sse")
  target_link_options(bench PRIVATE -static-libgcc)
endif()
