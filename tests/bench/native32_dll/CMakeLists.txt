# b32_bench_native32_dll (../native32_dll.c): a 32-bit Windows program that
# loads the benchmark's guest DLLs natively and times them. Configure it on
# its own with a 32-bit compiler, as CI does:
#   cmake -S tests/bench/native32_dll -B build-native32 -A Win32
cmake_minimum_required(VERSION 3.16)
project(bridge32_bench_native32_dll C)
if(NOT WIN32)
  message(FATAL_ERROR "b32_bench_native32_dll loads DLLs with LoadLibrary: it is for Windows.")
endif()
if(NOT CMAKE_SIZEOF_VOID_P EQUAL 4)
  message(FATAL_ERROR "b32_bench_native32_dll is the 32-bit baseline: configure it with a 32-bit compiler.")
endif()
add_executable(b32_bench_native32_dll ${CMAKE_CURRENT_SOURCE_DIR}/../native32_dll.c)
