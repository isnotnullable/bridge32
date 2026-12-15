# A 32-bit test DLL that uses structured exceptions and C++ exceptions,
# for b32_ehtest. MSVC only: __try/__except is an MSVC extension. Built
# with the static CRT, so its exception handlers are the CRT's own code
# running in the guest. The C++ file is a guest test input, not part of
# the library.
#
# SPDX-License-Identifier: MIT
# Copyright (c) 2026 isnotnullable
cmake_minimum_required(VERSION 3.16)
project(bridge32_eh C CXX)
if(NOT MSVC OR NOT CMAKE_SIZEOF_VOID_P EQUAL 4)
  message(FATAL_ERROR "the exception test DLL needs 32-bit MSVC (-A Win32)")
endif()
set(CMAKE_MSVC_RUNTIME_LIBRARY MultiThreaded)
add_library(ehtest SHARED seh.c cxx.cpp)
target_compile_options(ehtest PRIVATE /W4 /EHsc)
