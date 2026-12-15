/*
 * msvcrt stdio: descriptors (_open, _read, ...), FILE streams (fopen,
 * fread, ...) in text or binary mode, the printf and scanf families, and
 * file-system calls (remove, _stat, _findfirst, ...). All paths go through
 * the sandbox in win32.c.
 *
 * A FILE lives in guest memory with msvcrt's 32-byte layout, because old
 * headers read _flag and _file directly (feof, ferror and fileno are
 * macros there). bridge32 keeps no buffer in it: _cnt stays 0, so the
 * getc/putc macros of non-DLL builds call _filbuf/_flsbuf every time.
 *
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2026 isnotnullable
 */
#include "win32.h"

#include <ctype.h>
#include <errno.h>
#include <stdlib.h>
#include <sys/stat.h>

#ifdef _WIN32
#  include <direct.h>
#  include <io.h>
#  define x_mkdir(p) _mkdir(p)
#  define x_rmdir(p) _rmdir(p)
#  define x_seek(f, o, w) _fseeki64((f), (o), (w))
#  define x_tell(f) _ftelli64(f)
#else
#  include <unistd.h>
#  define x_mkdir(p) mkdir((p), 0777)
#  define x_rmdir(p) rmdir(p)
#  define x_seek(f, o, w) fseeko((f), (off_t)(o), (w))
#  define x_tell(f) ((int64_t)ftello(f))
#endif

#define FN(name) static void name(b32_process *p, void *u, const b32_val *a, b32_val *r)
#define USE b32_win32 *w = (b32_win32 *)u; (void)p; (void)a; (void)r; (void)w

double w32_strtod(const char *s, const char **end);
typedef struct w32_find w32_find;
w32_find *w32_find_open(b32_win32 *w, const char *pattern);
int w32_find_next(w32_find *f, const char **name, uint32_t *attr, uint64_t *size, int64_t *mtime);
void w32_find_free(w32_find *f);

enum { E_NOENT = 2, E_BADF = 9, E_ACCES = 13, E_EXIST = 17, E_INVAL = 22, E_MFILE = 24 };

/* FILE._flag bits */
enum { IOREAD = 0x1, IOWRT = 0x2, IONBF = 0x4, IOEOF = 0x10, IOERR = 0x20, IORW = 0x80 };

/* ---- descriptors ------------------------------------------------------------------ */

static w32_fd *fd_get(b32_win32 *w, int fd)
{
    if (fd < 0 || fd >= W32_MAX_FDS || !w->fds[fd].file) return NULL;
    return &w->fds[fd];
}

static int fd_new(b32_win32 *w, w32_file *f, int text)
{
    int i;
    for (i = 3; i < W32_MAX_FDS; i++) {
        if (!w->fds[i].file) {
            memset(&w->fds[i], 0, sizeof w->fds[i]);
            w->fds[i].file = f;
            w->fds[i].text = text;
            w->fds[i].ungot = -1;
            return i;
        }
    }
    return -1;
}

static void fd_close(b32_win32 *w, int fd)
{
    w32_fd *d = fd_get(w, fd);
    if (!d) return;
    if (fd >= 3) w32_file_release(d->file);
    memset(d, 0, sizeof *d);
    d->ungot = -1;
    if (fd < 3) { d->file = &w->std_files[fd]; d->text = 1; }
}

static int raw_getc(w32_fd *d)
{
    unsigned char c;
    if (d->ungot >= 0) { int v = d->ungot; d->ungot = -1; return v; }
    if (w32_file_read(d->file, &c, 1) != 1) return -1;
    return c;
}

/* One byte, with text-mode translation (\r\n -> \n, ^Z ends the file). */
static int fd_getc(w32_fd *d)
{
    int c;
    if (d->eof) return -1;
    c = raw_getc(d);
    if (c < 0) { d->eof = 1; return -1; }
    if (!d->text) return c;
    if (c == 0x1A) { d->eof = 1; return -1; }
    if (c == '\r') {
        int c2 = raw_getc(d);
        if (c2 == '\n') return '\n';
        if (c2 >= 0) d->ungot = c2;
    }
    return c;
}

static size_t fd_read(w32_fd *d, uint8_t *buf, size_t n)
{
    size_t got = 0;
    if (!d->text && d->ungot < 0) {
        got = d->eof ? 0 : w32_file_read(d->file, buf, n);
        if (got < n) d->eof = 1;
        return got;
    }
    while (got < n) {
        int c = fd_getc(d);
        if (c < 0) break;
        buf[got++] = (uint8_t)c;
    }
    return got;
}

static size_t fd_write(b32_win32 *w, w32_fd *d, const uint8_t *buf, size_t n)
{
    size_t i, start = 0;
    if (d->ungot >= 0 && d->file->f) { x_seek(d->file->f, -1, SEEK_CUR); d->ungot = -1; }
    if (!d->text) return w32_file_write(w, d->file, buf, n);
    for (i = 0; i < n; i++) {
        if (buf[i] == '\n') {
            if (i > start && w32_file_write(w, d->file, buf + start, i - start) != i - start) return start;
            if (w32_file_write(w, d->file, "\r\n", 2) != 2) return i;
            start = i + 1;
        }
    }
    if (n > start && w32_file_write(w, d->file, buf + start, n - start) != n - start) return start;
    return n;
}

static int64_t fd_seek(w32_fd *d, int64_t off, int whence)
{
    FILE *f = d->file->f;
    if (!f) return -1;
    if (whence == SEEK_CUR && d->ungot >= 0) off -= 1;
    d->ungot = -1;
    if (x_seek(f, off, whence) != 0) return -1;
    d->eof = 0;
    return x_tell(f);
}

static int64_t fd_tell(w32_fd *d)
{
    int64_t t;
    if (!d->file->f) return -1;
    t = x_tell(d->file->f);
    return d->ungot >= 0 ? t - 1 : t;
}

/* ---- opening -------------------------------------------------------------------------- */

static int open_path(b32_win32 *w, const char *guest, int oflag)
{
    char host[1300];
    struct stat st;
    int acc = oflag & 3, exists, text, fd;
    int writing = acc != 0 || (oflag & 0x300);
    const char *mode;
    w32_file *f;
    if (!w32_map_path(w, guest, host, sizeof host, writing)) { w32_set_errno(w, E_ACCES); return -1; }
    exists = stat(host, &st) == 0;
    if (exists && W32_ISDIR(st.st_mode)) { w32_set_errno(w, E_ACCES); return -1; }
    if ((oflag & 0x500) == 0x500 && exists) { w32_set_errno(w, E_EXIST); return -1; }
    if (!exists && !(oflag & 0x100)) { w32_set_errno(w, E_NOENT); return -1; }
    if (acc == 0 && !(oflag & 0x300)) mode = "rb";
    else if ((oflag & 0x200) || !exists) mode = "w+b";
    else mode = "r+b";
    f = w32_file_open(w, host, mode);
    if (!f) { w32_set_errno(w, errno == ENOENT ? E_NOENT : E_ACCES); return -1; }
    f->append = (oflag & 8) != 0;
    text = (oflag & 0x8000) ? 0 : (oflag & 0x4000) ? 1 : !(w32_rd32(w, w->fmode) & 0x8000);
    fd = fd_new(w, f, text);
    if (fd < 0) { w32_file_release(f); w32_set_errno(w, E_MFILE); }
    return fd;
}

/* _open(path, oflag, ...) */
FN(s_open) { const char *s; USE; r->i = -1; s = w32_str(w, a[0].p); if (s) r->i = open_path(w, s, a[1].i); }
FN(s_wopen) { char b[600]; USE; r->i = -1; if (w32_wstr(w, a[0].p, b, sizeof b)) r->i = open_path(w, b, a[1].i); }
FN(s_close)
{
    USE;
    if (!fd_get(w, a[0].i)) { w32_set_errno(w, E_BADF); r->i = -1; return; }
    fd_close(w, a[0].i);
    r->i = 0;
}
FN(s_read)
{
    w32_fd *d;
    uint8_t *q;
    USE;
    d = fd_get(w, a[0].i);
    if (!d) { w32_set_errno(w, E_BADF); r->i = -1; return; }
    q = w32_wr(w, a[1].p, a[2].u);
    if (!q) return;
    r->i = (int32_t)fd_read(d, q, a[2].u);
}
FN(s_write)
{
    w32_fd *d;
    uint8_t *q;
    USE;
    d = fd_get(w, a[0].i);
    if (!d) { w32_set_errno(w, E_BADF); r->i = -1; return; }
    q = w32_rd(w, a[1].p, a[2].u);
    if (!q) return;
    r->i = (int32_t)fd_write(w, d, q, a[2].u);
}
FN(s_lseek)
{
    w32_fd *d;
    int64_t pos;
    USE;
    r->i = -1;
    d = fd_get(w, a[0].i);
    if (!d) { w32_set_errno(w, E_BADF); return; }
    pos = fd_seek(d, a[1].i, a[2].i);
    if (pos < 0 || pos > 0x7FFFFFFF) { w32_set_errno(w, E_INVAL); return; }
    r->i = (int32_t)pos;
}
FN(s_lseeki64)
{
    w32_fd *d;
    USE;
    r->l = -1;
    d = fd_get(w, a[0].i);
    if (!d) { w32_set_errno(w, E_BADF); return; }
    r->l = fd_seek(d, a[1].l, a[2].i);
    if (r->l < 0) { w32_set_errno(w, E_INVAL); r->l = -1; }
}
FN(s_tell) { w32_fd *d; USE; d = fd_get(w, a[0].i); r->i = d ? (int32_t)fd_tell(d) : -1; }
FN(s_filelength)
{
    w32_fd *d;
    int64_t cur, end;
    USE;
    r->i = -1;
    d = fd_get(w, a[0].i);
    if (!d || !d->file->f) { w32_set_errno(w, E_BADF); return; }
    cur = x_tell(d->file->f);
    x_seek(d->file->f, 0, SEEK_END);
    end = x_tell(d->file->f);
    x_seek(d->file->f, cur, SEEK_SET);
    r->i = (int32_t)end;
}
FN(s_eof)
{
    w32_fd *d;
    int c;
    USE;
    d = fd_get(w, a[0].i);
    if (!d) { r->i = -1; return; }
    if (d->eof) { r->i = 1; return; }
    c = raw_getc(d);
    if (c < 0) r->i = 1;
    else d->ungot = c;
}
FN(s_setmode)
{
    w32_fd *d;
    USE;
    d = fd_get(w, a[0].i);
    if (!d) { w32_set_errno(w, E_BADF); r->i = -1; return; }
    r->i = d->text ? 0x4000 : 0x8000;
    d->text = (a[1].i & 0x8000) == 0;
}
FN(s_isatty) { USE; r->i = 0; }
FN(s_commit) { w32_fd *d; USE; d = fd_get(w, a[0].i); if (d && d->file->f) fflush(d->file->f); r->i = d ? 0 : -1; }

/* ---- streams ----------------------------------------------------------------------------- */

static void set_flag(b32_win32 *w, uint32_t fp, uint32_t set, uint32_t clr)
{
    uint32_t f = w32_rd32(w, fp + 12);
    w32_wr32(w, fp + 12, (f & ~clr) | set);
}

/* The descriptor behind a guest FILE*, or NULL (errno EBADF) */
static w32_fd *stream_fd(b32_win32 *w, uint32_t fp, int *fdout)
{
    w32_stream *s;
    int fd = -1;
    if (fp >= w->iob && fp < w->iob + 3 * W32_FILE_SIZE && !((fp - w->iob) % W32_FILE_SIZE)) fd = (int)((fp - w->iob) / W32_FILE_SIZE);
    else for (s = w->streams; s; s = s->next) if (s->guest == fp) { fd = s->fd; break; }
    if (fd < 0 || !fd_get(w, fd)) { w32_set_errno(w, E_BADF); return NULL; }
    if (fdout) *fdout = fd;
    return &w->fds[fd];
}

static void sync_flags(b32_win32 *w, uint32_t fp, w32_fd *d)
{
    set_flag(w, fp, (d->eof ? IOEOF : 0) | (d->err ? IOERR : 0), IOEOF | IOERR);
}

static uint32_t stream_new(b32_win32 *w, int fd, uint32_t flag)
{
    uint32_t fp = b32_heap_alloc(w->p, W32_FILE_SIZE, 0, 1);
    w32_stream *s;
    if (!fp) return 0;
    s = (w32_stream *)calloc(1, sizeof *s);
    if (!s) { b32_heap_free(w->p, fp); return 0; }
    s->guest = fp;
    s->fd = fd;
    s->next = w->streams;
    w->streams = s;
    w32_wr32(w, fp + 12, flag);
    w32_wr32(w, fp + 16, (uint32_t)fd);
    return fp;
}

/* Parses an fopen mode into _open flags. 0 for a bad mode. */
static int mode_flags(const char *m, uint32_t *flag)
{
    int o;
    switch (*m++) {
    case 'r': o = 0; *flag = IOREAD; break;
    case 'w': o = 1 | 0x100 | 0x200; *flag = IOWRT; break;
    case 'a': o = 1 | 0x100 | 8; *flag = IOWRT; break;
    default: return -1;
    }
    for (; *m; m++) {
        if (*m == '+') { o = (o & ~3) | 2; *flag = IORW; }
        else if (*m == 'b') o |= 0x8000;
        else if (*m == 't') o |= 0x4000;
    }
    return o;
}

static uint32_t fopen_(b32_win32 *w, const char *path, const char *mode)
{
    uint32_t flag, fp;
    int o = mode_flags(mode, &flag), fd;
    if (o < 0) { w32_set_errno(w, E_INVAL); return 0; }
    fd = open_path(w, path, o);
    if (fd < 0) return 0;
    fp = stream_new(w, fd, flag);
    if (!fp) fd_close(w, fd);
    return fp;
}

FN(s_fopen)
{
    const char *path, *mode;
    char m[16];
    USE;
    path = w32_str(w, a[0].p);
    mode = path ? w32_str(w, a[1].p) : NULL;
    if (!mode) return;
    snprintf(m, sizeof m, "%s", mode);
    r->u = fopen_(w, path, m);
}
FN(s_wfopen)
{
    char path[600], mode[16];
    USE;
    if (!w32_wstr(w, a[0].p, path, sizeof path) || !w32_wstr(w, a[1].p, mode, sizeof mode)) return;
    r->u = fopen_(w, path, mode);
}
FN(s_fdopen)
{
    const char *mode;
    uint32_t flag;
    USE;
    mode = w32_str(w, a[1].p);
    if (!mode || !fd_get(w, a[0].i) || mode_flags(mode, &flag) < 0) { w32_set_errno(w, E_INVAL); return; }
    r->u = stream_new(w, a[0].i, flag);
}

FN(s_fclose)
{
    w32_stream **pp, *s;
    int fd;
    USE;
    r->i = -1;
    if (!stream_fd(w, a[0].p, &fd)) return;
    if (fd < 3) { r->i = 0; return; }        /* the standard streams stay */
    fd_close(w, fd);
    for (pp = &w->streams; (s = *pp) != NULL; pp = &s->next) {
        if (s->guest == a[0].p) {
            *pp = s->next;
            free(s);
            b32_heap_free(p, a[0].p);
            break;
        }
    }
    r->i = 0;
}

/* fread(buf, size, count, fp) */
FN(s_fread)
{
    w32_fd *d;
    uint64_t total;
    uint8_t *q;
    size_t got;
    USE;
    d = stream_fd(w, a[3].p, NULL);
    total = (uint64_t)a[1].u * a[2].u;
    if (!d || !total) return;
    if (total > 0x7FFFFFFF) total = 0x7FFFFFFF;
    q = w32_wr(w, a[0].p, (uint32_t)total);
    if (!q) return;
    got = fd_read(d, q, (size_t)total);
    sync_flags(w, a[3].p, d);
    r->u = (uint32_t)(got / a[1].u);
}

FN(s_fwrite)
{
    w32_fd *d;
    uint64_t total;
    uint8_t *q;
    size_t put;
    USE;
    d = stream_fd(w, a[3].p, NULL);
    total = (uint64_t)a[1].u * a[2].u;
    if (!d || !total) return;
    if (total > 0x7FFFFFFF) total = 0x7FFFFFFF;
    q = w32_rd(w, a[0].p, (uint32_t)total);
    if (!q) return;
    put = fd_write(w, d, q, (size_t)total);
    if (put < total) { d->err = 1; sync_flags(w, a[3].p, d); }
    r->u = (uint32_t)(put / a[1].u);
}

static int stream_getc(b32_win32 *w, uint32_t fp)
{
    w32_fd *d = stream_fd(w, fp, NULL);
    int c;
    if (!d) return -1;
    c = fd_getc(d);
    if (c < 0) sync_flags(w, fp, d);
    return c;
}

static int stream_putc(b32_win32 *w, uint32_t fp, int c)
{
    w32_fd *d = stream_fd(w, fp, NULL);
    uint8_t b = (uint8_t)c;
    if (!d) return -1;
    if (fd_write(w, d, &b, 1) != 1) { d->err = 1; sync_flags(w, fp, d); return -1; }
    return b;
}

FN(s_fgetc) { USE; r->i = stream_getc(w, a[0].p); }
FN(s_getchar) { USE; r->i = stream_getc(w, w->iob); }
FN(s_fputc) { USE; r->i = stream_putc(w, a[1].p, a[0].i); }
FN(s_putchar) { USE; r->i = stream_putc(w, w->iob + W32_FILE_SIZE, a[0].i); }
/* _filbuf(fp): the next byte; _flsbuf(c, fp): writes c */
FN(s_filbuf) { USE; r->i = stream_getc(w, a[0].p); }
FN(s_flsbuf) { USE; r->i = stream_putc(w, a[1].p, a[0].i); }
FN(s_ungetc)
{
    w32_fd *d;
    USE;
    r->i = -1;
    d = stream_fd(w, a[1].p, NULL);
    if (!d || a[0].i < 0 || d->ungot >= 0) return;
    d->ungot = a[0].i & 0xFF;
    d->eof = 0;
    if (d->text && d->ungot == '\n') d->ungot = '\n';
    sync_flags(w, a[1].p, d);
    r->i = a[0].i & 0xFF;
}

/* fgets(buf, n, fp) */
FN(s_fgets)
{
    w32_fd *d;
    uint8_t *q;
    int i = 0;
    USE;
    d = stream_fd(w, a[2].p, NULL);
    if (!d || a[1].i <= 0) return;
    q = w32_wr(w, a[0].p, (uint32_t)a[1].i);
    if (!q) return;
    while (i < a[1].i - 1) {
        int c = fd_getc(d);
        if (c < 0) break;
        q[i++] = (uint8_t)c;
        if (c == '\n') break;
    }
    q[i] = 0;
    sync_flags(w, a[2].p, d);
    r->u = i ? a[0].p : 0;
}
static int puts_(b32_win32 *w, uint32_t fp, uint32_t s, int nl)
{
    long n = w32_strlen(w, s, 0);
    w32_fd *d = stream_fd(w, fp, NULL);
    if (n < 0 || !d) return -1;
    if (fd_write(w, d, w->p->mem->base + s, (size_t)n) != (size_t)n) return -1;
    if (nl && fd_write(w, d, (const uint8_t *)"\n", 1) != 1) return -1;
    return 0;
}
FN(s_fputs) { USE; r->i = puts_(w, a[1].p, a[0].p, 0); }
FN(s_puts) { USE; r->i = puts_(w, w->iob + W32_FILE_SIZE, a[0].p, 1); }

FN(s_fseek)
{
    w32_fd *d;
    USE;
    d = stream_fd(w, a[0].p, NULL);
    if (!d || fd_seek(d, a[1].i, a[2].i) < 0) { r->i = -1; return; }
    sync_flags(w, a[0].p, d);
    r->i = 0;
}
FN(s_fseeki64)
{
    w32_fd *d;
    USE;
    d = stream_fd(w, a[0].p, NULL);
    if (!d || fd_seek(d, a[1].l, a[2].i) < 0) { r->i = -1; return; }
    sync_flags(w, a[0].p, d);
    r->i = 0;
}
FN(s_ftell) { w32_fd *d; USE; d = stream_fd(w, a[0].p, NULL); r->i = d ? (int32_t)fd_tell(d) : -1; }
FN(s_ftelli64) { w32_fd *d; USE; d = stream_fd(w, a[0].p, NULL); r->l = d ? fd_tell(d) : -1; }
FN(s_rewind) { w32_fd *d; USE; d = stream_fd(w, a[0].p, NULL); if (d) { fd_seek(d, 0, SEEK_SET); d->err = 0; sync_flags(w, a[0].p, d); } }
FN(s_fgetpos)
{
    w32_fd *d;
    int64_t t;
    uint8_t *q;
    USE;
    d = stream_fd(w, a[0].p, NULL);
    if (!d) { r->i = -1; return; }
    t = fd_tell(d);
    q = w32_wr(w, a[1].p, 8);
    if (q) memcpy(q, &t, 8);
}
FN(s_fsetpos)
{
    w32_fd *d;
    int64_t t = 0;
    uint8_t *q;
    USE;
    d = stream_fd(w, a[0].p, NULL);
    q = w32_rd(w, a[1].p, 8);
    if (!d || !q) { r->i = -1; return; }
    memcpy(&t, q, 8);
    r->i = fd_seek(d, t, SEEK_SET) < 0 ? -1 : 0;
    sync_flags(w, a[0].p, d);
}
FN(s_feof) { w32_fd *d; USE; d = stream_fd(w, a[0].p, NULL); r->i = d && d->eof ? IOEOF : 0; }
FN(s_ferror) { w32_fd *d; USE; d = stream_fd(w, a[0].p, NULL); r->i = d && d->err ? IOERR : 0; }
FN(s_clearerr) { w32_fd *d; USE; d = stream_fd(w, a[0].p, NULL); if (d) { d->eof = d->err = 0; sync_flags(w, a[0].p, d); } }
FN(s_fflush)
{
    USE;
    if (a[0].p) {
        w32_fd *d = stream_fd(w, a[0].p, NULL);
        if (!d) { r->i = -1; return; }
        if (d->file->f) fflush(d->file->f);
    }
    r->i = 0;
}
FN(s_fileno) { int fd; USE; r->i = stream_fd(w, a[0].p, &fd) ? fd : -1; }
FN(s_zero) { USE; r->i = 0; }
FN(s_iob) { USE; r->u = w->iob; }

FN(s_tmpfile)
{
    char name[32];
    int i;
    USE;
    for (i = 0; i < 1000; i++) {
        char host[1300];
        struct stat st;
        snprintf(name, sizeof name, "b32tmp%03d.tmp", i);
        if (!w32_map_path(w, name, host, sizeof host, 1)) return;
        if (stat(host, &st) != 0) { r->u = fopen_(w, name, "w+b"); return; }
    }
}

/* ---- printf ---------------------------------------------------------------------------------- */

/* Formats into a host buffer (malloc'd, caller frees). */
static char *format(b32_win32 *w, uint32_t fmt, uint32_t va, size_t *len)
{
    char small[1024], *buf;
    uint32_t v = va;
    size_t n;
    if (w32_strlen(w, fmt, 0) < 0) return NULL;
    n = b32_vformat(w->p, small, sizeof small, NULL, 0, fmt, &v);
    buf = (char *)malloc(n + 1);
    if (!buf) return NULL;
    if (n < sizeof small) memcpy(buf, small, n + 1);
    else { v = va; b32_vformat(w->p, buf, n + 1, NULL, 0, fmt, &v); }
    *len = n;
    return buf;
}

static int print_to(b32_win32 *w, uint32_t fp, uint32_t fmt, uint32_t va)
{
    size_t n;
    char *s = format(w, fmt, va, &n);
    w32_fd *d;
    int res = -1;
    if (!s) return -1;
    d = stream_fd(w, fp, NULL);
    if (d && fd_write(w, d, (const uint8_t *)s, n) == n) res = (int)n;
    free(s);
    return res;
}

FN(s_printf) { USE; r->i = print_to(w, w->iob + W32_FILE_SIZE, a[0].p, a[1].p); }
FN(s_vprintf) { USE; r->i = print_to(w, w->iob + W32_FILE_SIZE, a[0].p, a[1].p); }
FN(s_fprintf) { USE; r->i = print_to(w, a[0].p, a[1].p, a[2].p); }

/* sprintf(buf, fmt, ...) and vsprintf(buf, fmt, va): no limit */
static void sprint(b32_win32 *w, uint32_t dst, uint32_t fmt, uint32_t va, b32_val *r)
{
    size_t n;
    char *s = format(w, fmt, va, &n);
    uint8_t *q;
    r->i = -1;
    if (!s) return;
    q = w32_wr(w, dst, (uint32_t)n + 1);
    if (q) { memcpy(q, s, n + 1); r->i = (int32_t)n; }
    free(s);
}
FN(s_sprintf) { USE; sprint(w, a[0].p, a[1].p, a[2].p, r); }

/* _snprintf(buf, count, fmt, ...): msvcrt's rules: no terminator when the
 * output fills the buffer exactly, -1 when it does not fit. */
static void snprint(b32_win32 *w, uint32_t dst, uint32_t cnt, uint32_t fmt, uint32_t va, b32_val *r, int c99)
{
    size_t n, k;
    char *s = format(w, fmt, va, &n);
    uint8_t *q;
    r->i = -1;
    if (!s) return;
    k = n < cnt ? n + 1 : cnt;
    if (c99 && cnt && n >= cnt) k = cnt;
    q = k ? w32_wr(w, dst, (uint32_t)k) : NULL;
    if (k && !q) { free(s); return; }
    if (k) memcpy(q, s, n < cnt ? n + 1 : k);
    if (c99) { if (cnt) q[k - 1] = n < cnt ? q[k - 1] : 0; r->i = (int32_t)n; }
    else r->i = n < cnt ? (int32_t)n : n == cnt ? (int32_t)n : -1;
    free(s);
}
FN(s_snprintf) { USE; snprint(w, a[0].p, a[1].u, a[2].p, a[3].p, r, 0); }
FN(s_snprintf_c99) { USE; snprint(w, a[0].p, a[1].u, a[2].p, a[3].p, r, 1); }
FN(s_scprintf) { size_t n; char *s; USE; s = format(w, a[0].p, a[1].p, &n); r->i = s ? (int32_t)n : -1; free(s); }

/* ---- scanf --------------------------------------------------------------------------------------- */

typedef struct {
    b32_win32 *w;
    uint32_t str;      /* string source, or 0 */
    w32_fd *fd;        /* stream source */
    uint32_t pos;      /* characters consumed */
    int peeked;        /* -2 none */
} scan_src;

static int sc_peek(scan_src *s)
{
    if (s->peeked != -2) return s->peeked;
    if (s->str) {
        uint8_t *q = w32_rd(s->w, s->str + s->pos, 1);
        s->peeked = q && *q ? *q : -1;
    } else {
        s->peeked = fd_getc(s->fd);
    }
    return s->peeked;
}

static int sc_get(scan_src *s)
{
    int c = sc_peek(s);
    if (c >= 0) { s->pos++; s->peeked = -2; }
    return c;
}

static void sc_done(scan_src *s)
{
    /* give an unread peeked byte back to the stream */
    if (!s->str && s->peeked >= 0) s->fd->ungot = s->peeked, s->fd->eof = 0;
}

static int store_int(b32_win32 *w, uint32_t at, uint64_t v, int size)
{
    uint8_t *q = w32_wr(w, at, (uint32_t)size);
    if (!q) return 0;
    memcpy(q, &v, (size_t)size);
    return 1;
}

static int scan(b32_win32 *w, scan_src *s, uint32_t fmt, uint32_t va)
{
    const char *f = w32_str(w, fmt);
    int assigned = 0, any_input = 0;
    if (!f) return -1;
    while (*f) {
        int suppress = 0, width = 0, size = 4, c;
        char conv;
        if (isspace((unsigned char)*f)) {
            while (isspace((unsigned char)*f)) f++;
            while ((c = sc_peek(s)) >= 0 && isspace(c)) sc_get(s);
            continue;
        }
        if (*f != '%' || f[1] == '%') {
            if (*f == '%') f++;
            c = sc_peek(s);
            if (c < 0) return any_input || assigned ? assigned : -1;
            if (c != (unsigned char)*f) break;
            sc_get(s);
            f++;
            continue;
        }
        f++;
        if (*f == '*') { suppress = 1; f++; }
        while (isdigit((unsigned char)*f)) width = width * 10 + (*f++ - '0');
        for (;;) {
            if (*f == 'h') { size = 2; f++; }
            else if (*f == 'l') { size = f[1] == 'l' ? (f++, 8) : (size == 8 ? 8 : 5); f++; }  /* 5: long / double */
            else if (*f == 'L') { size = 5; f++; }
            else if (f[0] == 'I' && f[1] == '6' && f[2] == '4') { size = 8; f += 3; }
            else if (f[0] == 'I' && f[1] == '3' && f[2] == '2') { size = 4; f += 3; }
            else break;
        }
        conv = *f++;
        if (!conv) break;
        if (conv != 'c' && conv != '[' && conv != 'n')
            while ((c = sc_peek(s)) >= 0 && isspace(c)) sc_get(s);
        switch (conv) {
        case 'd': case 'i': case 'u': case 'o': case 'x': case 'X': case 'p': {
            char buf[80];
            int n = 0, base = conv == 'o' ? 8 : (conv == 'x' || conv == 'X' || conv == 'p') ? 16 : conv == 'i' ? 0 : 10;
            int lim = width ? width : 79, neg = 0;
            uint64_t v = 0;
            if (lim > 79) lim = 79;
            c = sc_peek(s);
            if (c < 0) return any_input || assigned ? assigned : -1;
            if ((c == '-' || c == '+') && n < lim) { neg = c == '-'; buf[n++] = (char)sc_get(s); }
            if (base == 0 || base == 16) {
                if (sc_peek(s) == '0' && n < lim) {
                    buf[n++] = (char)sc_get(s);
                    c = sc_peek(s);
                    if ((c == 'x' || c == 'X') && n < lim) { buf[n++] = (char)sc_get(s); base = 16; }
                    else if (base == 0) base = 8;
                }
                if (base == 0) base = 10;
            }
            {
                int digits = n && buf[n - 1] == '0';
                while (n < lim) {
                    int d;
                    c = sc_peek(s);
                    if (c < 0) break;
                    d = isdigit(c) ? c - '0' : isalpha(c) ? tolower(c) - 'a' + 10 : 99;
                    if (d >= base) break;
                    v = v * (uint64_t)base + (uint64_t)d;
                    buf[n++] = (char)sc_get(s);
                    digits = 1;
                }
                if (!digits) goto done;
            }
            any_input = 1;
            if (neg) v = (uint64_t)0 - v;
            if (!suppress) {
                uint32_t at = w32_rd32(w, va);
                va += 4;
                if (!store_int(w, at, v, size == 5 ? 4 : size)) return assigned;
                assigned++;
            }
            break;
        }
        case 'e': case 'f': case 'g': case 'E': case 'G': case 'a': {
            char buf[128];
            int n = 0, lim = width ? width : 127, seen_digit = 0;
            const char *end;
            double d;
            if (lim > 127) lim = 127;
            c = sc_peek(s);
            if (c < 0) return any_input || assigned ? assigned : -1;
            if ((c == '-' || c == '+') && n < lim) buf[n++] = (char)sc_get(s);
            while (n < lim && (c = sc_peek(s)) >= 0 && isdigit(c)) { buf[n++] = (char)sc_get(s); seen_digit = 1; }
            if (n < lim && sc_peek(s) == '.') {
                buf[n++] = (char)sc_get(s);
                while (n < lim && (c = sc_peek(s)) >= 0 && isdigit(c)) { buf[n++] = (char)sc_get(s); seen_digit = 1; }
            }
            if (!seen_digit) goto done;
            if (n < lim && ((c = sc_peek(s)) == 'e' || c == 'E')) {
                buf[n++] = (char)sc_get(s);
                if (n < lim && ((c = sc_peek(s)) == '-' || c == '+')) buf[n++] = (char)sc_get(s);
                while (n < lim && (c = sc_peek(s)) >= 0 && isdigit(c)) buf[n++] = (char)sc_get(s);
            }
            buf[n] = 0;
            d = w32_strtod(buf, &end);
            any_input = 1;
            if (!suppress) {
                uint32_t at = w32_rd32(w, va);
                va += 4;
                if (size == 5 || size == 8) { uint8_t *q = w32_wr(w, at, 8); if (!q) return assigned; memcpy(q, &d, 8); }
                else { float fl = (float)d; uint8_t *q = w32_wr(w, at, 4); if (!q) return assigned; memcpy(q, &fl, 4); }
                assigned++;
            }
            break;
        }
        case 's': case 'c': case '[': {
            uint8_t set[256];
            uint32_t at = 0, n = 0, lim = width ? (uint32_t)width : conv == 'c' ? 1u : 0xFFFFFFFFu;
            memset(set, 0, sizeof set);
            if (conv == '[') {
                int neg = 0, i;
                if (*f == '^') { neg = 1; f++; }
                if (*f == ']') { set[(unsigned char)']'] = 1; f++; }
                while (*f && *f != ']') {
                    if (f[1] == '-' && f[2] && f[2] != ']') {
                        for (i = (unsigned char)f[0]; i <= (unsigned char)f[2]; i++) set[i] = 1;
                        f += 3;
                    } else set[(unsigned char)*f++] = 1;
                }
                if (*f == ']') f++;
                if (neg) for (i = 0; i < 256; i++) set[i] = !set[i];
            }
            if (sc_peek(s) < 0) return any_input || assigned ? assigned : -1;
            if (!suppress) { at = w32_rd32(w, va); va += 4; }
            while (n < lim) {
                c = sc_peek(s);
                if (c < 0) break;
                if (conv == 's' && isspace(c)) break;
                if (conv == '[' && !set[c]) break;
                sc_get(s);
                if (!suppress) { uint8_t *q = w32_wr(w, at + n, 1); if (!q) return assigned; *q = (uint8_t)c; }
                n++;
            }
            if (!n || (conv == 'c' && n < lim)) { if (!n) goto done; }
            if (!suppress) {
                if (conv != 'c') { uint8_t *q = w32_wr(w, at + n, 1); if (!q) return assigned; *q = 0; }
                assigned++;
            }
            any_input = 1;
            break;
        }
        case 'n':
            if (!suppress) { uint32_t at = w32_rd32(w, va); va += 4; store_int(w, at, s->pos, size == 2 ? 2 : 4); }
            break;
        default:
            goto done;
        }
    }
done:
    return assigned;
}

FN(s_sscanf)
{
    scan_src s;
    USE;
    s.w = w; s.str = a[0].p; s.fd = NULL; s.pos = 0; s.peeked = -2;
    if (!w32_str(w, a[0].p)) return;
    r->i = scan(w, &s, a[1].p, a[2].p);
}
static int fscan(b32_win32 *w, uint32_t fp, uint32_t fmt, uint32_t va)
{
    scan_src s;
    int n;
    s.w = w; s.str = 0; s.pos = 0; s.peeked = -2;
    s.fd = stream_fd(w, fp, NULL);
    if (!s.fd) return -1;
    n = scan(w, &s, fmt, va);
    sc_done(&s);
    sync_flags(w, fp, s.fd);
    return n;
}
FN(s_fscanf) { USE; r->i = fscan(w, a[0].p, a[1].p, a[2].p); }
FN(s_scanf) { USE; r->i = fscan(w, w->iob, a[0].p, a[1].p); }

/* ---- the file system ------------------------------------------------------------------------------- */

static int host_path(b32_win32 *w, uint32_t guest, char *out, size_t n, int write)
{
    const char *s = w32_str(w, guest);
    if (!s) return 0;
    if (!w32_map_path(w, s, out, n, write)) { w32_set_errno(w, E_ACCES); return 0; }
    return 1;
}
FN(s_remove)
{
    char h[1300];
    USE;
    r->i = -1;
    if (!host_path(w, a[0].p, h, sizeof h, 1)) return;
    if (remove(h) != 0) { w32_set_errno(w, errno == ENOENT ? E_NOENT : E_ACCES); return; }
    r->i = 0;
}
FN(s_rename)
{
    char h1[1300], h2[1300];
    struct stat st;
    USE;
    r->i = -1;
    if (!host_path(w, a[0].p, h1, sizeof h1, 1) || !host_path(w, a[1].p, h2, sizeof h2, 1)) return;
    if (stat(h2, &st) == 0) { w32_set_errno(w, E_ACCES); return; }     /* Windows does not replace */
    if (rename(h1, h2) != 0) { w32_set_errno(w, errno == ENOENT ? E_NOENT : E_ACCES); return; }
    r->i = 0;
}
FN(s_mkdir)
{
    char h[1300];
    USE;
    r->i = -1;
    if (!host_path(w, a[0].p, h, sizeof h, 1)) return;
    if (x_mkdir(h) != 0) { w32_set_errno(w, errno == EEXIST ? E_EXIST : E_NOENT); return; }
    r->i = 0;
}
FN(s_rmdir)
{
    char h[1300];
    USE;
    r->i = -1;
    if (!host_path(w, a[0].p, h, sizeof h, 1)) return;
    if (x_rmdir(h) != 0) { w32_set_errno(w, E_ACCES); return; }
    r->i = 0;
}
FN(s_access)
{
    char h[1300];
    struct stat st;
    USE;
    r->i = -1;
    if (!host_path(w, a[0].p, h, sizeof h, 0)) return;
    if (stat(h, &st) != 0) { w32_set_errno(w, E_NOENT); return; }
    if ((a[1].i & 2) && w->cfg.read_only) { w32_set_errno(w, E_ACCES); return; }
    r->i = 0;
}
FN(s_chdir) { USE; w32_set_errno(w, E_ACCES); r->i = -1; }
FN(s_getcwd)
{
    uint32_t n;
    uint8_t *q;
    USE;
    n = (uint32_t)strlen(w->guest_dir) + 1;
    if (!a[0].p) { r->u = b32_heap_alloc(p, n, 0, 0); if (r->u) b32_mem_write(p->mem, r->u, w->guest_dir, n); return; }
    if ((uint32_t)a[1].i < n) { w32_set_errno(w, 34); return; }
    q = w32_wr(w, a[0].p, n);
    if (q) { memcpy(q, w->guest_dir, n); r->u = a[0].p; }
}

/* struct _stat (msvcrt, 32-bit): dev ino mode nlink uid gid rdev size atime mtime ctime */
static int put_stat(b32_win32 *w, uint32_t at, const struct stat *st)
{
    uint8_t b[36];
    uint32_t v;
    uint16_t m = (uint16_t)((W32_ISDIR(st->st_mode) ? 0x4000 | 0x40 : 0x8000) | 0x100 | 0x80 | 0x24);
    uint8_t *q = w32_wr(w, at, 36);
    if (!q) return 0;
    memset(b, 0, sizeof b);
    v = 2;  memcpy(b, &v, 4);              /* st_dev: drive C */
    memcpy(b + 6, &m, 2);
    b[8] = 1;                               /* st_nlink */
    memcpy(b + 16, &v, 4);                  /* st_rdev */
    v = (uint32_t)st->st_size; memcpy(b + 20, &v, 4);
    v = (uint32_t)st->st_atime; memcpy(b + 24, &v, 4);
    v = (uint32_t)st->st_mtime; memcpy(b + 28, &v, 4);
    v = (uint32_t)st->st_ctime; memcpy(b + 32, &v, 4);
    memcpy(q, b, 36);
    return 1;
}
FN(s_stat)
{
    char h[1300];
    struct stat st;
    USE;
    r->i = -1;
    if (!host_path(w, a[0].p, h, sizeof h, 0)) return;
    if (stat(h, &st) != 0) { w32_set_errno(w, E_NOENT); return; }
    if (put_stat(w, a[1].p, &st)) r->i = 0;
}
FN(s_fstat)
{
    w32_fd *d;
    struct stat st;
    USE;
    r->i = -1;
    d = fd_get(w, a[0].i);
    if (!d) { w32_set_errno(w, E_BADF); return; }
    memset(&st, 0, sizeof st);
    if (d->file->f) {
        fflush(d->file->f);
        if (fstat(
#ifdef _WIN32
            _fileno(d->file->f)
#else
            fileno(d->file->f)
#endif
            , &st) != 0) return;
    } else {
        st.st_mode = 0;
    }
    if (put_stat(w, a[1].p, &st)) r->i = 0;
}

/* _findfirst(pattern, struct _finddata_t *): attrib, 3 times, size, name[260] */
static int fill_finddata(b32_win32 *w, w32_find *f, uint32_t at)
{
    const char *name;
    uint32_t attr, v;
    uint64_t size;
    int64_t mt;
    uint8_t *q;
    if (!w32_find_next(f, &name, &attr, &size, &mt)) return 0;
    q = w32_wr(w, at, 280);
    if (!q) return 0;
    memset(q, 0, 280);
    memcpy(q, &attr, 4);
    v = (uint32_t)mt;
    memcpy(q + 4, &v, 4); memcpy(q + 8, &v, 4); memcpy(q + 12, &v, 4);
    v = (uint32_t)size; memcpy(q + 16, &v, 4);
    snprintf((char *)q + 20, 260, "%s", name);
    return 1;
}
FN(s_findfirst)
{
    const char *pat;
    w32_find *f;
    uint32_t h;
    USE;
    r->i = -1;
    pat = w32_str(w, a[0].p);
    if (!pat) return;
    f = w32_find_open(w, pat);
    if (!f) { w32_set_errno(w, E_NOENT); return; }
    h = w32_handle_new(w, H_FIND);
    if (!h) { w32_find_free(f); w32_set_errno(w, E_MFILE); return; }
    w32_handle_get(w, h, H_FIND)->u.find = f;
    if (!fill_finddata(w, f, a[1].p)) { w32_handle_close(w, h); return; }
    r->i = (int32_t)h;
}
FN(s_findnext)
{
    w32_handle *e;
    USE;
    r->i = -1;
    e = w32_handle_get(w, a[0].u, H_FIND);
    if (!e) { w32_set_errno(w, E_INVAL); return; }
    if (!fill_finddata(w, e->u.find, a[1].p)) { w32_set_errno(w, E_NOENT); return; }
    r->i = 0;
}
FN(s_findclose)
{
    USE;
    if (!w32_handle_get(w, a[0].u, H_FIND)) { r->i = -1; return; }
    w32_handle_close(w, a[0].u);
    r->i = 0;
}

/* ---- set-up ------------------------------------------------------------------------------------------- */

void w32_stdio_destroy(b32_win32 *w)
{
    int i;
    for (i = 3; i < W32_MAX_FDS; i++) if (w->fds[i].file) fd_close(w, i);
    while (w->streams) {
        w32_stream *n = w->streams->next;
        free(w->streams);
        w->streams = n;
    }
}

#define C B32_CDECL
static const w32_export stdio[] = {
    { "_open", "i(pi.)", C, s_open }, { "open", "i(pi.)", C, s_open }, { "_wopen", "i(pi.)", C, s_wopen },
    { "_close", "i(i)", C, s_close }, { "close", "i(i)", C, s_close },
    { "_read", "i(ipu)", C, s_read }, { "read", "i(ipu)", C, s_read },
    { "_write", "i(ipu)", C, s_write }, { "write", "i(ipu)", C, s_write },
    { "_lseek", "i(iii)", C, s_lseek }, { "lseek", "i(iii)", C, s_lseek }, { "_lseeki64", "l(ili)", C, s_lseeki64 },
    { "_tell", "i(i)", C, s_tell }, { "_filelength", "i(i)", C, s_filelength }, { "_eof", "i(i)", C, s_eof },
    { "_setmode", "i(ii)", C, s_setmode }, { "_isatty", "i(i)", C, s_isatty }, { "_commit", "i(i)", C, s_commit },
    { "fopen", "p(pp)", C, s_fopen }, { "_wfopen", "p(pp)", C, s_wfopen }, { "_fdopen", "p(ip)", C, s_fdopen },
    { "fclose", "i(p)", C, s_fclose }, { "fread", "u(puup)", C, s_fread }, { "fwrite", "u(puup)", C, s_fwrite },
    { "fgetc", "i(p)", C, s_fgetc }, { "getc", "i(p)", C, s_fgetc }, { "getchar", "i()", C, s_getchar },
    { "_fgetchar", "i()", C, s_getchar }, { "fputc", "i(ip)", C, s_fputc }, { "putc", "i(ip)", C, s_fputc },
    { "putchar", "i(i)", C, s_putchar }, { "_fputchar", "i(i)", C, s_putchar },
    { "_filbuf", "i(p)", C, s_filbuf }, { "_flsbuf", "i(ip)", C, s_flsbuf }, { "ungetc", "i(ip)", C, s_ungetc },
    { "fgets", "p(pip)", C, s_fgets }, { "fputs", "i(pp)", C, s_fputs }, { "puts", "i(p)", C, s_puts },
    { "fseek", "i(pii)", C, s_fseek }, { "_fseeki64", "i(pli)", C, s_fseeki64 }, { "ftell", "i(p)", C, s_ftell },
    { "_ftelli64", "l(p)", C, s_ftelli64 }, { "rewind", "v(p)", C, s_rewind },
    { "fgetpos", "i(pp)", C, s_fgetpos }, { "fsetpos", "i(pp)", C, s_fsetpos },
    { "feof", "i(p)", C, s_feof }, { "ferror", "i(p)", C, s_ferror }, { "clearerr", "v(p)", C, s_clearerr },
    { "fflush", "i(p)", C, s_fflush }, { "_flushall", "i()", C, s_zero }, { "_fileno", "i(p)", C, s_fileno },
    { "setvbuf", "i(ppiu)", C, s_zero }, { "setbuf", "v(pp)", C, s_zero }, { "tmpfile", "p()", C, s_tmpfile },
    { "__p__iob", "p()", C, s_iob }, { "__iob_func", "p()", C, s_iob },
    { "printf", "i(p.)", C, s_printf }, { "vprintf", "i(pp)", C, s_vprintf },
    { "fprintf", "i(pp.)", C, s_fprintf }, { "vfprintf", "i(ppp)", C, s_fprintf },
    { "sprintf", "i(pp.)", C, s_sprintf }, { "vsprintf", "i(ppp)", C, s_sprintf },
    { "_snprintf", "i(pup.)", C, s_snprintf }, { "_vsnprintf", "i(pupp)", C, s_snprintf },
    { "snprintf", "i(pup.)", C, s_snprintf_c99 }, { "vsnprintf", "i(pupp)", C, s_snprintf_c99 },
    { "_scprintf", "i(p.)", C, s_scprintf }, { "_vscprintf", "i(pp)", C, s_scprintf },
    { "sscanf", "i(pp.)", C, s_sscanf }, { "fscanf", "i(pp.)", C, s_fscanf }, { "scanf", "i(p.)", C, s_scanf },
    { "remove", "i(p)", C, s_remove }, { "_unlink", "i(p)", C, s_remove }, { "unlink", "i(p)", C, s_remove },
    { "rename", "i(pp)", C, s_rename }, { "_mkdir", "i(p)", C, s_mkdir }, { "mkdir", "i(p)", C, s_mkdir },
    { "_rmdir", "i(p)", C, s_rmdir }, { "rmdir", "i(p)", C, s_rmdir },
    { "_access", "i(pi)", C, s_access }, { "access", "i(pi)", C, s_access },
    { "_chdir", "i(p)", C, s_chdir }, { "_getcwd", "p(pi)", C, s_getcwd },
    { "_stat", "i(pp)", C, s_stat }, { "_fstat", "i(ip)", C, s_fstat },
    { "_findfirst", "i(pp)", C, s_findfirst }, { "_findnext", "i(ip)", C, s_findnext }, { "_findclose", "i(i)", C, s_findclose },
};
#undef C

void w32_stdio_register(b32_win32 *w, const char *dll)
{
    if (!w->iob) {
        int i;
        w->iob = b32_heap_alloc(w->p, W32_IOB_COUNT * W32_FILE_SIZE, 0, 1);
        for (i = 0; i < 3; i++) {
            w->fds[i].file = &w->std_files[i];
            w->fds[i].text = 1;
            w->fds[i].ungot = -1;
            w32_wr32(w, w->iob + (uint32_t)i * W32_FILE_SIZE + 12, i == 0 ? IOREAD : i == 1 ? IOWRT : IOWRT | IONBF);
            w32_wr32(w, w->iob + (uint32_t)i * W32_FILE_SIZE + 16, (uint32_t)i);
        }
        for (i = 3; i < W32_MAX_FDS; i++) w->fds[i].ungot = -1;
    }
    w32_register(w, dll, stdio, sizeof stdio / sizeof stdio[0]);
    w32_register_data(w, dll, "_iob", w->iob);
}
