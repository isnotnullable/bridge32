/*
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2026 isnotnullable
 */
#ifndef BK_KERNELS_H
#define BK_KERNELS_H

#ifdef BK_GUEST
#  define BK_EXPORT __declspec(dllexport)
#  define BK_CALL __cdecl
#else
#  define BK_EXPORT
#  define BK_CALL
#endif

typedef struct { float origin[3], velocity[3], mins[3], maxs[3], angles[3]; int flags, health; } bk_entity;
typedef float (BK_CALL *bk_trace_fn)(const float *start, const float *end);

BK_EXPORT unsigned BK_CALL bk_int(unsigned rounds);
BK_EXPORT int BK_CALL bk_empty(int x);
BK_EXPORT int BK_CALL bk_callbacks(int (BK_CALL *fn)(int, int), int n);
BK_EXPORT float BK_CALL bk_frame_x87(bk_entity *ents, int n, int frames, bk_trace_fn trace);
BK_EXPORT float BK_CALL bk_frame_sse(bk_entity *ents, int n, int frames, bk_trace_fn trace);

#endif
