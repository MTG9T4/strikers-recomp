/* SPDX-License-Identifier: GPL-3.0-or-later
 * display_sdl.inc (included by display.c on macOS and Linux: not a build unit of its own). The game's window with SDL3, in
 * place of the Win32 window, window procedure and message loop of display.c.
 *
 * Threads. macOS's AppKit takes window calls and the event loop from the process's main thread only, so:
 *   - display_init (boot.c main, the main thread) makes the window here (window_create) and, on macOS, the Metal view and its
 *     CAMetalLayer the Vulkan surface is made on (nvn_vk.c, display_metal_layer). Linux makes its surface with SDL on the render
 *     thread (X11 / Wayland allow that).
 *   - the main thread then runs the window's events: boot.c waits for the game's thread with display_wait_main(t, ms) in place
 *     of WaitForSingleObject(t, ms) (the same results). Events are handled by an SDL event watch, as they are pushed, so a
 *     SDL_FlushEvents on another thread (nnpad_sdl.c) can not lose one.
 *   - other threads never call SDL's window functions: what they change (title, mode, fullscreen, close) is run on the main
 *     thread with SDL_RunOnMainThread, and what they ask (size, focus, keys, minimised) is read from values the main thread
 *     keeps (the gfx_posix.h stand-ins for GetClientRect, GetForegroundWindow, GetAsyncKeyState, IsIconic, ...).
 *
 * Behaviour, as the Windows window: the window modes of strikers.ini (windowed, borderless fullscreen, fullscreen, borderless
 * window: dragged anywhere to move it), F11 or Alt+Enter (and Ctrl+Cmd+F on a Mac) switches between covering the monitor and the
 * window, F1 the PC menu, F9 a bug report, F10 the performance readout, F12 the Capture button, Tab fast-forward (display.c),
 * the cursor hidden over the game's scenes and shown in menus (pc_cursor_visible), the window's place and size kept at close,
 * the close button / Cmd+Q as the game's exit request (oe_exit_request). Not here: the start-up picture (build/game-art/
 * splash.jpg is a JPEG; SDL reads BMP and PNG) - the title says "Starting..." / "Preparing graphics... n s" until the first
 * frame instead - and the window icon (an .ico; a Mac app takes its icon from its bundle). Sizes and places are SDL's: points on
 * a Mac (a 1280 x 720 window is 2560 x 1440 pixels on a Retina screen; the swapchain has the pixels). */
#include <SDL3/SDL.h>
#ifdef PLAT_MACOS
#include <SDL3/SDL_metal.h>
#endif

void pc_perf_toggle(void);                            /* pc_overlay.cpp */
void bug_report_request(void);                        /* core/bug_report.c */
void strikers_capture_request(void);
int pc_ui_sdl_event(const void *sdl_event);           /* pc_overlay.cpp: the PC menus' input; 1 = theirs (not the game's) */

static SDL_Window *g_win;
static char g_title[96];
static volatile LONG g_pc_mode;                       /* 0 windowed, 1 borderless fullscreen, 2 fullscreen, 3 borderless window */
static int g_win_full, g_win_drag, g_win_topmost, g_visible, g_monitor_index;
static volatile LONG g_focus, g_minimised, g_mouse_down, g_px_w, g_px_h, g_pump_seen;
static volatile LONG g_rect[4];                       /* the window's place and size on the desktop (main thread keeps it) */
static volatile LONG g_scale_x1000 = 1000;
static SRWLOCK g_title_lock = SRWLOCK_INIT;
static char g_title_now[256];
static volatile unsigned char g_inject[256];          /* keys held by the test aid STRIKERS_AUTOKEY */
static SDL_Scancode g_vk_sc[256][2];                  /* Windows virtual key -> SDL scancodes (two: left and right Shift, ...) */
#ifdef PLAT_MACOS
static SDL_MetalView g_metal_view;
static void *g_metal_layer;
void *display_metal_layer(void) { return g_metal_layer; }    /* nvn_vk.c: the CAMetalLayer of the window's view (VK_EXT_metal_surface) */
#endif

/* the time from now to `ticks` QueryPerformanceCounter ticks later, slept (the pacing's coarse wait; it spins the rest) */
static void sleep_ticks(LONGLONG ticks) {
    if (ticks <= 0) return;
    LONGLONG ns = (LONGLONG)((double)ticks * 1e9 / (double)g_freq.QuadPart);
    struct timespec t = {(time_t)(ns / 1000000000), (long)(ns % 1000000000)};
    while (nanosleep(&t, &t) && errno == EINTR) {}
}

/* ---- keys: Windows virtual-key codes (strikers.ini, pc_key_down, nnhid.c) on SDL's scancodes. Letters and digits follow the
 * keyboard layout, as Windows' codes do ('Z' is the key that types z); the others are by position. */
static void keymap_build(void) {                      /* main thread: at start and when the layout changes */
    static const struct { int vk; SDL_Scancode a, b; } k[] = {
        {VK_BACK, SDL_SCANCODE_BACKSPACE, 0}, {VK_TAB, SDL_SCANCODE_TAB, 0}, {VK_RETURN, SDL_SCANCODE_RETURN, SDL_SCANCODE_KP_ENTER},
        {VK_SHIFT, SDL_SCANCODE_LSHIFT, SDL_SCANCODE_RSHIFT}, {VK_CONTROL, SDL_SCANCODE_LCTRL, SDL_SCANCODE_RCTRL}, {VK_MENU, SDL_SCANCODE_LALT, SDL_SCANCODE_RALT},
        {VK_PAUSE, SDL_SCANCODE_PAUSE, 0}, {VK_CAPITAL, SDL_SCANCODE_CAPSLOCK, 0}, {VK_ESCAPE, SDL_SCANCODE_ESCAPE, 0}, {VK_SPACE, SDL_SCANCODE_SPACE, 0},
        {VK_PRIOR, SDL_SCANCODE_PAGEUP, 0}, {VK_NEXT, SDL_SCANCODE_PAGEDOWN, 0}, {VK_END, SDL_SCANCODE_END, 0}, {VK_HOME, SDL_SCANCODE_HOME, 0},
        {VK_LEFT, SDL_SCANCODE_LEFT, 0}, {VK_UP, SDL_SCANCODE_UP, 0}, {VK_RIGHT, SDL_SCANCODE_RIGHT, 0}, {VK_DOWN, SDL_SCANCODE_DOWN, 0},
        {VK_INSERT, SDL_SCANCODE_INSERT, 0}, {VK_DELETE, SDL_SCANCODE_DELETE, 0}, {VK_LWIN, SDL_SCANCODE_LGUI, 0}, {VK_RWIN, SDL_SCANCODE_RGUI, 0},
        {VK_MULTIPLY, SDL_SCANCODE_KP_MULTIPLY, 0}, {VK_ADD, SDL_SCANCODE_KP_PLUS, 0}, {VK_SUBTRACT, SDL_SCANCODE_KP_MINUS, 0}, {VK_DECIMAL, SDL_SCANCODE_KP_PERIOD, 0},
        {VK_DIVIDE, SDL_SCANCODE_KP_DIVIDE, 0}, {VK_LSHIFT, SDL_SCANCODE_LSHIFT, 0}, {VK_RSHIFT, SDL_SCANCODE_RSHIFT, 0}, {VK_LCONTROL, SDL_SCANCODE_LCTRL, 0},
        {VK_RCONTROL, SDL_SCANCODE_RCTRL, 0}, {VK_LMENU, SDL_SCANCODE_LALT, 0}, {VK_RMENU, SDL_SCANCODE_RALT, 0}, {VK_OEM_1, SDL_SCANCODE_SEMICOLON, 0},
        {VK_OEM_PLUS, SDL_SCANCODE_EQUALS, 0}, {VK_OEM_COMMA, SDL_SCANCODE_COMMA, 0}, {VK_OEM_MINUS, SDL_SCANCODE_MINUS, 0}, {VK_OEM_PERIOD, SDL_SCANCODE_PERIOD, 0},
        {VK_OEM_2, SDL_SCANCODE_SLASH, 0}, {VK_OEM_3, SDL_SCANCODE_GRAVE, 0}, {VK_OEM_4, SDL_SCANCODE_LEFTBRACKET, 0}, {VK_OEM_5, SDL_SCANCODE_BACKSLASH, 0},
        {VK_OEM_6, SDL_SCANCODE_RIGHTBRACKET, 0}, {VK_OEM_7, SDL_SCANCODE_APOSTROPHE, 0},
    };
    memset(g_vk_sc, 0, sizeof g_vk_sc);
    for (size_t i = 0; i < sizeof k / sizeof k[0]; i++) { g_vk_sc[k[i].vk][0] = k[i].a; g_vk_sc[k[i].vk][1] = k[i].b; }
    for (int i = 0; i < 26; i++) {
        SDL_Scancode sc = SDL_GetScancodeFromKey((SDL_Keycode)('a' + i), NULL);
        g_vk_sc['A' + i][0] = sc ? sc : (SDL_Scancode)(SDL_SCANCODE_A + i);
    }
    for (int i = 0; i < 10; i++) {
        SDL_Scancode sc = SDL_GetScancodeFromKey((SDL_Keycode)('0' + i), NULL);
        g_vk_sc['0' + i][0] = sc ? sc : (SDL_Scancode)(i ? SDL_SCANCODE_1 + i - 1 : SDL_SCANCODE_0);
    }
    for (int i = 0; i < 10; i++) g_vk_sc[VK_NUMPAD0 + i][0] = (SDL_Scancode)(i ? SDL_SCANCODE_KP_1 + i - 1 : SDL_SCANCODE_KP_0);
    for (int i = 0; i < 12; i++) g_vk_sc[VK_F1 + i][0] = (SDL_Scancode)(SDL_SCANCODE_F1 + i);
    for (int i = 0; i < 12; i++) g_vk_sc[VK_F1 + 12 + i][0] = (SDL_Scancode)(SDL_SCANCODE_F13 + i);
}
/* the virtual key of a scancode, as WM_KEYDOWN gives it (Shift, Ctrl and Alt by their generic codes); 0 = none */
int display_vk_of_scancode(int sc) {
    static const int generic[] = {VK_SHIFT, VK_CONTROL, VK_MENU};
    for (int g = 0; g < 3; g++) if (g_vk_sc[generic[g]][0] == (SDL_Scancode)sc || g_vk_sc[generic[g]][1] == (SDL_Scancode)sc) return generic[g];
    for (int vk = 1; vk < 256; vk++) if (vk < VK_LSHIFT || vk > VK_RMENU) if (sc && (g_vk_sc[vk][0] == (SDL_Scancode)sc || g_vk_sc[vk][1] == (SDL_Scancode)sc)) return vk;
    return 0;
}
SHORT display_key_state(int vk) {
    if (vk <= 0 || vk > 255) return 0;
    if (g_inject[vk]) return (SHORT)0x8000;
    if (vk == VK_LBUTTON || vk == VK_RBUTTON || vk == VK_MBUTTON) return (g_mouse_down & (vk == VK_LBUTTON ? 1 : vk == VK_RBUTTON ? 2 : 4)) ? (SHORT)0x8000 : 0;
    int n = 0;
    const bool *ks = SDL_GetKeyboardState(&n);      /* kept by the main thread's event handling; a byte read here */
    for (int i = 0; i < 2; i++) { SDL_Scancode sc = g_vk_sc[vk][i]; if (sc && (int)sc < n && ks[sc]) return (SHORT)0x8000; }
    return 0;
}
int display_vk_name(int vk, char *out, int n) {
    static const struct { int vk; const char *name; } k[] = {{VK_SHIFT, "Shift"}, {VK_CONTROL, "Ctrl"}, {VK_MENU, "Alt"}, {VK_LBUTTON, "Mouse 1"}, {VK_RBUTTON, "Mouse 2"}, {VK_MBUTTON, "Mouse 3"}};
    for (size_t i = 0; i < sizeof k / sizeof k[0]; i++) if (k[i].vk == vk) { snprintf(out, (size_t)n, "%s", k[i].name); return 1; }
    if (vk <= 0 || vk > 255 || !g_vk_sc[vk][0]) return 0;
    const char *s = SDL_GetScancodeName(g_vk_sc[vk][0]);
    if (!s || !s[0]) return 0;
    snprintf(out, (size_t)n, "%s", s);
    return 1;
}
void display_inject_key(int vk, int down) { if (vk > 0 && vk < 256) g_inject[vk] = (unsigned char)(down != 0); }

/* ---- what other threads ask: answered from what the main thread keeps */
void *display_hwnd(void) { return g_win; }
HWND display_foreground_window(void) { return g_win && (g_focus || !g_visible) ? (HWND)g_win : NULL; }    /* a hidden test copy counts as in front: nothing else can get its keys */
BOOL display_client_rect(HWND h, RECT *r) {
    (void)h;
    if (!g_win || !r) return FALSE;
    r->left = r->top = 0; r->right = g_px_w; r->bottom = g_px_h;
    return TRUE;
}
BOOL display_window_rect(HWND h, RECT *r) {
    (void)h;
    if (!g_win || !r) return FALSE;
    r->left = g_rect[0]; r->top = g_rect[1]; r->right = g_rect[0] + g_rect[2]; r->bottom = g_rect[1] + g_rect[3];
    return TRUE;
}
BOOL display_is_minimised(HWND h) { (void)h; return g_win && g_minimised; }
int display_has_frame(void) { return g_pc_mode == 0 && !g_win_full; }
float display_scale(void) { return (float)g_scale_x1000 / 1000.0f; }
void display_pixel_scale(float *x, float *y) {
    LONG w = InterlockedCompareExchange(&g_rect[2], 0, 0);
    LONG h = InterlockedCompareExchange(&g_rect[3], 0, 0);
    *x = w > 0 ? (float)InterlockedCompareExchange(&g_px_w, 0, 0) / w : 1.0f;
    *y = h > 0 ? (float)InterlockedCompareExchange(&g_px_h, 0, 0) / h : 1.0f;
}
int display_mode(void) { return (int)g_pc_mode; }
int display_get_title(HWND h, char *out, int n) {
    (void)h;
    if (!out || n <= 0) return 0;
    AcquireSRWLockShared(&g_title_lock); snprintf(out, (size_t)n, "%s", g_title_now); ReleaseSRWLockShared(&g_title_lock);
    return (int)strlen(out);
}
static void SDLCALL title_apply(void *arg) {           /* main thread */
    char t[256];
    (void)arg;
    AcquireSRWLockShared(&g_title_lock); snprintf(t, sizeof t, "%s", g_title_now); ReleaseSRWLockShared(&g_title_lock);
    if (g_win) SDL_SetWindowTitle(g_win, t);
}
BOOL display_set_title(HWND h, const char *text) {
    (void)h;
    if (!g_win || !text) return FALSE;
    AcquireSRWLockExclusive(&g_title_lock);
    int same = !strcmp(g_title_now, text);
    snprintf(g_title_now, sizeof g_title_now, "%s", text);
    ReleaseSRWLockExclusive(&g_title_lock);
    if (!same) SDL_RunOnMainThread(title_apply, NULL, false);
    return TRUE;
}

/* ---- the window's mode (main thread) */
static void geometry_note(void) {                     /* the window's place and size: kept, and given to the settings while windowed */
    int x = 0, y = 0, w = 0, h = 0, pw = 0, ph = 0;
    SDL_GetWindowPosition(g_win, &x, &y); SDL_GetWindowSize(g_win, &w, &h); SDL_GetWindowSizeInPixels(g_win, &pw, &ph);
    InterlockedExchange(&g_rect[0], x); InterlockedExchange(&g_rect[1], y); InterlockedExchange(&g_rect[2], w); InterlockedExchange(&g_rect[3], h);
    InterlockedExchange(&g_px_w, pw); InterlockedExchange(&g_px_h, ph);
    float s = SDL_GetWindowDisplayScale(g_win);
    InterlockedExchange(&g_scale_x1000, s > 0 ? (LONG)(s * 1000.0f + 0.5f) : 1000);
    SDL_WindowFlags f = SDL_GetWindowFlags(g_win);
    InterlockedExchange(&g_minimised, (f & SDL_WINDOW_MINIMIZED) != 0);
    if (!g_win_full && !(f & (SDL_WINDOW_MINIMIZED | SDL_WINDOW_FULLSCREEN)) && w > 0 && h > 0) pc_window_geometry(x, y, w, h);
}
static SDL_DisplayID pc_display(void) {               /* strikers.ini monitor = n: the n-th display SDL lists; else the window's own */
    int n = 0;
    SDL_DisplayID *ids = SDL_GetDisplays(&n), id = 0;
    int want = gfx_options()->monitor;
    if (ids && want >= 0 && want < n) id = ids[want];
    SDL_free(ids);
    if (!id && g_win) id = SDL_GetDisplayForWindow(g_win);
    return id ? id : SDL_GetPrimaryDisplay();
}
static SDL_HitTestResult SDLCALL hit_test(SDL_Window *w, const SDL_Point *p, void *data) {     /* a borderless window: dragging anywhere moves it */
    (void)w; (void)p; (void)data;
    return g_win_drag && !g_win_full && !pc_settings_open() ? SDL_HITTEST_DRAGGABLE : SDL_HITTEST_NORMAL;
}
static void window_fullscreen(int on) {               /* main thread */
    if (on == g_win_full || !g_win) return;
    if (on) {
        SDL_SetWindowFullscreenMode(g_win, NULL);         /* the desktop's own mode: nothing changes the monitor's resolution */
        SDL_SetWindowFullscreen(g_win, true);
        SDL_SetWindowAlwaysOnTop(g_win, g_win_topmost != 0);
    } else {
        SDL_SetWindowFullscreen(g_win, false);
        SDL_SetWindowAlwaysOnTop(g_win, false);
        if (g_pc_mode == 1 || g_pc_mode == 2) {          /* a mode that started covering the monitor leaves to the borderless window of the configured size, centred */
            const GfxOptions *go = gfx_options();
            SDL_Rect wa; int cw = go->width, ch = go->height;
            SDL_SetWindowBordered(g_win, false);
            if (SDL_GetDisplayUsableBounds(pc_display(), &wa)) { if (cw > wa.w) cw = wa.w; if (ch > wa.h) ch = wa.h; }
            SDL_SetWindowSize(g_win, cw, ch);
            SDL_SetWindowPosition(g_win, SDL_WINDOWPOS_CENTERED_DISPLAY(pc_display()), SDL_WINDOWPOS_CENTERED_DISPLAY(pc_display()));
            g_win_drag = 1;
        }
    }
    g_win_full = on;
    InterlockedExchange(&g_pc_mode, on ? (g_win_topmost ? 2 : 1) : (g_win_drag ? 3 : 0));
    printf("display: the window %s (F11)\n", on ? "covers its monitor" : g_win_drag ? "is a borderless window" : "has its frame again");
    fflush(stdout);
}
static void SDLCALL mode_apply(void *arg) {           /* main thread: Settings > Display (display_set_mode) */
    int mode = (int)(intptr_t)arg;
    if (g_win_full) window_fullscreen(0);
    g_win_topmost = mode == 2;
    if (mode == 1 || mode == 2) { window_fullscreen(1); return; }
    SDL_SetWindowBordered(g_win, mode != 3);
    SDL_SetWindowResizable(g_win, mode != 3);
    g_win_drag = mode == 3;
    InterlockedExchange(&g_pc_mode, mode);
}
void display_set_mode(int mode) { if (g_win) SDL_RunOnMainThread(mode_apply, (void *)(intptr_t)mode, false); }
static void SDLCALL fullscreen_toggle(void *arg) { (void)arg; window_fullscreen(!g_win_full); }
void display_toggle_fullscreen(void) { if (g_win) SDL_RunOnMainThread(fullscreen_toggle, NULL, false); }

/* the close button, Cmd+Q, the PC menu's Quit: the exit request; nn::oe decides (nnmisc.c oe_exit_request) whether the game
 * ends now or after its exit-request handling section. The window's mode, place and size are kept first. */
static void SDLCALL close_request(void *arg) {        /* main thread */
    (void)arg;
    GfxOptions saved; pc_settings_get(&saved); saved.window_mode = display_mode();
    if (!g_win_full && !g_minimised && g_rect[2] > 0) { saved.pos_x = g_rect[0]; saved.pos_y = g_rect[1]; saved.width = g_rect[2]; saved.height = g_rect[3]; saved.position_valid = 1; }
    gfx_options_save(&saved);
    InterlockedExchange(&g_closing, 1);
    printf("\nwindow closed by the user after %lld frames\n", (long long)g_frames);
    if (!oe_exit_request()) report_and_exit(0);
}
static void SDLCALL capture_now(void *arg) { (void)arg; pc_capture_request(); }
BOOL display_post_message(HWND h, UINT msg, WPARAM w, LPARAM l) {     /* PostMessageA to the window (any thread) */
    (void)h; (void)l;
    if (!g_win) return FALSE;
    if (msg == WM_CLOSE) return SDL_RunOnMainThread(close_request, NULL, false);
    if (msg == WM_APP + 16) { display_set_mode((int)w); return TRUE; }
    if (msg == WM_APP + 17) return SDL_RunOnMainThread(capture_now, NULL, false);
#ifdef STRIKERS_PC_SCALE_TEST
    if (msg == WM_APP + 18) { pc_scale_test_request((int)w); return TRUE; }
#endif
    return FALSE;
}

/* ---- events: an SDL event watch on the main thread (the window procedure of display.c's Windows part) */
static bool SDLCALL on_event(void *data, SDL_Event *e) {
    (void)data;
    switch (e->type) {
    case SDL_EVENT_QUIT: case SDL_EVENT_WINDOW_CLOSE_REQUESTED: close_request(NULL); return true;
    case SDL_EVENT_KEYMAP_CHANGED: keymap_build(); break;
    case SDL_EVENT_WINDOW_FOCUS_GAINED: InterlockedExchange(&g_focus, 1); break;
    case SDL_EVENT_WINDOW_FOCUS_LOST: InterlockedExchange(&g_focus, 0); InterlockedExchange(&g_mouse_down, 0); break;
    case SDL_EVENT_WINDOW_MINIMIZED: case SDL_EVENT_WINDOW_RESTORED: case SDL_EVENT_WINDOW_MAXIMIZED: case SDL_EVENT_WINDOW_MOVED:
    case SDL_EVENT_WINDOW_RESIZED: case SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED: case SDL_EVENT_WINDOW_DISPLAY_SCALE_CHANGED:
    case SDL_EVENT_WINDOW_ENTER_FULLSCREEN: case SDL_EVENT_WINDOW_LEAVE_FULLSCREEN: case SDL_EVENT_WINDOW_DISPLAY_CHANGED:
        if (g_win) geometry_note();
        if (e->type == SDL_EVENT_WINDOW_LEAVE_FULLSCREEN && g_win_full) {          /* left by the system (the green button, Mission Control) */
            g_win_full = 0; InterlockedExchange(&g_pc_mode, g_win_drag ? 3 : 0);
        }
        break;
    case SDL_EVENT_MOUSE_BUTTON_DOWN: case SDL_EVENT_MOUSE_BUTTON_UP: {
        LONG bit = e->button.button == SDL_BUTTON_LEFT ? 1 : e->button.button == SDL_BUTTON_RIGHT ? 2 : e->button.button == SDL_BUTTON_MIDDLE ? 4 : 0;
        if (e->button.down) InterlockedOr(&g_mouse_down, bit); else InterlockedAnd(&g_mouse_down, ~bit);
        if (e->button.down && e->button.button == SDL_BUTTON_LEFT && e->button.clicks == 2 && (g_win_full || g_win_drag) && !pc_settings_open()) { window_fullscreen(!g_win_full); return true; }
        break;
    }
    case SDL_EVENT_KEY_DOWN:
        if (!e->key.repeat) {
            SDL_Keymod m = e->key.mod;
            switch (e->key.scancode) {
            case SDL_SCANCODE_F1: pc_settings_toggle(); return true;
            case SDL_SCANCODE_F9: bug_report_request(); return true;           /* a bug report (core/bug_report.c), in every menu too */
            case SDL_SCANCODE_F10: pc_perf_toggle(); return true;              /* the performance readout */
            case SDL_SCANCODE_F11: window_fullscreen(!g_win_full); return true;
            case SDL_SCANCODE_F12: strikers_capture_request(); return true;    /* the console's Capture button (once per press) */
            case SDL_SCANCODE_RETURN: if (m & SDL_KMOD_ALT) { window_fullscreen(!g_win_full); return true; } break;
            case SDL_SCANCODE_F: if ((m & SDL_KMOD_GUI) && (m & SDL_KMOD_CTRL)) { window_fullscreen(!g_win_full); return true; } break;   /* a Mac's own key for full screen */
            default: break;
            }
        }
        break;
    default: break;
    }
    if (g_win) pc_ui_sdl_event(e);                    /* the PC menus (they keep the keys and the mouse while open) */
    return true;
}

/* main thread: makes the window from strikers.ini (gfx_options.c) */
static void window_create(void) {
    SDL_SetHint(SDL_HINT_QUIT_ON_LAST_WINDOW_CLOSE, "0");         /* the close button is the game's exit request, not SDL's quit */
    SDL_SetHint(SDL_HINT_NO_SIGNAL_HANDLERS, "1");                /* SIGINT / SIGTERM stay the runtime's */
    SDL_SetHint(SDL_HINT_MOUSE_FOCUS_CLICKTHROUGH, "1");          /* the click that brings the window in front counts (as on Windows) */
    SDL_SetHint(SDL_HINT_VIDEO_MINIMIZE_ON_FOCUS_LOSS, "0");      /* a fullscreen window stays when another program is used */
    if (!SDL_InitSubSystem(SDL_INIT_VIDEO | SDL_INIT_EVENTS)) { printf("display: SDL video cannot start: %s\n", SDL_GetError()); fflush(stdout); ExitProcess(5); }
    keymap_build();
    const GfxOptions *go = gfx_options();
    int cw = go->width, ch = go->height, px = SDL_WINDOWPOS_CENTERED, py = SDL_WINDOWPOS_CENTERED;
    SDL_DisplayID disp = pc_display();
    SDL_Rect wa;
    px = py = (int)SDL_WINDOWPOS_CENTERED_DISPLAY(disp);
    if (go->window_mode == 3 && SDL_GetDisplayUsableBounds(disp, &wa)) { if (cw > wa.w) cw = wa.w; if (ch > wa.h) ch = wa.h; }
    g_win_full = go->window_mode == 1 || go->window_mode == 2;
    g_win_drag = go->window_mode == 3;
    g_win_topmost = go->window_mode == 2;
    InterlockedExchange(&g_pc_mode, go->window_mode);
    if (!g_win_full && go->position_valid) { SDL_Rect saved = {go->pos_x, go->pos_y, cw, ch}; if (SDL_GetDisplayForRect(&saved)) { px = go->pos_x; py = go->pos_y; } }
    printf("display: window %s, %dx%d (strikers.ini; F11 switches between covering the monitor and the window)\n",
           go->window_mode == 2 ? "fullscreen (borderless, topmost)" : go->window_mode == 1 ? "borderless fullscreen" : go->window_mode == 3 ? "borderless window" : "windowed", cw, ch);
    /* Renamed test copies stay hidden unless STRIKERS_SHOW asks for a window. */
    const char *show = getenv("STRIKERS_SHOW");
    g_visible = show ? atoi(show) != 0 : plat_player_executable();
    pc_start_screen_maybe(g_visible);
    snprintf(g_title, sizeof g_title, "%s", getenv("STRIKERS_TITLE") ? getenv("STRIKERS_TITLE") : "Strikers Recomp");
    snprintf(g_title_now, sizeof g_title_now, "%s", g_title);
    SDL_PropertiesID p = SDL_CreateProperties();
    SDL_SetStringProperty(p, SDL_PROP_WINDOW_CREATE_TITLE_STRING, g_title);
    SDL_SetNumberProperty(p, SDL_PROP_WINDOW_CREATE_X_NUMBER, px);
    SDL_SetNumberProperty(p, SDL_PROP_WINDOW_CREATE_Y_NUMBER, py);
    SDL_SetNumberProperty(p, SDL_PROP_WINDOW_CREATE_WIDTH_NUMBER, cw);
    SDL_SetNumberProperty(p, SDL_PROP_WINDOW_CREATE_HEIGHT_NUMBER, ch);
    SDL_SetBooleanProperty(p, SDL_PROP_WINDOW_CREATE_HIGH_PIXEL_DENSITY_BOOLEAN, true);
    SDL_SetBooleanProperty(p, SDL_PROP_WINDOW_CREATE_RESIZABLE_BOOLEAN, go->window_mode == 0);
    SDL_SetBooleanProperty(p, SDL_PROP_WINDOW_CREATE_BORDERLESS_BOOLEAN, go->window_mode != 0);
    SDL_SetBooleanProperty(p, SDL_PROP_WINDOW_CREATE_HIDDEN_BOOLEAN, !g_visible);
#ifdef PLAT_MACOS
    SDL_SetBooleanProperty(p, SDL_PROP_WINDOW_CREATE_METAL_BOOLEAN, true);        /* the surface: VK_EXT_metal_surface on the view's layer */
#else
    SDL_SetBooleanProperty(p, SDL_PROP_WINDOW_CREATE_VULKAN_BOOLEAN, true);       /* SDL loads the Vulkan loader nvn_vk.c then uses */
#endif
    g_win = SDL_CreateWindowWithProperties(p);
    SDL_DestroyProperties(p);
    if (!g_win) { printf("display: the window cannot be made: %s\n", SDL_GetError()); fflush(stdout); ExitProcess(5); }
    g_hwnd = (HWND)g_win;
#ifdef PLAT_MACOS
    g_metal_view = SDL_Metal_CreateView(g_win);
    g_metal_layer = g_metal_view ? SDL_Metal_GetLayer(g_metal_view) : NULL;
    if (!g_metal_layer) { printf("display: the window has no Metal layer: %s\n", SDL_GetError()); fflush(stdout); ExitProcess(5); }
#endif
    SDL_SetWindowHitTest(g_win, hit_test, NULL);
    SDL_AddEventWatch(on_event, NULL);
    if (g_win_full) { g_win_full = 0; window_fullscreen(1); }
    if (g_visible) { SDL_RaiseWindow(g_win); InterlockedExchange(&g_focus, (SDL_GetWindowFlags(g_win) & SDL_WINDOW_INPUT_FOCUS) != 0); }
    SDL_SyncWindow(g_win);
    geometry_note();
    InterlockedExchange(&g_ready, 1);
}

/* ---- the main thread's loop. One round: the window's events (handled by on_event as SDL takes them in), the calls other
 * threads asked to run here (SDL_RunOnMainThread), the cursor, and until the game's first frame the title's progress. */
void display_pump(int wait_ms) {
    static int cursor_shown = 1, text_active;
    static ULONGLONG t0, said;
    SDL_Event e;
    InterlockedExchange(&g_pump_seen, 1);
    if (SDL_WaitEventTimeout(&e, wait_ms)) while (SDL_PollEvent(&e)) {}
    int want_text = pc_menu_mode() == PC_SETTINGS;
    if (g_win && want_text != text_active) {
        if (want_text) SDL_StartTextInput(g_win);
        else SDL_StopTextInput(g_win);
        text_active = want_text;
    }
    if (g_focus) {                                    /* the cursor: hidden over the game's scenes, shown in menus (WM_SETCURSOR) */
        int want = pc_cursor_visible();
        if (want != cursor_shown) { if (want) SDL_ShowCursor(); else SDL_HideCursor(); cursor_shown = want; }
    } else if (!cursor_shown) { SDL_ShowCursor(); cursor_shown = 1; }
    if (!g_frames) {                                  /* until the first frame: the progress in the title (the Windows window paints it) */
        ULONGLONG now = GetTickCount64();
        if (!t0) t0 = now;
        if (now - said >= 1000) {
            char t[200];
            unsigned s = (unsigned)((now - t0) / 1000);
            said = now;
            if (s < 4) snprintf(t, sizeof t, "%s - Starting\xE2\x80\xA6", g_title);
            else snprintf(t, sizeof t, "%s - Preparing graphics\xE2\x80\xA6 %u s (longer the first time, or after a driver update)", g_title, s);
            display_set_title(g_win, t);
        }
    } else if (said) { said = 0; display_set_title(g_win, g_title); }
}
/* boot.c on macOS and Linux, in place of WaitForSingleObject(t, ms) for the game's main thread: the same results, while this
 * thread (the process's main thread) runs the window. */
DWORD display_wait_main(HANDLE t, DWORD ms) {
    ULONGLONG end = ms == INFINITE ? ~0ull : GetTickCount64() + ms;
    for (;;) {
        DWORD r = WaitForSingleObject(t, 0);
        if (r != WAIT_TIMEOUT) return r;
        ULONGLONG now = GetTickCount64();
        if (now >= end) return WAIT_TIMEOUT;
        display_pump(end - now < 10 ? (int)(end - now) : 10);
    }
}
