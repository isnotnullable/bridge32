cmake_minimum_required(VERSION 3.16)
project(bridge32 VERSION 0.1.0 LANGUAGES C)

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_C_EXTENSIONS OFF)

option(BRIDGE32_BUILD_TESTS "Build the test programs" ON)
option(BRIDGE32_REFGEN_ONLY "Build only the 32-bit hardware reference generator" OFF)
option(BRIDGE32_WERROR "Treat warnings as errors" OFF)

if(MSVC)
  set(B32_WARN /W4 /wd4127 /wd4146 /wd4324)
  if(BRIDGE32_WERROR)
    list(APPEND B32_WARN /WX)
  endif()
  add_compile_definitions(_CRT_SECURE_NO_WARNINGS)
else()
  set(B32_WARN -Wall -Wextra -Wshadow -Wstrict-prototypes -Wno-unused-parameter)
  if(BRIDGE32_WERROR)
    list(APPEND B32_WARN -Werror)
  endif()
endif()

# The reference generator runs instructions natively, so it must be a
# 32-bit x86 program. It is built in its own configure (see README).
if(BRIDGE32_REFGEN_ONLY)
  add_executable(b32_refgen tests/insn/refgen.c tests/insn/spec.c)
  target_include_directories(b32_refgen PRIVATE tests/insn)
  target_compile_options(b32_refgen PRIVATE ${B32_WARN})
  return()
endif()

if(NOT CMAKE_SIZEOF_VOID_P EQUAL 8)
  message(FATAL_ERROR "bridge32 needs a 64-bit host (the guest address space is 4 GiB).")
endif()

add_library(bridge32
  src/mem.c
  src/host.c
  src/cpu/cpu.c
  src/cpu/decode.c
  src/cpu/flags.c
  src/cpu/ops_int.c
  src/cpu/ops_fpu.c
  src/cpu/ops_simd.c
  src/cpu/approx.c
  src/cpu/jit.c
  src/cpu/f80.c
  src/loader/process.c
  src/loader/pe.c
  src/loader/heap.c
  src/loader/bridge.c
  src/loader/format.c
  src/loader/thread.c
  src/win32/win32.c
  src/win32/kernel32.c
  src/win32/msvcrt.c
  src/win32/msvcrt_stdio.c
  src/win32/msvcrt_math.c
  src/win32/misc.c
  src/win32/seh.c
  src/win32/thread.c
)
# MSVC x64 has no inline assembly: the host x87 primitives come from MASM
if(MSVC AND CMAKE_SIZEOF_VOID_P EQUAL 8 AND NOT CMAKE_C_COMPILER_ID STREQUAL "Clang"
   AND NOT CMAKE_GENERATOR_PLATFORM MATCHES "ARM")
  enable_language(ASM_MASM)
  target_sources(bridge32 PRIVATE src/cpu/x87_msvc.asm)
endif()
target_include_directories(bridge32
  PUBLIC  $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
  PRIVATE src)
target_compile_options(bridge32 PRIVATE ${B32_WARN})
# The call bridge converts each argument by its type. As a jump table that
# is an indirect jump which goes wrong whenever the type changes; as
# compares, the branch predictor follows the signature.
if(CMAKE_C_COMPILER_ID MATCHES "GNU|Clang")
  set_source_files_properties(src/loader/bridge.c PROPERTIES COMPILE_OPTIONS "-fno-jump-tables")
endif()
if(NOT WIN32)
  target_link_libraries(bridge32 PUBLIC m)   # libm for the x87 transcendentals
endif()
# guest threads are host threads (src/host.c)
find_package(Threads REQUIRED)
target_link_libraries(bridge32 PUBLIC Threads::Threads)
if(BUILD_SHARED_LIBS)
  target_compile_definitions(bridge32 PUBLIC BRIDGE32_SHARED PRIVATE BRIDGE32_BUILDING)
  set_target_properties(bridge32 PROPERTIES C_VISIBILITY_PRESET hidden)
endif()

if(BRIDGE32_BUILD_TESTS AND EXISTS ${CMAKE_CURRENT_SOURCE_DIR}/tests/CMakeLists.txt)
  enable_testing()
  add_subdirectory(tests)
endif()
