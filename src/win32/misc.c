/*
 * The odd functions old DLLs import from user32, winmm and advapi32:
 * message boxes (logged), wsprintf, the multimedia timer, the user name
 * and a registry that has nothing in it.
 *
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2026 isnotnullable
 */
#include "win32.h"

#include <ctype.h>
#include <stdlib.h>

#define FN(name) static void name(b32_process *p, void *u, const b32_val *a, b32_val *r)
#define USE b32_win32 *w = (b32_win32 *)u; (void)p; (void)a; (void)r; (void)w

uint64_t w32_ticks_us(b32_win32 *w);

FN(u_MessageBoxA)
{
    const char *text, *cap;
    USE;
    text = a[1].p ? w32_str(w, a[1].p) : "";
    cap = a[2].p ? w32_str(w, a[2].p) : "";
    b32_proc_log(p, B32_LOG_WARN, "MessageBox \"%s\": %s", cap ? cap : "?", text ? text : "?");
    r->i = 1;    /* IDOK */
}

/* wsprintfA(buf, fmt, ...): at most 1024 bytes with the terminator */
static void wsprint(b32_win32 *w, uint32_t dst, uint32_t fmt, uint32_t va, b32_val *r)
{
    char buf[1024];
    size_t n;
    uint8_t *q;
    uint32_t v = va;
    if (w32_strlen(w, fmt, 0) < 0) return;
    n = b32_vformat(w->p, buf, sizeof buf, NULL, 0, fmt, &v);
    if (n > sizeof buf - 1) n = sizeof buf - 1;
    q = w32_wr(w, dst, (uint32_t)n + 1);
    if (!q) return;
    memcpy(q, buf, n + 1);
    r->i = (int32_t)n;
}
FN(u_wsprintfA) { USE; wsprint(w, a[0].p, a[1].p, a[2].p, r); }

static void case_map(b32_win32 *w, uint32_t s, int upper, b32_val *r)
{
    long n, i;
    uint8_t *q;
    if (s < 0x10000u) { r->u = (uint32_t)(upper ? toupper((int)s & 0xFF) : tolower((int)s & 0xFF)); return; }
    n = w32_strlen(w, s, 0);
    q = n >= 0 ? w32_wr(w, s, (uint32_t)n) : NULL;
    if (!q) return;
    for (i = 0; i < n; i++) if (q[i] < 0x80) q[i] = (uint8_t)(upper ? toupper(q[i]) : tolower(q[i]));
    r->u = s;
}
FN(u_CharUpperA) { USE; case_map(w, a[0].p, 1, r); }
FN(u_CharLowerA) { USE; case_map(w, a[0].p, 0, r); }

FN(m_timeGetTime) { USE; r->u = (uint32_t)(w32_ticks_us(w) / 1000u); }
FN(m_zero) { USE; r->u = 0; }

FN(a_GetUserNameA)
{
    uint32_t n;
    uint8_t *q;
    USE;
    n = w32_rd32(w, a[1].p);
    if (n < 7) { w32_wr32(w, a[1].p, 7); w32_set_last_error(w, W32_ERROR_INSUFFICIENT_BUFFER); return; }
    q = w32_wr(w, a[0].p, 7);
    if (!q) return;
    memcpy(q, "player", 7);
    w32_wr32(w, a[1].p, 7);
    r->i = 1;
}
FN(a_not_found) { USE; r->i = W32_ERROR_FILE_NOT_FOUND; }
FN(a_denied) { USE; r->i = W32_ERROR_ACCESS_DENIED; }

#define S B32_STDCALL
static const w32_export user32[] = {
    { "MessageBoxA", "i(pppu)", S, u_MessageBoxA },
    { "wsprintfA", "i(pp.)", B32_CDECL, u_wsprintfA },
    { "wvsprintfA", "i(ppp)", S, u_wsprintfA },
    { "CharUpperA", "p(p)", S, u_CharUpperA },
    { "CharLowerA", "p(p)", S, u_CharLowerA },
};
static const w32_export winmm[] = {
    { "timeGetTime", "u()", S, m_timeGetTime },
    { "timeBeginPeriod", "u(u)", S, m_zero },
    { "timeEndPeriod", "u(u)", S, m_zero },
};
static const w32_export advapi32[] = {
    { "GetUserNameA", "i(pp)", S, a_GetUserNameA },
    { "RegOpenKeyA", "i(upp)", S, a_not_found },
    { "RegOpenKeyExA", "i(upuup)", S, a_not_found },
    { "RegCreateKeyExA", "i(upupuuppp)", S, a_denied },
    { "RegQueryValueExA", "i(uppppp)", S, a_not_found },
    { "RegSetValueExA", "i(upuupu)", S, a_denied },
    { "RegCloseKey", "i(u)", S, m_zero },
};
#undef S

void w32_misc_init(b32_win32 *w)
{
    w32_register(w, "user32", user32, sizeof user32 / sizeof user32[0]);
    w32_register(w, "winmm", winmm, sizeof winmm / sizeof winmm[0]);
    w32_register(w, "advapi32", advapi32, sizeof advapi32 / sizeof advapi32[0]);
}
