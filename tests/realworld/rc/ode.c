/*
 * ODE (C++ inside, C interface): boxes, spheres, capsules and cylinders
 * dropped on a plane and on each other, with hinge and ball joints, stepped
 * by both of ODE's solvers. The positions are compared bit for bit.
 *
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2026 isnotnullable
 */
#include "rc.h"
#include <ode/ode.h>

typedef struct { dWorldID world; dSpaceID space; dJointGroupID contacts; dBodyID *bodies; int n; } scene;

static void near_cb(void *data, dGeomID a, dGeomID b)
{
    scene *s = (scene *)data;
    dContact c[8];
    int n, i;
    dBodyID ba = dGeomGetBody(a), bb = dGeomGetBody(b);
    if (ba && bb && dAreConnectedExcluding(ba, bb, dJointTypeContact)) return;
    n = dCollide(a, b, 8, &c[0].geom, sizeof c[0]);
    for (i = 0; i < n; i++) {
        dJointID j;
        c[i].surface.mode = dContactBounce | dContactSoftCFM | dContactApprox1;
        c[i].surface.mu = 0.6;
        c[i].surface.bounce = 0.2;
        c[i].surface.bounce_vel = 0.1;
        c[i].surface.soft_cfm = 0.001;
        j = dJointCreateContact(s->world, s->contacts, &c[i]);
        dJointAttach(j, ba, bb);
    }
}

static void build(scene *s, int n)
{
    int i;
    unsigned seed = 4242;
    s->world = dWorldCreate();
    s->space = dHashSpaceCreate(0);
    s->contacts = dJointGroupCreate(0);
    dWorldSetGravity(s->world, 0, 0, -9.81);
    dWorldSetCFM(s->world, 1e-5);
    dWorldSetAutoDisableFlag(s->world, 0);
    dWorldSetQuickStepNumIterations(s->world, 20);
    dCreatePlane(s->space, 0, 0, 1, 0);
    s->n = n;
    s->bodies = (dBodyID *)malloc(sizeof(dBodyID) * (size_t)n);
    for (i = 0; i < n; i++) {
        dBodyID b = dBodyCreate(s->world);
        dMass m;
        dGeomID g;
        double x = (double)(i % 5) * 0.9 - 1.8 + (rc_rand(&seed) % 100) * 0.001;
        double y = (double)((i / 5) % 5) * 0.9 - 1.8;
        double z = 0.6 + (double)(i / 25) * 0.9 + (rc_rand(&seed) % 100) * 0.002;
        dMatrix3 R;
        switch (i % 4) {
        case 0: dMassSetBox(&m, 1, 0.5, 0.4, 0.3); g = dCreateBox(s->space, 0.5, 0.4, 0.3); break;
        case 1: dMassSetSphere(&m, 1, 0.25); g = dCreateSphere(s->space, 0.25); break;
        case 2: dMassSetCapsule(&m, 1, 3, 0.15, 0.4); g = dCreateCapsule(s->space, 0.15, 0.4); break;
        default: dMassSetCylinder(&m, 1, 3, 0.2, 0.35); g = dCreateCylinder(s->space, 0.2, 0.35); break;
        }
        dBodySetMass(b, &m);
        dGeomSetBody(g, b);
        dBodySetPosition(b, x, y, z);
        dRFromAxisAndAngle(R, 0.3 + i * 0.1, 1, 0.2 * i, (double)(i % 7) * 0.4);
        dBodySetRotation(b, R);
        dBodySetAngularVel(b, 0.1 * (i % 3), 0, -0.05 * (i % 2));
        s->bodies[i] = b;
    }
    /* a few joints between neighbours */
    for (i = 0; i + 1 < n; i += 6) {
        const dReal *p = dBodyGetPosition(s->bodies[i]);
        dJointID j;
        if (i % 12 == 0) {
            j = dJointCreateHinge(s->world, 0);
            dJointAttach(j, s->bodies[i], s->bodies[i + 1]);
            dJointSetHingeAnchor(j, p[0] + 0.45, p[1], p[2]);
            dJointSetHingeAxis(j, 0, 1, 0);
        } else {
            j = dJointCreateBall(s->world, 0);
            dJointAttach(j, s->bodies[i], s->bodies[i + 1]);
            dJointSetBallAnchor(j, p[0] + 0.45, p[1], p[2]);
        }
    }
}

static void step(scene *s, int quick_solver)
{
    dSpaceCollide(s->space, s, near_cb);
    if (quick_solver) dWorldQuickStep(s->world, 0.01);
    else dWorldStep(s->world, 0.01);
    dJointGroupEmpty(s->contacts);
}

static rc_u64 state_hash(scene *s)
{
    rc_u64 h = 0xcbf29ce484222325ull;
    int i;
    for (i = 0; i < s->n; i++) {
        h = rc_hash_more(h, dBodyGetPosition(s->bodies[i]), sizeof(dReal) * 3);
        h = rc_hash_more(h, dBodyGetQuaternion(s->bodies[i]), sizeof(dReal) * 4);
        h = rc_hash_more(h, dBodyGetLinearVel(s->bodies[i]), sizeof(dReal) * 3);
    }
    return h;
}

static void destroy(scene *s)
{
    dJointGroupDestroy(s->contacts);
    dSpaceDestroy(s->space);
    dWorldDestroy(s->world);
    free(s->bodies);
}

int RC_CALL rc_test(char *out, int cap)
{
    scene s;
    int solver, i, k;
    RC_BEGIN(out, cap);
    dInitODE2(0);
    {
        const char *cfg = dGetConfiguration();
        rc_printf(o, "ODE %s\n", dCheckConfiguration("ODE_double_precision") ? "double precision" : "single precision");
        (void)cfg;
    }
    for (solver = 0; solver < 2; solver++) {
        build(&s, 40);
        for (k = 0; k < 6; k++) {
            for (i = 0; i < 50; i++) step(&s, solver);
            {
                const dReal *p0 = dBodyGetPosition(s.bodies[0]), *p7 = dBodyGetPosition(s.bodies[37]);
                rc_printf(o, "%s step %3d: " RC_HASH_FMT "  b0 %.9f %.9f %.9f  b37 %.9f %.9f %.9f\n", solver ? "quick" : "exact",
                          (k + 1) * 50, RC_HASH_ARG(state_hash(&s)), p0[0], p0[1], p0[2], p7[0], p7[1], p7[2]);
            }
        }
        destroy(&s);
    }
    {
        /* a ray against a few shapes, and the mass helpers */
        dSpaceID sp = dSimpleSpaceCreate(0);
        dGeomID ray = dCreateRay(sp, 10), box = dCreateBox(0, 1, 2, 3), sph = dCreateSphere(0, 0.7);
        dContactGeom cg;
        dMass m, m2;
        dGeomRaySet(ray, -5, 0.1, 0.2, 1, 0, 0);
        dGeomSetPosition(sph, 0, 0, 1);
        rc_printf(o, "ray-box %d", dCollide(ray, box, 1, &cg, sizeof cg));
        rc_printf(o, " at %.9f %.9f %.9f depth %.9f\n", cg.pos[0], cg.pos[1], cg.pos[2], cg.depth);
        rc_printf(o, "ray-sphere %d", dCollide(ray, sph, 1, &cg, sizeof cg));
        rc_printf(o, " at %.9f %.9f %.9f depth %.9f\n", cg.pos[0], cg.pos[1], cg.pos[2], cg.depth);
        dMassSetBoxTotal(&m, 2.5, 1, 2, 3);
        dMassSetSphereTotal(&m2, 1.5, 0.5);
        dMassTranslate(&m2, 1, 0, 0);
        dMassAdd(&m, &m2);
        rc_printf(o, "mass %.9f c %.9f %.9f %.9f I %.9f %.9f %.9f\n", m.mass, m.c[0], m.c[1], m.c[2], m.I[0], m.I[5], m.I[10]);
        dGeomDestroy(box);
        dGeomDestroy(sph);
        dSpaceDestroy(sp);
    }
    dCloseODE();
    RC_END();
}

int RC_CALL rc_bench_count(void) { return 1; }
const char *RC_CALL rc_bench_name(int i) { (void)i; return "ODE (100 bodies, 300 steps)"; }

unsigned RC_CALL rc_bench(int i, int quick)
{
    scene s;
    int k;
    rc_u64 h;
    (void)i;
    dInitODE2(0);
    build(&s, 100);
    for (k = 0; k < (quick ? 30 : 300); k++) step(&s, 1);
    h = state_hash(&s);
    destroy(&s);
    dCloseODE();
    return (unsigned)h;
}
