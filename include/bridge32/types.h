/*
 * bridge32's short type names: u8..u64, s8..s64, f32, f64 and b32.
 *
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2026 isnotnullable
 *
 * Each is the <stdint.h> type it names (b32 is s32, a 32-bit truth value:
 * 0 is false, anything else true), so the ABI is that of the <stdint.h>
 * types. The other bridge32 headers include this one.
 *
 * A host that already has its own u32, f32, ... can keep them: C11 and C++
 * accept a typedef repeated with the same type. Where a host's typedef
 * differs (say u64 as unsigned long long where uint64_t is unsigned long),
 * or a name is a macro, define BRIDGE32_NO_SHORT_TYPES before including any
 * bridge32 header. Then these typedefs are left out and the host's own
 * names are used; each must have the size and signedness given here.
 */
#ifndef BRIDGE32_TYPES_H
#define BRIDGE32_TYPES_H

#include <stdint.h>

#ifndef BRIDGE32_NO_SHORT_TYPES
typedef uint8_t  u8;
typedef uint16_t u16;
typedef uint32_t u32;
typedef uint64_t u64;
typedef int8_t   s8;
typedef int16_t  s16;
typedef int32_t  s32;
typedef int64_t  s64;
typedef float    f32;
typedef double   f64;
typedef s32      b32;
#endif

#endif
