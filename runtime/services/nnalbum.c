/* SPDX-License-Identifier: GPL-3.0-or-later
 * Upstream: smo-recomp/runtime/services/nnalbum.c (0414341471307605b8cb5d0c1a9928db5fe84e07).
 * Adapted for Strikers; see docs/phase2-runtime.md. */
/* The album: pictures of the Capture button, kept in <userdata>\album (<userdata> = %STRIKERS_USERDATA% or ..\userdata) as
 * <date>_<time>_<nn>.bmp (32-bit BMP; a console stores JPEG). The game imports no nn::album function. */
#include "plat.h"
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

const char *fs_user_root(void);                           /* nnfs.c: %STRIKERS_USERDATA% or ..\userdata */
static char g_album_dir[MAX_PATH];
static const char *album_dir(void) {
#ifdef _WIN32
    if (!g_album_dir[0]) snprintf(g_album_dir, sizeof g_album_dir, "%s\\album", fs_user_root());
#else
    if (!g_album_dir[0]) snprintf(g_album_dir, sizeof g_album_dir, "%s/album", fs_user_root());
#endif
    return g_album_dir;
}
static volatile LONG g_shot_counter;

/* Writes a top-down RGBA8 picture as a 32-bit BMP (BGRA, bottom-up). Returns 0 on success. */
static int write_bmp(const char *path, const uint8_t *rgba, int w, int h) {
    FILE *f = fopen(path, "wb");
    if (!f) return 1;
#ifndef _WIN32
    /* the same file as on Windows; the two headers written field by field (little endian, packed: 14 + 40 bytes) */
    uint8_t hd[54] = {'B', 'M'};
    uint32_t v[] = {54u + (uint32_t)w * (uint32_t)h * 4u, 0, 54, 40, (uint32_t)w, (uint32_t)h};
    for (int i = 0; i < 6; i++) for (int k = 0; k < 4; k++) hd[2 + i * 4 + k] = (uint8_t)(v[i] >> (8 * k));
    hd[26] = 1; hd[28] = 32;                                /* planes, bits per pixel; compression BI_RGB = 0 */
    fwrite(hd, sizeof hd, 1, f);
#else
    BITMAPFILEHEADER fh;
    BITMAPINFOHEADER ih;
    memset(&fh, 0, sizeof fh);
    memset(&ih, 0, sizeof ih);
    fh.bfType = 0x4d42;
    fh.bfOffBits = sizeof fh + sizeof ih;
    fh.bfSize = fh.bfOffBits + (DWORD)w * (DWORD)h * 4;
    ih.biSize = sizeof ih; ih.biWidth = w; ih.biHeight = h; ih.biPlanes = 1; ih.biBitCount = 32; ih.biCompression = BI_RGB;
    fwrite(&fh, sizeof fh, 1, f);
    fwrite(&ih, sizeof ih, 1, f);
#endif
    uint8_t *row = malloc((size_t)w * 4);
    for (int y = h - 1; y >= 0; y--) {
        const uint8_t *s = rgba + (size_t)y * w * 4;
        for (int x = 0; x < w; x++) { row[x * 4] = s[x * 4 + 2]; row[x * 4 + 1] = s[x * 4 + 1]; row[x * 4 + 2] = s[x * 4]; row[x * 4 + 3] = s[x * 4 + 3]; }
        fwrite(row, 4, (size_t)w, f);
    }
    free(row);
    int bad = ferror(f);
    fclose(f);
    return bad;
}
/* a picture of the Capture button (nvn_vk_draw.c capture_vk): the presented frame, w x h opaque 8-bit RGBA,
 * saved as <album>\<date>_<time>_<n>.bmp and turned as the game last asked with
 * nn::oe::SetScreenShotImageOrientation (strikers_nn.c): 1 = 90, 2 = 180, 3 = 270 degrees clockwise (NOT VERIFIED on a
 * console: the direction of the turn). */
int strikers_screenshot_orientation(void);                     /* strikers_nn.c */
int album_save_capture(const uint8_t *rgba, int w, int h, char *out_path, size_t out_cap) {
    int o = strikers_screenshot_orientation() & 3, ow = (o & 1) ? h : w, oh = (o & 1) ? w : h;
    uint8_t *turned = NULL;
    const uint8_t *pix = rgba;
    if (o) {
        turned = malloc((size_t)w * h * 4);
        if (!turned) return 1;
        for (int y = 0; y < h; y++)
            for (int x = 0; x < w; x++) {
                int nx = o == 1 ? h - 1 - y : o == 2 ? w - 1 - x : y, ny = o == 1 ? x : o == 2 ? h - 1 - y : w - 1 - x;
                memcpy(turned + ((size_t)ny * ow + nx) * 4, rgba + ((size_t)y * w + x) * 4, 4);
            }
        pix = turned;
    }
    char path[MAX_PATH];
#ifdef _WIN32
    SYSTEMTIME t;
    GetLocalTime(&t);
#else
    time_t now = time(NULL);
    struct tm lt;
    localtime_r(&now, &lt);
    struct { int wYear, wMonth, wDay, wHour, wMinute, wSecond; } t = {lt.tm_year + 1900, lt.tm_mon + 1, lt.tm_mday, lt.tm_hour, lt.tm_min, lt.tm_sec};
#endif
    CreateDirectoryA(album_dir(), NULL);
#ifdef _WIN32
    snprintf(path, sizeof path, "%s\\%04d%02d%02d_%02d%02d%02d_%02ld.bmp", album_dir(),
#else
    snprintf(path, sizeof path, "%s/%04d%02d%02d_%02d%02d%02d_%02ld.bmp", album_dir(),
#endif t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute, t.wSecond,
             (long)(InterlockedIncrement(&g_shot_counter) % 100));
    int bad = write_bmp(path, pix, ow, oh);
    if (out_path && out_cap) snprintf(out_path, out_cap, "%s", path);
    if (bad) printf("capture: cannot write %s\n", path);
    else printf("capture: %dx%d picture%s saved to %s\n", ow, oh, o ? " (turned as the game asked)" : "", path);
    free(turned);
    return bad;
}
