/*
 * The built-in Windows imports: setup, checked guest memory access,
 * registration, the path sandbox, host files, handles and module handles.
 * The functions themselves are in kernel32.c, msvcrt*.c and misc.c.
 *
 * Written from Microsoft's public API documentation; no code comes from
 * other Windows reimplementations.
 *
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2026 isnotnullable
 */
#include "win32.h"

#include <ctype.h>
#include <errno.h>
#include <stdlib.h>
#include <sys/stat.h>
#include <time.h>

#ifdef _WIN32
#  define WIN32_LEAN_AND_MEAN
#  include <windows.h>
#else
#  include <dirent.h>
#  include <sys/time.h>
#endif

/* ---- checked guest memory ----------------------------------------------------- */

void w32_fault(b32_win32 *w, u32 a, b32 write) { b32_process_raise_fault(w->p, a, write); }

static u8 *check(b32_win32 *w, u32 a, u32 n, b32 write) { return b32_proc_check(w->p, a, n, write); }

u8 *w32_rd(b32_win32 *w, u32 a, u32 n) { return check(w, a, n, 0); }
u8 *w32_wr(b32_win32 *w, u32 a, u32 n) { return check(w, a, n, 1); }

long w32_strlen(b32_win32 *w, u32 a, b32 wide)
{
    b32_mem *m = w->p->mem;
    u32 at = a, ok_page = 0xFFFFFFFFu, step = wide ? 2u : 1u;
    long n = 0;
    if (!wide) {
        /* a page at a time */
        for (;;) {
            u8 f = m->pflags[at >> 12];
            u32 k = 0x1000u - (at & 0xFFFu);
            const u8 *q = m->base + at, *z;
            if (!(f & B32_PF_MAPPED) || !(f & B32_PF_R)) { w32_fault(w, at, 0); return -1; }
            z = (const u8 *)memchr(q, 0, k);
            if (z) return n + (long)(z - q);
            n += (long)k;
            at += k;
            if (at == 0) { w32_fault(w, 0, 0); return -1; }
        }
    }
    for (;;) {
        u32 pg0 = at >> 12, pg1 = (u32)((u64)at + step - 1) >> 12, pg;
        const u8 *q;
        for (pg = pg0;; pg++) {
            if (pg != ok_page) {
                u8 f = m->pflags[pg & 0xFFFFFu];
                if (!(f & B32_PF_MAPPED) || !(f & B32_PF_R) || pg > 0xFFFFFu) {
                    w32_fault(w, pg == pg0 ? at : pg << 12, 0);
                    return -1;
                }
                ok_page = pg;
            }
            if (pg == pg1) break;
        }
        q = m->base + at;
        if (wide ? (q[0] | q[1]) == 0 : q[0] == 0) return n;
        n++;
        at += step;
        if (at < step) { w32_fault(w, 0, 0); return -1; }
    }
}

const char *w32_str(b32_win32 *w, u32 a)
{
    if (w32_strlen(w, a, 0) < 0) return NULL;
    return (const char *)w->p->mem->base + a;
}

int w32_wstr(b32_win32 *w, u32 a, char *out, size_t size)
{
    long n = w32_strlen(w, a, 1), i;
    const u8 *q;
    if (n < 0) return 0;
    q = w->p->mem->base + a;
    for (i = 0; i < n && (size_t)i + 1 < size; i++) {
        u32 ch = q[2 * i] | q[2 * i + 1] << 8;
        out[i] = (char)(ch < 0x100 ? ch : '?');
    }
    if (size) out[(size_t)i < size ? (size_t)i : size - 1] = 0;
    return 1;
}

int w32_put_wstr(b32_win32 *w, u32 a, u32 n, const char *s)
{
    size_t len = strlen(s), i;
    u8 *q;
    if (!n) return 1;
    if (len + 1 > n) len = n - 1;
    q = w32_wr(w, a, (u32)(2 * (len + 1)));
    if (!q) return 0;
    for (i = 0; i <= len; i++) {
        u32 ch = i < len ? (u8)s[i] : 0;
        q[2 * i] = (u8)ch;
        q[2 * i + 1] = 0;
    }
    return 1;
}

u32 w32_rd32(b32_win32 *w, u32 a)
{
    u8 *q = w32_rd(w, a, 4);
    u32 v = 0;
    if (q) memcpy(&v, q, 4);
    return v;
}

void w32_wr32(b32_win32 *w, u32 a, u32 v)
{
    u8 *q = w32_wr(w, a, 4);
    if (q) memcpy(q, &v, 4);
}

void w32_set_last_error(b32_win32 *w, u32 e)
{
    b32_mem_write(w->p->mem, w->p->teb + TEB_LAST_ERROR, &e, 4);
}

/* errno, with _doserrno after it: the first thread's are in the CRT's data
 * page, every other thread's in a block of its own, made on first use. */
u32 w32_errno_addr(b32_win32 *w)
{
    b32_thread *t = w->p->cur;
    if (t == &w->p->main_thread) return w->errno_addr;
    if (!t->errno_addr) t->errno_addr = b32_heap_alloc(w->p, 8, 0, 1);
    return t->errno_addr ? t->errno_addr : w->errno_addr;
}

void w32_set_errno(b32_win32 *w, int e)
{
    u32 v = (u32)e;
    b32_mem_write(w->p->mem, w32_errno_addr(w), &v, 4);
}

/* ---- registration ------------------------------------------------------------------ */

/* Built-in functions that translated code may call without leaving host
 * code (b32_proc_last_import_leaf): they never call guest code, never end
 * the run and never map, unmap or protect guest memory. Hot ones in real
 * DLLs first; anything not listed takes the general path, which is always
 * correct. */
static const char *const leaf_names[] = {
    /* msvcrt: memory and strings */
    "memcpy", "memmove", "memset", "memcmp", "memchr", "_memicmp", "memicmp",
    "strlen", "wcslen", "strcpy", "strncpy", "strcat", "strncat", "strcmp", "strncmp", "strcoll",
    "_stricmp", "_strcmpi", "stricmp", "strcmpi", "_stricoll", "_strnicmp", "strnicmp",
    "strchr", "strrchr", "strstr", "strspn", "strcspn", "strpbrk", "strtok",
    "_strdup", "strdup", "_strlwr", "strlwr", "_strupr", "strupr", "_strrev",
    "strtol", "strtoul", "strtod", "atoi", "atol", "atof",
    /* character classes */
    "isalpha", "isupper", "islower", "isdigit", "isxdigit", "isspace", "ispunct", "isalnum",
    "isprint", "isgraph", "iscntrl", "isascii", "toupper", "tolower",
    "_isctype", "__isascii", "_toupper", "_tolower", "towupper", "towlower", "iswctype", "is_wctype",
    "iswalpha", "iswdigit", "iswspace", "__p__pctype", "__p___mb_cur_max",
    "strerror", "wcscpy", "wcscmp", "wcstombs", "mbstowcs",
    "_strtoi64", "_strtoui64", "_atoi64", "_itoa", "itoa", "_ltoa", "ltoa", "_ultoa", "_i64toa", "_ui64toa",
    "div", "ldiv", "_expand", "__doserrno",
    /* heap, errno, locale, small integer helpers */
    "malloc", "calloc", "realloc", "free", "_msize", "_errno", "setlocale", "localeconv",
    "abs", "labs", "rand", "srand",
    /* math */
    "sin", "cos", "tan", "asin", "acos", "atan", "sinh", "cosh", "tanh", "exp", "log", "log10",
    "sqrt", "floor", "ceil", "fabs", "atan2", "pow", "fmod", "_hypot", "hypot", "ldexp", "frexp",
    "modf", "fabsf", "_isnan", "_finite",
    "_CIsin", "_CIcos", "_CItan", "_CIasin", "_CIacos", "_CIatan", "_CIsinh", "_CIcosh", "_CItanh",
    "_CIexp", "_CIlog", "_CIlog10", "_CIsqrt", "_CIatan2", "_CIpow", "_CIfmod",
    /* kernel32 */
    "EnterCriticalSection", "LeaveCriticalSection", "TryEnterCriticalSection",
    "InitializeCriticalSection", "DeleteCriticalSection",
    "MultiByteToWideChar", "WideCharToMultiByte", "GetACP", "GetOEMCP", "GetCPInfo", "IsDBCSLeadByte",
    "lstrlenA", "lstrlenW", "lstrcpyA", "lstrcmpA", "lstrcmpiA", "GetCurrentProcess", "GetCurrentProcessId",
    "HeapAlloc", "HeapFree", "HeapReAlloc", "HeapSize", "GetProcessHeap",
    "GlobalAlloc", "GlobalFree", "LocalAlloc", "LocalFree",
    "FlsGetValue", "FlsSetValue",
    "TlsGetValue", "TlsSetValue", "GetLastError", "SetLastError", "GetCurrentThreadId",
    "InterlockedIncrement", "InterlockedDecrement", "InterlockedExchange",
    "InterlockedExchangeAdd", "InterlockedCompareExchange", "GetTickCount", "QueryPerformanceCounter"
};

/* The leaves that take or return floating-point values or work with them:
 * they need the guest's x87 state in the b32_cpu, and the host's x87 for
 * themselves. Every other leaf never touches either. */
static const char *const leaf_fp_names[] = {
    "strtod", "atof",
    "sin", "cos", "tan", "asin", "acos", "atan", "sinh", "cosh", "tanh", "exp", "log", "log10",
    "sqrt", "floor", "ceil", "fabs", "atan2", "pow", "fmod", "_hypot", "hypot", "ldexp", "frexp",
    "modf", "fabsf", "_isnan", "_finite",
    "_CIsin", "_CIcos", "_CItan", "_CIasin", "_CIacos", "_CIatan", "_CIsinh", "_CIcosh", "_CItanh",
    "_CIexp", "_CIlog", "_CIlog10", "_CIsqrt", "_CIatan2", "_CIpow", "_CIfmod"
};

/* Those of them whose host side does not use the x87 at all: on x86-64
 * the compiler and the math library work in SSE registers. MinGW's
 * library is the exception (much of it is x87 code): on such a host
 * msvcrt_math.c calls the Windows C runtime's functions instead, and each
 * is on the list only if a call with the register stack full left the
 * x87 as it was (w32_math_keeps_x87). Test win32.x87_fp_direct calls each
 * with the guest's register stack full. */
static const char *const leaf_sse_names[] = {
#if defined(__MINGW32__)
    "sqrt", "fabs", "fabsf", "_isnan", "_finite"
#else
    "sin", "cos", "tan", "asin", "acos", "atan", "sinh", "cosh", "tanh", "exp", "log", "log10",
    "sqrt", "floor", "ceil", "fabs", "atan2", "pow", "fmod", "_hypot", "hypot", "ldexp", "frexp",
    "modf", "fabsf", "_isnan", "_finite"
#endif
};

/* 0: not a leaf; 1: a leaf; 2: a leaf that leaves the x87 alone. A leaf
 * of kind 1 that goes through the call bridge is registered as kind 3: all
 * it does with the guest's x87 is push its result. */
static b32 is_leaf(const char *name)
{
    size_t i;
    for (i = 0; i < sizeof leaf_fp_names / sizeof leaf_fp_names[0]; i++)
        if (!strcmp(leaf_fp_names[i], name)) return 1;
    for (i = 0; i < sizeof leaf_names / sizeof leaf_names[0]; i++)
        if (!strcmp(leaf_names[i], name)) return 2;
    return 0;
}

static b32 is_sse_leaf(const char *name)
{
    size_t i;
    for (i = 0; i < sizeof leaf_sse_names / sizeof leaf_sse_names[0]; i++)
        if (!strcmp(leaf_sse_names[i], name)) return 1;
#if defined(__MINGW32__) && defined(__x86_64__)
    /* the Windows C runtime's function, tried with the register stack full */
    return w32_math_keeps_x87(name);
#else
    return 0;
#endif
}

void w32_register(b32_win32 *w, const char *dll, const w32_export *t, size_t n)
{
    size_t i;
    for (i = 0; i < n; i++) {
        b32_status s = b32_process_add_import_sig(w->p, dll, t[i].name, t[i].cc, t[i].sig, t[i].fn, w);
        if (s != B32_OK) b32_proc_log(w->p, B32_LOG_ERROR, "built-in %s!%s: bad table entry", dll, t[i].name);
        else b32_proc_last_import_park(w->p, 0);   /* these may look at the b32_cpu themselves */
        if (s != B32_OK) continue;
        if (is_leaf(t[i].name) == 1) b32_proc_last_import_leaf(w->p, is_sse_leaf(t[i].name) ? 4 : 3);
        else if (is_leaf(t[i].name)) b32_proc_last_import_leaf(w->p, 2);
    }
}

void w32_register_raw(b32_win32 *w, const char *dll, const w32_raw *t, size_t n)
{
    size_t i;
    for (i = 0; i < n; i++)
        if (b32_proc_add_import(w->p, dll, t[i].name, 0, t[i].fn, w, 0) == B32_OK && is_leaf(t[i].name))
            b32_proc_last_import_leaf(w->p, is_leaf(t[i].name));
}

void w32_register_data(b32_win32 *w, const char *dll, const char *name, u32 addr)
{
    b32_proc_add_import_data(w->p, dll, name, addr);
}

/* ---- clocks ------------------------------------------------------------------------- */

u64 w32_now_us(b32_win32 *w)
{
    if (w->cfg.now_us) return w->cfg.now_us(w->cfg.user);
#ifdef _WIN32
    {
        FILETIME ft;
        u64 t;
        GetSystemTimeAsFileTime(&ft);
        t = (u64)ft.dwHighDateTime << 32 | ft.dwLowDateTime;
        return t / 10 - 11644473600000000ull;
    }
#else
    {
        struct timespec ts;
        clock_gettime(CLOCK_REALTIME, &ts);
        return (u64)ts.tv_sec * 1000000u + (u64)ts.tv_nsec / 1000u;
    }
#endif
}

/* ---- paths ----------------------------------------------------------------------------- */

static int ieq_prefix(const char *s, const char *prefix)
{
    for (; *prefix; s++, prefix++) {
        char a = *s == '/' ? '\\' : *s, b = *prefix == '/' ? '\\' : *prefix;
        if (tolower((u8)a) != tolower((u8)b)) return 0;
    }
    return 1;
}

#ifndef _WIN32
/* Finds `name` in host directory `dir` without regard to case. */
static int match_case(const char *dir, char *name)
{
    DIR *d = opendir(*dir ? dir : ".");
    struct dirent *e;
    b32 found = 0;
    if (!d) return 0;
    while ((e = readdir(d)) != NULL) {
        const char *a = e->d_name, *b = name;
        while (*a && tolower((u8)*a) == tolower((u8)*b)) { a++; b++; }
        if (!*a && !*b) {
            strcpy(name, e->d_name);    /* same length */
            found = 1;
            break;
        }
    }
    closedir(d);
    return found;
}
#endif

/* A program file: the host or the user might run or load it. */
static b32 is_program(const char *host)
{
    static const char *const exts[] = {
        "exe", "dll", "so", "dylib", "com", "bat", "cmd", "scr", "cpl", "sys",
        "msi", "ps1", "vbs", "js", "lnk"
    };
    const char *base = strrchr(host, '/'), *dot, *e;
    size_t i;
    base = base ? base + 1 : host;
    dot = strrchr(base, '.');
    if (!dot) return 0;
    for (i = 0; i < sizeof exts / sizeof exts[0]; i++) {
        const char *x = exts[i];
        for (e = dot + 1; *e && *x && tolower((u8)*e) == *x; e++, x++) {}
        if (!*e && !*x) return 1;
    }
    /* "game.so.1" and the like */
    return strstr(base, ".so.") != NULL;
}

/* May the guest change the file or directory at mapped host path `host`? */
static b32 w32_write_allowed(b32_win32 *w, const char *host)
{
    if (w->no_writes) return 0;
    if (w->write_root[0]) {
        size_t n = strlen(w->write_root);
        if (!ieq_prefix(host, w->write_root) || (host[n] && host[n] != '/' && host[n] != '\\')) return 0;
        if (!host[n]) return 0;     /* not the directory itself: no deleting or renaming it */
    }
    if (w->cfg.protect_programs && is_program(host)) return 0;
    return 1;
}

int w32_map_path(b32_win32 *w, const char *guest, char *host, size_t size, b32 write)
{
    const char *rel = guest;
    size_t len, n;
    char comp[260];
    const char *s;
    if (!w->root[0]) { w32_set_last_error(w, W32_ERROR_ACCESS_DENIED); return 0; }
    if (write && w->cfg.read_only) { w32_set_last_error(w, W32_ERROR_ACCESS_DENIED); return 0; }
    if (!guest[0]) { w32_set_last_error(w, W32_ERROR_PATH_NOT_FOUND); return 0; }
    /* absolute: must be under guest_dir */
    if ((isalpha((u8)guest[0]) && guest[1] == ':') || guest[0] == '\\' || guest[0] == '/') {
        const char *gd = w->guest_dir;
        const char *g = guest;
        if (g[0] == '\\' || g[0] == '/') {
            if (g[1] == '\\' || g[1] == '/') { w32_set_last_error(w, W32_ERROR_ACCESS_DENIED); return 0; }  /* UNC */
            gd += 2;   /* "\x\y" means the current drive */
        }
        if (!ieq_prefix(g, gd)) { w32_set_last_error(w, W32_ERROR_ACCESS_DENIED); return 0; }
        rel = g + strlen(gd);
        if (*rel && *rel != '\\' && *rel != '/') { w32_set_last_error(w, W32_ERROR_ACCESS_DENIED); return 0; }
    }
    len = strlen(w->root);
    if (len + 1 >= size) return 0;
    memcpy(host, w->root, len + 1);
    for (s = rel; *s;) {
        while (*s == '\\' || *s == '/') s++;
        if (!*s) break;
        for (n = 0; s[n] && s[n] != '\\' && s[n] != '/'; n++) {}
        if (n >= sizeof comp) { w32_set_last_error(w, W32_ERROR_PATH_NOT_FOUND); return 0; }
        memcpy(comp, s, n);
        comp[n] = 0;
        s += n;
        if (!strcmp(comp, ".")) continue;
        if (!strcmp(comp, "..")) {
            char *slash = strrchr(host, '/');
            if (strlen(host) <= strlen(w->root) || !slash) { w32_set_last_error(w, W32_ERROR_ACCESS_DENIED); return 0; }
            *slash = 0;
            continue;
        }
        if (strchr(comp, ':') || strchr(comp, '*') || strchr(comp, '?')) {
            w32_set_last_error(w, W32_ERROR_INVALID_PARAMETER);
            return 0;
        }
        /* Windows ignores trailing dots and spaces */
        while (n && (comp[n - 1] == '.' || comp[n - 1] == ' ')) comp[--n] = 0;
        if (!n) continue;
#ifndef _WIN32
        {
            struct stat st;
            char probe[1300];
            snprintf(probe, sizeof probe, "%s/%s", host, comp);
            if (stat(probe, &st) != 0) match_case(host, comp);
        }
#endif
        if (strlen(host) + 1 + n + 1 > size) { w32_set_last_error(w, W32_ERROR_PATH_NOT_FOUND); return 0; }
        strcat(host, "/");
        strcat(host, comp);
    }
    if (write && !w32_write_allowed(w, host)) { w32_set_last_error(w, W32_ERROR_ACCESS_DENIED); return 0; }
    return 1;
}

/* ---- host files ------------------------------------------------------------------------- */

w32_file *w32_file_open(b32_win32 *w, const char *host_path, const char *mode)
{
    w32_file *f;
    FILE *h = fopen(host_path, mode);
    (void)w;
    if (!h) return NULL;
    f = (w32_file *)calloc(1, sizeof *f);
    if (!f) { fclose(h); return NULL; }
    f->f = h;
    f->refs = 1;
    f->append = mode[0] == 'a';
    return f;
}

void w32_file_release(w32_file *f)
{
    if (!f || f->std) return;
    if (--f->refs > 0) return;
    if (f->f) fclose(f->f);
    if (f->unlink_path) { remove(f->unlink_path); free(f->unlink_path); }
    free(f);
}

size_t w32_file_write(b32_win32 *w, w32_file *f, const void *buf, size_t n)
{
    if (f->std == 2 || f->std == 3) {
        /* the host gets its own line ends: \r\n, as text mode writes it,
         * arrives as \n */
        const char *s = (const char *)buf;
        size_t i = 0, start = 0;
        for (;;) {
            int cut = i + 1 < n && s[i] == '\r' && s[i + 1] == '\n';
            if (i == n || cut) {
                if (i > start) {
                    if (w->cfg.output) w->cfg.output(w->cfg.user, f->std - 1, s + start, i - start);
                    else fwrite(s + start, 1, i - start, f->std == 2 ? stdout : stderr);
                }
                if (i == n) break;
                start = ++i;
                continue;
            }
            i++;
        }
        if (!w->cfg.output) fflush(f->std == 2 ? stdout : stderr);
        return n;
    }
    if (f->std == 1 || !f->f) return 0;
    if (f->append) fseek(f->f, 0, SEEK_END);
    else if (f->last == 1) fseek(f->f, 0, SEEK_CUR);
    f->last = 2;
    return fwrite(buf, 1, n, f->f);
}

size_t w32_file_read(w32_file *f, void *buf, size_t n)
{
    size_t r;
    if (f->std || !f->f) return 0;      /* stdin is always at end of file */
    if (f->last == 2) fseek(f->f, 0, SEEK_CUR);
    f->last = 1;
    r = fread(buf, 1, n, f->f);
    if (r < n) clearerr(f->f);
    return r;
}

/* ---- handles ------------------------------------------------------------------------------ */

#define HANDLE_BASE 0x100u

u32 w32_handle_new(b32_win32 *w, w32_htype t)
{
    u32 i;
    for (i = 1; i < W32_MAX_HANDLES; i++) {
        if (w->handles[i].type == H_FREE) {
            memset(&w->handles[i], 0, sizeof w->handles[i]);
            w->handles[i].type = t;
            return HANDLE_BASE + 4 * i;
        }
    }
    return 0;
}

w32_handle *w32_handle_get(b32_win32 *w, u32 h, w32_htype t)
{
    u32 i;
    if (h < HANDLE_BASE || (h & 3)) return NULL;
    i = (h - HANDLE_BASE) / 4;
    if (i >= W32_MAX_HANDLES || w->handles[i].type == H_FREE) return NULL;
    if (t != H_FREE && w->handles[i].type != t) return NULL;
    return &w->handles[i];
}

void w32_find_free(w32_find *f);

void w32_handle_close(b32_win32 *w, u32 h)
{
    w32_handle *e = w32_handle_get(w, h, H_FREE);
    if (!e) return;
    if (e->type == H_THREAD) b32_proc_thread_unref(w->p, e->u.thread);
    if (e->type == H_CUSTOM) {
        /* cleared first: the close function may make or close handles */
        const b32_win32_handle_type *t = e->u.custom.type;
        void *obj = e->u.custom.obj;
        memset(e, 0, sizeof *e);
        if (t->close) t->close(w->p, obj);
        return;
    }
    if (e->type == H_FILE) w32_file_release(e->u.file);
    else if (e->type == H_FIND) w32_find_free(e->u.find);
    else if (e->type == H_HEAP) b32_heap_free_all(w->p, e->u.heap);
    memset(e, 0, sizeof *e);
}

/* ---- handles for add-on modules (include/bridge32/win32.h) ----------------------------------- */

u32 b32_win32_handle_new(b32_process *p, const b32_win32_handle_type *type, void *obj)
{
    u32 h;
    w32_handle *e;
    if (!p || !p->win32 || !type) return 0;
    h = w32_handle_new(p->win32, H_CUSTOM);
    e = w32_handle_get(p->win32, h, H_CUSTOM);
    if (!e) return 0;
    e->u.custom.type = type;
    e->u.custom.obj = obj;
    return h;
}

void *b32_win32_handle_get(b32_process *p, u32 h, const b32_win32_handle_type *type)
{
    w32_handle *e;
    if (!p || !p->win32 || !type) return NULL;
    e = w32_handle_get(p->win32, h, H_CUSTOM);
    return e && e->u.custom.type == type ? e->u.custom.obj : NULL;
}

b32_status b32_win32_handle_close(b32_process *p, u32 h)
{
    if (!p) return B32_ERR_INVAL;
    if (!p->win32) return B32_ERR_UNSUPPORTED;
    if (!w32_handle_get(p->win32, h, H_FREE)) return B32_ERR_NOTFOUND;
    w32_handle_close(p->win32, h);
    return B32_OK;
}

u32 b32_win32_event_new(b32_process *p, b32 manual_reset, b32 initially_set)
{
    u32 h;
    w32_handle *e;
    if (!p || !p->win32) return 0;
    h = w32_handle_new(p->win32, H_EVENT);
    e = w32_handle_get(p->win32, h, H_EVENT);
    if (!e) return 0;
    e->u.event.manual = manual_reset != 0;
    e->u.event.set = initially_set != 0;
    return h;
}

static b32_status event_put(b32_process *p, u32 h, int set)
{
    w32_handle *e;
    if (!p) return B32_ERR_INVAL;
    if (!p->win32) return B32_ERR_UNSUPPORTED;
    e = w32_handle_get(p->win32, h, H_EVENT);
    if (!e) return B32_ERR_NOTFOUND;
    e->u.event.set = set;
    if (set) b32_proc_notify(p);
    return B32_OK;
}
b32_status b32_win32_event_set(b32_process *p, u32 h) { return event_put(p, h, 1); }
b32_status b32_win32_event_reset(b32_process *p, u32 h) { return event_put(p, h, 0); }

/* ---- modules ------------------------------------------------------------------------------- */

/* A built-in DLL gets a small image (one page of headers, no sections), so
 * a handle to it looks like a module to code that inspects it. */
static u32 fake_module(b32_win32 *w, const char *key)
{
    w32_fakemod *f;
    u8 page[512];
    u32 base;
    for (f = w->fakemods; f; f = f->next) if (!strcmp(f->key, key)) return f->base;
    base = b32_mem_find_free(w->p->mem, 0x77000000u, 0x10000);
    if (!base || b32_mem_map(w->p->mem, base, 0x1000, B32_PROT_READ) != B32_OK) return 0;
    memset(page, 0, sizeof page);
    page[0] = 'M'; page[1] = 'Z';
    page[0x3C] = 0x80;
    memcpy(page + 0x80, "PE\0\0", 4);
    page[0x84] = 0x4C; page[0x85] = 0x01;          /* i386 */
    page[0x94] = 0xE0;                              /* optional header size */
    page[0x96] = 0x02; page[0x97] = 0x21;           /* executable DLL */
    page[0x98] = 0x0B; page[0x99] = 0x01;           /* PE32 */
    memcpy(page + 0x98 + 28, &base, 4);             /* ImageBase */
    page[0x98 + 32 + 1] = 0x10;                     /* SectionAlignment 0x1000 */
    page[0x98 + 36 + 1] = 0x02;                     /* FileAlignment 0x200 */
    page[0x98 + 56 + 1] = 0x10;                     /* SizeOfImage 0x1000 */
    page[0x98 + 60 + 1] = 0x02;                     /* SizeOfHeaders */
    page[0x98 + 92] = 16;                           /* NumberOfRvaAndSizes */
    b32_mem_write(w->p->mem, base, page, sizeof page);
    f = (w32_fakemod *)calloc(1, sizeof *f);
    if (!f) return 0;
    f->base = base;
    snprintf(f->key, sizeof f->key, "%s", key);
    f->next = w->fakemods;
    w->fakemods = f;
    return base;
}

u32 w32_module_handle(b32_win32 *w, const char *name)
{
    char key[256];
    b32_module *m;
    b32_norm_dll(name, key);
    m = b32_process_find_module(w->p, key);
    if (m) return b32_module_base(m);
    if (b32_proc_has_dll(w->p, key)) return fake_module(w, key);
    return 0;
}

u32 w32_proc_address(b32_win32 *w, u32 module, const char *name, u16 ordinal)
{
    b32_module *m;
    w32_fakemod *f;
    for (m = w->p->modules; m; m = m->next)
        if (b32_module_base(m) == module)
            return name ? b32_module_export(m, name) : b32_module_export_ordinal(m, ordinal);
    for (f = w->fakemods; f; f = f->next)
        if (f->base == module) return b32_proc_lookup(w->p, f->key, name, ordinal);
    return 0;
}

/* ---- setup ---------------------------------------------------------------------------------- */

void b32_win32_destroy(b32_process *p)
{
    b32_win32 *w = p->win32;
    u32 i;
    if (!w) return;
    for (i = 0; i < W32_MAX_HANDLES; i++) if (w->handles[i].type != H_FREE) w32_handle_close(w, HANDLE_BASE + 4 * i);
    w32_stdio_destroy(w);
    while (w->vregions) {
        vregion *n = w->vregions->next;
        free(w->vregions);
        w->vregions = n;
    }
    free(w->reserved);
    while (w->fakemods) {
        w32_fakemod *n = w->fakemods->next;
        free(w->fakemods);
        w->fakemods = n;
    }
    free(w);
    p->win32 = NULL;
}

b32_status b32_process_add_win32(b32_process *p, const b32_win32_config *cfg)
{
    b32_win32 *w;
    if (!p) return B32_ERR_INVAL;
    if (p->win32) return B32_ERR_EXISTS;
    w = (b32_win32 *)calloc(1, sizeof *w);
    if (!w) return B32_ERR_NOMEM;
    w->p = p;
    if (cfg) w->cfg = *cfg;
    snprintf(w->guest_dir, sizeof w->guest_dir, "%s", w->cfg.guest_dir ? w->cfg.guest_dir : "C:\\bridge32");
    {
        size_t n = strlen(w->guest_dir);
        while (n > 3 && (w->guest_dir[n - 1] == '\\' || w->guest_dir[n - 1] == '/')) w->guest_dir[--n] = 0;
    }
    if (w->cfg.root) {
        size_t n;
        snprintf(w->root, sizeof w->root, "%s", w->cfg.root);
        n = strlen(w->root);
        while (n > 1 && (w->root[n - 1] == '/' || w->root[n - 1] == '\\')) w->root[--n] = 0;
        if (!n) snprintf(w->root, sizeof w->root, ".");
    }
    if (w->cfg.write_dir && w->cfg.write_dir[0]) {
        /* where writes may go, as a host path in the form w32_map_path
         * makes; a write_dir that can't be mapped (it leaves root) allows
         * none, and root itself (".") is no limit */
        if (!w32_map_path(w, w->cfg.write_dir, w->write_root, sizeof w->write_root, 0)) {
            w->write_root[0] = 0;
            w->no_writes = 1;
        } else if (!strcmp(w->write_root, w->root))
            w->write_root[0] = 0;
    }
    w->cfg.guest_dir = NULL;     /* copied; the caller's strings need not live on */
    w->cfg.root = NULL;
    w->cfg.write_dir = NULL;
    w->holdrand = 1;
    w->next_heap = 1;
    p->win32 = w;
    w32_msvcrt_init(w);
    w32_kernel32_init(w);
    w32_misc_init(w);
    w32_seh_init(w);
    w32_thread_init(w);
    return B32_OK;
}
