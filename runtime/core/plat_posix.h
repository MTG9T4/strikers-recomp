/* SPDX-License-Identifier: GPL-3.0-or-later
 * The subset of the Win32 API the Strikers runtime uses, for macOS and Linux (included through plat.h only).
 * Types keep their Windows widths (LONG and DWORD are 32 bits). Kernel objects (threads, events, semaphores, mutexes)
 * are PlatObj handles made in plat_posix.c; locks, atomics, time, memory and files are inline here.
 * Shared by every port area: add to it, never change what a name means. */
#ifndef STRIKERS_PLAT_POSIX_H
#define STRIKERS_PLAT_POSIX_H
#ifdef _WIN32
#error "plat_posix.h is for macOS and Linux"
#endif
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include <stdint.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <limits.h>
#include <pthread.h>
#include <sched.h>
#include <time.h>
#include <unistd.h>
#include <dlfcn.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <dirent.h>
#include <fnmatch.h>
#include <strings.h>
#include <wchar.h>
#ifdef __APPLE__
#include <mach-o/dyld.h>
#define PLAT_MACOS 1
#else
#define PLAT_LINUX 1
#endif
#define PLAT_POSIX 1

#ifdef __cplusplus
extern "C" {
#endif

/* ---- types */
typedef int32_t LONG;      typedef uint32_t ULONG;   typedef int64_t LONG64;   typedef uint64_t ULONG64;
typedef uint32_t DWORD;    typedef uint64_t DWORD64; typedef uint16_t WORD;    typedef uint8_t BYTE;
typedef int BOOL;          typedef unsigned int UINT; typedef int INT;          typedef int64_t LONGLONG;
typedef uint64_t ULONGLONG; typedef size_t SIZE_T;    typedef intptr_t INT_PTR; typedef uintptr_t UINT_PTR;
typedef intptr_t LONG_PTR; typedef uintptr_t ULONG_PTR; typedef uintptr_t DWORD_PTR;
typedef char CHAR;         typedef wchar_t WCHAR;    typedef void VOID;        typedef void *PVOID, *LPVOID;
typedef const void *LPCVOID; typedef char *LPSTR;     typedef const char *LPCSTR;
typedef wchar_t *LPWSTR;   typedef const wchar_t *LPCWSTR; typedef DWORD *LPDWORD;
typedef int32_t HRESULT;   typedef void *HMODULE, *HINSTANCE, *FARPROC_RAW;
typedef void *HANDLE;
typedef void (*FARPROC)(void);
typedef union { struct { DWORD LowPart; LONG HighPart; } u; LONGLONG QuadPart; } LARGE_INTEGER;
typedef union { struct { DWORD LowPart, HighPart; }; ULONGLONG QuadPart; } ULARGE_INTEGER;
#ifndef TRUE
#define TRUE 1
#define FALSE 0
#endif
#define WINAPI
#define CALLBACK
#define APIENTRY
#define __stdcall
#define __cdecl
#define __forceinline inline __attribute__((always_inline))
#define __declspec(x) __declspec_##x
#define __declspec_thread __thread
#define __declspec_noinline __attribute__((noinline))
#define __declspec_noreturn __attribute__((noreturn))
#define __declspec_dllexport __attribute__((visibility("default")))
#define __declspec_dllimport
#define __declspec_selectany __attribute__((weak))
#define __declspec_align(n) __attribute__((aligned(n)))
#define MAX_PATH 4096
#define INFINITE 0xFFFFFFFFu
#define WAIT_OBJECT_0 0u
#define WAIT_TIMEOUT 258u
#define WAIT_FAILED 0xFFFFFFFFu
#define INVALID_HANDLE_VALUE ((HANDLE)(intptr_t)-1)
#define ERROR_SUCCESS 0
#define ERROR_ALREADY_EXISTS EEXIST
#define ERROR_FILE_NOT_FOUND ENOENT
#define ERROR_PATH_NOT_FOUND ENOENT
#define ERROR_NO_MORE_FILES ENOENT
#define S_OK ((HRESULT)0)
#define E_FAIL ((HRESULT)0x80004005)
#define SUCCEEDED(hr) (((HRESULT)(hr)) >= 0)
#define FAILED(hr) (((HRESULT)(hr)) < 0)
#define UNREFERENCED_PARAMETER(p) (void)(p)
#define _countof(a) (sizeof(a) / sizeof((a)[0]))
#define _stricmp strcasecmp
#define _strnicmp strncasecmp
#define stricmp strcasecmp
#define strnicmp strncasecmp
#define _strdup strdup
#define _strtoui64 strtoull
#define _strtoi64 strtoll
#define _putenv putenv
#define _snprintf snprintf
#define _vsnprintf vsnprintf
#define _fseeki64 fseeko
#define _ftelli64 ftello
#define _fileno fileno
#define _unlink unlink
#define _access access
#define _getpid getpid
#define _alloca __builtin_alloca
#define _aligned_malloc(size, align) plat_aligned_malloc((size), (align))
#define _aligned_free free
void *_aligned_realloc(void *ptr, size_t size, size_t align);
#define fopen_s(fp, name, mode) ((*(fp) = fopen((name), (mode))) ? 0 : errno)
#define strcpy_s(d, n, s) (snprintf((d), (n), "%s", (s)), 0)
#define strncpy_s(d, n, s, c) (snprintf((d), (n), "%.*s", (int)(c), (s)), 0)
#define strcat_s(d, n, s) (strncat((d), (s), (n) - strlen(d) - 1), 0)
#define sprintf_s snprintf
#define _TRUNCATE ((size_t)-1)
static inline void *plat_aligned_malloc(size_t size, size_t align) {
    void *p = NULL;
    if (align < sizeof(void *)) align = sizeof(void *);
    return posix_memalign(&p, align, size ? size : align) ? NULL : p;
}
static inline int _mkdir(const char *p) { return mkdir(p, 0755); }

/* ---- errors: GetLastError is errno, as the callers only compare it with the ERROR_ names above */
static inline DWORD GetLastError(void) { return (DWORD)errno; }
static inline void SetLastError(DWORD e) { errno = (int)e; }

/* ---- atomics (full barriers, as Windows' Interlocked functions) */
#define PLAT_SEQ __ATOMIC_SEQ_CST
static inline LONG InterlockedIncrement(volatile LONG *p) { return __atomic_add_fetch(p, 1, PLAT_SEQ); }
static inline LONG InterlockedDecrement(volatile LONG *p) { return __atomic_sub_fetch(p, 1, PLAT_SEQ); }
static inline LONG InterlockedExchange(volatile LONG *p, LONG v) { return __atomic_exchange_n(p, v, PLAT_SEQ); }
static inline LONG InterlockedExchangeAdd(volatile LONG *p, LONG v) { return __atomic_fetch_add(p, v, PLAT_SEQ); }
static inline LONG InterlockedAdd(volatile LONG *p, LONG v) { return __atomic_add_fetch(p, v, PLAT_SEQ); }
static inline LONG InterlockedOr(volatile LONG *p, LONG v) { return __atomic_fetch_or(p, v, PLAT_SEQ); }
static inline LONG InterlockedAnd(volatile LONG *p, LONG v) { return __atomic_fetch_and(p, v, PLAT_SEQ); }
static inline LONG InterlockedXor(volatile LONG *p, LONG v) { return __atomic_fetch_xor(p, v, PLAT_SEQ); }
static inline LONG InterlockedCompareExchange(volatile LONG *p, LONG x, LONG cmp) {
    __atomic_compare_exchange_n(p, &cmp, x, 0, PLAT_SEQ, PLAT_SEQ); return cmp;
}
static inline LONG64 InterlockedIncrement64(volatile LONG64 *p) { return __atomic_add_fetch(p, 1, PLAT_SEQ); }
static inline LONG64 InterlockedDecrement64(volatile LONG64 *p) { return __atomic_sub_fetch(p, 1, PLAT_SEQ); }
static inline LONG64 InterlockedExchange64(volatile LONG64 *p, LONG64 v) { return __atomic_exchange_n(p, v, PLAT_SEQ); }
static inline LONG64 InterlockedExchangeAdd64(volatile LONG64 *p, LONG64 v) { return __atomic_fetch_add(p, v, PLAT_SEQ); }
static inline LONG64 InterlockedAdd64(volatile LONG64 *p, LONG64 v) { return __atomic_add_fetch(p, v, PLAT_SEQ); }
static inline LONG64 InterlockedOr64(volatile LONG64 *p, LONG64 v) { return __atomic_fetch_or(p, v, PLAT_SEQ); }
static inline LONG64 InterlockedAnd64(volatile LONG64 *p, LONG64 v) { return __atomic_fetch_and(p, v, PLAT_SEQ); }
static inline LONG64 InterlockedCompareExchange64(volatile LONG64 *p, LONG64 x, LONG64 cmp) {
    __atomic_compare_exchange_n(p, &cmp, x, 0, PLAT_SEQ, PLAT_SEQ); return cmp;
}
static inline void *InterlockedExchangePointer(void *volatile *p, void *v) { return __atomic_exchange_n(p, v, PLAT_SEQ); }
static inline void *InterlockedCompareExchangePointer(void *volatile *p, void *x, void *cmp) {
    __atomic_compare_exchange_n(p, &cmp, x, 0, PLAT_SEQ, PLAT_SEQ); return cmp;
}
#define MemoryBarrier() __atomic_thread_fence(__ATOMIC_SEQ_CST)
#define _ReadWriteBarrier() __atomic_signal_fence(__ATOMIC_SEQ_CST)
#if defined(__x86_64__)
#define YieldProcessor() __builtin_ia32_pause()
#elif defined(__aarch64__)
#define YieldProcessor() __asm__ __volatile__("yield")
#else
#define YieldProcessor() ((void)0)
#endif

/* ---- locks. SRWLOCK: a pthread rwlock behind a zero-initialisable pointer (SRWLOCK_INIT and {0} both work). */
typedef struct { void *volatile p; } SRWLOCK, *PSRWLOCK;
#define SRWLOCK_INIT {0}
pthread_rwlock_t *plat_srw(SRWLOCK *l);
static inline void InitializeSRWLock(SRWLOCK *l) { l->p = NULL; }
static inline void AcquireSRWLockExclusive(SRWLOCK *l) { pthread_rwlock_wrlock(plat_srw(l)); }
static inline void ReleaseSRWLockExclusive(SRWLOCK *l) { pthread_rwlock_unlock(plat_srw(l)); }
static inline void AcquireSRWLockShared(SRWLOCK *l) { pthread_rwlock_rdlock(plat_srw(l)); }
static inline void ReleaseSRWLockShared(SRWLOCK *l) { pthread_rwlock_unlock(plat_srw(l)); }
static inline BOOL TryAcquireSRWLockExclusive(SRWLOCK *l) { return pthread_rwlock_trywrlock(plat_srw(l)) == 0; }
static inline BOOL TryAcquireSRWLockShared(SRWLOCK *l) { return pthread_rwlock_tryrdlock(plat_srw(l)) == 0; }

/* CRITICAL_SECTION: recursive, as on Windows */
typedef struct { pthread_mutex_t m; } CRITICAL_SECTION, *LPCRITICAL_SECTION;
static inline void InitializeCriticalSection(CRITICAL_SECTION *cs) {
    pthread_mutexattr_t a; pthread_mutexattr_init(&a); pthread_mutexattr_settype(&a, PTHREAD_MUTEX_RECURSIVE);
    pthread_mutex_init(&cs->m, &a); pthread_mutexattr_destroy(&a);
}
static inline BOOL InitializeCriticalSectionAndSpinCount(CRITICAL_SECTION *cs, DWORD n) { (void)n; InitializeCriticalSection(cs); return TRUE; }
static inline BOOL InitializeCriticalSectionEx(CRITICAL_SECTION *cs, DWORD n, DWORD f) { (void)n; (void)f; InitializeCriticalSection(cs); return TRUE; }
static inline void EnterCriticalSection(CRITICAL_SECTION *cs) { pthread_mutex_lock(&cs->m); }
static inline BOOL TryEnterCriticalSection(CRITICAL_SECTION *cs) { return pthread_mutex_trylock(&cs->m) == 0; }
static inline void LeaveCriticalSection(CRITICAL_SECTION *cs) { pthread_mutex_unlock(&cs->m); }
static inline void DeleteCriticalSection(CRITICAL_SECTION *cs) { pthread_mutex_destroy(&cs->m); }

/* CONDITION_VARIABLE: zero-initialisable, like SRWLOCK */
typedef struct { void *volatile p; } CONDITION_VARIABLE, *PCONDITION_VARIABLE;
#define CONDITION_VARIABLE_INIT {0}
#define CONDITION_VARIABLE_LOCKMODE_SHARED 1u
pthread_cond_t *plat_cond(CONDITION_VARIABLE *c);
static inline void InitializeConditionVariable(CONDITION_VARIABLE *c) { c->p = NULL; }
/* the wakes take the variable's private mutex (plat_posix.c), so an SRW waiter cannot miss one */
void WakeConditionVariable(CONDITION_VARIABLE *c);
void WakeAllConditionVariable(CONDITION_VARIABLE *c);
/* False on a timeout, with GetLastError() == ERROR_TIMEOUT */
#define ERROR_TIMEOUT ETIMEDOUT
BOOL SleepConditionVariableCS(CONDITION_VARIABLE *c, CRITICAL_SECTION *cs, DWORD ms);
/* An SRW lock is a rwlock, which a pthread condition cannot wait on: the wait releases the lock, waits on the
 * condition with a private mutex and takes the lock again (wakeups are not lost: waiters register under that mutex). */
BOOL SleepConditionVariableSRW(CONDITION_VARIABLE *c, SRWLOCK *l, DWORD ms, ULONG flags);

/* ---- one-time initialization */
#ifndef INIT_ONCE_STATIC_INIT
typedef struct { volatile LONG state; void *ctx; } INIT_ONCE, *PINIT_ONCE, *LPINIT_ONCE;
#define INIT_ONCE_STATIC_INIT {0, NULL}
typedef BOOL (*PINIT_ONCE_FN)(PINIT_ONCE, PVOID, PVOID *);
/* state 0 not run, 1 running, 2 done (succeeded), 3 failed (tried again by the next caller, as on Windows) */
static inline BOOL InitOnceExecuteOnce(PINIT_ONCE o, PINIT_ONCE_FN fn, PVOID arg, PVOID *ctx) {
    for (;;) {
        LONG s = InterlockedCompareExchange(&o->state, 1, 0);
        if (s == 0 || (s == 3 && InterlockedCompareExchange(&o->state, 1, 3) == 3)) {
            void *c = NULL;
            BOOL ok = fn(o, arg, &c);
            o->ctx = c;
            InterlockedExchange(&o->state, ok ? 2 : 3);
            if (ctx) *ctx = c;
            return ok;
        }
        if (s == 2) { if (ctx) *ctx = o->ctx; return TRUE; }
        if (s == 3) continue;
        sched_yield();                                                  /* another thread runs it */
    }
}
#endif

/* ---- time */
static inline uint64_t plat_now_ns(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (uint64_t)t.tv_sec * 1000000000ull + (uint64_t)t.tv_nsec; }
static inline BOOL QueryPerformanceCounter(LARGE_INTEGER *t) { t->QuadPart = (LONGLONG)plat_now_ns(); return TRUE; }
static inline BOOL QueryPerformanceFrequency(LARGE_INTEGER *f) { f->QuadPart = 1000000000ll; return TRUE; }
static inline ULONGLONG GetTickCount64(void) { return plat_now_ns() / 1000000ull; }
static inline DWORD GetTickCount(void) { return (DWORD)GetTickCount64(); }
static inline DWORD timeGetTime(void) { return (DWORD)GetTickCount64(); }
static inline UINT timeBeginPeriod(UINT p) { (void)p; return 0; }
static inline UINT timeEndPeriod(UINT p) { (void)p; return 0; }
static inline void Sleep(DWORD ms) { struct timespec t = {ms / 1000, (long)(ms % 1000) * 1000000l}; while (nanosleep(&t, &t) && errno == EINTR) {} }
static inline BOOL SwitchToThread(void) { sched_yield(); return TRUE; }

/* ---- threads and kernel objects (plat_posix.c). Handles are PlatObj pointers; CloseHandle frees one when its last
 * reference goes (a thread's handle may be closed while it runs). WaitForSingleObject works on threads (until they
 * end), events, semaphores and mutexes. */
typedef DWORD (*LPTHREAD_START_ROUTINE)(void *);
typedef struct { DWORD nLength; void *lpSecurityDescriptor; BOOL bInheritHandle; } SECURITY_ATTRIBUTES, *LPSECURITY_ATTRIBUTES;
#define CREATE_SUSPENDED 0x4u
#define STACK_SIZE_PARAM_IS_A_RESERVATION 0x10000u
#define THREAD_PRIORITY_LOWEST (-2)
#define THREAD_PRIORITY_BELOW_NORMAL (-1)
#define THREAD_PRIORITY_NORMAL 0
#define THREAD_PRIORITY_ABOVE_NORMAL 1
#define THREAD_PRIORITY_HIGHEST 2
#define THREAD_PRIORITY_TIME_CRITICAL 15
HANDLE CreateThread(LPSECURITY_ATTRIBUTES sa, SIZE_T stack, LPTHREAD_START_ROUTINE fn, void *arg, DWORD flags, DWORD *id);
DWORD ResumeThread(HANDLE t);
BOOL SetThreadPriority(HANDLE t, int prio);
BOOL GetExitCodeThread(HANDLE t, DWORD *code);
void ExitThread(DWORD code) __attribute__((noreturn));
HANDLE GetCurrentThread(void);                 /* a pseudo handle, as on Windows */
DWORD GetCurrentThreadId(void);
DWORD GetThreadId(HANDLE thread);
uint64_t plat_thread_cpu_ns(HANDLE thread);
DWORD GetCurrentProcessId(void);
HANDLE GetCurrentProcess(void);
HRESULT SetThreadDescription(HANDLE t, const wchar_t *name);
void plat_set_thread_name(const char *name);  /* the calling thread's name, as debuggers and crash logs show it */
HANDLE CreateEventA(LPSECURITY_ATTRIBUTES sa, BOOL manual_reset, BOOL initial, LPCSTR name);
#define CreateEventW(sa, m, i, n) CreateEventA((sa), (m), (i), NULL)
#define CreateEvent CreateEventA
BOOL SetEvent(HANDLE e);
BOOL ResetEvent(HANDLE e);
HANDLE CreateSemaphoreA(LPSECURITY_ATTRIBUTES sa, LONG initial, LONG max, LPCSTR name);
#define CreateSemaphore CreateSemaphoreA
BOOL ReleaseSemaphore(HANDLE s, LONG n, LONG *previous);
HANDLE CreateMutexA(LPSECURITY_ATTRIBUTES sa, BOOL owned, LPCSTR name);
#define CreateMutex CreateMutexA
BOOL ReleaseMutex(HANDLE m);
DWORD WaitForSingleObject(HANDLE h, DWORD ms);
DWORD WaitForMultipleObjects(DWORD n, const HANDLE *h, BOOL all, DWORD ms);
#define WaitForSingleObjectEx(h, ms, alertable) WaitForSingleObject((h), (ms))
BOOL CloseHandle(HANDLE h);
BOOL DuplicateHandle(HANDLE sp, HANDLE h, HANDLE tp, HANDLE *out, DWORD access, BOOL inherit, DWORD options);
#define DUPLICATE_SAME_ACCESS 2u

/* ---- thread-local slots */
#define TLS_OUT_OF_INDEXES 0xFFFFFFFFu
DWORD TlsAlloc(void);
BOOL TlsFree(DWORD i);
void *TlsGetValue(DWORD i);
BOOL TlsSetValue(DWORD i, void *v);
/* Fiber-local storage: per host thread here (plat fibers share their thread's slots; the runtime keeps per-fiber state in
 * its Ctx). The destructor runs when a thread ends. */
typedef void (*PFLS_CALLBACK_FUNCTION)(void *);
#define FLS_OUT_OF_INDEXES 0xFFFFFFFFu
DWORD FlsAlloc(PFLS_CALLBACK_FUNCTION destructor);
void *FlsGetValue(DWORD i);
BOOL FlsSetValue(DWORD i, void *v);

/* ---- virtual memory (mmap). VirtualAlloc at a fixed address maps exactly there or fails, as on Windows. */
#define MEM_COMMIT 0x1000u
#define MEM_RESERVE 0x2000u
#define MEM_DECOMMIT 0x4000u
#define MEM_RELEASE 0x8000u
#define MEM_FREE 0x10000u
#define MEM_LARGE_PAGES 0x20000000u
#define PAGE_NOACCESS 0x01u
#define PAGE_READONLY 0x02u
#define PAGE_READWRITE 0x04u
#define PAGE_EXECUTE 0x10u
#define PAGE_EXECUTE_READ 0x20u
#define PAGE_EXECUTE_READWRITE 0x40u
#define PAGE_GUARD 0x100u
typedef struct { void *BaseAddress, *AllocationBase; DWORD AllocationProtect; SIZE_T RegionSize; DWORD State, Protect, Type; } MEMORY_BASIC_INFORMATION;
/* A sparse shared backing store for the host heap and aliases inside reserved ranges. */
int plat_shared_create(size_t size);
void *plat_shared_reserve(int fd, size_t size);
BOOL plat_shared_view(void *address, size_t size, int fd, uint64_t offset);
void *VirtualAlloc(void *addr, SIZE_T size, DWORD type, DWORD protect);
BOOL VirtualFree(void *addr, SIZE_T size, DWORD type);
BOOL VirtualProtect(void *addr, SIZE_T size, DWORD protect, DWORD *old);
SIZE_T VirtualQuery(const void *addr, MEMORY_BASIC_INFORMATION *info, SIZE_T len);
typedef struct { WORD wProcessorArchitecture; DWORD dwPageSize; void *lpMinimumApplicationAddress, *lpMaximumApplicationAddress;
                 DWORD_PTR dwActiveProcessorMask; DWORD dwNumberOfProcessors, dwProcessorType, dwAllocationGranularity; } SYSTEM_INFO;
void GetSystemInfo(SYSTEM_INFO *si);
typedef struct { DWORD dwLength, dwMemoryLoad; ULONGLONG ullTotalPhys, ullAvailPhys, ullTotalPageFile, ullAvailPageFile, ullTotalVirtual, ullAvailVirtual, ullAvailExtendedVirtual; } MEMORYSTATUSEX;
BOOL GlobalMemoryStatusEx(MEMORYSTATUSEX *m);

/* ---- modules */
HMODULE LoadLibraryA(LPCSTR name);              /* "x.dll" also tries libx.dylib / libx.so next to the program */
#define LoadLibrary LoadLibraryA
FARPROC GetProcAddress(HMODULE m, LPCSTR name);
BOOL FreeLibrary(HMODULE m);
HMODULE GetModuleHandleA(LPCSTR name);         /* NULL: the program */
DWORD GetModuleFileNameA(HMODULE m, LPSTR out, DWORD n);   /* NULL: the program's own path */
#define GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS 4u
#define GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT 2u
BOOL GetModuleHandleExA(DWORD flags, LPCSTR addr, HMODULE *out);

/* ---- files and folders (narrow, UTF-8 paths; '\\' in a path is taken as '/') */
#define FILE_ATTRIBUTE_READONLY 0x1u
#define FILE_ATTRIBUTE_HIDDEN 0x2u
#define FILE_ATTRIBUTE_DIRECTORY 0x10u
#define FILE_ATTRIBUTE_NORMAL 0x80u
#define FILE_ATTRIBUTE_REPARSE_POINT 0x400u
#define INVALID_FILE_ATTRIBUTES 0xFFFFFFFFu
DWORD GetFileAttributesA(LPCSTR path);
BOOL CreateDirectoryA(LPCSTR path, LPSECURITY_ATTRIBUTES sa);
BOOL DeleteFileA(LPCSTR path);
BOOL RemoveDirectoryA(LPCSTR path);
#define MOVEFILE_REPLACE_EXISTING 1u
#define MOVEFILE_WRITE_THROUGH 8u
BOOL MoveFileExA(LPCSTR from, LPCSTR to, DWORD flags);
BOOL CopyFileA(LPCSTR from, LPCSTR to, BOOL fail_if_exists);
DWORD GetCurrentDirectoryA(DWORD n, LPSTR out);
BOOL SetCurrentDirectoryA(LPCSTR path);
DWORD GetFullPathNameA(LPCSTR path, DWORD n, LPSTR out, LPSTR *file_part);
DWORD GetTempPathA(DWORD n, LPSTR out);
typedef struct { DWORD dwLowDateTime, dwHighDateTime; } FILETIME;
typedef struct {
    WORD wYear, wMonth, wDayOfWeek, wDay, wHour, wMinute, wSecond, wMilliseconds;
} SYSTEMTIME;
typedef struct {
    DWORD dwFileAttributes;
    FILETIME ftCreationTime, ftLastAccessTime, ftLastWriteTime;
    DWORD nFileSizeHigh, nFileSizeLow;
} WIN32_FILE_ATTRIBUTE_DATA;
#define GetFileExInfoStandard 0
BOOL GetFileAttributesExA(LPCSTR path, int level, WIN32_FILE_ATTRIBUTE_DATA *out);
LONG CompareFileTime(const FILETIME *a, const FILETIME *b);
void GetSystemTimeAsFileTime(FILETIME *out);
void GetLocalTime(SYSTEMTIME *out);
void GetSystemTime(SYSTEMTIME *out);
BOOL FileTimeToSystemTime(const FILETIME *in, SYSTEMTIME *out);
BOOL SystemTimeToTzSpecificLocalTime(const void *zone, const SYSTEMTIME *in, SYSTEMTIME *out);
BOOL plat_random(void *out, size_t size);
int plat_backtrace(void **frames, int max);
typedef struct {
    DWORD dwFileAttributes; FILETIME ftCreationTime, ftLastAccessTime, ftLastWriteTime;
    DWORD nFileSizeHigh, nFileSizeLow, dwReserved0, dwReserved1; char cFileName[MAX_PATH]; char cAlternateFileName[14];
} WIN32_FIND_DATAA;
HANDLE FindFirstFileA(LPCSTR pattern, WIN32_FIND_DATAA *fd);   /* a folder and a pattern, "dir\\" + "*" or "dir/" + "*.ext" */
BOOL FindNextFileA(HANDLE h, WIN32_FIND_DATAA *fd);
BOOL FindClose(HANDLE h);
#define FindFirstFile FindFirstFileA
#define FindNextFile FindNextFileA
#define WIN32_FIND_DATA WIN32_FIND_DATAA
#define GetFileAttributes GetFileAttributesA
#define CreateDirectory CreateDirectoryA
/* _fullpath: absolute and lexically normalised ("." and ".." by name; the file need not exist), '\\' taken as '/'.
 * Plain functions, not macros, so an area header's own #define of the same name (gfx_posix.h, svc_posix.h) still wins. */
char *_fullpath(char *out, const char *path, size_t cap);
/* GetPrivateProfileStringA: [section] key=value, names without case, value trimmed and unquoted; def when absent */
DWORD GetPrivateProfileStringA(LPCSTR section, LPCSTR key, LPCSTR def, LPSTR out, DWORD cap, LPCSTR file);
void plat_path(char *p);                       /* in place: '\\' -> '/' */
BOOL plat_player_executable(void);
const char *plat_home(void);                    /* the user's home folder */
const char *plat_data_dir(void);                /* where per-user settings go: ~/Library/Application Support or $XDG_DATA_HOME */

/* ---- strings (UTF-8 <-> wchar_t; on POSIX wchar_t is 32 bits) */
#define CP_ACP 0u
#define CP_UTF8 65001u
#define MB_ERR_INVALID_CHARS 0x8u
int MultiByteToWideChar(UINT cp, DWORD flags, const char *s, int n, wchar_t *out, int cap);
int WideCharToMultiByte(UINT cp, DWORD flags, const wchar_t *s, int n, char *out, int cap, const char *def, BOOL *used);

/* ---- environment and process */
DWORD GetEnvironmentVariableA(LPCSTR name, LPSTR out, DWORD n);
BOOL SetEnvironmentVariableA(LPCSTR name, LPCSTR value);
#define _putenv_s(n, v) setenv((n), (v), 1)
void ExitProcess(UINT code) __attribute__((noreturn));
BOOL TerminateProcess(HANDLE p, UINT code);
BOOL IsDebuggerPresent(void);
void OutputDebugStringA(LPCSTR s);
#define OutputDebugString OutputDebugStringA
#define MB_OK 0u
#define MB_ICONERROR 0x10u
#define MB_ICONWARNING 0x30u
#define MB_ICONINFORMATION 0x40u
#define MB_YESNO 4u
#define MB_SETFOREGROUND 0x10000u
#define MB_TASKMODAL 0x2000u
#define IDYES 6
#define IDNO 7
#define IDOK 1
int MessageBoxA(void *owner, LPCSTR text, LPCSTR caption, UINT type);   /* SDL's message box */
#define MessageBox MessageBoxA

/* ---- fibers (plat_posix.c, a small context switch: arm64 and x86-64) */
#define FIBER_FLAG_FLOAT_SWITCH 1u
typedef void (*LPFIBER_START_ROUTINE)(void *);
void *CreateFiberEx(SIZE_T commit, SIZE_T reserve, DWORD flags, LPFIBER_START_ROUTINE fn, void *arg);
void *CreateFiber(SIZE_T stack, LPFIBER_START_ROUTINE fn, void *arg);
void *ConvertThreadToFiberEx(void *arg, DWORD flags);
void *ConvertThreadToFiber(void *arg);
BOOL ConvertFiberToThread(void);
BOOL IsThreadAFiber(void);
void *GetCurrentFiber(void);
void *GetFiberData(void);
void SwitchToFiber(void *f);
void DeleteFiber(void *f);

/* ---- structured exceptions. There is no __try on POSIX; the few guarded regions use these (plat_posix.c, SIGSEGV and
 * SIGBUS with sigsetjmp): PLAT_TRY { ... } PLAT_EXCEPT { ... } PLAT_END. Code inside must not leave the block with return
 * or goto (the guard is popped at PLAT_END); a fault there lands in PLAT_EXCEPT. Nests; per thread. */
#include <setjmp.h>
typedef struct PlatGuard { sigjmp_buf jb; struct PlatGuard *prev; void *addr; } PlatGuard;
void plat_guard_push(PlatGuard *g);
void plat_guard_pop(PlatGuard *g);
#define PLAT_TRY { PlatGuard plat_g_; plat_guard_push(&plat_g_); if (!sigsetjmp(plat_g_.jb, 1)) {
#define PLAT_EXCEPT plat_guard_pop(&plat_g_); } else {
#define PLAT_END } }
#define EXCEPTION_ACCESS_VIOLATION 0xC0000005u
#define EXCEPTION_EXECUTE_HANDLER 1
#define EXCEPTION_CONTINUE_SEARCH 0
#define EXCEPTION_CONTINUE_EXECUTION (-1)
void RaiseException(DWORD code, DWORD flags, DWORD nargs, const ULONG_PTR *args);   /* reports and aborts */

#ifdef __cplusplus
}
#endif
#endif
