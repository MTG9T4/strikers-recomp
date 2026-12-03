/* SPDX-License-Identifier: GPL-3.0-or-later
 * What a bug report needs, in one place.
 *
 *  - system_summary_print(): the first line of every log: version, CPU level, Windows build, processor, memory and the
 *    game folder, so a log sent alone says which copy on which PC it came from.
 *  - F9 (display.c) -> bug_report_request(): the next presented frame is read back (nvn_vk_draw.c, as the Capture
 *    button's picture) and handed to bug_report_frame(); a worker thread then writes userdata\reports\report-<time>.zip
 *    with screenshot.jpg (at most 1920 wide), system.txt, the log so far, the run before, strikers.ini (invite code
 *    removed), controllers.ini and the newest crash report. With no frame within two seconds (another renderer, or the
 *    game not drawing) the report is written without the picture. The PC overlay shows where it went.
 *  - F1 > Report -> bug_report_submit(): the same report with the player's description, sent to the developer's report
 *    service (report_send.c) once it is written. Only then is anything sent; F9 alone never sends.
 * Every text file of a report has the Windows account and PC name taken out of it (report_redact_file), and strikers.ini
 * its private values (report_copy_settings). */
#define COBJMACROS
#include "plat.h"
#ifdef _WIN32
#include <wincodec.h>
#include <intrin.h>
#endif
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "report_send.h"
#ifdef _WIN32
#pragma comment(lib, "windowscodecs.lib")
#pragma comment(lib, "ole32.lib")
#pragma comment(lib, "oleaut32.lib")
#define SEP "\\"
#else
/* macOS and Linux: the screenshot is a PNG and the zip is written here, both with the system's zlib (-lz; Windows uses
 * WIC and its own tar.exe); processor and OS names come from sysctl / /proc and /etc/os-release. */
#include <sys/utsname.h>
#include <time.h>
#include <zlib.h>
#ifdef PLAT_MACOS
#include <sys/sysctl.h>
#endif
#define SEP "/"
#endif

extern const char *fs_user_root(void);

static void own_folder(char *out, size_t n) {
    DWORD got = GetModuleFileNameA(NULL, out, (DWORD)n);
    if (!got || got >= n) { snprintf(out, n, "."); return; }
    char *slash = strrchr(out, SEP[0]); if (slash) *slash = 0;
}

static void read_small(const char *path, char *out, size_t n) {
    out[0] = 0;
    FILE *f = fopen(path, "rb"); if (!f) return;
    size_t got = fread(out, 1, n - 1, f); fclose(f); out[got] = 0;
    while (got && (out[got - 1] == '\n' || out[got - 1] == '\r' || out[got - 1] == ' ')) out[--got] = 0;
}

static void release_version(char *out, size_t n) {
    char path[MAX_PATH]; own_folder(path, sizeof path);
    strncat(path, SEP "release-manifest.json", sizeof path - strlen(path) - 1);
    snprintf(out, n, "(no release list)");
    FILE *f = fopen(path, "rb"); if (!f) return;
    static char buf[1 << 20]; size_t got = fread(buf, 1, sizeof buf - 1, f); fclose(f); buf[got] = 0;
    const char *k = strstr(buf, "\"version\""); if (!k) return;
    k = strchr(k + 9, '"'); if (!k) return;
    const char *e = strchr(k + 1, '"'); if (!e || e - k > 24) return;
    snprintf(out, n, "%.*s", (int)(e - k - 1), k + 1);
}

#ifdef _WIN32
static void cpu_name(char *out, size_t n) {
    int r[12] = {0};
    __cpuid(r, 0x80000000);
    if ((unsigned)r[0] < 0x80000004u) { snprintf(out, n, "(unknown processor)"); return; }
    __cpuid(r, 0x80000002); __cpuid(r + 4, 0x80000003); __cpuid(r + 8, 0x80000004);
    char s[49]; memcpy(s, r, 48); s[48] = 0;
    char *p = s; while (*p == ' ') p++;
    snprintf(out, n, "%s", p);
}

static void windows_build(char *out, size_t n) {
    typedef LONG (WINAPI *RtlGetVersionFn)(OSVERSIONINFOW *);
    OSVERSIONINFOW v; memset(&v, 0, sizeof v); v.dwOSVersionInfoSize = sizeof v;
    RtlGetVersionFn get = (RtlGetVersionFn)(void *)GetProcAddress(GetModuleHandleA("ntdll.dll"), "RtlGetVersion");
    if (!get || get(&v)) { snprintf(out, n, "Windows (unknown build)"); return; }
    snprintf(out, n, "Windows %s build %lu", v.dwBuildNumber >= 22000 ? "11" : "10", (unsigned long)v.dwBuildNumber);
}
#define os_name windows_build
static unsigned logical_processors(void) { return (unsigned)GetActiveProcessorCount(ALL_PROCESSOR_GROUPS); }
#else
static void cpu_name(char *out, size_t n) {
    snprintf(out, n, "(unknown processor)");
#ifdef PLAT_MACOS
    char b[128]; size_t len = sizeof b;
    if (!sysctlbyname("machdep.cpu.brand_string", b, &len, NULL, 0) && len > 1) { b[sizeof b - 1] = 0; snprintf(out, n, "%s", b); }
#else
    /* x86: "model name"; arm64 kernels often have none: "Hardware" / "Model", else the implementer and part numbers */
    FILE *f = fopen("/proc/cpuinfo", "r");
    char line[256], impl[32] = "", part[32] = "";
    int found = 0;
    if (!f) return;
    while (!found && fgets(line, sizeof line, f)) {
        char *colon = strchr(line, ':'); if (!colon) continue;
        char *v = colon + 1; while (*v == ' ' || *v == '\t') v++;
        v[strcspn(v, "\r\n")] = 0;
        if (!strncmp(line, "model name", 10) || !strncmp(line, "Hardware", 8) || !strncmp(line, "Model", 5)) { if (*v) { snprintf(out, n, "%s", v); found = 1; } }
        else if (!strncmp(line, "CPU implementer", 15) && !impl[0]) snprintf(impl, sizeof impl, "%s", v);
        else if (!strncmp(line, "CPU part", 8) && !part[0]) snprintf(part, sizeof part, "%s", v);
    }
    fclose(f);
    if (!found && impl[0]) snprintf(out, n, "ARM processor (implementer %s part %s)", impl, part);
#endif
}
static void os_name(char *out, size_t n) {
    struct utsname u;
    int have_u = !uname(&u);
#ifdef PLAT_MACOS
    char ver[32] = "", build[32] = ""; size_t a = sizeof ver, b = sizeof build;
    sysctlbyname("kern.osproductversion", ver, &a, NULL, 0); sysctlbyname("kern.osversion", build, &b, NULL, 0);
    ver[sizeof ver - 1] = build[sizeof build - 1] = 0;
    snprintf(out, n, "macOS %s build %s%s%s", ver[0] ? ver : "(unknown)", build[0] ? build : "?", have_u ? " " : "", have_u ? u.machine : "");
#else
    char pretty[96] = "Linux";
    FILE *f = fopen("/etc/os-release", "r");
    if (f) {
        char line[256];
        while (fgets(line, sizeof line, f)) if (!strncmp(line, "PRETTY_NAME=", 12)) {
            char *v = line + 12; v[strcspn(v, "\r\n")] = 0;
            size_t l = strlen(v); if (l >= 2 && v[0] == '"' && v[l - 1] == '"') { v[l - 1] = 0; v++; }
            snprintf(pretty, sizeof pretty, "%s", v); break;
        }
        fclose(f);
    }
    snprintf(out, n, "%s, kernel %s %s", pretty, have_u ? u.release : "?", have_u ? u.machine : "");
#endif
}
static unsigned logical_processors(void) { long c = sysconf(_SC_NPROCESSORS_ONLN); return c > 0 ? (unsigned)c : 1; }
#endif

void system_summary(char *out, size_t n) {
    char version[32], level[32], cpu[64], win[96], folder[MAX_PATH], path[MAX_PATH];
    release_version(version, sizeof version);
    own_folder(folder, sizeof folder);
    snprintf(path, sizeof path, "%s" SEP "build" SEP "cpu-level.txt", folder);
    read_small(path, level, sizeof level);
    cpu_name(cpu, sizeof cpu);
    os_name(win, sizeof win);
    MEMORYSTATUSEX m; m.dwLength = sizeof m; GlobalMemoryStatusEx(&m);
    snprintf(out, n, "Strikers Recomp %s | game code for %s | %s | %s, %lu logical processors | %.0f GB memory | folder %s",
             version, level[0] ? level : "(no cpu-level.txt)", win, cpu, (unsigned long)logical_processors(),
             (double)m.ullTotalPhys / (1024.0 * 1024 * 1024), folder);
}

void system_summary_print(void) {
    char s[700]; system_summary(s, sizeof s);
    printf("system: %s\n", s);
}

/* ---- F9 ---- */
static volatile LONG g_state;            /* 0 idle, 1 waiting for a frame, 2 writing */
static HANDLE g_frame_ready;
static unsigned char *g_px; static int g_w, g_h;
static CRITICAL_SECTION g_msg_lock; static volatile LONG g_msg_init;
static char g_message[400]; static ULONGLONG g_message_at;

static void set_message(const char *fmt, const char *arg) {
    if (InterlockedCompareExchange(&g_msg_init, 1, 0) == 0) { InitializeCriticalSection(&g_msg_lock); g_msg_init = 2; }
    while (g_msg_init != 2) Sleep(0);
    EnterCriticalSection(&g_msg_lock);
    snprintf(g_message, sizeof g_message, fmt, arg);
    g_message_at = GetTickCount64();
    LeaveCriticalSection(&g_msg_lock);
}

/* The overlay's toast: the text for 12 seconds after a report, else 0. */
int bug_report_message(char *out, size_t n) {
    if (g_msg_init != 2) return 0;
    EnterCriticalSection(&g_msg_lock);
    int on = g_message[0] && GetTickCount64() - g_message_at < 12000;
    if (on) snprintf(out, n, "%s", g_message);
    LeaveCriticalSection(&g_msg_lock);
    return on;
}

static int bug_report_waiting(void) { return g_state == 1; }
int bug_report_wants_frame(void) { return bug_report_waiting(); }

/* From the presenting thread: rgba, opaque, w x h. Copied; the caller keeps its buffer. */
void bug_report_frame(const unsigned char *rgba, int w, int h) {
    if (g_state != 1 || g_px) return;
    unsigned char *copy = malloc((size_t)w * h * 4);
    if (!copy) return;
    memcpy(copy, rgba, (size_t)w * h * 4);
    g_w = w; g_h = h; g_px = copy;
    SetEvent(g_frame_ready);
}

#ifdef _WIN32
#define SHOT_NAME "screenshot.jpg"
static int write_jpeg(const char *path, const unsigned char *rgba, int w, int h) {
    int ow = w, oh = h;
    if (ow > 1920) { oh = (int)((long long)h * 1920 / w); ow = 1920; }
    /* box-filtered down to ow x oh, as BGR for WIC */
    unsigned char *bgr = malloc((size_t)ow * oh * 3);
    if (!bgr) return 0;
    for (int y = 0; y < oh; y++)
        for (int x = 0; x < ow; x++) {
            int x0 = (int)((long long)x * w / ow), x1 = (int)((long long)(x + 1) * w / ow), y0 = (int)((long long)y * h / oh), y1 = (int)((long long)(y + 1) * h / oh);
            if (x1 <= x0) x1 = x0 + 1; if (y1 <= y0) y1 = y0 + 1;
            unsigned r = 0, g = 0, b = 0, c = 0;
            for (int yy = y0; yy < y1; yy++) for (int xx = x0; xx < x1; xx++) { const unsigned char *s = rgba + ((size_t)yy * w + xx) * 4; r += s[0]; g += s[1]; b += s[2]; c++; }
            unsigned char *d = bgr + ((size_t)y * ow + x) * 3; d[0] = (unsigned char)(b / c); d[1] = (unsigned char)(g / c); d[2] = (unsigned char)(r / c);
        }
    wchar_t wpath[MAX_PATH]; MultiByteToWideChar(CP_UTF8, 0, path, -1, wpath, MAX_PATH);
    HRESULT co = CoInitializeEx(NULL, COINIT_MULTITHREADED);
    IWICImagingFactory *f = NULL; IWICStream *s = NULL; IWICBitmapEncoder *e = NULL; IWICBitmapFrameEncode *fr = NULL; IPropertyBag2 *props = NULL;
    int ok = 0;
    if (SUCCEEDED(CoCreateInstance(&CLSID_WICImagingFactory, NULL, CLSCTX_INPROC_SERVER, &IID_IWICImagingFactory, (void **)&f)) &&
        SUCCEEDED(IWICImagingFactory_CreateStream(f, &s)) && SUCCEEDED(IWICStream_InitializeFromFilename(s, wpath, GENERIC_WRITE)) &&
        SUCCEEDED(IWICImagingFactory_CreateEncoder(f, &GUID_ContainerFormatJpeg, NULL, &e)) &&
        SUCCEEDED(IWICBitmapEncoder_Initialize(e, (IStream *)s, WICBitmapEncoderNoCache)) &&
        SUCCEEDED(IWICBitmapEncoder_CreateNewFrame(e, &fr, &props))) {
        PROPBAG2 opt; memset(&opt, 0, sizeof opt); opt.pstrName = L"ImageQuality";
        VARIANT v; VariantInit(&v); v.vt = VT_R4; v.fltVal = 0.88f;
        IPropertyBag2_Write(props, 1, &opt, &v);
        WICPixelFormatGUID fmt = GUID_WICPixelFormat24bppBGR;
        ok = SUCCEEDED(IWICBitmapFrameEncode_Initialize(fr, props)) && SUCCEEDED(IWICBitmapFrameEncode_SetSize(fr, ow, oh)) &&
             SUCCEEDED(IWICBitmapFrameEncode_SetPixelFormat(fr, &fmt)) && IsEqualGUID(&fmt, &GUID_WICPixelFormat24bppBGR) &&
             SUCCEEDED(IWICBitmapFrameEncode_WritePixels(fr, oh, ow * 3, ow * 3 * oh, bgr)) &&
             SUCCEEDED(IWICBitmapFrameEncode_Commit(fr)) && SUCCEEDED(IWICBitmapEncoder_Commit(e));
    }
    if (props) IPropertyBag2_Release(props); if (fr) IWICBitmapFrameEncode_Release(fr); if (e) IWICBitmapEncoder_Release(e);
    if (s) IWICStream_Release(s); if (f) IWICImagingFactory_Release(f);
    if (SUCCEEDED(co)) CoUninitialize();
    free(bgr);
    return ok;
}
#else
/* PNG (8-bit RGB, zlib), box-filtered to at most 1920 wide like the JPEG on Windows. Each row takes the filter
 * (none, sub, up, paeth) with the smallest sum of magnitudes, the usual heuristic: a game frame packs to 1-3 MB. */
#define SHOT_NAME "screenshot.png"
static void be32(unsigned char *p, uint32_t v) { p[0] = (unsigned char)(v >> 24); p[1] = (unsigned char)(v >> 16); p[2] = (unsigned char)(v >> 8); p[3] = (unsigned char)v; }
static int png_chunk(FILE *f, const char *type, const unsigned char *data, uint32_t n) {
    unsigned char h[8]; be32(h, n); memcpy(h + 4, type, 4);
    uLong crc = crc32(0, (const Bytef *)type, 4);
    if (n) crc = crc32(crc, data, n);
    unsigned char c[4]; be32(c, (uint32_t)crc);
    return fwrite(h, 1, 8, f) == 8 && (!n || fwrite(data, 1, n, f) == n) && fwrite(c, 1, 4, f) == 4;
}
static int write_jpeg(const char *path, const unsigned char *rgba, int w, int h) {
    int ow = w, oh = h;
    if (ow > 1920) { oh = (int)((long long)h * 1920 / w); ow = 1920; }
    size_t stride = (size_t)ow * 3;
    unsigned char *rgb = malloc(stride * oh), *raw = malloc((stride + 1) * oh), *cand = malloc(stride * 4);
    int ok = 0;
    if (!rgb || !raw || !cand) goto done;
    for (int y = 0; y < oh; y++)
        for (int x = 0; x < ow; x++) {
            int x0 = (int)((long long)x * w / ow), x1 = (int)((long long)(x + 1) * w / ow), y0 = (int)((long long)y * h / oh), y1 = (int)((long long)(y + 1) * h / oh);
            if (x1 <= x0) x1 = x0 + 1; if (y1 <= y0) y1 = y0 + 1;
            unsigned r = 0, g = 0, b = 0, c = 0;
            for (int yy = y0; yy < y1; yy++) for (int xx = x0; xx < x1; xx++) { const unsigned char *s = rgba + ((size_t)yy * w + xx) * 4; r += s[0]; g += s[1]; b += s[2]; c++; }
            unsigned char *d = rgb + (size_t)y * stride + (size_t)x * 3; d[0] = (unsigned char)(r / c); d[1] = (unsigned char)(g / c); d[2] = (unsigned char)(b / c);
        }
    for (int y = 0; y < oh; y++) {
        const unsigned char *row = rgb + (size_t)y * stride, *up = y ? row - stride : NULL;
        unsigned long best_sum = ~0ul; int best = 0;
        for (int ft = 0; ft < 4; ft++) {
            unsigned char *o = cand + (size_t)ft * stride; unsigned long sum = 0;
            for (size_t i = 0; i < stride; i++) {
                int a = i >= 3 ? row[i - 3] : 0, b = up ? up[i] : 0, c = i >= 3 && up ? up[i - 3] : 0, pr;
                if (ft == 0) pr = 0; else if (ft == 1) pr = a; else if (ft == 2) pr = b;
                else { int pp = a + b - c, pa = abs(pp - a), pb = abs(pp - b), pc = abs(pp - c); pr = pa <= pb && pa <= pc ? a : pb <= pc ? b : c; }
                o[i] = (unsigned char)(row[i] - pr); sum += o[i] < 128 ? o[i] : 256 - o[i];
            }
            if (sum < best_sum) { best_sum = sum; best = ft; }
        }
        raw[(size_t)y * (stride + 1)] = (unsigned char)(best == 3 ? 4 : best);   /* PNG filter numbers: 0 none, 1 sub, 2 up, 4 paeth */
        memcpy(raw + (size_t)y * (stride + 1) + 1, cand + (size_t)best * stride, stride);
    }
    {
        uLongf zn = compressBound((uLong)((stride + 1) * oh));
        unsigned char *z = malloc(zn);
        FILE *f = z ? fopen(path, "wb") : NULL;
        if (f && compress2(z, &zn, raw, (uLong)((stride + 1) * oh), 6) == Z_OK) {
            unsigned char ihdr[13]; be32(ihdr, (uint32_t)ow); be32(ihdr + 4, (uint32_t)oh);
            ihdr[8] = 8; ihdr[9] = 2; ihdr[10] = ihdr[11] = ihdr[12] = 0;     /* 8 bits, RGB, deflate, adaptive filters, no interlace */
            ok = fwrite("\x89PNG\r\n\x1a\n", 1, 8, f) == 8 && png_chunk(f, "IHDR", ihdr, 13) && png_chunk(f, "IDAT", z, (uint32_t)zn) && png_chunk(f, "IEND", NULL, 0);
        }
        if (f && fclose(f)) ok = 0;
        if (f && !ok) remove(path);
        free(z);
    }
done:
    free(rgb); free(raw); free(cand);
    return ok;
}
#endif

/* A copy that the game may still be writing to (the log): read with every share mode, written whole. */
static int copy_shared(const char *from, const char *to) {
#ifndef _WIN32
    FILE *in = fopen(from, "rb");               /* POSIX has no share modes: a file being written is readable as it is */
    if (!in) return 0;
    FILE *out = fopen(to, "wb");
    if (!out) { fclose(in); return 0; }
    static char pbuf[1 << 16]; size_t pg; int pok = 1;
    while ((pg = fread(pbuf, 1, sizeof pbuf, in)) > 0) if (fwrite(pbuf, 1, pg, out) != pg) { pok = 0; break; }
    if (ferror(in)) pok = 0;
    fclose(in); if (fclose(out)) pok = 0;
    return pok;
#else
    HANDLE in = CreateFileA(from, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL, OPEN_EXISTING, 0, NULL);
    if (in == INVALID_HANDLE_VALUE) return 0;
    HANDLE out = CreateFileA(to, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, 0, NULL);
    if (out == INVALID_HANDLE_VALUE) { CloseHandle(in); return 0; }
    static char buf[1 << 16]; DWORD got, put; int ok = 1;
    while (ReadFile(in, buf, sizeof buf, &got, NULL) && got) if (!WriteFile(out, buf, got, &put, NULL) || put != got) { ok = 0; break; }
    CloseHandle(in); CloseHandle(out);
    return ok;
#endif
}

/* The newest file matching pattern in dir; its age in hours (or -1 with none). */
static double newest(const char *dir, const char *pattern, char *out, size_t n) {
#ifndef _WIN32
    DIR *d = opendir(dir);
    time_t best = 0;
    out[0] = 0;
    if (!d) return -1;
    for (struct dirent *e; (e = readdir(d));) {
        char full[MAX_PATH]; struct stat st;
        if (fnmatch(pattern, e->d_name, FNM_CASEFOLD)) continue;
        snprintf(full, sizeof full, "%s/%s", dir, e->d_name);
        if (stat(full, &st) || S_ISDIR(st.st_mode)) continue;
        if (!out[0] || st.st_mtime > best) { best = st.st_mtime; snprintf(out, n, "%s", full); }
    }
    closedir(d);
    if (!out[0]) return -1;
    time_t now = time(NULL);
    return now > best ? (double)(now - best) / 3600.0 : 0;
#else
    char find[MAX_PATH]; WIN32_FIND_DATAA d; FILETIME best = {0, 0};
    out[0] = 0;
    snprintf(find, sizeof find, "%s\\%s", dir, pattern);
    HANDLE h = FindFirstFileA(find, &d); if (h == INVALID_HANDLE_VALUE) return -1;
    do {
        if (d.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
        if (CompareFileTime(&d.ftLastWriteTime, &best) > 0) { best = d.ftLastWriteTime; snprintf(out, n, "%s\\%s", dir, d.cFileName); }
    } while (FindNextFileA(h, &d));
    FindClose(h);
    if (!out[0]) return -1;
    FILETIME now; GetSystemTimeAsFileTime(&now);
    ULARGE_INTEGER a, b; a.LowPart = now.dwLowDateTime; a.HighPart = now.dwHighDateTime; b.LowPart = best.dwLowDateTime; b.HighPart = best.dwHighDateTime;
    return a.QuadPart > b.QuadPart ? (double)(a.QuadPart - b.QuadPart) / 36e9 : 0;
#endif
}

/* strikers.ini: the file the launcher names, else the one beside the game. */
static void settings_path(char *out, size_t n) {
    const char *p = getenv("STRIKERS_PC_CONFIG");
    if (p && *p) { snprintf(out, n, "%s", p); return; }
    own_folder(out, n); strncat(out, SEP "strikers.ini", n - strlen(out) - 1);
}

/* What the next report does (set before its worker starts; one report at a time). */
static struct { int send, screenshot, crash; char kind[8], description[1001]; } g_job;
static volatile LONG g_send_state;       /* 0 none yet, 1 sending, 2 sent, 3 not sent */
static char g_send_message[400];

/* A crash report from the last two days (F1's "Include the last crash report" starts ticked). */
int bug_report_recent_crash(void) {
    char crashes[MAX_PATH], found[MAX_PATH]; snprintf(crashes, sizeof crashes, "%s" SEP "crashes", fs_user_root());
    double age = newest(crashes, "*.txt", found, sizeof found);
    return age >= 0 && age < 48;
}

static void json_escaped(FILE *f, const char *s) {
    for (; *s; s++) {
        if (*s == '"' || *s == '\\') fprintf(f, "\\%c", *s);
        else if (*s == '\n') fputs("\\n", f); else if (*s == '\r') {} else if ((unsigned char)*s < 32) fputc(' ', f);
        else fputc(*s, f);
    }
}

#ifndef _WIN32
/* The report folder as <name>.zip, entries "<name>/<file>" as tar -a writes them on Windows: deflated (raw deflate,
 * zlib), stored when that does not help; UTF-8 names. Every file of a report is at most a few tens of MB. */
static void le16(FILE *f, unsigned v) { fputc((int)(v & 255), f); fputc((int)((v >> 8) & 255), f); }
static void le32(FILE *f, uint32_t v) { le16(f, v & 0xffff); le16(f, v >> 16); }
static int zip_folder(const char *dir, const char *prefix, const char *zip_path) {
    struct { char name[160]; uint32_t crc, csize, usize, offset; unsigned method, time, date; } ent[64];
    int count = 0, ok = 1;
    DIR *d = opendir(dir);
    if (!d) return 0;
    FILE *z = fopen(zip_path, "wb");
    if (!z) { closedir(d); return 0; }
    for (struct dirent *e; ok && count < 64 && (e = readdir(d));) {
        char full[MAX_PATH]; struct stat st;
        snprintf(full, sizeof full, "%s/%s", dir, e->d_name);
        if (e->d_name[0] == '.' || stat(full, &st) || !S_ISREG(st.st_mode)) continue;
        FILE *in = fopen(full, "rb");
        if (!in) continue;
        size_t size = (size_t)st.st_size;
        unsigned char *data = malloc(size ? size : 1);
        size_t got = data ? fread(data, 1, size, in) : 0;
        fclose(in);
        if (!data || got != size) { free(data); ok = 0; break; }
        uLong bound = compressBound((uLong)size) + 64;
        unsigned char *packed = malloc(bound);
        z_stream zs; memset(&zs, 0, sizeof zs);
        size_t psize = 0;
        if (packed && deflateInit2(&zs, 6, Z_DEFLATED, -15, 8, Z_DEFAULT_STRATEGY) == Z_OK) {
            zs.next_in = data; zs.avail_in = (uInt)size; zs.next_out = packed; zs.avail_out = (uInt)bound;
            if (deflate(&zs, Z_FINISH) == Z_STREAM_END) psize = zs.total_out;
            deflateEnd(&zs);
        }
        int deflated = psize && psize < size;
        struct tm lt; localtime_r(&st.st_mtime, &lt);
        snprintf(ent[count].name, sizeof ent[count].name, "%s/%s", prefix, e->d_name);
        ent[count].crc = (uint32_t)crc32(crc32(0, NULL, 0), data, (uInt)size);
        ent[count].usize = (uint32_t)size; ent[count].csize = (uint32_t)(deflated ? psize : size);
        ent[count].method = deflated ? 8 : 0;
        ent[count].time = (unsigned)(lt.tm_hour << 11 | lt.tm_min << 5 | lt.tm_sec / 2);
        ent[count].date = (unsigned)((lt.tm_year > 80 ? lt.tm_year - 80 : 0) << 9 | (lt.tm_mon + 1) << 5 | lt.tm_mday);
        ent[count].offset = (uint32_t)ftell(z);
        le32(z, 0x04034b50u); le16(z, 20); le16(z, 0x0800); le16(z, ent[count].method); le16(z, ent[count].time); le16(z, ent[count].date);
        le32(z, ent[count].crc); le32(z, ent[count].csize); le32(z, ent[count].usize); le16(z, (unsigned)strlen(ent[count].name)); le16(z, 0);
        fwrite(ent[count].name, 1, strlen(ent[count].name), z);
        if (fwrite(deflated ? packed : data, 1, ent[count].csize, z) != ent[count].csize) ok = 0;
        free(packed); free(data);
        count++;
    }
    closedir(d);
    uint32_t cd = (uint32_t)ftell(z);
    for (int i = 0; i < count; i++) {
        le32(z, 0x02014b50u); le16(z, 3u << 8 | 20); le16(z, 20); le16(z, 0x0800); le16(z, ent[i].method); le16(z, ent[i].time); le16(z, ent[i].date);
        le32(z, ent[i].crc); le32(z, ent[i].csize); le32(z, ent[i].usize); le16(z, (unsigned)strlen(ent[i].name)); le16(z, 0); le16(z, 0);
        le16(z, 0); le16(z, 0); le32(z, 0100644u << 16); le32(z, ent[i].offset);
        fwrite(ent[i].name, 1, strlen(ent[i].name), z);
    }
    uint32_t cd_end = (uint32_t)ftell(z);
    le32(z, 0x06054b50u); le16(z, 0); le16(z, 0); le16(z, (unsigned)count); le16(z, (unsigned)count); le32(z, cd_end - cd); le32(z, cd); le16(z, 0);
    if (ferror(z)) ok = 0;
    if (fclose(z)) ok = 0;
    if (!ok || !count) remove(zip_path);
    return ok && count;
}
#endif

static DWORD WINAPI report_worker(void *unused) {
    (void)unused;
    if (g_job.screenshot) WaitForSingleObject(g_frame_ready, 2000);
    InterlockedExchange(&g_state, 2);
    const char *user = fs_user_root();
    char reports[MAX_PATH], dir[MAX_PATH], zip[MAX_PATH], path[MAX_PATH], from[MAX_PATH], ini[MAX_PATH], name[64];
#ifdef _WIN32
    SYSTEMTIME t; GetLocalTime(&t);
#else
    struct { unsigned wYear, wMonth, wDay, wHour, wMinute, wSecond; } t;
    { time_t now = time(NULL); struct tm lt; localtime_r(&now, &lt);
      t.wYear = (unsigned)lt.tm_year + 1900; t.wMonth = (unsigned)lt.tm_mon + 1; t.wDay = (unsigned)lt.tm_mday;
      t.wHour = (unsigned)lt.tm_hour; t.wMinute = (unsigned)lt.tm_min; t.wSecond = (unsigned)lt.tm_sec; }
#endif
    snprintf(name, sizeof name, "report-%04u%02u%02u-%02u%02u%02u", t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute, t.wSecond);
    snprintf(reports, sizeof reports, "%s" SEP "reports", user); CreateDirectoryA(reports, NULL);
    snprintf(dir, sizeof dir, "%s" SEP "%s", reports, name); CreateDirectoryA(dir, NULL);
    settings_path(ini, sizeof ini);
    int picture = 0;
    if (g_px) { if (g_job.screenshot) { snprintf(path, sizeof path, "%s" SEP SHOT_NAME, dir); picture = write_jpeg(path, g_px, g_w, g_h); } free(g_px); g_px = NULL; }
    char summary[700]; system_summary(summary, sizeof summary);
    snprintf(path, sizeof path, "%s" SEP "system.txt", dir);
    FILE *f = fopen(path, "wb");
    if (f) {
        fprintf(f, "%s\r\nReport made %04u-%02u-%02u %02u:%02u:%02u with %s%s.\r\n", summary, t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute, t.wSecond,
                g_job.send ? "F1 > Report" : "F9", picture ? "" : g_job.screenshot ? " (no screenshot: the game was not drawing)" : " (no screenshot)");
        fclose(f);
    }
    snprintf(path, sizeof path, "%s" SEP "report.json", dir);
    if ((f = fopen(path, "wb"))) {
        fprintf(f, "{\"kind\":\"%s\",\"made\":\"%04u-%02u-%02uT%02u:%02u:%02u\",\"description\":\"", g_job.kind, t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute, t.wSecond);
        json_escaped(f, g_job.description); fputs("\"}\r\n", f); fclose(f);
    }
    static const char *const texts[] = {"last-game.log", "previous-game.log", "controllers.ini"};
    for (int i = 0; i < 3; i++) {
        snprintf(from, sizeof from, "%s" SEP "%s", user, texts[i]); snprintf(path, sizeof path, "%s" SEP "%s", dir, texts[i]);
        if (copy_shared(from, path)) report_redact_file(path, 16u << 20);
    }
#ifndef _WIN32
    snprintf(from, sizeof from, "%s/strikers_controllers.ini", user);
    snprintf(path, sizeof path, "%s/controllers.ini", dir);
    if (copy_shared(from, path)) report_redact_file(path, 16u << 20);
#endif
    snprintf(path, sizeof path, "%s" SEP "strikers.ini", dir);
    if (report_copy_settings(ini, path)) report_redact_file(path, 0);
    snprintf(path, sizeof path, "%s" SEP "system.txt", dir); report_redact_file(path, 0);
    if (g_job.crash) {    /* the newest crash: its .txt (redacted) and the .dmp of the same name */
        char crashes[MAX_PATH]; snprintf(crashes, sizeof crashes, "%s" SEP "crashes", user);
        if (newest(crashes, "*.txt", from, sizeof from) >= 0) {
            const char *leaf = strrchr(from, SEP[0]); leaf = leaf ? leaf + 1 : "crash.txt";
            snprintf(path, sizeof path, "%s" SEP "%s", dir, leaf);
            if (copy_shared(from, path)) report_redact_file(path, 0);
            size_t fl = strlen(from), pl = strlen(path);
            if (fl > 4 && pl > 4) { memcpy(from + fl - 4, ".dmp", 4); memcpy(path + pl - 4, ".dmp", 4); copy_shared(from, path); }
        }
    }
    ReportInfo info; memset(&info, 0, sizeof info);
    snprintf(path, sizeof path, "%s" SEP "last-game.log", dir); report_info_from_log(path, &info);
    snprintf(info.kind, sizeof info.kind, "%s", g_job.kind); snprintf(info.description, sizeof info.description, "%s", g_job.description);
    /* one file to send: Windows' own tar writes zip archives (-a picks the format from the name) */
    snprintf(zip, sizeof zip, "%s" SEP "%s.zip", reports, name);
#ifdef _WIN32
    char tar[MAX_PATH], cmd[3 * MAX_PATH];
    GetSystemDirectoryA(tar, sizeof tar); strncat(tar, "\\tar.exe", sizeof tar - strlen(tar) - 1);
    snprintf(cmd, sizeof cmd, "\"%s\" -a -c -f \"%s.zip\" \"%s\"", tar, name, name);
    STARTUPINFOA si; PROCESS_INFORMATION p; memset(&si, 0, sizeof si); si.cb = sizeof si;
    DWORD code = 1;
    if (CreateProcessA(tar, cmd, NULL, NULL, FALSE, CREATE_NO_WINDOW, NULL, reports, &si, &p)) {
        WaitForSingleObject(p.hProcess, 60000); GetExitCodeProcess(p.hProcess, &code); CloseHandle(p.hThread); CloseHandle(p.hProcess);
    }
#else
    DWORD code = zip_folder(dir, name, zip) ? 0 : 1;
#endif
    char shown[160];
    int zipped = code == 0 && GetFileAttributesA(zip) != INVALID_FILE_ATTRIBUTES;
    if (zipped) {
        WIN32_FIND_DATAA d; char find[MAX_PATH]; snprintf(find, sizeof find, "%s" SEP "*", dir);
        HANDLE h = FindFirstFileA(find, &d);
        if (h != INVALID_HANDLE_VALUE) { do { if (!(d.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) { snprintf(path, sizeof path, "%s" SEP "%s", dir, d.cFileName); DeleteFileA(path); } } while (FindNextFileA(h, &d)); FindClose(h); }
        RemoveDirectoryA(dir);
        printf("bug-report: %s (screenshot %s)\n", zip, picture ? "yes" : "no");
        snprintf(shown, sizeof shown, "userdata" SEP "reports" SEP "%s.zip", name);
    } else {
        printf("bug-report: %s (folder; zip failed, exit %lu)\n", dir, (unsigned long)code);
        snprintf(shown, sizeof shown, "userdata" SEP "reports" SEP "%s", name);
    }
    if (!g_job.send) {
        set_message("Bug report saved in the game folder: %s. It stays on your PC; F1 > Report sends one to the developer.", shown);
    } else {
        char url[512], id[32], why[300], text[400];
        report_url(ini, url, sizeof url);
        int ok = zipped && report_send(url, zip, &info, id, sizeof id, why, sizeof why);
        if (!zipped) snprintf(why, sizeof why, "The report could not be packed into one file.");
        if (ok) snprintf(text, sizeof text, "Sent. Report ID %s. Mention it if you post about the problem on RecompLauncher or GitHub. A copy stays in %s.", id, shown);
        else snprintf(text, sizeof text, "Not sent: %s The report was saved as %s; press Send again later, or attach that file to a report.", why, shown);
        printf("bug-report: send %s %s\n", ok ? "OK" : "FAILED", ok ? id : why);
        snprintf(g_send_message, sizeof g_send_message, "%s", text);
        InterlockedExchange(&g_send_state, ok ? 2 : 3);
        set_message("%s", text);
    }
    InterlockedExchange(&g_state, 0);
    return 0;
}

static void start_report(const char *kind, int send, int screenshot, int crash, const char *description) {
    if (InterlockedCompareExchange(&g_state, 1, 0) != 0) return;     /* one at a time */
    g_job.send = send; g_job.screenshot = screenshot; g_job.crash = crash;
    snprintf(g_job.kind, sizeof g_job.kind, "%s", kind);
    snprintf(g_job.description, sizeof g_job.description, "%s", description ? description : "");
    if (!g_frame_ready) g_frame_ready = CreateEventA(NULL, FALSE, FALSE, NULL);
    ResetEvent(g_frame_ready);
    if (send) InterlockedExchange(&g_send_state, 1);
    set_message(send ? "Sending a report to the developer%s" : "Saving a bug report%s", "...");
    printf("bug-report: requested (%s)\n", kind);
    if (!screenshot) InterlockedExchange(&g_state, 2);
    HANDLE h = CreateThread(NULL, 0, report_worker, NULL, 0, NULL);
    if (h) CloseHandle(h);
    else {
        InterlockedExchange(&g_state, 0);
        if (send) { snprintf(g_send_message, sizeof g_send_message, "Not sent: the report could not start."); InterlockedExchange(&g_send_state, 3); }
    }
}

/* F9: saved on this PC only, with a screenshot and the newest crash report. */
void bug_report_request(void) { start_report("f9", 0, 1, 1, NULL); }

/* F1 > Report > Send report: written like F9's, then sent. Returns 0 while another report is being made. */
int bug_report_submit(const char *description, int screenshot, int crash) {
    if (g_state != 0) return 0;
    start_report("menu", 1, screenshot, crash, description);
    return 1;
}

/* For F1's Report tab: 0 nothing sent yet, 1 sending, 2 sent, 3 not sent; the last result in plain words. */
int bug_report_send_state(char *out, size_t n) {
    int s = (int)g_send_state;
    if (out && n) snprintf(out, n, "%s", s == 1 ? "Sending..." : g_send_message);
    return s;
}

/* report_url for F1: whether this copy can send at all (report_url = off, or no service built in). */
int bug_report_can_send(void) {
    char ini[MAX_PATH], url[512]; settings_path(ini, sizeof ini); report_url(ini, url, sizeof url);
    return url[0] != 0;
}
