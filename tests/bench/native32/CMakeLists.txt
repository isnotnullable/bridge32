# b32_bench_native32 (../native32.c): the benchmark kernels as a native
# 32-bit program, built with the guest DLL's flags. Configure it on its own
# with a 32-bit GCC or Clang (on Linux, with gcc-multilib):
#   CC=gcc CFLAGS=-m32 cmake -S tests/bench/native32 -B build-native32
cmake_minimum_required(VERSION 3.16)
project(bridge32_bench_native32 C)
if(NOT CMAKE_SIZEOF_VOID_P EQUAL 4)
  message(FATAL_ERROR "b32_bench_native32 is the 32-bit baseline: configure it with a 32-bit compiler.")
endif()
set(src ${CMAKE_CURRENT_SOURCE_DIR}/..)
add_executable(b32_bench_native32 ${src}/native32.c ${src}/kernels.c ${src}/vec_x87.c ${src}/vec_sse.c)
target_include_directories(b32_bench_native32 PRIVATE ${src})
target_compile_options(b32_bench_native32 PRIVATE -O2 -march=pentium3)
set_source_files_properties(${src}/vec_x87.c PROPERTIES COMPILE_OPTIONS "-mfpmath=387")
set_source_files_properties(${src}/vec_sse.c PROPERTIES COMPILE_OPTIONS "-msse2;-mfpmath=sse")
target_link_libraries(b32_bench_native32 PRIVATE m)
