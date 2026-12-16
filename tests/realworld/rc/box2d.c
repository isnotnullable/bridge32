/*
 * Box2D v3 (C, SSE2 solver): a pyramid of boxes, a pile of circles,
 * capsules and rounded polygons, a chain of revolute joints, and ray casts,
 * stepped with sub-steps. Positions and rotations are compared bit for bit.
 *
 * Box2D picks its wide solver (4 or 8 lanes) from CPUID. bridge32 offers
 * SSE2 only, so the driver sets 4 lanes for the native run too; Box2D's
 * own b2SetSIMDWidth is internal (src/simd.h), so it is declared here.
 *
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2026 isnotnullable
 */
#include "rc.h"
#include "box2d/box2d.h"

void b2SetSIMDWidth(int width);

typedef struct { b2WorldId world; b2BodyId *bodies; int n; } scene;

static void build(scene *s, int rows)
{
    b2WorldDef wd = b2DefaultWorldDef();
    b2BodyDef bd = b2DefaultBodyDef();
    b2ShapeDef sd = b2DefaultShapeDef();
    b2BodyId ground;
    b2Polygon box = b2MakeBox(0.5f, 0.5f);
    int r, c, k = 0, total = rows * (rows + 1) / 2 + 60 + 12;
    unsigned seed = 77;
    b2SetSIMDWidth(4);
    wd.gravity = (b2Vec2){ 0.0f, -10.0f };
    s->world = b2CreateWorld(&wd);
    s->bodies = (b2BodyId *)malloc(sizeof(b2BodyId) * (size_t)total);
    ground = b2CreateBody(s->world, &bd);
    {
        b2Polygon g = b2MakeOffsetBox(60.0f, 1.0f, (b2Vec2){ 0.0f, -1.0f }, b2Rot_identity);
        b2CreatePolygonShape(ground, &sd, &g);
    }
    bd.type = b2_dynamicBody;
    sd.density = 1.0f;
    sd.material.friction = 0.6f;
    /* the pyramid */
    for (r = 0; r < rows; r++)
        for (c = 0; c < rows - r; c++) {
            bd.position = b2ToPos((b2Vec2){ -0.55f * (rows - r) + 1.1f * c - 20.0f, 0.5f + 1.05f * r });
            s->bodies[k] = b2CreateBody(s->world, &bd);
            b2CreatePolygonShape(s->bodies[k++], &sd, &box);
        }
    /* a pile of mixed shapes falling in */
    for (c = 0; c < 60; c++) {
        float x = 10.0f + (float)(c % 6) * 1.3f + (float)(rc_rand(&seed) % 100) * 0.003f, y = 2.0f + (float)(c / 6) * 1.4f;
        bd.position = b2ToPos((b2Vec2){ x, y });
        bd.rotation = b2MakeRot(0.3f * (float)c);
        s->bodies[k] = b2CreateBody(s->world, &bd);
        if (c % 3 == 0) {
            b2Circle ci = { { 0.0f, 0.0f }, 0.45f };
            b2CreateCircleShape(s->bodies[k], &sd, &ci);
        } else if (c % 3 == 1) {
            b2Capsule ca = { { -0.4f, 0.0f }, { 0.4f, 0.0f }, 0.25f };
            b2CreateCapsuleShape(s->bodies[k], &sd, &ca);
        } else {
            b2Polygon rb = b2MakeRoundedBox(0.35f, 0.25f, 0.1f);
            b2CreatePolygonShape(s->bodies[k], &sd, &rb);
        }
        k++;
    }
    bd.rotation = b2Rot_identity;
    /* a chain hanging from the ground body */
    {
        b2BodyId prev = ground;
        b2Polygon link = b2MakeBox(0.5f, 0.1f);
        for (c = 0; c < 12; c++) {
            b2RevoluteJointDef jd = b2DefaultRevoluteJointDef();
            bd.position = b2ToPos((b2Vec2){ 30.0f + 1.0f * c + 0.5f, 20.0f });
            s->bodies[k] = b2CreateBody(s->world, &bd);
            b2CreatePolygonShape(s->bodies[k], &sd, &link);
            jd.base.bodyIdA = prev;
            jd.base.bodyIdB = s->bodies[k];
            jd.base.localFrameA.p = c ? (b2Vec2){ 0.5f, 0.0f } : (b2Vec2){ 30.0f, 20.0f };
            jd.base.localFrameA.q = b2Rot_identity;
            jd.base.localFrameB.p = (b2Vec2){ -0.5f, 0.0f };
            jd.base.localFrameB.q = b2Rot_identity;
            b2CreateRevoluteJoint(s->world, &jd);
            prev = s->bodies[k++];
        }
    }
    s->n = k;
}

static rc_u64 state_hash(scene *s)
{
    rc_u64 h = 0xcbf29ce484222325ull;
    int i;
    for (i = 0; i < s->n; i++) {
        b2Pos p = b2Body_GetPosition(s->bodies[i]);
        b2Rot q = b2Body_GetRotation(s->bodies[i]);
        b2Vec2 v = b2Body_GetLinearVelocity(s->bodies[i]);
        h = rc_hash_more(h, &p, sizeof p);
        h = rc_hash_more(h, &q, sizeof q);
        h = rc_hash_more(h, &v, sizeof v);
    }
    return h;
}

int RC_CALL rc_test(char *out, int cap)
{
    scene s;
    int k, i;
    b2Version v = b2GetVersion();
    RC_BEGIN(out, cap);
    rc_printf(o, "Box2D %d.%d.%d\n", v.major, v.minor, v.revision);
    build(&s, 12);
    for (k = 0; k < 8; k++) {
        b2Counters c;
        for (i = 0; i < 40; i++) b2World_Step(s.world, 1.0f / 60.0f, 4);
        c = b2World_GetCounters(s.world);
        {
            b2Pos p0 = b2Body_GetPosition(s.bodies[0]), p1 = b2Body_GetPosition(s.bodies[s.n - 1]);
            rc_printf(o, "step %3d: " RC_HASH_FMT "  bodies %d contacts %d awake contacts %d  first %.6f %.6f  last %.6f %.6f\n", (k + 1) * 40,
                      RC_HASH_ARG(state_hash(&s)), c.bodyCount, c.contactCount, c.awakeContactCount,
                      (double)p0.x, (double)p0.y, (double)p1.x, (double)p1.y);
        }
    }
    for (i = 0; i < 5; i++) {
        b2RayResult r = b2World_CastRayClosest(s.world, b2ToPos((b2Vec2){ -40.0f + 15.0f * i, 30.0f }), (b2Vec2){ 2.0f, -40.0f }, b2DefaultQueryFilter());
        rc_printf(o, "ray %d: hit %d fraction %.6f normal %.6f %.6f\n", i, (int)r.hit, (double)r.fraction, (double)r.normal.x, (double)r.normal.y);
    }
    b2DestroyWorld(s.world);
    free(s.bodies);
    RC_END();
}

int RC_CALL rc_bench_count(void) { return 1; }
const char *RC_CALL rc_bench_name(int i) { (void)i; return "Box2D (pyramid 30, 300 steps)"; }

unsigned RC_CALL rc_bench(int i, int quick)
{
    scene s;
    int k;
    rc_u64 h;
    (void)i;
    build(&s, quick ? 12 : 30);
    for (k = 0; k < (quick ? 60 : 300); k++) b2World_Step(s.world, 1.0f / 60.0f, 4);
    h = state_hash(&s);
    b2DestroyWorld(s.world);
    free(s.bodies);
    return (unsigned)h;
}
