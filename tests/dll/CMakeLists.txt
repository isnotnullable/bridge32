# Test DLLs for the PE loader. A separate project, because it needs a
# 32-bit Windows compiler: MSVC with -A Win32, or MinGW i686 on any host
# (see toolchain-mingw32.cmake). No C runtime is linked.
#
# SPDX-License-Identifier: MIT
# Copyright (c) 2026 isnotnullable

cmake_minimum_required(VERSION 3.16)
project(bridge32_testdlls C)

if(NOT CMAKE_SIZEOF_VOID_P EQUAL 4)
  message(FATAL_ERROR "The test DLLs are 32-bit: use -A Win32 or the MinGW i686 toolchain file")
endif()

# hostapi.dll never exists: the loader test provides its functions as host
# imports, so only an import library is made from its .def file.
set(HOSTAPI_DEF ${CMAKE_CURRENT_SOURCE_DIR}/hostapi.def)
if(MSVC)
  set(HOSTAPI_LIB ${CMAKE_CURRENT_BINARY_DIR}/hostapi.lib)
  add_custom_command(OUTPUT ${HOSTAPI_LIB}
    COMMAND ${CMAKE_AR} /nologo /def:${HOSTAPI_DEF} /machine:x86 /out:${HOSTAPI_LIB}
    DEPENDS ${HOSTAPI_DEF})
else()
  if(NOT CMAKE_DLLTOOL)
    find_program(CMAKE_DLLTOOL NAMES i686-w64-mingw32-dlltool dlltool REQUIRED)
  endif()
  set(HOSTAPI_LIB ${CMAKE_CURRENT_BINARY_DIR}/libhostapi.a)
  add_custom_command(OUTPUT ${HOSTAPI_LIB}
    COMMAND ${CMAKE_DLLTOOL} -d ${HOSTAPI_DEF} -l ${HOSTAPI_LIB}
    DEPENDS ${HOSTAPI_DEF})
endif()
add_custom_target(hostapi_implib DEPENDS ${HOSTAPI_LIB})

function(test_dll name)
  add_library(${name} SHARED ${ARGN})
  set_target_properties(${name} PROPERTIES PREFIX "" OUTPUT_NAME ${name})
  if(MSVC)
    target_compile_options(${name} PRIVATE /W4 /GS- /O2 /Oy)
    target_link_options(${name} PRIVATE /NODEFAULTLIB /ENTRY:DllMain /SAFESEH:NO /INCREMENTAL:NO)
  else()
    target_compile_options(${name} PRIVATE -O2 -Wall -Wextra -fno-stack-protector
                           -fno-asynchronous-unwind-tables -ffreestanding)
    target_link_options(${name} PRIVATE -nostdlib -Wl,--entry,_DllMain@12 -Wl,--enable-stdcall-fixup)
  endif()
endfunction()

if(MSVC)
  # LINK fails on this forwarder with LNK2001 for the target name (in a .def
  # line and as /EXPORT alike), so MSVC builds leave it out, export
  # t_no_forwarder to say so, and the loader test skips the forwarder checks. The MinGW builds in CI cover them.
  file(STRINGS testdll.def def_lines)
  list(FILTER def_lines EXCLUDE REGEX "^ *t_fwd *=")
  string(REPLACE ";" "\n" def_text "${def_lines}")
  file(WRITE ${CMAKE_CURRENT_BINARY_DIR}/testdll_msvc.def "${def_text}\n    t_no_forwarder DATA\n")
  test_dll(testdll testdll.c ${CMAKE_CURRENT_BINARY_DIR}/testdll_msvc.def)
else()
  test_dll(testdll testdll.c testdll.def)
endif()
add_dependencies(testdll hostapi_implib)
target_link_libraries(testdll PRIVATE ${HOSTAPI_LIB} kernel32)

test_dll(helperdll helperdll.c helperdll.def)
target_link_libraries(helperdll PRIVATE testdll)

# Guest threads (tests/dlltest/threadtest.c).
test_dll(threaddll threaddll.c threaddll.def)
target_link_libraries(threaddll PRIVATE kernel32)

# The Winsock add-on (tests/dlltest/winsocktest.c).
test_dll(netdll netdll.c netdll.def)
target_link_libraries(netdll PRIVATE ws2_32 kernel32)

# Put the DLLs in one directory for the tests.
set_target_properties(testdll helperdll threaddll netdll PROPERTIES
  RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/out
  RUNTIME_OUTPUT_DIRECTORY_RELEASE ${CMAKE_BINARY_DIR}/out
  RUNTIME_OUTPUT_DIRECTORY_DEBUG ${CMAKE_BINARY_DIR}/out
  RUNTIME_OUTPUT_DIRECTORY_RELWITHDEBINFO ${CMAKE_BINARY_DIR}/out)
