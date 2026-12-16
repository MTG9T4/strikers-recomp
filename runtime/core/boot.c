/* SPDX-License-Identifier: GPL-3.0-or-later
 * Upstream: smo-recomp/runtime/core/boot.c (0414341471307605b8cb5d0c1a9928db5fe84e07).
 * Adapted for Strikers; see docs/phase2-runtime.md. */
/* Boot driver: runs the game's own start-up code (nninitStartup, static
 * constructors, nnMain) on the lifted binary and records which functions of
 * other modules it asks for, in order. Missing imports trap with their symbol name. */
#include <stdio.h>
#include <stdlib.h>
#ifdef _WIN32
#include <malloc.h>
#endif
#include <math.h>
#include "plat.h"
#include "host_cpu.h"
#include "hostrt.h"
#ifdef PLAT_POSIX
#include <signal.h>
int g_host_argc;                         /* the program's arguments for sdklift_rt.c (Windows has __argc / __argv) */
char **g_host_argv;
/* Host stack samples of the main guest thread (STRIKERS_PROF and the time-limit report). Windows suspends the thread
 * and reads its CONTEXT; here a SIGPROF sent to that thread walks its own frame-pointer chain from the interrupted
 * registers (hostrt.c host_stack_frames) and hands the return addresses back. */
static pthread_t g_main_pthread;
static volatile int g_main_pthread_set;
static uintptr_t g_sample[400];
static volatile int g_sample_n, g_sample_done;
static volatile LONG g_sample_lock;
static void sample_handler(int sig, siginfo_t *si, void *uc) {
    (void)sig; (void)si;
    int saved = errno;
    g_sample_n = host_stack_frames(uc, g_sample, 400);
    __atomic_store_n(&g_sample_done, 1, __ATOMIC_RELEASE);
    errno = saved;
}
static int sample_main_thread(uintptr_t *out, int max) {
    static int installed;
    int n = 0;
    if (!g_main_pthread_set) return 0;
    while (InterlockedExchange(&g_sample_lock, 1)) Sleep(0);
    if (!installed) {
        struct sigaction sa;
        memset(&sa, 0, sizeof sa);
        sa.sa_sigaction = sample_handler;
        sa.sa_flags = SA_SIGINFO | SA_RESTART;
        sigemptyset(&sa.sa_mask);
        sigaction(SIGPROF, &sa, NULL);
        installed = 1;
    }
    g_sample_done = 0;
    if (!pthread_kill(g_main_pthread, SIGPROF)) {
        for (ULONGLONG t0 = GetTickCount64(); !__atomic_load_n(&g_sample_done, __ATOMIC_ACQUIRE) && GetTickCount64() - t0 < 200;) YieldProcessor();
        if (g_sample_done) { n = g_sample_n < max ? g_sample_n : max; memcpy(out, g_sample, (size_t)n * sizeof *out); }
    }
    InterlockedExchange(&g_sample_lock, 0);
    return n;
}
#endif

/* entry points and .init_array from build/gen/image.h */
#define NNINIT_STARTUP GAME_SYM_nninitStartup
#define NN_MAIN GAME_SYM_nnMain
#define INIT_ARRAY GUEST_INIT_ARRAY
#define INIT_ARRAY_SIZE GUEST_INIT_ARRAY_SIZE

#define A0 (c->x[0])
#define A1 (c->x[1])
#define A2 (c->x[2])
#define RET(v) (c->x[0] = (uint64_t)(v))
#define P(n) ((void *)(uintptr_t)c->x[n])

/* ---- C strings and memory */
static void i_memcpy(Ctx *c) { memcpy(P(0), P(1), (size_t)A2); }
static void i_memmove(Ctx *c) { memmove(P(0), P(1), (size_t)A2); }
static void i_memset(Ctx *c) { memset(P(0), (int)A1, (size_t)A2); }
static void i_memcmp(Ctx *c) { RET((int64_t)memcmp(P(0), P(1), (size_t)A2)); }
static void i_memchr(Ctx *c) { RET(memchr(P(0), (int)A1, (size_t)A2)); }
static void i_strlen(Ctx *c) { RET(strlen(P(0))); }
static void i_strnlen(Ctx *c) { RET(strnlen(P(0), (size_t)A1)); }
static void i_strcmp(Ctx *c) { RET((int64_t)strcmp(P(0), P(1))); }
static void i_strncmp(Ctx *c) { RET((int64_t)strncmp(P(0), P(1), (size_t)A2)); }
static void i_strcpy(Ctx *c) { strcpy(P(0), P(1)); }
static void i_strncpy(Ctx *c) { strncpy(P(0), P(1), (size_t)A2); }
static void i_strcat(Ctx *c) { strcat(P(0), P(1)); }
static void i_strchr(Ctx *c) { RET(strchr(P(0), (int)A1)); }
static void i_strrchr(Ctx *c) { RET(strrchr(P(0), (int)A1)); }
static void i_strstr(Ctx *c) { RET(strstr(P(0), P(1))); }

/* ---- C++ runtime */
static void i_guard_acquire(Ctx *c) { RET(rd8(A0) == 0); }
static void i_guard_release(Ctx *c) { wr8(A0, 1); }
static void i_abort(Ctx *c) { guest_trap("guest called abort()", c->x[30] - 4); }

/* ---- math: arguments and result in v0/v1 */
#define M1F(n, fn) static void n(Ctx *c) { float r = fn(c->v[0].f[0]); vzero(&c->v[0]); c->v[0].f[0] = r; }
#define M2F(n, fn) static void n(Ctx *c) { float r = fn(c->v[0].f[0], c->v[1].f[0]); vzero(&c->v[0]); c->v[0].f[0] = r; }
#define M2D(n, fn) static void n(Ctx *c) { double r = fn(c->v[0].df[0], c->v[1].df[0]); vzero(&c->v[0]); c->v[0].df[0] = r; }
/* TEST ONLY, STRIKERS_TAN_LOG=1: every distinct caller of tanf, with the angle it asked for (to find the camera's projection) */
static void m_tanf(Ctx *c) {
    static int on = -1; static uint64_t seen[256]; static int n;
    if (on < 0) on = getenv("STRIKERS_TAN_LOG") != NULL;
    if (on) { uint64_t lr = c->x[30]; int s = 0; for (int i = 0; i < n; i++) if (seen[i] == lr) s = 1;
              if (!s && n < 256) { seen[n++] = lr; printf("tan-log: tanf(%g) from %llx\n", (double)c->v[0].f[0], (unsigned long long)lr); } }
    float r = tanf(c->v[0].f[0]);
    {   /* These v1.3.2 perspective routines multiply tan(vertical FOV / 2) by
         * a callee-saved aspect (or viewport width) for the horizontal term.
         * Widen that term so the game's projection and culling share the wider view. */
        extern float g_wide_aspect;
        unsigned xreg = 0;
        float height = 1.0f;
        if (g_wide_aspect > 1.0f) {
            switch (c->x[30]) {
            case 0x7100746900ULL: xreg = 11; break;
            case 0x71007691b4ULL: xreg = 9; break;
            case 0x7100232e94ULL: xreg = 10; height = c->v[12].f[0]; break;
            }
        }
        if (xreg && height > 0.0f) {
            float aspect = c->v[xreg].f[0] / height;
            if (fabsf(aspect - 16.0f / 9.0f) < 0.01f) {
                static int said;
                if (!said) {
                    said = 1;
                    printf("ultrawide: the game's camera widened (aspect %.4f -> %.4f)\n",
                           (double)aspect, (double)(aspect * g_wide_aspect));
                }
                c->v[xreg].f[0] *= g_wide_aspect;
            }
        }
    }
    vzero(&c->v[0]); c->v[0].f[0] = r;
}
M1F(m_sinf, sinf) M1F(m_cosf, cosf) M1F(m_asinf, asinf) M1F(m_acosf, acosf) M1F(m_atanf, atanf)
M1F(m_expf, expf) M1F(m_exp2f, exp2f) M1F(m_logf, logf) M1F(m_log10f, log10f) M1F(m_sqrtf, sqrtf)
M2F(m_atan2f, atan2f) M2F(m_powf, powf) M2F(m_fmodf, fmodf)
M2D(m_pow, pow)

static const ImportDef base_imports[] = {
    {"memcpy", i_memcpy}, {"memmove", i_memmove}, {"memset", i_memset}, {"memcmp", i_memcmp}, {"memchr", i_memchr},
    {"strlen", i_strlen}, {"strnlen", i_strnlen}, {"strcmp", i_strcmp}, {"strncmp", i_strncmp}, {"strcpy", i_strcpy},
    {"strncpy", i_strncpy}, {"strcat", i_strcat}, {"strchr", i_strchr}, {"strrchr", i_strrchr}, {"strstr", i_strstr},
    {"__cxa_guard_acquire", i_guard_acquire}, {"__cxa_guard_release", i_guard_release},
    {"abort", i_abort},
    {"sinf", m_sinf}, {"cosf", m_cosf}, {"tanf", m_tanf}, {"asinf", m_asinf}, {"acosf", m_acosf}, {"atanf", m_atanf},
    {"expf", m_expf}, {"exp2f", m_exp2f}, {"logf", m_logf}, {"log10f", m_log10f}, {"sqrtf", m_sqrtf},
    {"atan2f", m_atan2f}, {"powf", m_powf}, {"fmodf", m_fmodf},
    {"pow", m_pow},
};

void register_sdk_imports(void);         /* nnsdk.c */
void register_cxx_imports(void);         /* libcxx.c */
void register_thread_imports(void);      /* os_threads.c */
void register_nvn_imports(void);         /* nvn_stub.c */
void register_fs_imports(void);          /* nnfs.c */
void register_clib_imports(void);        /* clib.c */
void register_time_imports(void);        /* nntime.c */
void register_hid_imports(void);         /* nnhid.c */
void register_iostream_imports(void);    /* nniostream.c */
void register_display_imports(void);     /* display.c */
void register_pl_imports(void);          /* nnpl.c */
void register_fontll_imports(void);      /* nnfontll.c */
void register_movie_imports(void);       /* nnmovie.c */
void register_misc_imports(void);        /* nnmisc.c */
void register_audio_imports(void);       /* nnaudio.c */
void register_service_imports(void);        /* nnservices.c: sdklift_*.c, nnapplet.c, nnnet.c, nnfsdir.c */
void register_movie_mf_imports(void);    /* nnmovie_mf.c */
void cxxrt_install_data(void);           /* nncxxrt.c: vtables / typeinfo objects of the C++ runtime (before runtime_init) */
void register_unwind_imports(void);      /* nnunwind.c: C++ exception unwinding through lifted module code */
void register_cxxrt_imports(void);       /* nncxxrt.c + nncxxlib.c + nnlibc2.c: C and C++ runtime, fills what is still missing */
void display_init(void);
int guest_thread_count(void);
extern uint64_t g_main_stack_base, g_main_stack_size;

void dump_guest_threads(FILE *out);      /* os_threads.c */
void icall_dump(FILE *out, uint64_t main_ctx);   /* hostrt.c, STRIKERS_ICALLS */
uint64_t icall_first_x0(uint64_t target);
static Ctx *g_main_ctx;

static const char *g_elf;

/* Debug aid: STRIKERS_PROF=<start s>,<duration s> samples the main guest thread's host stack every ~2 ms in that
 * window, unwinds it to guest functions and prints every (caller -> callee) pair seen with its sample count. */
#define PROF_MAX 8192
static struct { uint64_t callee, caller; unsigned n; } g_prof[PROF_MAX];
static int g_prof_used;
static HANDLE g_prof_target;
static DWORD WINAPI profiler(LPVOID arg) {
    int start = 0, dur = 0;
    (void)arg;
    char mode = 's';
    if (sscanf(getenv("STRIKERS_PROF"), "%d,%d,%c", &start, &dur, &mode) < 2 || dur <= 0) return 0;
    Sleep((DWORD)start * 1000);
    ULONGLONG end = GetTickCount64() + (ULONGLONG)dur * 1000;
    unsigned samples = 0;
    if (mode == 'f') {        /* STRIKERS_PROF=<start>,<dur>,f : spin reading c->fn / x30: every function the main thread enters */
        while (GetTickCount64() < end) {
            for (int r = 0; r < 4096; r++) {
                uint64_t callee = g_main_ctx->fn, caller = g_main_ctx->x[30];
                unsigned h = (unsigned)((callee >> 2) * 2654435761u) % PROF_MAX;
                while (g_prof[h].callee && g_prof[h].callee != callee) h = (h + 1) % PROF_MAX;
                if (!g_prof[h].callee) { if (g_prof_used >= PROF_MAX - 16) continue; g_prof[h].callee = callee; g_prof[h].caller = caller; g_prof_used++; }
                g_prof[h].n++;
                samples++;
            }
        }
        printf("\n[prof] %u reads of the main thread's current function (function, first lr seen: reads)\n", samples);
        for (int j = 0; j < PROF_MAX; j++)
            if (g_prof[j].callee)
                printf("[prof] f_%llx lr %llx: %u\n", (unsigned long long)g_prof[j].callee, (unsigned long long)g_prof[j].caller, g_prof[j].n);
        return 0;
    }
    while (GetTickCount64() < end) {
        uint64_t chain[64];
        int k = 0;
#ifdef _WIN32
        CONTEXT ctx;
        memset(&ctx, 0, sizeof ctx);
        ctx.ContextFlags = CONTEXT_FULL;
        SuspendThread(g_prof_target);
        GetThreadContext(g_prof_target, &ctx);
        for (int depth = 0; depth < 400 && k < 64; depth++) {
            uint64_t g = guest_function_of(ctx.Rip);
            if (g && (k == 0 || chain[k - 1] != g)) chain[k++] = g;
            DWORD64 base;
            RUNTIME_FUNCTION *rf = RtlLookupFunctionEntry(ctx.Rip, &base, NULL);
            if (!rf) break;
            void *hd; DWORD64 est;
            RtlVirtualUnwind(UNW_FLAG_NHANDLER, base, ctx.Rip, rf, &ctx, &hd, &est, NULL);
            if (!ctx.Rip) break;
        }
        ResumeThread(g_prof_target);
#else
        uintptr_t fr[400];
        int nf = sample_main_thread(fr, 400);
        for (int depth = 0; depth < nf && k < 64; depth++) {
            uint64_t g = guest_function_of(fr[depth]);
            if (g && (k == 0 || chain[k - 1] != g)) chain[k++] = g;
        }
#endif
        samples++;
        for (int i = 0; i < k; i++) {
            uint64_t callee = chain[i], caller = i + 1 < k ? chain[i + 1] : 0;
            int j;
            for (j = 0; j < g_prof_used; j++) if (g_prof[j].callee == callee && g_prof[j].caller == caller) break;
            if (j == g_prof_used) { if (g_prof_used == PROF_MAX) continue; g_prof[g_prof_used].callee = callee; g_prof[g_prof_used].caller = caller; g_prof_used++; }
            g_prof[j].n++;
        }
        for (ULONGLONG t0 = GetTickCount64(); GetTickCount64() - t0 < 1;) YieldProcessor();
    }
    printf("\n[prof] %u samples of the main thread (callee <- caller: samples)\n", samples);
    for (int j = 0; j < g_prof_used; j++)
        printf("[prof] f_%llx <- f_%llx: %u\n", (unsigned long long)g_prof[j].callee, (unsigned long long)g_prof[j].caller, g_prof[j].n);
    return 0;
}

#ifdef _WIN32
#define PLAT_SEP_NPDM "..\\exefs\\main.npdm"
#else
#define PLAT_SEP_NPDM "../exefs/main.npdm"        /* fopen takes no backslashes here */
#endif
static size_t main_stack_size_from_npdm(void) {
    const char *ov = getenv("STRIKERS_MAIN_STACK");
    if (ov && strtoull(ov, NULL, 0) >= 0x10000) return (size_t)(strtoull(ov, NULL, 0) + 0xfff) & ~(size_t)0xfff;
    char path[1024];
    snprintf(path, sizeof path, "%s", g_elf);
    char *sl = strrchr(path, '/'), *bs = strrchr(path, '\\');
    char *cut = sl > bs ? sl : bs;
    snprintf(cut ? cut + 1 : path, sizeof path - (size_t)((cut ? cut + 1 : path) - path), PLAT_SEP_NPDM);   /* build/dump/update/{elf,exefs} */
    FILE *f = fopen(path, "rb");
    unsigned char h[0x20];
    if (!f || fread(h, 1, sizeof h, f) != sizeof h || memcmp(h, "META", 4)) {
        fprintf(stderr, "missing input: %s (the program's meta data: main thread stack size)\n", path); exit(7);
    }
    fclose(f);
    uint32_t size; memcpy(&size, h + 0x1c, 4);
    printf("main.npdm: main thread stack 0x%x bytes, priority %u, default core %u\n", size, h[0xe], h[0xf]);
    return ((size_t)size + 0xfff) & ~(size_t)0xfff;
}

/* how much of the main guest stack was ever written (pages are zero until used) */
void main_stack_report(void) {
    extern uint64_t g_main_stack_base, g_main_stack_size;
    if (!g_main_stack_base) return;
    const uint64_t *p = (const uint64_t *)(uintptr_t)g_main_stack_base, *e = p + g_main_stack_size / 8;
    while (p < e && !*p) p++;
    MEMORY_BASIC_INFORMATION lo, hi;
    VirtualQuery((void *)(uintptr_t)(g_main_stack_base - 0x1000), &lo, sizeof lo);
    VirtualQuery((void *)(uintptr_t)(g_main_stack_base + g_main_stack_size), &hi, sizeof hi);
    printf("main guest stack: 0x%llx bytes at %llx, deepest use 0x%llx bytes (%.1f%%); page below: %s, page above: %s\n",
           (unsigned long long)g_main_stack_size, (unsigned long long)g_main_stack_base,
           (unsigned long long)((const uint8_t *)e - (const uint8_t *)p), 100.0 * (double)((const uint8_t *)e - (const uint8_t *)p) / (double)g_main_stack_size,
           lo.State == MEM_RESERVE ? "no access" : "ACCESSIBLE", hi.State == MEM_RESERVE ? "no access" : "ACCESSIBLE");
}

static DWORD WINAPI guest_main(LPVOID arg) {
    (void)arg;
    static Ctx c;
#ifdef PLAT_POSIX
    g_main_pthread = pthread_self(); g_main_pthread_set = 1;
#endif
    /* the main thread's stack has the size the program's own meta data asks for (main.npdm, META header +0x1c:
     * 0x100000 for this game; read from the file next to the ELF), with no-access pages below and above it, so that an
     * overflow faults as it does on the console instead of running on. Guest frames are the original's (the lifted code
     * moves the guest SP exactly as the ARM code does); the host's own frames live on the host stack and are not
     * guest-visible. STRIKERS_MAIN_STACK=<bytes> overrides (diagnosis only). */
    size_t stack_size = main_stack_size_from_npdm();
    uint8_t *stack_res = VirtualAlloc(NULL, stack_size + 0x20000, MEM_RESERVE, PAGE_NOACCESS);
    uint8_t *stack = stack_res ? VirtualAlloc(stack_res + 0x10000, stack_size, MEM_COMMIT, PAGE_READWRITE) : NULL;
    if (!stack) { fprintf(stderr, "cannot allocate the main thread's stack (0x%llx bytes)\n", (unsigned long long)stack_size); exit(1); }
    uint8_t *tls = VirtualAlloc(NULL, 0x10000, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
    c.x[31] = (uint64_t)(stack + stack_size);          /* the initial SP is the top of the stack (16-byte aligned: the size is whole pages) */
    c.tpidr = (uint64_t)tls;
    { uint64_t os_main_thread_type(void); memcpy(tls + 0x1f8, &(uint64_t){os_main_thread_type()}, 8); }   /* [sdk 0x3349dc..e0] nn::os::detail::ThreadManager(): the main thread's ThreadType pointer */
    g_main_ctx = &c;
    { void os_apply_main_sched(void); os_apply_main_sched(); }                  /* os_threads.c: STRIKERS_OS_CONSOLE_CORES=1 */
    { void os_set_main_ctx(Ctx *c); os_set_main_ctx(&c); }    /* os_threads.c: yields look at the main thread too (audit 04) */
    { void hitch_set_main(Ctx *c); hitch_set_main(&c); }      /* hitch.c: STRIKERS_HITCH */
    g_main_stack_base = (uint64_t)stack;
    g_main_stack_size = stack_size;

    { void sdk_run_ctors(Ctx *c); sdk_run_ctors(&c); }       /* selected SDK static constructors (sdklift_rt.c) */
    printf("\n[phase 1] nninitStartup\n");
    trace_printf("=== phase 1: nninitStartup\n");
    call_guest(&c, NNINIT_STARTUP);

    int count = (int)(INIT_ARRAY_SIZE / 8);
    printf("[phase 2] %d static constructors\n", count);
    trace_printf("=== phase 2: static constructors\n");
    for (int i = 0; i < count; i++) {
        uint64_t fn = rd64(INIT_ARRAY + (uint64_t)i * 8);
        if (!fn) continue;
        trace_printf("--- constructor %d at %llx\n", i, (unsigned long long)fn);
        call_guest(&c, fn);
    }

    printf("[phase 3] nnMain\n");
    trace_printf("=== phase 3: nnMain\n");
    call_guest(&c, NN_MAIN);

    printf("\nnnMain returned.\n");
    print_import_summary(stdout);
    return 0;
}

void *g_guest_main_handle;
int main(int argc, char **argv) {
#ifdef PLAT_POSIX
    g_host_argc = argc; g_host_argv = argv;
#endif
    void strikers_bind_game(void); strikers_bind_game();
    g_elf = argc > 1 ? argv[1] : GAME_ELF_DEFAULT;   /* the target's main.elf from the exe's folder (image.h) */
    setvbuf(stdout, NULL, _IONBF, 0);
    { void system_summary_print(void); system_summary_print(); }     /* bug_report.c: which copy, on which PC */
    {   /* pad tools and their self-test (nnpad_sdl.c): no game is started */
        int nnhid_pad_selftest(void), nnpad_tool(int, char **);
        int tool;
        if (getenv("STRIKERS_PAD_SELFTEST")) return nnhid_pad_selftest() != 0;
        if ((tool = nnpad_tool(argc, argv)) >= 0) return tool;
    }
#ifdef PLAT_POSIX
    if (getenv("STRIKERS_FS_SELFTEST")) {
        int nnfs_selftest(Ctx *);
        Ctx ctx = {0};
        return nnfs_selftest(&ctx) != 0;
    }
    if (getenv("STRIKERS_MOVIE_SELFTEST")) {
        int ffmf_available(void);
        return !ffmf_available();
    }
    const char *vk_selftest = getenv("STRIKERS_VK_SELFTEST");
    if (vk_selftest && atoi(vk_selftest) > 0) {
        display_init();
        return 1;                     /* a successful renderer self-test exits in its present loop */
    }
#endif
    /* Real per-image linker boundaries, not 256-byte import-slot stand-ins. */
    import_set_address("__rel_dyn_start", (void *)(GUEST_BASE + GUEST_RELA));
    import_set_address("__rel_dyn_end", (void *)(GUEST_BASE + GUEST_RELA + GUEST_RELASZ));
    import_set_address("__rel_plt_start", (void *)(GUEST_BASE + GUEST_JMPREL));
    import_set_address("__rel_plt_end", (void *)(GUEST_BASE + GUEST_JMPREL + GUEST_PLTRELSZ));
    { void sdk_prepare_data(void); sdk_prepare_data(); }
    cxxrt_install_data();
    runtime_init(g_elf, getenv("STRIKERS_TRACE") ? getenv("STRIKERS_TRACE") : "boot_trace.txt");
    register_imports(base_imports, (int)(sizeof base_imports / sizeof base_imports[0]));
    register_sdk_imports();
    register_cxx_imports();
    register_thread_imports();               /* later registrations replace earlier ones */
    register_nvn_imports();
    register_fs_imports();
    register_clib_imports();                 /* full printf engine replaces the integer-only versions */
    register_time_imports();
    register_hid_imports();
    register_display_imports();
    register_pl_imports();
    register_fontll_imports();
    register_movie_imports();
    register_misc_imports();                 /* only fills names nobody else implements */
    register_audio_imports();
    register_movie_mf_imports();             /* replaces nnmovie.c's failing placeholder unless STRIKERS_MOVIE=0 */
    register_iostream_imports();             /* libc++ stream base classes */
    register_cxxrt_imports();                /* C / C++ runtime: everything still without a handler (keep last) */
    register_unwind_imports();               /* installs the unwinder the C++ runtime calls on a throw */
    register_service_imports();                 /* SDK families (lifted sdk.elf code + offline service answers): fills only; after the C runtime because its self-test needs every handler */
    { void register_strikers_imports(void); register_strikers_imports(); }   /* strikers_nn.c: SDK functions no other table handles */
    { void register_main_imports(void); register_main_imports(); }
    { void register_ngc_imports(void); register_ngc_imports(); }
    { void register_prepo_imports(void); register_prepo_imports(); }
    { void register_network_imports(void); register_network_imports(); }
    { int sdk_missing_host_callees(FILE *);
      if (sdk_missing_host_callees(stderr)) guest_trap("unbound lifted SDK host callees", 0); }
    { void strikers_game_hooks_init(void); strikers_game_hooks_init(); }
    { void audit_startup(void); audit_startup(); }   /* hostrt.c: the check of do-nothing handlers (STRIKERS_STRICT) */
    display_init();
    { void cheats_start(void); cheats_start(); }      /* cheats.c: <game>\cheats\<build id>.txt, if there is one */
    int seconds = argc > 2 ? atoi(argv[2]) : 0;      /* no number = no time limit (a player's launch); tests pass theirs */
    /* the lifted code uses the host stack for every guest call: give it plenty */
    HANDLE t = CreateThread(NULL, (SIZE_T)1 << 30, guest_main, NULL, STACK_SIZE_PARAM_IS_A_RESERVATION, NULL);
    { extern void *g_guest_main_handle; g_guest_main_handle = t; }   /* pc_overlay.cpp: the performance readout's "game" time */
    if (getenv("STRIKERS_PROF")) { g_prof_target = t; CloseHandle(CreateThread(NULL, 0, profiler, NULL, 0, NULL)); }
#ifdef PLAT_POSIX
    /* macOS and Linux: this thread (the process's main thread) made the SDL window in display_init and has to run its events
     * while it waits for the game, or the window never answers (issue #8: "Not Responding", no input, close or F11). */
    DWORD display_wait_main(HANDLE t, DWORD ms);   /* display_sdl.inc */
#define BOOT_WAIT_GAME display_wait_main
#else
#define BOOT_WAIT_GAME WaitForSingleObject         /* Windows: display.c runs the window on a thread of its own */
#endif
    DWORD wr = BOOT_WAIT_GAME(t, seconds > 0 ? (DWORD)seconds * 1000 : INFINITE);

    {   unsigned nvn_gl_held_ms(void);                   /* nvn_gl.c: time the presents were held for shader preparation is not run time */
        for (unsigned done = 0, h; wr == WAIT_TIMEOUT && (h = nvn_gl_held_ms()) > done + 50; done = h) wr = BOOT_WAIT_GAME(t, h - done);
    }
    if (wr == WAIT_TIMEOUT) {
        printf("\nstill running after %d s with %d guest thread(s) started: stopping here.\n", seconds, guest_thread_count());
        trace_printf("=== stopped by the time limit after %d s\n", seconds);
        main_stack_report();
        if (g_main_ctx) {
            printf("main thread: last function f_%llx  lr=%llx  %s%s (from %llx)\n", (unsigned long long)g_main_ctx->fn,
                   (unsigned long long)g_main_ctx->x[30], g_main_ctx->in_import ? "in " : "",
                   g_main_ctx->in_import ? g_main_ctx->in_import : "guest code", (unsigned long long)g_main_ctx->import_from);
            for (int i = 19; i < 29; i++) printf("  x%d %016llx%s", i, (unsigned long long)g_main_ctx->x[i], i % 3 == 0 ? "\n" : "");
            printf("\n");
            /* where is the main host thread really? sample its instruction pointer and unwind */
            for (int s = 0; s < 3; s++) {
                Sleep(50);
#ifdef PLAT_POSIX
                uintptr_t fr[200];
                int nf = sample_main_thread(fr, 200);
                printf("  host pc sample %d: pc=%p -> f_%llx |", s, nf ? (void *)fr[0] : NULL, (unsigned long long)(nf ? guest_function_of(fr[0]) : 0));
                uint64_t lastp = 0;
                for (int depth = 0, shown = 0; depth < nf && shown < 12; depth++) {
                    uint64_t g = guest_function_of(fr[depth]);
                    if (g && g != lastp) { printf(" f_%llx", (unsigned long long)g); shown++; lastp = g; }
                    else if (!g && depth == 0) printf(" [host %p]", (void *)fr[0]);
                }
                printf("\n");
                continue;
#else
                CONTEXT ctx;
                memset(&ctx, 0, sizeof ctx);
                ctx.ContextFlags = CONTEXT_FULL;
                SuspendThread(t);
                GetThreadContext(t, &ctx);
                printf("  host rip sample %d: rip=%p -> f_%llx |", s, (void *)ctx.Rip, (unsigned long long)guest_function_of(ctx.Rip));
                uint64_t last = 0;
                for (int depth = 0, shown = 0; depth < 200 && shown < 12; depth++) {
                    uint64_t g = guest_function_of(ctx.Rip);
                    if (g && g != last) { printf(" f_%llx", (unsigned long long)g); shown++; last = g; }
                    else if (!g && depth == 0) printf(" [host %p]", (void *)ctx.Rip);
                    DWORD64 base;
                    RUNTIME_FUNCTION *rf = RtlLookupFunctionEntry(ctx.Rip, &base, NULL);
                    if (!rf) break;
                    void *hd; DWORD64 est;
                    RtlVirtualUnwind(UNW_FLAG_NHANDLER, base, ctx.Rip, rf, &ctx, &hd, &est, NULL);
                    if (!ctx.Rip) break;
                }
                printf("\n");
                ResumeThread(t);
#endif
            }
            for (int s = 0; s < 8; s++) {            /* is it moving? sample a few times */
                Sleep(37);
                printf("  sample %d: f_%llx lr=%llx x0=%llx x1=%llx x8=%llx x9=%llx x11=%llx x12=%llx\n", s,
                       (unsigned long long)g_main_ctx->fn, (unsigned long long)g_main_ctx->x[30], (unsigned long long)g_main_ctx->x[0],
                       (unsigned long long)g_main_ctx->x[1], (unsigned long long)g_main_ctx->x[8], (unsigned long long)g_main_ctx->x[9],
                       (unsigned long long)g_main_ctx->x[11], (unsigned long long)g_main_ctx->x[12]);
            }
        }
        dump_guest_threads(stdout);
        icall_dump(stdout, (uint64_t)(uintptr_t)g_main_ctx);
        if (getenv("STRIKERS_CHAIN")) {
            /* STRIKERS_CHAIN=<fn>:<off>,<off>,...[;<fn>:...] (hex): start from x0 of the first recorded indirect call to fn
             * (needs STRIKERS_ICALLS), follow pointers at the given offsets, print 0x40 bytes at every step */
            char buf[1024];
            snprintf(buf, sizeof buf, "%s", getenv("STRIKERS_CHAIN"));
            for (char *spec = strtok(buf, ";"); spec; spec = strtok(NULL, ";")) {
                char *colon = strchr(spec, ':');
                uint64_t p = icall_first_x0(strtoull(spec, NULL, 16));
                printf("[chain] %s: x0=%llx\n", spec, (unsigned long long)p);
                for (char *o = colon ? colon + 1 : NULL; p; o = o ? strchr(o, ',') : NULL) {
                    MEMORY_BASIC_INFORMATION mi;
                    if (!VirtualQuery((void *)(uintptr_t)p, &mi, sizeof mi) || mi.State != MEM_COMMIT) { printf("[chain]   %llx not mapped\n", (unsigned long long)p); break; }
                    printf("[chain]   %llx:", (unsigned long long)p);
                    for (int w = 0; w < 0x130; w += 8) printf("%s%016llx", w % 0x40 ? " " : "\n[chain]     ", (unsigned long long)rd64(p + w));
                    printf("\n");
                    if (!o) break;
                    if (*o == ',') o++;
                    uint64_t off = strtoull(o, NULL, 16);
                    p = rd64(p + off);
                    printf("[chain]   [+%llx] = %llx\n", (unsigned long long)off, (unsigned long long)p);
                }
            }
        }
        report_and_exit(0);
    }
    return 0;
}
