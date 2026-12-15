/*
 * A game-like server frame, included by vec_x87.c and vec_sse.c with
 * BK_FRAME naming the function. Each entity runs physics (gravity, friction,
 * clipping against a trace), looks at every other entity (distance checks,
 * the kind of loop findradius and bot code do) and turns towards the
 * nearest one with atan2.
 *
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2026 isnotnullable
 */
#include "kernels.h"
#include <math.h>

static float dot(const float *a, const float *b) { return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]; }

static float normalize(float *v)
{
    float len = (float)sqrt(dot(v, v)), inv;
    if (len == 0.0f) return 0.0f;
    inv = 1.0f / len;
    v[0] *= inv; v[1] *= inv; v[2] *= inv;
    return len;
}

BK_EXPORT float BK_CALL BK_FRAME(bk_entity *ents, int n, int frames, bk_trace_fn trace)
{
    const float frametime = 0.1f, gravity = 800.0f, friction = 6.0f;
    float total = 0.0f;
    int f, i, j;
    for (f = 0; f < frames; f++) {
        for (i = 0; i < n; i++) {
            bk_entity *e = &ents[i];
            float end[3], dir[3], speed, drop, frac, best = 1e30f;
            int k, nearest = -1;
            /* physics */
            e->velocity[2] -= gravity * frametime;
            speed = (float)sqrt(e->velocity[0] * e->velocity[0] + e->velocity[1] * e->velocity[1]);
            if (speed > 0.0f) {
                drop = speed * friction * frametime;
                speed = speed - drop < 0.0f ? 0.0f : (speed - drop) / speed;
                e->velocity[0] *= speed;
                e->velocity[1] *= speed;
            }
            for (k = 0; k < 3; k++) end[k] = e->origin[k] + e->velocity[k] * frametime;
            frac = (i & 3) == 0 ? trace(e->origin, end) : 1.0f;
            for (k = 0; k < 3; k++) e->origin[k] += (end[k] - e->origin[k]) * frac;
            if (frac < 1.0f) e->velocity[2] = 0.0f;
            /* awareness: every other entity */
            for (j = 0; j < n; j++) {
                float d[3], dist;
                if (j == i) continue;
                for (k = 0; k < 3; k++) d[k] = ents[j].origin[k] - e->origin[k];
                dist = dot(d, d);
                if (dist < best && ents[j].health > 0) { best = dist; nearest = j; }
            }
            if (nearest >= 0) {
                for (k = 0; k < 3; k++) dir[k] = ents[nearest].origin[k] - e->origin[k];
                total += normalize(dir);
                e->angles[1] = (float)(atan2(dir[1], dir[0]) * (180.0 / 3.14159265358979));
                e->angles[0] = (float)(-asin(dir[2]) * (180.0 / 3.14159265358979));
                e->velocity[0] += dir[0] * 30.0f;
                e->velocity[1] += dir[1] * 30.0f;
            }
            total += e->angles[1] * 0.001f;
        }
    }
    return total;
}
