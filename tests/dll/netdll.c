/*
 * Test DLL for the Winsock add-on (tests/dlltest/winsocktest.c). Built
 * without a C runtime, like testdll: it imports ws2_32 by name the way a
 * game DLL does, kernel32 for threads, and reaches wsock32 by ordinal
 * through LoadLibrary and GetProcAddress. Each export runs one group of
 * checks over the loopback interface and returns 0, or the line of the
 * first check that failed.
 *
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2026 isnotnullable
 */
#include "testdll.h"

typedef unsigned int SOCKET;
typedef void *HANDLE;
typedef unsigned long DWORD;
typedef int (__stdcall *FARPROC)(void);

struct sockaddr_in { short family; unsigned short port; unsigned int addr; char zero[8]; };
typedef struct { unsigned int count; SOCKET socks[64]; } fd_set;
struct timeval { long sec, usec; };
struct hostent { char *name; char **aliases; short addrtype, length; char **addr_list; };
struct linger { unsigned short onoff, secs; };
typedef struct {
    unsigned short version, high_version;
    char description[257], status[129];
    unsigned short max_sockets, max_udp;
    char *vendor;
} WSADATA;
typedef char wsadata_is_400_bytes[sizeof(WSADATA) == 400 ? 1 : -1];

#define W T_IMPORT
W int __stdcall WSAStartup(unsigned short ver, WSADATA *d);
W int __stdcall WSACleanup(void);
W int __stdcall WSAGetLastError(void);
W void __stdcall WSASetLastError(int e);
W SOCKET __stdcall socket(int af, int type, int proto);
W int __stdcall closesocket(SOCKET s);
W int __stdcall bind(SOCKET s, const struct sockaddr_in *a, int len);
W int __stdcall connect(SOCKET s, const struct sockaddr_in *a, int len);
W int __stdcall listen(SOCKET s, int backlog);
W SOCKET __stdcall accept(SOCKET s, struct sockaddr_in *a, int *len);
W int __stdcall shutdown(SOCKET s, int how);
W int __stdcall send(SOCKET s, const char *buf, int len, int flags);
W int __stdcall recv(SOCKET s, char *buf, int len, int flags);
W int __stdcall sendto(SOCKET s, const char *buf, int len, int flags, const struct sockaddr_in *to, int tolen);
W int __stdcall recvfrom(SOCKET s, char *buf, int len, int flags, struct sockaddr_in *from, int *fromlen);
W int __stdcall select(int n, fd_set *r, fd_set *w, fd_set *e, const struct timeval *tv);
W int __stdcall ioctlsocket(SOCKET s, long cmd, unsigned long *arg);
W int __stdcall setsockopt(SOCKET s, int level, int name, const char *val, int len);
W int __stdcall getsockopt(SOCKET s, int level, int name, char *val, int *len);
W int __stdcall getsockname(SOCKET s, struct sockaddr_in *a, int *len);
W int __stdcall getpeername(SOCKET s, struct sockaddr_in *a, int *len);
W int __stdcall gethostname(char *name, int len);
W struct hostent *__stdcall gethostbyname(const char *name);
W unsigned long __stdcall inet_addr(const char *s);
W char *__stdcall inet_ntoa(unsigned int in);
W unsigned short __stdcall htons(unsigned short v);
W unsigned short __stdcall ntohs(unsigned short v);
W unsigned long __stdcall htonl(unsigned long v);
W unsigned long __stdcall ntohl(unsigned long v);
W int __stdcall __WSAFDIsSet(SOCKET s, fd_set *set);

W HANDLE __stdcall CreateThread(void *sec, DWORD stack, DWORD (__stdcall *start)(void *), void *arg, DWORD flags, DWORD *id);
W DWORD __stdcall WaitForSingleObject(HANDLE h, DWORD ms);
W int __stdcall CloseHandle(HANDLE h);
W void __stdcall Sleep(DWORD ms);
W DWORD __stdcall GetLastError(void);
W HANDLE __stdcall LoadLibraryA(const char *name);
W FARPROC __stdcall GetProcAddress(HANDLE m, const char *name);

#define INVALID_SOCKET 0xFFFFFFFFu
#define SOCKET_ERROR (-1)
#define AF_INET 2
#define SOCK_STREAM 1
#define SOCK_DGRAM 2
#define SOL_SOCKET 0xFFFF
#define SO_REUSEADDR 4
#define SO_LINGER 0x80
#define SO_RCVTIMEO 0x1006
#define SO_ERROR 0x1007
#define SO_TYPE 0x1008
#define SO_BROADCAST 0x20
#define IPPROTO_TCP 6
#define TCP_NODELAY 1
#define IP_TTL_WS2 4
#define IP_TTL_WS1 7
#define FIONBIO ((long)0x8004667Eu)
#define FIONREAD ((long)0x4004667Fu)
#define LOOPBACK 0x0100007Fu      /* 127.0.0.1 in network order */

#define WSAEFAULT 10014
#define WSAEINVAL 10022
#define WSAEWOULDBLOCK 10035
#define WSAENOTSOCK 10038
#define WSAEMSGSIZE 10040
#define WSAENOPROTOOPT 10042
#define WSAEAFNOSUPPORT 10047
#define WSAECONNREFUSED 10061
#define WSAVERNOTSUPPORTED 10092
#define WSANOTINITIALISED 10093

#define T(c) do { if (!(c)) return __LINE__; } while (0)

static int same(const char *a, const char *b, int n)
{
    int i;
    for (i = 0; i < n; i++) if (a[i] != b[i]) return 0;
    return 1;
}
static int str_eq(const char *a, const char *b)
{
    for (; *a && *a == *b; a++, b++) {}
    return *a == *b;
}
static void zero(void *p, int n) { volatile char *q = (volatile char *)p; while (n--) *q++ = 0; }

static void loopback(struct sockaddr_in *a, unsigned short port)
{
    zero(a, sizeof *a);
    a->family = AF_INET;
    a->port = port;
    a->addr = LOOPBACK;
}

/* A socket bound to 127.0.0.1 on a port the system picks; *port gets it. */
static SOCKET bound(int type, unsigned short *port)
{
    struct sockaddr_in a;
    int len = sizeof a;
    SOCKET s = socket(AF_INET, type, 0);
    if (s == INVALID_SOCKET) return s;
    loopback(&a, 0);
    if (bind(s, &a, sizeof a) != 0 || getsockname(s, &a, &len) != 0 || len != 16 || a.port == 0) {
        closesocket(s);
        return INVALID_SOCKET;
    }
    *port = a.port;
    return s;
}

/* readable within ms milliseconds */
static int wait_read(SOCKET s, long ms)
{
    fd_set r;
    struct timeval tv;
    r.count = 1;
    r.socks[0] = s;
    tv.sec = ms / 1000;
    tv.usec = ms % 1000 * 1000;
    return select(0, &r, 0, 0, &tv) == 1 && r.count == 1 && __WSAFDIsSet(s, &r);
}

/* ---- before WSAStartup, and WSAStartup itself --------------------------------- */

int net_startup(void)
{
    WSADATA d;
    T(socket(AF_INET, SOCK_DGRAM, 0) == INVALID_SOCKET);
    T(WSAGetLastError() == WSANOTINITIALISED);
    T(GetLastError() == WSANOTINITIALISED);          /* the same value */
    T(WSACleanup() == SOCKET_ERROR && WSAGetLastError() == WSANOTINITIALISED);
    T(WSAStartup(0x0000, &d) == WSAVERNOTSUPPORTED);
    T(WSAStartup(0x0101, &d) == 0);                  /* Quake 2 asks for 1.1 */
    T(d.version == 0x0101 && d.high_version == 0x0202);
    T(d.max_sockets > 0 && d.max_udp > 0);
    T(str_eq(d.status, "Running"));
    T(d.vendor == 0);
    T(WSAStartup(0x0303, &d) == 0 && d.version == 0x0202);
    T(WSACleanup() == 0);                            /* one still open */
    WSASetLastError(1234);
    T(WSAGetLastError() == 1234 && GetLastError() == 1234);
    return 0;
}

int net_cleanup(void)
{
    T(WSACleanup() == 0);
    T(socket(AF_INET, SOCK_DGRAM, 0) == INVALID_SOCKET && WSAGetLastError() == WSANOTINITIALISED);
    return 0;
}

/* ---- byte order and address text ----------------------------------------------- */

int net_text(void)
{
    T(htons(0x1234) == 0x3412 && ntohs(0x3412) == 0x1234);
    T(htonl(0x12345678) == 0x78563412 && ntohl(0x78563412) == 0x12345678);
    T(inet_addr("1.2.3.4") == 0x04030201);
    T(inet_addr("127.0.0.1") == LOOPBACK);
    T(inet_addr("127.1") == LOOPBACK);                /* a.b: b is 24 bits */
    T(inet_addr("0x7f.0.1") == LOOPBACK);             /* a.b.c: c is 16 bits */
    T(inet_addr("0177.0.0.1") == LOOPBACK);           /* octal */
    T(inet_addr("2130706433") == LOOPBACK);           /* one 32-bit number */
    T(inet_addr("255.255.255.255") == 0xFFFFFFFFu);
    T(inet_addr("1.2.3.4 ") == 0x04030201);
    T(inet_addr("256.1.1.1") == 0xFFFFFFFFu);
    T(inet_addr("1.2.3.4.5") == 0xFFFFFFFFu);
    T(inet_addr("1..2") == 0xFFFFFFFFu);
    T(inet_addr("08.1.1.1") == 0xFFFFFFFFu);          /* 8 is no octal digit */
    T(inet_addr("") == 0xFFFFFFFFu);
    T(inet_addr("localhost") == 0xFFFFFFFFu);
    T(str_eq(inet_ntoa(LOOPBACK), "127.0.0.1"));
    T(str_eq(inet_ntoa(0x04030201), "1.2.3.4"));
    T(str_eq(inet_ntoa(0xFFFFFFFFu), "255.255.255.255"));
    T(str_eq(inet_ntoa(0), "0.0.0.0"));
    return 0;
}

/* ---- UDP, as a Quake 2 server and client use it -------------------------------- */

int net_udp(void)
{
    unsigned short pa, pb;
    SOCKET a = bound(SOCK_DGRAM, &pa), b = bound(SOCK_DGRAM, &pb);
    struct sockaddr_in to, from;
    char buf[200];
    int fromlen, i, one = 1, v, len;
    unsigned long arg;
    fd_set r;
    struct timeval tv;

    T(a != INVALID_SOCKET && b != INVALID_SOCKET && a != b);
    T(setsockopt(a, SOL_SOCKET, SO_BROADCAST, (const char *)&one, sizeof one) == 0);
    len = sizeof v;
    T(getsockopt(a, SOL_SOCKET, SO_BROADCAST, (char *)&v, &len) == 0 && v != 0 && len == 4);
    len = sizeof v;
    T(getsockopt(a, SOL_SOCKET, SO_TYPE, (char *)&v, &len) == 0 && v == SOCK_DGRAM);

    /* a -> b, then select and recvfrom */
    loopback(&to, pb);
    T(sendto(a, "hello", 5, 0, &to, sizeof to) == 5);
    T(wait_read(b, 2000));
    fromlen = sizeof from;
    zero(&from, sizeof from);
    T(recvfrom(b, buf, sizeof buf, 0, &from, &fromlen) == 5 && same(buf, "hello", 5));
    T(fromlen == 16 && from.family == AF_INET && from.port == pa && from.addr == LOOPBACK);

    /* a datagram bigger than the buffer: the buffer fills, and the call
     * fails with WSAEMSGSIZE (Quake 2 checks for it) */
    for (i = 0; i < 100; i++) buf[i] = (char)i;
    T(sendto(a, buf, 100, 0, &to, sizeof to) == 100);
    T(wait_read(b, 2000));
    zero(buf, 100);                  /* a loop here becomes memset, and there is no CRT */
    fromlen = sizeof from;
    T(recvfrom(b, buf, 10, 0, &from, &fromlen) == SOCKET_ERROR);
    T(WSAGetLastError() == WSAEMSGSIZE);
    T(buf[0] == 0 && buf[9] == 9 && buf[10] == 0);

    /* non-blocking: nothing there */
    arg = 1;
    T(ioctlsocket(b, FIONBIO, &arg) == 0);
    fromlen = sizeof from;
    T(recvfrom(b, buf, sizeof buf, 0, &from, &fromlen) == SOCKET_ERROR && WSAGetLastError() == WSAEWOULDBLOCK);
    /* a zero timeout polls: no socket ready, the set comes back empty */
    r.count = 1;
    r.socks[0] = b;
    tv.sec = 0;
    tv.usec = 0;
    T(select(0, &r, 0, 0, &tv) == 0 && r.count == 0);
    /* FIONREAD */
    T(sendto(a, "1234567", 7, 0, &to, sizeof to) == 7);
    T(wait_read(b, 2000));
    arg = 0;
    T(ioctlsocket(b, FIONREAD, &arg) == 0 && arg == 7);
    T(recv(b, buf, sizeof buf, 0) == 7 && same(buf, "1234567", 7));

    /* fromlen too small for a sockaddr_in */
    fromlen = 8;
    T(recvfrom(b, buf, sizeof buf, 0, &from, &fromlen) == SOCKET_ERROR && WSAGetLastError() == WSAEFAULT);

    /* an unknown option */
    T(setsockopt(a, SOL_SOCKET, 0x7777, (const char *)&one, sizeof one) == SOCKET_ERROR);
    T(WSAGetLastError() == WSAENOPROTOOPT);

    T(closesocket(a) == 0 && closesocket(b) == 0);
    T(closesocket(a) == SOCKET_ERROR && WSAGetLastError() == WSAENOTSOCK);
    T(sendto(a, "x", 1, 0, &to, sizeof to) == SOCKET_ERROR && WSAGetLastError() == WSAENOTSOCK);
    T(socket(99, SOCK_DGRAM, 0) == INVALID_SOCKET && WSAGetLastError() == WSAEAFNOSUPPORT);
    /* a SOCKET is a kernel handle: CloseHandle closes it too */
    a = bound(SOCK_DGRAM, &pa);
    T(a != INVALID_SOCKET && CloseHandle((HANDLE)a));
    T(closesocket(a) == SOCKET_ERROR && WSAGetLastError() == WSAENOTSOCK);
    return 0;
}

/* ---- select's own errors ---------------------------------------------------------- */

int net_select(void)
{
    fd_set r;
    struct timeval tv;
    tv.sec = 0;
    tv.usec = 0;
    r.count = 0;
    T(select(0, &r, 0, 0, &tv) == SOCKET_ERROR && WSAGetLastError() == WSAEINVAL);
    T(select(0, 0, 0, 0, &tv) == SOCKET_ERROR && WSAGetLastError() == WSAEINVAL);
    r.count = 1;
    r.socks[0] = 12345;
    T(select(0, &r, 0, 0, &tv) == SOCKET_ERROR && WSAGetLastError() == WSAENOTSOCK);
    r.count = 2;
    r.socks[0] = 1;
    r.socks[1] = 2;
    T(__WSAFDIsSet(2, &r) && !__WSAFDIsSet(3, &r));
    return 0;
}

/* ---- TCP ---------------------------------------------------------------------------- */

int net_tcp(void)
{
    unsigned short pl;
    SOCKET l = bound(SOCK_STREAM, &pl), c, s;
    struct sockaddr_in to, peer, name;
    char buf[64];
    int len, v, one = 1;
    unsigned long arg = 1;
    fd_set w;
    struct timeval tv;
    struct linger lg;

    T(l != INVALID_SOCKET);
    T(listen(l, 4) == 0);
    c = socket(AF_INET, SOCK_STREAM, 0);
    T(c != INVALID_SOCKET);
    T(ioctlsocket(c, FIONBIO, &arg) == 0);
    loopback(&to, pl);
    /* a non-blocking connect is "would block" on Windows, then writable */
    if (connect(c, &to, sizeof to) != 0) T(WSAGetLastError() == WSAEWOULDBLOCK);
    w.count = 1;
    w.socks[0] = c;
    tv.sec = 5;
    tv.usec = 0;
    T(select(0, 0, &w, 0, &tv) == 1 && w.count == 1 && w.socks[0] == c);
    len = sizeof peer;
    s = accept(l, &peer, &len);
    T(s != INVALID_SOCKET && len == 16 && peer.addr == LOOPBACK);
    len = sizeof name;
    T(getsockname(c, &name, &len) == 0 && name.port == peer.port);
    len = sizeof name;
    T(getpeername(s, &name, &len) == 0 && name.port == peer.port);
    len = 4;
    T(getpeername(s, &name, &len) == SOCKET_ERROR && WSAGetLastError() == WSAEFAULT);

    T(setsockopt(c, IPPROTO_TCP, TCP_NODELAY, (const char *)&one, sizeof one) == 0);
    T(send(c, "ping", 4, 0) == 4);
    T(wait_read(s, 2000));
    T(recv(s, buf, sizeof buf, 0) == 4 && same(buf, "ping", 4));
    T(send(s, "pong!", 5, 0) == 5);
    T(wait_read(c, 2000));
    T(recv(c, buf, 2, 2 /* MSG_PEEK */) == 2 && same(buf, "po", 2));
    T(recv(c, buf, sizeof buf, 0) == 5 && same(buf, "pong!", 5));

    /* options with Windows' own layouts */
    lg.onoff = 1;
    lg.secs = 7;
    T(setsockopt(s, SOL_SOCKET, SO_LINGER, (const char *)&lg, sizeof lg) == 0);
    lg.onoff = lg.secs = 0;
    len = sizeof lg;
    T(getsockopt(s, SOL_SOCKET, SO_LINGER, (char *)&lg, &len) == 0 && lg.onoff == 1 && lg.secs == 7 && len == 4);
    v = 1500;
    T(setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, (const char *)&v, sizeof v) == 0);
    v = 0;
    len = sizeof v;
    T(getsockopt(s, SOL_SOCKET, SO_RCVTIMEO, (char *)&v, &len) == 0 && v == 1500);
    len = sizeof v;
    T(getsockopt(s, SOL_SOCKET, SO_REUSEADDR, (char *)&v, &len) == 0 && v == 0);
    T(setsockopt(s, SOL_SOCKET, SO_REUSEADDR, (const char *)&one, sizeof one) == 0);
    len = sizeof v;
    T(getsockopt(s, SOL_SOCKET, SO_REUSEADDR, (char *)&v, &len) == 0 && v == 1);
    len = 2;
    T(getsockopt(s, SOL_SOCKET, SO_TYPE, (char *)&v, &len) == SOCKET_ERROR && WSAGetLastError() == WSAEFAULT);
    len = sizeof v;
    T(getsockopt(s, SOL_SOCKET, SO_TYPE, (char *)&v, &len) == 0 && v == SOCK_STREAM);

    /* the client stops sending: the server reads the end */
    T(shutdown(c, 1) == 0);
    T(wait_read(s, 2000));
    T(recv(s, buf, sizeof buf, 0) == 0);
    T(send(c, "x", 1, 0) == SOCKET_ERROR);

    T(closesocket(s) == 0 && closesocket(c) == 0 && closesocket(l) == 0);
    return 0;
}

/* A non-blocking connect to a port nobody listens on: the except set
 * reports it and SO_ERROR says why. */
int net_refused(void)
{
    unsigned short port;
    SOCKET dead = bound(SOCK_STREAM, &port), c;
    struct sockaddr_in to;
    unsigned long arg = 1;
    fd_set w, e;
    struct timeval tv;
    int v = 0, len = sizeof v;
    T(dead != INVALID_SOCKET && closesocket(dead) == 0);
    c = socket(AF_INET, SOCK_STREAM, 0);
    T(c != INVALID_SOCKET && ioctlsocket(c, FIONBIO, &arg) == 0);
    loopback(&to, port);
    if (connect(c, &to, sizeof to) != 0) {
        T(WSAGetLastError() == WSAEWOULDBLOCK || WSAGetLastError() == WSAECONNREFUSED);
        if (WSAGetLastError() == WSAEWOULDBLOCK) {
            w.count = e.count = 1;
            w.socks[0] = e.socks[0] = c;
            tv.sec = 10;
            tv.usec = 0;
            T(select(0, 0, &w, &e, &tv) == 1);
            T(w.count == 0 && e.count == 1 && e.socks[0] == c);
            T(getsockopt(c, SOL_SOCKET, SO_ERROR, (char *)&v, &len) == 0 && v == WSAECONNREFUSED);
        }
    } else {
        return __LINE__;
    }
    T(closesocket(c) == 0);
    return 0;
}

/* ---- names ----------------------------------------------------------------------------- */

int net_names(void)
{
    char name[256], tiny[1];
    struct hostent *h;
    T(gethostname(name, sizeof name) == 0 && name[0]);
    T(gethostname(tiny, sizeof tiny) == SOCKET_ERROR && WSAGetLastError() == WSAEFAULT);
    h = gethostbyname("127.0.0.1");
    T(h && h->addrtype == AF_INET && h->length == 4 && h->addr_list[0]);
    T(*(unsigned int *)h->addr_list[0] == LOOPBACK && h->aliases && !h->aliases[0]);
    h = gethostbyname("localhost");
    T(h && h->addrtype == AF_INET && h->addr_list[0] && h->name && h->name[0]);
    T(*(unsigned int *)h->addr_list[0] == LOOPBACK);
    h = gethostbyname("no-such-host.invalid");
    T(!h && WSAGetLastError() >= 11001 && WSAGetLastError() <= 11004);
    return 0;
}

/* ---- wsock32 by ordinal, and its own option numbers --------------------------------- */

typedef int (__stdcall *setsockopt_fn)(SOCKET, int, int, const char *, int);
typedef unsigned short (__stdcall *htons_fn)(unsigned short);

int net_wsock32(void)
{
    HANDLE m = LoadLibraryA("wsock32.dll");
    setsockopt_fn so;
    htons_fn hs;
    unsigned short port;
    SOCKET s;
    int v = 33, len = sizeof v;
    T(m);
    so = (setsockopt_fn)(void (*)(void))GetProcAddress(m, (const char *)21);
    hs = (htons_fn)(void (*)(void))GetProcAddress(m, (const char *)9);
    T(so && hs && hs(0x0102) == 0x0201);
    T(GetProcAddress(m, "htons") != 0);
    /* wsock32 numbers three functions differently from ws2_32 */
    {
        typedef unsigned long (__stdcall *inet_addr_fn)(const char *);
        HANDLE m2 = LoadLibraryA("ws2_32.dll");
        inet_addr_fn ia1 = (inet_addr_fn)(void (*)(void))GetProcAddress(m, (const char *)10);
        inet_addr_fn ia2 = (inet_addr_fn)(void (*)(void))GetProcAddress(m2, (const char *)11);
        T(m2 && ia1 && ia2 && ia1("1.2.3.4") == 0x04030201 && ia2("1.2.3.4") == 0x04030201);
    }
    s = bound(SOCK_DGRAM, &port);
    T(s != INVALID_SOCKET);
    /* IP_TTL is 7 in winsock.h and 4 in winsock2.h: both are the TTL */
    T(so(s, 0, IP_TTL_WS1, (const char *)&v, sizeof v) == 0);
    v = 0;
    T(getsockopt(s, 0, IP_TTL_WS2, (char *)&v, &len) == 0 && v == 33);
    T(closesocket(s) == 0);
    return 0;
}

/* ---- a blocking recv lets the other guest threads run ------------------------------ */

static SOCKET th_sock;
static volatile int th_got;
static char th_buf[16];

static DWORD __stdcall receiver(void *arg)
{
    (void)arg;
    th_got = recv(th_sock, th_buf, sizeof th_buf, 0);
    return 0;
}

int net_thread(void)
{
    unsigned short pa, pb;
    SOCKET a = bound(SOCK_DGRAM, &pa);
    struct sockaddr_in to;
    HANDLE t;
    th_sock = bound(SOCK_DGRAM, &pb);
    T(a != INVALID_SOCKET && th_sock != INVALID_SOCKET);
    th_got = -2;
    t = CreateThread(0, 0, receiver, 0, 0, 0);
    T(t);
    Sleep(50);                       /* the receiver is waiting in recv */
    loopback(&to, pb);
    T(sendto(a, "wake", 4, 0, &to, sizeof to) == 4);
    T(WaitForSingleObject(t, 5000) == 0);
    CloseHandle(t);
    T(th_got == 4 && same(th_buf, "wake", 4));
    T(closesocket(a) == 0 && closesocket(th_sock) == 0);
    return 0;
}

/* for a host override of one function (no WSAStartup needed) */
int net_htons(void) { return htons(0x0102); }

int __stdcall DllMain(void *inst, unsigned long reason, void *reserved)
{
    (void)inst; (void)reason; (void)reserved;
    return 1;
}
