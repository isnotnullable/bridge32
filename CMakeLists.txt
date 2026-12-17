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

# Real-world behaviour, not the standard's "undefined behaviour": the code
# may rely on what the hardware and compiler actually do (an emulator does
# this everywhere), so the optimizer must not assume UB never happens and
# delete code because of it. Every target here gets: signed overflow and
# pointer arithmetic wrap (two's complement), no type-based alias analysis
# (pointer casts and union punning just read the bytes), null checks kept
# even after a dereference, and loops without side effects not assumed to
# end. MSVC does no type-based alias analysis and keeps null checks
# already; its optimizer may assume signed overflow cannot happen, and the
# only switch against that is undocumented (see below). C only: the MASM file gets none of these.
# The guest test DLLs (tests/dll, tests/bench/dll, tests/realworld) are
# separate projects built with their compilers' defaults on purpose: they
# stand in for third-party 32-bit code.
if(CMAKE_C_COMPILER_ID MATCHES "GNU|Clang")
  # -fwrapv-pointer is GCC 8+ and Clang 20+; GCC's -fno-strict-overflow
  # means both wraps (Clang before 20 takes it and ignores it, so GCC only).
  # Each flag is checked, and one a compiler doesn't know is left out.
  set(realworld -fwrapv -fwrapv-pointer -fno-strict-aliasing
      -fno-delete-null-pointer-checks -fno-finite-loops)
  if(CMAKE_C_COMPILER_ID STREQUAL "GNU")
    list(APPEND realworld -fno-strict-overflow)
  endif()
  include(CheckCCompilerFlag)
  set(CMAKE_REQUIRED_FLAGS -Werror)
  foreach(flag ${realworld})
    string(MAKE_C_IDENTIFIER "B32_HAS${flag}" var)
    check_c_compiler_flag(${flag} ${var})
    if(${var})
      add_compile_options($<$<COMPILE_LANGUAGE:C>:${flag}>)
    endif()
  endforeach()
  unset(CMAKE_REQUIRED_FLAGS)
elseif(MSVC)
  # MSVC's optimizer may assume signed overflow can't happen. Its only
  # switch against that is undocumented and has changed name over the
  # years, and current compilers reject both spellings (error C1007), so
  # each is tried and used only if this compiler takes it.
  include(CheckCCompilerFlag)
  foreach(flag /d2UndefIntOverflow- /d2SSAOptimizerUndefinedIntOverflow-)
    string(MAKE_C_IDENTIFIER "HAS${flag}" var)
    check_c_compiler_flag(${flag} ${var})
    if(${var})
      add_compile_options($<$<COMPILE_LANGUAGE:C>:${flag}>)
      break()
    endif()
  endforeach()
endif()

# The reference generator runs instructions natively, so it must be a
# 32-bit x86 program. It is built in its own configure (see TESTING.md).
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
  src/loader/api.c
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

# Optional add-on modules: off by default, outside the core, built only on
# the public API (include/bridge32/bridge32.h). A host links the ones it
# wants and opts in at run time.
option(BRIDGE32_WINSOCK "Build the Winsock add-on (addons/winsock)" OFF)
if(BRIDGE32_WINSOCK)
  add_library(bridge32_winsock addons/winsock/winsock.c)
  target_include_directories(bridge32_winsock
    PUBLIC $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/addons/winsock/include>)
  target_link_libraries(bridge32_winsock PUBLIC bridge32)
  target_compile_options(bridge32_winsock PRIVATE ${B32_WARN})
  if(WIN32)
    target_link_libraries(bridge32_winsock PRIVATE ws2_32)
  endif()
  if(BUILD_SHARED_LIBS)
    target_compile_definitions(bridge32_winsock PRIVATE BRIDGE32_WINSOCK_BUILDING)
    set_target_properties(bridge32_winsock PROPERTIES C_VISIBILITY_PRESET hidden)
  endif()
endif()

if(BRIDGE32_BUILD_TESTS AND EXISTS ${CMAKE_CURRENT_SOURCE_DIR}/tests/CMakeLists.txt)
  enable_testing()
  add_subdirectory(tests)
endif()
