/*
 * b32_q2smoke: a Quake 2 game DLL (gamex86.dll: baseq2, ctf, xatrix,
 * rogue, or a mod built the same way) through bridge32, as a smoke test.
 * The tool stands in for the engine with a minimal server: a flat floor
 * at z = 0 and no BSP, so traces hit only the floor and every point is in
 * view. It spawns a small level (items, monsters, a barrel), connects a
 * player, runs frames with movement and fire, sends cheats and server
 * commands, saves and reloads the game and the level (single player), and
 * disconnects. It passes when the game neither calls gi.error nor stops
 * the emulator, and the player is still in the game at the end.
 *
 * The game's interface is version 3 of the published game_import_t and
 * game_export_t, with the 3.20 edict and pmove layouts; the definitions
 * here are this file's own.
 *
 * Usage: b32_q2smoke [options] GAMEX86.DLL
 *   --frames N        server frames at 10 Hz (default 300)
 *   --set NAME VALUE  a cvar before the game starts (deathmatch 1, skill 3, ...)
 *   --map NAME        the map name the game is told (default base1)
 *   --root DIR        the guest's file directory, for saves (default: current)
 *   -v                print every message the game sends to the server
 * Exits 77 (skipped) when no DLL is given.
 *
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2026 isnotnullable
 */
#ifndef _WIN32
#define _POSIX_C_SOURCE 200809L
#endif
#include "bridge32/bridge32.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
static double now_s(void)
{
    LARGE_INTEGER f, c;
    QueryPerformanceFrequency(&f);
    QueryPerformanceCounter(&c);
    return (double)c.QuadPart / (double)f.QuadPart;
}
#else
#include <time.h>
static double now_s(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec + ts.tv_nsec * 1e-9;
}
#endif

/* ---- the game's structures, as offsets ---- */

/* game_export_t */
enum {
    GE_APIVERSION = 0, GE_INIT = 4, GE_SHUTDOWN = 8, GE_SPAWNENTITIES = 12, GE_WRITEGAME = 16, GE_READGAME = 20,
    GE_WRITELEVEL = 24, GE_READLEVEL = 28, GE_CLIENTCONNECT = 32, GE_CLIENTBEGIN = 36, GE_CLIENTUSERINFOCHANGED = 40,
    GE_CLIENTDISCONNECT = 44, GE_CLIENTCOMMAND = 48, GE_CLIENTTHINK = 52, GE_RUNFRAME = 56, GE_SERVERCOMMAND = 60,
    GE_EDICTS = 64, GE_EDICT_SIZE = 68, GE_NUM_EDICTS = 72, GE_MAX_EDICTS = 76
};

/* edict_t: entity_state_t, then the server's part, then the game's own */
enum {
    ED_ORIGIN = 4, ED_MODELINDEX = 40, ED_CLIENT = 84, ED_INUSE = 88, ED_LINKCOUNT = 92, ED_MINS = 188, ED_MAXS = 200,
    ED_ABSMIN = 212, ED_ABSMAX = 224, ED_SIZE = 236, ED_SOLID = 248, ED_CLASSNAME = 280
};
enum { SOLID_NOT, SOLID_TRIGGER, SOLID_BBOX, SOLID_BSP };
enum { AREA_SOLID = 1, AREA_TRIGGERS = 2 };

/* gclient_t starts with player_state_t; stats[STAT_HEALTH] */
#define CL_HEALTH 122

/* cvar_t */
enum { CV_NAME = 0, CV_STRING = 4, CV_LATCHED = 8, CV_FLAGS = 12, CV_MODIFIED = 16, CV_VALUE = 20, CV_NEXT = 24, CV_SIZE = 28 };

/* pmove_t, with pmove_state_t at 0 and usercmd_t at 28 */
enum {
    PM_TYPE = 0, PM_ORIGIN = 4, PM_VELOCITY = 10, PM_FLAGS = 16, PM_DELTA = 20, PM_CMD = 28, PM_NUMTOUCH = 48,
    PM_VIEWANGLES = 180, PM_VIEWHEIGHT = 192, PM_MINS = 196, PM_MAXS = 208, PM_GROUND = 220, PM_WATERTYPE = 224,
    PM_WATERLEVEL = 228
};
/* usercmd_t */
enum { UC_MSEC = 0, UC_BUTTONS = 1, UC_ANGLES = 2, UC_FORWARD = 8, UC_SIDE = 10, UC_UP = 12, UC_SIZE = 16 };

/* ---- the server ---- */

static b32_process *P;
static b32_mem *M;
static uint32_t ge;            /* game_export_t */
static uint32_t nullsurf;      /* csurface_t for traces */
static int verbose, failed, nprints, nconfig, nwrites, nmulticast, nunicast, ncommands;
static const char *game_error;

#define MAX_NAMES 512
static char *models[MAX_NAMES], *sounds[MAX_NAMES], *images[MAX_NAMES];
static int nmodels, nsounds, nimages;

typedef struct { uint32_t addr; int tag; } tagged;
static tagged *tags;
static int ntags, captags;

typedef struct { char *name; uint32_t addr; } cvar_entry;
static cvar_entry cvars[256];
static int ncvars;

#define MAX_TOKENS 16
static uint32_t tok_addr[MAX_TOKENS], args_addr;
static int ntok;

static uint32_t rd32(uint32_t a) { uint32_t v = 0; b32_mem_read(M, a, &v, 4); return v; }
static void wr32(uint32_t a, uint32_t v) { b32_mem_write(M, a, &v, 4); }
static float rdf(uint32_t a) { float v = 0; b32_mem_read(M, a, &v, 4); return v; }
static void wrf(uint32_t a, float v) { b32_mem_write(M, a, &v, 4); }
static int16_t rd16(uint32_t a) { int16_t v = 0; b32_mem_read(M, a, &v, 2); return v; }
static void wr16(uint32_t a, int16_t v) { b32_mem_write(M, a, &v, 2); }
static void rdvec(uint32_t a, float v[3]) { if (a) b32_mem_read(M, a, v, 12); else v[0] = v[1] = v[2] = 0; }
static void wrvec(uint32_t a, const float v[3]) { b32_mem_write(M, a, v, 12); }

static uint32_t edicts(void) { return rd32(ge + GE_EDICTS); }
static uint32_t edict_size(void) { return rd32(ge + GE_EDICT_SIZE); }
static uint32_t edict(int n) { return edicts() + (uint32_t)n * edict_size(); }
static int num_edicts(void) { return (int)rd32(ge + GE_NUM_EDICTS); }

static b32_val V(uint32_t u) { b32_val v; memset(&v, 0, sizeof v); v.u = u; return v; }

static void report(const char *kind, const char *text)
{
    nprints++;
    if (verbose) printf("  %s: %s%s", kind, text, *text && text[strlen(text) - 1] == '\n' ? "" : "\n");
}

static void fmt(const b32_val *args, int nargs, char *out, size_t cap)
{
    if (b32_process_format(P, out, cap, args[nargs - 1].p, args[nargs].p) < 0) snprintf(out, cap, "(unreadable format)");
}

static void gi_bprintf(b32_process *p, void *u, const b32_val *a, b32_val *r)
{ char s[2048]; (void)p; (void)u; (void)r; fmt(a, 2, s, sizeof s); report("bprint", s); }
static void gi_dprintf(b32_process *p, void *u, const b32_val *a, b32_val *r)
{ char s[2048]; (void)p; (void)u; (void)r; fmt(a, 1, s, sizeof s); report("dprint", s); }
static void gi_cprintf(b32_process *p, void *u, const b32_val *a, b32_val *r)
{ char s[2048]; (void)p; (void)u; (void)r; fmt(a, 3, s, sizeof s); report("cprint", s); }
static void gi_centerprintf(b32_process *p, void *u, const b32_val *a, b32_val *r)
{ char s[2048]; (void)p; (void)u; (void)r; fmt(a, 2, s, sizeof s); report("centerprint", s); }

static void gi_error(b32_process *p, void *u, const b32_val *a, b32_val *r)
{
    static char s[2048];
    (void)u; (void)r;
    fmt(a, 1, s, sizeof s);
    printf("  game error: %s\n", s);
    game_error = s;
    b32_cpu_request_exit(b32_process_cpu(p), B32_EXIT_HOST);
}

static void gi_ignore(b32_process *p, void *u, const b32_val *a, b32_val *r) { (void)p; (void)u; (void)a; (void)r; }

static void gi_configstring(b32_process *p, void *u, const b32_val *a, b32_val *r)
{ (void)p; (void)u; (void)a; (void)r; nconfig++; }

static int name_index(char **table, int *n, uint32_t s)
{
    const char *name = s ? b32_process_str(P, s) : NULL;
    int i;
    if (!name || !*name) return 0;
    for (i = 0; i < *n; i++) if (!strcmp(table[i], name)) return i + 1;
    if (*n >= MAX_NAMES - 1) return 0;
    table[*n] = (char *)malloc(strlen(name) + 1);
    strcpy(table[*n], name);
    return ++*n;
}
static void gi_modelindex(b32_process *p, void *u, const b32_val *a, b32_val *r)
{ (void)p; (void)u; r->i = name_index(models, &nmodels, a[0].p); }
static void gi_soundindex(b32_process *p, void *u, const b32_val *a, b32_val *r)
{ (void)p; (void)u; r->i = name_index(sounds, &nsounds, a[0].p); }
static void gi_imageindex(b32_process *p, void *u, const b32_val *a, b32_val *r)
{ (void)p; (void)u; r->i = name_index(images, &nimages, a[0].p); }

static void link_bounds(uint32_t e)
{
    float org[3], mn[3], mx[3], v[3];
    int i;
    rdvec(e + ED_ORIGIN, org);
    rdvec(e + ED_MINS, mn);
    rdvec(e + ED_MAXS, mx);
    for (i = 0; i < 3; i++) v[i] = mx[i] - mn[i];
    wrvec(e + ED_SIZE, v);
    for (i = 0; i < 3; i++) v[i] = org[i] + mn[i] - 1;
    wrvec(e + ED_ABSMIN, v);
    for (i = 0; i < 3; i++) v[i] = org[i] + mx[i] + 1;
    wrvec(e + ED_ABSMAX, v);
}

static void gi_setmodel(b32_process *p, void *u, const b32_val *a, b32_val *r)
{
    uint32_t e = a[0].p;
    const char *name = a[1].p ? b32_process_str(p, a[1].p) : "";
    (void)u; (void)r;
    wr32(e + ED_MODELINDEX, (uint32_t)name_index(models, &nmodels, a[1].p));
    if (name && name[0] == '*') {
        /* a brush model: no BSP here, so a 64-unit block */
        float mn[3] = { -32, -32, 0 }, mx[3] = { 32, 32, 64 };
        wrvec(e + ED_MINS, mn);
        wrvec(e + ED_MAXS, mx);
        link_bounds(e);
    }
}

/* the floor: everything below z = 0 is solid */
static void gi_trace(b32_process *p, void *u, const b32_val *a, b32_val *r)
{
    float start[3], mins[3], end[3], endpos[3], normal[3] = { 0, 0, 1 };
    float sb, eb, frac = 1;
    uint8_t *t = (uint8_t *)r->h;
    int32_t one = 1, solid = 1;
    uint32_t ent = edicts();
    int i;
    (void)p; (void)u;
    rdvec(a[0].p, start);
    rdvec(a[1].p, mins);
    rdvec(a[3].p, end);
    sb = start[2] + mins[2];
    eb = end[2] + mins[2];
    memcpy(endpos, end, sizeof endpos);
    if (sb < 0) {
        memcpy(t + 0, &one, 4);   /* allsolid */
        memcpy(t + 4, &one, 4);   /* startsolid */
        frac = 0;
        memcpy(endpos, start, sizeof endpos);
    } else if (eb < 0) {
        frac = (sb - 0.03125f) / (sb - eb);
        if (frac < 0) frac = 0;
        for (i = 0; i < 3; i++) endpos[i] = start[i] + frac * (end[i] - start[i]);
    }
    memcpy(t + 8, &frac, 4);
    memcpy(t + 12, endpos, 12);
    if (frac < 1) {
        memcpy(t + 24, normal, 12);   /* plane.normal; dist 0 */
        t[40] = 2;                    /* plane.type: z */
        memcpy(t + 48, &solid, 4);    /* contents */
    }
    memcpy(t + 44, &nullsurf, 4);
    memcpy(t + 52, &ent, 4);
}

static void gi_pointcontents(b32_process *p, void *u, const b32_val *a, b32_val *r)
{
    float v[3];
    (void)p; (void)u;
    rdvec(a[0].p, v);
    r->i = v[2] < 0 ? 1 : 0;
}

static void gi_true(b32_process *p, void *u, const b32_val *a, b32_val *r) { (void)p; (void)u; (void)a; r->i = 1; }

static void gi_linkentity(b32_process *p, void *u, const b32_val *a, b32_val *r)
{
    uint32_t e = a[0].p;
    (void)p; (void)u; (void)r;
    link_bounds(e);
    wr32(e + ED_LINKCOUNT, rd32(e + ED_LINKCOUNT) + 1);
}

static void gi_boxedicts(b32_process *p, void *u, const b32_val *a, b32_val *r)
{
    float mn[3], mx[3], emn[3], emx[3];
    int i, k, n = 0, max = a[3].i, area = a[4].i;
    (void)p; (void)u;
    rdvec(a[0].p, mn);
    rdvec(a[1].p, mx);
    for (i = 1; i < num_edicts() && n < max; i++) {
        uint32_t e = edict(i);
        int solid = (int)rd32(e + ED_SOLID);
        if (!rd32(e + ED_INUSE)) continue;
        if (area == AREA_TRIGGERS ? solid != SOLID_TRIGGER : solid != SOLID_BBOX && solid != SOLID_BSP) continue;
        rdvec(e + ED_ABSMIN, emn);
        rdvec(e + ED_ABSMAX, emx);
        for (k = 0; k < 3; k++) if (emn[k] > mx[k] || emx[k] < mn[k]) break;
        if (k < 3) continue;
        wr32(a[2].p + 4u * (uint32_t)n++, e);
    }
    r->i = n;
}

/* player movement on the floor: no physics, just walking */
static void gi_pmove(b32_process *p, void *u, const b32_val *a, b32_val *r)
{
    uint32_t pm = a[0].p, cmd = pm + PM_CMD;
    float ang[3], mins[3] = { -16, -16, -24 }, maxs[3] = { 16, 16, 32 };
    float fwd = rd16(cmd + UC_FORWARD), side = rd16(cmd + UC_SIDE);
    float msec = (float)(uint8_t)(rd32(cmd) & 0xff);
    float yaw, vx, vy, len;
    int i;
    (void)p; (void)u; (void)r;
    for (i = 0; i < 3; i++) ang[i] = (float)(rd16(cmd + UC_ANGLES + 2u * i) + rd16(pm + PM_DELTA + 2u * i)) * (360.0f / 65536);
    wrvec(pm + PM_VIEWANGLES, ang);
    if (rd32(pm + PM_TYPE) == 0) {
        yaw = ang[1] * 3.14159265f / 180;
        vx = fwd * cosf(yaw) + side * sinf(yaw);
        vy = fwd * sinf(yaw) - side * cosf(yaw);
        len = sqrtf(vx * vx + vy * vy);
        if (len > 300) { vx *= 300 / len; vy *= 300 / len; }
        wr16(pm + PM_ORIGIN + 0, (int16_t)(rd16(pm + PM_ORIGIN + 0) + (int)(vx * msec / 1000 * 8)));
        wr16(pm + PM_ORIGIN + 2, (int16_t)(rd16(pm + PM_ORIGIN + 2) + (int)(vy * msec / 1000 * 8)));
        wr16(pm + PM_ORIGIN + 4, 24 * 8);
        wr16(pm + PM_VELOCITY + 0, (int16_t)(vx * 8));
        wr16(pm + PM_VELOCITY + 2, (int16_t)(vy * 8));
        wr16(pm + PM_VELOCITY + 4, 0);
        b32_mem_write(M, pm + PM_FLAGS, "\x04", 1);   /* on the ground */
    }
    wrvec(pm + PM_MINS, mins);
    wrvec(pm + PM_MAXS, maxs);
    wrf(pm + PM_VIEWHEIGHT, 22);
    wr32(pm + PM_GROUND, edicts());
    wr32(pm + PM_NUMTOUCH, 0);
    wr32(pm + PM_WATERTYPE, 0);
    wr32(pm + PM_WATERLEVEL, 0);
}

static void gi_multicast(b32_process *p, void *u, const b32_val *a, b32_val *r)
{ (void)p; (void)u; (void)a; (void)r; nmulticast++; }
static void gi_unicast(b32_process *p, void *u, const b32_val *a, b32_val *r)
{ (void)p; (void)u; (void)a; (void)r; nunicast++; }
static void gi_write(b32_process *p, void *u, const b32_val *a, b32_val *r)
{ (void)p; (void)u; (void)a; (void)r; nwrites++; }

static void gi_tagmalloc(b32_process *p, void *u, const b32_val *a, b32_val *r)
{
    uint32_t m = b32_process_calloc(p, a[0].u ? a[0].u : 1);
    (void)u;
    if (!m) { r->p = 0; return; }
    if (ntags == captags) {
        captags = captags ? captags * 2 : 1024;
        tags = (tagged *)realloc(tags, (size_t)captags * sizeof *tags);
    }
    tags[ntags].addr = m;
    tags[ntags].tag = a[1].i;
    ntags++;
    r->p = m;
}
static void gi_tagfree(b32_process *p, void *u, const b32_val *a, b32_val *r)
{
    int i;
    (void)u; (void)r;
    for (i = 0; i < ntags; i++)
        if (tags[i].addr == a[0].p) {
            b32_process_free(p, tags[i].addr);
            tags[i] = tags[--ntags];
            return;
        }
}
static void gi_freetags(b32_process *p, void *u, const b32_val *a, b32_val *r)
{
    int i;
    (void)u; (void)r;
    for (i = 0; i < ntags;)
        if (tags[i].tag == a[0].i) {
            b32_process_free(p, tags[i].addr);
            tags[i] = tags[--ntags];
        } else
            i++;
}

static void cvar_store(uint32_t cv, const char *value)
{
    b32_process_free(P, rd32(cv + CV_STRING));
    wr32(cv + CV_STRING, b32_process_strdup(P, value));
    wrf(cv + CV_VALUE, (float)atof(value));
    wr32(cv + CV_MODIFIED, 1);
}
static uint32_t cvar_find(const char *name)
{
    int i;
    for (i = 0; i < ncvars; i++) if (!strcmp(cvars[i].name, name)) return cvars[i].addr;
    return 0;
}
static uint32_t cvar_get(const char *name, const char *value, int flags)
{
    uint32_t cv = cvar_find(name);
    if (cv) { wr32(cv + CV_FLAGS, rd32(cv + CV_FLAGS) | (uint32_t)flags); return cv; }
    if (ncvars == 256 || !value) return 0;
    cv = b32_process_calloc(P, CV_SIZE);
    wr32(cv + CV_NAME, b32_process_strdup(P, name));
    wr32(cv + CV_FLAGS, (uint32_t)flags);
    if (ncvars) wr32(cv + CV_NEXT, cvars[ncvars - 1].addr);
    cvar_store(cv, value);
    cvars[ncvars].name = (char *)malloc(strlen(name) + 1);
    strcpy(cvars[ncvars].name, name);
    cvars[ncvars++].addr = cv;
    return cv;
}
static float cvar_value(const char *name) { uint32_t cv = cvar_find(name); return cv ? rdf(cv + CV_VALUE) : 0; }

static void gi_cvar(b32_process *p, void *u, const b32_val *a, b32_val *r)
{
    char name[256];
    (void)u;
    snprintf(name, sizeof name, "%s", b32_process_str(p, a[0].p));
    r->p = cvar_get(name, a[1].p ? b32_process_str(p, a[1].p) : NULL, a[2].i);
}
static void gi_cvar_set(b32_process *p, void *u, const b32_val *a, b32_val *r)
{
    char name[256];
    uint32_t cv;
    (void)u;
    snprintf(name, sizeof name, "%s", b32_process_str(p, a[0].p));
    cv = cvar_get(name, "", 0);
    if (cv) cvar_store(cv, b32_process_str(p, a[1].p));
    r->p = cv;
}

static void gi_argc(b32_process *p, void *u, const b32_val *a, b32_val *r) { (void)p; (void)u; (void)a; r->i = ntok; }
static void gi_argv(b32_process *p, void *u, const b32_val *a, b32_val *r)
{
    (void)p; (void)u;
    r->p = a[0].i >= 0 && a[0].i < ntok ? tok_addr[a[0].i] : tok_addr[MAX_TOKENS - 1];
}
static void gi_args(b32_process *p, void *u, const b32_val *a, b32_val *r) { (void)p; (void)u; (void)a; r->p = args_addr; }

static void gi_addcommandstring(b32_process *p, void *u, const b32_val *a, b32_val *r)
{
    (void)u; (void)r;
    report("command", b32_process_str(p, a[0].p));
}

/* the command line the next ClientCommand or ServerCommand reads */
static void set_command(const char *line)
{
    const char *s = line;
    char tok[256];
    int i;
    for (i = 0; i < ntok; i++) b32_process_free(P, tok_addr[i]);
    b32_process_free(P, args_addr);
    ntok = 0;
    args_addr = 0;
    while (*s && ntok < MAX_TOKENS - 1) {
        size_t n = 0;
        while (*s == ' ') s++;
        if (!*s) break;
        if (ntok == 1) args_addr = b32_process_strdup(P, s);
        if (*s == '"') {
            s++;
            while (*s && *s != '"' && n < sizeof tok - 1) tok[n++] = *s++;
            if (*s) s++;
        } else
            while (*s && *s != ' ' && n < sizeof tok - 1) tok[n++] = *s++;
        tok[n] = 0;
        tok_addr[ntok++] = b32_process_strdup(P, tok);
    }
    if (!args_addr) args_addr = b32_process_strdup(P, "");
    if (!tok_addr[MAX_TOKENS - 1]) tok_addr[MAX_TOKENS - 1] = b32_process_strdup(P, "");
}

/* ---- calling the game ---- */

static int gcall(int slot, const char *sig, const b32_val *a, b32_val *r, const char *what)
{
    b32_exit_info info;
    b32_val dummy;
    uint32_t fn = rd32(ge + (uint32_t)slot);
    if (failed) return 0;
    if (b32_process_call_sig(P, fn, B32_CC_CDECL, sig, a, r ? r : &dummy, &info) != B32_EXIT_NONE) {
        if (!game_error)
            printf("  %s stopped: exit %d at %08x: %s\n", what, (int)info.reason, (unsigned)info.eip, b32_process_error_text(P));
        failed = 1;
        return 0;
    }
    return 1;
}

static void client_command(uint32_t ent, const char *line)
{
    b32_val a[1];
    report("client command", line);
    set_command(line);
    a[0] = V(ent);
    gcall(GE_CLIENTCOMMAND, "v(p)", a, NULL, line);
    ncommands++;
}

static void server_command(const char *line)
{
    char full[300];
    snprintf(full, sizeof full, "sv %s", line);
    report("server command", line);
    set_command(full);
    gcall(GE_SERVERCOMMAND, "v()", NULL, NULL, line);
    ncommands++;
}

static int connect_client(uint32_t ent, uint32_t userinfo)
{
    b32_val a[2], r;
    a[0] = V(ent);
    a[1] = V(userinfo);
    if (!gcall(GE_CLIENTCONNECT, "i(pp)", a, &r, "ClientConnect")) return 0;
    if (!r.i) { printf("  ClientConnect refused the player\n"); failed = 1; return 0; }
    gcall(GE_CLIENTBEGIN, "v(p)", a, NULL, "ClientBegin");
    return !failed;
}

static const char *level =
    "{\n\"classname\" \"worldspawn\"\n\"message\" \"bridge32 smoke test\"\n\"sky\" \"unit1_\"\n\"sounds\" \"1\"\n}\n"
    "{\n\"classname\" \"info_player_start\"\n\"origin\" \"0 0 24\"\n\"angle\" \"0\"\n}\n"
    "{\n\"classname\" \"info_player_deathmatch\"\n\"origin\" \"-256 0 24\"\n\"angle\" \"0\"\n}\n"
    "{\n\"classname\" \"item_armor_jacket\"\n\"origin\" \"0 0 16\"\n}\n"
    "{\n\"classname\" \"weapon_shotgun\"\n\"origin\" \"64 0 16\"\n}\n"
    "{\n\"classname\" \"ammo_shells\"\n\"origin\" \"128 0 16\"\n}\n"
    "{\n\"classname\" \"item_health\"\n\"origin\" \"-64 0 16\"\n}\n"
    "{\n\"classname\" \"item_quad\"\n\"origin\" \"192 0 16\"\n}\n"
    "{\n\"classname\" \"monster_soldier_light\"\n\"origin\" \"512 0 24\"\n\"angle\" \"180\"\n}\n"
    "{\n\"classname\" \"monster_soldier\"\n\"origin\" \"512 128 24\"\n\"angle\" \"180\"\n}\n"
    "{\n\"classname\" \"monster_infantry\"\n\"origin\" \"640 -128 32\"\n\"angle\" \"180\"\n}\n"
    "{\n\"classname\" \"misc_explobox\"\n\"origin\" \"256 -128 0\"\n}\n"
    "{\n\"classname\" \"light\"\n\"origin\" \"0 0 128\"\n\"light\" \"200\"\n}\n"
    "{\n\"classname\" \"target_speaker\"\n\"origin\" \"0 0 64\"\n\"noise\" \"world/amb10.wav\"\n\"spawnflags\" \"1\"\n}\n"
    "{\n\"classname\" \"func_wall\"\n\"model\" \"*1\"\n}\n"
    "{\n\"classname\" \"trigger_multiple\"\n\"model\" \"*2\"\n\"message\" \"trigger touched\"\n\"wait\" \"1\"\n}\n";

typedef struct { char name[64]; int n; } cls_count;

static int cmp_cls(const void *x, const void *y)
{
    const cls_count *a = (const cls_count *)x, *b = (const cls_count *)y;
    return b->n != a->n ? b->n - a->n : strcmp(a->name, b->name);
}

static void summary(void)
{
    cls_count cls[128];
    int ncls = 0, i, k, inuse = 0;
    for (i = 0; i < num_edicts(); i++) {
        uint32_t e = edict(i), cn;
        const char *name;
        if (!rd32(e + ED_INUSE)) continue;
        inuse++;
        cn = rd32(e + ED_CLASSNAME);
        name = cn ? b32_process_str(P, cn) : "(none)";
        if (!name) name = "(unreadable)";
        for (k = 0; k < ncls; k++) if (!strcmp(cls[k].name, name)) break;
        if (k == ncls) {
            if (ncls == 128) continue;
            snprintf(cls[ncls].name, sizeof cls[ncls].name, "%s", name);
            cls[ncls++].n = 0;
        }
        cls[k].n++;
    }
    qsort(cls, (size_t)ncls, sizeof *cls, cmp_cls);
    printf("  edicts: %d in use of %d (max %u, %u bytes each)\n", inuse, num_edicts(), rd32(ge + GE_MAX_EDICTS), edict_size());
    printf("  classes:");
    for (k = 0; k < ncls; k++) printf(" %s%s x%d", k && k % 4 == 0 ? "\n          " : "", cls[k].name, cls[k].n);
    printf("\n");
}

int main(int argc, char **argv)
{
    const char *dll = NULL, *root = ".", *map = "base1";
    const char *sets[64];
    int nsets = 0, frames = 300, f, i;
    b32_process_config cfg;
    b32_win32_config wc;
    b32_module *m;
    FILE *fp;
    long len;
    void *img;
    uint32_t gi, gfn, ent, userinfo, cmd;
    b32_val a[4], r;
    b32_cpu_stats st;
    double t0;

    setvbuf(stdout, NULL, _IONBF, 0);
    for (i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--frames") && i + 1 < argc) frames = atoi(argv[++i]);
        else if (!strcmp(argv[i], "--set") && i + 2 < argc && nsets < 62) { sets[nsets++] = argv[i + 1]; sets[nsets++] = argv[i + 2]; i += 2; }
        else if (!strcmp(argv[i], "--map") && i + 1 < argc) map = argv[++i];
        else if (!strcmp(argv[i], "--root") && i + 1 < argc) root = argv[++i];
        else if (!strcmp(argv[i], "-v")) verbose = 1;
        else if (argv[i][0] != '-') dll = argv[i];
    }
    if (!dll || !*dll) { printf("no game DLL given: skipped\n"); return 77; }

    fp = fopen(dll, "rb");
    if (!fp) { printf("cannot read %s\n", dll); return 1; }
    fseek(fp, 0, SEEK_END);
    len = ftell(fp);
    fseek(fp, 0, SEEK_SET);
    img = malloc(len > 0 ? (size_t)len : 1);
    if (!img || fread(img, 1, (size_t)len, fp) != (size_t)len) { printf("cannot read %s\n", dll); return 1; }
    fclose(fp);

    memset(&cfg, 0, sizeof cfg);
    P = b32_process_create(&cfg);
    memset(&wc, 0, sizeof wc);
    wc.root = root;
    if (!P || b32_process_add_win32(P, &wc) != B32_OK) { printf("cannot create a process\n"); return 1; }
    M = b32_process_mem(P);
    if (b32_process_load(P, "gamex86.dll", img, (size_t)len, 0, &m) != B32_OK) {
        printf("load failed: %s\n", b32_process_error_text(P));
        return 1;
    }
    free(img);
    gfn = b32_module_export(m, "GetGameAPI");
    if (!gfn) { printf("%s exports no GetGameAPI\n", dll); return 1; }

    /* game_import_t, in its order */
    {
        static const struct { const char *sig; b32_host_fn fn; } imp[] = {
            { "v(ip.)", gi_bprintf }, { "v(p.)", gi_dprintf }, { "v(pip.)", gi_cprintf }, { "v(pp.)", gi_centerprintf },
            { "v(piifff)", gi_ignore },        /* sound */
            { "v(ppiifff)", gi_ignore },       /* positioned_sound */
            { "v(ip)", gi_configstring },
            { "v(p.)", gi_error },
            { "i(p)", gi_modelindex }, { "i(p)", gi_soundindex }, { "i(p)", gi_imageindex },
            { "v(pp)", gi_setmodel },
            { "{56}(pppppi)", gi_trace },
            { "i(p)", gi_pointcontents },
            { "i(pp)", gi_true }, { "i(pp)", gi_true },   /* inPVS, inPHS */
            { "v(ii)", gi_ignore },            /* SetAreaPortalState */
            { "i(ii)", gi_true },              /* AreasConnected */
            { "v(p)", gi_linkentity },
            { "v(p)", gi_ignore },             /* unlinkentity */
            { "i(pppii)", gi_boxedicts },
            { "v(p)", gi_pmove },
            { "v(pi)", gi_multicast }, { "v(pi)", gi_unicast },
            { "v(i)", gi_write }, { "v(i)", gi_write }, { "v(i)", gi_write }, { "v(i)", gi_write },   /* char byte short long */
            { "v(f)", gi_write }, { "v(p)", gi_write }, { "v(p)", gi_write }, { "v(p)", gi_write },   /* float string position dir */
            { "v(f)", gi_write },              /* angle */
            { "p(ii)", gi_tagmalloc }, { "v(p)", gi_tagfree }, { "v(i)", gi_freetags },
            { "p(ppi)", gi_cvar }, { "p(pp)", gi_cvar_set }, { "p(pp)", gi_cvar_set },
            { "i()", gi_argc }, { "p(i)", gi_argv }, { "p()", gi_args },
            { "v(p)", gi_addcommandstring },
            { "v(fi)", gi_ignore },            /* DebugGraph */
        };
        int n = (int)(sizeof imp / sizeof imp[0]);
        gi = b32_process_calloc(P, 4u * (uint32_t)n);
        for (i = 0; i < n; i++) {
            uint32_t cb = b32_process_make_callback(P, B32_CC_CDECL, imp[i].sig, imp[i].fn, NULL);
            if (!cb) { printf("cannot make callback %d\n", i); return 1; }
            wr32(gi + 4u * (uint32_t)i, cb);
        }
    }
    nullsurf = b32_process_calloc(P, 32);

    /* the cvars a listen server has before the game starts */
    cvar_get("maxclients", "1", 0);
    cvar_get("deathmatch", "0", 0);
    cvar_get("coop", "0", 0);
    cvar_get("skill", "1", 0);
    cvar_get("game", "", 0);
    for (i = 0; i < nsets; i += 2) {
        uint32_t cv = cvar_get(sets[i], sets[i + 1], 0);
        if (cv) cvar_store(cv, sets[i + 1]);
    }

    t0 = now_s();
    printf("%s\n", dll);
    a[0] = V(gi);
    {
        b32_exit_info info;
        if (b32_process_call_sig(P, gfn, B32_CC_CDECL, "p(p)", a, &r, &info) != B32_EXIT_NONE || !r.p) {
            printf("  GetGameAPI failed: %s\n", b32_process_error_text(P));
            return 1;
        }
    }
    ge = r.p;
    printf("  game API version %u\n", rd32(ge + GE_APIVERSION));
    if (rd32(ge + GE_APIVERSION) != 3) { printf("  not version 3: FAILED\n"); return 1; }

    gcall(GE_INIT, "v()", NULL, NULL, "Init");
    a[0] = V(b32_process_strdup(P, map));
    a[1] = V(b32_process_strdup(P, level));
    a[2] = V(b32_process_strdup(P, ""));
    gcall(GE_SPAWNENTITIES, "v(ppp)", a, NULL, "SpawnEntities");
    if (!failed) {
        printf("  spawned:\n");
        summary();
    }

    userinfo = b32_process_calloc(P, 512);
    b32_mem_write(M, userinfo, "\\name\\bridge32\\skin\\male/grunt\\hand\\0\\fov\\90\\rate\\25000\\msg\\1\\spectator\\0\\ip\\127.0.0.1",
                  sizeof "\\name\\bridge32\\skin\\male/grunt\\hand\\0\\fov\\90\\rate\\25000\\msg\\1\\spectator\\0\\ip\\127.0.0.1");
    ent = edict(1);
    if (!failed) connect_client(ent, userinfo);

    cmd = b32_process_calloc(P, UC_SIZE);
    for (f = 0; f < frames && !failed; f++) {
        uint8_t uc[UC_SIZE];
        int16_t yaw = (int16_t)((f % 120 < 60 ? f % 60 : 60 - f % 60) * 182), fwd = (int16_t)(f % 80 < 40 ? 200 : -200);
        int16_t side = (int16_t)(f % 50 < 10 ? 150 : 0), pitch = (int16_t)(f > 150 ? 1200 : 0);
        memset(uc, 0, sizeof uc);
        uc[UC_MSEC] = 100;
        uc[UC_BUTTONS] = (uint8_t)(f >= 8 && f % 6 < 2);   /* attack */
        memcpy(uc + UC_ANGLES, &pitch, 2);
        memcpy(uc + UC_ANGLES + 2, &yaw, 2);
        memcpy(uc + UC_FORWARD, &fwd, 2);
        memcpy(uc + UC_SIDE, &side, 2);
        b32_mem_write(M, cmd, uc, sizeof uc);
        a[0] = V(ent);
        a[1] = V(cmd);
        gcall(GE_CLIENTTHINK, "v(pp)", a, NULL, "ClientThink");
        gcall(GE_RUNFRAME, "v()", NULL, NULL, "RunFrame");

        switch (f) {
        case 5: client_command(ent, "god"); client_command(ent, "give all"); break;
        case 7: client_command(ent, "use rocket launcher"); break;
        case 30: client_command(ent, "use super shotgun"); client_command(ent, "inven"); client_command(ent, "invnext"); break;
        case 40: client_command(ent, "weapnext"); client_command(ent, "weapprev"); client_command(ent, "score"); client_command(ent, "help"); break;
        case 45: client_command(ent, "use grenade launcher"); client_command(ent, "say hello from bridge32"); break;
        case 50:
            server_command("addip 10.0.0.1");
            server_command("listip");
            server_command("removeip 10.0.0.1");
            break;
        case 60:
            b32_mem_write(M, userinfo, "\\name\\bridge32b\\skin\\female/athena\\hand\\1\\fov\\100\\rate\\25000\\msg\\1\\spectator\\0",
                          sizeof "\\name\\bridge32b\\skin\\female/athena\\hand\\1\\fov\\100\\rate\\25000\\msg\\1\\spectator\\0");
            a[0] = V(ent);
            a[1] = V(userinfo);
            gcall(GE_CLIENTUSERINFOCHANGED, "v(pp)", a, NULL, "ClientUserinfoChanged");
            break;
        case 70: client_command(ent, "use hyperblaster"); client_command(ent, "players"); client_command(ent, "wave 1"); break;
        case 90: client_command(ent, "use railgun"); break;
        case 100:
            if (cvar_value("deathmatch") == 0 && cvar_value("coop") == 0) {
                /* save and reload, the order a server uses */
                uint32_t gname = b32_process_strdup(P, "q2smoke-game.ssv"), lname = b32_process_strdup(P, "q2smoke-level.sav");
                a[0] = V(lname);
                gcall(GE_WRITELEVEL, "v(p)", a, NULL, "WriteLevel");
                a[0] = V(gname); a[1] = V(0);
                gcall(GE_WRITEGAME, "v(pi)", a, NULL, "WriteGame");
                a[0] = V(gname);
                gcall(GE_READGAME, "v(p)", a, NULL, "ReadGame");
                a[0] = V(lname);
                gcall(GE_READLEVEL, "v(p)", a, NULL, "ReadLevel");
                ent = edict(1);
                if (!failed) {
                    printf("  saved and reloaded at frame %d\n", f);
                    connect_client(ent, userinfo);
                }
            }
            break;
        case 120: client_command(ent, "use bfg10k"); break;
        case 140: client_command(ent, "use chaingun"); client_command(ent, "drop shells"); break;
        default: break;
        }
    }

    if (!failed) {
        uint32_t client = rd32(ent + ED_CLIENT);
        int health = client ? rd16(client + CL_HEALTH) : 0;
        printf("  after %d frames:\n", frames);
        summary();
        printf("  player: %s, health %d\n", rd32(ent + ED_INUSE) ? "in the game" : "NOT IN THE GAME", health);
        if (!rd32(ent + ED_INUSE)) failed = 1;
        a[0] = V(ent);
        gcall(GE_CLIENTDISCONNECT, "v(p)", a, NULL, "ClientDisconnect");
        gcall(GE_SHUTDOWN, "v()", NULL, NULL, "Shutdown");
    }
    b32_cpu_get_stats(b32_process_cpu(P), &st);
    printf("  %d messages, %d config strings, %d models, %d sounds, %d images, %d message writes, %d multicasts, %d unicasts, %d commands\n",
           nprints, nconfig, nmodels, nsounds, nimages, nwrites, nmulticast, nunicast, ncommands);
    printf("  %.0f ms, %.0f M guest instructions\n", (now_s() - t0) * 1e3, (double)st.instructions / 1e6);
    b32_process_destroy(P);
    {
        /* the save files stay out of the root */
        static const char *const saves[] = { "q2smoke-game.ssv", "q2smoke-level.sav" };
        char path[1200];
        for (i = 0; i < 2; i++) {
            snprintf(path, sizeof path, "%s/%s", root, saves[i]);
            remove(path);
        }
    }
    printf("%s\n", failed ? "FAILED" : "ok");
    return failed ? 1 : 0;
}
