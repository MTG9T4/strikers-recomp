/* SPDX-License-Identifier: GPL-3.0-or-later
 * macOS and Linux: stand-ins for the Win32 window, keyboard and shell calls of the graphics files (runtime/gfx), so their
 * Windows code reads the same on every system. Include after "plat.h"; never on Windows.
 *
 * The window is display.c's SDL window and an HWND is its SDL_Window pointer (display_hwnd()). The functions behind these
 * names are in display.c (display_sdl.inc). Anything that changes the window runs on the main thread there, because macOS's
 * AppKit takes window calls from the main thread only; the queries below are answered from state the main thread keeps.
 *
 * Keys stay Windows virtual-key codes everywhere (strikers.ini stores them: key.ACTION = 0x5A, ...); GetAsyncKeyState maps a
 * code to SDL's scancode and reads SDL's keyboard state (the main thread keeps it current). Other port areas may include this
 * header for the same calls (input: GetAsyncKeyState / GetForegroundWindow; nnmisc.c and save_import.c: GetForegroundWindow,
 * PostMessageA(display_hwnd(), WM_CLOSE, 0, 0)). */
#ifndef STRIKERS_GFX_POSIX_H
#define STRIKERS_GFX_POSIX_H
#ifdef _WIN32
#error "gfx_posix.h is for macOS and Linux"
#endif
#include "plat.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>
#include <errno.h>
#include <sys/stat.h>
#include <sys/resource.h>
#ifdef PLAT_MACOS
#include <mach/mach.h>
#endif
#ifdef __cplusplus
extern "C" {
#endif

/* ---- window types and messages */
typedef void *HWND;
typedef void *HMONITOR;
typedef uintptr_t WPARAM;
typedef intptr_t LPARAM;
typedef intptr_t LRESULT;
typedef int16_t SHORT;
#ifndef PLAT_HAVE_RECT
#define PLAT_HAVE_RECT 1
typedef struct { LONG left, top, right, bottom; } RECT;
typedef struct { LONG x, y; } POINT;
#endif
#define WM_CLOSE 0x0010u
#define WM_APP 0x8000u

/* ---- Windows virtual-key codes (the values strikers.ini stores) */
#define VK_LBUTTON 0x01
#define VK_RBUTTON 0x02
#define VK_MBUTTON 0x04
#define VK_BACK 0x08
#define VK_TAB 0x09
#define VK_RETURN 0x0D
#define VK_SHIFT 0x10
#define VK_CONTROL 0x11
#define VK_MENU 0x12
#define VK_PAUSE 0x13
#define VK_CAPITAL 0x14
#define VK_ESCAPE 0x1B
#define VK_SPACE 0x20
#define VK_PRIOR 0x21
#define VK_NEXT 0x22
#define VK_END 0x23
#define VK_HOME 0x24
#define VK_LEFT 0x25
#define VK_UP 0x26
#define VK_RIGHT 0x27
#define VK_DOWN 0x28
#define VK_INSERT 0x2D
#define VK_DELETE 0x2E
#define VK_LWIN 0x5B
#define VK_RWIN 0x5C
#define VK_NUMPAD0 0x60
#define VK_NUMPAD1 0x61
#define VK_NUMPAD2 0x62
#define VK_NUMPAD3 0x63
#define VK_NUMPAD4 0x64
#define VK_NUMPAD5 0x65
#define VK_NUMPAD6 0x66
#define VK_NUMPAD7 0x67
#define VK_NUMPAD8 0x68
#define VK_NUMPAD9 0x69
#define VK_MULTIPLY 0x6A
#define VK_ADD 0x6B
#define VK_SUBTRACT 0x6D
#define VK_DECIMAL 0x6E
#define VK_DIVIDE 0x6F
#define VK_F1 0x70
#define VK_F2 0x71
#define VK_F3 0x72
#define VK_F4 0x73
#define VK_F5 0x74
#define VK_F6 0x75
#define VK_F7 0x76
#define VK_F8 0x77
#define VK_F9 0x78
#define VK_F10 0x79
#define VK_F11 0x7A
#define VK_F12 0x7B
#define VK_LSHIFT 0xA0
#define VK_RSHIFT 0xA1
#define VK_LCONTROL 0xA2
#define VK_RCONTROL 0xA3
#define VK_LMENU 0xA4
#define VK_RMENU 0xA5
#define VK_OEM_1 0xBA
#define VK_OEM_PLUS 0xBB
#define VK_OEM_COMMA 0xBC
#define VK_OEM_MINUS 0xBD
#define VK_OEM_PERIOD 0xBE
#define VK_OEM_2 0xBF
#define VK_OEM_3 0xC0
#define VK_OEM_4 0xDB
#define VK_OEM_5 0xDC
#define VK_OEM_6 0xDD
#define VK_OEM_7 0xDE

/* ---- display.c (display_sdl.inc). h may be NULL or any value: there is one window. */
HWND display_foreground_window(void);              /* the window while it has the keyboard focus, else NULL */
SHORT display_key_state(int vk);                   /* 0x8000 while held (keys, VK_LBUTTON / VK_RBUTTON), as GetAsyncKeyState */
int display_vk_name(int vk, char *out, int n);     /* the key's name ("Left Shift"); 0 if it has none */
BOOL display_client_rect(HWND h, RECT *r);         /* {0, 0, width, height} in pixels (the swapchain's size) */
BOOL display_window_rect(HWND h, RECT *r);         /* the window's place on the desktop (points), its frame included */
BOOL display_is_minimised(HWND h);
BOOL display_set_title(HWND h, const char *text);
int display_get_title(HWND h, char *out, int n);
BOOL display_post_message(HWND h, UINT msg, WPARAM w, LPARAM l);    /* WM_CLOSE, WM_APP + 16/17/18 (display.c) */
int display_has_frame(void);                       /* windowed with a title bar (pc_overlay.cpp: save the window's place) */
void display_pixel_scale(float *x, float *y);
float display_scale(void);                         /* the window's content scale (1 = 96 dpi on Windows; 2 = a Retina Mac) */
static inline DWORD GetWindowThreadProcessId(HWND window, DWORD *pid) {
    if (pid) *pid = window ? GetCurrentProcessId() : 0;
    return window ? GetCurrentThreadId() : 0;
}
#define GetForegroundWindow() display_foreground_window()
#define GetAsyncKeyState(k) display_key_state(k)
#define GetKeyState(k) display_key_state(k)
#define GetClientRect(h, r) display_client_rect((HWND)(h), (r))
#define GetWindowRect(h, r) display_window_rect((HWND)(h), (r))
#define IsIconic(h) display_is_minimised((HWND)(h))
#define SetWindowTextA(h, s) display_set_title((HWND)(h), (s))
#define GetWindowTextA(h, s, n) display_get_title((HWND)(h), (s), (n))
#define PostMessageA(h, m, w, l) display_post_message((HWND)(h), (m), (WPARAM)(w), (LPARAM)(l))
#define PostMessageW PostMessageA

/* ---- paths. _fullpath also for paths that do not exist yet (realpath needs them to): made absolute against the current
 * folder, '\\' taken as '/', "." and ".." resolved by name. */
static inline char *gfx_fullpath(char *out, const char *path, size_t n) {
    char buf[4096], *seg[512];
    int ns = 0;
    if (!path || !out || !n) return NULL;
    if (path[0] == '/' || path[0] == '\\') snprintf(buf, sizeof buf, "%s", path);
    else { char cwd[2048]; if (!getcwd(cwd, sizeof cwd)) return NULL; snprintf(buf, sizeof buf, "%s/%s", cwd, path); }
    for (char *p = buf; *p; p++) if (*p == '\\') *p = '/';
    for (char *p = strtok(buf, "/"); p; p = strtok(NULL, "/")) {
        if (!strcmp(p, ".")) continue;
        if (!strcmp(p, "..")) { if (ns) ns--; continue; }
        if (ns < 512) seg[ns++] = p;
    }
    size_t at = 0;
    out[0] = 0;
    for (int i = 0; i < ns; i++) { int w = snprintf(out + at, n - at, "/%s", seg[i]); if (w < 0 || (size_t)w >= n - at) return NULL; at += (size_t)w; }
    if (!ns) snprintf(out, n, "/");
    return out;
}
#define _fullpath(out, path, n) gfx_fullpath((out), (path), (size_t)(n))
#ifndef _vscprintf
#include <stdarg.h>
static inline int gfx_vscprintf(const char *fmt, va_list ap) { va_list c; va_copy(c, ap); int n = vsnprintf(NULL, 0, fmt, c); va_end(c); return n; }
#define _vscprintf gfx_vscprintf                   /* the length vsnprintf would write */
#endif
static inline char *_strlwr(char *s) { for (char *p = s; *p; p++) *p = (char)tolower((unsigned char)*p); return s; }
/* every missing folder of path ("mkdir -p"); 0 when it is there now (SHCreateDirectoryExA) */
static inline int gfx_mkdirs(const char *path) {
    char b[4096];
    snprintf(b, sizeof b, "%s", path);
    for (char *p = b; *p; p++) if (*p == '\\') *p = '/';
    for (char *p = b + 1; *p; p++) if (*p == '/') { *p = 0; mkdir(b, 0755); *p = '/'; }
    if (mkdir(b, 0755) && errno != EEXIST) return errno;
    struct stat st;
    return !stat(b, &st) && S_ISDIR(st.st_mode) ? 0 : ENOTDIR;
}
/* the folder of this program, without a final '/' */
static inline const char *gfx_exe_dir(void) {
    static char dir[MAX_PATH];
    if (!dir[0]) {
        DWORD n = GetModuleFileNameA(NULL, dir, MAX_PATH);
        char *s = n && n < MAX_PATH ? strrchr(dir, '/') : NULL;
        if (s) *s = 0; else snprintf(dir, sizeof dir, ".");
    }
    return dir;
}
/* opens a folder in the system's file browser (ShellExecuteA "open") */
static inline void gfx_open_folder(const char *dir) {
    char cmd[MAX_PATH + 32], q[MAX_PATH * 2];
    size_t k = 0;
    for (const char *p = dir; *p && k + 5 < sizeof q; p++) { if (*p == '\'') { memcpy(q + k, "'\\''", 4); k += 4; } else q[k++] = *p == '\\' ? '/' : *p; }
    q[k] = 0;
#ifdef PLAT_MACOS
    snprintf(cmd, sizeof cmd, "open '%s' &", q);
#else
    snprintf(cmd, sizeof cmd, "xdg-open '%s' >/dev/null 2>&1 &", q);
#endif
    if (system(cmd) != 0) printf("gfx: could not open %s\n", dir);
}

/* ---- process memory (K32GetProcessMemoryInfo): working set = resident memory; private bytes = the memory charged to this
 * process (macOS: its physical footprint; Linux: resident memory not backed by a file) */
typedef struct { DWORD cb, PageFaultCount; SIZE_T PeakWorkingSetSize, WorkingSetSize, QuotaPeakPagedPoolUsage, QuotaPagedPoolUsage,
                 QuotaPeakNonPagedPoolUsage, QuotaNonPagedPoolUsage, PagefileUsage, PeakPagefileUsage, PrivateUsage; } PROCESS_MEMORY_COUNTERS_EX;
typedef PROCESS_MEMORY_COUNTERS_EX PROCESS_MEMORY_COUNTERS;
static inline BOOL K32GetProcessMemoryInfo(HANDLE p, PROCESS_MEMORY_COUNTERS *pm, DWORD cb) {
    (void)p;
    if (cb < sizeof *pm) return FALSE;
    memset(pm, 0, sizeof *pm); pm->cb = (DWORD)sizeof *pm;
#ifdef PLAT_MACOS
    task_vm_info_data_t vi; mach_msg_type_number_t c = TASK_VM_INFO_COUNT;
    if (task_info(mach_task_self(), TASK_VM_INFO, (task_info_t)&vi, &c) != KERN_SUCCESS) return FALSE;
    pm->WorkingSetSize = (SIZE_T)vi.resident_size; pm->PeakWorkingSetSize = (SIZE_T)vi.resident_size_peak;
    pm->PrivateUsage = pm->PagefileUsage = (SIZE_T)vi.phys_footprint;
    return TRUE;
#else
    unsigned long long size = 0, res = 0, shared = 0;
    FILE *f = fopen("/proc/self/statm", "r");
    if (!f) return FALSE;
    int got = fscanf(f, "%llu %llu %llu", &size, &res, &shared);
    fclose(f);
    if (got != 3) return FALSE;
    long pg = sysconf(_SC_PAGESIZE);
    pm->WorkingSetSize = pm->PeakWorkingSetSize = (SIZE_T)(res * (unsigned long long)pg);
    pm->PrivateUsage = pm->PagefileUsage = (SIZE_T)((res > shared ? res - shared : 0) * (unsigned long long)pg);
    return TRUE;
#endif
}

/* ---- the processor the calling thread runs on (the frame timeline's "cpu" column) */
static inline DWORD GetCurrentProcessorNumber(void) {
#ifdef PLAT_MACOS
    size_t n = 0;
    if (__builtin_available(macOS 11.0, *)) { if (pthread_cpu_number_np(&n)) n = 0; }
    return (DWORD)n;
#else
    int c = sched_getcpu();
    return c < 0 ? 0 : (DWORD)c;
#endif
}

/* ---- the threads of this process (Toolhelp's thread list with GetThreadTimes and GetThreadDescription): the id is the one
 * GetCurrentThreadId gives that thread (plat_posix.c: pthread_threadid_np / gettid), cpu_ns its user + system time. */
typedef struct { DWORD tid; uint64_t cpu_ns; char name[64]; } GfxThread;
static inline int gfx_threads(GfxThread *out, int max) {
    int n = 0;
#ifdef PLAT_MACOS
    thread_act_array_t list; mach_msg_type_number_t count = 0;
    if (task_threads(mach_task_self(), &list, &count) != KERN_SUCCESS) return 0;
    for (mach_msg_type_number_t i = 0; i < count; i++) {
        thread_identifier_info_data_t id; mach_msg_type_number_t c1 = THREAD_IDENTIFIER_INFO_COUNT;
        thread_extended_info_data_t ex; mach_msg_type_number_t c2 = THREAD_EXTENDED_INFO_COUNT;
        if (n < max && thread_info(list[i], THREAD_IDENTIFIER_INFO, (thread_info_t)&id, &c1) == KERN_SUCCESS &&
            thread_info(list[i], THREAD_EXTENDED_INFO, (thread_info_t)&ex, &c2) == KERN_SUCCESS) {
            out[n].tid = (DWORD)id.thread_id;
            out[n].cpu_ns = ex.pth_user_time + ex.pth_system_time;
            snprintf(out[n].name, sizeof out[n].name, "%s", ex.pth_name);
            n++;
        }
        mach_port_deallocate(mach_task_self(), list[i]);
    }
    vm_deallocate(mach_task_self(), (vm_address_t)list, count * sizeof *list);
#else
    DIR *d = opendir("/proc/self/task");
    struct dirent *e;
    long hz = sysconf(_SC_CLK_TCK);
    while (d && n < max && (e = readdir(d)) != NULL) {
        if (e->d_name[0] < '0' || e->d_name[0] > '9') continue;
        char path[96], buf[1024];
        snprintf(path, sizeof path, "/proc/self/task/%s/stat", e->d_name);
        FILE *f = fopen(path, "r");
        if (!f) continue;
        size_t got = fread(buf, 1, sizeof buf - 1, f); fclose(f); buf[got] = 0;
        char *p = strrchr(buf, ')');                                   /* after "(comm)": state, then fields 4.. ; utime is 14, stime 15 */
        unsigned long long ut = 0, st = 0;
        if (!p || sscanf(p + 2, "%*c %*d %*d %*d %*d %*d %*u %*u %*u %*u %*u %llu %llu", &ut, &st) != 2) continue;
        out[n].tid = (DWORD)strtoul(e->d_name, NULL, 10);
        out[n].cpu_ns = (ut + st) * 1000000000ull / (unsigned long long)(hz > 0 ? hz : 100);
        out[n].name[0] = 0;
        snprintf(path, sizeof path, "/proc/self/task/%s/comm", e->d_name);
        if ((f = fopen(path, "r")) != NULL) { if (fgets(out[n].name, sizeof out[n].name, f)) out[n].name[strcspn(out[n].name, "\n")] = 0; fclose(f); }
        n++;
    }
    if (d) closedir(d);
#endif
    return n;
}

#ifdef __cplusplus
}
#endif
#endif
