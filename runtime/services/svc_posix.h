/* SPDX-License-Identifier: GPL-3.0-or-later
 * macOS and Linux: the few Win32 calls the services area uses that plat_posix.h does not have (INIT_ONCE, INI reads,
 * _fullpath, rand_s, the _s string functions). Header-only and static, so it adds nothing to Windows builds (it is empty
 * there) and nothing to plat_posix.h's names: each block steps aside if plat_posix.h gains the name later. */
#ifndef STRIKERS_SVC_POSIX_H
#define STRIKERS_SVC_POSIX_H
#include "plat.h"
#ifdef PLAT_POSIX
#include <ctype.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#ifdef PLAT_LINUX
#include <sys/random.h>
#endif

/* INIT_ONCE: as on Windows, a callback that returns FALSE leaves the once not done (the next caller runs it again) */
#ifndef INIT_ONCE_STATIC_INIT
typedef struct { volatile LONG state; } INIT_ONCE, *PINIT_ONCE;   /* 0 not run, 1 running, 2 done */
#define INIT_ONCE_STATIC_INIT {0}
typedef BOOL (*PINIT_ONCE_FN)(PINIT_ONCE, void *, void **);
static inline BOOL svc_init_once(PINIT_ONCE o, PINIT_ONCE_FN fn, void *param, void **ctx) {
    for (;;) {
        LONG s = InterlockedCompareExchange(&o->state, 1, 0);
        if (s == 2) return TRUE;
        if (s == 0) { BOOL ok = fn(o, param, ctx); InterlockedExchange(&o->state, ok ? 2 : 0); return ok; }
        Sleep(1);                                  /* another thread runs it: wait for its answer */
    }
}
#define InitOnceExecuteOnce(o, fn, p, ctx) svc_init_once((o), (PINIT_ONCE_FN)(fn), (p), (void **)(ctx))
#endif
#ifndef _strtoui64
#define _strtoui64 strtoull
#endif
#ifndef strtok_s
#define strtok_s strtok_r
#endif
#ifndef strncat_s
/* strncat_s(dst, size, src, _TRUNCATE): appends what fits, always terminated */
static inline int svc_strncat_s(char *d, size_t n, const char *s, size_t count) {
    size_t used = strnlen(d, n), room = used < n ? n - used - 1 : 0, len = strlen(s);
    if (count != (size_t)-1 && count < len) len = count;
    if (len > room) len = room;
    memcpy(d + used, s, len); d[used + len] = 0;
    return 0;
}
#define strncat_s svc_strncat_s
#endif
#ifndef SecureZeroMemory
static inline void svc_zero(void *p, size_t n) { volatile unsigned char *b = (volatile unsigned char *)p; while (n--) *b++ = 0; }
#define SecureZeroMemory svc_zero
#endif

/* rand_s / BCryptGenRandom: the system's CSPRNG (arc4random on macOS, getrandom on Linux, /dev/urandom before them) */
static inline int svc_random_bytes(void *out, size_t n) {
#ifdef PLAT_MACOS
    arc4random_buf(out, n); return 0;
#else
    unsigned char *p = (unsigned char *)out;
    while (n) {
        ssize_t got = getrandom(p, n, 0);
        if (got < 0) {
            if (errno == EINTR) continue;
            FILE *f = fopen("/dev/urandom", "rb");
            if (!f) return -1;
            size_t r = fread(p, 1, n, f); fclose(f);
            return r == n ? 0 : -1;
        }
        p += got; n -= (size_t)got;
    }
    return 0;
#endif
}
static inline int svc_rand_s(unsigned int *v) { return svc_random_bytes(v, sizeof *v) ? 22 : 0; }
#define rand_s svc_rand_s

/* Drive checks: POSIX paths have no drive letters and no UNC form, so nothing is "remote" by its letter */
#ifndef DRIVE_REMOTE
#define DRIVE_REMOTE 4
static inline UINT svc_drive_type(const char *root) { (void)root; return 3; /* DRIVE_FIXED */ }
#define GetDriveTypeA svc_drive_type
#endif

/* _fullpath: an absolute, lexically normalised path (the file need not exist, as on Windows). '\\' is taken as '/'. */
static inline char *svc_fullpath(char *out, const char *path, size_t cap) {
    char tmp[MAX_PATH * 2];
    if (!path || !out || !cap) return NULL;
    if (path[0] == '/' || path[0] == '\\') snprintf(tmp, sizeof tmp, "%s", path);
    else { char cwd[MAX_PATH]; if (!getcwd(cwd, sizeof cwd)) return NULL; snprintf(tmp, sizeof tmp, "%s/%s", cwd, path); }
    for (char *p = tmp; *p; p++) if (*p == '\\') *p = '/';
    size_t n = 0; char *res = out; const char *s = tmp;
    while (*s) {
        while (*s == '/') s++;
        if (!*s) break;
        const char *e = s; while (*e && *e != '/') e++;
        size_t len = (size_t)(e - s);
        if (len == 1 && s[0] == '.') {}
        else if (len == 2 && s[0] == '.' && s[1] == '.') { while (n && res[n - 1] != '/') n--; if (n) n--; }
        else { if (n + 1 + len + 1 > cap) return NULL; res[n++] = '/'; memcpy(res + n, s, len); n += len; }
        s = e;
    }
    if (!n) { if (cap < 2) return NULL; res[n++] = '/'; }
    res[n] = 0;
    return out;
}
#ifndef _fullpath
#define _fullpath(out, path, cap) svc_fullpath((out), (path), (cap))
#endif

/* GetPrivateProfileStringA: [section] key = value, names compared without case, the value trimmed and one pair of
 * surrounding quotes removed, as Windows does. Lines starting with ';' or '#' are comments. Returns the length copied. */
static inline DWORD svc_ini_string(const char *section, const char *key, const char *def, char *out, DWORD cap, const char *file) {
    if (!out || !cap) return 0;
    snprintf(out, cap, "%s", def ? def : "");
    if (!file || !section || !key) return (DWORD)strlen(out);
    char path[MAX_PATH]; snprintf(path, sizeof path, "%s", file);
    for (char *p = path; *p; p++) if (*p == '\\') *p = '/';
    FILE *f = fopen(path, "rb");
    if (!f) return (DWORD)strlen(out);
    char line[2048]; int in = 0;
    while (fgets(line, sizeof line, f)) {
        char *s = line, *e;
        if ((unsigned char)s[0] == 0xef && (unsigned char)s[1] == 0xbb && (unsigned char)s[2] == 0xbf) s += 3;  /* UTF-8 BOM */
        while (isspace((unsigned char)*s)) s++;
        e = s + strlen(s); while (e > s && isspace((unsigned char)e[-1])) *--e = 0;
        if (!*s || *s == ';' || *s == '#') continue;
        if (*s == '[') { char *close = strchr(s, ']'); if (close) { *close = 0; in = !strcasecmp(s + 1, section); } continue; }
        if (!in) continue;
        char *eq = strchr(s, '=');
        if (!eq) continue;
        char *k = eq; while (k > s && isspace((unsigned char)k[-1])) k--;
        *k = 0;
        if (strcasecmp(s, key)) continue;
        char *v = eq + 1; while (isspace((unsigned char)*v)) v++;
        size_t len = strlen(v);
        if (len >= 2 && ((v[0] == '"' && v[len - 1] == '"') || (v[0] == '\'' && v[len - 1] == '\''))) { v[len - 1] = 0; v++; }
        snprintf(out, cap, "%s", v);
        break;
    }
    fclose(f);
    return (DWORD)strlen(out);
}
#define GetPrivateProfileStringA svc_ini_string

/* The folder of the running program (no trailing '/'), for paths Windows builds from GetModuleFileNameA and '\\' */
static inline void svc_exe_dir(char *out, size_t cap) {
    char exe[MAX_PATH] = "";
    GetModuleFileNameA(NULL, exe, sizeof exe);
    char *s = strrchr(exe, '/');
    if (s) *s = 0; else snprintf(exe, sizeof exe, ".");
    snprintf(out, cap, "%s", exe);
}
#endif /* PLAT_POSIX */
#endif
