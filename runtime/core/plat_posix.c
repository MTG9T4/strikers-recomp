/* SPDX-License-Identifier: GPL-3.0-or-later
 * The out-of-line half of plat_posix.h: the Win32 subset the runtime uses, on macOS and Linux.
 * - Kernel objects (threads, events, semaphores, mutexes) are PlatObj handles under one process-wide mutex: waits are
 *   rare and short next to the runtime's own locks, and one mutex makes WaitForMultipleObjects simple and race-free.
 * - Virtual memory keeps its own table of VirtualAlloc regions with a protection per host page (16 KiB on Apple Silicon),
 *   so MEM_RESERVE then MEM_COMMIT of sub-ranges, VirtualQuery's MEM_COMMIT / MEM_RESERVE answers and MEM_RELEASE of
 *   a whole reservation behave as on Windows. Other addresses are asked of the kernel (mach_vm_region, /proc/self/maps).
 * - HMODULE is a module's load address, as on Windows (code subtracts GetModuleHandleA(NULL) from a pc).
 * - Fibers are a hand-written context switch (arm64, x86-64) on mmap'd stacks with a guard region.
 * - PLAT_TRY guards: a SIGSEGV / SIGBUS handler that siglongjmps to the faulting thread's innermost guard. */
#include "plat.h"
#include <stdarg.h>
#include <fcntl.h>
#include <signal.h>
#include <pwd.h>
#include <execinfo.h>
#include <sys/time.h>
#include <sys/resource.h>
#ifdef PLAT_MACOS
#include <mach/mach.h>
#include <mach/mach_vm.h>
#include <sys/sysctl.h>
#include <pthread/qos.h>
#include <copyfile.h>
#include <malloc/malloc.h>
#else
#include <link.h>
#include <malloc.h>
#include <sys/syscall.h>
#include <sys/sysinfo.h>
#include <sys/sendfile.h>
#include <sys/random.h>
#endif
#include <SDL3/SDL.h>

static size_t g_page;           /* the host page: 4 KiB on x86-64 and most Linux arm64, 16 KiB on Apple Silicon */
static size_t host_page(void) { if (!g_page) g_page = (size_t)sysconf(_SC_PAGESIZE); return g_page; }

/* ================================================================== timed condition waits
 * Linux conditions run on CLOCK_MONOTONIC (condattr); macOS has no condattr clock, so it waits relative. */
static void cond_init(pthread_cond_t *c) {
#ifdef PLAT_LINUX
    pthread_condattr_t a; pthread_condattr_init(&a); pthread_condattr_setclock(&a, CLOCK_MONOTONIC);
    pthread_cond_init(c, &a); pthread_condattr_destroy(&a);
#else
    pthread_cond_init(c, NULL);
#endif
}
/* waits until deadline (plat_now_ns), UINT64_MAX: forever. Returns 0 or ETIMEDOUT (also on a spurious early wake near the deadline: callers loop) */
static int cond_wait_until(pthread_cond_t *c, pthread_mutex_t *m, uint64_t deadline) {
    if (deadline == UINT64_MAX) return pthread_cond_wait(c, m);
    uint64_t now = plat_now_ns();
    if (now >= deadline) return ETIMEDOUT;
#ifdef PLAT_MACOS
    uint64_t d = deadline - now; struct timespec ts = {(time_t)(d / 1000000000ull), (long)(d % 1000000000ull)};
    return pthread_cond_timedwait_relative_np(c, m, &ts);
#else
    struct timespec ts = {(time_t)(deadline / 1000000000ull), (long)(deadline % 1000000000ull)};
    return pthread_cond_timedwait(c, m, &ts);
#endif
}
static uint64_t deadline_of(DWORD ms) { return ms == INFINITE ? UINT64_MAX : plat_now_ns() + (uint64_t)ms * 1000000ull; }

/* ================================================================== SRWLOCK and CONDITION_VARIABLE (lazy, CAS on the pointer) */
pthread_rwlock_t *plat_srw(SRWLOCK *l) {
    pthread_rwlock_t *p = __atomic_load_n((pthread_rwlock_t **)&l->p, __ATOMIC_ACQUIRE);
    if (p) return p;
    pthread_rwlock_t *n = malloc(sizeof *n); pthread_rwlock_init(n, NULL);
    void *exp = NULL;
    if (__atomic_compare_exchange_n(&l->p, &exp, n, 0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) return n;
    pthread_rwlock_destroy(n); free(n); return exp;
}
/* A condition variable is a pthread condition plus a private mutex, used by the SRW wait (see the header) and by the
 * wakes, which take it so a waiter between "release the SRW lock" and "wait" cannot miss a wake. */
typedef struct { pthread_cond_t c; pthread_mutex_t m; } PlatCond;
static PlatCond *cond_of(CONDITION_VARIABLE *cv) {
    PlatCond *p = __atomic_load_n((PlatCond **)&cv->p, __ATOMIC_ACQUIRE);
    if (p) return p;
    PlatCond *n = malloc(sizeof *n); cond_init(&n->c); pthread_mutex_init(&n->m, NULL);
    void *exp = NULL;
    if (__atomic_compare_exchange_n(&cv->p, &exp, n, 0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) return n;
    pthread_cond_destroy(&n->c); pthread_mutex_destroy(&n->m); free(n); return exp;
}
pthread_cond_t *plat_cond(CONDITION_VARIABLE *c) { return &cond_of(c)->c; }
void WakeConditionVariable(CONDITION_VARIABLE *cv) { PlatCond *p = cond_of(cv); pthread_mutex_lock(&p->m); pthread_cond_signal(&p->c); pthread_mutex_unlock(&p->m); }
void WakeAllConditionVariable(CONDITION_VARIABLE *cv) { PlatCond *p = cond_of(cv); pthread_mutex_lock(&p->m); pthread_cond_broadcast(&p->c); pthread_mutex_unlock(&p->m); }
/* Hold the condition's own mutex while dropping the caller's lock, so both kinds of waiter register atomically with a wake. */
BOOL SleepConditionVariableCS(CONDITION_VARIABLE *cv, CRITICAL_SECTION *cs, DWORD ms) {
    PlatCond *p = cond_of(cv);
    pthread_mutex_lock(&p->m);
    LeaveCriticalSection(cs);
    int r = cond_wait_until(&p->c, &p->m, deadline_of(ms));
    pthread_mutex_unlock(&p->m);
    EnterCriticalSection(cs);
    if (r == ETIMEDOUT) { errno = ETIMEDOUT; return FALSE; }
    return TRUE;
}
BOOL SleepConditionVariableSRW(CONDITION_VARIABLE *cv, SRWLOCK *l, DWORD ms, ULONG flags) {
    PlatCond *p = cond_of(cv);
    pthread_mutex_lock(&p->m);
    pthread_rwlock_unlock(plat_srw(l));
    int r = cond_wait_until(&p->c, &p->m, deadline_of(ms));
    pthread_mutex_unlock(&p->m);
    if (flags & CONDITION_VARIABLE_LOCKMODE_SHARED) AcquireSRWLockShared(l); else AcquireSRWLockExclusive(l);
    if (r == ETIMEDOUT) { errno = ETIMEDOUT; return FALSE; }
    return TRUE;
}

/* ================================================================== kernel objects */
enum { O_THREAD = 1, O_EVENT, O_SEM, O_MUTEX };
#define PLAT_OBJ_MAGIC 0x504f424au
typedef struct PlatObj {
    uint32_t magic; int type; volatile LONG refs;
    pthread_cond_t cv;                       /* waiters on this object alone */
    int signaled, manual;                    /* event; thread: ended */
    LONG count, max;                         /* semaphore */
    DWORD owner; int rec;                    /* mutex: owning thread id, recursion */
    /* thread */
    pthread_t th; DWORD tid, exit_code; int suspended, started, prio, prio_set, adopted;
    LPTHREAD_START_ROUTINE fn; void *arg; char name[64];
} PlatObj;
static pthread_mutex_t g_ko = PTHREAD_MUTEX_INITIALIZER;   /* every kernel object's state */
static pthread_cond_t g_ko_multi;                          /* WaitForMultipleObjects waiters: broadcast on any signal */
static int g_multi_waiters;
static pthread_once_t g_ko_once = PTHREAD_ONCE_INIT;
static void ko_init(void) { cond_init(&g_ko_multi); }
#define PSEUDO_PROCESS ((HANDLE)(intptr_t)-1)
#define PSEUDO_THREAD ((HANDLE)(intptr_t)-2)
static __thread PlatObj *t_self;            /* this thread's object, made on demand for threads CreateThread did not start */

static PlatObj *obj_new(int type) {
    pthread_once(&g_ko_once, ko_init);
    PlatObj *o = calloc(1, sizeof *o);
    o->magic = PLAT_OBJ_MAGIC; o->type = type; o->refs = 1; cond_init(&o->cv);
    return o;
}
static void obj_release(PlatObj *o) {
    if (InterlockedDecrement(&o->refs)) return;
    pthread_cond_destroy(&o->cv); o->magic = 0; free(o);
}
static DWORD self_tid(void) {
#ifdef PLAT_MACOS
    uint64_t id = 0; pthread_threadid_np(NULL, &id); return (DWORD)id;
#else
    return (DWORD)syscall(SYS_gettid);
#endif
}
void *_aligned_realloc(void *ptr, size_t size, size_t align) {
    if (!ptr) return _aligned_malloc(size, align);
    if (!size) { free(ptr); return NULL; }
    void *next = _aligned_malloc(size, align);
    if (!next) return NULL;
#ifdef PLAT_MACOS
    size_t old = malloc_size(ptr);
#else
    size_t old = malloc_usable_size(ptr);
#endif
    memcpy(next, ptr, old < size ? old : size);
    free(ptr);
    return next;
}
int plat_backtrace(void **frames, int max) { return backtrace(frames, max); }
static void signal_locked(PlatObj *o, int all) {        /* g_ko held */
    if (all) pthread_cond_broadcast(&o->cv); else pthread_cond_signal(&o->cv);
    if (g_multi_waiters) pthread_cond_broadcast(&g_ko_multi);
}
/* An adopted thread (main thread, SDL's threads...) gets an object when someone asks for a real handle to it; a TLS
 * destructor marks it ended when the thread exits. */
static pthread_key_t g_adopt_key; static pthread_once_t g_adopt_once = PTHREAD_ONCE_INIT;
static void adopt_end(void *v) {
    PlatObj *o = v; pthread_mutex_lock(&g_ko); o->signaled = 1; signal_locked(o, 1); pthread_mutex_unlock(&g_ko); obj_release(o);
}
static void adopt_key_init(void) { pthread_key_create(&g_adopt_key, adopt_end); }
static PlatObj *self_obj(void) {
    if (t_self) return t_self;
    PlatObj *o = obj_new(O_THREAD); o->th = pthread_self(); o->tid = self_tid(); o->started = 1; o->adopted = 1; o->exit_code = 259;
    pthread_once(&g_adopt_once, adopt_key_init); pthread_setspecific(g_adopt_key, o);   /* the key holds the object's first reference */
    return t_self = o;
}
static PlatObj *obj_of(HANDLE h) {
    if (h == PSEUDO_THREAD) return self_obj();
    PlatObj *o = h;
    if (!o || h == INVALID_HANDLE_VALUE || o->magic != PLAT_OBJ_MAGIC) { errno = EBADF; return NULL; }
    return o;
}

DWORD GetThreadId(HANDLE thread) {
    PlatObj *o = obj_of(thread);
    return o && o->type == O_THREAD ? o->tid : 0;
}
uint64_t plat_thread_cpu_ns(HANDLE thread) {
    PlatObj *o = obj_of(thread);
    if (!o || o->type != O_THREAD) return 0;
#ifdef PLAT_MACOS
    thread_basic_info_data_t info;
    mach_msg_type_number_t count = THREAD_BASIC_INFO_COUNT;
    if (thread_info(pthread_mach_thread_np(o->th), THREAD_BASIC_INFO, (thread_info_t)&info, &count) != KERN_SUCCESS)
        return 0;
    return (uint64_t)(info.user_time.seconds + info.system_time.seconds) * 1000000000 +
           (uint64_t)(info.user_time.microseconds + info.system_time.microseconds) * 1000;
#else
    clockid_t clock;
    struct timespec time;
    if (pthread_getcpuclockid(o->th, &clock) || clock_gettime(clock, &time)) return 0;
    return (uint64_t)time.tv_sec * 1000000000 + time.tv_nsec;
#endif
}

/* ---- threads */
static void apply_priority(int prio) {         /* the calling thread's; best effort (QoS on macOS, nice on Linux) */
#ifdef PLAT_MACOS
    qos_class_t q = prio >= THREAD_PRIORITY_HIGHEST ? QOS_CLASS_USER_INTERACTIVE : prio > 0 ? QOS_CLASS_USER_INITIATED
                  : prio < 0 ? QOS_CLASS_UTILITY : QOS_CLASS_DEFAULT;
    pthread_set_qos_class_self_np(q, 0);
#else
    if (prio < 0) setpriority(PRIO_PROCESS, (id_t)syscall(SYS_gettid), -prio * 2);   /* raising needs privileges: only lower */
#endif
}
void plat_set_thread_name(const char *name) {
    if (!name) return;
#ifdef PLAT_MACOS
    pthread_setname_np(name);
#else
    char s[16]; snprintf(s, sizeof s, "%s", name); pthread_setname_np(pthread_self(), s);   /* Linux: 15 bytes */
#endif
}
static void alt_stack(void);
static void thread_finish(PlatObj *o, DWORD code) {
    pthread_mutex_lock(&g_ko); o->exit_code = code; o->signaled = 1; signal_locked(o, 1); pthread_mutex_unlock(&g_ko);
}
static void *thread_start(void *v) {
    PlatObj *o = v; t_self = o;
    pthread_mutex_lock(&g_ko);
    o->tid = self_tid(); o->started = 1; pthread_cond_broadcast(&o->cv);
    while (o->suspended) pthread_cond_wait(&o->cv, &g_ko);
    int prio = o->prio_set ? o->prio : 0; char name[64]; memcpy(name, o->name, sizeof name);
    pthread_mutex_unlock(&g_ko);
    if (prio) apply_priority(prio);
    if (name[0]) plat_set_thread_name(name);
    alt_stack();
    DWORD code = o->fn(o->arg);
    thread_finish(o, code); t_self = NULL; obj_release(o);
    return NULL;
}
HANDLE CreateThread(LPSECURITY_ATTRIBUTES sa, SIZE_T stack, LPTHREAD_START_ROUTINE fn, void *arg, DWORD flags, DWORD *id) {
    (void)sa;
    PlatObj *o = obj_new(O_THREAD);
    o->fn = fn; o->arg = arg; o->suspended = (flags & CREATE_SUSPENDED) != 0; o->exit_code = 259; o->refs = 2;   /* the handle and the thread */
    /* Windows' default is a 1 MiB reservation; macOS gives secondary threads 512 KiB. Lifted guest code is stack-hungry,
     * so 0 means 8 MiB here (stack memory is only touched as used). */
    size_t sz = stack ? stack : (8u << 20);
    if (sz < (size_t)PTHREAD_STACK_MIN) sz = PTHREAD_STACK_MIN;
    sz = (sz + host_page() - 1) & ~(host_page() - 1);
    pthread_attr_t a; pthread_attr_init(&a); pthread_attr_setstacksize(&a, sz); pthread_attr_setdetachstate(&a, PTHREAD_CREATE_DETACHED);
    int r = pthread_create(&o->th, &a, thread_start, o);
    pthread_attr_destroy(&a);
    if (r) { errno = r; o->refs = 1; obj_release(o); return NULL; }
    if (id) {   /* the id is the kernel's, known once the thread runs */
        pthread_mutex_lock(&g_ko); while (!o->started) pthread_cond_wait(&o->cv, &g_ko); *id = o->tid; pthread_mutex_unlock(&g_ko);
    }
    return o;
}
DWORD ResumeThread(HANDLE h) {
    PlatObj *o = obj_of(h); if (!o || o->type != O_THREAD) return (DWORD)-1;
    pthread_mutex_lock(&g_ko); DWORD was = (DWORD)o->suspended; o->suspended = 0; pthread_cond_broadcast(&o->cv); pthread_mutex_unlock(&g_ko);
    return was;
}
BOOL SetThreadPriority(HANDLE h, int prio) {
    PlatObj *o = obj_of(h); if (!o || o->type != O_THREAD) return FALSE;
    if (o == t_self) { apply_priority(prio); return TRUE; }
    /* another thread: applied when it starts if it has not yet (the usual CreateThread(SUSPENDED); SetThreadPriority);
     * macOS cannot set another running thread's QoS, so a running thread keeps its own. */
    pthread_mutex_lock(&g_ko); o->prio = prio; o->prio_set = 1; pthread_mutex_unlock(&g_ko);
    return TRUE;
}
BOOL GetExitCodeThread(HANDLE h, DWORD *code) {
    PlatObj *o = obj_of(h); if (!o || o->type != O_THREAD) return FALSE;
    pthread_mutex_lock(&g_ko); *code = o->signaled ? o->exit_code : 259 /* STILL_ACTIVE */; pthread_mutex_unlock(&g_ko);
    return TRUE;
}
void ExitThread(DWORD code) {
    PlatObj *o = t_self;
    if (o && !o->adopted) { thread_finish(o, code); t_self = NULL; obj_release(o); }
    else if (o) { pthread_mutex_lock(&g_ko); o->exit_code = code; pthread_mutex_unlock(&g_ko); }   /* the key destructor signals it */
    pthread_exit(NULL);
}
HANDLE GetCurrentThread(void) { return PSEUDO_THREAD; }
DWORD GetCurrentThreadId(void) { static __thread DWORD id; if (!id) id = self_tid(); return id; }
DWORD GetCurrentProcessId(void) { return (DWORD)getpid(); }
HANDLE GetCurrentProcess(void) { return PSEUDO_PROCESS; }
HRESULT SetThreadDescription(HANDLE h, const wchar_t *wname) {
    char name[64]; WideCharToMultiByte(CP_UTF8, 0, wname, -1, name, sizeof name, NULL, NULL); name[sizeof name - 1] = 0;
    PlatObj *o = obj_of(h); if (!o || o->type != O_THREAD) return E_FAIL;
    if (o == t_self) { plat_set_thread_name(name); return S_OK; }
    pthread_mutex_lock(&g_ko);
    memcpy(o->name, name, sizeof name);
#ifdef PLAT_LINUX
    if (o->started && !o->signaled) { char s[16]; snprintf(s, sizeof s, "%s", name); pthread_setname_np(o->th, s); }
#endif
    pthread_mutex_unlock(&g_ko);   /* macOS names only the calling thread: a running thread keeps its name */
    return S_OK;
}

/* ---- events, semaphores, mutexes */
HANDLE CreateEventA(LPSECURITY_ATTRIBUTES sa, BOOL manual_reset, BOOL initial, LPCSTR name) {
    (void)sa; (void)name;
    PlatObj *o = obj_new(O_EVENT); o->manual = manual_reset != 0; o->signaled = initial != 0; return o;
}
BOOL SetEvent(HANDLE h) {
    PlatObj *o = obj_of(h); if (!o || o->type != O_EVENT) return FALSE;
    pthread_mutex_lock(&g_ko); o->signaled = 1; signal_locked(o, o->manual); pthread_mutex_unlock(&g_ko); return TRUE;
}
BOOL ResetEvent(HANDLE h) {
    PlatObj *o = obj_of(h); if (!o || o->type != O_EVENT) return FALSE;
    pthread_mutex_lock(&g_ko); o->signaled = 0; pthread_mutex_unlock(&g_ko); return TRUE;
}
HANDLE CreateSemaphoreA(LPSECURITY_ATTRIBUTES sa, LONG initial, LONG max, LPCSTR name) {
    (void)sa; (void)name;
    if (max <= 0 || initial < 0 || initial > max) { errno = EINVAL; return NULL; }
    PlatObj *o = obj_new(O_SEM); o->count = initial; o->max = max; return o;
}
BOOL ReleaseSemaphore(HANDLE h, LONG n, LONG *previous) {
    PlatObj *o = obj_of(h); if (!o || o->type != O_SEM || n <= 0) return FALSE;
    pthread_mutex_lock(&g_ko);
    if (o->count + n > o->max) { pthread_mutex_unlock(&g_ko); errno = EOVERFLOW; return FALSE; }   /* ERROR_TOO_MANY_POSTS */
    if (previous) *previous = o->count;
    o->count += n; signal_locked(o, n > 1); pthread_mutex_unlock(&g_ko); return TRUE;
}
HANDLE CreateMutexA(LPSECURITY_ATTRIBUTES sa, BOOL owned, LPCSTR name) {
    (void)sa; (void)name;
    PlatObj *o = obj_new(O_MUTEX); if (owned) { o->owner = GetCurrentThreadId(); o->rec = 1; } return o;
}
BOOL ReleaseMutex(HANDLE h) {
    PlatObj *o = obj_of(h); if (!o || o->type != O_MUTEX) return FALSE;
    pthread_mutex_lock(&g_ko);
    if (o->owner != GetCurrentThreadId() || !o->rec) { pthread_mutex_unlock(&g_ko); errno = EPERM; return FALSE; }   /* ERROR_NOT_OWNER */
    if (!--o->rec) { o->owner = 0; signal_locked(o, 0); }
    pthread_mutex_unlock(&g_ko); return TRUE;
}

/* ---- waits (g_ko held): is the object signaled for this thread, and take it (auto-reset, count, ownership) */
static int ready(PlatObj *o, DWORD me) {
    switch (o->type) {
    case O_THREAD: case O_EVENT: return o->signaled;
    case O_SEM: return o->count > 0;
    case O_MUTEX: return !o->rec || o->owner == me;
    }
    return 0;
}
static void take(PlatObj *o, DWORD me) {
    switch (o->type) {
    case O_EVENT: if (!o->manual) o->signaled = 0; break;
    case O_SEM: o->count--; break;
    case O_MUTEX: o->owner = me; o->rec++; break;
    }
}
DWORD WaitForSingleObject(HANDLE h, DWORD ms) {
    PlatObj *o = obj_of(h); if (!o) return WAIT_FAILED;
    DWORD me = GetCurrentThreadId(); uint64_t dl = deadline_of(ms); DWORD r = WAIT_TIMEOUT;
    pthread_mutex_lock(&g_ko);
    for (;;) {
        if (ready(o, me)) { take(o, me); r = WAIT_OBJECT_0; break; }
        if (cond_wait_until(&o->cv, &g_ko, dl) == ETIMEDOUT && !ready(o, me)) break;
    }
    pthread_mutex_unlock(&g_ko);
    return r;
}
DWORD WaitForMultipleObjects(DWORD n, const HANDLE *hs, BOOL all, DWORD ms) {
    if (!n || n > 64) { errno = EINVAL; return WAIT_FAILED; }
    PlatObj *o[64];
    for (DWORD i = 0; i < n; i++) if (!(o[i] = obj_of(hs[i]))) return WAIT_FAILED;
    if (n == 1) return WaitForSingleObject(hs[0], ms);
    DWORD me = GetCurrentThreadId(); uint64_t dl = deadline_of(ms); DWORD r = WAIT_TIMEOUT;
    pthread_mutex_lock(&g_ko);
    for (int timed_out = 0;;) {
        if (all) {
            DWORD i = 0; while (i < n && ready(o[i], me)) i++;
            if (i == n) { for (i = 0; i < n; i++) take(o[i], me); r = WAIT_OBJECT_0; break; }
        } else {
            DWORD i = 0; while (i < n && !ready(o[i], me)) i++;
            if (i < n) { take(o[i], me); r = WAIT_OBJECT_0 + i; break; }
        }
        if (timed_out) break;
        g_multi_waiters++;
        timed_out = cond_wait_until(&g_ko_multi, &g_ko, dl) == ETIMEDOUT;
        g_multi_waiters--;
    }
    pthread_mutex_unlock(&g_ko);
    return r;
}
typedef struct PlatFind PlatFind;
BOOL CloseHandle(HANDLE h) {
    if (h == PSEUDO_THREAD || h == PSEUDO_PROCESS) return TRUE;
    PlatObj *o = obj_of(h); if (!o) return FALSE;
    obj_release(o); return TRUE;
}
BOOL DuplicateHandle(HANDLE sp, HANDLE h, HANDLE tp, HANDLE *out, DWORD access, BOOL inherit, DWORD options) {
    (void)sp; (void)tp; (void)access; (void)inherit; (void)options;
    if (h == PSEUDO_PROCESS) { *out = h; return TRUE; }
    PlatObj *o = obj_of(h); if (!o) return FALSE;
    InterlockedIncrement(&o->refs); *out = o; return TRUE;
}

/* ================================================================== TLS / FLS */
DWORD TlsAlloc(void) {
    pthread_key_t k; if (pthread_key_create(&k, NULL)) return TLS_OUT_OF_INDEXES;
    return (DWORD)k;
}
BOOL TlsFree(DWORD i) { return pthread_key_delete((pthread_key_t)i) == 0; }
void *TlsGetValue(DWORD i) { return pthread_getspecific((pthread_key_t)i); }
BOOL TlsSetValue(DWORD i, void *v) { return pthread_setspecific((pthread_key_t)i, v) == 0; }
DWORD FlsAlloc(PFLS_CALLBACK_FUNCTION destructor) {
    pthread_key_t k; if (pthread_key_create(&k, destructor)) return FLS_OUT_OF_INDEXES;
    return (DWORD)k;
}
void *FlsGetValue(DWORD i) { return pthread_getspecific((pthread_key_t)i); }
BOOL FlsSetValue(DWORD i, void *v) { return pthread_setspecific((pthread_key_t)i, v) == 0; }

static int exe_path(char *out, size_t n);
/* ================================================================== virtual memory
 * Every VirtualAlloc reservation is a VRegion with one protection code per host page (0: reserved, not committed). The
 * table is sorted by base and read-locked by VirtualQuery, which the runtime calls often as an "is this readable" test. */
typedef struct { uintptr_t base, size; DWORD alloc_protect; uint16_t *prot; } VRegion;
static VRegion *g_vr; static int g_nvr, g_vr_cap;
static pthread_rwlock_t g_vr_lock = PTHREAD_RWLOCK_INITIALIZER;
#define MEM_PRIVATE_ 0x20000u
#define ERROR_INVALID_ADDRESS_ 487
static int prot_host(DWORD p) {
    switch (p & 0xff) {
    case PAGE_READONLY: return PROT_READ;
    case PAGE_READWRITE: return PROT_READ | PROT_WRITE;
    case PAGE_EXECUTE: return PROT_EXEC;
    case PAGE_EXECUTE_READ: return PROT_READ | PROT_EXEC;
    case PAGE_EXECUTE_READWRITE: return PROT_READ | PROT_WRITE | PROT_EXEC;
    default: return PROT_NONE;
    }
}
static int host_prot(DWORD p) { return (p & PAGE_GUARD) ? PROT_NONE : prot_host(p); }   /* a guard page is not one-shot here: it stays inaccessible */
static int vr_find(uintptr_t a) {       /* index of the region holding a, or -1; lock held */
    int lo = 0, hi = g_nvr - 1, best = -1;
    while (lo <= hi) { int mid = (lo + hi) / 2; if (g_vr[mid].base <= a) { best = mid; lo = mid + 1; } else hi = mid - 1; }
    return best >= 0 && a - g_vr[best].base < g_vr[best].size ? best : -1;
}
static void vr_insert(VRegion r) {      /* write lock held */
    if (g_nvr == g_vr_cap) { g_vr_cap = g_vr_cap ? g_vr_cap * 2 : 64; g_vr = realloc(g_vr, (size_t)g_vr_cap * sizeof *g_vr); }
    int i = g_nvr; while (i > 0 && g_vr[i - 1].base > r.base) { g_vr[i] = g_vr[i - 1]; i--; }
    g_vr[i] = r; g_nvr++;
}
/* A fresh anonymous mapping at want (NULL: anywhere). A fixed address is taken only if it is free: Linux 4.17+ says so with
 * MAP_FIXED_NOREPLACE; elsewhere the address is a hint and a mapping placed anywhere else is undone. */
static void *map_fresh(void *want, size_t len, int prot) {
    int fl = MAP_PRIVATE | MAP_ANON;
#ifdef MAP_NORESERVE
    fl |= MAP_NORESERVE;
#endif
#ifdef MAP_FIXED_NOREPLACE
    if (want) fl |= MAP_FIXED_NOREPLACE;
#endif
    void *p = mmap(want, len, prot, fl, -1, 0);
    if (p == MAP_FAILED) { errno = want ? ERROR_INVALID_ADDRESS_ : ENOMEM; return NULL; }
    if (want && p != want) { munmap(p, len); errno = ERROR_INVALID_ADDRESS_; return NULL; }
    return p;
}
static void vr_set(VRegion *r, uintptr_t a, uintptr_t e, uint16_t p) {
    size_t pg = host_page();
    for (uintptr_t x = a; x < e; x += pg) r->prot[(x - r->base) / pg] = p;
}
/* ---- the guest's fixed windows. hostrt maps the game at GUEST_BASE 0x7100000000, import placeholders at 0x7300000000,
 * host-function placeholders at 0x7400000000 and the SDK at 0x7500000000 (hostrt.h, sdklift.h): addresses the guest
 * code holds as pointers, so they cannot move. macOS on Apple Silicon starts every mmap and malloc region at a random
 * address in about 0x7000000000-0x7c00000000 (malloc's 12 GiB block among them), right over those windows, and by
 * main() some of that is already taken. So the windows are reserved (PROT_NONE) by a load-time constructor, and when
 * one is taken already the program starts itself again (execv: a new random layout), at most 24 times. A fixed
 * VirtualAlloc inside a window maps over the reservation; MEM_RELEASE gives the pages back to it. On Linux mmap works
 * down from the stack, far above, so the windows are free and no restart happens. */
static const struct { uintptr_t base, size; } g_win[] = {
    {0x7100000000ull, 0x100000000ull},   /* game image (GUEST_IMAGE_SIZE is well under 4 GiB) */
    {0x7300000000ull, 0x10000000ull},    /* import slots */
    {0x7400000000ull, 0x10000000ull},    /* host-function placeholders: never mapped, but no host pointer may land there */
    {0x7500000000ull, 0x40000000ull},    /* SDK image */
};
static uint8_t g_win_held[_countof(g_win)];
static int in_window(uintptr_t a, uintptr_t e) {
    for (size_t i = 0; i < _countof(g_win); i++) if (g_win_held[i] && a >= g_win[i].base && e <= g_win[i].base + g_win[i].size) return 1;
    return 0;
}
static int vr_overlaps(uintptr_t a, uintptr_t e) {     /* lock held */
    for (int i = 0; i < g_nvr; i++) if (g_vr[i].base < e && g_vr[i].base + g_vr[i].size > a) return 1;
    return 0;
}
static void plat_reexec(char **argv, const char *why) {
    const char *n = getenv("STRIKERS_PLAT_RESTARTS"); int k = n ? atoi(n) : 0;
    char exe[MAX_PATH];
    if (k >= 24 || !argv || exe_path(exe, sizeof exe)) { fprintf(stderr, "plat: %s is in use and stays so after %d restarts; the game will not start\n", why, k); return; }
    char v[16]; snprintf(v, sizeof v, "%d", k + 1); setenv("STRIKERS_PLAT_RESTARTS", v, 1);
    execv(exe, argv);
    fprintf(stderr, "plat: restarting to free %s failed (%s)\n", why, strerror(errno));
}
__attribute__((constructor(101))) static void plat_reserve_windows(int argc, char **argv, char **envp) {
    (void)argc; (void)envp;
    if (getenv("STRIKERS_PLAT_NO_WINDOWS")) return;           /* tools that link the runtime but run no guest code */
    for (size_t i = 0; i < _countof(g_win); i++) {
        if (map_fresh((void *)g_win[i].base, g_win[i].size, PROT_NONE)) { g_win_held[i] = 1; continue; }
        char why[64]; snprintf(why, sizeof why, "the guest window at 0x%llx", (unsigned long long)g_win[i].base);
        for (size_t j = 0; j < i; j++) if (g_win_held[j]) munmap((void *)g_win[j].base, g_win[j].size);
        plat_reexec(argv, why);
        memset(g_win_held, 0, sizeof g_win_held); break;       /* no restart: VirtualAlloc tries the addresses as they come */
    }
    unsetenv("STRIKERS_PLAT_RESTARTS");
}
int plat_shared_create(size_t size) {
#ifdef PLAT_LINUX
    int fd = memfd_create("strikers-heap", MFD_CLOEXEC);
#else
    char path[MAX_PATH];
    DWORD n = GetTempPathA(sizeof path, path);
    if (!n || n >= sizeof path - sizeof "strikers-heap.XXXXXX") return -1;
    strcat(path, "strikers-heap.XXXXXX");
    int fd = mkstemp(path);
    if (fd >= 0 && (unlink(path) || fcntl(fd, F_SETFD, FD_CLOEXEC))) {
        close(fd);
        return -1;
    }
#endif
    if (fd >= 0 && ftruncate(fd, (off_t)size)) { close(fd); return -1; }
    return fd;
}
void *plat_shared_reserve(int fd, size_t size) {
    size_t pg = host_page();
    if (!size || size % pg) { errno = EINVAL; return NULL; }
    uint16_t *prot = calloc(size / pg, sizeof *prot);
    if (!prot) return NULL;
    void *base = mmap(NULL, size, PROT_NONE, MAP_SHARED, fd, 0);
    if (base == MAP_FAILED) { free(prot); return NULL; }
    pthread_rwlock_wrlock(&g_vr_lock);
    vr_insert((VRegion){(uintptr_t)base, size, PAGE_READWRITE, prot});
    pthread_rwlock_unlock(&g_vr_lock);
    return base;
}
BOOL plat_shared_view(void *address, size_t size, int fd, uint64_t offset) {
    uintptr_t start = (uintptr_t)address, end = start + size;
    if (!size || end <= start || (start | size | offset) % host_page()) { errno = EINVAL; return FALSE; }
    pthread_rwlock_wrlock(&g_vr_lock);
    int i = vr_find(start);
    if (i < 0 || end > g_vr[i].base + g_vr[i].size) {
        pthread_rwlock_unlock(&g_vr_lock);
        errno = EINVAL;
        return FALSE;
    }
    int flags = MAP_FIXED | (fd >= 0 ? MAP_SHARED : MAP_PRIVATE | MAP_ANON);
    int protection = fd >= 0 ? PROT_READ | PROT_WRITE : PROT_NONE;
    void *mapped = mmap(address, size, protection, flags, fd, (off_t)offset);
    if (mapped != MAP_FAILED) vr_set(&g_vr[i], start, end, fd >= 0 ? PAGE_READWRITE : 0);
    pthread_rwlock_unlock(&g_vr_lock);
    return mapped != MAP_FAILED;
}
void *VirtualAlloc(void *addr, SIZE_T size, DWORD type, DWORD protect) {
    size_t pg = host_page();
    if (!size) { errno = EINVAL; return NULL; }
    uintptr_t a = (uintptr_t)addr & ~(uintptr_t)(pg - 1), e = ((uintptr_t)addr + size + pg - 1) & ~(uintptr_t)(pg - 1);
    if (!addr) e = (size + pg - 1) & ~(uintptr_t)(pg - 1);
    if ((type & MEM_RESERVE) || !addr) {       /* a new reservation (MEM_COMMIT alone with no address reserves too, as on Windows) */
        int commit = (type & MEM_COMMIT) != 0, hp = commit ? host_prot(protect) : PROT_NONE;
        uint16_t *prot = calloc((e - a) / pg, sizeof(uint16_t));
        if (!prot) { errno = ENOMEM; return NULL; }
        pthread_rwlock_wrlock(&g_vr_lock);
        void *p;
        if (addr && in_window(a, e)) {        /* ours already: map over the reservation unless a region holds part of it */
            p = vr_overlaps(a, e) ? NULL : mmap((void *)a, e - a, hp, MAP_PRIVATE | MAP_ANON | MAP_FIXED, -1, 0);
            if (p == MAP_FAILED) p = NULL;
            if (!p) errno = ERROR_INVALID_ADDRESS_;
        } else p = map_fresh(addr ? (void *)a : NULL, e - a, hp);
        if (!p) { pthread_rwlock_unlock(&g_vr_lock); free(prot); return NULL; }
        VRegion r = {(uintptr_t)p, e - a, protect, prot};
        if (commit) vr_set(&r, r.base, r.base + r.size, (uint16_t)protect);
        vr_insert(r); pthread_rwlock_unlock(&g_vr_lock);
        return p;
    }
    if (!(type & MEM_COMMIT)) { errno = EINVAL; return NULL; }
    pthread_rwlock_wrlock(&g_vr_lock);
    int i = vr_find(a);
    if (i < 0 || e > g_vr[i].base + g_vr[i].size) { pthread_rwlock_unlock(&g_vr_lock); errno = ERROR_INVALID_ADDRESS_; return NULL; }
    if (mprotect((void *)a, e - a, host_prot(protect))) { pthread_rwlock_unlock(&g_vr_lock); return NULL; }
    vr_set(&g_vr[i], a, e, (uint16_t)protect);
    pthread_rwlock_unlock(&g_vr_lock);
    return (void *)a;
}
BOOL VirtualFree(void *addr, SIZE_T size, DWORD type) {
    size_t pg = host_page(); uintptr_t a0 = (uintptr_t)addr;
    pthread_rwlock_wrlock(&g_vr_lock);
    int i = vr_find(a0);
    if (i < 0) { pthread_rwlock_unlock(&g_vr_lock); errno = EINVAL; return FALSE; }
    VRegion *r = &g_vr[i];
    if (type & MEM_RELEASE) {                  /* the whole reservation, given by its base with size 0 */
        if (size || a0 != r->base) { pthread_rwlock_unlock(&g_vr_lock); errno = EINVAL; return FALSE; }
        if (in_window(r->base, r->base + r->size)) mmap((void *)r->base, r->size, PROT_NONE, MAP_PRIVATE | MAP_ANON | MAP_FIXED | MAP_NORESERVE, -1, 0);
        else munmap((void *)r->base, r->size);
        free(r->prot);
        memmove(r, r + 1, (size_t)(g_nvr - i - 1) * sizeof *r); g_nvr--;
        pthread_rwlock_unlock(&g_vr_lock); return TRUE;
    }
    if (!(type & MEM_DECOMMIT)) { pthread_rwlock_unlock(&g_vr_lock); errno = EINVAL; return FALSE; }
    /* decommit: a fresh inaccessible mapping over the pages drops their contents (madvise does not zero on macOS). Only
     * pages wholly inside the range go (Windows decommits every page the range touches; partial host pages stay). */
    uintptr_t a, e;
    if (!size) { a = r->base; e = r->base + r->size; }
    else { a = (a0 + pg - 1) & ~(uintptr_t)(pg - 1); e = (a0 + size) & ~(uintptr_t)(pg - 1); if (e > r->base + r->size) e = r->base + r->size; }
    if (e > a) {
        if (mmap((void *)a, e - a, PROT_NONE, MAP_PRIVATE | MAP_ANON | MAP_FIXED, -1, 0) == MAP_FAILED) { pthread_rwlock_unlock(&g_vr_lock); return FALSE; }
        vr_set(r, a, e, 0);
    }
    pthread_rwlock_unlock(&g_vr_lock); return TRUE;
}
#ifdef PLAT_LINUX
/* /proc/self/maps: the mapping holding a, or the gap before the next one (slow: only for memory VirtualAlloc did not make) */
static int maps_query(uintptr_t a, uintptr_t *lo, uintptr_t *hi, int *prot) {
    int fd = open("/proc/self/maps", O_RDONLY | O_CLOEXEC); if (fd < 0) return -1;
    char buf[8192]; size_t have = 0; uintptr_t prev_end = 0; int found = 0; ssize_t n;
    while (!found && (n = read(fd, buf + have, sizeof buf - 1 - have)) > 0) {
        have += (size_t)n; buf[have] = 0;
        char *s = buf, *nl;
        while ((nl = strchr(s, '\n'))) {
            unsigned long b, en; char perm[5] = "";
            if (sscanf(s, "%lx-%lx %4s", &b, &en, perm) == 3) {
                if (a < b) { *lo = prev_end; *hi = b; *prot = -1; found = 1; break; }
                if (a < en) { *lo = b; *hi = en; *prot = (perm[0] == 'r' ? PROT_READ : 0) | (perm[1] == 'w' ? PROT_WRITE : 0) | (perm[2] == 'x' ? PROT_EXEC : 0); found = 1; break; }
                prev_end = en;
            }
            s = nl + 1;
        }
        have = (size_t)(buf + have - s); memmove(buf, s, have);
    }
    close(fd);
    if (!found) { *lo = prev_end; *hi = (uintptr_t)1 << 47; *prot = -1; }
    return 0;
}
#endif
static DWORD win_prot(int p) {
    if (p & PROT_EXEC) return (p & PROT_WRITE) ? PAGE_EXECUTE_READWRITE : (p & PROT_READ) ? PAGE_EXECUTE_READ : PAGE_EXECUTE;
    return (p & PROT_WRITE) ? PAGE_READWRITE : (p & PROT_READ) ? PAGE_READONLY : PAGE_NOACCESS;
}
SIZE_T VirtualQuery(const void *addr, MEMORY_BASIC_INFORMATION *mi, SIZE_T len) {
    if (len < sizeof *mi) { errno = EINVAL; return 0; }
    size_t pg = host_page(); uintptr_t a = (uintptr_t)addr & ~(uintptr_t)(pg - 1);
    memset(mi, 0, sizeof *mi);
    pthread_rwlock_rdlock(&g_vr_lock);
    int i = vr_find(a);
    if (i >= 0) {
        VRegion *r = &g_vr[i]; size_t k = (a - r->base) / pg, n = r->size / pg, j = k;
        uint16_t p = r->prot[k]; while (j < n && r->prot[j] == p) j++;
        mi->BaseAddress = (void *)a; mi->AllocationBase = (void *)r->base; mi->AllocationProtect = r->alloc_protect;
        mi->RegionSize = (j - k) * pg; mi->State = p ? MEM_COMMIT : MEM_RESERVE; mi->Protect = p; mi->Type = MEM_PRIVATE_;
        pthread_rwlock_unlock(&g_vr_lock);
        return sizeof *mi;
    }
    pthread_rwlock_unlock(&g_vr_lock);
    uintptr_t lo, hi; int prot;
#ifdef PLAT_MACOS
    mach_vm_address_t ra = a; mach_vm_size_t rs = 0; vm_region_basic_info_data_64_t bi; mach_msg_type_number_t cnt = VM_REGION_BASIC_INFO_COUNT_64; mach_port_t obj;
    kern_return_t kr = mach_vm_region(mach_task_self(), &ra, &rs, VM_REGION_BASIC_INFO_64, (vm_region_info_t)&bi, &cnt, &obj);
    if (kr != KERN_SUCCESS) { lo = a; hi = (uintptr_t)1 << 47; prot = -1; }
    else if (ra > a) { lo = a; hi = (uintptr_t)ra; prot = -1; }
    else { lo = (uintptr_t)ra; hi = (uintptr_t)(ra + rs); prot = bi.protection & (VM_PROT_READ | VM_PROT_WRITE | VM_PROT_EXECUTE); }
#else
    if (maps_query(a, &lo, &hi, &prot)) return 0;
#endif
    mi->BaseAddress = (void *)a; mi->RegionSize = hi > a ? hi - a : pg;
    if (prot < 0) { mi->State = MEM_FREE; mi->Protect = PAGE_NOACCESS; return sizeof *mi; }
    mi->AllocationBase = (void *)lo; mi->State = MEM_COMMIT; mi->Protect = win_prot(prot); mi->AllocationProtect = mi->Protect; mi->Type = MEM_PRIVATE_;
    return sizeof *mi;
}
BOOL VirtualProtect(void *addr, SIZE_T size, DWORD protect, DWORD *old) {
    size_t pg = host_page();
    /* host pages: a 4 KiB request on a 16 KiB-page Mac changes the whole 16 KiB page holding it */
    uintptr_t a = (uintptr_t)addr & ~(uintptr_t)(pg - 1), e = ((uintptr_t)addr + size + pg - 1) & ~(uintptr_t)(pg - 1);
    pthread_rwlock_wrlock(&g_vr_lock);
    int i = vr_find(a);
    if (i >= 0) {
        VRegion *r = &g_vr[i];
        if (e > r->base + r->size) { pthread_rwlock_unlock(&g_vr_lock); errno = EINVAL; return FALSE; }
        for (uintptr_t x = a; x < e; x += pg) if (!r->prot[(x - r->base) / pg]) { pthread_rwlock_unlock(&g_vr_lock); errno = EINVAL; return FALSE; }   /* ERROR_INVALID_ADDRESS: not committed */
        if (old) *old = r->prot[(a - r->base) / pg];
        if (mprotect((void *)a, e - a, host_prot(protect))) { pthread_rwlock_unlock(&g_vr_lock); return FALSE; }
        vr_set(r, a, e, (uint16_t)protect);
        pthread_rwlock_unlock(&g_vr_lock); return TRUE;
    }
    pthread_rwlock_unlock(&g_vr_lock);
    MEMORY_BASIC_INFORMATION mi;
    if (old) *old = VirtualQuery((void *)a, &mi, sizeof mi) && mi.State == MEM_COMMIT ? mi.Protect : PAGE_NOACCESS;
    return mprotect((void *)a, e - a, host_prot(protect)) == 0;
}
void GetSystemInfo(SYSTEM_INFO *si) {
    memset(si, 0, sizeof *si);
#if defined(__aarch64__)
    si->wProcessorArchitecture = 12;        /* PROCESSOR_ARCHITECTURE_ARM64 */
#else
    si->wProcessorArchitecture = 9;         /* PROCESSOR_ARCHITECTURE_AMD64 */
#endif
    si->dwPageSize = (DWORD)host_page();
    si->dwAllocationGranularity = host_page() > 0x10000 ? (DWORD)host_page() : 0x10000;
    si->lpMinimumApplicationAddress = (void *)(uintptr_t)0x10000; si->lpMaximumApplicationAddress = (void *)(((uintptr_t)1 << 47) - 1);
    long n = sysconf(_SC_NPROCESSORS_ONLN); if (n < 1) n = 1;
    si->dwNumberOfProcessors = (DWORD)n; si->dwActiveProcessorMask = n >= 64 ? ~(DWORD_PTR)0 : (((DWORD_PTR)1 << n) - 1);
}
BOOL GlobalMemoryStatusEx(MEMORYSTATUSEX *m) {
    uint64_t total = 0, avail = 0;
#ifdef PLAT_MACOS
    size_t l = sizeof total; sysctlbyname("hw.memsize", &total, &l, NULL, 0);
    vm_statistics64_data_t vs; mach_msg_type_number_t c = HOST_VM_INFO64_COUNT;
    if (host_statistics64(mach_host_self(), HOST_VM_INFO64, (host_info64_t)&vs, &c) == KERN_SUCCESS)
        avail = ((uint64_t)vs.free_count + vs.inactive_count + vs.purgeable_count) * (uint64_t)vm_page_size;
#else
    struct sysinfo s; if (!sysinfo(&s)) { total = (uint64_t)s.totalram * s.mem_unit; avail = ((uint64_t)s.freeram + s.bufferram) * s.mem_unit; }
    FILE *f = fopen("/proc/meminfo", "r");          /* MemAvailable counts the page cache that can go */
    if (f) { char ln[128]; unsigned long long kb; while (fgets(ln, sizeof ln, f)) if (sscanf(ln, "MemAvailable: %llu kB", &kb) == 1) { avail = kb * 1024ull; break; } fclose(f); }
#endif
    m->dwMemoryLoad = total ? (DWORD)(100 - avail * 100 / total) : 0;
    m->ullTotalPhys = total; m->ullAvailPhys = avail; m->ullTotalPageFile = total; m->ullAvailPageFile = avail;
    m->ullTotalVirtual = (ULONGLONG)1 << 47; m->ullAvailVirtual = (ULONGLONG)1 << 46; m->ullAvailExtendedVirtual = 0;
    return TRUE;
}

/* ================================================================== modules (HMODULE = load address) */
typedef struct { void *base, *dl; } ModEntry;
static ModEntry g_mods[64]; static int g_nmods; static pthread_mutex_t g_mod_lock = PTHREAD_MUTEX_INITIALIZER;
static int exe_path(char *out, size_t n) {
#ifdef PLAT_MACOS
    char tmp[PATH_MAX]; uint32_t sz = sizeof tmp;
    if (_NSGetExecutablePath(tmp, &sz)) return -1;
    if (!realpath(tmp, out)) snprintf(out, n, "%s", tmp);
#else
    ssize_t r = readlink("/proc/self/exe", out, n - 1); if (r < 0) return -1; out[r] = 0;
#endif
    return 0;
}
#ifdef PLAT_LINUX
static int first_phdr(struct dl_phdr_info *info, size_t size, void *data) {
    (void)size; uintptr_t lo = UINTPTR_MAX;
    for (int i = 0; i < info->dlpi_phnum; i++) if (info->dlpi_phdr[i].p_type == PT_LOAD && info->dlpi_phdr[i].p_vaddr < lo) lo = info->dlpi_phdr[i].p_vaddr;
    *(uintptr_t *)data = info->dlpi_addr + (lo == UINTPTR_MAX ? 0 : lo);
    return 1;   /* the first entry is the program */
}
#endif
static void *exe_base(void) {
    static void *base;
    if (!base) {
#ifdef PLAT_MACOS
        base = (void *)_dyld_get_image_header(0);
#else
        uintptr_t b = 0; dl_iterate_phdr(first_phdr, &b); base = (void *)b;
#endif
    }
    return base;
}
static void *base_of_dl(void *dl, const char *path) {  /* the load address of a dlopen handle */
    if (!dl) return NULL;
#ifdef PLAT_MACOS
    (void)path;
    for (uint32_t i = 0; i < _dyld_image_count(); i++) {
        void *h = dlopen(_dyld_get_image_name(i), RTLD_NOLOAD | RTLD_LAZY);
        if (h) { dlclose(h); if (h == dl) return (void *)_dyld_get_image_header(i); }
    }
    return NULL;
#else
    (void)path;
    struct link_map *lm = NULL;
    if (dlinfo(dl, RTLD_DI_LINKMAP, &lm) || !lm) return NULL;
    Dl_info di; return dladdr((void *)lm->l_ld, &di) ? di.dli_fbase : (void *)lm->l_addr;
#endif
}
static void mod_remember(void *base, void *dl) {
    pthread_mutex_lock(&g_mod_lock);
    for (int i = 0; i < g_nmods; i++) if (g_mods[i].base == base) { pthread_mutex_unlock(&g_mod_lock); return; }
    if (g_nmods < (int)_countof(g_mods)) g_mods[g_nmods++] = (ModEntry){base, dl};
    pthread_mutex_unlock(&g_mod_lock);
}
static void *dl_of(HMODULE m) {
    if (m == exe_base()) return dlopen(NULL, RTLD_LAZY);
    pthread_mutex_lock(&g_mod_lock);
    for (int i = 0; i < g_nmods; i++) if (g_mods[i].base == m) { void *d = g_mods[i].dl; pthread_mutex_unlock(&g_mod_lock); return d; }
    pthread_mutex_unlock(&g_mod_lock);
    Dl_info di;
    if (!m || !dladdr(m, &di) || di.dli_fbase != m) return NULL;
    void *d = dlopen(di.dli_fname, RTLD_NOLOAD | RTLD_LAZY);
    if (d) mod_remember(m, d);
    return d;
}
#ifdef PLAT_MACOS
#define DLL_EXT ".dylib"
#else
#define DLL_EXT ".so"
#endif
/* "x.dll" -> libx.dylib / x.dylib next to the program, then the same names on the loader's search path */
static void *dl_named(const char *name, int flags) {
    char nm[MAX_PATH]; snprintf(nm, sizeof nm, "%s", name); plat_path(nm);
    const char *versioned = NULL;
    if (!strcasecmp(nm, "vulkan-1.dll")) {
#ifdef PLAT_MACOS
        versioned = "libvulkan.1.dylib";
#else
        versioned = "libvulkan.so.1";
#endif
    } else if (!strcasecmp(nm, "opus.dll")) {
#ifdef PLAT_MACOS
        versioned = "libopus.0.dylib";
#else
        versioned = "libopus.so.0";
#endif
    }
    if (versioned) {
        char absolute[MAX_PATH];
        if (!exe_path(absolute, sizeof absolute)) {
            char *base = strrchr(absolute, '/');
            if (base) {
                size_t offset = (size_t)(base + 1 - absolute);
                if (strlen(versioned) < sizeof absolute - offset) {
                    strcpy(base + 1, versioned);
                    void *handle = dlopen(absolute, flags);
                    if (handle) return handle;
                }
            }
        }
        return dlopen(versioned, flags);
    }
    size_t l = strlen(nm);
    if (l < 4 || strcasecmp(nm + l - 4, ".dll")) return dlopen(nm, flags);
    nm[l - 4] = 0;
    char dir[MAX_PATH] = "", cand[MAX_PATH * 2];
    const char *base = strrchr(nm, '/');
    if (!base) { if (!exe_path(dir, sizeof dir)) { char *s = strrchr(dir, '/'); if (s) s[1] = 0; else dir[0] = 0; } base = nm; }
    else { size_t d = (size_t)(base - nm) + 1; memcpy(dir, nm, d); dir[d] = 0; base++; }
    const char *fmt[2] = {"%slib%s" DLL_EXT, "%s%s" DLL_EXT};
    for (int pass = 0; pass < 2; pass++)
        for (int k = 0; k < 2; k++) {
            snprintf(cand, sizeof cand, fmt[k], pass ? "" : dir, base);
            if (!pass && !dir[0]) continue;
            void *h = dlopen(cand, flags); if (h) return h;
        }
    return NULL;
}
HMODULE LoadLibraryA(LPCSTR name) {
    void *dl = dl_named(name, RTLD_NOW | RTLD_LOCAL);
    if (!dl) { errno = ENOENT; return NULL; }
    void *base = base_of_dl(dl, name);
    if (!base) { dlclose(dl); errno = ENOENT; return NULL; }
    mod_remember(base, dl);
    return base;
}
FARPROC GetProcAddress(HMODULE m, LPCSTR name) {
    void *dl = dl_of(m); if (!dl) return NULL;
    return (FARPROC)dlsym(dl, name);
}
BOOL FreeLibrary(HMODULE m) {
    pthread_mutex_lock(&g_mod_lock);
    for (int i = 0; i < g_nmods; i++) if (g_mods[i].base == m) {
        void *d = g_mods[i].dl; g_mods[i] = g_mods[--g_nmods]; pthread_mutex_unlock(&g_mod_lock); return dlclose(d) == 0;
    }
    pthread_mutex_unlock(&g_mod_lock);
    return FALSE;
}
HMODULE GetModuleHandleA(LPCSTR name) {
    if (!name) return exe_base();
    void *dl = dl_named(name, RTLD_NOLOAD | RTLD_LAZY);      /* "ntdll.dll" and the like: NULL, callers fall back */
    if (!dl) return NULL;
    void *base = base_of_dl(dl, name); dlclose(dl);
    return base;
}
DWORD GetModuleFileNameA(HMODULE m, LPSTR out, DWORD n) {
    char p[MAX_PATH]; Dl_info di;
    if (!m || m == exe_base()) { if (exe_path(p, sizeof p)) return 0; }
    else if (dladdr(m, &di) && di.dli_fname) snprintf(p, sizeof p, "%s", di.dli_fname);
    else return 0;
    if (!n) return 0;
    size_t l = strlen(p); if (l >= n) { memcpy(out, p, n - 1); out[n - 1] = 0; errno = ENOBUFS; return n; }
    memcpy(out, p, l + 1); return (DWORD)l;
}
BOOL GetModuleHandleExA(DWORD flags, LPCSTR addr, HMODULE *out) {
    *out = NULL;
    if (!(flags & GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS)) { *out = GetModuleHandleA(addr); return *out != NULL; }
    Dl_info di;
    if (!dladdr(addr, &di) || !di.dli_fbase) { errno = ENOENT; return FALSE; }
    *out = di.dli_fbase; return TRUE;
}

/* ================================================================== files and folders */
void plat_path(char *p) { for (; *p; p++) if (*p == '\\') *p = '/'; }
#define FIXPATH(dst, src) char dst[MAX_PATH]; snprintf(dst, sizeof dst, "%s", (src)); plat_path(dst)
static DWORD attrs_of(const char *path, const struct stat *st) {
    DWORD a = S_ISDIR(st->st_mode) ? FILE_ATTRIBUTE_DIRECTORY : 0;
    if (!(st->st_mode & S_IWUSR)) a |= FILE_ATTRIBUTE_READONLY;
    const char *b = strrchr(path, '/'); b = b ? b + 1 : path;
    if (b[0] == '.' && b[1] && strcmp(b, "..")) a |= FILE_ATTRIBUTE_HIDDEN;
    return a ? a : FILE_ATTRIBUTE_NORMAL;
}
DWORD GetFileAttributesA(LPCSTR path) {
    FIXPATH(p, path); struct stat st;
    if (stat(p, &st)) return INVALID_FILE_ATTRIBUTES;
    return attrs_of(p, &st);
}
BOOL CreateDirectoryA(LPCSTR path, LPSECURITY_ATTRIBUTES sa) { (void)sa; FIXPATH(p, path); return mkdir(p, 0755) == 0; }
BOOL DeleteFileA(LPCSTR path) { FIXPATH(p, path); return unlink(p) == 0; }
BOOL RemoveDirectoryA(LPCSTR path) { FIXPATH(p, path); return rmdir(p) == 0; }
BOOL CopyFileA(LPCSTR from, LPCSTR to, BOOL fail_if_exists) {
    FIXPATH(f, from); FIXPATH(t, to);
    int in = open(f, O_RDONLY | O_CLOEXEC); if (in < 0) return FALSE;
    struct stat st; fstat(in, &st);
    int out = open(t, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC | (fail_if_exists ? O_EXCL : 0), st.st_mode & 0777);
    if (out < 0) { int e = errno; close(in); errno = e; return FALSE; }
    char buf[1 << 16]; ssize_t n; int ok = 1;
    while ((n = read(in, buf, sizeof buf)) > 0) {
        for (ssize_t w = 0; w < n;) { ssize_t k = write(out, buf + w, (size_t)(n - w)); if (k <= 0) { if (errno == EINTR) continue; ok = 0; break; } w += k; }
        if (!ok) break;
    }
    if (n < 0) ok = 0;
    int e = errno; close(in); if (close(out)) ok = 0;
    if (!ok) { unlink(t); errno = e; }
    return ok;
}
BOOL MoveFileExA(LPCSTR from, LPCSTR to, DWORD flags) {
    FIXPATH(f, from); FIXPATH(t, to); struct stat st;
    if (!(flags & MOVEFILE_REPLACE_EXISTING) && !lstat(t, &st)) { errno = EEXIST; return FALSE; }
    if (!rename(f, t)) { if (flags & MOVEFILE_WRITE_THROUGH) sync(); return TRUE; }
    if (errno != EXDEV) return FALSE;
    if (!CopyFileA(f, t, FALSE)) return FALSE;             /* another volume: copy, then remove the original */
    unlink(f); return TRUE;
}
DWORD GetCurrentDirectoryA(DWORD n, LPSTR out) {
    char p[MAX_PATH]; if (!getcwd(p, sizeof p)) return 0;
    size_t l = strlen(p); if (l + 1 > n) return (DWORD)(l + 1);
    memcpy(out, p, l + 1); return (DWORD)l;
}
BOOL SetCurrentDirectoryA(LPCSTR path) { FIXPATH(p, path); return chdir(p) == 0; }
DWORD GetFullPathNameA(LPCSTR path, DWORD n, LPSTR out, LPSTR *file_part) {
    char in[MAX_PATH], full[MAX_PATH * 2];
    snprintf(in, sizeof in, "%s", path); plat_path(in);
    if (in[0] == '/') snprintf(full, sizeof full, "%s", in);
    else { char cwd[MAX_PATH]; if (!getcwd(cwd, sizeof cwd)) return 0; snprintf(full, sizeof full, "%s/%s", cwd, in); }
    /* normalise "." and ".." and repeated slashes, as Windows does (without touching the disk) */
    char res[MAX_PATH * 2]; size_t rl = 0; res[0] = 0;
    for (char *s = full, *seg; *s;) {
        while (*s == '/') s++;
        if (!*s) break;
        seg = s; while (*s && *s != '/') s++;
        size_t sl = (size_t)(s - seg);
        if (sl == 1 && seg[0] == '.') continue;
        if (sl == 2 && seg[0] == '.' && seg[1] == '.') { while (rl && res[rl - 1] != '/') rl--; if (rl) rl--; res[rl] = 0; continue; }
        if (rl + sl + 2 >= sizeof res) break;
        res[rl++] = '/'; memcpy(res + rl, seg, sl); rl += sl; res[rl] = 0;
    }
    if (!rl) { res[0] = '/'; res[1] = 0; rl = 1; }
    size_t tl = strlen(full); if (tl && full[tl - 1] == '/' && res[rl - 1] != '/' && rl + 1 < sizeof res) { res[rl++] = '/'; res[rl] = 0; }
    if (rl + 1 > n) return (DWORD)(rl + 1);
    memcpy(out, res, rl + 1);
    if (file_part) { char *s = strrchr(out, '/'); *file_part = s && s[1] ? s + 1 : NULL; }
    return (DWORD)rl;
}
char *_fullpath(char *out, const char *path, size_t cap) {
    char tmp[MAX_PATH * 2];
    if (!path || !cap) return NULL;
    DWORD n = GetFullPathNameA(path, sizeof tmp, tmp, NULL);
    if (!n || n >= cap || n >= sizeof tmp) return NULL;
    if (!out && !(out = malloc(cap))) return NULL;          /* as the CRT: NULL out allocates */
    memcpy(out, tmp, n + 1); return out;
}
DWORD GetPrivateProfileStringA(LPCSTR section, LPCSTR key, LPCSTR def, LPSTR out, DWORD cap, LPCSTR file) {
    if (!out || !cap) return 0;
    snprintf(out, cap, "%s", def ? def : "");
    if (!file || !section || !key) return (DWORD)strlen(out);
    FIXPATH(p, file);
    FILE *f = fopen(p, "rb"); if (!f) return (DWORD)strlen(out);
    char line[2048]; int in = 0;
    while (fgets(line, sizeof line, f)) {
        char *s = line, *e;
        if ((unsigned char)s[0] == 0xef && (unsigned char)s[1] == 0xbb && (unsigned char)s[2] == 0xbf) s += 3;   /* UTF-8 BOM */
        while (*s == ' ' || *s == '\t') s++;
        e = s + strlen(s); while (e > s && (e[-1] == ' ' || e[-1] == '\t' || e[-1] == '\r' || e[-1] == '\n')) *--e = 0;
        if (!*s || *s == ';' || *s == '#') continue;
        if (*s == '[') { char *c = strchr(s, ']'); if (c) { *c = 0; in = !strcasecmp(s + 1, section); } continue; }
        char *eq = strchr(s, '=');
        if (!in || !eq) continue;
        char *k = eq; while (k > s && (k[-1] == ' ' || k[-1] == '\t')) k--;
        *k = 0;
        if (strcasecmp(s, key)) continue;
        char *v = eq + 1; while (*v == ' ' || *v == '\t') v++;
        size_t l = strlen(v);
        if (l >= 2 && ((v[0] == '"' && v[l - 1] == '"') || (v[0] == '\'' && v[l - 1] == '\''))) { v[l - 1] = 0; v++; }
        snprintf(out, cap, "%s", v);
        break;
    }
    fclose(f);
    return (DWORD)strlen(out);
}
DWORD GetTempPathA(DWORD n, LPSTR out) {
    const char *t = getenv("TMPDIR"); if (!t || !*t) t = "/tmp";
    char p[MAX_PATH]; size_t l = (size_t)snprintf(p, sizeof p, "%s%s", t, t[strlen(t) - 1] == '/' ? "" : "/");
    if (l + 1 > n) return (DWORD)(l + 1);
    memcpy(out, p, l + 1); return (DWORD)l;
}
struct PlatFind { uint32_t magic; DIR *d; char dir[MAX_PATH]; char pat[MAX_PATH]; };
#define PLAT_FIND_MAGIC 0x46494e44u
static void filetime_of(const struct timespec *ts, FILETIME *ft) {       /* 100 ns ticks since 1601 */
    uint64_t t = ((uint64_t)ts->tv_sec + 11644473600ull) * 10000000ull + (uint64_t)ts->tv_nsec / 100u;
    ft->dwLowDateTime = (DWORD)t; ft->dwHighDateTime = (DWORD)(t >> 32);
}
static uint64_t filetime_value(const FILETIME *t) {
    return ((uint64_t)t->dwHighDateTime << 32) | t->dwLowDateTime;
}
LONG CompareFileTime(const FILETIME *a, const FILETIME *b) {
    uint64_t x = filetime_value(a), y = filetime_value(b);
    return (x > y) - (x < y);
}
void GetSystemTimeAsFileTime(FILETIME *out) {
    struct timespec now;
    clock_gettime(CLOCK_REALTIME, &now);
    filetime_of(&now, out);
}
static BOOL system_time(time_t seconds, WORD ms, BOOL local, SYSTEMTIME *out) {
    struct tm tm;
    if (!(local ? localtime_r(&seconds, &tm) : gmtime_r(&seconds, &tm))) return FALSE;
    *out = (SYSTEMTIME){tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_wday, tm.tm_mday,
                        tm.tm_hour, tm.tm_min, tm.tm_sec, ms};
    return TRUE;
}
BOOL FileTimeToSystemTime(const FILETIME *in, SYSTEMTIME *out) {
    uint64_t ticks = filetime_value(in);
    time_t seconds = (int64_t)(ticks / 10000000) - 11644473600LL;
    return system_time(seconds, (ticks / 10000) % 1000, FALSE, out);
}
BOOL SystemTimeToTzSpecificLocalTime(const void *zone, const SYSTEMTIME *in, SYSTEMTIME *out) {
    if (zone) return FALSE;
    struct tm utc = {.tm_year = in->wYear - 1900, .tm_mon = in->wMonth - 1,
                     .tm_mday = in->wDay, .tm_hour = in->wHour, .tm_min = in->wMinute, .tm_sec = in->wSecond};
    return system_time(timegm(&utc), in->wMilliseconds, TRUE, out);
}
void GetLocalTime(SYSTEMTIME *out) {
    struct timespec now;
    clock_gettime(CLOCK_REALTIME, &now);
    system_time(now.tv_sec, now.tv_nsec / 1000000, TRUE, out);
}
void GetSystemTime(SYSTEMTIME *out) {
    FILETIME now;
    GetSystemTimeAsFileTime(&now);
    FileTimeToSystemTime(&now, out);
}
BOOL GetFileAttributesExA(LPCSTR path, int level, WIN32_FILE_ATTRIBUTE_DATA *out) {
    if (level != GetFileExInfoStandard) return FALSE;
    FIXPATH(p, path);
    struct stat st;
    if (stat(p, &st)) return FALSE;
    out->dwFileAttributes = attrs_of(p, &st);
    uint64_t size = S_ISDIR(st.st_mode) ? 0 : (uint64_t)st.st_size;
    out->nFileSizeHigh = (DWORD)(size >> 32);
    out->nFileSizeLow = (DWORD)size;
#ifdef PLAT_MACOS
    filetime_of(&st.st_birthtimespec, &out->ftCreationTime);
    filetime_of(&st.st_atimespec, &out->ftLastAccessTime);
    filetime_of(&st.st_mtimespec, &out->ftLastWriteTime);
#else
    filetime_of(&st.st_ctim, &out->ftCreationTime);
    filetime_of(&st.st_atim, &out->ftLastAccessTime);
    filetime_of(&st.st_mtim, &out->ftLastWriteTime);
#endif
    return TRUE;
}
BOOL plat_random(void *out, size_t size) {
#ifdef PLAT_MACOS
    arc4random_buf(out, size);
#else
    unsigned char *cursor = out;
    while (size) {
        ssize_t count = getrandom(cursor, size, 0);
        if (count < 0 && errno == EINTR) continue;
        if (count <= 0) return FALSE;
        cursor += count;
        size -= (size_t)count;
    }
#endif
    return TRUE;
}
static int find_next(PlatFind *f, WIN32_FIND_DATAA *fd) {
    struct dirent *e;
    while ((e = readdir(f->d))) {
        if (fnmatch(f->pat, e->d_name, FNM_CASEFOLD)) continue;
        char full[MAX_PATH * 2]; snprintf(full, sizeof full, "%s/%s", f->dir, e->d_name);
        struct stat st; memset(fd, 0, sizeof *fd);
        if (stat(full, &st) && lstat(full, &st)) memset(&st, 0, sizeof st);
        fd->dwFileAttributes = attrs_of(e->d_name, &st);
        if (S_ISLNK(st.st_mode)) fd->dwFileAttributes |= FILE_ATTRIBUTE_REPARSE_POINT;
        uint64_t sz = S_ISDIR(st.st_mode) ? 0 : (uint64_t)st.st_size;
        fd->nFileSizeHigh = (DWORD)(sz >> 32); fd->nFileSizeLow = (DWORD)sz;
#ifdef PLAT_MACOS
        filetime_of(&st.st_birthtimespec, &fd->ftCreationTime); filetime_of(&st.st_atimespec, &fd->ftLastAccessTime); filetime_of(&st.st_mtimespec, &fd->ftLastWriteTime);
#else
        filetime_of(&st.st_ctim, &fd->ftCreationTime); filetime_of(&st.st_atim, &fd->ftLastAccessTime); filetime_of(&st.st_mtim, &fd->ftLastWriteTime);
#endif
        snprintf(fd->cFileName, sizeof fd->cFileName, "%s", e->d_name);
        return 1;
    }
    return 0;
}
HANDLE FindFirstFileA(LPCSTR pattern, WIN32_FIND_DATAA *fd) {
    PlatFind *f = calloc(1, sizeof *f); f->magic = PLAT_FIND_MAGIC;
    FIXPATH(p, pattern);
    char *s = strrchr(p, '/');
    if (s) { *s = 0; snprintf(f->dir, sizeof f->dir, "%s", p[0] ? p : "/"); snprintf(f->pat, sizeof f->pat, "%s", s + 1); }
    else { strcpy(f->dir, "."); snprintf(f->pat, sizeof f->pat, "%s", p); }
    if (!strcmp(f->pat, "*.*")) strcpy(f->pat, "*");        /* Windows: "*.*" also matches names with no dot */
    if (!(f->d = opendir(f->dir))) { free(f); errno = ENOENT; return INVALID_HANDLE_VALUE; }
    if (!find_next(f, fd)) { closedir(f->d); free(f); errno = ENOENT; return INVALID_HANDLE_VALUE; }
    return f;
}
BOOL FindNextFileA(HANDLE h, WIN32_FIND_DATAA *fd) {
    PlatFind *f = h; if (!f || h == INVALID_HANDLE_VALUE || f->magic != PLAT_FIND_MAGIC) { errno = EBADF; return FALSE; }
    if (find_next(f, fd)) return TRUE;
    errno = ENOENT; return FALSE;     /* ERROR_NO_MORE_FILES */
}
BOOL FindClose(HANDLE h) {
    PlatFind *f = h; if (!f || h == INVALID_HANDLE_VALUE || f->magic != PLAT_FIND_MAGIC) return FALSE;
    closedir(f->d); f->magic = 0; free(f); return TRUE;
}
BOOL plat_player_executable(void) {
    char path[MAX_PATH];
    if (exe_path(path, sizeof path)) return FALSE;
    const char *slash = strrchr(path, '/');
    const char *base = slash ? slash + 1 : path;
    return !strcmp(base, "strikers") || !strcmp(base, "strikers_native") || !strcmp(base, "strikers_user");
}
const char *plat_home(void) {
    static char home[MAX_PATH];
    if (!home[0]) {
        const char *h = getenv("HOME");
        if (!h || !*h) { struct passwd *pw = getpwuid(getuid()); h = pw && pw->pw_dir ? pw->pw_dir : "/tmp"; }
        snprintf(home, sizeof home, "%s", h);
    }
    return home;
}
const char *plat_data_dir(void) {
    static char dir[MAX_PATH];
    if (!dir[0]) {
#ifdef PLAT_MACOS
        snprintf(dir, sizeof dir, "%s/Library/Application Support", plat_home());
#else
        const char *x = getenv("XDG_DATA_HOME");
        if (x && x[0] == '/') snprintf(dir, sizeof dir, "%s", x); else snprintf(dir, sizeof dir, "%s/.local/share", plat_home());
#endif
    }
    return dir;
}

/* ================================================================== UTF-8 <-> wchar_t (32-bit code points). CP_ACP is UTF-8 here. */
int MultiByteToWideChar(UINT cp, DWORD flags, const char *s, int n, wchar_t *out, int cap) {
    (void)cp;
    const unsigned char *p = (const unsigned char *)s, *e = n < 0 ? NULL : p + n;
    int k = 0;
    for (;;) {
        if (e ? p >= e : 0) break;
        uint32_t c = *p, need = 0, min = 0;
        if (c < 0x80) need = 0; else if ((c & 0xE0) == 0xC0) { c &= 0x1F; need = 1; min = 0x80; }
        else if ((c & 0xF0) == 0xE0) { c &= 0x0F; need = 2; min = 0x800; } else if ((c & 0xF8) == 0xF0) { c &= 0x07; need = 3; min = 0x10000; }
        else { if (flags & MB_ERR_INVALID_CHARS) { errno = EILSEQ; return 0; } c = 0xFFFD; need = 0; }
        p++;
        uint32_t i = 0;
        for (; i < need && (!e || p < e) && (*p & 0xC0) == 0x80; i++, p++) c = (c << 6) | (*p & 0x3F);
        if (i < need || (need && (c < min || c > 0x10FFFF || (c >= 0xD800 && c < 0xE000)))) {
            if (flags & MB_ERR_INVALID_CHARS) { errno = EILSEQ; return 0; }
            c = 0xFFFD;
        }
        if (cap) { if (k >= cap) { errno = ENOBUFS; return 0; } out[k] = (wchar_t)c; }
        k++;
        if (!e && c == 0) break;           /* n == -1: the terminator is converted and counted */
    }
    return k;
}
int WideCharToMultiByte(UINT cp, DWORD flags, const wchar_t *s, int n, char *out, int cap, const char *def, BOOL *used) {
    (void)cp; (void)flags; (void)def;
    if (used) *used = FALSE;
    int k = 0;
    for (int i = 0; n < 0 || i < n; i++) {
        uint32_t c = (uint32_t)s[i]; unsigned char b[4]; int l;
        if (c > 0x10FFFF || (c >= 0xD800 && c < 0xE000)) c = 0xFFFD;
        if (c < 0x80) { b[0] = (unsigned char)c; l = 1; }
        else if (c < 0x800) { b[0] = (unsigned char)(0xC0 | c >> 6); b[1] = (unsigned char)(0x80 | (c & 0x3F)); l = 2; }
        else if (c < 0x10000) { b[0] = (unsigned char)(0xE0 | c >> 12); b[1] = (unsigned char)(0x80 | ((c >> 6) & 0x3F)); b[2] = (unsigned char)(0x80 | (c & 0x3F)); l = 3; }
        else { b[0] = (unsigned char)(0xF0 | c >> 18); b[1] = (unsigned char)(0x80 | ((c >> 12) & 0x3F)); b[2] = (unsigned char)(0x80 | ((c >> 6) & 0x3F)); b[3] = (unsigned char)(0x80 | (c & 0x3F)); l = 4; }
        if (cap) { if (k + l > cap) { errno = ENOBUFS; return 0; } memcpy(out + k, b, (size_t)l); }
        k += l;
        if (n < 0 && c == 0) break;
    }
    return k;
}

/* ================================================================== environment and process */
DWORD GetEnvironmentVariableA(LPCSTR name, LPSTR out, DWORD n) {
    const char *v = getenv(name); if (!v) { errno = 203; return 0; }   /* ERROR_ENVVAR_NOT_FOUND */
    size_t l = strlen(v); if (l + 1 > n) return (DWORD)(l + 1);
    memcpy(out, v, l + 1); return (DWORD)l;
}
BOOL SetEnvironmentVariableA(LPCSTR name, LPCSTR value) { return (value ? setenv(name, value, 1) : unsetenv(name)) == 0; }
/* ExitProcess ends the process without running atexit handlers or C++ destructors while other threads still run
 * (Windows ends the other threads first); stdio is flushed. */
void ExitProcess(UINT code) { fflush(NULL); _exit((int)code); }
BOOL TerminateProcess(HANDLE p, UINT code) {
    if (p == PSEUDO_PROCESS) { fflush(NULL); _exit((int)code); }
    errno = EINVAL; return FALSE;
}
BOOL IsDebuggerPresent(void) {
#ifdef PLAT_MACOS
    struct kinfo_proc kp; size_t l = sizeof kp; int mib[4] = {CTL_KERN, KERN_PROC, KERN_PROC_PID, getpid()};
    memset(&kp, 0, sizeof kp);
    return sysctl(mib, 4, &kp, &l, NULL, 0) == 0 && (kp.kp_proc.p_flag & P_TRACED) != 0;
#else
    FILE *f = fopen("/proc/self/status", "r"); if (!f) return FALSE;
    char ln[128]; int pid = 0; while (fgets(ln, sizeof ln, f)) if (sscanf(ln, "TracerPid: %d", &pid) == 1) break;
    fclose(f); return pid != 0;
#endif
}
void OutputDebugStringA(LPCSTR s) { if (s) { fputs(s, stderr); fflush(stderr); } }
/* SDL's message box: works before SDL_Init and with no window. When it cannot show (no display), the text goes to stderr
 * and the answer is the default button (IDOK / IDYES). */
int MessageBoxA(void *owner, LPCSTR text, LPCSTR caption, UINT type) {
    (void)owner;
    SDL_MessageBoxFlags fl = (type & 0xF0) == MB_ICONERROR ? SDL_MESSAGEBOX_ERROR : (type & 0xF0) == MB_ICONWARNING ? SDL_MESSAGEBOX_WARNING : SDL_MESSAGEBOX_INFORMATION;
    if ((type & 0xF) == MB_YESNO) {
        SDL_MessageBoxButtonData b[2] = {{SDL_MESSAGEBOX_BUTTON_RETURNKEY_DEFAULT, IDYES, "Yes"}, {SDL_MESSAGEBOX_BUTTON_ESCAPEKEY_DEFAULT, IDNO, "No"}};
        SDL_MessageBoxData d = {fl, NULL, caption ? caption : "", text ? text : "", 2, b, NULL};
        int hit = IDYES;
        if (SDL_ShowMessageBox(&d, &hit)) return hit;
        fprintf(stderr, "%s: %s\n", caption ? caption : "", text ? text : ""); return IDYES;
    }
    if (!SDL_ShowSimpleMessageBox(fl, caption ? caption : "", text ? text : "", NULL)) fprintf(stderr, "%s: %s\n", caption ? caption : "", text ? text : "");
    return IDOK;
}

/* ================================================================== fibers
 * plat_ctx_switch(save, to): pushes the callee-saved registers the ABI asks for, stores sp in *save, loads sp = to and pops
 * the other context's registers. FIBER_FLAG_FLOAT_SWITCH: FPCR (arm64) / MXCSR and the x87 control word (x86-64) travel
 * with the fiber, always.
 * arm64 frame (176 bytes): x19..x28, x29, x30, d8..d15, fpcr. x18 is the platform register on macOS: never touched.
 * x86-64 frame (64 bytes): mxcsr, fpu cw, r15, r14, r13, r12, rbx, rbp, return address. */
typedef struct PlatFiber {
    void *data;                    /* first, as on Windows: GetFiberData() is *(void **)GetCurrentFiber() */
    void *sp;
    LPFIBER_START_ROUTINE fn;
    uint8_t *mem; size_t len;      /* the stack mapping (NULL: a converted thread) */
} PlatFiber;
void plat_ctx_switch(void **save, void *to);
void plat_fiber_entry(void);
__attribute__((noreturn, used)) void plat_fiber_main(PlatFiber *f);
#ifdef __APPLE__
#define ASM_SYM(x) "_" #x
#define ASM_FN(x) ".globl _" #x "\n.private_extern _" #x "\n_" #x ":\n"
#elif defined(__aarch64__)
#define ASM_SYM(x) #x
#define ASM_FN(x) ".globl " #x "\n.hidden " #x "\n.type " #x ", %function\n" #x ":\n"
#else
#define ASM_SYM(x) #x
#define ASM_FN(x) ".globl " #x "\n.hidden " #x "\n.type " #x ", @function\n" #x ":\n"
#endif
#if defined(__aarch64__)
__asm__(".text\n.p2align 4\n" ASM_FN(plat_ctx_switch)
    "sub sp, sp, #176\n"
    "stp x19, x20, [sp, #0]\n stp x21, x22, [sp, #16]\n stp x23, x24, [sp, #32]\n stp x25, x26, [sp, #48]\n"
    "stp x27, x28, [sp, #64]\n stp x29, x30, [sp, #80]\n"
    "stp d8, d9, [sp, #96]\n stp d10, d11, [sp, #112]\n stp d12, d13, [sp, #128]\n stp d14, d15, [sp, #144]\n"
    "mrs x9, fpcr\n str x9, [sp, #160]\n"
    "mov x9, sp\n str x9, [x0]\n mov sp, x1\n"
    "ldr x9, [sp, #160]\n msr fpcr, x9\n"
    "ldp x19, x20, [sp, #0]\n ldp x21, x22, [sp, #16]\n ldp x23, x24, [sp, #32]\n ldp x25, x26, [sp, #48]\n"
    "ldp x27, x28, [sp, #64]\n ldp x29, x30, [sp, #80]\n"
    "ldp d8, d9, [sp, #96]\n ldp d10, d11, [sp, #112]\n ldp d12, d13, [sp, #128]\n ldp d14, d15, [sp, #144]\n"
    "add sp, sp, #176\n ret\n"
    ".p2align 4\n" ASM_FN(plat_fiber_entry)
    "mov x0, x19\n mov x29, #0\n bl " ASM_SYM(plat_fiber_main) "\n brk #0\n");
#define FIBER_FRAME 176
static void fiber_frame(PlatFiber *f, uint64_t *fr) {
    memset(fr, 0, FIBER_FRAME);
    fr[0] = (uint64_t)(uintptr_t)f;                                  /* x19 */
    fr[11] = (uint64_t)(uintptr_t)plat_fiber_entry;                  /* x30 */
    uint64_t fpcr; __asm__ volatile("mrs %0, fpcr" : "=r"(fpcr)); fr[20] = fpcr;
}
#elif defined(__x86_64__)
__asm__(".text\n.p2align 4\n" ASM_FN(plat_ctx_switch)
    "pushq %rbp\n pushq %rbx\n pushq %r12\n pushq %r13\n pushq %r14\n pushq %r15\n"
    "subq $8, %rsp\n stmxcsr (%rsp)\n fnstcw 4(%rsp)\n"
    "movq %rsp, (%rdi)\n movq %rsi, %rsp\n"
    "ldmxcsr (%rsp)\n fldcw 4(%rsp)\n addq $8, %rsp\n"
    "popq %r15\n popq %r14\n popq %r13\n popq %r12\n popq %rbx\n popq %rbp\n ret\n"
    ".p2align 4\n" ASM_FN(plat_fiber_entry)
    "movq %rbx, %rdi\n xorl %ebp, %ebp\n andq $-16, %rsp\n call " ASM_SYM(plat_fiber_main) "\n ud2\n");
#define FIBER_FRAME 64
static void fiber_frame(PlatFiber *f, uint64_t *fr) {
    memset(fr, 0, FIBER_FRAME);
    uint32_t csr; uint16_t cw; __asm__ volatile("stmxcsr %0\n fnstcw %1" : "=m"(csr), "=m"(cw));
    fr[0] = csr | (uint64_t)cw << 32;
    fr[5] = (uint64_t)(uintptr_t)f;                                  /* rbx */
    fr[7] = (uint64_t)(uintptr_t)plat_fiber_entry;                   /* return address */
}
#else
#error "fibers: arm64 or x86-64 only"
#endif
static __thread PlatFiber *t_fiber;
void plat_fiber_main(PlatFiber *f) {
    f->fn(f->data);
    ExitThread(0);          /* a fiber function that returns ends its thread, as on Windows */
}
#define FIBER_GUARD 0x10000u
void *CreateFiberEx(SIZE_T commit, SIZE_T reserve, DWORD flags, LPFIBER_START_ROUTINE fn, void *arg) {
    (void)flags;
    size_t pg = host_page(), guard = FIBER_GUARD > pg ? FIBER_GUARD : pg;
    size_t sz = reserve > commit ? reserve : commit; if (!sz) sz = 1u << 20;
    sz = (sz + pg - 1) & ~(pg - 1);
    PlatFiber *f = calloc(1, sizeof *f); if (!f) return NULL;
    /* the stack is touched as used (MAP_NORESERVE / lazy), so a 256 MiB reservation costs address space only */
    void *m = map_fresh(NULL, sz + guard, PROT_READ | PROT_WRITE);
    if (!m) { free(f); errno = ENOMEM; return NULL; }
    mprotect(m, guard, PROT_NONE);                                   /* stacks grow down: the guard is at the bottom */
    f->mem = m; f->len = sz + guard; f->fn = fn; f->data = arg;
    uint8_t *top = (uint8_t *)m + f->len;
    f->sp = top - FIBER_FRAME;
    fiber_frame(f, f->sp);
    return f;
}
void *CreateFiber(SIZE_T stack, LPFIBER_START_ROUTINE fn, void *arg) { return CreateFiberEx(stack, stack, 0, fn, arg); }
void *ConvertThreadToFiberEx(void *arg, DWORD flags) {
    (void)flags;
    if (t_fiber) { errno = 1280; return NULL; }       /* ERROR_ALREADY_FIBER */
    PlatFiber *f = calloc(1, sizeof *f); if (!f) return NULL;
    f->data = arg; t_fiber = f; return f;
}
void *ConvertThreadToFiber(void *arg) { return ConvertThreadToFiberEx(arg, 0); }
BOOL ConvertFiberToThread(void) {
    PlatFiber *f = t_fiber; if (!f) { errno = 1281; return FALSE; }   /* ERROR_ALREADY_THREAD */
    if (!f->mem) free(f);       /* the thread's own fiber; a CreateFiber fiber running here stays for DeleteFiber */
    t_fiber = NULL; return TRUE;
}
BOOL IsThreadAFiber(void) { return t_fiber != NULL; }
void *GetCurrentFiber(void) { return t_fiber; }
void *GetFiberData(void) { return t_fiber ? t_fiber->data : NULL; }
void SwitchToFiber(void *to) {
    PlatFiber *cur = t_fiber, *f = to;
    if (!cur) { fprintf(stderr, "plat: SwitchToFiber from a thread that is not a fiber\n"); abort(); }
    if (f == cur) return;
    t_fiber = f;
    plat_ctx_switch(&cur->sp, f->sp);
}
void DeleteFiber(void *v) {
    PlatFiber *f = v; if (!f) return;
    if (f == t_fiber) { if (f->mem) munmap(f->mem, f->len); free(f); t_fiber = NULL; ExitThread(0); }   /* Windows: deleting the running fiber ends the thread */
    if (f->mem) munmap(f->mem, f->len);
    free(f);
}

/* ================================================================== PLAT_TRY guards
 * The handler is installed on the first PLAT_TRY, so a crash handler installed earlier (hostrt) is the one chained to
 * for faults outside any guard. A handler installed later must chain to the one it replaces for guards to keep working. */
static __thread PlatGuard *t_guard;
static __thread int t_altstack;
static struct sigaction g_old_segv, g_old_bus;
static pthread_once_t g_guard_once = PTHREAD_ONCE_INIT;
static void alt_stack(void) {            /* a fault from a stack overflow needs a stack of its own to be handled on */
    if (t_altstack) return;
    t_altstack = 1;
    stack_t ss = {0}; size_t sz = 0x10000;
    void *m = mmap(NULL, sz, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
    if (m == MAP_FAILED) return;
    stack_t old; if (!sigaltstack(NULL, &old) && !(old.ss_flags & SS_DISABLE)) { munmap(m, sz); return; }   /* someone set one already */
    ss.ss_sp = m; ss.ss_size = sz; ss.ss_flags = 0;
    if (sigaltstack(&ss, NULL)) munmap(m, sz);
}
static void guard_handler(int sig, siginfo_t *si, void *uc) {
    PlatGuard *g = t_guard;
    if (g) { g->addr = si->si_addr; t_guard = g->prev; siglongjmp(g->jb, 1); }
    struct sigaction *old = sig == SIGBUS ? &g_old_bus : &g_old_segv;
    if (old->sa_flags & SA_SIGINFO) { if (old->sa_sigaction) { old->sa_sigaction(sig, si, uc); return; } }
    else if (old->sa_handler != SIG_DFL && old->sa_handler != SIG_IGN) { old->sa_handler(sig); return; }
    /* no one else: the default action, by returning into the same fault with the default disposition */
    struct sigaction d; memset(&d, 0, sizeof d); d.sa_handler = SIG_DFL; sigemptyset(&d.sa_mask); sigaction(sig, &d, NULL);
}
static void guard_install(void) {
    struct sigaction sa; memset(&sa, 0, sizeof sa);
    sa.sa_sigaction = guard_handler; sa.sa_flags = SA_SIGINFO | SA_ONSTACK; sigemptyset(&sa.sa_mask);
    sigaction(SIGSEGV, &sa, &g_old_segv); sigaction(SIGBUS, &sa, &g_old_bus);
}
void plat_guard_push(PlatGuard *g) {
    pthread_once(&g_guard_once, guard_install);
    alt_stack();
    g->addr = NULL; g->prev = t_guard; t_guard = g;
}
void plat_guard_pop(PlatGuard *g) { t_guard = g->prev; }
void RaiseException(DWORD code, DWORD flags, DWORD nargs, const ULONG_PTR *args) {
    fprintf(stderr, "plat: RaiseException 0x%08x (flags %u", (unsigned)code, (unsigned)flags);
    for (DWORD i = 0; i < nargs && i < 15; i++) fprintf(stderr, "%s%llx", i ? " " : ", args ", (unsigned long long)args[i]);
    fprintf(stderr, ")\n"); fflush(stderr);
    abort();
}
