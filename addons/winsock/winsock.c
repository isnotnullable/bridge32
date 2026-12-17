/*
 * bridge32 Winsock add-on: the classic Winsock 1.1 calls for 32-bit guest
 * DLLs, on the host's sockets. See include/bridge32/winsock.h.
 *
 * Written from Microsoft's public Winsock documentation (function
 * reference, winsock.h and winsock2.h constants, struct layouts); no code
 * comes from other Windows reimplementations. Uses only bridge32's public
 * API (bridge32.h and win32.h).
 *
 * Guest sockets are handles in the Windows layer's table, so the guest's
 * SOCKET stays 32 bits on every host and CloseHandle works on it. Blocking calls release the
 * process (b32_process_blocking_begin/end) and then work on host copies of
 * the guest's buffers, so other guest threads may run while one waits.
 *
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2026 isnotnullable
 */
#if !defined(_WIN32) && !defined(_POSIX_C_SOURCE)
#  define _POSIX_C_SOURCE 200809L
#endif
#if !defined(_WIN32) && !defined(_DEFAULT_SOURCE)
#  define _DEFAULT_SOURCE   /* EAI_NODATA, EAI_ADDRFAMILY, SO_REUSEPORT */
#endif

#ifdef _WIN32
/* the host fd_sets here are built at the size each call needs */
#  define WIN32_LEAN_AND_MEAN
#  include <winsock2.h>
#  include <ws2tcpip.h>
#  include <windows.h>
typedef SOCKET hsock;
#  define HSOCK_BAD INVALID_SOCKET
#  define h_close closesocket
#else
#  include <errno.h>
#  include <fcntl.h>
#  include <netdb.h>
#  include <netinet/in.h>
#  include <netinet/tcp.h>
#  include <poll.h>
#  include <sys/ioctl.h>
#  include <sys/socket.h>
#  include <sys/time.h>
#  include <time.h>
#  include <unistd.h>
typedef int hsock;
#  define HSOCK_BAD (-1)
#  define h_close close
#endif

#include "bridge32/winsock.h"

#include <stddef.h>
#include <stdlib.h>
#include <string.h>

/* ---- Winsock's values, as the guest sees them --------------------------------- */

#define G_SOCKET_ERROR   (-1)
#define G_INVALID_SOCKET 0xFFFFFFFFu
#define G_INADDR_NONE    0xFFFFFFFFu

enum {
    G_WSAEINTR = 10004, G_WSAEBADF = 10009, G_WSAEACCES = 10013, G_WSAEFAULT = 10014, G_WSAEINVAL = 10022,
    G_WSAEMFILE = 10024, G_WSAEWOULDBLOCK = 10035, G_WSAEINPROGRESS = 10036, G_WSAEALREADY = 10037,
    G_WSAENOTSOCK = 10038, G_WSAEDESTADDRREQ = 10039, G_WSAEMSGSIZE = 10040, G_WSAEPROTOTYPE = 10041,
    G_WSAENOPROTOOPT = 10042, G_WSAEPROTONOSUPPORT = 10043, G_WSAESOCKTNOSUPPORT = 10044,
    G_WSAEOPNOTSUPP = 10045, G_WSAEPFNOSUPPORT = 10046, G_WSAEAFNOSUPPORT = 10047, G_WSAEADDRINUSE = 10048,
    G_WSAEADDRNOTAVAIL = 10049, G_WSAENETDOWN = 10050, G_WSAENETUNREACH = 10051, G_WSAENETRESET = 10052,
    G_WSAECONNABORTED = 10053, G_WSAECONNRESET = 10054, G_WSAENOBUFS = 10055, G_WSAEISCONN = 10056,
    G_WSAENOTCONN = 10057, G_WSAESHUTDOWN = 10058, G_WSAETOOMANYREFS = 10059, G_WSAETIMEDOUT = 10060,
    G_WSAECONNREFUSED = 10061, G_WSAELOOP = 10062, G_WSAENAMETOOLONG = 10063, G_WSAEHOSTDOWN = 10064,
    G_WSAEHOSTUNREACH = 10065, G_WSAVERNOTSUPPORTED = 10092, G_WSANOTINITIALISED = 10093,
    G_WSAHOST_NOT_FOUND = 11001, G_WSATRY_AGAIN = 11002, G_WSANO_RECOVERY = 11003, G_WSANO_DATA = 11004
};

enum { G_AF_UNSPEC = 0, G_AF_INET = 2, G_AF_INET6 = 23 };
enum { G_SOCK_STREAM = 1, G_SOCK_DGRAM = 2, G_SOCK_RAW = 3 };
enum { G_MSG_OOB = 1, G_MSG_PEEK = 2, G_MSG_DONTROUTE = 4, G_MSG_WAITALL = 8 };

#define G_FIONBIO   0x8004667Eu
#define G_FIONREAD  0x4004667Fu

#define G_SOL_SOCKET     0xFFFFu
#define G_IPPROTO_IP     0
#define G_IPPROTO_TCP    6
#define G_IPPROTO_IPV6   41

/* SOL_SOCKET options */
#define G_SO_DEBUG        0x0001u
#define G_SO_ACCEPTCONN   0x0002u
#define G_SO_REUSEADDR    0x0004u
#define G_SO_KEEPALIVE    0x0008u
#define G_SO_DONTROUTE    0x0010u
#define G_SO_BROADCAST    0x0020u
#define G_SO_USELOOPBACK  0x0040u
#define G_SO_LINGER       0x0080u
#define G_SO_OOBINLINE    0x0100u
#define G_SO_DONTLINGER   (~0x0080u)
#define G_SO_EXCLUSIVEADDRUSE (~0x0004u)
#define G_SO_SNDBUF       0x1001u
#define G_SO_RCVBUF       0x1002u
#define G_SO_SNDTIMEO     0x1005u
#define G_SO_RCVTIMEO     0x1006u
#define G_SO_ERROR        0x1007u
#define G_SO_TYPE         0x1008u

#define G_TCP_NODELAY     1u
#define G_IPV6_V6ONLY     27u

/* IPPROTO_IP options: winsock.h (wsock32) and winsock2.h (ws2_32) number
 * them differently. */
enum { IPO_TTL, IPO_TOS, IPO_MCAST_IF, IPO_MCAST_TTL, IPO_MCAST_LOOP, IPO_ADD, IPO_DROP, IPO_COUNT };
static const uint32_t ipopt_v1[IPO_COUNT] = { 7, 8, 2, 3, 4, 5, 6 };
static const uint32_t ipopt_v2[IPO_COUNT] = { 4, 3, 9, 10, 11, 12, 13 };

/* struct sizes in 32-bit Windows */
#define G_SOCKADDR_IN   16u
#define G_SOCKADDR_IN6  28u
#define G_HOSTENT       16u
#define G_WSADATA       400u
#define G_MAXADDRS      35u     /* addresses in a hostent */

/* ---- state ------------------------------------------------------------------------ */

/* A guest SOCKET is a handle in the Windows layer's table, so CloseHandle
 * works on it and its value never collides with kernel32's handles. */
typedef struct sockent {
    struct sockent *prev, *next;   /* every open socket, for WSACleanup */
    b32_winsock *ws;
    uint32_t g;             /* the guest's SOCKET */
    hsock h;
    uint8_t type;           /* G_SOCK_* */
    uint8_t nonblock;       /* FIONBIO set: accepted sockets inherit it */
    uint8_t connecting;     /* a non-blocking connect is in progress */
    uint8_t shut_wr;        /* shutdown(SD_SEND or SD_BOTH) was called */
    uint8_t reuse;          /* SO_REUSEADDR as the guest set it */
    int conn_err;           /* host error of a failed connect that select
                               took from SO_ERROR, for the guest's SO_ERROR */
} sockent;

/* Results Windows keeps per thread: the last hostent and inet_ntoa string. */
typedef struct tbuf {
    uint32_t teb;
    uint32_t hostent;       /* guest block, or 0 */
    uint32_t ntoa;          /* guest block of 16 bytes, or 0 */
    struct tbuf *next;
} tbuf;

typedef struct { b32_winsock *ws; int v1; } api;   /* user data: which DLL */

struct b32_winsock {
    b32_process *p;
    int started;            /* WSAStartup calls not yet matched by WSACleanup */
    sockent *socks;         /* open sockets */
    tbuf *tbufs;
    api apis[2];            /* [0] ws2_32, [1] wsock32 */
#ifdef _WIN32
    int host_wsa;
#endif
};

#define FN(name) static void name(b32_process *p, void *user, const b32_val *a, b32_val *r)
#define WS b32_winsock *ws = ((api *)user)->ws; (void)p; (void)a
#define NEED_START do { if (!ws->started) { fail(ws, r, G_WSANOTINITIALISED); return; } } while (0)

/* The calling guest thread's last error: WSAGetLastError is GetLastError. */
static void set_err(b32_winsock *ws, int e) { b32_process_set_last_error(ws->p, (uint32_t)e); }
static void fail(b32_winsock *ws, b32_val *r, int e) { set_err(ws, e); r->i = G_SOCKET_ERROR; }

/* ---- host errors ------------------------------------------------------------- */

#ifdef _WIN32
static int host_err(void) { return WSAGetLastError(); }
#else
static int map_errno(int e)
{
    switch (e) {
    case EINTR: return G_WSAEINTR;
    case EBADF: return G_WSAENOTSOCK;
    case EACCES: case EPERM: return G_WSAEACCES;
    case EFAULT: return G_WSAEFAULT;
    case EINVAL: return G_WSAEINVAL;
    case EMFILE: case ENFILE: return G_WSAEMFILE;
#if EAGAIN != EWOULDBLOCK
    case EAGAIN:
#endif
    case EWOULDBLOCK: case EINPROGRESS: return G_WSAEWOULDBLOCK;
    case EALREADY: return G_WSAEALREADY;
    case ENOTSOCK: return G_WSAENOTSOCK;
    case EDESTADDRREQ: return G_WSAEDESTADDRREQ;
    case EMSGSIZE: return G_WSAEMSGSIZE;
    case EPROTOTYPE: return G_WSAEPROTOTYPE;
    case ENOPROTOOPT: return G_WSAENOPROTOOPT;
    case EPROTONOSUPPORT: return G_WSAEPROTONOSUPPORT;
#ifdef ESOCKTNOSUPPORT
    case ESOCKTNOSUPPORT: return G_WSAESOCKTNOSUPPORT;
#endif
#if defined(ENOTSUP) && ENOTSUP != EOPNOTSUPP
    case ENOTSUP:
#endif
    case EOPNOTSUPP: return G_WSAEOPNOTSUPP;
#ifdef EPFNOSUPPORT
    case EPFNOSUPPORT: return G_WSAEPFNOSUPPORT;
#endif
    case EAFNOSUPPORT: return G_WSAEAFNOSUPPORT;
    case EADDRINUSE: return G_WSAEADDRINUSE;
    case EADDRNOTAVAIL: return G_WSAEADDRNOTAVAIL;
    case ENETDOWN: return G_WSAENETDOWN;
    case ENETUNREACH: return G_WSAENETUNREACH;
    case ENETRESET: return G_WSAENETRESET;
    case ECONNABORTED: return G_WSAECONNABORTED;
    case ECONNRESET: case EPIPE: return G_WSAECONNRESET;
    case ENOBUFS: case ENOMEM: return G_WSAENOBUFS;
    case EISCONN: return G_WSAEISCONN;
    case ENOTCONN: return G_WSAENOTCONN;
#ifdef ESHUTDOWN
    case ESHUTDOWN: return G_WSAESHUTDOWN;
#endif
#ifdef ETOOMANYREFS
    case ETOOMANYREFS: return G_WSAETOOMANYREFS;
#endif
    case ETIMEDOUT: return G_WSAETIMEDOUT;
    case ECONNREFUSED: return G_WSAECONNREFUSED;
    case ELOOP: return G_WSAELOOP;
    case ENAMETOOLONG: return G_WSAENAMETOOLONG;
#ifdef EHOSTDOWN
    case EHOSTDOWN: return G_WSAEHOSTDOWN;
#endif
    case EHOSTUNREACH: return G_WSAEHOSTUNREACH;
    default: return G_WSAEINVAL;
    }
}
static int host_err(void) { return map_errno(errno); }
#endif

/* getaddrinfo/getnameinfo results as the old lookups report them */
static int map_eai(int e)
{
    if (e == EAI_AGAIN) return G_WSATRY_AGAIN;
    if (e == EAI_NONAME) return G_WSAHOST_NOT_FOUND;
#if defined(EAI_NODATA) && EAI_NODATA != EAI_NONAME
    if (e == EAI_NODATA) return G_WSANO_DATA;
#endif
#ifdef EAI_ADDRFAMILY
    if (e == EAI_ADDRFAMILY) return G_WSANO_DATA;
#endif
    if (e == EAI_FAMILY) return G_WSANO_DATA;
    return G_WSANO_RECOVERY;
}

/* ---- guest memory ------------------------------------------------------------- */

/* 1 when every page of [a, a+n) allows the access. */
static int g_ok(b32_winsock *ws, uint32_t a, uint32_t n, int write)
{
    b32_mem *m = b32_process_mem(ws->p);
    uint32_t pg, last;
    int need = write ? B32_PROT_WRITE : B32_PROT_READ;
    if (!n) return 1;
    if (!a || (uint64_t)a + n > 0x100000000ull) return 0;
    last = (a + n - 1) / B32_PAGE_SIZE;
    for (pg = a / B32_PAGE_SIZE; pg <= last; pg++) {
        int prot = b32_mem_query(m, pg * B32_PAGE_SIZE);
        if (prot < 0 || !(prot & need)) return 0;
    }
    return 1;
}

static int g_read(b32_winsock *ws, uint32_t a, void *dst, uint32_t n)
{
    return g_ok(ws, a, n, 0) && b32_mem_read(b32_process_mem(ws->p), a, dst, n) == B32_OK;
}

static int g_write(b32_winsock *ws, uint32_t a, const void *src, uint32_t n)
{
    return g_ok(ws, a, n, 1) && b32_mem_write(b32_process_mem(ws->p), a, src, n) == B32_OK;
}

static int g_rd32(b32_winsock *ws, uint32_t a, uint32_t *v) { return g_read(ws, a, v, 4); }
static int g_wr32(b32_winsock *ws, uint32_t a, uint32_t v) { return g_write(ws, a, &v, 4); }

static uint16_t rd16le(const uint8_t *q) { return (uint16_t)(q[0] | q[1] << 8); }
static uint32_t rd32le(const uint8_t *q) { return (uint32_t)q[0] | (uint32_t)q[1] << 8 | (uint32_t)q[2] << 16 | (uint32_t)q[3] << 24; }
static void wr16le(uint8_t *q, unsigned v) { q[0] = (uint8_t)v; q[1] = (uint8_t)(v >> 8); }
static void wr32le(uint8_t *q, uint32_t v) { q[0] = (uint8_t)v; q[1] = (uint8_t)(v >> 8); q[2] = (uint8_t)(v >> 16); q[3] = (uint8_t)(v >> 24); }

/* Scratch space for one call's data: on the stack when small. */
typedef struct { uint8_t *q; uint8_t small[2048]; } scratch;
static uint8_t *scratch_get(scratch *s, size_t n)
{
    s->q = n <= sizeof s->small ? s->small : (uint8_t *)malloc(n ? n : 1);
    return s->q;
}
static void scratch_free(scratch *s) { if (s->q != s->small) free(s->q); }

/* ---- the sockets ------------------------------------------------------------------ */

static void sock_obj_close(b32_process *p, void *obj)
{
    sockent *e = (sockent *)obj;
    (void)p;
    if (!e) return;
    h_close(e->h);
    if (e->prev) e->prev->next = e->next; else e->ws->socks = e->next;
    if (e->next) e->next->prev = e->prev;
    free(e);
}

static const b32_win32_handle_type sock_type = { "socket", sock_obj_close };

static sockent *sock_get(b32_winsock *ws, uint32_t g)
{
    return g ? (sockent *)b32_win32_handle_get(ws->p, g, &sock_type) : NULL;
}

/* Gives a host socket a guest SOCKET; 0 when the handle table is full. */
static uint32_t sock_add(b32_winsock *ws, hsock h, int type)
{
    sockent *e = (sockent *)calloc(1, sizeof *e);
    if (!e) return 0;
    e->ws = ws;
    e->h = h;
    e->type = (uint8_t)type;
    e->g = b32_win32_handle_new(ws->p, &sock_type, e);
    if (!e->g) { free(e); return 0; }
    e->next = ws->socks;
    if (ws->socks) ws->socks->prev = e;
    ws->socks = e;
    return e->g;
}

static void sock_close_all(b32_winsock *ws)
{
    while (ws->socks) {
        sockent *e = ws->socks;
        if (b32_win32_handle_close(ws->p, e->g) != B32_OK) sock_obj_close(ws->p, e);
    }
}

/* Finds the guest's socket or sets G_WSAENOTSOCK. */
#define GET_SOCK(e, g) sockent *e = sock_get(ws, (g)); if (!e) { fail(ws, r, G_WSAENOTSOCK); return; }

/* ---- per-thread result buffers ------------------------------------------------- */

static tbuf *tbuf_get(b32_winsock *ws)
{
    uint32_t teb = b32_cpu_get_seg_base(b32_process_cpu(ws->p), B32_FS);
    tbuf *t;
    for (t = ws->tbufs; t; t = t->next) if (t->teb == teb) return t;
    t = (tbuf *)calloc(1, sizeof *t);
    if (!t) return NULL;
    t->teb = teb;
    t->next = ws->tbufs;
    ws->tbufs = t;
    return t;
}

/* ---- addresses ----------------------------------------------------------------------- */

/* A guest sockaddr as a host one. Returns 0, or the Winsock error. */
static int sa_from_guest(b32_winsock *ws, uint32_t ga, int32_t glen, struct sockaddr_storage *ss, socklen_t *len)
{
    uint8_t b[G_SOCKADDR_IN6];
    unsigned fam;
    if (!ga || glen < 2 || !g_read(ws, ga, b, 2)) return G_WSAEFAULT;
    fam = rd16le(b);
    memset(ss, 0, sizeof *ss);
    if (fam == G_AF_INET || fam == G_AF_UNSPEC) {
        struct sockaddr_in *s = (struct sockaddr_in *)ss;
        if (glen < (int32_t)G_SOCKADDR_IN || !g_read(ws, ga, b, G_SOCKADDR_IN)) return G_WSAEFAULT;
        s->sin_family = fam == G_AF_INET ? AF_INET : AF_UNSPEC;
        memcpy(&s->sin_port, b + 2, 2);          /* both in network order */
        memcpy(&s->sin_addr, b + 4, 4);
        *len = sizeof *s;
        return 0;
    }
    if (fam == G_AF_INET6) {
        struct sockaddr_in6 *s = (struct sockaddr_in6 *)ss;
        uint32_t flow;
        if (glen < (int32_t)G_SOCKADDR_IN6 || !g_read(ws, ga, b, G_SOCKADDR_IN6)) return G_WSAEFAULT;
        s->sin6_family = AF_INET6;
        memcpy(&s->sin6_port, b + 2, 2);
        memcpy(&flow, b + 4, 4);
        s->sin6_flowinfo = flow;
        memcpy(&s->sin6_addr, b + 8, 16);
        s->sin6_scope_id = rd32le(b + 24);
        *len = sizeof *s;
        return 0;
    }
    return G_WSAEAFNOSUPPORT;
}

/* A host sockaddr in guest bytes; returns the length, 0 for a family the
 * guest has no layout for. */
static uint32_t sa_to_guest(const struct sockaddr *sa, uint8_t out[G_SOCKADDR_IN6])
{
    memset(out, 0, G_SOCKADDR_IN6);
    if (sa->sa_family == AF_INET) {
        const struct sockaddr_in *s = (const struct sockaddr_in *)sa;
        wr16le(out, G_AF_INET);
        memcpy(out + 2, &s->sin_port, 2);
        memcpy(out + 4, &s->sin_addr, 4);
        return G_SOCKADDR_IN;
    }
    if (sa->sa_family == AF_INET6) {
        const struct sockaddr_in6 *s = (const struct sockaddr_in6 *)sa;
        uint32_t flow = s->sin6_flowinfo;
        wr16le(out, G_AF_INET6);
        memcpy(out + 2, &s->sin6_port, 2);
        memcpy(out + 4, &flow, 4);
        memcpy(out + 8, &s->sin6_addr, 16);
        wr32le(out + 24, (uint32_t)s->sin6_scope_id);
        return G_SOCKADDR_IN6;
    }
    return 0;
}

/* Checks a guest (name, *namelen) pair before a call that fills it:
 * G_WSAEFAULT unless *namelen is readable, and at least `need` when need is
 * not 0. */
static int name_buf_ok(b32_winsock *ws, uint32_t name, uint32_t lenp, uint32_t need, int32_t *len)
{
    uint32_t v;
    if (!lenp || !g_rd32(ws, lenp, &v)) return 0;
    *len = (int32_t)v;
    if (*len < 0 || (need && (uint32_t)*len < need)) return 0;
    return g_ok(ws, name, (uint32_t)*len, 1);
}

/* Writes a host address into a guest (name, *namelen) the caller has
 * checked. Windows fails with G_WSAEFAULT when it does not fit. */
static int name_put(b32_winsock *ws, uint32_t name, uint32_t lenp, int32_t len, const struct sockaddr *sa)
{
    uint8_t b[G_SOCKADDR_IN6];
    uint32_t n = sa_to_guest(sa, b);
    if (!n) { memset(b, 0, sizeof b); n = G_SOCKADDR_IN; }
    if ((uint32_t)len < n) return G_WSAEFAULT;
    if (!g_write(ws, name, b, n) || !g_wr32(ws, lenp, n)) return G_WSAEFAULT;
    return 0;
}

/* ---- WSAStartup and friends ------------------------------------------------------------ */

FN(ws_WSAStartup)
{
    unsigned req = a[0].u & 0xFFFF, major = req & 0xFF, minor = req >> 8, ver;
    uint8_t d[G_WSADATA];
    WS;
    /* Windows offers versions 1.0 to 2.2: below that fails, above that it
     * answers with 2.2 and the caller decides */
    if (major < 1) { r->i = G_WSAVERNOTSUPPORTED; return; }
    ver = major > 2 || (major == 2 && minor > 2) ? 0x0202 : req;
    if (!a[1].p) { r->i = G_WSAEFAULT; return; }
    memset(d, 0, sizeof d);
    wr16le(d + 0, ver);                          /* wVersion        */
    wr16le(d + 2, 0x0202);                       /* wHighVersion    */
    memcpy(d + 4, "WinSock 2.0", 12);            /* szDescription[257] */
    memcpy(d + 261, "Running", 8);               /* szSystemStatus[129] */
    if ((ver & 0xFF) < 2) {                      /* iMaxSockets, iMaxUdpDg: */
        wr16le(d + 390, 32767);                  /* only for 1.x callers   */
        wr16le(d + 392, 65467);
    }
    wr32le(d + 396, 0);                          /* lpVendorInfo    */
    if (!g_write(ws, a[1].p, d, sizeof d)) { r->i = G_WSAEFAULT; return; }
    ws->started++;
    r->i = 0;
}

FN(ws_WSACleanup)
{
    WS;
    NEED_START;
    if (--ws->started == 0) sock_close_all(ws);
    r->i = 0;
}

FN(ws_WSAGetLastError) { WS; (void)ws; r->u = b32_process_get_last_error(p); }
FN(ws_WSASetLastError) { WS; set_err(ws, a[0].i); (void)r; }

/* ---- byte order and addresses as text ------------------------------------------------ */

static uint32_t bswap32(uint32_t v) { return v >> 24 | (v >> 8 & 0xFF00u) | (v << 8 & 0xFF0000u) | v << 24; }

FN(ws_htons) { WS; (void)ws; r->u = (a[0].u >> 8 & 0xFF) | (a[0].u & 0xFF) << 8; }
FN(ws_htonl) { WS; (void)ws; r->u = bswap32(a[0].u); }

/* One part of a dotted address: decimal, 0-prefixed octal or 0x hex. */
static const char *addr_part(const char *s, uint32_t *out)
{
    uint64_t v = 0;
    unsigned base = 10, digits = 0;
    if (s[0] == '0' && (s[1] == 'x' || s[1] == 'X')) { base = 16; s += 2; }
    else if (s[0] == '0') base = 8;
    for (;; s++, digits++) {
        unsigned d;
        char c = *s;
        if (c >= '0' && c <= '9') d = (unsigned)(c - '0');
        else if (base == 16 && c >= 'a' && c <= 'f') d = (unsigned)(c - 'a' + 10);
        else if (base == 16 && c >= 'A' && c <= 'F') d = (unsigned)(c - 'A' + 10);
        else break;
        if (d >= base) return NULL;
        v = v * base + d;
        if (v > 0xFFFFFFFFu) return NULL;
    }
    if (!digits) return NULL;
    *out = (uint32_t)v;
    return s;
}

/* inet_addr's text forms: a.b.c.d, a.b.c (c 16 bits), a.b (b 24 bits) or
 * a (32 bits), each part decimal, octal or hex; trailing spaces end it.
 * Returns the address in network byte order, or INADDR_NONE. */
static uint32_t parse_inet_addr(const char *s)
{
    uint32_t part[4], v;
    int n = 0;
    for (;;) {
        s = addr_part(s, &part[n]);
        if (!s) return G_INADDR_NONE;
        n++;
        if (*s != '.') break;
        if (n == 4) return G_INADDR_NONE;
        s++;
    }
    while (*s == ' ' || *s == '\t') s++;
    if (*s) return G_INADDR_NONE;
    switch (n) {
    case 1: v = part[0]; break;
    case 2: if (part[0] > 0xFF || part[1] > 0xFFFFFF) return G_INADDR_NONE;
            v = part[0] << 24 | part[1]; break;
    case 3: if (part[0] > 0xFF || part[1] > 0xFF || part[2] > 0xFFFF) return G_INADDR_NONE;
            v = part[0] << 24 | part[1] << 16 | part[2]; break;
    default: if (part[0] > 0xFF || part[1] > 0xFF || part[2] > 0xFF || part[3] > 0xFF) return G_INADDR_NONE;
            v = part[0] << 24 | part[1] << 16 | part[2] << 8 | part[3]; break;
    }
    return bswap32(v);   /* bytes a, b, c, d in memory */
}

FN(ws_inet_addr)
{
    const char *s;
    WS;
    (void)ws;
    s = a[0].p ? b32_process_str(p, a[0].p) : NULL;
    r->u = s ? parse_inet_addr(s) : G_INADDR_NONE;
}

FN(ws_inet_ntoa)
{
    char buf[16];
    uint32_t v = a[0].u;     /* in_addr by value: bytes a, b, c, d */
    tbuf *t;
    int n = 0, i;
    WS;
    r->p = 0;
    t = tbuf_get(ws);
    if (!t) return;
    if (!t->ntoa && !(t->ntoa = b32_process_malloc(p, 16))) return;
    for (i = 0; i < 4; i++) {
        unsigned b = v >> (8 * i) & 0xFF;
        if (i) buf[n++] = '.';
        if (b >= 100) buf[n++] = (char)('0' + b / 100);
        if (b >= 10) buf[n++] = (char)('0' + b / 10 % 10);
        buf[n++] = (char)('0' + b % 10);
    }
    buf[n++] = 0;
    b32_mem_write(b32_process_mem(p), t->ntoa, buf, (size_t)n);
    r->p = t->ntoa;
}

FN(ws_WSAFDIsSet)
{
    uint32_t count, i, s;
    WS;
    r->i = 0;
    if (!g_rd32(ws, a[1].p, &count)) return;
    for (i = 0; i < count; i++) {
        if (!g_rd32(ws, a[1].p + 4 + 4 * i, &s)) return;
        if (s == a[0].u) { r->i = 1; return; }
    }
}

/* ---- sockets ---------------------------------------------------------------------- */

static int set_nonblock(hsock h, int on)
{
#ifdef _WIN32
    u_long v = (u_long)on;
    return ioctlsocket(h, FIONBIO, &v) == 0;
#else
    int fl = fcntl(h, F_GETFL);
    if (fl < 0) return 0;
    return fcntl(h, F_SETFL, on ? fl | O_NONBLOCK : fl & ~O_NONBLOCK) == 0;
#endif
}

#ifndef _WIN32
/* Windows lets a listening port be bound again while old connections sit
 * in TIME_WAIT; Linux needs SO_REUSEADDR for that. */
static void posix_stream_defaults(hsock h)
{
    int one = 1;
    setsockopt(h, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
}
#endif

FN(ws_socket)
{
    int af, type, proto = a[2].i;
    hsock h;
    uint32_t g;
    WS;
    r->u = G_INVALID_SOCKET;
    if (!ws->started) { set_err(ws, G_WSANOTINITIALISED); return; }
    switch (a[0].i) {
    case G_AF_INET: af = AF_INET; break;
    case G_AF_INET6: af = AF_INET6; break;
    default: set_err(ws, G_WSAEAFNOSUPPORT); return;
    }
    switch (a[1].i) {
    case G_SOCK_STREAM: type = SOCK_STREAM; break;
    case G_SOCK_DGRAM: type = SOCK_DGRAM; break;
    case G_SOCK_RAW: type = SOCK_RAW; break;
    default: set_err(ws, G_WSAESOCKTNOSUPPORT); return;
    }
#if !defined(_WIN32) && defined(SOCK_CLOEXEC)
    h = socket(af, type | SOCK_CLOEXEC, proto);
#else
    h = socket(af, type, proto);
#endif
    if (h == HSOCK_BAD) { set_err(ws, host_err()); return; }
#ifndef _WIN32
    if (type == SOCK_STREAM) posix_stream_defaults(h);
#  if defined(SO_NOSIGPIPE)
    { int one = 1; setsockopt(h, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof one); }
#  endif
#endif
    g = sock_add(ws, h, a[1].i);
    if (!g) { h_close(h); set_err(ws, G_WSAEMFILE); return; }
    r->u = g;
}

FN(ws_closesocket)
{
    WS;
    NEED_START;
    {
        GET_SOCK(e, a[0].u);
        b32_win32_handle_close(p, e->g);
        r->i = 0;
    }
}

FN(ws_bind)
{
    struct sockaddr_storage ss;
    socklen_t len;
    int err;
    WS;
    NEED_START;
    {
        GET_SOCK(e, a[0].u);
        if ((err = sa_from_guest(ws, a[1].p, a[2].i, &ss, &len)) != 0) { fail(ws, r, err); return; }
        if (bind(e->h, (struct sockaddr *)&ss, len) != 0) { fail(ws, r, host_err()); return; }
        r->i = 0;
    }
}

FN(ws_connect)
{
    struct sockaddr_storage ss;
    socklen_t len;
    int err = 0, rc, nonblock;
    hsock h;
    WS;
    NEED_START;
    {
        GET_SOCK(e, a[0].u);
        if ((err = sa_from_guest(ws, a[1].p, a[2].i, &ss, &len)) != 0) { fail(ws, r, err); return; }
        h = e->h;
        nonblock = e->nonblock;
    }
    if (!nonblock) b32_process_blocking_begin(p);
    rc = connect(h, (struct sockaddr *)&ss, len);
    if (rc != 0) err = host_err();
    if (!nonblock) b32_process_blocking_end(p);
    if (rc != 0) {
        sockent *e = sock_get(ws, a[0].u);
        if (e && err == G_WSAEWOULDBLOCK) e->connecting = 1;
        fail(ws, r, err);
        return;
    }
    r->i = 0;
}

FN(ws_listen)
{
    WS;
    NEED_START;
    {
        GET_SOCK(e, a[0].u);
        if (listen(e->h, a[1].i) != 0) { fail(ws, r, host_err()); return; }
        r->i = 0;
    }
}

FN(ws_accept)
{
    struct sockaddr_storage ss;
    socklen_t sl = sizeof ss;
    int32_t glen = 0;
    int err = 0, nonblock, type;
    hsock h, n;
    uint32_t g;
    WS;
    r->u = G_INVALID_SOCKET;
    if (!ws->started) { set_err(ws, G_WSANOTINITIALISED); return; }
    {
        sockent *e = sock_get(ws, a[0].u);
        if (!e) { set_err(ws, G_WSAENOTSOCK); return; }
        h = e->h;
        nonblock = e->nonblock;
        type = e->type;
    }
    if (a[1].p && !name_buf_ok(ws, a[1].p, a[2].p, G_SOCKADDR_IN, &glen)) { set_err(ws, G_WSAEFAULT); return; }
    if (!nonblock) b32_process_blocking_begin(p);
    n = accept(h, (struct sockaddr *)&ss, &sl);
    if (n == HSOCK_BAD) err = host_err();
    if (!nonblock) b32_process_blocking_end(p);
    if (n == HSOCK_BAD) { set_err(ws, err); return; }
#if !defined(_WIN32) && defined(FD_CLOEXEC)
    fcntl(n, F_SETFD, FD_CLOEXEC);
#endif
    /* Windows: the new socket has the listening socket's properties,
     * non-blocking mode included */
    if (nonblock) set_nonblock(n, 1);
    g = sock_add(ws, n, type);
    if (!g) { h_close(n); set_err(ws, G_WSAEMFILE); return; }
    sock_get(ws, g)->nonblock = (uint8_t)nonblock;
    if (a[1].p && (err = name_put(ws, a[1].p, a[2].p, glen, (struct sockaddr *)&ss)) != 0) {
        set_err(ws, err);   /* the connection is still accepted, as on Windows */
    }
    r->u = g;
}

FN(ws_shutdown)
{
    int how;
    WS;
    NEED_START;
    {
        GET_SOCK(e, a[0].u);
        switch (a[1].i) {
#ifdef _WIN32
        case 0: how = SD_RECEIVE; break;
        case 1: how = SD_SEND; break;
        case 2: how = SD_BOTH; break;
#else
        case 0: how = SHUT_RD; break;
        case 1: how = SHUT_WR; break;
        case 2: how = SHUT_RDWR; break;
#endif
        default: fail(ws, r, G_WSAEINVAL); return;
        }
        if (shutdown(e->h, how) != 0) { fail(ws, r, host_err()); return; }
        if (a[1].i != 0) e->shut_wr = 1;
        r->i = 0;
    }
}

/* Winsock message flags as the host's, or -1 for one it has no match for. */
static int map_flags(uint32_t f, int recv)
{
    int h = 0;
    if (f & ~(uint32_t)(G_MSG_OOB | G_MSG_PEEK | G_MSG_DONTROUTE | G_MSG_WAITALL)) return -1;
    if ((f & G_MSG_WAITALL) && !recv) return -1;
    if (f & G_MSG_PEEK) { if (!recv) return -1; h |= MSG_PEEK; }
    if (f & G_MSG_OOB) h |= MSG_OOB;
    if (f & G_MSG_DONTROUTE) h |= MSG_DONTROUTE;
    if (f & G_MSG_WAITALL) h |= MSG_WAITALL;
#if !defined(_WIN32) && defined(MSG_NOSIGNAL)
    if (!recv) h |= MSG_NOSIGNAL;
#endif
    return h;
}

/* send and sendto */
static void do_send(b32_process *p, b32_winsock *ws, const b32_val *a, b32_val *r, int to)
{
    struct sockaddr_storage ss;
    socklen_t sl = 0;
    scratch sc;
    uint8_t *buf;
    int32_t len = a[2].i;
    int flags, err = 0, nonblock, shut;
    long rc;
    hsock h;
    NEED_START;
    {
        GET_SOCK(e, a[0].u);
        h = e->h;
        nonblock = e->nonblock;
        shut = e->shut_wr;
    }
    if (len < 0) { fail(ws, r, G_WSAEFAULT); return; }
    if ((flags = map_flags((uint32_t)a[3].u, 0)) < 0) { fail(ws, r, G_WSAEOPNOTSUPP); return; }
    if (to && a[4].p && (err = sa_from_guest(ws, a[4].p, a[5].i, &ss, &sl)) != 0) { fail(ws, r, err); return; }
    if (shut) { fail(ws, r, G_WSAESHUTDOWN); return; }
    if (!(buf = scratch_get(&sc, (size_t)len))) { fail(ws, r, G_WSAENOBUFS); return; }
    if (!g_read(ws, a[1].p, buf, (uint32_t)len)) { scratch_free(&sc); fail(ws, r, G_WSAEFAULT); return; }
    if (!nonblock) b32_process_blocking_begin(p);
#ifdef _WIN32
    rc = to && a[4].p ? sendto(h, (const char *)buf, len, flags, (struct sockaddr *)&ss, (int)sl)
                      : send(h, (const char *)buf, len, flags);
#else
    rc = to && a[4].p ? sendto(h, buf, (size_t)len, flags, (struct sockaddr *)&ss, sl)
                      : send(h, buf, (size_t)len, flags);
#endif
    if (rc < 0) err = host_err();
    if (!nonblock) b32_process_blocking_end(p);
    scratch_free(&sc);
    if (rc < 0) { fail(ws, r, err); return; }
    r->i = (int32_t)rc;
}

FN(ws_send) { WS; do_send(p, ws, a, r, 0); }
FN(ws_sendto) { WS; do_send(p, ws, a, r, 1); }

/* recv and recvfrom. A datagram larger than the buffer fills it and fails
 * with G_WSAEMSGSIZE, as on Windows. */
static void do_recv(b32_process *p, b32_winsock *ws, const b32_val *a, b32_val *r, int from)
{
    struct sockaddr_storage ss;
    socklen_t sl = sizeof ss;
    scratch sc;
    uint8_t *buf;
    int32_t len = a[2].i, glen = 0;
    int flags, err = 0, nonblock, trunc = 0, type;
    long rc;
    hsock h;
    uint32_t fromp = from ? a[4].p : 0, fromlenp = from ? a[5].p : 0;
    NEED_START;
    {
        GET_SOCK(e, a[0].u);
        h = e->h;
        nonblock = e->nonblock;
        type = e->type;
    }
    if (len < 0 || !g_ok(ws, a[1].p, (uint32_t)len, 1)) { fail(ws, r, G_WSAEFAULT); return; }
    if ((flags = map_flags((uint32_t)a[3].u, 1)) < 0) { fail(ws, r, G_WSAEOPNOTSUPP); return; }
    if (fromp && !name_buf_ok(ws, fromp, fromlenp, G_SOCKADDR_IN, &glen)) { fail(ws, r, G_WSAEFAULT); return; }
    if (!(buf = scratch_get(&sc, (size_t)len))) { fail(ws, r, G_WSAENOBUFS); return; }
    memset(&ss, 0, sizeof ss);
    if (!nonblock) b32_process_blocking_begin(p);
#ifdef _WIN32
    rc = recvfrom(h, (char *)buf, len, flags, (struct sockaddr *)&ss, (int *)&sl);
    if (rc < 0) {
        err = host_err();
        if (err == G_WSAEMSGSIZE) { rc = len; trunc = 1; }
    }
    (void)type;
#else
    {
        struct iovec iov;
        struct msghdr mh;
        memset(&mh, 0, sizeof mh);
        iov.iov_base = buf;
        iov.iov_len = (size_t)len;
        mh.msg_name = &ss;
        mh.msg_namelen = sl;
        mh.msg_iov = &iov;
        mh.msg_iovlen = 1;
        rc = recvmsg(h, &mh, flags);
        if (rc < 0) err = host_err();
        else {
            sl = mh.msg_namelen;
            if (type != G_SOCK_STREAM && (mh.msg_flags & MSG_TRUNC)) trunc = 1;
        }
    }
#endif
    if (!nonblock) b32_process_blocking_end(p);
    if (rc < 0) { scratch_free(&sc); fail(ws, r, err); return; }
    b32_mem_write(b32_process_mem(p), a[1].p, buf, (size_t)rc);
    scratch_free(&sc);
    if (fromp && sl > 0 && (err = name_put(ws, fromp, fromlenp, glen, (struct sockaddr *)&ss)) != 0) {
        fail(ws, r, err);
        return;
    }
    if (trunc) { fail(ws, r, G_WSAEMSGSIZE); return; }
    r->i = (int32_t)rc;
}

FN(ws_recv) { WS; do_recv(p, ws, a, r, 0); }
FN(ws_recvfrom) { WS; do_recv(p, ws, a, r, 1); }

FN(ws_ioctlsocket)
{
    uint32_t v;
    WS;
    NEED_START;
    {
        GET_SOCK(e, a[0].u);
        if (!g_rd32(ws, a[2].p, &v)) { fail(ws, r, G_WSAEFAULT); return; }
        if (a[1].u == G_FIONBIO) {
            if (!set_nonblock(e->h, v != 0)) { fail(ws, r, host_err()); return; }
            e->nonblock = v != 0;
            r->i = 0;
            return;
        }
        if (a[1].u == G_FIONREAD) {
#ifdef _WIN32
            u_long n = 0;
            if (ioctlsocket(e->h, FIONREAD, &n) != 0) { fail(ws, r, host_err()); return; }
#else
            int n = 0;
            if (ioctl(e->h, FIONREAD, &n) != 0) { fail(ws, r, host_err()); return; }
#endif
            if (!g_wr32(ws, a[2].p, (uint32_t)n)) { fail(ws, r, G_WSAEFAULT); return; }
            r->i = 0;
            return;
        }
        fail(ws, r, G_WSAEINVAL);
    }
}

/* ---- select ----------------------------------------------------------------------- */

typedef struct {
    uint32_t addr;          /* guest fd_set, or 0 */
    uint32_t count;
    uint32_t *socks;        /* guest SOCKETs, in the set's order */
    uint8_t *ready;
} gset;

/* Reads a guest fd_set; 0 and the error when it is bad. */
static int gset_read(b32_winsock *ws, uint32_t addr, gset *s, int *err)
{
    uint32_t i;
    memset(s, 0, sizeof *s);
    s->addr = addr;
    if (!addr) return 1;
    if (!g_rd32(ws, addr, &s->count) || s->count > 0x10000u) { *err = G_WSAEFAULT; return 0; }
    if (!s->count) return 1;
    s->socks = (uint32_t *)malloc(s->count * sizeof *s->socks);
    s->ready = (uint8_t *)calloc(s->count, 1);
    if (!s->socks || !s->ready) { *err = G_WSAENOBUFS; return 0; }
    if (!g_read(ws, addr + 4, s->socks, 4 * s->count)) { *err = G_WSAEFAULT; return 0; }
    for (i = 0; i < s->count; i++)
        if (!sock_get(ws, s->socks[i])) { *err = G_WSAENOTSOCK; return 0; }
    return 1;
}

/* Writes back the ready sockets, keeping their order; returns how many. */
static uint32_t gset_write(b32_winsock *ws, gset *s)
{
    uint32_t i, n = 0;
    if (!s->addr) return 0;
    for (i = 0; i < s->count; i++) if (s->ready[i]) s->socks[n++] = s->socks[i];
    g_wr32(ws, s->addr, n);
    if (n) g_write(ws, s->addr + 4, s->socks, 4 * n);
    return n;
}

static void gset_free(gset *s) { free(s->socks); free(s->ready); }

#ifdef _WIN32
typedef struct { u_int fd_count; SOCKET fd_array[1]; } hfdset;
static fd_set *hset_make(b32_winsock *ws, const gset *s)
{
    hfdset *h;
    uint32_t i;
    if (!s->addr) return NULL;
    h = (hfdset *)malloc(offsetof(hfdset, fd_array) + (s->count + 1) * sizeof(SOCKET));
    if (!h) return NULL;
    h->fd_count = s->count;
    for (i = 0; i < s->count; i++) h->fd_array[i] = sock_get(ws, s->socks[i])->h;
    return (fd_set *)h;
}
static void hset_mark(fd_set *hs, gset *s, b32_winsock *ws)
{
    uint32_t i;
    if (!hs) return;
    for (i = 0; i < s->count; i++) s->ready[i] = (uint8_t)(__WSAFDIsSet(sock_get(ws, s->socks[i])->h, hs) != 0);
}
#endif

FN(ws_select)
{
    gset sets[3];
    uint32_t tv[2];
    long timeout_ms = -1;      /* -1: wait for ever */
    int err = 0, i, rc = 0;
    uint32_t total, n = 0;
    WS;
    NEED_START;
    memset(sets, 0, sizeof sets);
    for (i = 0; i < 3; i++)
        if (!gset_read(ws, a[1 + i].p, &sets[i], &err)) goto out;
    if (!sets[0].count && !sets[1].count && !sets[2].count) { err = G_WSAEINVAL; goto out; }
    if (a[4].p) {
        int64_t ms;
        if (!g_read(ws, a[4].p, tv, 8)) { err = G_WSAEFAULT; goto out; }
        if ((int32_t)tv[0] < 0 || (int32_t)tv[1] < 0) { err = G_WSAEINVAL; goto out; }
        ms = (int64_t)(int32_t)tv[0] * 1000 + ((int32_t)tv[1] + 999) / 1000;
        timeout_ms = ms > 0x7FFFFFFF ? 0x7FFFFFFF : (long)ms;
    }
#ifdef _WIN32
    {
        fd_set *hs[3];
        struct timeval htv, *ptv = NULL;
        for (i = 0; i < 3; i++) {
            hs[i] = hset_make(ws, &sets[i]);
            if (sets[i].addr && !hs[i]) { err = G_WSAENOBUFS; while (i--) free(hs[i]); goto out; }
        }
        if (timeout_ms >= 0) { htv.tv_sec = timeout_ms / 1000; htv.tv_usec = timeout_ms % 1000 * 1000; ptv = &htv; }
        if (timeout_ms) b32_process_blocking_begin(p);
        rc = select(0, hs[0], hs[1], hs[2], ptv);
        if (rc < 0) err = host_err();
        if (timeout_ms) b32_process_blocking_end(p);
        if (rc >= 0) for (i = 0; i < 3; i++) hset_mark(hs[i], &sets[i], ws);
        for (i = 0; i < 3; i++) free(hs[i]);
        if (rc < 0) goto out;
        /* the sockets may have been closed while this one waited */
        for (i = 0; i < 3; i++) {
            uint32_t k;
            for (k = 0; k < sets[i].count; k++) if (!sock_get(ws, sets[i].socks[k])) sets[i].ready[k] = 0;
        }
    }
#else
    {
        /* poll, one entry per socket: no FD_SETSIZE limit on the host side */
        uint32_t cnt = sets[0].count + sets[1].count + sets[2].count, np = 0, k;
        struct pollfd *pf = (struct pollfd *)calloc(cnt, sizeof *pf);
        uint32_t *idx = (uint32_t *)malloc(cnt * sizeof *idx);   /* pollfd of each set entry */
        uint32_t *gsock = (uint32_t *)malloc(cnt * sizeof *gsock);
        struct timespec t0, t1;
        if (!pf || !idx || !gsock) { free(pf); free(idx); free(gsock); err = G_WSAENOBUFS; goto out; }
        for (i = 0, n = 0; i < 3; i++) {
            for (k = 0; k < sets[i].count; k++, n++) {
                uint32_t j;
                sockent *e = sock_get(ws, sets[i].socks[k]);
                for (j = 0; j < np && gsock[j] != sets[i].socks[k]; j++) {}
                if (j == np) { pf[np].fd = e->h; gsock[np] = sets[i].socks[k]; np++; }
                pf[j].events |= (short)(i == 0 ? POLLIN : i == 1 ? POLLOUT : POLLPRI);
                /* a failed non-blocking connect shows in the except set */
                if (i == 2 && e->connecting) pf[j].events |= POLLOUT;
                idx[n] = j;
            }
        }
        if (timeout_ms) b32_process_blocking_begin(p);
        clock_gettime(CLOCK_MONOTONIC, &t0);
        for (;;) {
            long wait = timeout_ms;
            if (timeout_ms > 0) {
                long spent;
                clock_gettime(CLOCK_MONOTONIC, &t1);
                spent = (long)((t1.tv_sec - t0.tv_sec) * 1000 + (t1.tv_nsec - t0.tv_nsec) / 1000000);
                wait = spent >= timeout_ms ? 0 : timeout_ms - spent;
            }
            rc = poll(pf, np, (int)wait);
            if (rc >= 0 || errno != EINTR) break;
        }
        if (rc < 0) err = host_err();
        if (timeout_ms) b32_process_blocking_end(p);
        if (rc >= 0) {
            /* a non-blocking connect that finished: did it work? Asked once
             * per socket, since reading SO_ERROR clears it */
            for (k = 0; k < np; k++) {
                sockent *e = sock_get(ws, gsock[k]);
                pf[k].events = 0;                     /* reused: 1 = connect failed */
                if (!e || !e->connecting || !(pf[k].revents & (POLLOUT | POLLERR | POLLHUP))) continue;
                {
                    int soerr = 0;
                    socklen_t sl = sizeof soerr;
                    getsockopt(e->h, SOL_SOCKET, SO_ERROR, &soerr, &sl);
                    if (soerr) { e->conn_err = soerr; pf[k].events = 1; }
                    else if (!(pf[k].revents & POLLOUT)) pf[k].events = 1;
                    e->connecting = 0;
                    pf[k].events |= 2;                /* 2 = a connect finished */
                }
            }
            for (i = 0, n = 0; i < 3; i++) {
                for (k = 0; k < sets[i].count; k++, n++) {
                    struct pollfd *q = &pf[idx[n]];
                    short ev = q->revents;
                    int ready;
                    if (!sock_get(ws, sets[i].socks[k]) || (ev & POLLNVAL)) continue;
                    if (q->events & 2) {
                        /* Windows reports a failed connect in the except
                         * set, a working one in the write set */
                        int failed = q->events & 1;
                        if (i == 0) ready = (ev & POLLIN) != 0;
                        else if (i == 1) ready = !failed;
                        else ready = failed || (ev & POLLPRI);
                    } else if (i == 0) ready = (ev & (POLLIN | POLLHUP | POLLERR)) != 0;
                    else if (i == 1) ready = (ev & (POLLOUT | POLLERR | POLLHUP)) != 0;
                    else ready = (ev & POLLPRI) != 0;
                    sets[i].ready[k] = (uint8_t)ready;
                }
            }
        }
        free(pf);
        free(idx);
        free(gsock);
        if (rc < 0) goto out;
    }
#endif
    total = 0;
    for (i = 0; i < 3; i++) total += gset_write(ws, &sets[i]);
    for (i = 0; i < 3; i++) gset_free(&sets[i]);
    r->i = (int32_t)total;
    return;
out:
    for (i = 0; i < 3; i++) gset_free(&sets[i]);
    fail(ws, r, err);
    (void)n;
}

/* ---- socket options ------------------------------------------------------------------- */

typedef enum { OPT_INT, OPT_LINGER, OPT_DONTLINGER, OPT_TIMEO, OPT_ERROR, OPT_REUSE, OPT_IGNORE,
               OPT_BYTES4, OPT_BYTES8 } optkind;

/* Maps a Winsock option to the host's; 0 when there is no such option. */
static int map_opt(int v1, uint32_t level, uint32_t name, int *hl, int *hn, optkind *kind)
{
    *kind = OPT_INT;
    if (level == G_SOL_SOCKET) {
        *hl = SOL_SOCKET;
        switch (name) {
        case G_SO_DEBUG: *hn = SO_DEBUG; return 1;
        case G_SO_ACCEPTCONN: *hn = SO_ACCEPTCONN; return 1;
        case G_SO_REUSEADDR: *hn = SO_REUSEADDR; *kind = OPT_REUSE; return 1;
        case G_SO_KEEPALIVE: *hn = SO_KEEPALIVE; return 1;
        case G_SO_DONTROUTE: *hn = SO_DONTROUTE; return 1;
        case G_SO_BROADCAST: *hn = SO_BROADCAST; return 1;
        case G_SO_OOBINLINE: *hn = SO_OOBINLINE; return 1;
        case G_SO_SNDBUF: *hn = SO_SNDBUF; return 1;
        case G_SO_RCVBUF: *hn = SO_RCVBUF; return 1;
        case G_SO_TYPE: *hn = SO_TYPE; return 1;
        case G_SO_ERROR: *hn = SO_ERROR; *kind = OPT_ERROR; return 1;
        case G_SO_LINGER: *hn = SO_LINGER; *kind = OPT_LINGER; return 1;
        case G_SO_DONTLINGER: *hn = SO_LINGER; *kind = OPT_DONTLINGER; return 1;
        case G_SO_SNDTIMEO: *hn = SO_SNDTIMEO; *kind = OPT_TIMEO; return 1;
        case G_SO_RCVTIMEO: *hn = SO_RCVTIMEO; *kind = OPT_TIMEO; return 1;
        case G_SO_USELOOPBACK: case G_SO_EXCLUSIVEADDRUSE: *hn = 0; *kind = OPT_IGNORE; return 1;
        default: return 0;
        }
    }
    if (level == G_IPPROTO_TCP) {
        *hl = IPPROTO_TCP;
        if (name == G_TCP_NODELAY) { *hn = TCP_NODELAY; return 1; }
        return 0;
    }
    if (level == G_IPPROTO_IP) {
        const uint32_t *t = v1 ? ipopt_v1 : ipopt_v2;
        int k;
        *hl = IPPROTO_IP;
        for (k = 0; k < IPO_COUNT && t[k] != name; k++) {}
        switch (k) {
        case IPO_TTL: *hn = IP_TTL; return 1;
        case IPO_TOS: *hn = IP_TOS; return 1;
        case IPO_MCAST_IF: *hn = IP_MULTICAST_IF; *kind = OPT_BYTES4; return 1;
        case IPO_MCAST_TTL: *hn = IP_MULTICAST_TTL; return 1;
        case IPO_MCAST_LOOP: *hn = IP_MULTICAST_LOOP; return 1;
        case IPO_ADD: *hn = IP_ADD_MEMBERSHIP; *kind = OPT_BYTES8; return 1;
        case IPO_DROP: *hn = IP_DROP_MEMBERSHIP; *kind = OPT_BYTES8; return 1;
        default: return 0;
        }
    }
    if (level == G_IPPROTO_IPV6) {
        *hl = IPPROTO_IPV6;
        if (name == G_IPV6_V6ONLY) { *hn = IPV6_V6ONLY; return 1; }
        return 0;
    }
    return 0;
}

FN(ws_setsockopt)
{
    int hl, hn, rc;
    optkind kind;
    uint8_t b[8];
    int32_t len = a[4].i;
    WS;
    NEED_START;
    {
        GET_SOCK(e, a[0].u);
        if (!map_opt(((api *)user)->v1, a[1].u, a[2].u, &hl, &hn, &kind)) {
            b32_process_log(p, B32_LOG_DEBUG, "winsock: setsockopt level %#x option %#x not supported",
                            (unsigned)a[1].u, (unsigned)a[2].u);
            fail(ws, r, G_WSAENOPROTOOPT);
            return;
        }
        if (kind == OPT_ERROR || hn == SO_ACCEPTCONN || hn == SO_TYPE) {
            if (hl == SOL_SOCKET) { fail(ws, r, G_WSAENOPROTOOPT); return; }
        }
        {
            uint32_t need = kind == OPT_BYTES8 ? 8u : 4u;
            if (!a[3].p || len < (int32_t)need || !g_read(ws, a[3].p, b, need)) { fail(ws, r, G_WSAEFAULT); return; }
        }
        switch (kind) {
        case OPT_IGNORE:
            rc = 0;
            break;
        case OPT_LINGER: case OPT_DONTLINGER: {
            unsigned on = rd16le(b), secs = rd16le(b + 2);
            struct linger l;
            if (kind == OPT_DONTLINGER) { on = rd32le(b) == 0; secs = 0; }
            l.l_onoff = on != 0 ? 1 : 0;
            l.l_linger = (unsigned short)secs;
            rc = setsockopt(e->h, hl, hn, (const char *)&l, (socklen_t)sizeof l);
            break;
        }
        case OPT_TIMEO: {
            uint32_t ms = rd32le(b);
#ifdef _WIN32
            DWORD v = ms;
            rc = setsockopt(e->h, hl, hn, (const char *)&v, (socklen_t)sizeof v);
#else
            struct timeval tv;
            tv.tv_sec = (time_t)(ms / 1000);
            tv.tv_usec = (suseconds_t)(ms % 1000 * 1000);
            rc = setsockopt(e->h, hl, hn, &tv, sizeof tv);
#endif
            break;
        }
        case OPT_BYTES4: case OPT_BYTES8:
            rc = setsockopt(e->h, hl, hn, (const char *)b, kind == OPT_BYTES8 ? 8 : 4);
            break;
        case OPT_REUSE: {
            int v = rd32le(b) != 0;
#ifndef _WIN32
            /* stream sockets have it on already (posix_stream_defaults);
             * for datagrams, Windows' address sharing is SO_REUSEPORT */
            if (e->type == G_SOCK_STREAM) { rc = 0; e->reuse = (uint8_t)v; break; }
#  ifdef SO_REUSEPORT
            setsockopt(e->h, SOL_SOCKET, SO_REUSEPORT, &v, sizeof v);
#  endif
#endif
            rc = setsockopt(e->h, hl, hn, (const char *)&v, (socklen_t)sizeof v);
            if (rc == 0) e->reuse = (uint8_t)v;
            break;
        }
        default: {
            int v = (int)rd32le(b);
            rc = setsockopt(e->h, hl, hn, (const char *)&v, (socklen_t)sizeof v);
            break;
        }
        }
        if (rc != 0) { fail(ws, r, host_err()); return; }
        r->i = 0;
    }
}

FN(ws_getsockopt)
{
    int hl, hn, rc = 0;
    optkind kind;
    uint8_t b[8];
    uint32_t glen, n = 4;
    WS;
    NEED_START;
    {
        GET_SOCK(e, a[0].u);
        if (!map_opt(((api *)user)->v1, a[1].u, a[2].u, &hl, &hn, &kind)) { fail(ws, r, G_WSAENOPROTOOPT); return; }
        if (kind == OPT_BYTES8) { fail(ws, r, G_WSAENOPROTOOPT); return; }
        if (!a[3].p || !a[4].p || !g_rd32(ws, a[4].p, &glen) || (int32_t)glen < 4 || !g_ok(ws, a[3].p, 4, 1)) {
            fail(ws, r, G_WSAEFAULT);
            return;
        }
        memset(b, 0, sizeof b);
        switch (kind) {
        case OPT_IGNORE:
            break;
        case OPT_REUSE:
            wr32le(b, e->reuse);
            break;
        case OPT_LINGER: case OPT_DONTLINGER: {
            struct linger l;
            socklen_t sl = sizeof l;
            memset(&l, 0, sizeof l);
            rc = getsockopt(e->h, hl, hn, (char *)&l, &sl);
            if (kind == OPT_LINGER) { wr16le(b, l.l_onoff != 0); wr16le(b + 2, (unsigned)l.l_linger); }
            else wr32le(b, l.l_onoff == 0);
            break;
        }
        case OPT_TIMEO: {
#ifdef _WIN32
            DWORD v = 0;
            socklen_t sl = sizeof v;
            rc = getsockopt(e->h, hl, hn, (char *)&v, &sl);
            wr32le(b, v);
#else
            struct timeval tv;
            socklen_t sl = sizeof tv;
            memset(&tv, 0, sizeof tv);
            rc = getsockopt(e->h, hl, hn, &tv, &sl);
            wr32le(b, (uint32_t)(tv.tv_sec * 1000 + tv.tv_usec / 1000));
#endif
            break;
        }
        case OPT_ERROR: {
            int v = 0;
            socklen_t sl = sizeof v;
            rc = getsockopt(e->h, hl, hn, (char *)&v, &sl);
            if (!v) v = e->conn_err;
            e->conn_err = 0;
#ifndef _WIN32
            if (v) v = map_errno(v);
#endif
            wr32le(b, (uint32_t)v);
            break;
        }
        case OPT_BYTES4: {
            socklen_t sl = 4;
            rc = getsockopt(e->h, hl, hn, (char *)b, &sl);
            break;
        }
        default: {
            int v = 0;
            socklen_t sl = sizeof v;
            rc = getsockopt(e->h, hl, hn, (char *)&v, &sl);
            /* IP_MULTICAST_TTL and _LOOP may come back as one byte */
            if (sl == 1) v = *(unsigned char *)&v;
            if (hn == SO_TYPE && hl == SOL_SOCKET) v = e->type;
            wr32le(b, (uint32_t)v);
            break;
        }
        }
        if (rc != 0) { fail(ws, r, host_err()); return; }
        if (!g_write(ws, a[3].p, b, n) || !g_wr32(ws, a[4].p, n)) { fail(ws, r, G_WSAEFAULT); return; }
        r->i = 0;
    }
}

/* getsockname and getpeername */
static void do_name(b32_winsock *ws, const b32_val *a, b32_val *r, int peer)
{
    struct sockaddr_storage ss;
    socklen_t sl = sizeof ss;
    int32_t glen;
    int rc, err;
    NEED_START;
    {
        GET_SOCK(e, a[0].u);
        if (!a[1].p || !name_buf_ok(ws, a[1].p, a[2].p, 0, &glen)) { fail(ws, r, G_WSAEFAULT); return; }
        memset(&ss, 0, sizeof ss);
        rc = peer ? getpeername(e->h, (struct sockaddr *)&ss, &sl) : getsockname(e->h, (struct sockaddr *)&ss, &sl);
        if (rc != 0) {
            err = host_err();
            /* an unbound socket: Windows says G_WSAEINVAL */
            fail(ws, r, err);
            return;
        }
        if ((err = name_put(ws, a[1].p, a[2].p, glen, (struct sockaddr *)&ss)) != 0) { fail(ws, r, err); return; }
        r->i = 0;
    }
}

FN(ws_getsockname) { WS; do_name(ws, a, r, 0); }
FN(ws_getpeername) { WS; do_name(ws, a, r, 1); }

/* ---- names ----------------------------------------------------------------------------- */

FN(ws_gethostname)
{
    char buf[256];
    size_t n;
    WS;
    NEED_START;
    if (gethostname(buf, (int)sizeof buf) != 0) { fail(ws, r, host_err()); return; }
    buf[sizeof buf - 1] = 0;
    n = strlen(buf) + 1;
    if (!a[0].p || a[1].i < 0 || (size_t)a[1].i < n || !g_write(ws, a[0].p, buf, (uint32_t)n)) {
        fail(ws, r, G_WSAEFAULT);
        return;
    }
    r->i = 0;
}

/* Builds this thread's hostent from a name and IPv4 addresses (network
 * order), in one guest block: hostent, h_aliases (empty), h_addr_list,
 * the addresses, the name. The block is reused by the thread's next
 * lookup, as Windows' is. Returns its guest address, or 0. */
static uint32_t hostent_put(b32_winsock *ws, const char *name, const uint32_t *addrs, uint32_t n)
{
    tbuf *t = tbuf_get(ws);
    size_t nl = strlen(name) + 1;
    uint32_t size, at, i, list, data, str;
    uint8_t *b;
    if (!t) return 0;
    if (nl > 1024) nl = 1024;
    list = G_HOSTENT + 4;
    data = list + 4 * (n + 1);
    str = data + 4 * n;
    size = str + (uint32_t)nl;
    if (t->hostent) b32_process_free(ws->p, t->hostent);
    t->hostent = at = b32_process_malloc(ws->p, size);
    if (!at || !(b = (uint8_t *)calloc(1, size))) return 0;
    wr32le(b + 0, at + str);                 /* h_name      */
    wr32le(b + 4, at + G_HOSTENT);           /* h_aliases   */
    wr16le(b + 8, G_AF_INET);                /* h_addrtype  */
    wr16le(b + 10, 4);                       /* h_length    */
    wr32le(b + 12, at + list);               /* h_addr_list */
    for (i = 0; i < n; i++) {
        wr32le(b + list + 4 * i, at + data + 4 * i);
        memcpy(b + data + 4 * i, &addrs[i], 4);
    }
    memcpy(b + str, name, nl - 1);
    b32_mem_write(b32_process_mem(ws->p), at, b, size);
    free(b);
    return at;
}

FN(ws_gethostbyname)
{
    char name[1024];
    struct addrinfo hints, *res = NULL, *ai;
    uint32_t addrs[G_MAXADDRS], n = 0, i;
    int rc;
    const char *s;
    WS;
    r->p = 0;
    if (!ws->started) { set_err(ws, G_WSANOTINITIALISED); return; }
    if (a[0].p) {
        s = b32_process_str(p, a[0].p);
        if (!s) { set_err(ws, G_WSAEFAULT); return; }
        if (strlen(s) >= sizeof name) { set_err(ws, G_WSAHOST_NOT_FOUND); return; }
        strcpy(name, s);
    } else if (gethostname(name, (int)sizeof name) != 0) {   /* NULL: this host */
        set_err(ws, host_err());
        return;
    }
    name[sizeof name - 1] = 0;
    memset(&hints, 0, sizeof hints);
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_DGRAM;          /* one entry per address */
    hints.ai_flags = AI_CANONNAME;
    b32_process_blocking_begin(p);
    rc = getaddrinfo(name, NULL, &hints, &res);
    b32_process_blocking_end(p);
    if (rc != 0) { set_err(ws, map_eai(rc)); return; }
    for (ai = res; ai && n < G_MAXADDRS; ai = ai->ai_next) {
        uint32_t v;
        if (ai->ai_family != AF_INET) continue;
        memcpy(&v, &((struct sockaddr_in *)ai->ai_addr)->sin_addr, 4);
        for (i = 0; i < n && addrs[i] != v; i++) {}
        if (i == n) addrs[n++] = v;
    }
    if (!n) { freeaddrinfo(res); set_err(ws, G_WSANO_DATA); return; }
    r->p = hostent_put(ws, res->ai_canonname ? res->ai_canonname : name, addrs, n);
    freeaddrinfo(res);
    if (!r->p) set_err(ws, G_WSAENOBUFS);
}

FN(ws_gethostbyaddr)
{
    struct sockaddr_in sa;
    char host[1025];
    uint32_t v;
    int rc;
    WS;
    r->p = 0;
    if (!ws->started) { set_err(ws, G_WSANOTINITIALISED); return; }
    if (a[2].i != G_AF_INET) { set_err(ws, G_WSAEAFNOSUPPORT); return; }
    if (a[1].i < 4 || !g_read(ws, a[0].p, &v, 4)) { set_err(ws, G_WSAEFAULT); return; }
    memset(&sa, 0, sizeof sa);
    sa.sin_family = AF_INET;
    memcpy(&sa.sin_addr, &v, 4);
    b32_process_blocking_begin(p);
    rc = getnameinfo((struct sockaddr *)&sa, (socklen_t)sizeof sa, host, (socklen_t)sizeof host, NULL, 0, NI_NAMEREQD);
    b32_process_blocking_end(p);
    if (rc != 0) { set_err(ws, map_eai(rc)); return; }
    r->p = hostent_put(ws, host, &v, 1);
    if (!r->p) set_err(ws, G_WSAENOBUFS);
}

/* ---- registration ------------------------------------------------------------------------- */

typedef struct {
    const char *name;
    uint16_t ordinal;       /* ws2_32.dll's; wsock32.dll differs for three */
    const char *sig;
    b32_host_fn fn;
} wsfn;

static const wsfn functions[] = {
    { "accept", 1, "u(upp)", ws_accept },
    { "bind", 2, "i(upi)", ws_bind },
    { "closesocket", 3, "i(u)", ws_closesocket },
    { "connect", 4, "i(upi)", ws_connect },
    { "getpeername", 5, "i(upp)", ws_getpeername },
    { "getsockname", 6, "i(upp)", ws_getsockname },
    { "getsockopt", 7, "i(uiipp)", ws_getsockopt },
    { "htonl", 8, "u(u)", ws_htonl },
    { "htons", 9, "u(u)", ws_htons },
    { "ioctlsocket", 10, "i(uup)", ws_ioctlsocket },
    { "inet_addr", 11, "u(p)", ws_inet_addr },
    { "inet_ntoa", 12, "p(u)", ws_inet_ntoa },
    { "listen", 13, "i(ui)", ws_listen },
    { "ntohl", 14, "u(u)", ws_htonl },
    { "ntohs", 15, "u(u)", ws_htons },
    { "recv", 16, "i(upiu)", ws_recv },
    { "recvfrom", 17, "i(upiupp)", ws_recvfrom },
    { "select", 18, "i(ipppp)", ws_select },
    { "send", 19, "i(upiu)", ws_send },
    { "sendto", 20, "i(upiupi)", ws_sendto },
    { "setsockopt", 21, "i(uiipi)", ws_setsockopt },
    { "shutdown", 22, "i(ui)", ws_shutdown },
    { "socket", 23, "u(iii)", ws_socket },
    { "gethostbyaddr", 51, "p(pii)", ws_gethostbyaddr },
    { "gethostbyname", 52, "p(p)", ws_gethostbyname },
    { "gethostname", 57, "i(pi)", ws_gethostname },
    { "WSAGetLastError", 111, "i()", ws_WSAGetLastError },
    { "WSASetLastError", 112, "v(i)", ws_WSASetLastError },
    { "WSAStartup", 115, "i(up)", ws_WSAStartup },
    { "WSACleanup", 116, "i()", ws_WSACleanup },
    { "__WSAFDIsSet", 151, "i(up)", ws_WSAFDIsSet },
};

static void winsock_destroy(b32_process *p, void *user)
{
    b32_winsock *ws = (b32_winsock *)user;
    (void)p;
    /* the Windows layer closed the guest's sockets already */
    while (ws->socks) {
        sockent *e = ws->socks;
        ws->socks = e->next;
        h_close(e->h);
        free(e);
    }
    while (ws->tbufs) {
        tbuf *n = ws->tbufs->next;
        free(ws->tbufs);
        ws->tbufs = n;
    }
#ifdef _WIN32
    if (ws->host_wsa) WSACleanup();
#endif
    free(ws);
}

b32_status b32_winsock_add(b32_process *p)
{
    static const char *const dlls[2] = { "ws2_32", "wsock32" };
    b32_winsock *ws;
    b32_status st;
    size_t i;
    int d;
    if (!p) return B32_ERR_INVAL;
    {
        /* sockets are handles of the Windows layer: it must be there */
        uint32_t h = b32_win32_handle_new(p, &sock_type, NULL);
        if (!h) return B32_ERR_UNSUPPORTED;
        b32_win32_handle_close(p, h);
    }
    ws = (b32_winsock *)calloc(1, sizeof *ws);
    if (!ws) return B32_ERR_NOMEM;
    ws->p = p;
#ifdef _WIN32
    {
        WSADATA wd;
        if (WSAStartup(MAKEWORD(2, 2), &wd) != 0) { free(ws); return B32_ERR_UNSUPPORTED; }
        ws->host_wsa = 1;
    }
#endif
    if ((st = b32_process_on_destroy(p, winsock_destroy, ws)) != B32_OK) { winsock_destroy(p, ws); return st; }
    for (d = 0; d < 2; d++) {
        ws->apis[d].ws = ws;
        ws->apis[d].v1 = d == 1;
        for (i = 0; i < sizeof functions / sizeof functions[0]; i++) {
            const wsfn *f = &functions[i];
            uint16_t ord = f->ordinal;
            /* wsock32 keeps Winsock 1.1's order here: inet_addr 10,
             * inet_ntoa 11, ioctlsocket 12 */
            if (d == 1 && ord >= 10 && ord <= 12) ord = ord == 10 ? 12 : (uint16_t)(ord - 1);
            if ((st = b32_process_add_import_sig(p, dlls[d], f->name, B32_CC_STDCALL, f->sig, f->fn, &ws->apis[d])) != B32_OK ||
                (st = b32_process_add_import_ordinal_sig(p, dlls[d], ord, B32_CC_STDCALL, f->sig, f->fn, &ws->apis[d])) != B32_OK)
                return st;
        }
    }
    return B32_OK;
}
