# Builds Lua from its own, unmodified sources (LUA_SOURCE) as a 32-bit DLL
# for b32_luatest. Works with MSVC (-A Win32) and with MinGW
# (tests/dll/toolchain-mingw32.cmake).
#
# SPDX-License-Identifier: MIT
# Copyright (c) 2026 isnotnullable
cmake_minimum_required(VERSION 3.16)
project(bridge32_lua C)
set(LUA_SOURCE "" CACHE PATH "Lua's source directory (the one with lapi.c)")
if(NOT EXISTS "${LUA_SOURCE}/lapi.c")
  message(FATAL_ERROR "set LUA_SOURCE to Lua's source directory")
endif()
file(GLOB lua_c "${LUA_SOURCE}/l*.c")
list(FILTER lua_c EXCLUDE REGEX "/(lua|luac|ltests|onelua)\\.c$")
add_library(lua SHARED ${lua_c})
target_compile_definitions(lua PRIVATE LUA_BUILD_AS_DLL)
set_target_properties(lua PROPERTIES PREFIX "" OUTPUT_NAME lua54)
if(MSVC)
  set_property(TARGET lua PROPERTY MSVC_RUNTIME_LIBRARY MultiThreaded)
endif()
if(MINGW)
  # 64-bit division helpers from libgcc, linked in rather than imported
  target_link_options(lua PRIVATE -static-libgcc)
endif()
