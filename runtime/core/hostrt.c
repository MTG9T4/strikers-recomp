/* SPDX-License-Identifier: GPL-3.0-or-later
 * Upstream: smo-recomp/runtime/core/hostrt.c (0414341471307605b8cb5d0c1a9928db5fe84e07).
 * Adapted for Strikers; see docs/phase2-runtime.md. */
/* Host runtime for the fully lifted game: image loader, relocation, indirect
 * call dispatch, import dispatch with tracing, and crash reporting. */
#if !defined(_WIN32) && !defined(_GNU_SOURCE)
#define _GNU_SOURCE                     /* Linux: REG_RIP and friends in ucontext_t; must come before the first libc header */
#endif
#include <stdio.h>
#include <stdlib.h>
#include "plat.h"
#include "host_cpu.h"
#include "hostrt.h"
#ifdef PLAT_POSIX
#include <signal.h>
#include <dlfcn.h>
#if defined(PLAT_LINUX)
#include <execinfo.h>
#endif
#endif

/* the image constants come from build/gen/image.h (generated from the dump) */
#define FILE_OFF 0x1000ULL
#define FILE_IMAGE GUEST_FILE_IMAGE
#define IMAGE_SIZE GUEST_IMAGE_SIZE
#define RELA GUEST_RELA
#define RELASZ GUEST_RELASZ
#define JMPREL GUEST_JMPREL
#define PLTRELSZ GUEST_PLTRELSZ

static ImportFn *g_handlers;
static unsigned long long *g_import_calls;
static int *g_import_order, g_import_order_count;
static FILE *g_trace;
static unsigned long long g_trace_seq;
static FnEntry *g_by_host;                 /* fn_table sorted by host code address */
void sdk_dispatch(Ctx *c, uint64_t addr);          /* sdklift_rt.c: code lifted from sdk.elf at 0x75xxxxxxxx */

void trace_printf(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    if (g_trace) { vfprintf(g_trace, fmt, ap); fflush(g_trace); }
    va_end(ap);
}

/* ---------------------------------------------------------------- lookup */
/* guest address -> lifted function through a hash table built in runtime_init (open addressing, load below 1/2);
 * before that, and as the reference, the binary search over fn_table (sorted by address). Same answer either way. */
static struct { uint64_t addr; void (*fn)(Ctx *); } *g_fn_hash;
static unsigned g_fn_mask;
static inline unsigned fn_hash(uint64_t addr) { return (unsigned)(((addr >> 2) * 0x9E3779B97F4A7C15ULL) >> 40); }
static void fn_hash_build(void) {
    unsigned size = 1024;
    while (size < (unsigned)fn_table_count * 2u) size <<= 1;
    g_fn_hash = calloc(size, sizeof *g_fn_hash);
    for (int i = 0; i < fn_table_count; i++) {
        unsigned h = fn_hash(fn_table[i].addr) & (size - 1);
        while (g_fn_hash[h].addr) h = (h + 1) & (size - 1);
        g_fn_hash[h].addr = fn_table[i].addr; g_fn_hash[h].fn = fn_table[i].fn;
    }
    g_fn_mask = size - 1;
}
static void (*lookup_guest(uint64_t addr))(Ctx *) {
    if (g_fn_mask) {
        for (unsigned h = fn_hash(addr) & g_fn_mask;; h = (h + 1) & g_fn_mask) {
            if (g_fn_hash[h].addr == addr) return g_fn_hash[h].fn;
            if (!g_fn_hash[h].addr) return NULL;
        }
    }
    int lo = 0, hi = fn_table_count - 1;
    while (lo <= hi) {
        int mid = (lo + hi) / 2;
        if (fn_table[mid].addr == addr) return fn_table[mid].fn;
        if (fn_table[mid].addr < addr) lo = mid + 1; else hi = mid - 1;
    }
    return NULL;
}

static int cmp_host(const void *a, const void *b) {
    uintptr_t x = (uintptr_t)((const FnEntry *)a)->fn, y = (uintptr_t)((const FnEntry *)b)->fn;
    return x < y ? -1 : x > y;
}

/* Guest function whose host code contains `rip`, or 0. */
uint64_t guest_function_of(uint64_t rip) {
    int lo = 0, hi = fn_table_count - 1, best = -1;
    while (lo <= hi) {
        int mid = (lo + hi) / 2;
        if ((uintptr_t)g_by_host[mid].fn <= rip) { best = mid; lo = mid + 1; } else hi = mid - 1;
    }
    if (best < 0 || rip - (uintptr_t)g_by_host[best].fn > 0x400000) return 0;
    return g_by_host[best].addr;
}

/* ---------------------------------------------------------------- host functions handed to the guest
 * Function pointers the guest obtains at run time (for example through nvnBootstrapLoader) are
 * placeholder addresses in their own range; calling one runs the registered host handler. */
typedef struct { char name[72]; ImportFn fn; volatile LONG64 calls; LONG64 first; } HostFn;
#define MAX_HOSTFN 4096
static HostFn g_hostfn[MAX_HOSTFN];
static volatile LONG g_hostfn_count;
static volatile LONG64 g_hostfn_seq;
static SRWLOCK g_hostfn_lock = SRWLOCK_INIT;
static __declspec(thread) int t_hostfn;

static void audit_hostfn(const char *name, ImportFn fn);
static void audit_exit_counts(void);
uint64_t hostfn_address(const char *name, ImportFn fn) {
    AcquireSRWLockExclusive(&g_hostfn_lock);
    int i, fresh = 0;
    for (i = 0; i < g_hostfn_count; i++) if (strcmp(g_hostfn[i].name, name) == 0) break;
    if (i == g_hostfn_count && i < MAX_HOSTFN) {
        strncpy(g_hostfn[i].name, name, sizeof g_hostfn[i].name - 1);
        g_hostfn[i].fn = fn;
        g_hostfn_count = i + 1;
        fresh = 1;
    }
    ReleaseSRWLockExclusive(&g_hostfn_lock);
    if (fresh) audit_hostfn(name, fn);
    return HOSTFN_BASE + (uint64_t)i * 16;
}
const char *hostfn_current_name(void) { return g_hostfn[t_hostfn].name; }
unsigned long long hostfn_current_calls(void) { return (unsigned long long)g_hostfn[t_hostfn].calls; }

void print_hostfn_summary(FILE *out) {
    int n = g_hostfn_count, used = 0;
    int *order = malloc(sizeof(int) * (size_t)(n + 1));
    for (int i = 0; i < n; i++) if (g_hostfn[i].calls) order[used++] = i;
    for (int i = 1; i < used; i++)
        for (int j = i; j > 0 && g_hostfn[order[j]].first < g_hostfn[order[j - 1]].first; j--) { int t = order[j]; order[j] = order[j - 1]; order[j - 1] = t; }
    fprintf(out, "\nrun-time host functions: %d handed out, %d called, in order of first call:\n", n, used);
    for (int i = 0; i < used; i++) fprintf(out, "  %8lld  %s\n", (long long)g_hostfn[order[i]].calls, g_hostfn[order[i]].name);
    free(order);
}

/* Called on every failed exclusive store; reports a loop that never succeeds. */
void stx_diag(Ctx *c, uint64_t a, uint64_t expected, uint64_t seen, uint64_t v, int bits) {
    if (++c->ex_fail == 1000 || c->ex_fail == 100000) {
        printf("STXR failing %llu times in f_%llx: addr=%llx expected=%llx seen=%llx new=%llx (%s%d)\n",
               (unsigned long long)c->ex_fail, (unsigned long long)c->fn, (unsigned long long)a, (unsigned long long)expected,
               (unsigned long long)seen, (unsigned long long)v, bits < 0 ? "monitor lost, " : "", bits < 0 ? -bits : bits);
        trace_printf("STXR failing %llu times in f_%llx: addr=%llx expected=%llx seen=%llx new=%llx\n",
                     (unsigned long long)c->ex_fail, (unsigned long long)c->fn, (unsigned long long)a, (unsigned long long)expected,
                     (unsigned long long)seen, (unsigned long long)v);
    }
}

/* Debug aid: STRIKERS_ICALLS=<start s>,<dur s> records every distinct (indirect call target, return address, context)
 * seen in that window with a count and the first x0..x2; icall_dump() prints them (boot.c, at the time limit). */
#define ICALL_MAX 16384
static struct { uint64_t target, lr, ctx, x0, x1, x2; long long n; } g_icall[ICALL_MAX];
static volatile LONG g_icall_lock;
static int g_icall_mode = -1;
static ULONGLONG g_icall_start, g_icall_end;
static unsigned long long g_poke_fn, g_poke_off;
static unsigned g_poke_val;
static void icall_record(Ctx *c, uint64_t addr) {
    if (g_icall_mode < 0) {
        int s = 0, d = 0;
        const char *e = getenv("STRIKERS_ICALLS");
        g_icall_mode = e && sscanf(e, "%d,%d", &s, &d) == 2 && d > 0;
        g_icall_start = GetTickCount64() + (ULONGLONG)s * 1000;
        g_icall_end = g_icall_start + (ULONGLONG)d * 1000;
        /* Experiment only (changes game DATA, never use for normal runs): STRIKERS_EXPERIMENT_POKE=<fn hex>:<off hex>=<byte hex>
         * writes that byte at x0+off each time fn is called indirectly. */
        e = getenv("STRIKERS_EXPERIMENT_POKE");
        if (e && sscanf(e, "%llx:%llx=%x", &g_poke_fn, &g_poke_off, &g_poke_val) == 3) { if (!g_icall_mode) g_icall_mode = 2; }
        else g_poke_fn = 0;
    }
    if (g_poke_fn && addr == g_poke_fn && rd8(c->x[0] + g_poke_off) != (uint8_t)g_poke_val) {
        printf("[poke] f_%llx: byte at x0+0x%llx (%llx) %02x -> %02x\n", g_poke_fn, g_poke_off, (unsigned long long)(c->x[0] + g_poke_off),
               rd8(c->x[0] + g_poke_off), g_poke_val);
        wr8(c->x[0] + g_poke_off, (uint8_t)g_poke_val);
    }
    if (g_icall_mode != 1) return;
    ULONGLONG now = GetTickCount64();
    if (now < g_icall_start || now > g_icall_end) return;
    uint64_t lr = c->x[30], key = addr * 31 + lr * 7 + (uint64_t)(uintptr_t)c;
    unsigned h = (unsigned)((key >> 2) * 2654435761u) % ICALL_MAX;
    while (InterlockedCompareExchange(&g_icall_lock, 1, 0)) YieldProcessor();
    for (int probe = 0; probe < ICALL_MAX; probe++, h = (h + 1) % ICALL_MAX) {
        if (g_icall[h].target == addr && g_icall[h].lr == lr && g_icall[h].ctx == (uint64_t)(uintptr_t)c) { g_icall[h].n++; break; }
        if (!g_icall[h].target) {
            g_icall[h].target = addr; g_icall[h].lr = lr; g_icall[h].ctx = (uint64_t)(uintptr_t)c;
            g_icall[h].x0 = c->x[0]; g_icall[h].x1 = c->x[1]; g_icall[h].x2 = c->x[2]; g_icall[h].n = 1;
            break;
        }
    }
    g_icall_lock = 0;
}
uint64_t icall_first_x0(uint64_t target) {
    for (int i = 0; i < ICALL_MAX; i++) if (g_icall[i].target == target) return g_icall[i].x0;
    return 0;
}
void icall_dump(FILE *out, uint64_t main_ctx) {
    if (g_icall_mode <= 0) return;
    fprintf(out, "\n[icall] indirect calls seen in the window (M = main thread)\n");
    for (int i = 0; i < ICALL_MAX; i++)
        if (g_icall[i].target)
            fprintf(out, "[icall] %c f_%llx lr=%llx n=%lld x0=%llx x1=%llx x2=%llx\n", g_icall[i].ctx == main_ctx ? 'M' : '-',
                    (unsigned long long)g_icall[i].target, (unsigned long long)g_icall[i].lr, g_icall[i].n,
                    (unsigned long long)g_icall[i].x0, (unsigned long long)g_icall[i].x1, (unsigned long long)g_icall[i].x2);
}

void call_indirect(Ctx *c, uint64_t addr) {
    if (g_icall_mode) icall_record(c, addr);
    if (addr - GUEST_BASE < IMAGE_SIZE) {            /* the common case first (a function of main); the ranges tested below do not overlap it */
        void (*fn)(Ctx *) = lookup_guest(addr);
        if (!fn) guest_trap("indirect call to an address that is not a known function", addr);
        fn(c);
        return;
    }
    if (addr >= HOSTFN_BASE && addr < HOSTFN_BASE + (uint64_t)g_hostfn_count * 16) {
        int i = (int)((addr - HOSTFN_BASE) / 16);
        if (g_hostfn[i].calls++ == 0) g_hostfn[i].first = InterlockedIncrement64(&g_hostfn_seq);      /* not atomic: 3 game threads made every NVN call a locked add on shared lines; the counts are for reports and traces */
        t_hostfn = i;
        const char *saved_name = c->in_import;
        uint64_t saved_from = c->import_from;
        c->in_import = g_hostfn[i].name;             /* so thread dumps can name the host function */
        c->import_from = c->x[30] - 4;
        g_hostfn[i].fn(c);
        c->in_import = saved_name;
        c->import_from = saved_from;
        return;
    }
    if (addr >= IMPORT_BASE && addr < IMPORT_BASE + (uint64_t)dyn_sym_count * IMPORT_SLOT) {
        host_import(c, (int)((addr - IMPORT_BASE) / IMPORT_SLOT));
        return;
    }
    if (addr >= 0x7500000000ULL && addr < 0x7500000000ULL + SDK_IMAGE_SIZE_GEN) { sdk_dispatch(c, addr); return; }   /* lifted SDK code (sdklift_rt.c), e.g. a vtable entry of an SDK object */
    void (*fn)(Ctx *) = lookup_guest(addr);
    if (!fn) guest_trap("indirect call to an address that is not a known function", addr);
    fn(c);
}

/* Register context of the guest code running on this host thread, for crash reports. */
static __declspec(thread) Ctx *t_cur_ctx;
Ctx *host_exchange_context(Ctx *c) { Ctx *old = t_cur_ctx; t_cur_ctx = c; return old; }

/* debug aid STRIKERS_WATCH=<heap offset>[,<bytes>]: every write to that range of the nn::os memory heap is logged
 * (guest function last entered, its x30, host module + offset, the value after the write). The page is made read-only;
 * a write faults, is logged, runs once with the page writable (single step) and the page is protected again. Writes by
 * another thread during that one step are not seen. Armed by strikers_nn.c when the heap is made. At most 400 lines. */
static uint64_t g_watch_lo, g_watch_hi, g_watch_page, g_watch_off;
static volatile LONG g_watch_lines;
static __declspec(thread) int t_watch_step, t_watch_hit;
/* The host module holding `pc` (its file name without folders) and its load address, for module + offset lines. */
static const char *host_module_of(uintptr_t pc, char *mod, size_t n, uintptr_t *base) {
    snprintf(mod, n, "?");
    *base = 0;
#ifdef _WIN32
    HMODULE m = NULL;
    if (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, (LPCSTR)pc, &m) && m) GetModuleFileNameA(m, mod, (DWORD)n);
    *base = (uintptr_t)m;
#else
    Dl_info di;                              /* dladdr: the image that holds pc (main program or a shared library) */
    if (dladdr((const void *)pc, &di) && di.dli_fbase) { snprintf(mod, n, "%s", di.dli_fname ? di.dli_fname : "?"); *base = (uintptr_t)di.dli_fbase; }
#endif
    const char *b1 = strrchr(mod, '\\'), *b2 = strrchr(mod, '/'), *b = b1 > b2 ? b1 : b2;
    return b ? b + 1 : mod;
}
static void watch_where(const char *what, uintptr_t pc, Ctx *c) {
    char mod[MAX_PATH];
    uintptr_t base;
    if (InterlockedIncrement(&g_watch_lines) > 400) return;
    const char *bn = host_module_of(pc, mod, sizeof mod, &base);
    printf("watch: %s heap+0x%llx..: %016llx %016llx | guest f_%llx lr %llx | host %s+0x%llx | thread %lu\n", what,
           (unsigned long long)g_watch_off, (unsigned long long)rd64(g_watch_lo), (unsigned long long)rd64(g_watch_lo + 8),
           (unsigned long long)(c ? c->fn : 0), (unsigned long long)(c ? c->x[30] : 0), bn, (unsigned long long)(pc - base), (unsigned long)GetCurrentThreadId());
    fflush(stdout);
}
#ifdef _WIN32
static LONG WINAPI watch_veh(EXCEPTION_POINTERS *ep) {
    EXCEPTION_RECORD *er = ep->ExceptionRecord;
    DWORD old;
    if (er->ExceptionCode == EXCEPTION_ACCESS_VIOLATION && er->ExceptionInformation[0] == 1 && (er->ExceptionInformation[1] & ~0xfffull) == g_watch_page) {
        uint64_t a = er->ExceptionInformation[1];
        t_watch_hit = a >= g_watch_lo && a < g_watch_hi;
        VirtualProtect((void *)(uintptr_t)g_watch_page, 0x1000, PAGE_READWRITE, &old);
        t_watch_step = 1;
        ep->ContextRecord->EFlags |= 0x100;
        return EXCEPTION_CONTINUE_EXECUTION;
    }
    if (er->ExceptionCode == EXCEPTION_SINGLE_STEP && t_watch_step) {
        t_watch_step = 0;
        if (t_watch_hit) {                      /* only writes that change the watched bytes (a loop rewriting one value would fill the log) */
            static uint64_t last[2] = {~0ull, ~0ull};
            uint64_t now0 = rd64(g_watch_lo), now1 = rd64(g_watch_lo + 8);
            if (now0 != last[0] || now1 != last[1]) { last[0] = now0; last[1] = now1; watch_where("write", (uintptr_t)ep->ContextRecord->Rip, t_cur_ctx); }
        }
        VirtualProtect((void *)(uintptr_t)g_watch_page, 0x1000, PAGE_READONLY, &old);
        return EXCEPTION_CONTINUE_EXECUTION;
    }
    return EXCEPTION_CONTINUE_SEARCH;
}
#else
/* POSIX: the same through signals (host_signal below calls watch_signal first). Host pages may be 16 KB (Apple Silicon),
 * so the protected page is the host page around the range. x86-64 single-steps the write with the trap flag as Windows
 * does. arm64 has no single step for user code: the fault notes where it came from, opens the page, and a small thread
 * protects it again about a millisecond later and logs the change against the noted writer (writes by other threads in
 * that window are logged against it too). */
typedef struct { uintptr_t pc, fp, sp, lr; int write; } HostRegs;   /* write: 1 write, 0 read, -1 unknown */
static void host_regs(void *ucv, HostRegs *r) {
    ucontext_t *uc = (ucontext_t *)ucv;
    memset(r, 0, sizeof *r);
    r->write = -1;
    if (!uc) return;
#if defined(__APPLE__) && defined(__aarch64__)
    r->pc = (uintptr_t)uc->uc_mcontext->__ss.__pc; r->fp = (uintptr_t)uc->uc_mcontext->__ss.__fp;
    r->sp = (uintptr_t)uc->uc_mcontext->__ss.__sp; r->lr = (uintptr_t)uc->uc_mcontext->__ss.__lr;
    uint32_t esr = uc->uc_mcontext->__es.__esr, ec = esr >> 26;
    if (ec == 0x24 || ec == 0x25) r->write = (int)((esr >> 6) & 1);        /* data abort: ESR.WnR */
#elif defined(__APPLE__) && defined(__x86_64__)
    r->pc = (uintptr_t)uc->uc_mcontext->__ss.__rip; r->fp = (uintptr_t)uc->uc_mcontext->__ss.__rbp; r->sp = (uintptr_t)uc->uc_mcontext->__ss.__rsp;
    if (uc->uc_mcontext->__es.__trapno == 14) r->write = (int)((uc->uc_mcontext->__es.__err >> 1) & 1);   /* page fault error code bit 1 */
#elif defined(__linux__) && defined(__aarch64__)
    r->pc = (uintptr_t)uc->uc_mcontext.pc; r->fp = (uintptr_t)uc->uc_mcontext.regs[29];
    r->sp = (uintptr_t)uc->uc_mcontext.sp; r->lr = (uintptr_t)uc->uc_mcontext.regs[30];
    {   /* the kernel appends records to __reserved; ESR_MAGIC carries the fault syndrome (asm/sigcontext.h, spelled out here) */
        const unsigned char *p = (const unsigned char *)uc->uc_mcontext.__reserved, *end = p + sizeof uc->uc_mcontext.__reserved;
        while (p + 8 <= end) {
            uint32_t magic, size; memcpy(&magic, p, 4); memcpy(&size, p + 4, 4);
            if (!magic || size < 8) break;
            if (magic == 0x45535201u && size >= 16) {
                uint64_t esr; memcpy(&esr, p + 8, 8);
                uint32_t ec = (uint32_t)(esr >> 26) & 0x3f;
                if (ec == 0x24 || ec == 0x25) r->write = (int)((esr >> 6) & 1);
                break;
            }
            p += size;
        }
    }
#elif defined(__linux__) && defined(__x86_64__)
    r->pc = (uintptr_t)uc->uc_mcontext.gregs[REG_RIP]; r->fp = (uintptr_t)uc->uc_mcontext.gregs[REG_RBP]; r->sp = (uintptr_t)uc->uc_mcontext.gregs[REG_RSP];
    if (uc->uc_mcontext.gregs[REG_TRAPNO] == 14) r->write = (int)((uc->uc_mcontext.gregs[REG_ERR] >> 1) & 1);
#endif
}
#if defined(__x86_64__)
static void host_set_trap_flag(void *ucv, int on) {
    ucontext_t *uc = (ucontext_t *)ucv;
#if defined(__APPLE__)
    if (on) uc->uc_mcontext->__ss.__rflags |= 0x100; else uc->uc_mcontext->__ss.__rflags &= ~0x100ull;
#else
    if (on) uc->uc_mcontext.gregs[REG_EFL] |= 0x100; else uc->uc_mcontext.gregs[REG_EFL] &= ~0x100ll;
#endif
}
#else
static volatile LONG g_watch_open;               /* arm64: the page is writable until the re-arm thread closes it */
static uintptr_t g_watch_pc;                      /* the writer that opened it */
static Ctx *g_watch_ctx;
static void *watch_rearm_thread(void *arg) {
    (void)arg;
    static uint64_t last[2] = {~0ull, ~0ull};
    for (;;) {
        Sleep(1);
        if (!g_watch_open) continue;
        mprotect((void *)(uintptr_t)g_watch_page, (size_t)sysconf(_SC_PAGESIZE), PROT_READ);
        uintptr_t pc = g_watch_pc; Ctx *c = g_watch_ctx;
        int hit = g_watch_open == 2;
        g_watch_open = 0;
        uint64_t now0 = rd64(g_watch_lo), now1 = rd64(g_watch_lo + 8);
        if (hit && (now0 != last[0] || now1 != last[1])) { last[0] = now0; last[1] = now1; watch_where("write (about 1 ms after)", pc, c); }
    }
    return NULL;
}
#endif
static int watch_signal(int sig, siginfo_t *si, void *uc) {
    HostRegs r;
    size_t psz = (size_t)sysconf(_SC_PAGESIZE);
#if defined(__x86_64__)
    if (sig == SIGTRAP && t_watch_step) {
        t_watch_step = 0;
        host_set_trap_flag(uc, 0);           /* Windows clears the trap flag itself; a signal frame keeps it */
        host_regs(uc, &r);
        if (t_watch_hit) {
            static uint64_t last[2] = {~0ull, ~0ull};
            uint64_t now0 = rd64(g_watch_lo), now1 = rd64(g_watch_lo + 8);
            if (now0 != last[0] || now1 != last[1]) { last[0] = now0; last[1] = now1; watch_where("write", r.pc, t_cur_ctx); }
        }
        mprotect((void *)(uintptr_t)g_watch_page, psz, PROT_READ);
        return 1;
    }
#endif
    if ((sig != SIGSEGV && sig != SIGBUS) || ((uintptr_t)si->si_addr & ~(uintptr_t)(psz - 1)) != g_watch_page) return 0;
    host_regs(uc, &r);
    if (r.write == 0) return 0;               /* a read of a read-only page is not a watch hit */
    uint64_t a = (uint64_t)(uintptr_t)si->si_addr;
    mprotect((void *)(uintptr_t)g_watch_page, psz, PROT_READ | PROT_WRITE);
#if defined(__x86_64__)
    t_watch_hit = a >= g_watch_lo && a < g_watch_hi;
    t_watch_step = 1;
    host_set_trap_flag(uc, 1);
#else
    g_watch_pc = r.pc; g_watch_ctx = t_cur_ctx;
    g_watch_open = a >= g_watch_lo && a < g_watch_hi ? 2 : 1;
#endif
    return 1;
}
static void install_crash_handlers(void);
#endif
void strikers_watch_arm(uint8_t *heap, uint64_t heap_size) {
    const char *e = getenv("STRIKERS_WATCH");
    if (!e || g_watch_page) return;
    char *end;
    uint64_t off = strtoull(e, &end, 0), len = *end == ',' ? strtoull(end + 1, NULL, 0) : 8;
    if (off + len > heap_size || len == 0 || ((off + len - 1) & ~0xfffull) != (off & ~0xfffull)) { printf("watch: STRIKERS_WATCH=%s is not one range inside one page of the heap\n", e); return; }
#ifdef _WIN32
    g_watch_off = off; g_watch_lo = (uint64_t)(uintptr_t)heap + off; g_watch_hi = g_watch_lo + len; g_watch_page = g_watch_lo & ~0xfffull;
    AddVectoredExceptionHandler(1, watch_veh);
    DWORD old;
    VirtualProtect((void *)(uintptr_t)g_watch_page, 0x1000, PAGE_READONLY, &old);
#else
    uint64_t psz = (uint64_t)sysconf(_SC_PAGESIZE);
    g_watch_off = off; g_watch_lo = (uint64_t)(uintptr_t)heap + off; g_watch_hi = g_watch_lo + len;
    if ((g_watch_lo & ~(psz - 1)) != ((g_watch_hi - 1) & ~(psz - 1))) { printf("watch: STRIKERS_WATCH=%s crosses a %llu-byte host page\n", e, (unsigned long long)psz); return; }
    install_crash_handlers();                /* watch_signal runs inside them (no-op when runtime_init has installed them) */
#if !defined(__x86_64__)
    { pthread_t t; pthread_create(&t, NULL, watch_rearm_thread, NULL); pthread_detach(t); }
#endif
    g_watch_page = g_watch_lo & ~(psz - 1);
    mprotect((void *)(uintptr_t)g_watch_page, (size_t)psz, PROT_READ);
#endif
    printf("watch: armed on heap+0x%llx, %llu bytes\n", (unsigned long long)off, (unsigned long long)len);
}

void call_guest(Ctx *c, uint64_t addr) {
    Ctx *saved = t_cur_ctx;
    t_cur_ctx = c;
    call_indirect(c, addr);
    t_cur_ctx = saved;
}

static void dump_guest_registers(void) {
    Ctx *c = t_cur_ctx;
    if (!c) return;
    printf("last guest function entered: f_%llx\n", (unsigned long long)c->fn);
    printf("guest registers:\n");
    for (int i = 0; i < 31; i++)
        printf("  x%-2d %016llx%s", i, (unsigned long long)c->x[i], i % 3 == 2 ? "\n" : "");
    printf("  sp  %016llx\n", (unsigned long long)c->x[31]);
}

/* ---------------------------------------------------------------- imports */
/* Every handler registered, whether the game imports its name or not: an SDK C wrapper may forward to a C++
 * name the game does not import itself (the game imports nnosGetThreadCoreMask, not nn::os::GetThreadCoreMask). The pairs
 * are copied (a caller may pass an ImportDef of its own stack); the names are the callers' lasting strings. */
static struct { const char *name; ImportFn fn; } *g_known;
static int g_known_count, g_known_cap;

void register_imports(const ImportDef *defs, int count) {
    for (int d = 0; d < count; d++) {
        if (!defs[d].name) continue;
        if (g_known_count == g_known_cap) {
            int cap = g_known_cap ? 2 * g_known_cap : 8192;
            void *p = realloc(g_known, (size_t)cap * sizeof *g_known);
            if (p) { g_known = p; g_known_cap = cap; }
        }
        if (g_known_count < g_known_cap) { g_known[g_known_count].name = defs[d].name; g_known[g_known_count].fn = defs[d].fn; g_known_count++; }
    }
    for (int d = 0; d < count; d++) {
        int found = 0;
        for (int i = 0; i < dyn_sym_count; i++) {
            if (!dyn_syms[i].defined && strcmp(dyn_syms[i].name, defs[d].name) == 0) { g_handlers[i] = defs[d].fn; found = 1; }
        }
        (void)found;
    }
}

/* Handler currently registered for an imported function, or NULL (not imported / still a stub). */
ImportFn import_lookup(const char *name) {
    for (int i = 0; i < dyn_sym_count; i++)
        if (!dyn_syms[i].defined && strcmp(dyn_syms[i].name, name) == 0) return g_handlers[i];
    return NULL;
}

/* The handler last registered under a name, imported by the game or not; NULL if no table has it. */
ImportFn handler_by_name(const char *name) {
    for (int k = g_known_count - 1; k >= 0; k--)          /* the last registration wins, as in register_imports */
        if (strcmp(g_known[k].name, name) == 0) return g_known[k].fn;
    return NULL;
}

static uint64_t *g_import_addr;                    /* per-symbol address override, 0 = use the placeholder */
void import_set_address(const char *name, void *addr) {
    if (!g_import_addr) g_import_addr = calloc((size_t)dyn_sym_count, sizeof *g_import_addr);
    for (int i = 0; i < dyn_sym_count; i++)
        if (!dyn_syms[i].defined && strcmp(dyn_syms[i].name, name) == 0) g_import_addr[i] = (uint64_t)(uintptr_t)addr;
}

/* Address of the placeholder that stands for a data symbol of another module (IMPORT_SLOT bytes,
 * zero-filled), so the host can give it its real value. NULL if the game does not import it. */
void *import_data(const char *name) {
    for (int i = 0; i < dyn_sym_count; i++)
        if (!dyn_syms[i].defined && strcmp(dyn_syms[i].name, name) == 0)
            return (void *)(uintptr_t)(IMPORT_BASE + (uint64_t)i * IMPORT_SLOT);
    return NULL;
}

/* What the relocations of main use for imported symbol `sym`: its redirected address or its placeholder. */
uint64_t import_address(int sym) {
    return g_import_addr && g_import_addr[sym] ? g_import_addr[sym] : IMPORT_BASE + (uint64_t)sym * IMPORT_SLOT;
}

static int audit_strict_on(void);
/* exact call counts cost two interlocked increments on shared cache lines per import call (290 million calls in a
 * 240 s run, from every thread). They are kept only when STRIKERS_IMPORT_COUNTS=1 or STRIKERS_AUDIT_COUNTS is set;
 * otherwise an import is counted (and traced) for its first three calls, as before, and then called directly. */
static int g_import_count_all = 1;
/* suspension of the application by the applet manager (nnmisc.c oe_watch, with strikers_graphics.ini unfocused = pause; suyu am/applet.cpp
 * UpdateSuspensionStateLocked -> process->Suspend). While g_guest_frozen is set every guest thread stops at its next call of, or return from, an SDK function and
 * waits here (the console's kernel stops the threads wherever they are; a thread inside a kernel call finishes it there too). */
volatile LONG g_guest_frozen;
void guest_freeze_wait(void) { while (g_guest_frozen) Sleep(5); }
/* STRIKERS_IMPORT_WATCH=<part of an import's name>: the calls of that one import are timed, and for every
 * frame in which they took more than 2 ms a line says how many there were, what they cost, the slowest one (with the text
 * its third argument points at when it is a printable string: the format of a formatting function) and how many different
 * return addresses called it. Off: one compare per import call. */
static void host_import_real(Ctx *c, int sym);
static int g_watch_sym = -2;
void host_import(Ctx *c, int sym) {
    if (g_watch_sym == -2) {
        const char *e = getenv("STRIKERS_IMPORT_WATCH");
        int w = -1;
        if (e && e[0]) for (int i = 0; i < (int)dyn_sym_count; i++) if (strstr(dyn_syms[i].name, e)) { w = i; break; }
        if (w >= 0) printf("import_watch: watching \"%s\"\n", dyn_syms[w].name);
        g_watch_sym = w;
    }
    if (sym != g_watch_sym) { host_import_real(c, sym); return; }
    extern long long nvn_front_frame_next(void);
    static long long cur_frame, n, tks, max_tk, n_all; static char max_txt[72]; static uint64_t max_ra, ras[64]; static int nras; static uint64_t max_x1;
    static volatile LONG lock;
    LARGE_INTEGER q0, q1, fq;
    uint64_t ra = c->x[30], x1 = c->x[1], x2 = c->x[2];
    char txt[72]; txt[0] = 0;
    {   MEMORY_BASIC_INFORMATION mi;               /* the third argument as text, when it is one (read BEFORE the call: the registers change) */
        if (x2 > 0x10000 && VirtualQuery((const void *)(uintptr_t)x2, &mi, sizeof mi) && mi.State == MEM_COMMIT && !(mi.Protect & (PAGE_NOACCESS | PAGE_GUARD)) && (uint64_t)(uintptr_t)mi.BaseAddress + mi.RegionSize > x2 + 80) {
            const unsigned char *s = (const unsigned char *)(uintptr_t)x2; int k = 0;
            for (; k < 70 && s[k] >= 32 && s[k] < 127; k++) txt[k] = (char)s[k];
            txt[k] = 0;
        }
    }
    QueryPerformanceCounter(&q0);
    host_import_real(c, sym);
    QueryPerformanceCounter(&q1); QueryPerformanceFrequency(&fq);
    long long d = q1.QuadPart - q0.QuadPart, fr = nvn_front_frame_next();
    while (InterlockedExchange(&lock, 1)) YieldProcessor();
    if (fr != cur_frame) {
        if (tks * 500 > fq.QuadPart) printf("import_watch: frame %lld: %lld calls, %.2f ms; slowest %.3f ms (argument 1 = %llu, argument 2 as text \"%s\", called from %llx); %d%s different return addresses, the first: %llx %llx %llx %llx; %lld calls since the start\n", cur_frame, n, (double)tks * 1000.0 / (double)fq.QuadPart,
                                             (double)max_tk * 1000.0 / (double)fq.QuadPart, (unsigned long long)max_x1, max_txt, (unsigned long long)max_ra, nras, nras == 64 ? "+" : "", (unsigned long long)ras[0], (unsigned long long)ras[1], (unsigned long long)ras[2], (unsigned long long)ras[3], n_all);
        cur_frame = fr; n = tks = max_tk = 0; nras = 0; memset(ras, 0, sizeof ras);
    }
    n++; n_all++; tks += d;
    if (d > max_tk) { max_tk = d; max_ra = ra; max_x1 = x1; memcpy(max_txt, txt, sizeof max_txt); }
    { int k = 0; for (; k < nras; k++) if (ras[k] == ra) break; if (k == nras && nras < 64) ras[nras++] = ra; }
    InterlockedExchange(&lock, 0);
}
static void host_import_real(Ctx *c, int sym) {
    static volatile LONG order_count;
    if (g_guest_frozen) guest_freeze_wait();
    if (!g_import_count_all && g_import_calls[sym] >= 3 && g_handlers[sym]) {
        const char *saved_name = c->in_import;
        uint64_t saved_from = c->import_from;
        c->in_import = dyn_syms[sym].name;
        c->import_from = c->x[30] - 4;
        g_handlers[sym](c);
        c->in_import = saved_name;
        c->import_from = saved_from;
        if (g_guest_frozen) guest_freeze_wait();
        return;
    }
    unsigned long long n = (unsigned long long)InterlockedIncrement64((volatile LONG64 *)&g_import_calls[sym]);
    if (n == 1) { g_import_order[InterlockedIncrement(&order_count) - 1] = sym; g_import_order_count = order_count; }
    ImportFn fn = g_handlers[sym];
    InterlockedIncrement64((volatile LONG64 *)&g_trace_seq);
    if (n <= 3) {
        trace_printf("%8llu %s %s  x0=%llx x1=%llx x2=%llx x3=%llx  from=%llx\n", g_trace_seq,
                     fn ? "call " : "STUB ", dyn_syms[sym].name,
                     (unsigned long long)c->x[0], (unsigned long long)c->x[1], (unsigned long long)c->x[2],
                     (unsigned long long)c->x[3], (unsigned long long)c->x[30] - 4);
    }
    const char *saved_name = c->in_import;
    uint64_t saved_from = c->import_from;
    c->in_import = dyn_syms[sym].name;
    c->import_from = c->x[30] - 4;
    if (fn) fn(c);
    else {
        /* No handler: the function was never implemented. The console would fault on the unresolved address; a silent 0
         * is a fake answer. */
        if (n == 1) {
            printf("import \"%s\" was called without a handler (caller 0x%llx)\n", dyn_syms[sym].name, (unsigned long long)c->x[30] - 4);
            trace_printf("import \"%s\" called without a handler\n", dyn_syms[sym].name);
        }
        guest_trap("call to a missing import (see import_coverage.py)", c->x[30] - 4);
    }
    c->in_import = saved_name;
    c->import_from = saved_from;
    if (g_guest_frozen) guest_freeze_wait();
}

int import_counts(int *stubs) {                       /* Removed upstream game feature. */
    int n = g_import_order_count, s = 0;
    for (int i = 0; i < n; i++) s += !g_handlers[g_import_order[i]];
    *stubs = s;
    return n;
}

void print_import_summary(FILE *out) {
    int stubs = 0, impl = 0;
    for (int i = 0; i < g_import_order_count; i++) { if (g_handlers[g_import_order[i]]) impl++; else stubs++; }
    fprintf(out, "\nimports reached: %d  (implemented: %d, still stubs: %d), %llu calls in total\n",
            g_import_order_count, impl, stubs, g_trace_seq);
    if (!g_import_count_all) fprintf(out, "(call counts are off: each import is counted up to its third call only; STRIKERS_IMPORT_COUNTS=1 counts every call)\n");
    fprintf(out, "most called imports:\n");
    for (int k = 0; k < 14; k++) {                       /* small selection sort over the reached imports */
        int best = -1;
        for (int i = k; i < g_import_order_count; i++)
            if (best < 0 || g_import_calls[g_import_order[i]] > g_import_calls[g_import_order[best]]) best = i;
        if (best < 0) break;
        int t = g_import_order[k]; g_import_order[k] = g_import_order[best]; g_import_order[best] = t;
        fprintf(out, "  %10llu  %s%s\n", g_import_calls[g_import_order[k]], dyn_syms[g_import_order[k]].name,
                g_handlers[g_import_order[k]] ? "" : "   (stub)");
    }
    if (getenv("STRIKERS_IMPORT_COUNTS") && atoi(getenv("STRIKERS_IMPORT_COUNTS")) >= 2) {      /* D2 debug aid: every reached import with its count */
        fprintf(out, "all import counts:\n");
        for (int i = 0; i < g_import_order_count; i++) fprintf(out, "  count %10llu  %s\n", g_import_calls[g_import_order[i]], dyn_syms[g_import_order[i]].name);
    }
    fprintf(out, "unimplemented imports reached:\n");
    for (int i = 0; i < g_import_order_count; i++) {
        int s = g_import_order[i];
        if (!g_handlers[s]) fprintf(out, "  %8llu  %s\n", g_import_calls[s], dyn_syms[s].name);
    }
}

/* ---------------------------------------------------------------- traps */
void print_devinfo_summary(FILE *out);       /* nvn_stub.c */
void display_report(FILE *out);              /* display.c */

void hid_report(FILE *out);                  /* nnhid.c: synthetic XInput pad (STRIKERS_XINPUT_SYNTH) */
void os_thread_report(FILE *out);            /* os_threads.c: every thread the game created, with its nn::os arguments */


void report_and_exit(int code) {
    audit_exit_counts();
    print_import_summary(stdout);
    print_hostfn_summary(stdout);
    print_devinfo_summary(stdout);
    { void nvn_virtual_pool_report(FILE *out); nvn_virtual_pool_report(stdout); }   /* nvn_stub.c */
    display_report(stdout);
    hid_report(stdout);
    os_thread_report(stdout);
    { void strikers_heap_report(FILE *out); strikers_heap_report(stdout); }   /* strikers_nn.c */
    { void audio_report(FILE *out); audio_report(stdout); }   /* strikers_audio.c */
    { void fontll_report(FILE *out); fontll_report(stdout); }   /* nnfontll.c */
    if (g_trace) { print_import_summary(g_trace); print_hostfn_summary(g_trace); fclose(g_trace); }
    fflush(stdout);
    ExitProcess((UINT)code);
}

void guest_trap(const char *what, uint64_t addr) {
    const char *guest_thread_name_of(DWORD tid);      /* os_threads.c */
    const char *tn = guest_thread_name_of(GetCurrentThreadId());
    printf("\nGUEST TRAP: %s (0x%llx), on thread %s\n", what, (unsigned long long)addr, tn ? tn : "main (or a host thread)");
    trace_printf("GUEST TRAP: %s (0x%llx)\n", what, (unsigned long long)addr);
#ifdef _WIN32
    RaiseException(0xE0000001, 0, 0, NULL);
#else
    fflush(stdout);
    raise(SIGTRAP);                          /* a debugger stops here; otherwise host_signal reports the stacks and exits with 4, as crash_filter does */
#endif
    report_and_exit(2);
}
void guest_unimpl(uint64_t pc, uint32_t insn, const char *what) {
    printf("\nUNTRANSLATED INSTRUCTION at 0x%llx: %08x (%s)\n", (unsigned long long)pc, insn, what);
    trace_printf("UNTRANSLATED INSTRUCTION at 0x%llx: %08x (%s)\n", (unsigned long long)pc, insn, what);
#ifdef _WIN32
    RaiseException(0xE0000002, 0, 0, NULL);
#else
    fflush(stdout);
    raise(SIGTRAP);
#endif
    report_and_exit(3);
}
void guest_svc(Ctx *c, uint32_t number) {
    int os_dispatch_svc(Ctx *, uint32_t);
    if (!os_dispatch_svc(c, number)) guest_trap("unsupported svc (direct kernel call)", number);
}

/* debug aid shared by the crash reports of both hosts */
static void crash_dump_guest_memory(void) {
    if (getenv("STRIKERS_CRASH_DUMP") && t_cur_ctx) {   /* debug aid: what the guest registers point to (STRIKERS_CRASH_DUMP=<bytes>, 1 = 0x60) */
        int dlen = (int)strtol(getenv("STRIKERS_CRASH_DUMP"), NULL, 0);
        if (dlen < 0x60) dlen = 0x60;
        if (dlen > 0x1000) dlen = 0x1000;
        for (int r = 0; r < 31; r++) {
            uint64_t v = t_cur_ctx->x[r];
            MEMORY_BASIC_INFORMATION mi;
            if (v < 0x10000 || !VirtualQuery((void *)(uintptr_t)v, &mi, sizeof mi) || mi.State != MEM_COMMIT || (mi.Protect & (PAGE_NOACCESS | PAGE_GUARD))
                || (uint64_t)(uintptr_t)mi.BaseAddress + mi.RegionSize < v + (uint64_t)dlen) continue;
            printf("  [x%d = %llx]", r, (unsigned long long)v);
            for (int k = 0; k < dlen; k += 8) printf("%s%016llx", k % 0x20 ? " " : "\n     ", (unsigned long long)rd64(v + (uint64_t)k));
            uint64_t s = rd64(v + 0x20);
            if (s > 0x10000 && VirtualQuery((void *)(uintptr_t)s, &mi, sizeof mi) && mi.State == MEM_COMMIT && !(mi.Protect & (PAGE_NOACCESS | PAGE_GUARD))) {
                const unsigned char *p = (const unsigned char *)(uintptr_t)s; int n = 0;
                while (n < 60 && p[n] >= 32 && p[n] < 127) n++;
                if (n >= 3 && p[n] == 0) printf("\n     [+0x20] -> \"%.*s\"", n, (const char *)p);
            }
            printf("\n");
        }
        {   /* debug aid: registers that point at a C string, and the guest frame-pointer chain (x29 -> {fp, lr}):
             * the game is built with frame pointers, so this is the guest call stack even when the host stack has no unwind info */
            MEMORY_BASIC_INFORMATION mi;
#define READABLE(a, n) ((a) > 0x10000 && VirtualQuery((void *)(uintptr_t)(a), &mi, sizeof mi) && mi.State == MEM_COMMIT && !(mi.Protect & (PAGE_NOACCESS | PAGE_GUARD)) && (uint64_t)(uintptr_t)mi.BaseAddress + mi.RegionSize >= (a) + (n))
            for (int r = 0; r < 31; r++) {
                uint64_t v = t_cur_ctx->x[r];
                if (!READABLE(v, 64)) continue;
                const unsigned char *p = (const unsigned char *)(uintptr_t)v; int n = 0;
                while (n < 63 && p[n] >= 32 && p[n] < 127) n++;
                if (n >= 3 && p[n] == 0) printf("  x%d -> \"%.*s\"\n", r, n, (const char *)p);
            }
            uint64_t fp = t_cur_ctx->x[29];
            printf("  guest frame chain (x29): lr=%llx", (unsigned long long)t_cur_ctx->x[30]);
            for (int d = 0; d < 24 && READABLE(fp, 16); d++) {
                uint64_t lr = rd64(fp + 8), nfp = rd64(fp);
                if (!lr) break;
                printf("%s%llx", d % 8 == 7 ? "\n    " : " <- ", (unsigned long long)lr);
                if (nfp <= fp) break;
                fp = nfp;
            }
            printf("\n");
#undef READABLE
        }
    }
}

#ifdef _WIN32
static LONG WINAPI crash_filter(EXCEPTION_POINTERS *ep) {
    EXCEPTION_RECORD *er = ep->ExceptionRecord;
    printf("\nHOST EXCEPTION 0x%08lx at host address %p\n", er->ExceptionCode, er->ExceptionAddress);
    {   /* name the module and its offset, so the address can be looked up in the linker map (build_exe.py writes
         * <exe>.map next to the exe) even with address-space randomisation */
        HMODULE m = NULL;
        char mod[MAX_PATH] = "?";
        if (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                               (LPCSTR)er->ExceptionAddress, &m) && m) GetModuleFileNameA(m, mod, sizeof mod);
        printf("  in %s at offset 0x%llx\n", mod, (unsigned long long)((uintptr_t)er->ExceptionAddress - (uintptr_t)m));
    }
    if (er->ExceptionCode == EXCEPTION_ACCESS_VIOLATION)
        printf("  %s address 0x%llx\n", er->ExceptionInformation[0] == 1 ? "writing" : "reading",
               (unsigned long long)er->ExceptionInformation[1]);
    dump_guest_registers();
    crash_dump_guest_memory();
    {   /* the host frames too (module + offset; tools/lifter/mapaddr.py names them from the exe's map) */
        CONTEXT hc = *ep->ContextRecord;
        printf("host call stack (innermost first):\n");
        for (int depth = 0; depth < 16 && hc.Rip; depth++) {
            HMODULE m = NULL;
            char mod[MAX_PATH] = "?";
            if (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                                   (LPCSTR)(uintptr_t)hc.Rip, &m) && m) GetModuleFileNameA(m, mod, sizeof mod);
            const char *bn = strrchr(mod, '\\');
            printf("  %s+0x%llx\n", bn ? bn + 1 : mod, (unsigned long long)(hc.Rip - (uintptr_t)m));
            DWORD64 image_base;
            RUNTIME_FUNCTION *rf = RtlLookupFunctionEntry(hc.Rip, &image_base, NULL);
            if (!rf) break;
            void *hd; DWORD64 est;
            RtlVirtualUnwind(UNW_FLAG_NHANDLER, image_base, hc.Rip, rf, &hc, &hd, &est, NULL);
        }
    }
    printf("guest call stack (innermost first):\n");
    CONTEXT ctx = *ep->ContextRecord;
    uint64_t last = 0;
    for (int depth = 0, shown = 0; depth < 400 && shown < 40; depth++) {
        uint64_t g = guest_function_of(ctx.Rip);
        if (g && g != last) { printf("  f_%llx\n", (unsigned long long)g); shown++; last = g; }
        DWORD64 image_base;
        RUNTIME_FUNCTION *rf = RtlLookupFunctionEntry(ctx.Rip, &image_base, NULL);
        if (!rf) break;
        void *handler_data;
        DWORD64 establisher;
        RtlVirtualUnwind(UNW_FLAG_NHANDLER, image_base, ctx.Rip, rf, &ctx, &handler_data, &establisher, NULL);
        if (!ctx.Rip) break;
    }
    report_and_exit(4);
    return EXCEPTION_EXECUTE_HANDLER;
}

/* Heap corruption and fail-fast statuses bypass the unhandled-exception filter
 * on Windows. Opt-in first-chance diagnostics retain the native stack before
 * the process is terminated, without swallowing ordinary handled exceptions. */
static LONG WINAPI fatal_diagnostic(EXCEPTION_POINTERS *ep) {
    DWORD code = ep->ExceptionRecord->ExceptionCode;
    if (code == 0xc0000374 || code == 0xc0000409) crash_filter(ep);
    return EXCEPTION_CONTINUE_SEARCH;
}
#else
/* POSIX crash reports: signal handlers in place of the unhandled-exception filter, the same report as crash_filter.
 * Chaining with plat_posix.c (PLAT_TRY): its SIGSEGV/SIGBUS handler is installed before runtime_init and saved here as
 * the previous action. A fault that is not a STRIKERS_WATCH hit goes to it first: inside a PLAT_TRY block it siglongjmps
 * out and never returns; when it returns, no guard wanted the fault and it is a crash. */
static struct sigaction g_prev_act[NSIG];
static volatile LONG g_crash_tid;
static int g_handlers_on;
static const char *signal_name(int sig) {
    switch (sig) {
    case SIGSEGV: return "SIGSEGV (access violation)"; case SIGBUS: return "SIGBUS (bus error / protection)";
    case SIGILL: return "SIGILL (illegal instruction)"; case SIGFPE: return "SIGFPE (arithmetic)";
    case SIGTRAP: return "SIGTRAP (breakpoint / guest trap)"; case SIGABRT: return "SIGABRT (abort)";
    default: return "signal";
    }
}
/* Return addresses of the host stack, innermost first, from the interrupted registers: the frame-pointer chain
 * ({fp, lr} records; Apple's ABIs always keep it). Bounded to 64 MB above sp so a stray fp cannot wander off the stack. */
int host_stack_frames(void *uc, uintptr_t *out, int max) {
    HostRegs r;
    host_regs(uc, &r);
    int n = 0;
    if (!r.pc) return 0;
    out[n++] = r.pc;
#if defined(__aarch64__)
    const uintptr_t mask = 0x00007fffffffffffull;          /* drop pointer-authentication bits, if any */
    if (r.lr && n < max) out[n++] = r.lr & mask;           /* a leaf has not stored its lr in a frame record */
#else
    const uintptr_t mask = ~(uintptr_t)0;
#endif
    uintptr_t fp = r.fp, lo = r.sp ? r.sp : r.fp;
    while (n < max && fp && !(fp & 7) && fp >= lo && fp - lo < (64u << 20)) {
        uintptr_t nfp = ((const uintptr_t *)fp)[0], ret = ((const uintptr_t *)fp)[1] & mask;
        if (!ret) break;
        if (!(n == 2 && ret == out[1])) out[n++] = ret;     /* the lr is also the first record when the function made one */
        if (nfp <= fp) break;
        fp = nfp;
    }
    return n;
}
static void crash_report(int sig, siginfo_t *si, void *uc) {
    LONG me = (LONG)GetCurrentThreadId();
    LONG owner = InterlockedCompareExchange(&g_crash_tid, me, 0);
    if (owner == me) { static const char m[] = "\nfault inside the crash report\n"; (void)!write(2, m, sizeof m - 1); _exit(4); }
    if (owner) for (;;) Sleep(1000);       /* another thread is reporting and will end the process */
    HostRegs r;
    host_regs(uc, &r);
    char mod[MAX_PATH];
    uintptr_t base;
    printf("\nHOST EXCEPTION %s at host address %p\n", signal_name(sig), (void *)r.pc);
    {   /* module and offset, for the linker map / atos even with address-space randomisation */
        const char *bn = host_module_of(r.pc, mod, sizeof mod, &base);
        printf("  in %s at offset 0x%llx\n", bn, (unsigned long long)(r.pc - base));
    }
    if (sig == SIGSEGV || sig == SIGBUS)
        printf("  %s address 0x%llx\n", r.write == 1 ? "writing" : r.write == 0 ? "reading" : "accessing", (unsigned long long)(uintptr_t)si->si_addr);
    dump_guest_registers();
    crash_dump_guest_memory();
    uintptr_t frames[400];
    int n = host_stack_frames(uc, frames, 400);
#if defined(PLAT_LINUX)
    if (n < 4) {                             /* built without frame pointers: glibc's unwinder (starts in this handler) */
        void *bt[400];
        int k = backtrace(bt, 400);
        for (n = 0; n < k; n++) frames[n] = (uintptr_t)bt[n];
    }
#endif
    printf("host call stack (innermost first):\n");
    for (int d = 0; d < n && d < 16; d++) {
        const char *bn = host_module_of(frames[d], mod, sizeof mod, &base);
        printf("  %s+0x%llx\n", bn, (unsigned long long)(frames[d] - base));
    }
    printf("guest call stack (innermost first):\n");
    uint64_t last = 0;
    for (int d = 0, shown = 0; d < n && shown < 40; d++) {
        uint64_t g = guest_function_of(frames[d]);
        if (g && g != last) { printf("  f_%llx\n", (unsigned long long)g); shown++; last = g; }
    }
    report_and_exit(4);
}
static int chain_previous(int sig, siginfo_t *si, void *uc) {
    struct sigaction *p = &g_prev_act[sig];
    if (p->sa_flags & SA_SIGINFO) { if (p->sa_sigaction) { p->sa_sigaction(sig, si, uc); return 1; } return 0; }
    if (p->sa_handler == SIG_DFL || p->sa_handler == SIG_IGN || !p->sa_handler) return 0;
    p->sa_handler(sig);
    return 1;
}
static void host_signal(int sig, siginfo_t *si, void *uc) {
    int saved_errno = errno;
    if (g_watch_page && watch_signal(sig, si, uc)) { errno = saved_errno; return; }
    if (g_crash_tid != (LONG)GetCurrentThreadId()) chain_previous(sig, si, uc);   /* PLAT_TRY: does not return when the fault is guarded */
    crash_report(sig, si, uc);
}
static void install_crash_handlers(void) {
    if (g_handlers_on) return;
    g_handlers_on = 1;
    {   /* an alternate stack, so a host stack overflow on the main thread still gets its report */
        static char alt[256 * 1024];
        stack_t ss; memset(&ss, 0, sizeof ss);
        ss.ss_sp = alt; ss.ss_size = sizeof alt;
        sigaltstack(&ss, NULL);
    }
    struct sigaction sa;
    memset(&sa, 0, sizeof sa);
    sa.sa_sigaction = host_signal;
    sa.sa_flags = SA_SIGINFO | SA_ONSTACK;
    sigemptyset(&sa.sa_mask);
    /* SIGABRT only with STRIKERS_FATAL_DIAG, as on Windows, where abort() and heap corruption skip the filter */
    int sigs[] = {SIGSEGV, SIGBUS, SIGILL, SIGFPE, SIGTRAP, getenv("STRIKERS_FATAL_DIAG") ? SIGABRT : 0};
    for (int i = 0; i < (int)(sizeof sigs / sizeof sigs[0]); i++) {
        if (!sigs[i]) continue;
        sigaction(sigs[i], &sa, &g_prev_act[sigs[i]]);
        if ((g_prev_act[sigs[i]].sa_flags & SA_SIGINFO) && g_prev_act[sigs[i]].sa_sigaction == host_signal) g_prev_act[sigs[i]].sa_handler = SIG_DFL;
    }
}
#endif

/* ---------------------------------------------------------------- loader */
void runtime_init(const char *elf, const char *trace_path) {
    g_handlers = calloc((size_t)dyn_sym_count, sizeof *g_handlers);
    g_import_calls = calloc((size_t)dyn_sym_count, sizeof *g_import_calls);
    g_import_order = calloc((size_t)dyn_sym_count, sizeof *g_import_order);
    g_by_host = malloc((size_t)fn_table_count * sizeof *g_by_host);
    memcpy(g_by_host, fn_table, (size_t)fn_table_count * sizeof *g_by_host);
    qsort(g_by_host, (size_t)fn_table_count, sizeof *g_by_host, cmp_host);
    fn_hash_build();
    {   const char *e = getenv("STRIKERS_IMPORT_COUNTS"), *a = getenv("STRIKERS_AUDIT_COUNTS");
        g_import_count_all = (e && e[0] && e[0] != '0') || (a && a[0]); }
    {   /* sanity: host code addresses must be strictly increasing after the sort */
        int bad = 0;
        for (int i = 1; i < fn_table_count; i++) if ((uintptr_t)g_by_host[i].fn <= (uintptr_t)g_by_host[i - 1].fn) bad++;
        printf("host address table: %d entries, %d out of order, span %p..%p\n", fn_table_count, bad,
               (void *)g_by_host[0].fn, (void *)g_by_host[fn_table_count - 1].fn);
    }
    g_trace = fopen(trace_path, "w");
#ifdef _WIN32
    SetUnhandledExceptionFilter(crash_filter);
    if (getenv("STRIKERS_FATAL_DIAG")) AddVectoredExceptionHandler(0, fatal_diagnostic);
#else
    install_crash_handlers();
#endif

    void *mem = VirtualAlloc((void *)GUEST_BASE, IMAGE_SIZE, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
    if (mem != (void *)GUEST_BASE) { fprintf(stderr, "cannot map guest image at 0x%llx\n", GUEST_BASE); exit(1); }
    /* data symbols provided by other modules: zero-filled placeholders, IMPORT_SLOT bytes each */
    void *imp = VirtualAlloc((void *)IMPORT_BASE, (SIZE_T)dyn_sym_count * IMPORT_SLOT, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
    if (imp != (void *)IMPORT_BASE) { fprintf(stderr, "cannot map import area\n"); exit(1); }
    FILE *f = fopen(elf, "rb");
    if (!f) { fprintf(stderr, "cannot open %s\n", elf); exit(1); }
    fseek(f, (long)FILE_OFF, SEEK_SET);
    if (fread(mem, 1, FILE_IMAGE, f) != FILE_IMAGE) { fprintf(stderr, "short read on image\n"); exit(1); }
    fclose(f);

    unsigned long long rel = 0, sym_int = 0, sym_ext = 0, sym_weak = 0, other = 0;
    const uint64_t tables[2][2] = {{RELA, RELASZ}, {JMPREL, PLTRELSZ}};
    for (int t = 0; t < 2; t++) {
        for (uint64_t i = 0; i < tables[t][1] / 24; i++) {
            uint64_t e = GUEST_BASE + tables[t][0] + i * 24;
            uint64_t off = rd64(e), info = rd64(e + 8);
            int64_t addend = (int64_t)rd64(e + 16);
            uint32_t type = (uint32_t)info, sym = (uint32_t)(info >> 32);
            if (type == 0x403) { wr64(GUEST_BASE + off, GUEST_BASE + (uint64_t)addend); rel++; }
            else if (type == 0x101 || type == 0x401 || type == 0x402) {
                uint64_t s;
                if (dyn_syms[sym].defined) { s = GUEST_BASE + dyn_syms[sym].value; sym_int++; }
                /* An undefined WEAK symbol is null unless a module defines it, so the game's `if (hook)` tests are false, as on
                 * the console (the line below counts the relocations that point at such symbols). */
                else if ((rd8(GUEST_BASE + GUEST_DYNSYM + (uint64_t)sym * 24 + 4) >> 4) == 2 && !(g_import_addr && g_import_addr[sym])) { s = 0; sym_weak++; }
                else { s = g_import_addr && g_import_addr[sym] ? g_import_addr[sym] : IMPORT_BASE + (uint64_t)sym * IMPORT_SLOT; sym_ext++; }
                wr64(GUEST_BASE + off, s + (type == 0x101 ? (uint64_t)addend : 0));
            } else other++;
        }
    }
    printf("image mapped at 0x%llx: %llu relative relocations, %llu to own symbols, %llu to imported symbols, %llu to undefined weak symbols (null), %llu unhandled\n",
           GUEST_BASE, rel, sym_int, sym_ext, sym_weak, other);
    printf("lifted functions: %d   dynamic symbols: %d\n", fn_table_count, dyn_sym_count);
    /* page protection as the loader sets it on the console: the text and read-only data segments (program headers of
     * main.elf: R-X 0x0..0x39c7e90, R-- 0x39c8000..0x4f15f60; the data segment starts at 0x4f16000) become read-only once the
     * relocations are applied (all of them land in the data segment: the image would not load on the console otherwise), so a
     * wild write into code or constants faults instead of corrupting silently. STRIKERS_NO_PROTECT=1 leaves the old mapping. */
    if (!getenv("STRIKERS_NO_PROTECT")) {
        DWORD oldp;
        if (!VirtualProtect((void *)GUEST_BASE, GUEST_RO_END, PAGE_READONLY, &oldp)) { fprintf(stderr, "cannot protect the image's text and read-only data\n"); exit(1); }
        printf("image protection: 0x%llx..0x%llx read-only (text, read-only data), data and bss read-write\n", GUEST_BASE, GUEST_BASE + GUEST_RO_END);
    }
}

/* ---------------------------------------------------------------- do-nothing handlers (STRIKERS_STRICT)
 * A handler is "trivial" when its machine code does nothing but store constants into the guest context and
 * return: the generic ret0 / nothing / ret1 handlers, and every handler with a name of its own whose body is
 * the same thing. The test looks at the compiled code, so it does not depend on what a handler is called or
 * on which source file it lives in.
 *   STRIKERS_STRICT=1        any import or run-time host function (vtable slot, NVN entry) bound to a trivial handler, and
 *                        any function import without a handler, stops the program with a list (exit code 5).
 *   STRIKERS_STRICT=report   same list, without stopping.
 *   STRIKERS_AUDIT_DUMP=<f>  write every import and its binding (handler RVA, trivial kind) to <f> after the
 *                        registrations and exit; "unimported" rows: handlers registered under names the game
 *                        does not import (reachable only through handler_by_name).
 *   STRIKERS_AUDIT_COUNTS=<f> at exit, write the call count of every import and run-time host function. */

/* 0 = real code; 1 = empty body; 2 = only stores constants (x0 := *x0 when *sets_x0) */
#if defined(__aarch64__)
int audit_trivial(ImportFn fn, long long *x0, int *sets_x0) {
    /* arm64 hosts (Apple Silicon, Linux arm64): Ctx * arrives in x0. Constants come from MOVZ/MOVN/MOVK (or xzr) and
     * are stored at [x0 + offset] with STR/STUR/STP, or zero vectors (MOVI #0) with STR/STP q; then RET. */
    const uint32_t *p = (const uint32_t *)(const void *)fn;
    uint64_t reg[32] = {0};
    unsigned known = 0, vzero = 0;            /* bit n: x[n] / v[n] holds a known constant / zero */
    int stores = 0;
    *x0 = 0; *sets_x0 = 0;
    if (!p) return 0;
    for (int hop = 0; hop < 4 && (p[0] & 0xFC000000u) == 0x14000000u; hop++) p += ((int32_t)(p[0] << 6)) >> 6;   /* B (thunk / tail jump) */
    for (int step = 0; step < 16; step++, p++) {
        uint32_t i = *p, rd = i & 31, rn = (i >> 5) & 31;
        if (i == 0xD65F03C0u || i == 0xD65F0BFFu) return stores ? 2 : 1;                       /* ret, retaa */
        if (i == 0xD503201Fu || i == 0xD503245Fu || i == 0xD503233Fu || i == 0xD50323BFu) continue;   /* nop, bti c, paciasp, autiasp */
        if ((i & 0x1F800000u) == 0x12800000u) {                                                  /* MOVN / MOVZ / MOVK */
            uint32_t opc = (i >> 29) & 3, sh = ((i >> 21) & 3) * 16;
            uint64_t imm = (uint64_t)((i >> 5) & 0xFFFF) << sh, v;
            if (opc == 1) return 0;
            if (rd == 0) return 0;                                                               /* x0 itself changes: give up */
            if (opc == 0) v = ~imm; else if (opc == 2) v = imm;
            else { if (!(known >> rd & 1)) return 0; v = (reg[rd] & ~((uint64_t)0xFFFF << sh)) | imm; }
            if (!(i >> 31)) v = (uint32_t)v;
            reg[rd] = v; known |= 1u << rd; continue;
        }
        if ((i & 0xFFFFFFE0u) == 0x6F00E400u) { vzero |= 1u << rd; continue; }                   /* movi vN.2d, #0 */
        {   /* stores based on x0 */
            int size = 0, rt2 = -1, vec = 0; long long off = 0;
            if ((i & 0xBFC00000u) == 0xB9000000u) { size = (i >> 30) & 1 ? 8 : 4; off = (long long)((i >> 10) & 0xFFF) * size; }   /* STR (unsigned offset) */
            else if ((i & 0xBFE00C00u) == 0xB8000000u) { size = (i >> 30) & 1 ? 8 : 4; off = ((int32_t)(i << 11)) >> 23; }        /* STUR */
            else if ((i & 0x7FC00000u) == 0x29000000u) { size = i >> 31 ? 8 : 4; rt2 = (int)((i >> 10) & 31); off = (long long)(((int32_t)(i << 10)) >> 25) * size; }   /* STP */
            else if ((i & 0xFFC00000u) == 0x3D800000u) { size = 16; vec = 1; off = (long long)((i >> 10) & 0xFFF) * 16; }          /* STR q */
            else if ((i & 0xFFC00000u) == 0xAD000000u) { size = 16; vec = 1; rt2 = (int)((i >> 10) & 31); off = (long long)(((int32_t)(i << 10)) >> 25) * 16; }   /* STP q */
            else return 0;
            if (rn != 0) return 0;
            int regs[2] = {(int)rd, rt2};
            for (int k = 0; k < 2; k++) {
                int t = regs[k];
                if (t < 0) continue;
                uint64_t v;
                if (vec) { if (!(vzero >> t & 1)) return 0; v = 0; }
                else if (t == 31) v = 0;                                                         /* xzr / wzr */
                else if (known >> t & 1) v = reg[t];
                else return 0;
                if (!vec && off + k * size == 0) { *x0 = size == 8 ? (long long)v : (long long)(uint32_t)v; *sets_x0 = 1; }
                stores++;
            }
        }
    }
    return 0;
}
#else
/* x86-64: the first argument (Ctx *) is rcx on Windows and rdi under the System V ABI (Linux, macOS on Intel);
 * AT_ARG(mod) is the ModRM byte addressing [arg + disp] with that mod. */
#ifdef _WIN32
#define AT_ARG(mod) ((mod) | 1)
#else
#define AT_ARG(mod) ((mod) | 7)
#endif
int audit_trivial(ImportFn fn, long long *x0, int *sets_x0) {
    const unsigned char *p = (const unsigned char *)fn;
    int stores = 0;
    long long rax = 0;
    *x0 = 0; *sets_x0 = 0;
    if (!p) return 0;
    if (p[0] == 0xF3 && p[1] == 0x0F && p[2] == 0x1E && p[3] == 0xFA) p += 4;             /* endbr64 (CET builds) */
    for (int hop = 0; hop < 4 && p[0] == 0xE9; hop++) p = p + 5 + *(const int *)(p + 1);      /* linker thunk / tail jump */
    for (int step = 0; step < 12; step++) {
        const unsigned char *q = p;
        int w = 0;
        if (q[0] == 0xC3) return stores ? 2 : 1;
        if (q[0] == 0x48) { w = 1; q++; }
        if (q[0] == 0xC7 && (q[1] == AT_ARG(0x00) || q[1] == AT_ARG(0x40) || q[1] == AT_ARG(0x80))) {                   /* mov [rcx+d], imm32 */
            long long disp = 0;
            int modrm = q[1];
            q += 2;
            if (modrm == AT_ARG(0x40)) { disp = (signed char)q[0]; q += 1; } else if (modrm == AT_ARG(0x80)) { disp = *(const int *)q; q += 4; }
            if (disp == 0) { *x0 = w ? (long long)*(const int *)q : (long long)*(const unsigned *)q; *sets_x0 = 1; }
            q += 4; stores++; p = q; continue;
        }
        if (w && q[0] == 0x83 && q[1] == AT_ARG(0x20) && q[2] == 0x00) { *x0 = 0; *sets_x0 = 1; stores++; p = q + 3; continue; }   /* and qword [rcx], 0 */
        if (w && q[0] == 0xB8) { rax = *(const long long *)(q + 1); p = q + 9; continue; }      /* movabs rax, imm64 */
        if (!w && q[0] == 0xB8) { rax = *(const unsigned *)(q + 1); p = q + 5; continue; }      /* mov eax, imm32 */
        if (!w && q[0] == 0x31 && q[1] == 0xC0) { rax = 0; p = q + 2; continue; }               /* xor eax, eax */
        if (w && q[0] == 0x89 && q[1] == AT_ARG(0x00)) { *x0 = rax; *sets_x0 = 1; stores++; p = q + 2; continue; }   /* mov [rcx], rax */
        if (!w && q[0] == 0x0F && q[1] == 0x57 && q[2] == 0xC0) { p = q + 3; continue; }        /* xorps xmm0, xmm0 */
        if (!w && q[0] == 0x0F && (q[1] == 0x11 || q[1] == 0x29) && (q[2] == AT_ARG(0x40) || q[2] == AT_ARG(0x80))) {   /* movups/movaps [rcx+d], xmm0 */
            p = q + (q[2] == AT_ARG(0x40) ? 4 : 7); stores++; continue;
        }
        return 0;
    }
    return 0;
}
#undef AT_ARG
#endif

static int g_strict = -1;                  /* 0 off, 1 stop, 2 report */
static int g_audit_started, g_audit_hostfn_bad;   /* before audit_startup, host-function findings are only counted, so the whole list is printed */
static int audit_mode(void) {
    if (g_strict < 0) {
        const char *e = getenv("STRIKERS_STRICT");
        g_strict = !e || !e[0] || !strcmp(e, "0") ? 0 : !strcmp(e, "report") ? 2 : 1;
    }
    return g_strict;
}

static int audit_strict_on(void) { return audit_mode() == 1; }
static void audit_describe(char *buf, size_t size, int kind, long long x0, int sets) {
    if (kind == 1) snprintf(buf, size, "empty body");
    else if (sets) snprintf(buf, size, "only returns the constant 0x%llx", (unsigned long long)x0);
    else snprintf(buf, size, "only stores constants");
}

/* A run-time host function (vtable slot, NVN entry point) was handed out: check it. */
static void audit_hostfn(const char *name, ImportFn fn) {
    long long x0; int sets, kind;
    char what[96];
    if (!audit_mode() || !fn) return;
    kind = audit_trivial(fn, &x0, &sets);
    if (!kind) return;
    audit_describe(what, sizeof what, kind, x0, sets);
    printf("STRICT: run-time host function \"%s\" is bound to a do-nothing handler (%s)\n", name, what);
    trace_printf("STRICT: run-time host function \"%s\": %s\n", name, what);
    g_audit_hostfn_bad++;
    if (g_strict == 1 && g_audit_started) { printf("STRICT: stopping (STRIKERS_STRICT=report lists everything without stopping)\n"); fflush(stdout); ExitProcess(5); }
}

static void audit_write(const char *path, int with_counts) {
    FILE *f = fopen(path, "w");
#ifdef _WIN32
    uintptr_t base = (uintptr_t)GetModuleHandleA(NULL);
#else
    uintptr_t base = 0;                        /* RVAs from the image that holds this code (dladdr; a dlopen handle is not an address) */
    { Dl_info di; if (dladdr((const void *)(uintptr_t)&runtime_init, &di)) base = (uintptr_t)di.dli_fbase; }
#endif
    if (!f) { printf("audit: cannot write %s\n", path); return; }
    fprintf(f, "# list\tname\tcalls\thandler_rva\tkind\tx0\tdata_redirect\n");
    for (int i = 0; i < dyn_sym_count; i++) {
        long long x0 = 0; int sets = 0, kind;
        if (dyn_syms[i].defined || !dyn_syms[i].name[0]) continue;
        kind = g_handlers[i] ? audit_trivial(g_handlers[i], &x0, &sets) : -1;
        fprintf(f, "import\t%s\t%llu\t%llx\t%d\t%s%llx\t%d\n", dyn_syms[i].name, with_counts ? g_import_calls[i] : 0ull,
                g_handlers[i] ? (unsigned long long)((uintptr_t)g_handlers[i] - base) : 0ull, kind, sets ? "" : "-", (unsigned long long)x0,
                (int)(g_import_addr && g_import_addr[i]));
    }
    for (int i = 0; i < g_hostfn_count; i++) {
        long long x0 = 0; int sets = 0;
        int kind = g_hostfn[i].fn ? audit_trivial(g_hostfn[i].fn, &x0, &sets) : -1;
        fprintf(f, "hostfn\t%s\t%lld\t%llx\t%d\t%s%llx\t0\n", g_hostfn[i].name, with_counts ? (long long)g_hostfn[i].calls : 0ll,
                g_hostfn[i].fn ? (unsigned long long)((uintptr_t)g_hostfn[i].fn - base) : 0ull, kind, sets ? "" : "-", (unsigned long long)x0);
    }
    for (int k = 0; k < g_known_count; k++) {      /* a handler registered under a name the game does not import */
        int imported = 0;
        for (int i = 0; i < dyn_sym_count && !imported; i++) imported = !dyn_syms[i].defined && !strcmp(dyn_syms[i].name, g_known[k].name);
        if (!imported) fprintf(f, "unimported\t%s\t0\t%llx\t-1\t-\t0\n", g_known[k].name, (unsigned long long)((uintptr_t)g_known[k].fn - base));
    }
    fclose(f);
}

static void audit_exit_counts(void) {
    const char *p = getenv("STRIKERS_AUDIT_COUNTS");
    if (p && p[0]) audit_write(p, 1);
}

/* Called by boot.c after the last registration. */
void audit_startup(void) {
    const char *dump = getenv("STRIKERS_AUDIT_DUMP");
    int bad = 0, trivial = 0, unbound = 0;
    for (int i = 0; i < dyn_sym_count; i++) {
        long long x0; int sets, kind;
        char what[96];
        const char *name = dyn_syms[i].name;
        if (dyn_syms[i].defined || !name[0]) continue;
        if (!g_handlers[i]) {
            if (g_import_addr && g_import_addr[i]) continue;         /* data symbol with its real value (sdkdata.c, C++ runtime tables) */
            unbound++;
            bad++;
            if (audit_mode()) printf("STRICT: import \"%s\" has no handler and no data (a call would return 0)\n", name);
            continue;
        }
        kind = audit_trivial(g_handlers[i], &x0, &sets);
        if (!kind) continue;
        trivial++;
        bad++;
        if (audit_mode()) { audit_describe(what, sizeof what, kind, x0, sets); printf("STRICT: import \"%s\" is bound to a do-nothing handler (%s)\n", name, what); }
    }
    printf("strict check: %d imports bound to do-nothing handlers, %d without handler or data%s\n",
           trivial, unbound, audit_mode() ? "" : " (STRIKERS_STRICT=1 lists them and stops)");
    if (dump && dump[0]) { audit_write(dump, 0); fflush(stdout); ExitProcess(0); }
    g_audit_started = 1;
    bad += g_audit_hostfn_bad;
    if (bad && audit_mode() == 1) {
        printf("STRICT: %d binding(s) do nothing or have no handler: stopping (STRIKERS_STRICT=report lists them without stopping)\n", bad);
        fflush(stdout);
        ExitProcess(5);
    }
}
