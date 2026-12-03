/* SPDX-License-Identifier: GPL-3.0-or-later
 * Upstream: smo-recomp/runtime/services/nnpl.c (0414341471307605b8cb5d0c1a9928db5fe84e07).
 * Adapted for Strikers; see docs/phase2-runtime.md. */
/* nn::pl: the console's shared fonts, read from plain TrueType / OpenType files on the PC.
 *
 * The game draws with them in one place met so far: the map screen's legend and travel-guide pages (the Standard font;
 * 189 glyphs, 61 characters, when the map first opens; the other types draw nothing in English). For each type, in
 * this order:
 *   1. the console's own font, from your dump: %STRIKERS_FONTS% or ..\sysdata\fonts (setup's import step puts it there);
 *   2. a free font you put in the repository's deps\fonts (Noto Sans, Noto Sans SC / TC / KR, .ttf or .otf);
 *   3. Windows' own font for that script, which every Windows PC has, so the game always starts.
 * The log line says which file each type got. The Nintendo extension fonts (button icons and symbols) have no free
 * equivalent: their fallback is the Standard one's.
 *
 * SharedFontType: 0 Standard, 1 ChineseSimple, 2 ChineseSimpleExtension, 3 ChineseTraditional,
 *                 4 Korean, 5 NintendoExtension (6: its second file). SharedFontLoadState: 0 Loading, 1 Loaded. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "plat.h"
#include "host_cpu.h"
#include "hostrt.h"

#define A0 (c->x[0])
#define RET(v) (c->x[0] = (uint64_t)(v))
#define FONT_TYPES 7

static const char *const console_files[FONT_TYPES] = {
    "nintendo_udsg-r_std_003.ttf", "nintendo_udsg-r_org_zh-cn_003.ttf", "nintendo_udsg-r_ext_zh-cn_003.ttf",
    "nintendo_udjxh-db_zh-tw_003.ttf", "nintendo_udsg-r_ko_003.ttf", "nintendo_ext_003.ttf", "nintendo_ext2_003.ttf",
};
/* free fonts in deps\fonts, by script: a few spellings each (static or variable builds, .ttf or .otf) */
static const char *const free_files[FONT_TYPES][4] = {
    {"NotoSans-Regular.ttf", "NotoSans-Regular.otf", "NotoSans[wdth,wght].ttf", NULL},
    {"NotoSansSC-Regular.ttf", "NotoSansSC-Regular.otf", "NotoSansSC[wght].ttf", NULL},
    {"NotoSansSC-Regular.ttf", "NotoSansSC-Regular.otf", "NotoSansSC[wght].ttf", NULL},
    {"NotoSansTC-Regular.ttf", "NotoSansTC-Regular.otf", "NotoSansTC[wght].ttf", NULL},
    {"NotoSansKR-Regular.ttf", "NotoSansKR-Regular.otf", "NotoSansKR[wght].ttf", NULL},
    {"NotoSans-Regular.ttf", "NotoSans-Regular.otf", "NotoSans[wdth,wght].ttf", NULL},
    {"NotoSans-Regular.ttf", "NotoSans-Regular.otf", "NotoSans[wdth,wght].ttf", NULL},
};
/* Windows' own, in %WINDIR%\Fonts: Segoe UI, Microsoft YaHei, Microsoft JhengHei, Malgun Gothic */
static const char *const windows_files[FONT_TYPES] = {"segoeui.ttf", "msyh.ttc", "msyh.ttc", "msjh.ttc", "malgun.ttf", "segoeui.ttf", "segoeui.ttf"};
#ifndef _WIN32
/* macOS and Linux: the system's own, TrueType-outline files first (nnfontll.c draws glyf outlines there, not CFF).
 * macOS always has Arial and Arial Unicode (which covers Chinese and Korean); Linux distributions differ, so a few usual
 * places of DejaVu, Liberation, Noto and WenQuanYi are tried in turn. */
#define SANS_LATIN "/System/Library/Fonts/Supplemental/Arial.ttf", "/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf", \
    "/usr/share/fonts/TTF/DejaVuSans.ttf", "/usr/share/fonts/dejavu-sans-fonts/DejaVuSans.ttf", "/usr/share/fonts/dejavu/DejaVuSans.ttf", \
    "/usr/share/fonts/truetype/liberation/LiberationSans-Regular.ttf", "/usr/share/fonts/truetype/noto/NotoSans-Regular.ttf", \
    "/usr/share/fonts/noto/NotoSans-Regular.ttf"
#define SANS_CJK "/System/Library/Fonts/Supplemental/Arial Unicode.ttf", "/usr/share/fonts/truetype/wqy/wqy-microhei.ttc", \
    "/usr/share/fonts/wenquanyi/wqy-microhei/wqy-microhei.ttc", "/usr/share/fonts/wqy-microhei/wqy-microhei.ttc", \
    "/usr/share/fonts/opentype/noto/NotoSansCJK-Regular.ttc", "/usr/share/fonts/noto-cjk/NotoSansCJK-Regular.ttc", \
    "/usr/share/fonts/google-noto-cjk/NotoSansCJK-Regular.ttc"
static const char *const system_files[FONT_TYPES][12] = {
    {SANS_LATIN, NULL}, {SANS_CJK, NULL}, {SANS_CJK, NULL}, {SANS_CJK, NULL},
    {"/System/Library/Fonts/Supplemental/Arial Unicode.ttf", "/System/Library/Fonts/AppleSDGothicNeo.ttc",
     "/usr/share/fonts/truetype/nanum/NanumGothic.ttf", "/usr/share/fonts/nanum/NanumGothic.ttf", SANS_CJK, NULL},
    {SANS_LATIN, NULL}, {SANS_LATIN, NULL},
};
#endif
static struct { void *data; size_t size; int tried; } g_fonts[FONT_TYPES];
static CRITICAL_SECTION g_lock;

static int read_font(unsigned type, const char *path) {
    FILE *f = fopen(path, "rb");
    if (!f) return 0;
    fseek(f, 0, SEEK_END);
    long size = ftell(f);
    fseek(f, 0, SEEK_SET);
    void *data = size > 0 ? _aligned_malloc((size_t)size + 16, 4096) : NULL;
    int ok = data && fread(data, 1, (size_t)size, f) == (size_t)size;
    fclose(f);
    if (!ok) { _aligned_free(data); return 0; }
    g_fonts[type].data = data;
    g_fonts[type].size = (size_t)size;
    return 1;
}

static void load_font(unsigned type) {
    if (type >= FONT_TYPES) return;
    EnterCriticalSection(&g_lock);
    if (!g_fonts[type].tried) {
        g_fonts[type].tried = 1;
        char path[MAX_PATH] = "";
        const char *dir = getenv("STRIKERS_FONTS"), *from = "the console's (your dump)";
#ifdef _WIN32
        snprintf(path, sizeof path, "%s\\%s", dir ? dir : "..\\sysdata\\fonts", console_files[type]);
#else
        snprintf(path, sizeof path, "%s/%s", dir ? dir : "../sysdata/fonts", console_files[type]);
#endif
        int ok = read_font(type, path);
        for (int k = 0; !ok && free_files[type][k]; k++) {
#ifdef _WIN32
            snprintf(path, sizeof path, "..\\..\\deps\\fonts\\%s", free_files[type][k]);
#else
            snprintf(path, sizeof path, "../../deps/fonts/%s", free_files[type][k]);
#endif
            if ((ok = read_font(type, path))) from = "a free font (deps\\fonts)";
        }
#ifdef _WIN32
        if (!ok) {
            char windir[MAX_PATH] = "C:\\Windows";
            GetWindowsDirectoryA(windir, sizeof windir);
            snprintf(path, sizeof path, "%s\\Fonts\\%s", windir, windows_files[type]);
            if ((ok = read_font(type, path))) from = "Windows' own (no dumped or free font found)";
        }
#else
        (void)windows_files;
        for (int k = 0; !ok && system_files[type][k]; k++) {
            snprintf(path, sizeof path, "%s", system_files[type][k]);
            if ((ok = read_font(type, path))) from = "the system's own (no dumped or free font found)";
        }
#endif
        printf("nn::pl: shared font %u %s (%s, %zu bytes)%s%s\n", type, ok ? "loaded" : "NOT FOUND", path, g_fonts[type].size,
               ok ? ": " : "", ok ? from : "");
        if (!ok) {
            printf("nn::pl: no font for shared font type %u (not in your dump, deps\\fonts or %%WINDIR%%\\Fonts): stopping\n", type);
            fflush(stdout);
            report_and_exit(7);
        }
    }
    LeaveCriticalSection(&g_lock);
}

static void pl_GetSharedFontLoadState(Ctx *c) { load_font((unsigned)A0); RET(1); }
static void pl_GetSharedFontAddress(Ctx *c) { unsigned t = (unsigned)A0; load_font(t); RET(t < FONT_TYPES ? (uint64_t)(uintptr_t)g_fonts[t].data : 0); }
static void pl_GetSharedFontSize(Ctx *c) { unsigned t = (unsigned)A0; load_font(t); RET(t < FONT_TYPES ? g_fonts[t].size : 0); }
static void nothing(Ctx *c) { (void)c; }

static const ImportDef pl_imports[] = {
    {"_ZN2nn2pl22GetSharedFontLoadStateENS0_14SharedFontTypeE", pl_GetSharedFontLoadState},
    {"_ZN2nn2pl20GetSharedFontAddressENS0_14SharedFontTypeE", pl_GetSharedFontAddress},
    {"_ZN2nn2pl17GetSharedFontSizeENS0_14SharedFontTypeE", pl_GetSharedFontSize},
    {"_ZN2nn2pl11BeginVrModeEv", nothing}, {"_ZN2nn2pl9EndVrModeEv", nothing},
};

void register_pl_imports(void) {
    InitializeCriticalSection(&g_lock);
    register_imports(pl_imports, (int)(sizeof pl_imports / sizeof pl_imports[0]));
}
