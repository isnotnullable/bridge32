/*
 * Short names for fixed-size types, used throughout bridge32's own code.
 *
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2026 isnotnullable
 *
 * Internal only: the public headers (include/bridge32) keep the <stdint.h>
 * names, so that hosts which define their own u32 or f32 still compile.
 * Each is the <stdint.h> type it names, so nothing changes in the ABI.
 */
#ifndef B32_TYPES_H
#define B32_TYPES_H

#include <stdint.h>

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

/* A 32-bit truth value: 0 is false, anything else true. Plain int width,
 * so it can stand where the code used int for a flag. */
typedef s32 b32;

#endif
