# b32_rc_native32 (../rc_native32.c): a 32-bit Windows program that loads
# the release-candidate suite's DLLs natively. Configure it on its own with
# a 32-bit compiler, as CI does:
#   cmake -S tests/realworld/rc_native32 -B build-rc-native32 -A Win32
cmake_minimum_required(VERSION 3.16)
project(bridge32_rc_native32 C)
if(NOT WIN32)
  message(FATAL_ERROR "b32_rc_native32 loads DLLs with LoadLibrary: it is for Windows.")
endif()
if(NOT CMAKE_SIZEOF_VOID_P EQUAL 4)
  message(FATAL_ERROR "b32_rc_native32 is the 32-bit baseline: configure it with a 32-bit compiler.")
endif()
add_executable(b32_rc_native32 ${CMAKE_CURRENT_SOURCE_DIR}/../rc_native32.c)
if(MSVC)
  target_compile_definitions(b32_rc_native32 PRIVATE _CRT_SECURE_NO_WARNINGS)
endif()
