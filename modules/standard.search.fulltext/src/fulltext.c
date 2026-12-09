/*
 * fulltext.c - see fulltext.h
 *
 * FILE LAYOUT (all integers little endian, varints are LEB128)
 *
 *   [0, 256)      header : magic, version, language, generation, next_doc_id,
 *                          directory offset/length, garbage bytes, checksum
 *   ...           segments (immutable) and old directories (garbage until the file is rewritten)
 *   dir_off       directory: segment table + sorted list of deleted doc ids + checksum
 *
 *   segment = [postings][keys][key index][dictionary][sparse dictionary index]
 *     postings   per term: repeated  doc_delta, tf, pos_delta*tf   (key terms: doc_delta only)
 *     keys       docs in blocks of 64: varint(len+1) key bytes   (0 = absent doc)
 *     key index  u64 offset of each 64-doc key block
 *     dictionary terms sorted by 64-bit hash, blocks of 128: hash(delta), df, len<<1|docs_only
 *     sparse     per dictionary block: u64 first hash, u64 block offset, u64 postings offset
 *
 * A commit appends new segments + a new directory, fsyncs, then rewrites the 256 byte header
 * (which points at the new directory) and fsyncs again.  Readers/writers coordinate with ft_flock().
 *
 * Every document also gets a hidden "key term" (hash of its key) in the same inverted index,
 * which is how fulltext_remove() finds the documents of a key without any extra structure.
 */
#ifndef _WIN32
#define _GNU_SOURCE
#define _FILE_OFFSET_BITS 64
#endif
#include "fulltext.h"

#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/types.h>
#include <sys/stat.h>

/* ======================================================================== */
/* Platform layer: POSIX (pthread, flock, pread/pwrite) or Windows (Win32)  */
/* ======================================================================== */
#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <io.h>
#include <process.h>

#ifdef _MSC_VER
typedef SSIZE_T ssize_t;
#endif
#define strcasecmp _stricmp
#define strdup     _strdup
#define LOCK_SH 1
#define LOCK_EX 2
#define LOCK_UN 8

typedef CRITICAL_SECTION ft_mutex_t;
#define ft_mutex_init(m)     InitializeCriticalSection(m)
#define ft_mutex_lock(m)     EnterCriticalSection(m)
#define ft_mutex_unlock(m)   LeaveCriticalSection(m)
#define ft_mutex_destroy(m)  DeleteCriticalSection(m)

static void os_seterr(DWORD e) {
    switch (e) {
    case ERROR_FILE_NOT_FOUND: case ERROR_PATH_NOT_FOUND: errno = ENOENT; break;
    case ERROR_ACCESS_DENIED: case ERROR_SHARING_VIOLATION: case ERROR_LOCK_VIOLATION: errno = EACCES; break;
    case ERROR_FILE_EXISTS: case ERROR_ALREADY_EXISTS: errno = EEXIST; break;
    case ERROR_DISK_FULL: case ERROR_HANDLE_DISK_FULL: errno = ENOSPC; break;
    case ERROR_NOT_ENOUGH_MEMORY: case ERROR_OUTOFMEMORY: errno = ENOMEM; break;
    case ERROR_INVALID_PARAMETER: case ERROR_INVALID_NAME: errno = EINVAL; break;
    default: errno = EIO; break;
    }
}
static HANDLE os_h(int fd) { return (HANDLE)_get_osfhandle(fd); }

static wchar_t *os_wide(const char *s) {   /* UTF-8 (fallback: ANSI) -> UTF-16 */
    UINT cp = CP_UTF8;
    int n = MultiByteToWideChar(cp, MB_ERR_INVALID_CHARS, s, -1, NULL, 0);
    if (n <= 0) { cp = CP_ACP; n = MultiByteToWideChar(cp, 0, s, -1, NULL, 0); }
    if (n <= 0) { errno = EINVAL; return NULL; }
    wchar_t *w = malloc((size_t)n * sizeof *w);
    if (!w) { errno = ENOMEM; return NULL; }
    MultiByteToWideChar(cp, cp == CP_UTF8 ? MB_ERR_INVALID_CHARS : 0, s, -1, w, n);
    return w;
}

/* Opens read/write with full sharing (incl. delete/rename, as POSIX allows). excl: fail if it exists. */
static int os_open(const char *path, int excl) {
    wchar_t *w = os_wide(path);
    if (!w) return -1;
    HANDLE h = CreateFileW(w, GENERIC_READ | GENERIC_WRITE | DELETE,
                           FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL,
                           excl ? CREATE_NEW : OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    free(w);
    if (h == INVALID_HANDLE_VALUE) { os_seterr(GetLastError()); return -1; }
    int fd = _open_osfhandle((intptr_t)h, _O_BINARY | _O_NOINHERIT);
    if (fd < 0) { CloseHandle(h); errno = EMFILE; return -1; }
    return fd;
}
static int os_close(int fd) { return _close(fd); }
static int os_unlink(const char *path) {
    wchar_t *w = os_wide(path);
    if (!w) return -1;
    BOOL ok = DeleteFileW(w);
    free(w);
    if (!ok) { os_seterr(GetLastError()); return -1; }
    return 0;
}
static ssize_t ft_pread(int fd, void *buf, size_t n, uint64_t off) {
    OVERLAPPED ov; DWORD got = 0;
    memset(&ov, 0, sizeof ov);
    ov.Offset = (DWORD)(off & 0xffffffffu); ov.OffsetHigh = (DWORD)(off >> 32);
    if (n > (1u << 30)) n = 1u << 30;
    if (!ReadFile(os_h(fd), buf, (DWORD)n, &got, &ov)) {
        DWORD e = GetLastError();
        if (e == ERROR_HANDLE_EOF) return 0;
        os_seterr(e); return -1;
    }
    return (ssize_t)got;
}
static ssize_t ft_pwrite(int fd, const void *buf, size_t n, uint64_t off) {
    OVERLAPPED ov; DWORD put = 0;
    memset(&ov, 0, sizeof ov);
    ov.Offset = (DWORD)(off & 0xffffffffu); ov.OffsetHigh = (DWORD)(off >> 32);
    if (n > (1u << 30)) n = 1u << 30;
    if (!WriteFile(os_h(fd), buf, (DWORD)n, &put, &ov)) { os_seterr(GetLastError()); return -1; }
    return (ssize_t)put;
}
static int os_fsync(int fd) {
    if (!FlushFileBuffers(os_h(fd))) { os_seterr(GetLastError()); return -1; }
    return 0;
}
static int64_t os_size(int fd) {
    LARGE_INTEGER li;
    if (!GetFileSizeEx(os_h(fd), &li)) { os_seterr(GetLastError()); return -1; }
    return (int64_t)li.QuadPart;
}
/* whole-file advisory-style lock (LockFileEx); blocks until granted */
static int ft_flock(int fd, int op) {
    OVERLAPPED ov; BOOL ok;
    memset(&ov, 0, sizeof ov);
    if (op == LOCK_UN) ok = UnlockFileEx(os_h(fd), 0, MAXDWORD, MAXDWORD, &ov);
    else ok = LockFileEx(os_h(fd), op == LOCK_EX ? LOCKFILE_EXCLUSIVE_LOCK : 0, 0, MAXDWORD, MAXDWORD, &ov);
    if (!ok) { os_seterr(GetLastError()); return -1; }
    return 0;
}
/* is the open file fd still the file that `path` names? */
static int os_same_file(int fd, const char *path) {
    BY_HANDLE_FILE_INFORMATION a, b;
    if (!GetFileInformationByHandle(os_h(fd), &a)) return 0;
    wchar_t *w = os_wide(path);
    if (!w) return 0;
    HANDLE h = CreateFileW(w, FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                           NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    free(w);
    if (h == INVALID_HANDLE_VALUE) return 0;
    int ok = GetFileInformationByHandle(h, &b);
    CloseHandle(h);
    return ok && a.dwVolumeSerialNumber == b.dwVolumeSerialNumber &&
           a.nFileIndexHigh == b.nFileIndexHigh && a.nFileIndexLow == b.nFileIndexLow;
}
static unsigned os_fmode(int fd) { (void)fd; return 0644; }
static void os_chmod(int fd, unsigned mode) { (void)fd; (void)mode; }
static int os_pid(void) { return (int)GetCurrentProcessId(); }

/* Atomically replace `path` by the file open as nfd (named `tmp`), like POSIX rename().
 * Uses POSIX rename semantics (Windows 10 1607+) so that handles other processes and we hold on the
 * old file stay valid.  Returns -1 (errno set) if that is not possible; the caller then keeps the old file. */
typedef struct { DWORD Flags; HANDLE RootDirectory; DWORD FileNameLength; WCHAR FileName[1]; } FT_RENAME_INFO_EX;
static int os_replace(int nfd, const char *tmp, const char *path) {
    (void)tmp;
    wchar_t *w = os_wide(path);
    if (!w) return -1;
    wchar_t full[32768];
    DWORD fl = GetFullPathNameW(w, 32768, full, NULL);
    free(w);
    if (!fl || fl >= 32768) { errno = ENAMETOOLONG; return -1; }
    size_t bytes = (size_t)fl * sizeof(WCHAR);
    FT_RENAME_INFO_EX *ri = calloc(1, sizeof *ri + bytes);
    if (!ri) { errno = ENOMEM; return -1; }
    ri->Flags = 0x1 | 0x2;      /* FILE_RENAME_FLAG_REPLACE_IF_EXISTS | FILE_RENAME_FLAG_POSIX_SEMANTICS */
    ri->FileNameLength = (DWORD)bytes;
    memcpy(ri->FileName, full, bytes);
    BOOL ok = SetFileInformationByHandle(os_h(nfd), (FILE_INFO_BY_HANDLE_CLASS)22 /* FileRenameInfoEx */,
                                         ri, (DWORD)(sizeof *ri + bytes));
    DWORD e = GetLastError();
    free(ri);
    if (!ok) { os_seterr(e); return -1; }
    return 0;
}
/* anonymous temporary file, deleted automatically when closed */
static int os_tmpfd(void) {
    wchar_t dir[MAX_PATH + 1], name[MAX_PATH + 1];
    DWORD n = GetTempPathW(MAX_PATH, dir);
    if (!n || n > MAX_PATH || !GetTempFileNameW(dir, L"fti", 0, name)) { os_seterr(GetLastError()); return -1; }
    HANDLE h = CreateFileW(name, GENERIC_READ | GENERIC_WRITE | DELETE, 0, NULL, CREATE_ALWAYS,
                           FILE_ATTRIBUTE_TEMPORARY | FILE_FLAG_DELETE_ON_CLOSE, NULL);
    if (h == INVALID_HANDLE_VALUE) { os_seterr(GetLastError()); DeleteFileW(name); return -1; }
    int fd = _open_osfhandle((intptr_t)h, _O_BINARY | _O_NOINHERIT);
    if (fd < 0) { CloseHandle(h); errno = EMFILE; return -1; }
    return fd;
}

#else /* ---------------------------- POSIX ---------------------------- */
#include <pthread.h>
#include <sys/file.h>
#include <unistd.h>

#ifndef O_CLOEXEC
#define O_CLOEXEC 0
#endif
typedef pthread_mutex_t ft_mutex_t;
#define ft_mutex_init(m)     pthread_mutex_init(m, NULL)
#define ft_mutex_lock(m)     pthread_mutex_lock(m)
#define ft_mutex_unlock(m)   pthread_mutex_unlock(m)
#define ft_mutex_destroy(m)  pthread_mutex_destroy(m)

#define ft_pread(fd, b, n, off)  pread(fd, b, n, (off_t)(off))
#define ft_pwrite(fd, b, n, off) pwrite(fd, b, n, (off_t)(off))
#define ft_flock(fd, op)         flock(fd, op)
#define os_close(fd)             close(fd)
#define os_unlink(p)             unlink(p)
#define os_fsync(fd)             fsync(fd)
#define os_pid()                 ((int)getpid())

static int os_open(const char *path, int excl) {
    return open(path, O_RDWR | O_CREAT | O_CLOEXEC | (excl ? O_EXCL : 0), 0644);
}
static int64_t os_size(int fd) {
    struct stat st;
    return fstat(fd, &st) < 0 ? -1 : (int64_t)st.st_size;
}
static int os_same_file(int fd, const char *path) {
    struct stat a, b;
    return fstat(fd, &a) == 0 && stat(path, &b) == 0 && a.st_ino == b.st_ino && a.st_dev == b.st_dev;
}
static unsigned os_fmode(int fd) {
    struct stat st;
    return fstat(fd, &st) < 0 ? 0644u : (unsigned)(st.st_mode & 0777);
}
static void os_chmod(int fd, unsigned mode) { if (fchmod(fd, (mode_t)mode) < 0) { /* best effort */ } }
static int os_replace(int nfd, const char *tmp, const char *path) { (void)nfd; return rename(tmp, path); }
static int os_tmpfd(void) {
    FILE *f = tmpfile();
    if (!f) return -1;
    int fd = dup(fileno(f));
    int e = errno;
    fclose(f);
    errno = e;
    return fd;
}
#endif

#define NO_DOC        UINT64_MAX
#define HDR_SIZE      256
#define DICT_BLK      128
#define KEY_BLK       64
#define MAX_KEY       65535
#define MAX_TOK       96
#define MAX_PHRASE    64
#define MERGE_FACTOR  8
#define SEED_WORD     0x1d8e4e27c47d124fULL
#define SEED_KEY      0x9e3779b97f4a7c15ULL
static const uint8_t MAGIC[8] = {'F', 'T', 'X', 'I', 'D', 'X', '1', 0};

/* ======================================================================== */
/* small helpers                                                            */
/* ======================================================================== */

static uint64_t rd64le(const uint8_t *p) { uint64_t v = 0; for (int i = 7; i >= 0; i--) v = (v << 8) | p[i]; return v; }
static void wr64le(uint8_t *p, uint64_t v) { for (int i = 0; i < 8; i++) { p[i] = (uint8_t)v; v >>= 8; } }
static size_t put_vi(uint8_t *p, uint64_t v) {
    size_t n = 0;
    while (v >= 0x80) { p[n++] = (uint8_t)(v | 0x80); v >>= 7; }
    p[n++] = (uint8_t)v;
    return n;
}
static uint64_t fnv64(const void *d, size_t n) {
    const uint8_t *p = d; uint64_t h = 0xcbf29ce484222325ULL;
    for (size_t i = 0; i < n; i++) { h ^= p[i]; h *= 0x100000001b3ULL; }
    return h;
}
static uint64_t mix64(uint64_t x) {
    x ^= x >> 30; x *= 0xbf58476d1ce4e5b9ULL; x ^= x >> 27; x *= 0x94d049bb133111ebULL; x ^= x >> 31; return x;
}
static uint64_t hash_bytes(const void *d, size_t n, uint64_t seed) {
    const uint8_t *p = d; uint64_t h = 0xcbf29ce484222325ULL ^ seed;
    for (size_t i = 0; i < n; i++) { h ^= p[i]; h *= 0x100000001b3ULL; }
    return mix64(h);
}

static int pread_all(int fd, void *buf, size_t n, uint64_t off) {
    uint8_t *p = buf;
    while (n) {
        ssize_t r = ft_pread(fd, p, n, off);
        if (r < 0) { if (errno == EINTR) continue; return -1; }
        if (r == 0) { errno = EIO; return -1; }
        p += r; n -= (size_t)r; off += (uint64_t)r;
    }
    return 0;
}
static int pwrite_all(int fd, const void *buf, size_t n, uint64_t off) {
    const uint8_t *p = buf;
    while (n) {
        ssize_t r = ft_pwrite(fd, p, n, off);
        if (r < 0) { if (errno == EINTR) continue; return -1; }
        p += r; n -= (size_t)r; off += (uint64_t)r;
    }
    return 0;
}

/* growable buffer */
typedef struct { uint8_t *p; size_t n, cap; int err; } Buf;
static void buf_put(Buf *b, const void *d, size_t n) {
    if (b->err) return;
    if (b->n + n > b->cap) {
        size_t c = b->cap ? b->cap * 2 : 64;
        while (c < b->n + n) c *= 2;
        uint8_t *q = realloc(b->p, c);
        if (!q) { b->err = 1; return; }
        b->p = q; b->cap = c;
    }
    memcpy(b->p + b->n, d, n); b->n += n;
}
static void buf_vi(Buf *b, uint64_t v) { uint8_t t[10]; buf_put(b, t, put_vi(t, v)); }
static void buf_u64(Buf *b, uint64_t v) { uint8_t t[8]; wr64le(t, v); buf_put(b, t, 8); }

/* buffered sequential writer: positional writes to an fd */
typedef struct { int fd; uint64_t pos; uint8_t *buf; size_t n; int err; } Out;
#define OUTBUF 65536
static void out_init(Out *o, int fd, uint64_t pos) {
    o->fd = fd; o->pos = pos; o->n = 0; o->err = 0; o->buf = malloc(OUTBUF);
    if (!o->buf) o->err = 1;
}
static void out_flush(Out *o) {
    if (o->err || !o->n) { o->n = 0; return; }
    if (pwrite_all(o->fd, o->buf, o->n, o->pos - o->n) < 0) o->err = 1;
    o->n = 0;
}
static void out_put(Out *o, const void *p, size_t len) {
    const uint8_t *s = p;
    if (o->err) return;
    while (len) {
        if (o->n == OUTBUF) { out_flush(o); if (o->err) return; }
        size_t k = OUTBUF - o->n; if (k > len) k = len;
        memcpy(o->buf + o->n, s, k); o->n += k; o->pos += k; s += k; len -= k;
    }
}
static void out_vi(Out *o, uint64_t v) { uint8_t t[10]; out_put(o, t, put_vi(t, v)); }
static void out_free(Out *o) { free(o->buf); o->buf = NULL; }

/* buffered sequential reader over a file range or a memory block */
typedef struct { int fd; uint64_t pos, end; uint8_t *buf, *own; size_t bp, bn, cap; int err; } Rd;
static void rd_file(Rd *r, int fd, uint64_t start, uint64_t end, size_t cap) {
    memset(r, 0, sizeof *r);
    r->fd = fd; r->pos = start; r->end = end;
    if (end - start < cap) cap = (size_t)(end - start);
    if (cap < 16) cap = 16;
    r->own = malloc(cap); r->buf = r->own; r->cap = cap;
    if (!r->own) r->err = 1;
}
static void rd_mem(Rd *r, const uint8_t *p, size_t n) {
    memset(r, 0, sizeof *r); r->fd = -1; r->buf = (uint8_t *)p; r->bn = n;
}
static void rd_close(Rd *r) { free(r->own); r->own = NULL; }
static void rd_fill(Rd *r) {
    if (r->fd < 0 || r->err) return;
    size_t left = r->bn - r->bp;
    if (left && r->bp) memmove(r->buf, r->buf + r->bp, left);
    r->bp = 0; r->bn = left;
    while (r->bn < r->cap && r->pos < r->end) {
        size_t want = r->cap - r->bn;
        if (want > r->end - r->pos) want = (size_t)(r->end - r->pos);
        ssize_t k = ft_pread(r->fd, r->buf + r->bn, want, r->pos);
        if (k < 0) { if (errno == EINTR) continue; r->err = 1; break; }
        if (k == 0) { r->err = 1; break; }
        r->bn += (size_t)k; r->pos += (uint64_t)k;
    }
}
static uint64_t rd_vi(Rd *r) {
    if (r->bn - r->bp < 10) rd_fill(r);
    uint64_t v = 0; int sh = 0;
    for (;;) {
        if (r->bp >= r->bn) { r->err = 1; return 0; }
        uint8_t b = r->buf[r->bp++];
        v |= (uint64_t)(b & 0x7f) << sh;
        if (!(b & 0x80)) return v;
        sh += 7;
        if (sh > 63) { r->err = 1; return 0; }
    }
}
static int rd_read(Rd *r, void *dst, size_t len) {
    uint8_t *d = dst;
    while (len) {
        if (r->bp >= r->bn) { rd_fill(r); if (r->bp >= r->bn) { r->err = 1; return -1; } }
        size_t k = r->bn - r->bp; if (k > len) k = len;
        memcpy(d, r->buf + r->bp, k); r->bp += k; d += k; len -= k;
    }
    return 0;
}

/* ======================================================================== */
/* Stemmers                                                                 */
/* ======================================================================== */

typedef struct { const char *s, *r; } Rule;

static int ends(const char *w, size_t n, const char *s) {
    size_t l = strlen(s); return l <= n && !memcmp(w + n - l, s, l);
}
static int longest(const char *w, size_t n, const Rule *t, size_t cnt) {
    int b = -1; size_t bl = 0;
    for (size_t i = 0; i < cnt; i++) {
        size_t l = strlen(t[i].s);
        if (l > bl && l <= n && !memcmp(w + n - l, t[i].s, l)) { b = (int)i; bl = l; }
    }
    return b;
}
static size_t repl(char *w, size_t n, size_t sl, const char *r) {
    size_t rl = strlen(r); memcpy(w + n - sl, r, rl); return n - sl + rl;
}

/* ---- English: Porter2 (Snowball English) ---- */
static int en_v(char c) { return c == 'a' || c == 'e' || c == 'i' || c == 'o' || c == 'u' || c == 'y'; }
static size_t en_region(const char *w, size_t n, size_t start) {
    for (size_t i = start + 1; i < n; i++) if (!en_v(w[i]) && en_v(w[i - 1])) return i + 1;
    return n;
}
static int en_short_syl(const char *w, size_t n) {
    if (n == 2) return en_v(w[0]) && !en_v(w[1]);
    if (n >= 3) return !en_v(w[n - 3]) && en_v(w[n - 2]) && !en_v(w[n - 1]) &&
                       w[n - 1] != 'w' && w[n - 1] != 'x' && w[n - 1] != 'Y';
    return 0;
}

static size_t stem_en(char *w, size_t n) {
    static const char *ex[][2] = {
        {"skis","ski"},{"skies","sky"},{"dying","die"},{"lying","lie"},{"tying","tie"},{"idly","idl"},
        {"gently","gentl"},{"ugly","ugli"},{"early","earli"},{"only","onli"},{"singly","singl"},
        {"sky","sky"},{"news","news"},{"howe","howe"},{"atlas","atlas"},{"cosmos","cosmos"},
        {"bias","bias"},{"andes","andes"}};
    static const char *inv[] = {"inning","outing","canning","herring","earring","proceed","exceed","succeed"};
    static const Rule s2[] = {
        {"tional","tion"},{"enci","ence"},{"anci","ance"},{"abli","able"},{"entli","ent"},{"izer","ize"},
        {"ization","ize"},{"ational","ate"},{"ation","ate"},{"ator","ate"},{"alism","al"},{"aliti","al"},
        {"alli","al"},{"fulness","ful"},{"ousli","ous"},{"ousness","ous"},{"iveness","ive"},{"iviti","ive"},
        {"biliti","ble"},{"bli","ble"},{"ogi","og"},{"fulli","ful"},{"lessli","less"},{"li",""}};
    static const Rule s3[] = {
        {"tional","tion"},{"ational","ate"},{"alize","al"},{"icate","ic"},{"iciti","ic"},{"ical","ic"},
        {"ful",""},{"ness",""},{"ative",""}};
    static const Rule s4[] = {
        {"al",""},{"ance",""},{"ence",""},{"er",""},{"ic",""},{"able",""},{"ible",""},{"ant",""},
        {"ement",""},{"ment",""},{"ent",""},{"ism",""},{"ate",""},{"iti",""},{"ous",""},{"ive",""},
        {"ize",""},{"ion",""}};
    static const Rule s1b[] = {{"eedly",0},{"ingly",0},{"edly",0},{"eed",0},{"ing",0},{"ed",0}};
    size_t i, r1, r2;
    int k;

    for (i = 0; i < n; i++) if (!((w[i] >= 'a' && w[i] <= 'z') || w[i] == '\'')) return n;
    if (n <= 2) return n;
    for (i = 0; i < sizeof ex / sizeof ex[0]; i++)
        if (strlen(ex[i][0]) == n && !memcmp(w, ex[i][0], n)) { size_t l = strlen(ex[i][1]); memcpy(w, ex[i][1], l); return l; }
    if (w[0] == '\'') { memmove(w, w + 1, n - 1); n--; }
    if (n <= 2) return n;
    if (w[0] == 'y') w[0] = 'Y';
    for (i = 1; i < n; i++) if (w[i] == 'y' && en_v(w[i - 1])) w[i] = 'Y';

    if (n >= 5 && !memcmp(w, "gener", 5)) r1 = 5;
    else if (n >= 6 && !memcmp(w, "commun", 6)) r1 = 6;
    else if (n >= 5 && !memcmp(w, "arsen", 5)) r1 = 5;
    else r1 = en_region(w, n, 0);
    r2 = r1 < n ? en_region(w, n, r1) : n;

    /* step 0 */
    if (ends(w, n, "'s'")) n -= 3; else if (ends(w, n, "'s")) n -= 2; else if (ends(w, n, "'")) n -= 1;
    /* step 1a */
    if (ends(w, n, "sses")) n -= 2;
    else if (ends(w, n, "ied") || ends(w, n, "ies")) n -= (n > 4) ? 2 : 1;
    else if (ends(w, n, "us") || ends(w, n, "ss")) { }
    else if (n >= 1 && w[n - 1] == 's') { for (i = 0; i + 2 < n; i++) if (en_v(w[i])) { n--; break; } }
    for (i = 0; i < sizeof inv / sizeof inv[0]; i++)
        if (strlen(inv[i]) == n && !memcmp(w, inv[i], n)) goto done;
    /* step 1b */
    k = longest(w, n, s1b, 6);
    if (k >= 0) {
        size_t sl = strlen(s1b[k].s);
        if (k == 0 || k == 3) { if (n - sl >= r1) n -= (k == 0) ? 3 : 1; }
        else {
            size_t m = n - sl; int hv = 0;
            for (i = 0; i < m; i++) if (en_v(w[i])) { hv = 1; break; }
            if (hv) {
                n = m;
                if (ends(w, n, "at") || ends(w, n, "bl") || ends(w, n, "iz")) w[n++] = 'e';
                else if (n >= 2 && w[n - 1] == w[n - 2] && strchr("bdfgmnprt", w[n - 1])) n--;
                else if (r1 >= n && en_short_syl(w, n)) w[n++] = 'e';
            }
        }
    }
    /* step 1c */
    if (n > 2 && (w[n - 1] == 'y' || w[n - 1] == 'Y') && !en_v(w[n - 2])) w[n - 1] = 'i';
    /* step 2 */
    k = longest(w, n, s2, sizeof s2 / sizeof s2[0]);
    if (k >= 0) {
        size_t sl = strlen(s2[k].s);
        if (n - sl >= r1) {
            if (!strcmp(s2[k].s, "ogi")) { if (n - sl >= 1 && w[n - sl - 1] == 'l') n = repl(w, n, sl, "og"); }
            else if (!strcmp(s2[k].s, "li")) { if (n >= 3 && strchr("cdeghkmnrt", w[n - 3])) n -= 2; }
            else n = repl(w, n, sl, s2[k].r);
        }
    }
    /* step 3 */
    k = longest(w, n, s3, sizeof s3 / sizeof s3[0]);
    if (k >= 0) {
        size_t sl = strlen(s3[k].s);
        if (n - sl >= r1) {
            if (!strcmp(s3[k].s, "ative")) { if (n - sl >= r2) n -= sl; }
            else n = repl(w, n, sl, s3[k].r);
        }
    }
    /* step 4 */
    k = longest(w, n, s4, sizeof s4 / sizeof s4[0]);
    if (k >= 0) {
        size_t sl = strlen(s4[k].s);
        if (n - sl >= r2) {
            if (!strcmp(s4[k].s, "ion")) { if (n - sl >= 1 && (w[n - sl - 1] == 's' || w[n - sl - 1] == 't')) n -= 3; }
            else n -= sl;
        }
    }
    /* step 5 */
    if (n >= 1 && w[n - 1] == 'e') {
        if (n - 1 >= r2) n--;
        else if (n - 1 >= r1 && !en_short_syl(w, n - 1)) n--;
    } else if (n >= 2 && w[n - 1] == 'l' && n - 1 >= r2 && w[n - 2] == 'l') n--;
done:
    for (i = 0; i < n; i++) if (w[i] == 'Y') w[i] = 'y';
    return n;
}

/* ---- Romanian: Snowball-style, working on the diacritic-folded alphabet (a e i o u) ---- */
static int ro_v(char c) { return c == 'a' || c == 'e' || c == 'i' || c == 'o' || c == 'u'; }
static size_t ro_region(const char *w, size_t n, size_t start) {
    for (size_t i = start + 1; i < n; i++) if (!ro_v(w[i]) && ro_v(w[i - 1])) return i + 1;
    return n;
}

static size_t stem_ro(char *w, size_t n) {
    static const Rule s0[] = {
        {"ului",""},{"ul",""},{"aua","a"},{"ea","e"},{"ele","e"},{"elor","e"},{"ii","i"},{"iua","i"},
        {"iei","i"},{"iile","i"},{"iilor","i"},{"ilor","i"},{"ile","i"},{"atei","at"},{"atie","at"},{"atia","at"}};
    static const Rule combo[] = {
        {"abilitate","abil"},{"abilitati","abil"},{"abilitai","abil"},{"ibilitate","ibil"},
        {"ivitate","iv"},{"ivitati","iv"},{"ivitai","iv"},
        {"icitate","ic"},{"icitati","ic"},{"icitai","ic"},{"icator","ic"},{"icatori","ic"},{"iciv","ic"},
        {"iciva","ic"},{"icive","ic"},{"icivi","ic"},{"ical","ic"},{"icala","ic"},{"icale","ic"},{"icali","ic"},
        {"ativ","at"},{"ativa","at"},{"ative","at"},{"ativi","at"},{"atiune","at"},{"atoare","at"},
        {"ator","at"},{"atori","at"},
        {"itiv","it"},{"itiva","it"},{"itive","it"},{"itivi","it"},{"itiune","it"},{"itoare","it"},
        {"itor","it"},{"itori","it"}};
    static const Rule st[] = {
        {"at",""},{"ata",""},{"ate",""},{"ati",""},{"ut",""},{"uta",""},{"ute",""},{"uti",""},
        {"it",""},{"ita",""},{"ite",""},{"iti",""},{"ic",""},{"ica",""},{"ice",""},{"ici",""},
        {"abil",""},{"abila",""},{"abile",""},{"abili",""},{"ibil",""},{"ibila",""},{"ibile",""},{"ibili",""},
        {"oasa",""},{"oase",""},{"os",""},{"osi",""},{"ant",""},{"anta",""},{"ante",""},{"anti",""},
        {"ator",""},{"atori",""},{"itate",""},{"itati",""},{"itai",""},{"iv",""},{"iva",""},{"ive",""},{"ivi",""},
        {"iune",""},{"iuni",""},
        {"ism","ist"},{"isme","ist"},{"ist","ist"},{"ista","ist"},{"iste","ist"},{"isti","ist"}};
    /* "" = delete, "?" = delete only when preceded by a consonant or 'u' */
    static const Rule vb[] = {
        {"are",""},{"ere",""},{"ire",""},{"ind",""},{"indu",""},{"eze",""},{"easca",""},{"ez",""},
        {"ezi",""},{"eaza",""},{"esc",""},{"esti",""},{"este",""},
        {"am","?"},{"ati","?"},{"em","?"},{"eti","?"},{"im","?"},{"iti","?"},
        {"asem","?"},{"asei","?"},{"aseti","?"},{"usem","?"},{"usei","?"},{"useti","?"},
        {"isem","?"},{"isei","?"},{"iseti","?"}};
    static const Rule vw[] = {{"ie",""},{"a",""},{"e",""},{"i",""}};
    size_t i, pv, p1, p2;
    int k, removed = 0;

    for (i = 0; i < n; i++) if (!(w[i] >= 'a' && w[i] <= 'z')) return n;
    if (n < 3) return n;
    for (i = 1; i + 1 < n; i++)
        if (ro_v(w[i - 1]) && (w[i] == 'u' || w[i] == 'i') && ro_v(w[i + 1])) w[i] -= 32;
    pv = n;
    if (!ro_v(w[1])) { for (i = 2; i < n; i++) if (ro_v(w[i])) { pv = i + 1; break; } }
    else if (ro_v(w[0])) { for (i = 2; i < n; i++) if (!ro_v(w[i])) { pv = i + 1; break; } }
    else pv = 3;
    p1 = ro_region(w, n, 0);
    p2 = p1 < n ? ro_region(w, n, p1) : n;

    /* step 0 */
    k = longest(w, n, s0, sizeof s0 / sizeof s0[0]);
    if (k >= 0) {
        size_t sl = strlen(s0[k].s);
        if (n - sl >= p1) {
            if (!strcmp(s0[k].s, "ile") && n >= 5 && w[n - 5] == 'a' && w[n - 4] == 'b') { }
            else n = repl(w, n, sl, s0[k].r);
        }
    }
    /* combo suffixes, repeated */
    for (;;) {
        k = longest(w, n, combo, sizeof combo / sizeof combo[0]);
        if (k < 0) break;
        size_t sl = strlen(combo[k].s);
        if (n - sl < p1) break;
        n = repl(w, n, sl, combo[k].r); removed = 1;
    }
    /* standard suffixes */
    k = longest(w, n, st, sizeof st / sizeof st[0]);
    if (k >= 0) {
        size_t sl = strlen(st[k].s);
        if (n - sl >= p2) {
            if (!strcmp(st[k].s, "iune") || !strcmp(st[k].s, "iuni")) {
                if (n - sl >= 1 && w[n - sl - 1] == 't') { n -= sl; removed = 1; }
            } else { n = repl(w, n, sl, st[k].r); removed = 1; }
        }
    }
    /* verb suffixes */
    if (!removed) {
        k = longest(w, n, vb, sizeof vb / sizeof vb[0]);
        if (k >= 0) {
            size_t sl = strlen(vb[k].s);
            if (n - sl >= pv) {
                if (vb[k].r[0] == '?') {
                    if (n - sl >= 1 && (!ro_v(w[n - sl - 1]) || w[n - sl - 1] == 'u')) n -= sl;
                } else n -= sl;
            }
        }
    }
    /* final vowel */
    k = longest(w, n, vw, 4);
    if (k >= 0) { size_t sl = strlen(vw[k].s); if (n - sl >= pv && n > sl) n -= sl; }
    for (i = 0; i < n; i++) { if (w[i] == 'U') w[i] = 'u'; else if (w[i] == 'I') w[i] = 'i'; }
    return n;
}

typedef size_t (*stem_fn)(char *, size_t);
typedef struct { const char *name, *alias; stem_fn stem; int apos; } Lang;
static const Lang LANGS[] = {
    {"none", "", NULL, 0},
    {"english", "en", stem_en, 1},
    {"romanian", "ro", stem_ro, 0},
};
#define NLANG (sizeof LANGS / sizeof LANGS[0])

/* ======================================================================== */
/* Tokenizer: UTF-8 -> lower case, diacritics folded -> stem -> 64-bit hash  */
/* ======================================================================== */

typedef void (*tok_cb)(void *ctx, uint64_t hash, uint32_t pos);

static const char L1FOLD[] = "aaaaaa1ceeeeiiiidnooooo0ouuuuy23";
static const char LXA[] = "aaaaaa" "cccccccc" "dddd" "eeeeeeeeee" "gggggggg" "hhhh" "iiiiiiiiii" "44" "jj" "kkk"
    "llllllllll" "nnnnnnnnn" "oooooo" "55" "rrrrrr" "ssssssss" "tttttt" "uuuuuuuuuuuu" "ww" "yyy" "zzzzzz" "s";
_Static_assert(sizeof(LXA) == 129, "Latin Extended-A table");

/* writes the folded UTF-8 form of cp, returns its length, or 0 if cp is not a word character */
static size_t fold_cp(uint32_t cp, char *out) {
    const char *s = NULL; char t[2] = {0, 0};
    if (cp >= 0xC0 && cp <= 0xFF) {
        char c = L1FOLD[(cp - 0xC0) & 31];
        if (cp == 0xFF) c = 'y';
        switch (c) { case '0': return 0; case '1': s = "ae"; break; case '2': s = "th"; break; case '3': s = "ss"; break;
                     default: t[0] = c; s = t; }
    } else if (cp >= 0x100 && cp <= 0x17F) {
        char c = LXA[cp - 0x100];
        if (c == '4') s = "ij"; else if (c == '5') s = "oe"; else { t[0] = c; s = t; }
    } else if (cp >= 0x218 && cp <= 0x21B) { t[0] = (cp <= 0x219) ? 's' : 't'; s = t; }
    if (s) { size_t l = strlen(s); memcpy(out, s, l); return l; }
    if (cp >= 0x391 && cp <= 0x3A9) cp += 0x20;
    else if (cp >= 0x410 && cp <= 0x42F) cp += 0x20;
    else if (cp >= 0x400 && cp <= 0x40F) cp += 0x50;
    else if (!((cp >= 0x370 && cp <= 0x3FF) || (cp >= 0x430 && cp <= 0x4FF) || (cp >= 0x1E00 && cp <= 0x1EFF))) return 0;
    if (cp < 0x800) { out[0] = (char)(0xC0 | (cp >> 6)); out[1] = (char)(0x80 | (cp & 0x3F)); return 2; }
    out[0] = (char)(0xE0 | (cp >> 12)); out[1] = (char)(0x80 | ((cp >> 6) & 0x3F)); out[2] = (char)(0x80 | (cp & 0x3F));
    return 3;
}
static int is_cjk(uint32_t cp) {
    return (cp >= 0x3040 && cp <= 0x30FF) || (cp >= 0x3400 && cp <= 0x4DBF) || (cp >= 0x4E00 && cp <= 0x9FFF) ||
           (cp >= 0xAC00 && cp <= 0xD7AF) || (cp >= 0xF900 && cp <= 0xFAFF) || (cp >= 0x20000 && cp <= 0x2FFFF);
}
static int is_alpha_a(int c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z'); }

static void emit_tok(const Lang *L, char *tok, size_t tl, int nostem, tok_cb cb, void *ctx, uint32_t *pos) {
    if (!nostem && L->stem) tl = L->stem(tok, tl);
    cb(ctx, hash_bytes(tok, tl, SEED_WORD), (*pos)++);
}

static void ft_tokenize(const Lang *L, const char *s, size_t n, tok_cb cb, void *ctx) {
    char tok[MAX_TOK + 8]; size_t tl = 0, i = 0; uint32_t pos = 0;
#define FLUSH() do { if (tl) { emit_tok(L, tok, tl, 0, cb, ctx, &pos); tl = 0; } } while (0)
#define ADD(ch) do { if (tl < MAX_TOK) tok[tl++] = (char)(ch); } while (0)
    while (i < n) {
        uint8_t c = (uint8_t)s[i]; uint32_t cp; size_t k;
        if (c < 0x80) { cp = c; k = 1; }
        else if ((c & 0xE0) == 0xC0 && i + 1 < n && ((uint8_t)s[i + 1] & 0xC0) == 0x80) {
            cp = ((uint32_t)(c & 0x1F) << 6) | ((uint8_t)s[i + 1] & 0x3F); k = 2;
        } else if ((c & 0xF0) == 0xE0 && i + 2 < n && ((uint8_t)s[i + 1] & 0xC0) == 0x80 && ((uint8_t)s[i + 2] & 0xC0) == 0x80) {
            cp = ((uint32_t)(c & 0x0F) << 12) | ((uint32_t)((uint8_t)s[i + 1] & 0x3F) << 6) | ((uint8_t)s[i + 2] & 0x3F); k = 3;
        } else if ((c & 0xF8) == 0xF0 && i + 3 < n && ((uint8_t)s[i + 1] & 0xC0) == 0x80 &&
                   ((uint8_t)s[i + 2] & 0xC0) == 0x80 && ((uint8_t)s[i + 3] & 0xC0) == 0x80) {
            cp = ((uint32_t)(c & 0x07) << 18) | ((uint32_t)((uint8_t)s[i + 1] & 0x3F) << 12) |
                 ((uint32_t)((uint8_t)s[i + 2] & 0x3F) << 6) | ((uint8_t)s[i + 3] & 0x3F); k = 4;
        } else { FLUSH(); i++; continue; }
        const char *start = s + i;
        i += k;
        if (cp < 0x80) {
            if ((cp >= 'a' && cp <= 'z') || (cp >= '0' && cp <= '9')) ADD(cp);
            else if (cp >= 'A' && cp <= 'Z') ADD(cp + 32);
            else if (L->apos && cp == '\'' && tl > 0 && i < n && is_alpha_a((uint8_t)s[i])) ADD('\'');
            else FLUSH();
        } else if (cp == 0x2019 && L->apos && tl > 0 && i < n && is_alpha_a((uint8_t)s[i])) ADD('\'');
        else if (is_cjk(cp)) {
            FLUSH();
            char t[8]; memcpy(t, start, k);
            emit_tok(L, t, k, 1, cb, ctx, &pos);
        } else {
            char f[4]; size_t fl = fold_cp(cp, f);
            if (fl) { for (size_t j = 0; j < fl; j++) ADD(f[j]); } else FLUSH();
        }
    }
    FLUSH();
#undef FLUSH
#undef ADD
}

/* ======================================================================== */
/* Data structures                                                          */
/* ======================================================================== */

typedef struct { uint64_t hash; Buf b; uint64_t df, last_lid; int docs_only; } MemTerm;
typedef struct {
    MemTerm **tab; size_t cap, nterms;
    char **keys; uint64_t ndocs, kcap;
    uint8_t *dead; uint64_t ndead;
    size_t bytes;
} MemSeg;

#define SEG_FIELDS 15
typedef struct {
    uint64_t first_id, count, ndocs, level, nterms, nblocks;
    uint64_t post_off, post_len, keys_off, keys_len, kidx_off, dict_off, dict_len, sparse_off, end;
    MemSeg *mem;   /* non NULL: the in-RAM segment of not yet flushed documents */
} Seg;

struct fulltext {
    char *path; unsigned flags;
    int lang_req, lang_code; const Lang *L;
    int fd;
    ft_mutex_t mu;
    size_t mem_limit;
    /* state loaded from disk */
    int loaded;
    uint64_t generation, next_doc_id, dir_off, dir_len, garbage, file_end;
    Seg *segs; size_t nseg;
    uint64_t *del; size_t ndel;     /* committed deleted ids, sorted */
    uint64_t *pdel; size_t npdel;   /* removals not yet committed, sorted */
    MemSeg *mem;
};
typedef struct fulltext FT;

static int in_sorted(const uint64_t *a, size_t n, uint64_t v) {
    size_t lo = 0, hi = n;
    while (lo < hi) { size_t m = lo + (hi - lo) / 2; if (a[m] < v) lo = m + 1; else hi = m; }
    return lo < n && a[lo] == v;
}
static int is_deleted(const FT *ft, uint64_t id) {
    return in_sorted(ft->del, ft->ndel, id) || in_sorted(ft->pdel, ft->npdel, id);
}
/* merge sorted unique array b into *a (sorted unique) */
static int merge_ids(uint64_t **a, size_t *na, const uint64_t *b, size_t nb) {
    if (!nb) return 0;
    uint64_t *r = malloc((*na + nb) * sizeof *r);
    if (!r) { errno = ENOMEM; return -1; }
    size_t i = 0, j = 0, k = 0;
    while (i < *na || j < nb) {
        uint64_t v;
        if (j >= nb || (i < *na && (*a)[i] <= b[j])) { v = (*a)[i++]; if (j < nb && b[j] == v) j++; }
        else v = b[j++];
        r[k++] = v;
    }
    free(*a); *a = r; *na = k;
    return 0;
}

/* ---------------------------- memory segment ---------------------------- */

static MemSeg *mem_new(void) {
    MemSeg *m = calloc(1, sizeof *m);
    if (!m) return NULL;
    m->cap = 1024; m->tab = calloc(m->cap, sizeof *m->tab);
    if (!m->tab) { free(m); return NULL; }
    return m;
}
static void mem_clear(MemSeg *m) {
    for (size_t i = 0; i < m->cap; i++) if (m->tab[i]) { free(m->tab[i]->b.p); free(m->tab[i]); m->tab[i] = NULL; }
    for (uint64_t i = 0; i < m->ndocs; i++) free(m->keys[i]);
    free(m->keys); free(m->dead);
    m->keys = NULL; m->dead = NULL; m->nterms = 0; m->ndocs = 0; m->kcap = 0; m->ndead = 0; m->bytes = 0;
}
static void mem_free(MemSeg *m) { if (!m) return; mem_clear(m); free(m->tab); free(m); }
static MemTerm *mem_find(const MemSeg *m, uint64_t h) {
    size_t i = (size_t)h & (m->cap - 1);
    while (m->tab[i]) { if (m->tab[i]->hash == h) return m->tab[i]; i = (i + 1) & (m->cap - 1); }
    return NULL;
}
static MemTerm *mem_term(MemSeg *m, uint64_t h, int docs_only) {
    MemTerm *t = mem_find(m, h);
    if (t) return t;
    if ((m->nterms + 1) * 2 > m->cap) {
        size_t nc = m->cap * 2;
        MemTerm **nt = calloc(nc, sizeof *nt);
        if (!nt) return NULL;
        for (size_t i = 0; i < m->cap; i++) if (m->tab[i]) {
            size_t j = (size_t)m->tab[i]->hash & (nc - 1);
            while (nt[j]) j = (j + 1) & (nc - 1);
            nt[j] = m->tab[i];
        }
        free(m->tab); m->tab = nt; m->cap = nc;
    }
    t = calloc(1, sizeof *t);
    if (!t) return NULL;
    t->hash = h; t->docs_only = docs_only;
    size_t i = (size_t)h & (m->cap - 1);
    while (m->tab[i]) i = (i + 1) & (m->cap - 1);
    m->tab[i] = t; m->nterms++; m->bytes += 64;
    return t;
}

typedef struct { uint64_t h; uint32_t pos; } Tk;
typedef struct { Tk *a; size_t n, cap; int err; } TkVec;
static void tk_cb(void *ctx, uint64_t h, uint32_t pos) {
    TkVec *v = ctx;
    if (v->err) return;
    if (v->n == v->cap) {
        size_t c = v->cap ? v->cap * 2 : 256;
        Tk *q = realloc(v->a, c * sizeof *q);
        if (!q) { v->err = 1; return; }
        v->a = q; v->cap = c;
    }
    v->a[v->n].h = h; v->a[v->n].pos = pos; v->n++;
}
static int cmp_tk(const void *a, const void *b) {
    const Tk *x = a, *y = b;
    if (x->h != y->h) return x->h < y->h ? -1 : 1;
    return x->pos < y->pos ? -1 : x->pos > y->pos;
}

static int mem_add(FT *ft, const char *text, const char *key) {
    MemSeg *m = ft->mem;
    TkVec v = {0};
    ft_tokenize(ft->L, text, strlen(text), tk_cb, &v);
    if (v.err) { free(v.a); errno = ENOMEM; return -1; }
    qsort(v.a, v.n, sizeof *v.a, cmp_tk);
    uint64_t lid = m->ndocs;
    if (lid >= m->kcap) {
        uint64_t nc = m->kcap ? m->kcap * 2 : 1024;
        char **nk = realloc(m->keys, nc * sizeof *nk);
        if (!nk) { free(v.a); errno = ENOMEM; return -1; }
        m->keys = nk;
        uint8_t *nd = realloc(m->dead, nc);
        if (!nd) { free(v.a); errno = ENOMEM; return -1; }
        memset(nd + m->kcap, 0, nc - m->kcap);
        m->dead = nd; m->kcap = nc;
    }
    char *kc = strdup(key);
    if (!kc) { free(v.a); errno = ENOMEM; return -1; }
    size_t i = 0;
    while (i < v.n) {
        size_t j = i;
        while (j < v.n && v.a[j].h == v.a[i].h) j++;
        MemTerm *t = mem_term(m, v.a[i].h, 0);
        if (!t) { free(v.a); free(kc); errno = ENOMEM; return -1; }
        size_t before = t->b.n;
        buf_vi(&t->b, lid - t->last_lid);
        buf_vi(&t->b, j - i);
        uint32_t prev = 0;
        for (size_t q = i; q < j; q++) { buf_vi(&t->b, v.a[q].pos - prev); prev = v.a[q].pos; }
        t->df++; t->last_lid = lid;
        if (t->b.err) { free(v.a); free(kc); errno = ENOMEM; return -1; }
        m->bytes += t->b.n - before;
        i = j;
    }
    free(v.a);
    MemTerm *kt = mem_term(m, hash_bytes(key, strlen(key), SEED_KEY), 1);
    if (!kt) { free(kc); errno = ENOMEM; return -1; }
    size_t before = kt->b.n;
    buf_vi(&kt->b, lid - kt->last_lid);
    kt->df++; kt->last_lid = lid;
    if (kt->b.err) { free(kc); errno = ENOMEM; return -1; }
    m->bytes += kt->b.n - before + strlen(key) + 16;
    m->keys[lid] = kc; m->dead[lid] = 0; m->ndocs++;
    return 0;
}

/* ======================================================================== */
/* Segment writer                                                           */
/* ======================================================================== */

typedef struct {
    FT *ft; Out post, dict, sparse, keys, kidx; int tf[4];
    uint64_t start, nterms, term_start, term_hash, prev_hash, nkeys, live;
    int term_docs_only, err;
} SegW;

static int sw_begin(SegW *w, FT *ft) {
    memset(w, 0, sizeof *w);
    for (int i = 0; i < 4; i++) w->tf[i] = -1;
    w->ft = ft; w->start = ft->file_end;
    out_init(&w->post, ft->fd, ft->file_end);
    Out *o[4] = {&w->dict, &w->sparse, &w->keys, &w->kidx};
    for (int i = 0; i < 4; i++) {
        w->tf[i] = os_tmpfd();
        if (w->tf[i] < 0) { w->err = 1; o[i]->buf = NULL; continue; }
        out_init(o[i], w->tf[i], 0);
    }
    return (w->err || w->post.err) ? -1 : 0;
}
static void sw_abort(SegW *w) {
    out_free(&w->post); out_free(&w->dict); out_free(&w->sparse); out_free(&w->keys); out_free(&w->kidx);
    for (int i = 0; i < 4; i++) if (w->tf[i] >= 0) { os_close(w->tf[i]); w->tf[i] = -1; }
}
static void sw_term_begin(SegW *w, uint64_t h, int docs_only) {
    w->term_hash = h; w->term_docs_only = docs_only; w->term_start = w->post.pos;
}
static void sw_term_end(SegW *w, uint64_t df) {
    uint64_t len = w->post.pos - w->term_start;
    if (w->nterms % DICT_BLK == 0) {
        uint8_t t[24];
        wr64le(t, w->term_hash); wr64le(t + 8, w->dict.pos); wr64le(t + 16, w->term_start - w->start);
        out_put(&w->sparse, t, 24);
        out_vi(&w->dict, w->term_hash);
    } else out_vi(&w->dict, w->term_hash - w->prev_hash);
    w->prev_hash = w->term_hash;
    out_vi(&w->dict, df);
    out_vi(&w->dict, (len << 1) | (w->term_docs_only ? 1 : 0));
    w->nterms++;
}
static void sw_key(SegW *w, const char *k, size_t kl, int absent) {
    if (w->nkeys % KEY_BLK == 0) { uint8_t t[8]; wr64le(t, w->keys.pos); out_put(&w->kidx, t, 8); }
    if (absent) out_vi(&w->keys, 0);
    else { out_vi(&w->keys, kl + 1); out_put(&w->keys, k, kl); w->live++; }
    w->nkeys++;
}
static int copy_into(Out *dst, int fd, uint64_t len) {
    uint8_t *buf = malloc(65536);
    if (!buf) return -1;
    uint64_t off = 0;
    while (off < len) {
        size_t k = len - off > 65536 ? 65536 : (size_t)(len - off);
        if (pread_all(fd, buf, k, off) < 0) { free(buf); return -1; }
        out_put(dst, buf, k); off += k;
    }
    free(buf);
    return 0;
}
static int sw_finish(SegW *w, Seg *s) {
    Out *o[4] = {&w->dict, &w->sparse, &w->keys, &w->kidx};
    int rc = 0;
    for (int i = 0; i < 4; i++) out_flush(o[i]);
    memset(s, 0, sizeof *s);
    s->post_off = w->start; s->post_len = w->post.pos - w->start;
    s->keys_off = w->post.pos;   rc |= copy_into(&w->post, w->tf[2], w->keys.pos);  s->keys_len = w->keys.pos;
    s->kidx_off = w->post.pos;   rc |= copy_into(&w->post, w->tf[3], w->kidx.pos);
    s->dict_off = w->post.pos;   rc |= copy_into(&w->post, w->tf[0], w->dict.pos);  s->dict_len = w->dict.pos;
    s->sparse_off = w->post.pos; rc |= copy_into(&w->post, w->tf[1], w->sparse.pos);
    out_flush(&w->post);
    s->end = w->post.pos;
    s->nterms = w->nterms; s->nblocks = (w->nterms + DICT_BLK - 1) / DICT_BLK;
    s->count = w->nkeys; s->ndocs = w->live;
    if (rc || w->post.err || w->dict.err || w->sparse.err || w->keys.err || w->kidx.err) rc = -1;
    sw_abort(w);
    if (rc) errno = EIO;
    return rc;
}

/* ======================================================================== */
/* Segment reading: dictionary lookup, cursors, keys                        */
/* ======================================================================== */

typedef struct { uint64_t off, len, df; int docs_only; const uint8_t *mem; } TermRef;

static int seg_lookup(FT *ft, const Seg *s, uint64_t h, TermRef *out) {
    if (s->mem) {
        MemTerm *t = mem_find(s->mem, h);
        if (!t || !t->b.n) return 0;
        out->mem = t->b.p; out->off = 0; out->len = t->b.n; out->df = t->df; out->docs_only = t->docs_only;
        return 1;
    }
    if (!s->nterms) return 0;
    uint8_t e[24];
    uint64_t lo = 0, hi = s->nblocks;   /* first block whose first hash > h */
    while (lo < hi) {
        uint64_t m = lo + (hi - lo) / 2;
        if (pread_all(ft->fd, e, 8, s->sparse_off + m * 24) < 0) return 0;
        if (rd64le(e) <= h) lo = m + 1; else hi = m;
    }
    if (lo == 0) return 0;
    uint64_t b = lo - 1;
    if (pread_all(ft->fd, e, 24, s->sparse_off + b * 24) < 0) return 0;
    uint64_t doff = rd64le(e + 8), poff = rd64le(e + 16), dend = s->dict_len;
    if (b + 1 < s->nblocks) {
        uint8_t e2[8];
        if (pread_all(ft->fd, e2, 8, s->sparse_off + (b + 1) * 24 + 8) < 0) return 0;
        dend = rd64le(e2);
    }
    Rd r; rd_file(&r, ft->fd, s->dict_off + doff, s->dict_off + dend, 8192);
    uint64_t cnt = s->nterms - b * DICT_BLK; if (cnt > DICT_BLK) cnt = DICT_BLK;
    uint64_t hash = 0, off = poff; int found = 0;
    for (uint64_t j = 0; j < cnt; j++) {
        uint64_t v = rd_vi(&r), df = rd_vi(&r), lf = rd_vi(&r);
        if (r.err) break;
        hash = j == 0 ? v : hash + v;
        if (hash == h) {
            out->off = s->post_off + off; out->len = lf >> 1; out->df = df; out->docs_only = (int)(lf & 1);
            out->mem = NULL; found = 1; break;
        }
        if (hash > h) break;
        off += lf >> 1;
    }
    rd_close(&r);
    return found;
}

/* key of a doc (malloc'd), NULL if absent */
static char *seg_key(FT *ft, const Seg *s, uint64_t id) {
    if (s->mem) {
        uint64_t l = id - s->first_id;
        return l < s->mem->ndocs ? strdup(s->mem->keys[l]) : NULL;
    }
    if (id < s->first_id || id - s->first_id >= s->count) return NULL;
    uint64_t idx = id - s->first_id, b = idx / KEY_BLK, nb = (s->count + KEY_BLK - 1) / KEY_BLK;
    uint8_t t[16]; uint64_t from, to;
    if (pread_all(ft->fd, t, 8, s->kidx_off + b * 8) < 0) return NULL;
    from = rd64le(t);
    if (b + 1 < nb) { if (pread_all(ft->fd, t, 8, s->kidx_off + (b + 1) * 8) < 0) return NULL; to = rd64le(t); }
    else to = s->keys_len;
    Rd r; rd_file(&r, ft->fd, s->keys_off + from, s->keys_off + to, 65536);
    char *res = NULL;
    for (uint64_t i = 0; i <= idx % KEY_BLK && !r.err; i++) {
        uint64_t kl1 = rd_vi(&r);
        if (r.err) break;
        if (i == idx % KEY_BLK) {
            if (kl1) {
                res = malloc(kl1);
                if (res) { if (rd_read(&r, res, kl1 - 1) < 0) { free(res); res = NULL; } else res[kl1 - 1] = 0; }
            }
        } else if (kl1) {
            uint64_t left = kl1 - 1;
            char tmp[256];
            while (left && !r.err) { size_t k = left > sizeof tmp ? sizeof tmp : (size_t)left; rd_read(&r, tmp, k); left -= k; }
        }
    }
    rd_close(&r);
    return res;
}

typedef struct {
    Rd rd; uint64_t base, left, lid, nread, doc; int docs_only, want_pos, begun;
    uint32_t tf; uint32_t *pos; size_t pcap;
} Cur;

static int cur_open(Cur *c, FT *ft, const Seg *s, const TermRef *t, int want_pos) {
    memset(c, 0, sizeof *c);
    c->base = s->first_id; c->left = t->df; c->docs_only = t->docs_only; c->want_pos = want_pos;
    if (s->mem) rd_mem(&c->rd, t->mem, (size_t)t->len);
    else rd_file(&c->rd, ft->fd, t->off, t->off + t->len, 8192);
    return c->rd.err ? -1 : 0;
}
static void cur_close(Cur *c) { rd_close(&c->rd); free(c->pos); c->pos = NULL; }
static uint64_t cur_next(Cur *c) {
    if (!c->left || c->rd.err) { c->doc = NO_DOC; return NO_DOC; }
    c->left--;
    uint64_t d = rd_vi(&c->rd);
    c->lid = (c->nread++ ? c->lid : 0) + d;
    if (c->docs_only) c->tf = 1;
    else {
        uint64_t tf = rd_vi(&c->rd);
        if (tf > (1u << 28)) c->rd.err = 1;
        else {
            c->tf = (uint32_t)tf;
            if (c->want_pos) {
                if (tf > c->pcap) {
                    uint32_t *q = realloc(c->pos, (size_t)tf * sizeof *q);
                    if (!q) { c->rd.err = 1; c->doc = NO_DOC; return NO_DOC; }
                    c->pos = q; c->pcap = (size_t)tf;
                }
                uint64_t p = 0;
                for (uint64_t i = 0; i < tf; i++) { p += rd_vi(&c->rd); c->pos[i] = (uint32_t)p; }
            } else for (uint64_t i = 0; i < tf; i++) rd_vi(&c->rd);
        }
    }
    if (c->rd.err) { c->doc = NO_DOC; return NO_DOC; }
    c->doc = c->base + c->lid;
    return c->doc;
}
static uint64_t cur_seek(Cur *c, uint64_t target) {
    if (!c->begun) { c->begun = 1; cur_next(c); }
    while (c->doc < target) cur_next(c);
    return c->doc;
}

/* ======================================================================== */
/* File handling, locking, directory                                        */
/* ======================================================================== */

static void ft_free_dir(FT *ft) {
    free(ft->segs); ft->segs = NULL; ft->nseg = 0;
    free(ft->del); ft->del = NULL; ft->ndel = 0;
    ft->loaded = 0;
}

static int write_commit(FT *ft, int fd, uint64_t at, uint64_t garbage) {
    Buf b = {0};
    buf_u64(&b, ft->nseg); buf_u64(&b, ft->ndel);
    for (size_t i = 0; i < ft->nseg; i++) {
        const Seg *s = &ft->segs[i];
        uint64_t f[SEG_FIELDS] = {s->first_id, s->count, s->ndocs, s->level, s->nterms, s->nblocks, s->post_off,
            s->post_len, s->keys_off, s->keys_len, s->kidx_off, s->dict_off, s->dict_len, s->sparse_off, s->end};
        for (int k = 0; k < SEG_FIELDS; k++) buf_u64(&b, f[k]);
    }
    uint64_t prev = 0;
    for (size_t i = 0; i < ft->ndel; i++) { buf_vi(&b, ft->del[i] - prev); prev = ft->del[i]; }
    buf_u64(&b, fnv64(b.p, b.n));
    if (b.err) { free(b.p); errno = ENOMEM; return -1; }
    int sync = !(ft->flags & FULLTEXT_NOSYNC);
    if (pwrite_all(fd, b.p, b.n, at) < 0 || (sync && os_fsync(fd) < 0)) { int e = errno; free(b.p); errno = e; return -1; }
    uint8_t h[HDR_SIZE]; memset(h, 0, sizeof h);
    memcpy(h, MAGIC, 8);
    wr64le(h + 8, 1); wr64le(h + 16, (uint64_t)ft->lang_code); wr64le(h + 24, ft->generation + 1);
    wr64le(h + 32, ft->next_doc_id); wr64le(h + 40, at); wr64le(h + 48, b.n); wr64le(h + 56, garbage);
    wr64le(h + 64, fnv64(h, 64));
    if (pwrite_all(fd, h, HDR_SIZE, 0) < 0 || (sync && os_fsync(fd) < 0)) { int e = errno; free(b.p); errno = e; return -1; }
    ft->generation++; ft->dir_off = at; ft->dir_len = b.n; ft->garbage = garbage; ft->file_end = at + b.n;
    free(b.p);
    return 0;
}

static int ft_load_dir(FT *ft, const uint8_t *h) {
    uint64_t doff = rd64le(h + 40), dlen = rd64le(h + 48);
    if (dlen < 24 || dlen > ((uint64_t)1 << 40)) { errno = EINVAL; return -1; }
    uint8_t *d = malloc((size_t)dlen);
    if (!d) { errno = ENOMEM; return -1; }
    if (pread_all(ft->fd, d, (size_t)dlen, doff) < 0) { free(d); return -1; }
    if (rd64le(d + dlen - 8) != fnv64(d, (size_t)dlen - 8)) { free(d); errno = EINVAL; return -1; }
    uint64_t nseg = rd64le(d), ndel = rd64le(d + 8);
    if (16 + nseg * SEG_FIELDS * 8 + 8 > dlen) { free(d); errno = EINVAL; return -1; }
    Seg *segs = calloc(nseg ? nseg : 1, sizeof *segs);
    uint64_t *del = malloc((ndel ? ndel : 1) * sizeof *del);
    if (!segs || !del) { free(segs); free(del); free(d); errno = ENOMEM; return -1; }
    const uint8_t *p = d + 16;
    for (uint64_t i = 0; i < nseg; i++) {
        uint64_t f[SEG_FIELDS];
        for (int k = 0; k < SEG_FIELDS; k++) { f[k] = rd64le(p); p += 8; }
        Seg *s = &segs[i];
        s->first_id = f[0]; s->count = f[1]; s->ndocs = f[2]; s->level = f[3]; s->nterms = f[4]; s->nblocks = f[5];
        s->post_off = f[6]; s->post_len = f[7]; s->keys_off = f[8]; s->keys_len = f[9]; s->kidx_off = f[10];
        s->dict_off = f[11]; s->dict_len = f[12]; s->sparse_off = f[13]; s->end = f[14];
    }
    Rd r; rd_mem(&r, p, (size_t)(d + dlen - 8 - p));
    uint64_t prev = 0;
    for (uint64_t i = 0; i < ndel; i++) { prev += rd_vi(&r); del[i] = prev; }
    if (r.err) { free(segs); free(del); free(d); errno = EINVAL; return -1; }
    free(d);
    free(ft->segs); free(ft->del);
    ft->segs = segs; ft->nseg = (size_t)nseg; ft->del = del; ft->ndel = (size_t)ndel;
    ft->generation = rd64le(h + 24); ft->next_doc_id = rd64le(h + 32);
    ft->dir_off = doff; ft->dir_len = dlen; ft->garbage = rd64le(h + 56);
    ft->loaded = 1;
    return 0;
}

static int ft_refresh(FT *ft) {
    uint8_t h[HDR_SIZE];
    if (pread_all(ft->fd, h, HDR_SIZE, 0) < 0) return -1;
    if (memcmp(h, MAGIC, 8) || rd64le(h + 64) != fnv64(h, 64) || rd64le(h + 8) != 1) { errno = EINVAL; return -1; }
    uint64_t lang = rd64le(h + 16);
    if (lang >= NLANG || (ft->lang_req >= 0 && (int)lang != ft->lang_req)) { errno = EINVAL; return -1; }
    ft->lang_code = (int)lang; ft->L = &LANGS[lang];
    if (ft->loaded && rd64le(h + 24) == ft->generation) return 0;
    return ft_load_dir(ft, h);
}

static int ft_init_file(FT *ft) {
    ft->lang_code = ft->lang_req < 0 ? 1 : ft->lang_req;
    ft->L = &LANGS[ft->lang_code];
    ft_free_dir(ft);
    ft->generation = 0; ft->next_doc_id = 0;
    if (write_commit(ft, ft->fd, HDR_SIZE, 0) < 0) return -1;
    ft->loaded = 1;
    return 0;
}

static void ft_unlock(FT *ft) {
    if (ft->fd < 0) return;
    ft_flock(ft->fd, LOCK_UN);
    if (ft->flags & FULLTEXT_REOPEN) { os_close(ft->fd); ft->fd = -1; ft_free_dir(ft); }
}

/* opens the file when needed, takes the lock (excl: exclusive, else shared) and refreshes state */
static int ft_lock(FT *ft, int excl) {
    for (;;) {
        if (ft->fd < 0) {
            ft->fd = os_open(ft->path, 0);
            if (ft->fd < 0) return -1;
            ft->loaded = 0;
        }
        int64_t sz = os_size(ft->fd);
        if (sz < 0) return -1;
        int want = (excl || sz == 0) ? LOCK_EX : LOCK_SH;
        while (ft_flock(ft->fd, want) < 0) if (errno != EINTR) return -1;
        int64_t sz2 = os_size(ft->fd);
        if (sz2 < 0) { ft_flock(ft->fd, LOCK_UN); return -1; }
        if (!os_same_file(ft->fd, ft->path)) {
            /* file was replaced (rewritten) or removed: start over with the new one */
            ft_flock(ft->fd, LOCK_UN); os_close(ft->fd); ft->fd = -1; ft->loaded = 0;
            continue;
        }
        if (sz2 == 0) {
            if (want != LOCK_EX) { ft_flock(ft->fd, LOCK_UN); excl = 1; continue; }
            if (ft_init_file(ft) < 0) { int e = errno; ft_flock(ft->fd, LOCK_UN); errno = e; return -1; }
            return 0;
        }
        if (ft_refresh(ft) < 0) { int e = errno; ft_flock(ft->fd, LOCK_UN); errno = e; return -1; }
        return 0;
    }
}

/* ======================================================================== */
/* Merging, flushing, rewriting (exclusive lock held)                       */
/* ======================================================================== */

typedef struct { Rd rd; uint64_t idx, hash, df, len, off, run; int alive, docs_only; } DIt;
static void dit_next(DIt *it, const Seg *s) {
    if (it->idx >= s->nterms) { it->alive = 0; return; }
    uint64_t v = rd_vi(&it->rd), df = rd_vi(&it->rd), lf = rd_vi(&it->rd);
    if (it->rd.err) { it->alive = 0; return; }
    it->hash = (it->idx % DICT_BLK == 0) ? v : it->hash + v;
    it->df = df; it->len = lf >> 1; it->docs_only = (int)(lf & 1);
    it->off = it->run; it->run += it->len; it->idx++; it->alive = 1;
}

static int ft_merge(FT *ft, size_t i, size_t j) {
    size_t K = j - i + 1; Seg *S = ft->segs + i;
    uint64_t first = S[0].first_id, total = 0, maxlvl = 0, garbage = 0;
    for (size_t k = 0; k < K; k++) {
        total += S[k].count; garbage += S[k].end - S[k].post_off;
        if (S[k].level > maxlvl) maxlvl = S[k].level;
    }
    SegW w;
    if (sw_begin(&w, ft) < 0) { sw_abort(&w); errno = EIO; return -1; }
    DIt *it = calloc(K, sizeof *it);
    uint8_t *kbuf = NULL; size_t kcap = 0;
    int rc = -1;
    if (!it) { sw_abort(&w); errno = ENOMEM; return -1; }
    for (size_t k = 0; k < K; k++) {
        rd_file(&it[k].rd, ft->fd, S[k].dict_off, S[k].dict_off + S[k].dict_len, 65536);
        dit_next(&it[k], &S[k]);
    }
    for (;;) {
        uint64_t h = 0; int any = 0;
        for (size_t k = 0; k < K; k++) if (it[k].alive && (!any || it[k].hash < h)) { h = it[k].hash; any = 1; }
        if (!any) break;
        int docs_only = 0, got = 0; uint64_t df = 0, last = 0;
        for (size_t k = 0; k < K; k++) {
            if (!it[k].alive || it[k].hash != h) continue;
            if (!got) { docs_only = it[k].docs_only; sw_term_begin(&w, h, docs_only); got = 1; }
            TermRef ref = {S[k].post_off + it[k].off, it[k].len, it[k].df, it[k].docs_only, NULL};
            Cur c; cur_open(&c, ft, &S[k], &ref, !docs_only);
            for (uint64_t d = cur_next(&c); d != NO_DOC; d = cur_next(&c)) {
                if (is_deleted(ft, d)) continue;
                uint64_t lid = d - first;
                out_vi(&w.post, lid - last); last = lid;
                if (!docs_only) {
                    out_vi(&w.post, c.tf);
                    uint32_t pp = 0;
                    for (uint32_t q = 0; q < c.tf; q++) { out_vi(&w.post, c.pos[q] - pp); pp = c.pos[q]; }
                }
                df++;
            }
            if (c.rd.err) { cur_close(&c); goto fail; }
            cur_close(&c);
            dit_next(&it[k], &S[k]);
        }
        if (df) sw_term_end(&w, df);
        if (w.post.err) goto fail;
    }
    for (size_t k = 0; k < K; k++) {
        Rd kr; rd_file(&kr, ft->fd, S[k].keys_off, S[k].keys_off + S[k].keys_len, 65536);
        for (uint64_t idx = 0; idx < S[k].count; idx++) {
            uint64_t kl1 = rd_vi(&kr);
            if (kr.err) { rd_close(&kr); goto fail; }
            if (!kl1) { sw_key(&w, NULL, 0, 1); continue; }
            size_t kl = (size_t)(kl1 - 1);
            if (kl + 1 > kcap) { kcap = kl + 64; uint8_t *q = realloc(kbuf, kcap); if (!q) { rd_close(&kr); errno = ENOMEM; goto fail; } kbuf = q; }
            if (rd_read(&kr, kbuf, kl) < 0) { rd_close(&kr); goto fail; }
            if (is_deleted(ft, S[k].first_id + idx)) sw_key(&w, NULL, 0, 1);
            else sw_key(&w, (const char *)kbuf, kl, 0);
        }
        rd_close(&kr);
    }
    {
        Seg ns;
        if (sw_finish(&w, &ns) < 0) goto fail_nofinish;
        ns.first_id = first; ns.level = maxlvl + 1;
        if (ns.count != total) { errno = EIO; goto fail_nofinish; }
        S[0] = ns;
        memmove(S + 1, S + K, (ft->nseg - j - 1) * sizeof *S);
        ft->nseg -= K - 1;
        ft->garbage += garbage;
        /* ids inside the merged range are physically gone now */
        size_t o = 0;
        for (size_t q = 0; q < ft->ndel; q++) if (ft->del[q] < first || ft->del[q] >= first + total) ft->del[o++] = ft->del[q];
        ft->ndel = o;
        ft->file_end = ns.end;
        rc = 0;
    }
fail_nofinish:
    for (size_t k = 0; k < K; k++) rd_close(&it[k].rd);
    free(it); free(kbuf);
    return rc;
fail:
    if (errno == 0) errno = EIO;
    sw_abort(&w);
    for (size_t k = 0; k < K; k++) rd_close(&it[k].rd);
    free(it); free(kbuf);
    return -1;
}

static int cmp_memterm(const void *a, const void *b) {
    const MemTerm *x = *(MemTerm *const *)a, *y = *(MemTerm *const *)b;
    return x->hash < y->hash ? -1 : x->hash > y->hash;
}

static int ft_write_mem_segment(FT *ft) {
    MemSeg *m = ft->mem;
    SegW w;
    if (sw_begin(&w, ft) < 0) { sw_abort(&w); errno = EIO; return -1; }
    MemTerm **terms = malloc((m->nterms ? m->nterms : 1) * sizeof *terms);
    if (!terms) { sw_abort(&w); errno = ENOMEM; return -1; }
    size_t n = 0;
    for (size_t i = 0; i < m->cap; i++) if (m->tab[i]) terms[n++] = m->tab[i];
    qsort(terms, n, sizeof *terms, cmp_memterm);
    for (size_t i = 0; i < n; i++) {
        sw_term_begin(&w, terms[i]->hash, terms[i]->docs_only);
        out_put(&w.post, terms[i]->b.p, terms[i]->b.n);
        sw_term_end(&w, terms[i]->df);
    }
    free(terms);
    for (uint64_t d = 0; d < m->ndocs; d++) sw_key(&w, m->keys[d], strlen(m->keys[d]), 0);
    Seg ns;
    if (sw_finish(&w, &ns) < 0) return -1;
    ns.first_id = ft->next_doc_id; ns.level = 0;
    Seg *segs = realloc(ft->segs, (ft->nseg + 1) * sizeof *segs);
    if (!segs) { errno = ENOMEM; return -1; }
    ft->segs = segs; ft->segs[ft->nseg++] = ns;
    ft->file_end = ns.end;
    /* documents removed while still in RAM become ordinary deleted ids */
    uint64_t *ids = malloc((m->ndead ? m->ndead : 1) * sizeof *ids); size_t ni = 0;
    if (!ids) { errno = ENOMEM; return -1; }
    for (uint64_t d = 0; d < m->ndocs; d++) if (m->dead[d]) ids[ni++] = ft->next_doc_id + d;
    int rc = merge_ids(&ft->pdel, &ft->npdel, ids, ni);
    free(ids);
    ft->next_doc_id += m->ndocs;
    mem_clear(m);
    return rc;
}

static int ft_rewrite(FT *ft) {
    size_t tl = strlen(ft->path) + 32;
    char *tmp = malloc(tl);
    if (!tmp) { errno = ENOMEM; return -1; }
    snprintf(tmp, tl, "%s.tmp.%d", ft->path, os_pid());
    unsigned mode = os_fmode(ft->fd);
    int nfd = os_open(tmp, 1);
    if (nfd < 0) { free(tmp); return -1; }
    os_chmod(nfd, mode);
    ft_flock(nfd, LOCK_EX);
    Seg *ns = malloc((ft->nseg ? ft->nseg : 1) * sizeof *ns);
    uint8_t *buf = malloc(1 << 20);
    int ok = ns && buf;
    uint64_t pos = HDR_SIZE;
    for (size_t i = 0; ok && i < ft->nseg; i++) {
        Seg s = ft->segs[i];
        uint64_t len = s.end - s.post_off, done = 0;
        while (ok && done < len) {
            size_t k = len - done > (1 << 20) ? (1 << 20) : (size_t)(len - done);
            if (pread_all(ft->fd, buf, k, s.post_off + done) < 0 || pwrite_all(nfd, buf, k, pos + done) < 0) ok = 0;
            done += k;
        }
        uint64_t sh = s.post_off - pos;   /* subtract */
        s.post_off -= sh; s.keys_off -= sh; s.kidx_off -= sh; s.dict_off -= sh; s.sparse_off -= sh; s.end -= sh;
        ns[i] = s; pos += len;
    }
    free(buf);
    Seg *old = ft->segs;
    if (ok) {
        ft->segs = ns;
        if (write_commit(ft, nfd, pos, 0) < 0) { ft->segs = old; ft->loaded = 0; ok = 0; }
    }
    if (!ok) { int e = errno; os_close(nfd); os_unlink(tmp); free(tmp); free(ns); errno = e ? e : EIO; return -1; }
    if (os_replace(nfd, tmp, ft->path) < 0) {
        int e = errno; ft->segs = old; ft->loaded = 0; os_close(nfd); os_unlink(tmp); free(tmp); free(ns); errno = e;
#ifdef _WIN32
        return 0;   /* committed already; compaction is only an optimisation and could not replace the open file */
#else
        return -1;
#endif
    }
    free(old); free(tmp);
    os_close(ft->fd);      /* drops our lock on the old inode; waiters notice the replacement */
    ft->fd = nfd;
    return 0;
}

static int ft_flush_locked(FT *ft, int optimize) {
    MemSeg *m = ft->mem;
    if (!m->ndocs && !ft->npdel && !optimize) return 0;
    int64_t end = os_size(ft->fd);
    if (end < 0) return -1;
    ft->file_end = (uint64_t)end;
    uint64_t old_dir = ft->dir_len;
    if (m->ndocs && ft_write_mem_segment(ft) < 0) return -1;
    if (merge_ids(&ft->del, &ft->ndel, ft->pdel, ft->npdel) < 0) return -1;
    free(ft->pdel); ft->pdel = NULL; ft->npdel = 0;
    for (;;) {
        size_t n = ft->nseg;
        if (optimize) { if (n >= 2 && ft_merge(ft, 0, n - 1) < 0) return -1; break; }
        if (n < MERGE_FACTOR) break;
        uint64_t L = ft->segs[n - 1].level; size_t c = 0;
        while (c < n && ft->segs[n - 1 - c].level == L) c++;
        if (c < MERGE_FACTOR) break;
        if (ft_merge(ft, n - MERGE_FACTOR, n - 1) < 0) return -1;
    }
    if (write_commit(ft, ft->fd, ft->file_end, ft->garbage + old_dir) < 0) return -1;
    if (optimize ? ft->garbage > 0 : (ft->garbage > ((uint64_t)16 << 20) && ft->garbage * 2 > ft->file_end))
        if (ft_rewrite(ft) < 0) return -1;
    return 0;
}

/* ======================================================================== */
/* Public API: lifecycle, add, remove                                       */
/* ======================================================================== */

static int lang_find(const char *name) {
    for (size_t i = 0; i < NLANG; i++)
        if (!strcasecmp(name, LANGS[i].name) || (LANGS[i].alias[0] && !strcasecmp(name, LANGS[i].alias))) return (int)i;
    return -1;
}

fulltext *fulltext_new(const char *path, const char *language, unsigned flags) {
    if (!path) { errno = EINVAL; return NULL; }
    FT *ft = calloc(1, sizeof *ft);
    if (!ft) return NULL;
    ft->lang_req = -1;
    if (language) {
        ft->lang_req = lang_find(language);
        if (ft->lang_req < 0) { free(ft); errno = EINVAL; return NULL; }
    }
    ft->path = strdup(path); ft->flags = flags; ft->fd = -1; ft->mem_limit = (size_t)64 << 20;
    ft->mem = mem_new();
    ft_mutex_init(&ft->mu);
    if (!ft->path || !ft->mem || ft_lock(ft, 0) < 0) {
        int e = errno ? errno : ENOMEM;
        if (ft->fd >= 0) os_close(ft->fd);
        free(ft->path); mem_free(ft->mem); ft_free_dir(ft); ft_mutex_destroy(&ft->mu); free(ft);
        errno = e; return NULL;
    }
    ft_unlock(ft);
    return ft;
}

void fulltext_set_memory_limit(fulltext *ft, size_t bytes) {
    ft_mutex_lock(&ft->mu); ft->mem_limit = bytes; ft_mutex_unlock(&ft->mu);
}

static int flush_now(FT *ft, int optimize) {
    if (!optimize && !ft->mem->ndocs && !ft->npdel) return 0;
    if (ft_lock(ft, 1) < 0) return -1;
    int rc = ft_flush_locked(ft, optimize), e = errno;
    ft_unlock(ft);
    errno = e;
    return rc;
}

static int add_or_update(FT *ft, const char *text, const char *key);

int fulltext_add(fulltext *ft, const char *text, const char *key) {
    if (!ft || !key || strlen(key) > MAX_KEY || !*key) { errno = EINVAL; return -1; }
    if (ft->flags & FULLTEXT_UPDATE_OR_ADD) return add_or_update(ft, text, key);
    ft_mutex_lock(&ft->mu);
    int rc = mem_add(ft, text ? text : "", key);
    if (rc == 0 && ((ft->flags & FULLTEXT_REOPEN) || ft->mem->bytes >= ft->mem_limit || ft->mem->ndocs >= (1u << 22)))
        rc = flush_now(ft, 0);
    ft_mutex_unlock(&ft->mu);
    return rc;
}

static void mem_as_seg(FT *ft, Seg *s) {
    memset(s, 0, sizeof *s); s->mem = ft->mem; s->first_id = ft->next_doc_id; s->count = s->ndocs = ft->mem->ndocs;
}

/* Marks every live document of `key` as removed (pending until the next commit). The caller holds ft->mu and
 * the file lock.  `keep` is the local RAM index of a document that must not be touched (NO_DOC for none).
 * Returns the number of documents removed or -1; *nids = how many of them were already on disk. */
static int remove_locked(FT *ft, const char *key, uint64_t keep, size_t *nids) {
    int rc = -1;
    uint64_t kh = hash_bytes(key, strlen(key), SEED_KEY);
    uint64_t *ids = NULL; size_t ni = 0, cap = 0; int removed = 0, err = 0;
    for (size_t si = 0; si <= ft->nseg && !err; si++) {
        Seg ms, *s;
        if (si < ft->nseg) s = &ft->segs[si]; else { mem_as_seg(ft, &ms); s = &ms; }
        TermRef t;
        if (!seg_lookup(ft, s, kh, &t)) continue;
        Cur c;
        if (cur_open(&c, ft, s, &t, 0) < 0) { err = 1; break; }
        for (uint64_t d = cur_next(&c); d != NO_DOC; d = cur_next(&c)) {
            if (s->mem) {
                uint64_t l = d - s->first_id;
                if (l != keep && !s->mem->dead[l] && !strcmp(s->mem->keys[l], key)) { s->mem->dead[l] = 1; s->mem->ndead++; removed++; }
            } else {
                if (is_deleted(ft, d)) continue;
                char *k = seg_key(ft, s, d);
                if (k && !strcmp(k, key)) {
                    if (ni == cap) { cap = cap ? cap * 2 : 64; uint64_t *q = realloc(ids, cap * sizeof *q); if (!q) { err = 1; free(k); break; } ids = q; }
                    ids[ni++] = d;
                }
                free(k);
            }
        }
        if (c.rd.err) err = 1;
        cur_close(&c);
    }
    if (!err && merge_ids(&ft->pdel, &ft->npdel, ids, ni) == 0) {
        removed += (int)ni; rc = removed;
        if (nids) *nids = ni;
    } else if (err && !errno) errno = EIO;
    free(ids);
    return rc;
}

int fulltext_remove(fulltext *ft, const char *key) {
    if (!ft || !key || !*key) { errno = EINVAL; return -1; }
    ft_mutex_lock(&ft->mu);
    int reopen = (ft->flags & FULLTEXT_REOPEN) != 0, rc = -1;
    if (ft_lock(ft, reopen) < 0) { ft_mutex_unlock(&ft->mu); return -1; }
    size_t ni = 0;
    rc = remove_locked(ft, key, NO_DOC, &ni);
    if (rc >= 0 && reopen && ni && ft_flush_locked(ft, 0) < 0) rc = -1;
    int e = errno;
    ft_unlock(ft);
    ft_mutex_unlock(&ft->mu);
    errno = e;
    return rc;
}

static int add_or_update(FT *ft, const char *text, const char *key) {
    ft_mutex_lock(&ft->mu);
    int reopen = (ft->flags & FULLTEXT_REOPEN) != 0, rc = -1;
    /* 1. the new version first, so that a failure never loses the old one */
    if (mem_add(ft, text ? text : "", key) < 0) { ft_mutex_unlock(&ft->mu); return -1; }
    uint64_t fresh = ft->mem->ndocs - 1;
    /* 2. remove every older document with this key, except the new one (same lock: atomic for other processes in REOPEN mode) */
    if (ft_lock(ft, reopen) < 0) {
        int e = errno;
        ft->mem->dead[fresh] = 1; ft->mem->ndead++;
        ft_mutex_unlock(&ft->mu); errno = e; return -1;
    }
    rc = remove_locked(ft, key, fresh, NULL);
    if (rc < 0) { ft->mem->dead[fresh] = 1; ft->mem->ndead++; }       /* roll back the add */
    else if (reopen && ft_flush_locked(ft, 0) < 0) rc = -1;            /* removal + add in one commit */
    int e = errno;
    ft_unlock(ft);
    if (rc >= 0 && !reopen && (ft->mem->bytes >= ft->mem_limit || ft->mem->ndocs >= (1u << 22))) rc = flush_now(ft, 0);
    if (rc < 0) e = errno;
    ft_mutex_unlock(&ft->mu);
    errno = e;
    return rc < 0 ? -1 : 0;
}

int fulltext_flush(fulltext *ft) {
    if (!ft) { errno = EINVAL; return -1; }
    ft_mutex_lock(&ft->mu);
    int rc = flush_now(ft, 0);
    ft_mutex_unlock(&ft->mu);
    return rc;
}

int fulltext_optimize(fulltext *ft) {
    if (!ft) { errno = EINVAL; return -1; }
    ft_mutex_lock(&ft->mu);
    int rc = flush_now(ft, 1);
    ft_mutex_unlock(&ft->mu);
    return rc;
}

void fulltext_free(fulltext *ft) {
    if (!ft) return;
    fulltext_flush(ft);
    if (ft->fd >= 0) os_close(ft->fd);
    free(ft->path); mem_free(ft->mem); ft_free_dir(ft); free(ft->pdel);
    ft_mutex_destroy(&ft->mu);
    free(ft);
}

/* ======================================================================== */
/* Search                                                                   */
/* ======================================================================== */

typedef struct { int type; size_t nt; uint64_t *h; uint64_t *df; double w; } QC;   /* type 0 should, 1 must, 2 not */
typedef struct { QC *c; size_t n, cap; } Query;
typedef struct { uint64_t *h; size_t n, cap; } HVec;
static void hv_cb(void *ctx, uint64_t h, uint32_t pos) {
    HVec *v = ctx; (void)pos;
    if (v->n == v->cap) { size_t c = v->cap ? v->cap * 2 : 8; uint64_t *q = realloc(v->h, c * sizeof *q); if (!q) return; v->h = q; v->cap = c; }
    v->h[v->n++] = h;
}
static int is_sp(char c) { return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\f' || c == '\v'; }

static int parse_query(FT *ft, const char *q, Query *Q) {
    size_t i = 0, n = strlen(q);
    while (i < n) {
        while (i < n && is_sp(q[i])) i++;
        if (i >= n) break;
        int type = 0;
        if ((q[i] == '+' || q[i] == '-') && i + 1 < n && !is_sp(q[i + 1])) { type = q[i] == '+' ? 1 : 2; i++; }
        size_t s, e;
        if (q[i] == '"') { i++; s = i; while (i < n && q[i] != '"') i++; e = i; if (i < n) i++; }
        else { s = i; while (i < n && !is_sp(q[i]) && q[i] != '"') i++; e = i; }
        HVec v = {0};
        ft_tokenize(ft->L, q + s, e - s, hv_cb, &v);
        if (!v.n) { free(v.h); continue; }
        if (v.n > MAX_PHRASE) v.n = MAX_PHRASE;
        if (Q->n == Q->cap) {
            size_t c = Q->cap ? Q->cap * 2 : 8; QC *qq = realloc(Q->c, c * sizeof *qq);
            if (!qq) { free(v.h); return -1; }
            Q->c = qq; Q->cap = c;
        }
        QC *qc = &Q->c[Q->n++];
        qc->type = type; qc->nt = v.n; qc->h = v.h; qc->w = 0;
        qc->df = calloc(v.n, sizeof *qc->df);
        if (!qc->df) return -1;
    }
    return 0;
}
static void query_free(Query *Q) { for (size_t i = 0; i < Q->n; i++) { free(Q->c[i].h); free(Q->c[i].df); } free(Q->c); }

typedef struct { double score; uint64_t id; uint32_t seg; } Hit;
typedef struct { Hit *a; size_t n, cap, K; uint64_t total; int err; } Heap;
static int hit_worse(const Hit *a, const Hit *b) { return a->score < b->score || (a->score == b->score && a->id > b->id); }
static void heap_add(Heap *hp, double score, uint64_t id, uint32_t seg) {
    hp->total++;
    if (!hp->K) return;
    Hit h = {score, id, seg};
    if (hp->n < hp->K) {
        if (hp->n == hp->cap) {
            size_t c = hp->cap ? hp->cap * 2 : 64; Hit *q = realloc(hp->a, c * sizeof *q);
            if (!q) { hp->err = 1; return; }
            hp->a = q; hp->cap = c;
        }
        size_t i = hp->n++;
        hp->a[i] = h;
        while (i > 0) { size_t p = (i - 1) / 2; if (!hit_worse(&hp->a[i], &hp->a[p])) break; Hit t = hp->a[i]; hp->a[i] = hp->a[p]; hp->a[p] = t; i = p; }
    } else if (hit_worse(&hp->a[0], &h)) {
        hp->a[0] = h;
        size_t i = 0;
        for (;;) {
            size_t l = 2 * i + 1, r = l + 1, m = i;
            if (l < hp->n && hit_worse(&hp->a[l], &hp->a[m])) m = l;
            if (r < hp->n && hit_worse(&hp->a[r], &hp->a[m])) m = r;
            if (m == i) break;
            Hit t = hp->a[i]; hp->a[i] = hp->a[m]; hp->a[m] = t; i = m;
        }
    }
}
static int cmp_hit(const void *a, const void *b) {
    if (hit_worse(a, b)) return 1;
    if (hit_worse(b, a)) return -1;
    return 0;
}

/* runtime clause for one segment */
typedef struct { int type; size_t nt; Cur *c; size_t nopen; int dead, valid; uint64_t doc; uint32_t tf; size_t *ix; double w; } RC;

static uint32_t phrase_count(RC *r) {
    Cur *c = r->c; uint32_t cnt = 0;
    for (size_t i = 1; i < r->nt; i++) r->ix[i] = 0;
    for (uint32_t a = 0; a < c[0].tf; a++) {
        uint32_t p = c[0].pos[a]; int ok = 1;
        for (size_t i = 1; i < r->nt; i++) {
            uint32_t want = p + (uint32_t)i; size_t k = r->ix[i];
            while (k < c[i].tf && c[i].pos[k] < want) k++;
            r->ix[i] = k;
            if (k >= c[i].tf) return cnt;
            if (c[i].pos[k] != want) { ok = 0; break; }
        }
        if (ok) cnt++;
    }
    return cnt;
}
static uint64_t clause_seek(RC *r, uint64_t target) {
    if (r->valid && r->doc >= target) return r->doc;
    uint64_t cand = target;
    for (;;) {
        int again = 0;
        for (size_t i = 0; i < r->nt; i++) {
            uint64_t d = cur_seek(&r->c[i], cand);
            if (d == NO_DOC) { r->valid = 1; r->doc = NO_DOC; return NO_DOC; }
            if (d > cand) { cand = d; again = 1; break; }
        }
        if (again) continue;
        if (r->nt == 1) { r->tf = r->c[0].tf; r->valid = 1; r->doc = cand; return cand; }
        uint32_t f = phrase_count(r);
        if (f) { r->tf = f; r->valid = 1; r->doc = cand; return cand; }
        cand++;
    }
}
static double tf_score(uint32_t tf) { return (double)tf * 2.2 / ((double)tf + 1.2); }

static int doc_alive(FT *ft, const Seg *s, uint64_t gid) {
    if (s->mem) return !s->mem->dead[gid - s->first_id];
    return !is_deleted(ft, gid);
}

static int eval_seg(FT *ft, const Query *Q, const Seg *seg, uint32_t segidx, Heap *hp) {
    size_t nc = Q->n; int skip = 0, rc = 0;
    RC *rc_ = calloc(nc, sizeof *rc_);
    RC **M = malloc(nc * sizeof *M), **S = malloc(nc * sizeof *S), **N = malloc(nc * sizeof *N);
    size_t nm = 0, ns = 0, nn = 0;
    if (!rc_ || !M || !S || !N) { free(rc_); free(M); free(S); free(N); return -1; }
    for (size_t ci = 0; ci < nc && !skip; ci++) {
        const QC *q = &Q->c[ci]; RC *r = &rc_[ci];
        r->type = q->type; r->nt = q->nt; r->w = q->w;
        r->c = calloc(q->nt, sizeof *r->c); r->ix = calloc(q->nt, sizeof *r->ix);
        if (!r->c || !r->ix) { rc = -1; skip = 1; break; }
        for (size_t t = 0; t < q->nt; t++) {
            TermRef ref;
            if (!seg_lookup(ft, seg, q->h[t], &ref)) { r->dead = 1; break; }
            if (cur_open(&r->c[t], ft, seg, &ref, q->nt > 1) < 0) { rc = -1; skip = 1; break; }
            r->nopen++;
        }
        if (r->dead && q->type == 1) skip = 1;
    }
    if (!skip) {
        for (size_t ci = 0; ci < nc; ci++) {
            RC *r = &rc_[ci];
            if (r->dead) continue;
            if (r->type == 1) M[nm++] = r; else if (r->type == 0) S[ns++] = r; else N[nn++] = r;
        }
        uint64_t cand = 0;
#define CHECK_AND_SCORE(DOC, FROMMUST) do { \
            int ok = doc_alive(ft, seg, (DOC)); \
            for (size_t i = 0; ok && i < nn; i++) if (clause_seek(N[i], (DOC)) == (DOC)) ok = 0; \
            if (ok) { \
                double sc = 0; \
                for (size_t i = 0; i < nm; i++) sc += M[i]->w * tf_score(M[i]->tf); \
                for (size_t i = 0; i < ns; i++) if (clause_seek(S[i], (DOC)) == (DOC)) sc += S[i]->w * tf_score(S[i]->tf); \
                heap_add(hp, sc, (DOC), segidx); \
            } } while (0)
        if (nm) {
            for (;;) {
                int again;
                do {
                    again = 0;
                    for (size_t i = 0; i < nm; i++) {
                        uint64_t d = clause_seek(M[i], cand);
                        if (d == NO_DOC) goto done;
                        if (d > cand) { cand = d; again = 1; break; }
                    }
                } while (again);
                CHECK_AND_SCORE(cand, 1);
                cand++;
            }
        } else if (ns) {
            for (;;) {
                uint64_t m = NO_DOC;
                for (size_t i = 0; i < ns; i++) { uint64_t d = clause_seek(S[i], cand); if (d < m) m = d; }
                if (m == NO_DOC) break;
                int ok = doc_alive(ft, seg, m);
                for (size_t i = 0; ok && i < nn; i++) if (clause_seek(N[i], m) == m) ok = 0;
                if (ok) {
                    double sc = 0;
                    for (size_t i = 0; i < ns; i++) if (S[i]->doc == m) sc += S[i]->w * tf_score(S[i]->tf);
                    heap_add(hp, sc, m, segidx);
                }
                cand = m + 1;
            }
        }
#undef CHECK_AND_SCORE
    }
done:
    for (size_t ci = 0; ci < nc; ci++) {
        RC *r = &rc_[ci];
        for (size_t t = 0; t < r->nopen; t++) { if (r->c[t].rd.err) rc = -1; cur_close(&r->c[t]); }
        free(r->c); free(r->ix);
    }
    free(rc_); free(M); free(S); free(N);
    return rc;
}

fulltext_results *fulltext_search(fulltext *ft, const char *query, uint64_t start, uint64_t len) {
    if (!ft || !query) { errno = EINVAL; return NULL; }
    ft_mutex_lock(&ft->mu);
    fulltext_results *res = NULL;
    Query Q = {0}; Heap hp = {0};
    if (ft_lock(ft, 0) < 0) { ft_mutex_unlock(&ft->mu); return NULL; }
    if (parse_query(ft, query, &Q) < 0) { errno = ENOMEM; goto out; }

    Seg ms; mem_as_seg(ft, &ms);
    size_t nseg = ft->nseg;
    uint64_t N = ms.ndocs;
    for (size_t i = 0; i < nseg; i++) N += ft->segs[i].ndocs;
    for (size_t ci = 0; ci < Q.n; ci++)
        for (size_t t = 0; t < Q.c[ci].nt; t++)
            for (size_t si = 0; si <= nseg; si++) {
                TermRef ref;
                if (seg_lookup(ft, si < nseg ? &ft->segs[si] : &ms, Q.c[ci].h[t], &ref)) Q.c[ci].df[t] += ref.df;
            }
    for (size_t ci = 0; ci < Q.n; ci++) {
        double w = 0;
        for (size_t t = 0; t < Q.c[ci].nt; t++) {
            double df = (double)Q.c[ci].df[t], n = (double)(N > Q.c[ci].df[t] ? N : Q.c[ci].df[t]);
            w += log(1.0 + (n - df + 0.5) / (df + 0.5));
        }
        Q.c[ci].w = w;
    }
    hp.K = (start > UINT64_MAX - len) ? SIZE_MAX / sizeof(Hit) / 2 : (size_t)(start + len);
    for (size_t si = 0; si <= nseg; si++) {
        if (eval_seg(ft, &Q, si < nseg ? &ft->segs[si] : &ms, (uint32_t)si, &hp) < 0 || hp.err) { if (!errno) errno = EIO; goto out; }
    }
    qsort(hp.a, hp.n, sizeof *hp.a, cmp_hit);
    res = calloc(1, sizeof *res);
    if (!res) goto out;
    res->total = hp.total;
    size_t from = start < hp.n ? (size_t)start : hp.n, to = hp.n;
    if (len < to - from) to = from + (size_t)len;
    size_t cnt = to - from;
    res->keys = calloc(cnt ? cnt : 1, sizeof *res->keys); res->scores = calloc(cnt ? cnt : 1, sizeof *res->scores);
    if (!res->keys || !res->scores) { fulltext_results_free(res); res = NULL; errno = ENOMEM; goto out; }
    for (size_t i = 0; i < cnt; i++) {
        const Hit *h = &hp.a[from + i];
        char *k = seg_key(ft, h->seg < nseg ? &ft->segs[h->seg] : &ms, h->id);
        if (!k) k = strdup("");
        if (!k) { fulltext_results_free(res); res = NULL; errno = ENOMEM; goto out; }
        res->keys[i] = k; res->scores[i] = h->score; res->count++;
    }
out:;
    int e = errno;
    free(hp.a); query_free(&Q);
    ft_unlock(ft);
    ft_mutex_unlock(&ft->mu);
    errno = e;
    return res;
}

void fulltext_results_free(fulltext_results *r) {
    if (!r) return;
    for (size_t i = 0; i < r->count; i++) free(r->keys[i]);
    free(r->keys); free(r->scores); free(r);
}
