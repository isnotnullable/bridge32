# The 1.0 release-candidate suite's guest DLLs (see rc.h): each library
# from its own, unmodified sources, with one driver file from here, as a
# 32-bit DLL. 32-bit MSVC (-A Win32, the static CRT) or MinGW
# (tests/dll/toolchain-mingw32.cmake). tests/realworld/rc/fetch.sh fetches
# every source at its fixed tag; give the directories below, and leave any
# out to skip that library. The DLLs land in BUILD/out.
#
#   RC_SQLITE    the SQLite amalgamation (sqlite3.c, sqlite3.h)
#   RC_ZLIB      zlib, for libpng
#   RC_PNG       libpng
#   RC_JPEG      libjpeg-turbo (its own CMake build; its SIMD code needs NASM)
#   RC_OGG       libogg, for libvorbis
#   RC_VORBIS    libvorbis
#   RC_LAME      LAME
#   RC_ODE       ODE (its own CMake build)
#   RC_BOX2D     Box2D v3 (its own CMake build)
#   RC_FREETYPE  FreeType (its own CMake build)
#   RC_OPENSSL   OpenSSL already built and installed there, static (no-shared)
#
# SPDX-License-Identifier: MIT
# Copyright (c) 2026 isnotnullable
cmake_minimum_required(VERSION 3.16)
project(bridge32_rc C CXX)
include(ExternalProject)

foreach(v SQLITE ZLIB PNG JPEG OGG VORBIS LAME ODE BOX2D FREETYPE OPENSSL)
  set(RC_${v} "" CACHE PATH "Sources (see the top of this file)")
endforeach()

if(NOT CMAKE_SIZEOF_VOID_P EQUAL 4)
  message(FATAL_ERROR "configure this with a 32-bit compiler (-A Win32, or the MinGW i686 toolchain file)")
endif()
if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE Release)
endif()
set(CMAKE_MSVC_RUNTIME_LIBRARY MultiThreaded)
set(out ${CMAKE_BINARY_DIR}/out)
set(gen ${CMAKE_BINARY_DIR}/gen)
file(MAKE_DIRECTORY ${out} ${gen})

if(MSVC)
  add_compile_options(/O2 /W1)
  add_compile_definitions(_CRT_SECURE_NO_WARNINGS _CRT_NONSTDC_NO_DEPRECATE)
else()
  # SSE2 code generation, as 32-bit MSVC's default /arch:SSE2
  add_compile_options(-O2 -w -march=pentium4 -mfpmath=sse)
endif()

# Libraries built with their own CMake: installed into BUILD/ext/NAME.
set(ext_args -DCMAKE_BUILD_TYPE=Release -DCMAKE_MSVC_RUNTIME_LIBRARY=MultiThreaded
    -DCMAKE_POLICY_DEFAULT_CMP0091=NEW -DBUILD_SHARED_LIBS=OFF -DCMAKE_POLICY_VERSION_MINIMUM=3.5)
if(NOT MSVC)
  list(APPEND ext_args "-DCMAKE_C_FLAGS=-march=pentium4 -mfpmath=sse" "-DCMAKE_CXX_FLAGS=-march=pentium4 -mfpmath=sse")
endif()
if(CMAKE_TOOLCHAIN_FILE)
  list(APPEND ext_args -DCMAKE_TOOLCHAIN_FILE=${CMAKE_TOOLCHAIN_FILE})
endif()
if(CMAKE_ASM_NASM_COMPILER)
  list(APPEND ext_args -DCMAKE_ASM_NASM_COMPILER=${CMAKE_ASM_NASM_COMPILER})
endif()
# rc_external(NAME SOURCE LIBRARY-FILE ARGS...): LIBRARY-FILE is what it installs
function(rc_external name src lib)
  ExternalProject_Add(ext_${name} SOURCE_DIR ${src} PREFIX ${CMAKE_BINARY_DIR}/ext-build/${name}
    INSTALL_DIR ${CMAKE_BINARY_DIR}/ext/${name}
    CMAKE_ARGS ${ext_args} -DCMAKE_INSTALL_PREFIX=<INSTALL_DIR> -DCMAKE_INSTALL_LIBDIR=lib ${ARGN}
    BUILD_COMMAND ${CMAKE_COMMAND} --build <BINARY_DIR> --config Release
    INSTALL_COMMAND ${CMAKE_COMMAND} --install <BINARY_DIR> --config Release
    UPDATE_COMMAND "" BUILD_BYPRODUCTS ${lib})
  file(MAKE_DIRECTORY ${CMAKE_BINARY_DIR}/ext/${name}/include)
endfunction()
function(rc_lib var name file)
  if(MSVC)
    set(${var} ${CMAKE_BINARY_DIR}/ext/${name}/lib/${file}.lib PARENT_SCOPE)
  else()
    set(${var} ${CMAKE_BINARY_DIR}/ext/${name}/lib/lib${file}.a PARENT_SCOPE)
  endif()
endfunction()

# One driver DLL: rc_NAME.dll
function(rc_dll name)
  add_library(rc_${name} SHARED ${ARGN})
  set_target_properties(rc_${name} PROPERTIES PREFIX "" OUTPUT_NAME rc_${name}
    RUNTIME_OUTPUT_DIRECTORY ${out} RUNTIME_OUTPUT_DIRECTORY_RELEASE ${out}
    LIBRARY_OUTPUT_DIRECTORY ${out} ARCHIVE_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/lib)
  target_include_directories(rc_${name} PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
  if(MINGW)
    # libgcc and libstdc++ linked in rather than imported
    target_link_options(rc_${name} PRIVATE -static-libgcc -static-libstdc++ -static)
  endif()
endfunction()

if(RC_SQLITE)
  rc_dll(sqlite sqlite.c ${RC_SQLITE}/sqlite3.c)
  target_include_directories(rc_sqlite PRIVATE ${RC_SQLITE})
endif()

if(RC_PNG AND RC_ZLIB)
  set(z adler32 compress crc32 deflate gzclose gzlib gzread gzwrite infback inffast inflate inftrees trees uncompr zutil)
  list(TRANSFORM z PREPEND ${RC_ZLIB}/)
  list(TRANSFORM z APPEND .c)
  set(p png pngerror pngget pngmem pngpread pngread pngrio pngrtran pngrutil pngset pngtrans pngwio pngwrite pngwtran pngwutil)
  list(TRANSFORM p PREPEND ${RC_PNG}/)
  list(TRANSFORM p APPEND .c)
  configure_file(${RC_PNG}/scripts/pnglibconf.h.prebuilt ${gen}/png/pnglibconf.h COPYONLY)
  rc_dll(png png.c ${z} ${p})
  target_include_directories(rc_png PRIVATE ${RC_PNG} ${gen}/png ${RC_ZLIB})
  target_compile_definitions(rc_png PRIVATE PNG_INTEL_SSE_OPT=0 PNG_ARM_NEON_OPT=0 PNG_POWERPC_VSX_OPT=0
    PNG_MIPS_MSA_OPT=0 PNG_MIPS_MMI_OPT=0 PNG_LOONGARCH_LSX_OPT=0 PNG_RISCV_RVV_OPT=0)
endif()

if(RC_JPEG)
  if(MSVC)
    rc_lib(jpeg_lib jpeg jpeg-static)
  else()
    rc_lib(jpeg_lib jpeg jpeg)
  endif()
  rc_external(jpeg ${RC_JPEG} ${jpeg_lib} -DENABLE_SHARED=OFF -DENABLE_STATIC=ON -DWITH_TURBOJPEG=OFF -DWITH_TOOLS=OFF
    -DWITH_TESTS=OFF -DWITH_SIMD=ON -DREQUIRE_SIMD=ON -DWITH_CRT_DLL=OFF)
  rc_dll(jpeg jpeg.c)
  add_dependencies(rc_jpeg ext_jpeg)
  target_include_directories(rc_jpeg PRIVATE ${CMAKE_BINARY_DIR}/ext/jpeg/include)
  target_link_libraries(rc_jpeg PRIVATE ${jpeg_lib})
endif()

if(RC_OGG AND RC_VORBIS)
  file(WRITE ${gen}/ogg/ogg/config_types.h
    "#ifndef __CONFIG_TYPES_H__\n#define __CONFIG_TYPES_H__\n#include <stdint.h>\n"
    "typedef int16_t ogg_int16_t;\ntypedef uint16_t ogg_uint16_t;\ntypedef int32_t ogg_int32_t;\n"
    "typedef uint32_t ogg_uint32_t;\ntypedef int64_t ogg_int64_t;\ntypedef uint64_t ogg_uint64_t;\n#endif\n")
  set(v analysis bitrate block codebook envelope floor0 floor1 info lookup lpc lsp mapping0 mdct psy registry
        res0 sharedbook smallft synthesis vorbisenc vorbisfile window)
  list(TRANSFORM v PREPEND ${RC_VORBIS}/lib/)
  list(TRANSFORM v APPEND .c)
  rc_dll(vorbis vorbis.c ${RC_OGG}/src/bitwise.c ${RC_OGG}/src/framing.c ${v})
  target_include_directories(rc_vorbis PRIVATE ${gen}/ogg ${RC_OGG}/include ${RC_VORBIS}/include ${RC_VORBIS}/lib)
endif()

if(RC_LAME)
  file(GLOB l ${RC_LAME}/libmp3lame/*.c)
  file(GLOB m ${RC_LAME}/mpglib/*.c)
  configure_file(${RC_LAME}/configMS.h ${gen}/lame/config.h COPYONLY)
  rc_dll(lame lame.c ${l} ${m} ${RC_LAME}/libmp3lame/vector/xmm_quantize_sub.c)
  target_include_directories(rc_lame PRIVATE ${gen}/lame ${RC_LAME}/include ${RC_LAME}/libmp3lame ${RC_LAME}/mpglib ${RC_LAME})
  target_compile_definitions(rc_lame PRIVATE HAVE_CONFIG_H HAVE_MPGLIB USE_LAYER_2 HAVE_XMMINTRIN_H)
endif()

if(RC_ODE)
  rc_lib(ode_lib ode ode_doubles)
  rc_external(ode ${RC_ODE} ${ode_lib} -DODE_WITH_DEMOS=OFF -DODE_WITH_TESTS=OFF -DODE_DOUBLE_PRECISION=ON)
  rc_dll(ode ode.c)
  add_dependencies(rc_ode ext_ode)
  target_include_directories(rc_ode PRIVATE ${CMAKE_BINARY_DIR}/ext/ode/include)
  target_compile_definitions(rc_ode PRIVATE ODE_LIB)
  target_link_libraries(rc_ode PRIVATE ${ode_lib})
  set_target_properties(rc_ode PROPERTIES LINKER_LANGUAGE CXX)
endif()

if(RC_BOX2D)
  rc_lib(box2d_lib box2d box2d)
  rc_external(box2d ${RC_BOX2D} ${box2d_lib} -DBOX2D_SAMPLES=OFF -DBOX2D_UNIT_TESTS=OFF -DBOX2D_BENCHMARKS=OFF
    -DBOX2D_DOCS=OFF -DBOX2D_VALIDATE=OFF -DBOX2D_PROFILE=OFF)
  if(MSVC)
    # 32-bit MSVC lacks two 64-bit intrinsics Box2D uses
    rc_dll(box2d box2d.c box2d_msvc32.c)
  else()
    rc_dll(box2d box2d.c)
  endif()
  add_dependencies(rc_box2d ext_box2d)
  set_target_properties(rc_box2d PROPERTIES C_STANDARD 17)
  target_include_directories(rc_box2d PRIVATE ${CMAKE_BINARY_DIR}/ext/box2d/include)
  target_link_libraries(rc_box2d PRIVATE ${box2d_lib})
endif()

if(RC_FREETYPE)
  rc_lib(freetype_lib freetype freetype)
  rc_external(freetype ${RC_FREETYPE} ${freetype_lib} -DFT_DISABLE_ZLIB=ON -DFT_DISABLE_BZIP2=ON -DFT_DISABLE_PNG=ON
    -DFT_DISABLE_HARFBUZZ=ON -DFT_DISABLE_BROTLI=ON)
  rc_dll(freetype freetype.c)
  add_dependencies(rc_freetype ext_freetype)
  target_include_directories(rc_freetype PRIVATE ${CMAKE_BINARY_DIR}/ext/freetype/include/freetype2)
  target_link_libraries(rc_freetype PRIVATE ${freetype_lib})
endif()

if(RC_OPENSSL)
  rc_dll(crypto crypto.c)
  target_include_directories(rc_crypto PRIVATE ${RC_OPENSSL}/include)
  if(MSVC)
    target_link_libraries(rc_crypto PRIVATE ${RC_OPENSSL}/lib/libcrypto.lib ws2_32 gdi32 advapi32 crypt32 user32 bcrypt)
  else()
    target_link_libraries(rc_crypto PRIVATE ${RC_OPENSSL}/lib/libcrypto.a ws2_32 gdi32 advapi32 crypt32 user32 bcrypt)
  endif()
endif()
