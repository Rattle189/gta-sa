/* Window classes, windows and the message queue. Each game window is backed
 * by an SDL window; SDL events are translated into window messages and
 * delivered to the game's window procedure. */
#include "loader.h"
#include <SDL3/SDL.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#define FN(name) uint64_t name(uint32_t *a)
#define HWND_BASE 0x00010010u
enum { WM_CREATE = 1, WM_DESTROY = 2, WM_SIZE = 5, WM_ACTIVATE = 6, WM_SETFOCUS = 7, WM_KILLFOCUS = 8, WM_CLOSE = 0x10, WM_QUIT = 0x12,
       WM_ACTIVATEAPP = 0x1c, WM_KEYDOWN = 0x100, WM_KEYUP = 0x101, WM_CHAR = 0x102, WM_MOUSEMOVE = 0x200 };

struct wclass { char name[64]; uint32_t wndproc, style, hinst; int used; };
struct window { int used; uint32_t wndproc, style, exstyle, userdata, hinst; int x, y, w, h; char title[128]; SDL_Window *sdl; };
struct msg { uint32_t hwnd, message, wparam, lparam; };
static struct wclass classes[16];
static struct window windows[8];
static uint8_t key_down[256];             /* by virtual key, for GetKeyState and GetAsyncKeyState */
static struct msg queue[256];
static unsigned qhead, qtail;
static int trace_messages = -1;

static struct window *win(uint32_t hwnd)
{
    uint32_t i = (hwnd - HWND_BASE) / 4;
    return (hwnd >= HWND_BASE && i < 8 && windows[i].used) ? &windows[i] : NULL;
}
static void post(uint32_t hwnd, uint32_t m, uint32_t wp, uint32_t lp)
{
    if (trace_messages && m != WM_MOUSEMOVE) LOG("message %#x posted (wparam %#x, lparam %#x)", m, wp, lp);
    if (qtail - qhead < 256) queue[qtail++ % 256] = (struct msg){ hwnd, m, wp, lp };
}
static uint32_t send(uint32_t hwnd, uint32_t m, uint32_t wp, uint32_t lp)
{
    struct window *w = win(hwnd);
    return w && w->wndproc ? (uint32_t)guest_call(w->wndproc, 4, hwnd, m, wp, lp) : 0;
}

/* The Direct3D bridge sizes the window to the back buffer, as fullscreen Direct3D would. */
void user_set_client_size(uint32_t hwnd, int w, int h)
{
    struct window *wn = win(hwnd);
    if (!wn) return;
    wn->w = w; wn->h = h; wn->x = wn->y = 0;
    /* With -fullscreen the SDL window covers the screen while the game keeps seeing its own size. */
    if (wn->sdl) {
        if (opt.fullscreen == 2) {                           /* -exclusive: the screen itself is switched to the closest mode it has */
            SDL_DisplayMode mode;
            if (SDL_GetClosestFullscreenDisplayMode(SDL_GetDisplayForWindow(wn->sdl), w, h, 0.0f, true, &mode)) {
                SDL_SetWindowFullscreenMode(wn->sdl, &mode);
                LOG("exclusive fullscreen: the screen is asked for %dx%d at %.0f Hz", mode.w, mode.h, mode.refresh_rate);
            } else LOG("exclusive fullscreen: the screen offers no mode near %dx%d (%s); staying borderless", w, h, SDL_GetError());
            SDL_SetWindowFullscreen(wn->sdl, true);
        }
        else if (opt.fullscreen) SDL_SetWindowFullscreen(wn->sdl, true); else SDL_SetWindowSize(wn->sdl, w, h);
        SDL_ShowWindow(wn->sdl); SDL_SyncWindow(wn->sdl);
    }
}
void user_post_message(uint32_t hwnd, uint32_t m, uint32_t wp, uint32_t lp) { post(hwnd, m, wp, lp); }
void *user_sdl_window(uint32_t hwnd) { struct window *w = win(hwnd); return w ? w->sdl : NULL; }

static uint32_t hwnd_of(SDL_WindowID id)
{
    for (int i = 0; i < 8; i++)
        if (windows[i].used && windows[i].sdl && SDL_GetWindowID(windows[i].sdl) == id) return HWND_BASE + i * 4;
    return 0;
}

/* SDL key code -> Windows virtual key */
static uint32_t vkey(SDL_Keycode k)
{
    if (k >= 'a' && k <= 'z') return k - 32;
    if (k >= '0' && k <= '9') return k;
    if (k >= SDLK_F1 && k <= SDLK_F12) return 0x70 + (k - SDLK_F1);
    if (k >= SDLK_KP_1 && k <= SDLK_KP_9) return 0x61 + (k - SDLK_KP_1);
    switch (k) {
    case SDLK_RETURN: return 0x0d; case SDLK_ESCAPE: return 0x1b; case SDLK_SPACE: return 0x20; case SDLK_TAB: return 0x09;
    case SDLK_BACKSPACE: return 0x08; case SDLK_LEFT: return 0x25; case SDLK_UP: return 0x26; case SDLK_RIGHT: return 0x27;
    case SDLK_DOWN: return 0x28; case SDLK_LSHIFT: case SDLK_RSHIFT: return 0x10; case SDLK_LCTRL: case SDLK_RCTRL: return 0x11;
    case SDLK_LALT: case SDLK_RALT: return 0x12; case SDLK_INSERT: return 0x2d; case SDLK_DELETE: return 0x2e;
    case SDLK_HOME: return 0x24; case SDLK_END: return 0x23; case SDLK_PAGEUP: return 0x21; case SDLK_PAGEDOWN: return 0x22;
    case SDLK_CAPSLOCK: return 0x14; case SDLK_PAUSE: return 0x13; case SDLK_NUMLOCKCLEAR: return 0x90;
    case SDLK_KP_0: return 0x60; case SDLK_KP_MULTIPLY: return 0x6a; case SDLK_KP_PLUS: return 0x6b; case SDLK_KP_MINUS: return 0x6d;
    case SDLK_KP_PERIOD: return 0x6e; case SDLK_KP_DIVIDE: return 0x6f; case SDLK_KP_ENTER: return 0x0d;
    case SDLK_SEMICOLON: return 0xba; case SDLK_EQUALS: return 0xbb; case SDLK_COMMA: return 0xbc; case SDLK_MINUS: return 0xbd;
    case SDLK_PERIOD: return 0xbe; case SDLK_SLASH: return 0xbf; case SDLK_GRAVE: return 0xc0; case SDLK_LEFTBRACKET: return 0xdb;
    case SDLK_BACKSLASH: return 0xdc; case SDLK_RIGHTBRACKET: return 0xdd; case SDLK_APOSTROPHE: return 0xde;
    default: return 0;
    }
}

/* Keys that Windows reports with the "extended" flag (bit 24 of lParam). The game uses the flag
 * to tell the cursor block from the numeric keypad and right-hand modifiers from left-hand ones. */
static int extended_key(SDL_Keycode k)
{
    switch (k) {
    case SDLK_LEFT: case SDLK_UP: case SDLK_RIGHT: case SDLK_DOWN: case SDLK_INSERT: case SDLK_DELETE: case SDLK_HOME: case SDLK_END:
    case SDLK_PAGEUP: case SDLK_PAGEDOWN: case SDLK_RCTRL: case SDLK_RALT: case SDLK_KP_ENTER: case SDLK_KP_DIVIDE: case SDLK_NUMLOCKCLEAR:
        return 1;
    default: return 0;
    }
}

/* MapVirtualKeyA: only "virtual key to character" (type 2) is answered, for a US layout. */
FN(u_MapVirtualKeyA)
{
    static const char oem[] = { [0xba - 0xba] = ';', '=', ',', '-', '.', '/', '`' };
    uint32_t vk = a[0];
    if (a[1] != 2) return 0;
    if ((vk >= 'A' && vk <= 'Z') || (vk >= '0' && vk <= '9') || vk == 0x20 || vk == 0x0d || vk == 0x1b || vk == 0x09 || vk == 0x08) return vk;
    if (vk >= 0x60 && vk <= 0x69) return '0' + (vk - 0x60);
    if (vk >= 0xba && vk <= 0xc0) return oem[vk - 0xba];
    switch (vk) {
    case 0x6a: return '*'; case 0x6b: return '+'; case 0x6d: return '-'; case 0x6e: return '.'; case 0x6f: return '/';
    case 0xdb: return '['; case 0xdc: return '\\'; case 0xdd: return ']'; case 0xde: return '\'';
    default: return 0;
    }
}

/* Mouse state for DirectInput: relative motion since the last read, and buttons. */
static int mouse_dx, mouse_dy, mouse_dz; static uint8_t mouse_buttons[8];
void user_mouse_state(int32_t *out3, uint8_t *buttons8)
{
    out3[0] = mouse_dx; out3[1] = mouse_dy; out3[2] = mouse_dz;
    mouse_dx = mouse_dy = mouse_dz = 0;
    memcpy(buttons8, mouse_buttons, 8);
}

/* Debugging aid for the radio equaliser, SA_EQLOG=1 on the 1.0 US game: print the radio manager's bass state whenever
 * it changes (which station and bass mode it wants and has, its state, the menu's Radio EQ switch). */
static void radio_trace(void)
{
    static int on = -1; static uint32_t last[12];
    if (on < 0) on = getenv("SA_EQLOG") && image_base == 0x400000 && image_size >= 0x800000;
    if (!on) return;
    const uint8_t *m = P(0x8cb6f8), *hw = P(0xb5f8b8), *f = P(0xb7cb48), *menu = P(0xba6799);
    uint32_t st, hb; memcpy(&st, m + 0x68, 4); memcpy(&hb, hw + 0xd90, 4);
    uint32_t now[12] = { m[0], m[1], m[3], m[4], st, m[0xad], m[0xae], m[0xe9], m[0xea], hb, (uint32_t)(f[0] | f[1] << 4), menu[0] };
    if (!memcmp(now, last, sizeof now)) return;
    memcpy(last, now, sizeof now);
    LOG("radio: active %u flags %u/%u, bass option %u (menu switch %u), state %u, wants station %u bass %u, has station %u bass %u, sound layer bass %u, frontend %02x",
        now[0], now[1], now[2], now[3], now[11], now[4], now[5], now[6], now[7], now[8], now[9], now[10]);
}

/* Test aid: SA_AUTOKEYS="5000:28,5500:13:2000" presses virtual key 0x28 five seconds after the
 * first message poll, then 0x13 (decimal key numbers, milliseconds). */
static int in_background;                 /* -background and another window has the focus */
static int keep_running(void) { static int v = -1; if (v < 0) v = opt.background || getenv("SA_BACKGROUND") != NULL; return v; }
static void scripted_keys(void)
{
    static const char *script; static int init; static uint64_t start; static uint32_t release_vk, release_at, ext, release_vk2;
    uint32_t now = (uint32_t)(SDL_GetTicks());
    if (!init) { init = 1; script = getenv("SA_AUTOKEYS"); start = now; }
    uint32_t h = 0;
    for (int i = 0; i < 8; i++) if (windows[i].used) { h = HWND_BASE + i * 4; break; }
    if (release_vk && now >= release_at) { post(h, WM_KEYUP, release_vk, 0xc0000001u | ext); key_down[release_vk & 0xff] = 0; release_vk = 0;
        if (release_vk2) { post(h, WM_KEYUP, release_vk2, 0xc0000001u); key_down[release_vk2 & 0xff] = 0; release_vk2 = 0; } }
    if (!script || !*script || release_vk) return;
    unsigned at = 0, vk = 0, hold = 80, vk2 = 0;     /* time:key[:hold ms[:second key held with it]] */
    if (sscanf(script, "%u:%u:%u:%u", &at, &vk, &hold, &vk2) < 2) { script = NULL; return; }
    if (now - start < at) return;
    LOG("scripted key %u", vk);
    if (vk == 1000 || vk == 1001) {          /* testing: pretend the window lost (1000) or regained (1001) the focus */
        SDL_Event ev = { 0 }; ev.type = vk == 1000 ? SDL_EVENT_WINDOW_FOCUS_LOST : SDL_EVENT_WINDOW_FOCUS_GAINED;
        ev.window.windowID = SDL_GetWindowID(win(h)->sdl); SDL_PushEvent(&ev);
        script = strchr(script, ','); if (script) script++;
        return;
    }
    if (vk == 1002) {                        /* testing: the mouse moves to (518, 533), or to (hold, second number) */
        SDL_Event ev = { 0 }; ev.type = SDL_EVENT_MOUSE_MOTION; ev.motion.windowID = SDL_GetWindowID(win(h)->sdl);
        ev.motion.x = hold == 80 ? 518 : (float)hold; ev.motion.y = vk2 ? (float)vk2 : 533; ev.motion.xrel = 3; ev.motion.yrel = 2; SDL_PushEvent(&ev);
        script = strchr(script, ','); if (script) script++;
        return;
    }
    if (vk == 1003 || vk == 1004) {          /* testing: the left button goes down (1003) or up (1004) at (518, 533) */
        SDL_Event ev = { 0 }; ev.type = vk == 1003 ? SDL_EVENT_MOUSE_BUTTON_DOWN : SDL_EVENT_MOUSE_BUTTON_UP; ev.button.windowID = SDL_GetWindowID(win(h)->sdl);
        ev.button.button = 1; ev.button.down = vk == 1003; ev.button.clicks = 1; ev.button.x = 518; ev.button.y = 533; SDL_PushEvent(&ev);
        script = strchr(script, ','); if (script) script++;
        return;
    }
    ext = ((vk >= 0x21 && vk <= 0x28) || vk == 0x2d || vk == 0x2e) ? 0x1000000 : 0;
    key_down[vk & 0xff] = 1;
    post(h, WM_KEYDOWN, vk, 1 | ext); release_vk = vk; release_at = now + hold;
    if (vk2) { key_down[vk2 & 0xff] = 1; post(h, WM_KEYDOWN, vk2, 1); release_vk2 = vk2; }
    script = strchr(script, ','); if (script) script++;
}

static void pump_sdl(void)
{
    SDL_Event e;
    scripted_keys();
    if (in_background && !getenv("SA_AUTOKEYS"))       /* never stay deaf if the "focus is back" event went missing */
        for (int i = 0; i < 8; i++)
            if (windows[i].used && windows[i].sdl && (SDL_GetWindowFlags(windows[i].sdl) & SDL_WINDOW_INPUT_FOCUS)) { in_background = 0; LOG("window: has the focus again"); break; }
    radio_trace();
    while (SDL_PollEvent(&e)) {
        uint32_t h;
        switch (e.type) {
        case SDL_EVENT_QUIT:
            for (int i = 0; i < 8; i++) if (windows[i].used) { post(HWND_BASE + i * 4, WM_CLOSE, 0, 0); break; }
            break;
        case SDL_EVENT_WINDOW_CLOSE_REQUESTED:
            if ((h = hwnd_of(e.window.windowID))) post(h, WM_CLOSE, 0, 0);
            break;
        case SDL_EVENT_WINDOW_FOCUS_GAINED:
            LOG("window: focus gained");
            if ((h = hwnd_of(e.window.windowID))) {
                if (in_background) in_background = 0;       /* the game was never told it lost the focus */
                else { post(h, WM_ACTIVATEAPP, 1, 0); post(h, WM_ACTIVATE, 1, 0); post(h, WM_SETFOCUS, 0, 0); }
                if (!getenv("SA_NO_MOUSE_GRAB")) SDL_SetWindowRelativeMouseMode(win(h)->sdl, true);   /* the game draws its own pointer */
            }
            break;
        case SDL_EVENT_WINDOW_FOCUS_LOST:
            LOG("window: focus lost");
            if ((h = hwnd_of(e.window.windowID))) {
                if (keep_running()) {
                    /* -background: the game is not told, so it and its sound carry on. Let go of everything held
                     * and keep input away from it until the focus is back. */
                    in_background = 1;
                    for (uint32_t vk = 8; vk < 256; vk++) if (key_down[vk]) { key_down[vk] = 0; post(h, WM_KEYUP, vk, 0xc0000001u); }
                    memset(key_down, 0, sizeof key_down);
                    mouse_dx = mouse_dy = mouse_dz = 0;
                }
                else { post(h, WM_KILLFOCUS, 0, 0); post(h, WM_ACTIVATE, 0, 0); post(h, WM_ACTIVATEAPP, 0, 0); }
                SDL_SetWindowRelativeMouseMode(win(h)->sdl, false);
                memset(mouse_buttons, 0, sizeof mouse_buttons);
            }
            break;
        case SDL_EVENT_WINDOW_RESIZED:
            if ((h = hwnd_of(e.window.windowID)) && !opt.fullscreen) {
                win(h)->w = e.window.data1; win(h)->h = e.window.data2;
                post(h, WM_SIZE, 0, (uint32_t)(e.window.data2 << 16 | (e.window.data1 & 0xffff)));
            }
            break;
        case SDL_EVENT_KEY_DOWN: case SDL_EVENT_KEY_UP:
            if (in_background) break;
            if ((h = hwnd_of(e.key.windowID)) && vkey(e.key.key)) {
                int down = e.type == SDL_EVENT_KEY_DOWN;
                key_down[vkey(e.key.key) & 0xff] = (uint8_t)down;
                post(h, down ? WM_KEYDOWN : WM_KEYUP, vkey(e.key.key),
                     (e.key.scancode & 0xff) << 16 | 1 | (down ? 0 : 0xc0000000u) | (extended_key(e.key.key) ? 0x1000000 : 0));
            }
            break;
        case SDL_EVENT_TEXT_INPUT:
            if (in_background) break;
            if ((h = hwnd_of(e.text.windowID)))
                for (const char *c = e.text.text; *c; c++) if ((unsigned char)*c < 0x80) post(h, WM_CHAR, *c, 1);
            break;
        case SDL_EVENT_MOUSE_WHEEL:
            if (in_background) break;
            mouse_dz += (int)(e.wheel.y * 120);
            break;
        case SDL_EVENT_MOUSE_MOTION:
            if (in_background) break;
            mouse_dx += (int)e.motion.xrel; mouse_dy += (int)e.motion.yrel;
            if ((h = hwnd_of(e.motion.windowID))) post(h, WM_MOUSEMOVE, 0, (uint32_t)((int)e.motion.y << 16 | ((int)e.motion.x & 0xffff)));
            break;
        case SDL_EVENT_MOUSE_BUTTON_DOWN: case SDL_EVENT_MOUSE_BUTTON_UP:
            if (in_background) break;
            if (e.button.button >= 1 && e.button.button <= 5) {
                static const int di[6] = { 0, 0, 2, 1, 3, 4 };  /* SDL left, middle, right -> DirectInput 0, 2, 1 */
                mouse_buttons[di[e.button.button]] = e.type == SDL_EVENT_MOUSE_BUTTON_DOWN ? 0x80 : 0;
                { static const uint8_t vk_of[4] = { 0, 1, 4, 2 }; key_down[vk_of[e.button.button]] = e.type == SDL_EVENT_MOUSE_BUTTON_DOWN; }
            }
            if ((h = hwnd_of(e.button.windowID)) && e.button.button <= 3) {
                static const uint32_t base[4] = { 0, 0x201, 0x207, 0x204 };   /* left, middle, right */
                post(h, base[e.button.button] + (e.type == SDL_EVENT_MOUSE_BUTTON_UP), 0,
                     (uint32_t)((int)e.button.y << 16 | ((int)e.button.x & 0xffff)));
            }
            break;
        }
    }
}

FN(u_True) { return 1; }
FN(u_Zero0) { return 0; }
FN(u_Zero1) { return 0; }
FN(u_Zero2) { return 0; }
FN(u_Zero4) { return 0; }
FN(u_SystemParametersInfoA) { return 1; }
FN(u_GetKeyState)
{
    SDL_Keymod m = SDL_GetModState(); int down = 0;
    switch (a[0]) {
    case 0x10: down = m & SDL_KMOD_SHIFT; break; case 0xa0: down = m & SDL_KMOD_LSHIFT; break; case 0xa1: down = m & SDL_KMOD_RSHIFT; break;
    case 0x11: down = m & SDL_KMOD_CTRL; break; case 0xa2: down = m & SDL_KMOD_LCTRL; break; case 0xa3: down = m & SDL_KMOD_RCTRL; break;
    case 0x12: down = m & SDL_KMOD_ALT; break; case 0xa4: down = m & SDL_KMOD_LALT; break; case 0xa5: down = m & SDL_KMOD_RALT; break;
    case 0x14: return (m & SDL_KMOD_CAPS) ? 1 : 0;
    case 0x90: return (m & SDL_KMOD_NUM) ? 1 : 0;
    default: down = a[0] < 256 && key_down[a[0]];
    }
    return down ? 0x8000 : 0;
}
FN(u_GetForegroundWindow) { for (uint32_t i = 0; i < 8; i++) if (windows[i].used) return HWND_BASE + 4 * i; return 0; }
FN(u_GetCursorPos) { float x, y; SDL_GetMouseState(&x, &y); int32_t *p = P(a[0]); p[0] = (int32_t)x; p[1] = (int32_t)y; return 1; }
FN(u_GetKeyboardLayout) { return 0x04090409; }
FN(u_LoadResourceHandle) { return 0x00020001; }
FN(u_DestroyWindow);
FN(u_DefWindowProcA)
{
    if (a[1] == WM_CLOSE) { uint32_t h[1] = { a[0] }; u_DestroyWindow(h); }
    return a[1] == 0x81;                                   /* WM_NCCREATE must return TRUE */
}
FN(u_SetWindowTextA) { struct window *w = win(a[0]); if (w && w->sdl) SDL_SetWindowTitle(w->sdl, P(a[1])); return 1; }

FN(u_RegisterClassA)
{
    uint32_t *wc = P(a[0]);
    for (int i = 0; i < 16; i++)
        if (!classes[i].used) {
            classes[i].used = 1; classes[i].style = wc[0]; classes[i].wndproc = wc[1]; classes[i].hinst = wc[4];
            snprintf(classes[i].name, sizeof classes[i].name, "%s", wc[9] > 0xffff ? (char *)P(wc[9]) : "#atom");
            LOG("RegisterClassA(\"%s\", wndproc %#x)", classes[i].name, wc[1]);
            return 0xc000 + i;
        }
    return 0;
}

FN(u_CreateWindowExA)
{
    struct wclass *c = NULL;
    for (int i = 0; i < 16; i++)
        if (classes[i].used && (a[1] > 0xffff ? !strcasecmp(classes[i].name, P(a[1])) : a[1] == 0xc000u + i)) c = &classes[i];
    if (!c) { LOG("CreateWindowExA: unknown class"); set_err(1407); return 0; }
    for (int i = 0; i < 8; i++)
        if (!windows[i].used) {
            struct window *w = &windows[i];
            *w = (struct window){ .used = 1, .wndproc = c->wndproc, .style = a[3], .exstyle = a[0], .hinst = a[10],
                                  .x = (int)a[4] == (int)0x80000000 ? 0 : (int)a[4], .y = (int)a[5] == (int)0x80000000 ? 0 : (int)a[5],
                                  .w = (int)a[6] == (int)0x80000000 ? 640 : (int)a[6], .h = (int)a[7] == (int)0x80000000 ? 480 : (int)a[7] };
            snprintf(w->title, sizeof w->title, "%s", a[2] ? (char *)P(a[2]) : "");
            uint32_t hwnd = HWND_BASE + i * 4;
            if (!SDL_WasInit(SDL_INIT_VIDEO) && !SDL_Init(SDL_INIT_VIDEO)) LOG("SDL video is unavailable (%s): the window stays headless", SDL_GetError());
            if (SDL_WasInit(SDL_INIT_VIDEO)) {
                w->sdl = SDL_CreateWindow(w->title, w->w, w->h, SDL_WINDOW_HIDDEN | (d3d9_uses_opengl() ? SDL_WINDOW_OPENGL : SDL_WINDOW_VULKAN));
                if (!w->sdl) w->sdl = SDL_CreateWindow(w->title, w->w, w->h, SDL_WINDOW_HIDDEN);
                if (!w->sdl) LOG("SDL_CreateWindow failed: %s", SDL_GetError());
                else SDL_StartTextInput(w->sdl);
            }
            LOG("CreateWindowExA(class \"%s\", title \"%s\", style %#x, %dx%d at %d,%d) -> hwnd %#x", c->name, w->title, a[3], w->w, w->h, w->x, w->y, hwnd);
            uint32_t *cs = lalloc(48, 1);      /* CREATESTRUCTA */
            cs[0] = a[11]; cs[1] = a[10]; cs[2] = a[9]; cs[3] = a[8]; cs[4] = w->h; cs[5] = w->w; cs[6] = w->y; cs[7] = w->x;
            cs[8] = a[3]; cs[9] = a[2]; cs[10] = a[1]; cs[11] = a[0];
            uint32_t r = send(hwnd, WM_CREATE, 0, G(cs));
            lfree(cs);
            if (r == 0xffffffffu) { w->used = 0; return 0; }
            return hwnd;
        }
    return 0;
}

FN(u_ShowWindow)
{
    if (!win(a[0]) || !a[1]) return 0;
    struct window *w = win(a[0]);
    if (w->sdl) SDL_ShowWindow(w->sdl);
    post(a[0], WM_ACTIVATEAPP, 1, 0); post(a[0], WM_ACTIVATE, 1, 0); post(a[0], WM_SETFOCUS, 0, 0);
    post(a[0], WM_SIZE, 0, (uint32_t)(w->h << 16 | (w->w & 0xffff)));
    return 0;
}
FN(u_DestroyWindow) { struct window *w = win(a[0]); if (!w) return 0;
                      send(a[0], WM_DESTROY, 0, 0);
                      if (w->sdl) SDL_DestroyWindow(w->sdl);
                      w->used = 0; return 1; }
FN(u_GetRect) { struct window *w = win(a[0]); int32_t *r = P(a[1]); if (!w) return 0; r[0] = r[1] = 0; r[2] = w->w; r[3] = w->h; return 1; }
FN(u_AdjustRect) { return 1; }                             /* no borders: client area equals the window */
FN(u_SetWindowPos) { struct window *w = win(a[0]); if (!w) return 0;
                     if (!(a[6] & 2)) { w->x = a[2]; w->y = a[3]; }
                     if (!(a[6] & 1)) { w->w = a[4]; w->h = a[5]; if (w->sdl) SDL_SetWindowSize(w->sdl, w->w, w->h); }
                     return 1; }
FN(u_GetWindowPlacement) { uint32_t *p = P(a[1]); struct window *w = win(a[0]); if (!w) return 0;
                           memset(p, 0, 44); p[0] = 44; p[2] = 1; p[7] = w->x; p[8] = w->y; p[9] = w->x + w->w; p[10] = w->y + w->h; return 1; }
static uint32_t *long_slot(struct window *w, int idx)
{
    return idx == -4 ? &w->wndproc : idx == -16 ? &w->style : idx == -20 ? &w->exstyle : idx == -21 ? &w->userdata : idx == -6 ? &w->hinst : NULL;
}
FN(u_GetWindowLongA) { struct window *w = win(a[0]); uint32_t *s = w ? long_slot(w, (int)a[1]) : NULL; return s ? *s : 0; }
FN(u_SetWindowLongA) { struct window *w = win(a[0]); uint32_t *s = w ? long_slot(w, (int)a[1]) : NULL; if (!s) return 0;
                       uint32_t old = *s; *s = a[2]; return old; }
FN(u_PeekMessageA)
{
    if (trace_messages < 0) trace_messages = getenv("SA_MSG_TRACE") != NULL;
    if (qhead == qtail) pump_sdl();
    if (qhead == qtail) return 0;
    struct msg *m = &queue[qhead % 256]; uint32_t *out = P(a[0]);
    memset(out, 0, 28); out[0] = m->hwnd; out[1] = m->message; out[2] = m->wparam; out[3] = m->lparam;
    if (a[4] & 1) qhead++;
    return 1;
}
FN(u_DispatchMessageA) { uint32_t *m = P(a[0]); return send(m[0], m[1], m[2], m[3]); }
FN(u_SendMessageA) { return send(a[0], a[1], a[2], a[3]); }
FN(u_PostQuitMessage) { post(0, WM_QUIT, a[0], 0); return 0; }
FN(u_DialogBoxParamA) { LOG("DialogBoxParamA(template %#x, dlgproc %#x): dialogs are not supported, answering 0", a[1], a[3]); return 0; }
