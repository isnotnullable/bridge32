add_executable(b32_insntest insn/insntest.c insn/spec.c)
target_include_directories(b32_insntest PRIVATE insn)
target_link_libraries(b32_insntest PRIVATE bridge32)
target_compile_options(b32_insntest PRIVATE ${B32_WARN})

add_executable(b32_unit
  unit/main.c
  unit/test_mem.c
  unit/test_flags.c
  unit/test_int.c
  unit/test_cpu.c
  unit/test_hle.c
  unit/test_loader.c
  unit/test_fpu.c
  unit/test_bridge.c
  unit/test_win32.c
  unit/test_api.c
)
target_include_directories(b32_unit PRIVATE harness ${PROJECT_SOURCE_DIR}/src)
target_link_libraries(b32_unit PRIVATE bridge32)
target_compile_options(b32_unit PRIVATE ${B32_WARN})

add_test(NAME unit COMMAND b32_unit)
add_test(NAME insn_golden
  COMMAND b32_insntest ${CMAKE_CURRENT_SOURCE_DIR}/insn/vectors/golden.b32v)
# the same vectors through the software float core only
add_test(NAME insn_golden_soft
  COMMAND b32_insntest -soft ${CMAKE_CURRENT_SOURCE_DIR}/insn/vectors/golden.b32v)
# ... and as the first instruction of a block, through the run loop, both
# interpreted and translated by the JIT
add_test(NAME insn_golden_run
  COMMAND b32_insntest -run ${CMAKE_CURRENT_SOURCE_DIR}/insn/vectors/golden.b32v)
add_test(NAME insn_golden_jit
  COMMAND b32_insntest -jit ${CMAKE_CURRENT_SOURCE_DIR}/insn/vectors/golden.b32v)

# Random multi-instruction programs: the JIT against the interpreter.
add_executable(b32_jitdiff jitdiff/jitdiff.c)
target_link_libraries(b32_jitdiff PRIVATE bridge32)
target_compile_options(b32_jitdiff PRIVATE ${B32_WARN})
add_test(NAME jit_diff COMMAND b32_jitdiff -n 20000)
set_tests_properties(jit_diff PROPERTIES SKIP_RETURN_CODE 77)

# Loader test on real DLLs. They need a 32-bit Windows compiler, so they are
# built separately from tests/dll; point BRIDGE32_TEST_DLL_DIR at the result.
add_executable(b32_dlltest dlltest/dlltest.c)
target_include_directories(b32_dlltest PRIVATE harness)
target_link_libraries(b32_dlltest PRIVATE bridge32)
target_compile_options(b32_dlltest PRIVATE ${B32_WARN})
set(BRIDGE32_TEST_DLL_DIR "" CACHE PATH "Directory with the test DLLs built from tests/dll")
# Guest threads, on tests/dll/threaddll.c.
add_executable(b32_threadtest dlltest/threadtest.c)
target_include_directories(b32_threadtest PRIVATE harness)
target_link_libraries(b32_threadtest PRIVATE bridge32)
target_compile_options(b32_threadtest PRIVATE ${B32_WARN})
# The Winsock add-on, on tests/dll/netdll.c (loopback sockets).
if(BRIDGE32_WINSOCK)
  add_executable(b32_winsocktest dlltest/winsocktest.c)
  target_include_directories(b32_winsocktest PRIVATE harness)
  target_link_libraries(b32_winsocktest PRIVATE bridge32_winsock)
  target_compile_options(b32_winsocktest PRIVATE ${B32_WARN})
  if(BRIDGE32_TEST_DLL_DIR)
    add_test(NAME dll_winsock COMMAND b32_winsocktest ${BRIDGE32_TEST_DLL_DIR})
    add_test(NAME dll_winsock_interpreted COMMAND b32_winsocktest ${BRIDGE32_TEST_DLL_DIR})
    set_tests_properties(dll_winsock dll_winsock_interpreted PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 120)
    set_tests_properties(dll_winsock_interpreted PROPERTIES ENVIRONMENT "BRIDGE32_JIT=0")
  endif()
endif()
if(BRIDGE32_TEST_DLL_DIR)
  add_test(NAME dll_loader COMMAND b32_dlltest ${BRIDGE32_TEST_DLL_DIR})
  set_tests_properties(dll_loader PROPERTIES SKIP_RETURN_CODE 77)
  add_test(NAME dll_threads COMMAND b32_threadtest ${BRIDGE32_TEST_DLL_DIR})
  add_test(NAME dll_threads_interpreted COMMAND b32_threadtest ${BRIDGE32_TEST_DLL_DIR})
  set_tests_properties(dll_threads dll_threads_interpreted PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 120)
  set_tests_properties(dll_threads_interpreted PROPERTIES ENVIRONMENT "BRIDGE32_JIT=0")
endif()

# The software 80-bit arithmetic against the host's own x87 unit (x86
# hosts with GCC or Clang only: it uses inline assembly).
if(CMAKE_SYSTEM_PROCESSOR MATCHES "^(x86_64|AMD64|amd64|i.86)$" AND CMAKE_C_COMPILER_ID MATCHES "GNU|Clang")
  add_executable(b32_f80test f80/f80test.c ${PROJECT_SOURCE_DIR}/src/cpu/f80.c)
  target_include_directories(b32_f80test PRIVATE ${PROJECT_SOURCE_DIR}/src ${PROJECT_SOURCE_DIR}/include)
  target_link_libraries(b32_f80test PRIVATE m)
  target_compile_options(b32_f80test PRIVATE ${B32_WARN})
  add_test(NAME f80_vs_x87 COMMAND b32_f80test -n 50000)
endif()

# Records the host CPU's rcpss/rsqrtss tables, and checks bridge32's model
# for its vendor against it (x86 hosts only).
if(CMAKE_SYSTEM_PROCESSOR MATCHES "^(x86_64|AMD64|amd64|i.86)$")
  add_executable(b32_approxdump approx/approxdump.c)
  target_compile_options(b32_approxdump PRIVATE ${B32_WARN})
  target_link_libraries(b32_approxdump PRIVATE bridge32)
endif()

# Real-world DLL check: zlib built from its own sources as a 32-bit DLL
# (BRIDGE32_ZLIB_DLL). With BRIDGE32_ZLIB_SOURCE, the same sources are also
# built for the host and the two runs are compared.
set(BRIDGE32_ZLIB_DLL "" CACHE FILEPATH "A 32-bit zlib DLL built from source")
set(BRIDGE32_ZLIB_SOURCE "" CACHE PATH "zlib sources, to build natively for comparison")
add_executable(b32_zlibtest realworld/zlibtest.c)
target_link_libraries(b32_zlibtest PRIVATE bridge32)
target_compile_options(b32_zlibtest PRIVATE ${B32_WARN})
if(BRIDGE32_ZLIB_SOURCE)
  set(SKIP_INSTALL_ALL ON)
  add_subdirectory(${BRIDGE32_ZLIB_SOURCE} ${CMAKE_BINARY_DIR}/zlib-native EXCLUDE_FROM_ALL)
  target_link_libraries(b32_zlibtest PRIVATE zlibstatic)
  target_include_directories(b32_zlibtest PRIVATE ${BRIDGE32_ZLIB_SOURCE} ${CMAKE_BINARY_DIR}/zlib-native)
  target_compile_definitions(b32_zlibtest PRIVATE B32_HAVE_NATIVE_ZLIB)
endif()
if(BRIDGE32_ZLIB_DLL)
  add_test(NAME zlib_dll COMMAND b32_zlibtest ${BRIDGE32_ZLIB_DLL})
  set_tests_properties(zlib_dll PROPERTIES SKIP_RETURN_CODE 77 ENVIRONMENT "BRIDGE32_TEST_ROOT=${CMAKE_CURRENT_BINARY_DIR}/zlibtest-root")
endif()

# Real-world exception check: a DLL built by 32-bit MSVC from
# tests/realworld/eh (BRIDGE32_EH_DLL).
set(BRIDGE32_EH_DLL "" CACHE FILEPATH "The exception test DLL built from tests/realworld/eh")
add_executable(b32_ehtest realworld/ehtest.c)
target_link_libraries(b32_ehtest PRIVATE bridge32)
target_compile_options(b32_ehtest PRIVATE ${B32_WARN})
if(BRIDGE32_EH_DLL)
  add_test(NAME eh_dll COMMAND b32_ehtest ${BRIDGE32_EH_DLL})
  set_tests_properties(eh_dll PROPERTIES SKIP_RETURN_CODE 77)
endif()

# Real-world DLL check: Lua built as a 32-bit DLL from tests/realworld/lua
# (BRIDGE32_LUA_DLL). With BRIDGE32_LUA_SOURCE, the same sources are also
# built for the host and the results are compared.
set(BRIDGE32_LUA_DLL "" CACHE FILEPATH "A 32-bit Lua DLL built from tests/realworld/lua")
set(BRIDGE32_LUA_SOURCE "" CACHE PATH "Lua's sources, to build natively for comparison")
add_executable(b32_luatest realworld/luatest.c)
target_link_libraries(b32_luatest PRIVATE bridge32)
target_compile_options(b32_luatest PRIVATE ${B32_WARN})
if(BRIDGE32_LUA_SOURCE)
  file(GLOB b32_lua_native_c "${BRIDGE32_LUA_SOURCE}/l*.c")
  list(FILTER b32_lua_native_c EXCLUDE REGEX "/(lua|luac|ltests|onelua)\\.c$")
  add_library(b32_lua_native STATIC ${b32_lua_native_c})
  target_include_directories(b32_lua_native PUBLIC ${BRIDGE32_LUA_SOURCE})
  if(NOT WIN32)
    target_link_libraries(b32_lua_native PUBLIC m)
  endif()
  if(MINGW AND CMAKE_SIZEOF_VOID_P EQUAL 8)
    # the reference build calls the math functions bridge32 gives guests there
    target_compile_options(b32_lua_native PRIVATE -include ${CMAKE_CURRENT_SOURCE_DIR}/harness/crt_math.h)
  endif()
  target_link_libraries(b32_luatest PRIVATE b32_lua_native)
  target_compile_definitions(b32_luatest PRIVATE B32_HAVE_NATIVE_LUA)
endif()
if(BRIDGE32_LUA_DLL)
  add_test(NAME lua_dll COMMAND b32_luatest ${BRIDGE32_LUA_DLL})
  set_tests_properties(lua_dll PROPERTIES SKIP_RETURN_CODE 77)
endif()

# The 1.0 test suite: library DLLs built from tests/realworld/rc
# (BRIDGE32_RC_DIR holds them), each compared with the transcript the same
# DLL file wrote when loaded natively (BRIDGE32_RC_EXPECT, from
# b32_rc_native32 --save). BRIDGE32_RC_FONT is the TrueType font for the
# FreeType DLL.
set(BRIDGE32_RC_DIR "" CACHE PATH "Directory with the DLLs built from tests/realworld/rc")
set(BRIDGE32_RC_EXPECT "" CACHE PATH "Directory with the native transcripts (b32_rc_native32 --save)")
set(BRIDGE32_RC_FONT "" CACHE FILEPATH "A TrueType font for rc_freetype.dll (DejaVu Sans in CI)")
add_executable(b32_q2smoke realworld/q2smoke.c)
target_link_libraries(b32_q2smoke PRIVATE bridge32)
target_compile_options(b32_q2smoke PRIVATE ${B32_WARN})
if(NOT MSVC)
  target_link_libraries(b32_q2smoke PRIVATE m)
endif()
# Quake 2 game DLLs (gamex86.dll) to smoke-test, if any: a list of paths
set(BRIDGE32_Q2_DLLS "" CACHE STRING "Quake 2 game DLLs (gamex86.dll) for b32_q2smoke, separated by ;")
file(MAKE_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/q2smoke-root)
set(b32_q2n 0)
foreach(dll IN LISTS BRIDGE32_Q2_DLLS)
  math(EXPR b32_q2n "${b32_q2n} + 1")
  add_test(NAME q2smoke_${b32_q2n} COMMAND b32_q2smoke --root ${CMAKE_CURRENT_BINARY_DIR}/q2smoke-root ${dll})
  set_tests_properties(q2smoke_${b32_q2n} PROPERTIES TIMEOUT 600)
endforeach()

add_executable(b32_rctest realworld/rctest.c)
target_link_libraries(b32_rctest PRIVATE bridge32)
target_compile_options(b32_rctest PRIVATE ${B32_WARN})
if(BRIDGE32_RC_DIR)
  set(b32_rc_args)
  if(BRIDGE32_RC_EXPECT)
    list(APPEND b32_rc_args --expect ${BRIDGE32_RC_EXPECT})
  endif()
  file(MAKE_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/rctest-root)
  list(APPEND b32_rc_args --root ${CMAKE_CURRENT_BINARY_DIR}/rctest-root)
  foreach(lib sqlite jpeg png vorbis lame ode box2d freetype crypto)
    set(dll ${BRIDGE32_RC_DIR}/rc_${lib}.dll)
    if(lib STREQUAL "freetype" AND BRIDGE32_RC_FONT)
      set(dll ${dll}@${BRIDGE32_RC_FONT})
    endif()
    add_test(NAME rc_${lib} COMMAND b32_rctest ${b32_rc_args} ${dll})
    set_tests_properties(rc_${lib} PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 600)
  endforeach()
endif()

# Benchmarks: emulated against native (tests/bench). BRIDGE32_BENCH_DLL is
# the guest build of the kernels from tests/bench/dll; the zlib and Lua
# DLLs above are timed too when given, against their native builds.
set(BRIDGE32_BENCH_DLL "" CACHE FILEPATH "The benchmark kernels built as a 32-bit DLL from tests/bench/dll")
add_executable(b32_bench bench/bench.c bench/kernels.c bench/vec_x87.c bench/vec_sse.c)
target_include_directories(b32_bench PRIVATE bench)
target_link_libraries(b32_bench PRIVATE bridge32)
if(MINGW AND CMAKE_SIZEOF_VOID_P EQUAL 8)
  # the native side of the game frames calls the math functions bridge32 gives guests there
  set_source_files_properties(bench/vec_x87.c bench/vec_sse.c PROPERTIES
    COMPILE_OPTIONS "-include;${CMAKE_CURRENT_SOURCE_DIR}/harness/crt_math.h")
endif()
if(NOT WIN32)
  target_link_libraries(b32_bench PRIVATE m)
endif()
if(BRIDGE32_ZLIB_SOURCE)
  target_link_libraries(b32_bench PRIVATE zlibstatic)
  target_include_directories(b32_bench PRIVATE ${BRIDGE32_ZLIB_SOURCE} ${CMAKE_BINARY_DIR}/zlib-native)
  target_compile_definitions(b32_bench PRIVATE B32_HAVE_NATIVE_ZLIB)
endif()
if(BRIDGE32_LUA_SOURCE)
  target_link_libraries(b32_bench PRIVATE b32_lua_native)
  target_compile_definitions(b32_bench PRIVATE B32_HAVE_NATIVE_LUA)
endif()
if(BRIDGE32_BENCH_DLL)
  add_test(NAME bench_quick COMMAND b32_bench ${BRIDGE32_BENCH_DLL} --quick)
  set_tests_properties(bench_quick PROPERTIES SKIP_RETURN_CODE 77)
endif()
