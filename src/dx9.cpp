/* Direct3D 9 bridge: the 32-bit game talks to proxy COM objects, and each
 * call is forwarded to DXVK's 64-bit Direct3D 9 implementation.
 *
 * Most methods are forwarded by a table generated from d3d9.h
 * (tools/gen_d3d9.py). Hand-written handlers cover the cases where the
 * 32-bit and 64-bit layouts differ: window handles, presentation
 * parameters, and locks. A lock hands the game a buffer below 4 GiB and
 * copies it to DXVK's real pointer on unlock. */
#include "loader.h"
#include <SDL3/SDL.h>
#include <d3d9.h>
#include <dlfcn.h>
#include <sys/mman.h>
#include <unistd.h>
#include <libgen.h>
#include <limits.h>
#include <mutex>
#include <string>
#include <climits>
#include <vector>
#include <unistd.h>
#include <unordered_map>
#include <cstring>
#include <cstdlib>

struct MethodDesc { int slot; const char *name; int nargs; const char *sig; int ret_float; };
struct IfaceDesc { const char *name; const MethodDesc *methods; size_t count; };
#include "d3d9_table.inc"
#define NIFACES (sizeof ifaces / sizeof ifaces[0])

struct Proxy { void *host; int iface; };
static std::mutex map_lock;
static std::unordered_map<void *, uint32_t> proxies;        /* host object -> guest proxy */

static Proxy *proxy(uint32_t guest) { return (Proxy *)COM_DATA(guest); }
template <class T> static T *host(uint32_t guest) { return guest ? (T *)proxy(guest)->host : nullptr; }

static uint32_t wrap(void *h, int iface, bool fresh);

/* ---- generic forwarding ------------------------------------------------ */
typedef uint64_t (*HostFn)(float, uintptr_t, uintptr_t, uintptr_t, uintptr_t, uintptr_t, uintptr_t, uintptr_t,
                           uintptr_t, uintptr_t, uintptr_t, uintptr_t, uintptr_t);
static HostFn host_method(void *h, int slot) { return (HostFn)(*(void ***)h)[slot]; }

/* SA_D3D_CENSUS=1 (with SA_FPS=1): which Direct3D calls, render states and formats the game and its plugins use. */
#include <map>
static std::map<std::string, uint64_t> census;
static bool census_on = getenv("SA_D3D_CENSUS") != nullptr;
static void census_dump()
{
    if (!census_on) return;
    std::string out;
    for (auto &e : census) out += e.first + "=" + std::to_string(e.second) + " ";
    fprintf(stderr, "[sa] d3d census: %s\n", out.c_str());
}
static uint64_t generic(uint32_t *a)
{
    const MethodDesc *m = (const MethodDesc *)call_ctx();
    if (census_on) {
        std::lock_guard<std::mutex> g(map_lock);
        census[m->name]++;
        const char *n = m->name;
        if (!strcmp(n, "SetRenderState")) { census["RS:" + std::to_string(a[1])]++; if (a[1] == 25 || a[1] == 24) census["RSV:" + std::to_string(a[1]) + ":" + std::to_string(a[2])]++; }
        else if (!strcmp(n, "SetTextureStageState")) census["TSS:" + std::to_string(a[2]) + ":" + std::to_string(a[3])]++;
        else if (!strcmp(n, "SetSamplerState")) { census["SS:" + std::to_string(a[2])]++; if (a[2] >= 5 && a[2] <= 10) census["SSV:" + std::to_string(a[2]) + ":" + std::to_string(a[3])]++; }
        else if (!strcmp(n, "SetFVF")) census["FVF:" + std::to_string(a[1])]++;
        else if (!strcmp(n, "CreateTexture")) census["TEXFMT:" + std::to_string(a[5]) + ":usage" + std::to_string(a[4])]++;
        else if (!strcmp(n, "DrawPrimitive") || !strcmp(n, "DrawIndexedPrimitive") || !strcmp(n, "DrawPrimitiveUP") || !strcmp(n, "DrawIndexedPrimitiveUP")) census[std::string(n) + ":type" + std::to_string(a[1])]++;
        else if (!strcmp(n, "SetTransform")) census["XFORM:" + std::to_string(a[1])]++;
        else if (!strcmp(n, "CreateVertexShader") || !strcmp(n, "CreatePixelShader")) {
            uint32_t off = 0, tok = *(uint32_t *)P(a[1]); const char *mod = module_containing(a[-1], &off);
            uint32_t len = 0; while (((uint32_t *)P(a[1]))[len] != 0x0000ffff && len < 4096) len++;
            LOG("census: %s version %#x, %u tokens, asked for by %s at %#x", n, tok, len, mod ? mod : "the game", a[-1]);
            if (const char *dir = getenv("SA_SHADER_DUMP")) {        /* keep the token stream, to test the shader translator on */
                static int serial; char path[PATH_MAX]; snprintf(path, sizeof path, "%s/%s%02d.bin", dir, n[6] == 'V' ? "vs" : "ps", serial++);
                if (FILE *f = fopen(path, "wb")) { fwrite(P(a[1]), 4, len + 1, f); fclose(f); }
            }
        }
        else if ((!strcmp(n, "DrawIndexedPrimitive") || !strcmp(n, "DrawPrimitive") || !strcmp(n, "DrawPrimitiveUP")) ) { }
        else if (!strcmp(n, "CreateVertexBuffer")) census["VBFVF:" + std::to_string(a[3]) + ":usage" + std::to_string(a[2])]++;
    }
    uintptr_t v[12] = { (uintptr_t)proxy(a[0])->host };
    void *out[4]; uint32_t out_guest[4]; int out_iface[4], nout = 0, n = 1;
    float f = 0;
    for (const char *s = m->sig; *s; s++, n++) {
        uint32_t g = a[n];
        switch (*s) {
        case 'f': memcpy(&f, &g, 4); n--; a++; break;       /* floats travel in xmm0, not the integer list */
        case 'o': v[n] = g ? (uintptr_t)proxy(g)->host : 0; break;
        case 'O': out[nout] = nullptr; out_guest[nout] = g; out_iface[nout] = *++s - 'A';
                  v[n] = g ? (uintptr_t)&out[nout] : 0; nout++; break;
        case 'z': v[n] = 0; break;
        case 'w': v[n] = (uintptr_t)user_sdl_window(g); break;
        default: v[n] = g;
        }
    }
    uint64_t r = host_method((void *)v[0], m->slot)(f, v[0], v[1], v[2], v[3], v[4], v[5], v[6], v[7], v[8], v[9], v[10], v[11]);
    for (int i = 0; i < nout; i++)
        if (out_guest[i])
            *(uint32_t *)P(out_guest[i]) = (int32_t)r >= 0 ? wrap(out[i], out_iface[i], !strncmp(m->name, "Create", 6)) : 0;
    return (uint32_t)r;
}

static uint64_t qi(uint32_t *a)
{
    host<IUnknown>(a[0])->AddRef();
    *(uint32_t *)P(a[2]) = a[0];
    return 0;
}

static uint64_t release(uint32_t *a)
{
    void *h = proxy(a[0])->host;
    uint32_t r = ((IUnknown *)h)->Release();
    if (!r) {
        std::lock_guard<std::mutex> g(map_lock);
        auto it = proxies.find(h);
        if (it != proxies.end() && it->second == a[0]) proxies.erase(it);
    }
    return r;
}

/* ---- presentation parameters and device creation ----------------------- */
static uint32_t guest_focus_hwnd, creation[4];

static bool note_mode(UINT w, UINT h, D3DFORMAT f);
static void pp_to_host(const uint32_t *g, D3DPRESENT_PARAMETERS *h, uint32_t fallback_hwnd)
{
    memset(h, 0, sizeof *h);
    h->BackBufferWidth = g[0]; h->BackBufferHeight = g[1]; h->BackBufferFormat = (D3DFORMAT)g[2]; h->BackBufferCount = g[3];
    h->MultiSampleType = (D3DMULTISAMPLE_TYPE)g[4]; h->MultiSampleQuality = g[5]; h->SwapEffect = (D3DSWAPEFFECT)g[6];
    h->hDeviceWindow = (HWND)user_sdl_window(g[7] ? g[7] : fallback_hwnd);
    h->Windowed = g[8]; h->EnableAutoDepthStencil = g[9]; h->AutoDepthStencilFormat = (D3DFORMAT)g[10];
    h->Flags = g[11]; h->FullScreen_RefreshRateInHz = g[12]; h->PresentationInterval = g[13];
    /* Direct3D always runs windowed. -fullscreen makes the SDL window cover the screen and DXVK
     * stretches the back buffer to it, so the display mode is never changed. */
    if (!h->Windowed) { h->Windowed = TRUE; h->FullScreen_RefreshRateInHz = 0; }
    if (h->BackBufferWidth && h->BackBufferHeight)
        user_set_client_size(g[7] ? g[7] : fallback_hwnd, h->BackBufferWidth, h->BackBufferHeight);
}
static void pp_to_guest(const D3DPRESENT_PARAMETERS *h, uint32_t *g)
{
    g[0] = h->BackBufferWidth; g[1] = h->BackBufferHeight; g[2] = h->BackBufferFormat; g[3] = h->BackBufferCount;
}

static bool use_gl_now();
static uint64_t create_device(uint32_t *a)
{
    D3DPRESENT_PARAMETERS pp; uint32_t *gpp = (uint32_t *)P(a[5]);
    pp_to_host(gpp, &pp, a[3]);
    IDirect3DDevice9 *dev = nullptr;
    if (!note_mode(pp.BackBufferWidth, pp.BackBufferHeight, pp.BackBufferFormat)) {
        if (!getenv("SA_RESTARTED")) {
            LOG("the game picked %ux%u; starting again with the list arranged for the options given", pp.BackBufferWidth, pp.BackBufferHeight);
            loader_restart();
        }
        LOG("the game chose %ux%u, not what the options ask for. Either it rejects that size (San Andreas 1.0 only takes 4:3, 5:4, "
            "5:3 and 16:10), or it has no saved display settings yet: play once, quit from the menu, and try again.",
            pp.BackBufferWidth, pp.BackBufferHeight);
    }
    LOG("IDirect3D9::CreateDevice: %ux%u format %u, %s (game asked for %s), behaviour %#x", pp.BackBufferWidth, pp.BackBufferHeight,
        pp.BackBufferFormat, pp.Windowed ? "windowed" : "fullscreen", gpp[8] ? "windowed" : "fullscreen", a[4]);
    HRESULT hr = host<IDirect3D9>(a[0])->CreateDevice(a[1], (D3DDEVTYPE)a[2], (HWND)user_sdl_window(a[3]),
                                                      a[4] | D3DCREATE_FPU_PRESERVE, &pp, &dev);
    LOG("  -> %s (%#x)", SUCCEEDED(hr) ? use_gl_now() ? "device created by the OpenGL renderer" : "device created by DXVK" : "failed", (unsigned)hr);
    if (SUCCEEDED(hr)) { pp_to_guest(&pp, gpp); guest_focus_hwnd = a[3]; creation[0] = a[1]; creation[1] = a[2]; creation[2] = a[3]; creation[3] = a[4]; }
    *(uint32_t *)P(a[6]) = SUCCEEDED(hr) ? wrap(dev, I_Device9, true) : 0;
    return (uint32_t)hr;
}
static uint64_t device_reset(uint32_t *a)
{
    D3DPRESENT_PARAMETERS pp; uint32_t *gpp = (uint32_t *)P(a[1]);
    pp_to_host(gpp, &pp, guest_focus_hwnd);
    HRESULT hr = host<IDirect3DDevice9>(a[0])->Reset(&pp);
    LOG("IDirect3DDevice9::Reset(%ux%u) -> %#x", pp.BackBufferWidth, pp.BackBufferHeight, (unsigned)hr);
    if (SUCCEEDED(hr)) note_mode(pp.BackBufferWidth, pp.BackBufferHeight, pp.BackBufferFormat);
    if (SUCCEEDED(hr)) pp_to_guest(&pp, gpp);
    return (uint32_t)hr;
}
static uint64_t device_creation_params(uint32_t *a) { memcpy(P(a[1]), creation, 16); return 0; }

static uint64_t lock_count, lock_bytes;                     /* lock statistics, reported with SA_FPS */

/* ---- display modes -------------------------------------------------------
 * Direct3D runs windowed here, so the adapter's mode list is ours to choose, and it is the only
 * way the command line options can reach the game. How the game uses the list (learned by
 * watching its calls): entry 0 is the desktop, then come the 16-bit modes and the 32-bit ones,
 * with repeated sizes dropped. It picks the entry whose position is stored in its settings
 * file; a position past the end makes it quit, and an entry it does not accept, or no settings,
 * makes it look for 800x600 in 32-bit.
 *
 * So to offer a different size or depth, the wanted mode has to sit at the position the game is
 * going to pick. The loader learns that position from the mode the game last created a device
 * with and keeps it in its own file ("video-mode"). When the game still picks something else,
 * the position is corrected and the loader starts again, once. */
struct Size { UINT w, h; };
static std::vector<Size> list16, list32;
static int known_pos = -1;                                  /* position the game picked last time, or -1 */
static bool plain_layout = true;                            /* the list is the one served without options */

static void place(std::vector<Size> &l, size_t at, Size s)     /* put s at l[at], keeping sizes unique */
{
    for (size_t i = 0; i < l.size(); i++) if (l[i].w == s.w && l[i].h == s.h) { std::swap(l[i], l[at]); return; }
    l[at] = s;
}
static void build_modes()
{
    /* Sizes the game accepts and that fit most screens. The list is fixed, not taken from the
     * display, so that a stored position means the same thing on every start. */
    static const Size common[] = { {640,480}, {800,600}, {1024,768}, {1152,864}, {1280,800}, {1280,960}, {1280,1024},
                                   {1440,900}, {1680,1050} };
    std::vector<Size> base(common, common + sizeof common / sizeof *common);
    list16 = list32 = base;
    /* Widescreen sizes, which the game only accepts with a widescreen fix, and the screen's own size. They come
     * after the others and only in the 32-bit list, so that every older position keeps its meaning. */
    static const Size wide[] = { {1280,720}, {1366,768}, {1600,900}, {1920,1080}, {1920,1200}, {2560,1080}, {2560,1440}, {3440,1440}, {3840,2160} };
    for (const Size &sz : wide) list32.push_back(sz);
    if (const SDL_DisplayMode *dm = SDL_GetDesktopDisplayMode(SDL_GetPrimaryDisplay())) {
        bool have = false; for (const Size &sz : list32) if ((int)sz.w == dm->w && (int)sz.h == dm->h) have = true;
        if (!have && dm->w >= 640 && dm->h >= 480) list32.push_back({ (UINT)dm->w, (UINT)dm->h });
    }
    char path[PATH_MAX]; loader_state_path(path, sizeof path, "video-mode");
    if (known_pos < 0) if (FILE *f = fopen(path, "r")) { if (fscanf(f, "%d", &known_pos) != 1) known_pos = -1; fclose(f); }
    if (!opt.width && !opt.depth) return;

    size_t n = base.size(), n32 = list32.size();
    int k = known_pos - 1;                                  /* index into the two lists laid end to end */
    if (k < 0 || k >= (int)(n + n32)) return;               /* not known yet: create_device finds out */
    plain_layout = false;
    int depth = opt.depth ? opt.depth : k < (int)n ? 16 : 32;
    Size want = opt.width ? Size{ (UINT)opt.width, (UINT)opt.height } : k < (int)n ? list16[k] : list32[k - n];
    if (depth == 32 && k < (int)n) { list16.clear(); place(list32, k, want); }          /* 32-bit modes move up */
    else if (depth == 16 && k >= (int)n) {
        for (size_t i = list16.size(); i <= (size_t)k; i++) list16.push_back({ 16 + (UINT)i, 8 });   /* filler the game ignores */
        place(list16, k, want);
        list32.assign(1, { 800, 600 });
    }
    else place(depth == 16 ? list16 : list32, depth == 16 ? k : k - n, want);
}
static int mode_position(UINT w, UINT h, int depth)
{
    for (size_t i = 0; i < list16.size(); i++) if (depth == 16 && list16[i].w == w && list16[i].h == h) return 1 + i;
    for (size_t i = 0; i < list32.size(); i++) if (depth == 32 && list32[i].w == w && list32[i].h == h) return 1 + list16.size() + i;
    return -1;
}
/* Called when the game has chosen a mode. Remembers its position, unless the game fell back to
 * something the options did not ask for. Returns true when the mode is the one asked for. */
static bool note_mode(UINT w, UINT h, D3DFORMAT f)
{
    int depth = f == D3DFMT_R5G6B5 || f == D3DFMT_X1R5G5B5 ? 16 : 32, pos = mode_position(w, h, depth);
    bool as_asked = (!opt.width || ((UINT)opt.width == w && (UINT)opt.height == h)) && (!opt.depth || opt.depth == depth);
    if (pos > 0 && pos != known_pos && (as_asked || plain_layout)) {
        char path[PATH_MAX]; loader_state_path(path, sizeof path, "video-mode");
        if (FILE *fp = fopen(path, "w")) { fprintf(fp, "%d\n", pos); fclose(fp); }
        known_pos = pos;
    }
    return as_asked;
}
static std::vector<Size> *mode_list(UINT f) { return f == D3DFMT_R5G6B5 ? &list16 : f == D3DFMT_X8R8G8B8 ? &list32 : nullptr; }
static uint64_t d3d_mode_count(uint32_t *a)
{
    if (list32.empty()) build_modes();
    auto *l = mode_list(a[2]);
    return l ? l->size() : 0;
}
static uint64_t d3d_enum_modes(uint32_t *a)
{
    if (list32.empty()) build_modes();
    auto *l = mode_list(a[2]);
    if (!l || a[3] >= l->size()) return (uint32_t)D3DERR_INVALIDCALL;
    D3DDISPLAYMODE *m = (D3DDISPLAYMODE *)P(a[4]);
    m->Width = (*l)[a[3]].w; m->Height = (*l)[a[3]].h; m->RefreshRate = 60; m->Format = (D3DFORMAT)a[2];
    return 0;
}

/* ---- presentation ------------------------------------------------------ */
/* Debug aid: SA_SHOT=/path/file.ppm saves the back buffer of frame SA_SHOT_FRAME (default 120),
 * and again every SA_SHOT_EVERY frames if that is set. The path may contain %u for the frame number. */
static void save_frame(IDirect3DDevice9 *dev, const char *path)
{
    IDirect3DSurface9 *bb = nullptr, *sys = nullptr; D3DSURFACE_DESC d; D3DLOCKED_RECT lr;
    if (FAILED(dev->GetBackBuffer(0, 0, D3DBACKBUFFER_TYPE_MONO, &bb))) return;
    bb->GetDesc(&d);
    if (SUCCEEDED(dev->CreateOffscreenPlainSurface(d.Width, d.Height, d.Format, D3DPOOL_SYSTEMMEM, &sys, nullptr)) &&
        SUCCEEDED(dev->GetRenderTargetData(bb, sys)) && SUCCEEDED(sys->LockRect(&lr, nullptr, D3DLOCK_READONLY))) {
        FILE *f = fopen(path, "wb");
        if (f) {
            fprintf(f, "P6\n%u %u\n255\n", d.Width, d.Height);
            for (unsigned y = 0; y < d.Height; y++) {
                const uint8_t *row = (const uint8_t *)lr.pBits + (size_t)y * lr.Pitch;
                for (unsigned x = 0; x < d.Width; x++) {
                    if (d.Format == D3DFMT_R5G6B5) {
                        unsigned v = ((const uint16_t *)row)[x];
                        fputc((v >> 11) * 255 / 31, f); fputc(((v >> 5) & 63) * 255 / 63, f); fputc((v & 31) * 255 / 31, f);
                    } else { fputc(row[x * 4 + 2], f); fputc(row[x * 4 + 1], f); fputc(row[x * 4], f); }
                }
            }
            fclose(f);
            LOG("saved frame to %s", path);
        }
        sys->UnlockRect();
    }
    if (sys) sys->Release();
    bb->Release();
}
static uint64_t device_present(uint32_t *a)
{
    static unsigned frame; static const char *shot = getenv("SA_SHOT");
    static unsigned at = getenv("SA_SHOT_FRAME") ? atoi(getenv("SA_SHOT_FRAME")) : 120;
    static unsigned every = getenv("SA_SHOT_EVERY") ? atoi(getenv("SA_SHOT_EVERY")) : 0;
    auto *dev = host<IDirect3DDevice9>(a[0]);
    frame++;
    loader_frame_tick();
    static bool show_fps = getenv("SA_FPS") != nullptr; static Uint64 t0; static unsigned f0;
    if (show_fps) {                                         /* SA_FPS=1 logs the frame rate every five seconds */
        Uint64 now = SDL_GetTicks();
        if (!t0) { t0 = now; f0 = frame; profile_report(); }
        else if (now - t0 >= 5000) {
            LOG("%.1f frames per second; %.0f locks and %.1f MiB copied per frame", (frame - f0) * 1000.0 / (now - t0),
                (double)lock_count / (frame - f0), lock_bytes / 1048576.0 / (frame - f0));
            lock_count = lock_bytes = 0;
            t0 = now; f0 = frame;
            profile_report(); census_dump();
        }
    }
    static unsigned every_ms = getenv("SA_SHOT_MS") ? atoi(getenv("SA_SHOT_MS")) : 0; static Uint64 next_ms;
    if (shot && every_ms && SDL_GetTicks() >= next_ms) {    /* SA_SHOT_MS=2000: a frame every two seconds, named by the time */
        char path[PATH_MAX]; snprintf(path, sizeof path, shot, (unsigned)(SDL_GetTicks() / 1000));
        save_frame(dev, path); next_ms = SDL_GetTicks() + every_ms;
    } else
    if (shot && (frame == at || (every && frame > at && (frame - at) % every == 0))) {
        char path[PATH_MAX]; snprintf(path, sizeof path, shot, frame);   /* SA_SHOT may contain %u for the frame number */
        save_frame(dev, path);
    }
    HRESULT hr = dev->Present(a[1] ? (const RECT *)P(a[1]) : nullptr, a[2] ? (const RECT *)P(a[2]) : nullptr, nullptr, nullptr);
    if (opt.fps > 0) {                                      /* -fps N: each frame gets its own evenly spaced deadline */
        static Uint64 due; Uint64 now = SDL_GetTicksNS(), step = 1000000000ull / opt.fps;
        if (!due || now > due + 4 * step) due = now;        /* first frame, or far behind (loading): start afresh */
        due += step;
        if (due > now) { if (due - now > 2000000) SDL_DelayNS(due - now - 1000000); while (SDL_GetTicksNS() < due) { } }
    }
    return (uint32_t)hr;
}

/* ---- locks ------------------------------------------------------------- */
struct LockRec { void *low, *real; size_t size; bool readonly; };

static std::unordered_map<uint64_t, LockRec> locks;
static uint64_t lock_key(void *h, unsigned sub) { return (uint64_t)(uintptr_t)h * 31 + sub; }

static uint32_t lock_begin(void *h, unsigned sub, void *real, size_t size, DWORD flags)
{
    void *low = lalloc(size ? size : 1, 0);
    if (!(flags & D3DLOCK_DISCARD)) { memcpy(low, real, size); lock_bytes += size; }
    lock_count++;
    std::lock_guard<std::mutex> g(map_lock);
    auto it = locks.find(lock_key(h, sub));
    if (it != locks.end()) lfree(it->second.low);
    locks[lock_key(h, sub)] = { low, real, size, (flags & D3DLOCK_READONLY) != 0 };
    return G(low);
}
static void lock_end(void *h, unsigned sub)
{
    LockRec r;
    {
        std::lock_guard<std::mutex> g(map_lock);
        auto it = locks.find(lock_key(h, sub));
        if (it == locks.end()) return;
        r = it->second; locks.erase(it);
    }
    if (!r.readonly) { memcpy(r.real, r.low, r.size); lock_bytes += r.size; }
    lfree(r.low);
}

static bool block_format(D3DFORMAT f)
{
    return f == D3DFMT_DXT1 || f == D3DFMT_DXT2 || f == D3DFMT_DXT3 || f == D3DFMT_DXT4 || f == D3DFMT_DXT5;
}
/* Bytes covered by a locked rectangle, given the level description and the pitch. */
static size_t rect_bytes(const D3DSURFACE_DESC &d, const D3DLOCKED_RECT &lr, const RECT *rc)
{
    unsigned w = rc ? rc->right - rc->left : d.Width, h = rc ? rc->bottom - rc->top : d.Height;
    unsigned rows = block_format(d.Format) ? (h + 3) / 4 : h;
    size_t row = rc && d.Width ? ((size_t)lr.Pitch * w + d.Width - 1) / d.Width : (size_t)lr.Pitch;
    if (row > (size_t)lr.Pitch) row = lr.Pitch;
    return rows ? (size_t)(rows - 1) * lr.Pitch + row : 0;
}
static uint64_t finish_rect_lock(HRESULT hr, void *h, unsigned sub, const D3DSURFACE_DESC &d, D3DLOCKED_RECT &lr,
                                 const RECT *rc, uint32_t gout, DWORD flags)
{
    uint32_t *o = (uint32_t *)P(gout);
    if (FAILED(hr)) { o[0] = o[1] = 0; return (uint32_t)hr; }
    o[0] = lr.Pitch; o[1] = lock_begin(h, sub, lr.pBits, rect_bytes(d, lr, rc), flags);
    return 0;
}
static uint64_t surface_lock(uint32_t *a)
{
    auto *s = host<IDirect3DSurface9>(a[0]); D3DSURFACE_DESC d; D3DLOCKED_RECT lr; const RECT *rc = (const RECT *)P(a[2]);
    s->GetDesc(&d);
    return finish_rect_lock(s->LockRect(&lr, a[2] ? rc : nullptr, a[3]), s, 0, d, lr, a[2] ? rc : nullptr, a[1], a[3]);
}
static uint64_t surface_unlock(uint32_t *a) { auto *s = host<IDirect3DSurface9>(a[0]); lock_end(s, 0); return (uint32_t)s->UnlockRect(); }
static uint64_t texture_lock(uint32_t *a)
{
    auto *t = host<IDirect3DTexture9>(a[0]); D3DSURFACE_DESC d; D3DLOCKED_RECT lr; const RECT *rc = a[3] ? (const RECT *)P(a[3]) : nullptr;
    t->GetLevelDesc(a[1], &d);
    return finish_rect_lock(t->LockRect(a[1], &lr, rc, a[4]), t, a[1], d, lr, rc, a[2], a[4]);
}
static uint64_t texture_unlock(uint32_t *a) { auto *t = host<IDirect3DTexture9>(a[0]); lock_end(t, a[1]); return (uint32_t)t->UnlockRect(a[1]); }
static uint64_t cube_lock(uint32_t *a)
{
    auto *t = host<IDirect3DCubeTexture9>(a[0]); D3DSURFACE_DESC d; D3DLOCKED_RECT lr; const RECT *rc = a[4] ? (const RECT *)P(a[4]) : nullptr;
    t->GetLevelDesc(a[2], &d);
    return finish_rect_lock(t->LockRect((D3DCUBEMAP_FACES)a[1], a[2], &lr, rc, a[5]), t, a[1] * 32 + a[2], d, lr, rc, a[3], a[5]);
}
/* Volume textures: a locked box is slices of rows. */
static size_t box_bytes(const D3DVOLUME_DESC &d, const D3DLOCKED_BOX &lb, const D3DBOX *b)
{
    unsigned w = b ? b->Right - b->Left : d.Width, h = b ? b->Bottom - b->Top : d.Height, z = b ? b->Back - b->Front : d.Depth;
    unsigned rows = block_format(d.Format) ? (h + 3) / 4 : h;
    size_t row = b && d.Width ? ((size_t)lb.RowPitch * w + d.Width - 1) / d.Width : (size_t)lb.RowPitch;
    if (row > (size_t)lb.RowPitch) row = lb.RowPitch;
    return z && rows ? (size_t)(z - 1) * lb.SlicePitch + (size_t)(rows - 1) * lb.RowPitch + row : 0;
}
static uint64_t volume_lock(uint32_t *a)       /* (this, level, out { row pitch, slice pitch, bits }, box, flags) */
{
    auto *t = host<IDirect3DVolumeTexture9>(a[0]); D3DVOLUME_DESC d; D3DLOCKED_BOX lb; const D3DBOX *b = a[3] ? (const D3DBOX *)P(a[3]) : nullptr;
    uint32_t *o = (uint32_t *)P(a[2]);
    t->GetLevelDesc(a[1], &d);
    HRESULT hr = t->LockBox(a[1], &lb, b, a[4]);
    if (FAILED(hr)) { o[0] = o[1] = o[2] = 0; return (uint32_t)hr; }
    o[0] = lb.RowPitch; o[1] = lb.SlicePitch; o[2] = lock_begin(t, a[1], lb.pBits, box_bytes(d, lb, b), a[4]);
    return 0;
}
static uint64_t volume_unlock(uint32_t *a) { auto *t = host<IDirect3DVolumeTexture9>(a[0]); lock_end(t, a[1]); return (uint32_t)t->UnlockBox(a[1]); }
static uint64_t cube_unlock(uint32_t *a)
{
    auto *t = host<IDirect3DCubeTexture9>(a[0]); lock_end(t, a[1] * 32 + a[2]);
    return (uint32_t)t->UnlockRect((D3DCUBEMAP_FACES)a[1], a[2]);
}
static uint64_t vb_lock(uint32_t *a)
{
    auto *b = host<IDirect3DVertexBuffer9>(a[0]); D3DVERTEXBUFFER_DESC d; void *p = nullptr;
    b->GetDesc(&d);
    HRESULT hr = b->Lock(a[1], a[2], &p, a[4]);
    *(uint32_t *)P(a[3]) = SUCCEEDED(hr) ? lock_begin(b, 0, p, a[2] ? a[2] : d.Size - a[1], a[4]) : 0;
    return (uint32_t)hr;
}
static uint64_t vb_unlock(uint32_t *a) { auto *b = host<IDirect3DVertexBuffer9>(a[0]); lock_end(b, 0); return (uint32_t)b->Unlock(); }
static uint64_t ib_lock(uint32_t *a)
{
    auto *b = host<IDirect3DIndexBuffer9>(a[0]); D3DINDEXBUFFER_DESC d; void *p = nullptr;
    b->GetDesc(&d);
    HRESULT hr = b->Lock(a[1], a[2], &p, a[4]);
    *(uint32_t *)P(a[3]) = SUCCEEDED(hr) ? lock_begin(b, 0, p, a[2] ? a[2] : d.Size - a[1], a[4]) : 0;
    return (uint32_t)hr;
}
static uint64_t ib_unlock(uint32_t *a) { auto *b = host<IDirect3DIndexBuffer9>(a[0]); lock_end(b, 0); return (uint32_t)b->Unlock(); }

/* ---- proxy construction ------------------------------------------------ */
struct Special { int iface; const char *name; import_fn fn; };
static const Special specials[] = {
    { I_D3D9, "CreateDevice", create_device }, { I_D3D9, "GetAdapterModeCount", d3d_mode_count },
    { I_D3D9, "EnumAdapterModes", d3d_enum_modes }, { I_Device9, "Reset", device_reset },
    { I_Device9, "GetCreationParameters", device_creation_params }, { I_Device9, "Present", device_present },
    { I_Surface9, "LockRect", surface_lock }, { I_Surface9, "UnlockRect", surface_unlock },
    { I_Texture9, "LockRect", texture_lock }, { I_Texture9, "UnlockRect", texture_unlock },
    { I_CubeTexture9, "LockRect", cube_lock }, { I_CubeTexture9, "UnlockRect", cube_unlock },
    { I_VolumeTexture9, "LockBox", volume_lock }, { I_VolumeTexture9, "UnlockBox", volume_unlock },
    { I_VertexBuffer9, "Lock", vb_lock }, { I_VertexBuffer9, "Unlock", vb_unlock },
    { I_IndexBuffer9, "Lock", ib_lock }, { I_IndexBuffer9, "Unlock", ib_unlock },
};

static com_method *tables[NIFACES];

static const com_method *table_for(int iface)
{
    if (tables[iface]) return tables[iface];
    const IfaceDesc &d = ifaces[iface];
    com_method *t = (com_method *)calloc(d.count, sizeof *t);
    for (size_t i = 0; i < d.count; i++) {
        const MethodDesc &m = d.methods[i];
        t[i].slot = m.slot; t[i].name = m.name; t[i].nargs = m.nargs; t[i].ctx = &m;
        if (!strcmp(m.name, "QueryInterface")) t[i].fn = qi;
        else if (!strcmp(m.name, "Release")) t[i].fn = release;
        else if (!strchr(m.sig, 'X') && !m.ret_float) t[i].fn = generic;
        else t[i].nargs = -2;                               /* no handler yet: stop with a clear message if called */
        for (const Special &s : specials)
            if (s.iface == iface && !strcmp(s.name, m.name)) { t[i].fn = s.fn; t[i].nargs = m.nargs; }
    }
    return tables[iface] = t;
}

static uint32_t wrap(void *h, int iface, bool fresh)
{
    if (!h) return 0;
    std::lock_guard<std::mutex> g(map_lock);
    if (!fresh) {
        auto it = proxies.find(h);
        if (it != proxies.end()) return it->second;
    }
    if (iface == I_BaseTexture9) {
        D3DRESOURCETYPE t = ((IDirect3DResource9 *)h)->GetType();
        iface = t == D3DRTYPE_CUBETEXTURE ? I_CubeTexture9 : t == D3DRTYPE_VOLUMETEXTURE ? I_VolumeTexture9 : I_Texture9;
    }
    uint32_t p = com_new(ifaces[iface].name, table_for(iface), ifaces[iface].count, ifaces[iface].count, sizeof(Proxy));
    proxy(p)->host = h; proxy(p)->iface = iface;
    proxies[h] = p;
    return p;
}

/* ---- entry point -------------------------------------------------------- */
/* The highest Vulkan version a real graphics card here offers (software renderers do not count),
 * as major * 100 + minor, or 0 when Vulkan cannot be asked. Uses the Vulkan library directly. */
static int vulkan_level(bool *descriptor_indexing)
{
    *descriptor_indexing = false;
    void *vk = dlopen("libvulkan.so.1", RTLD_NOW | RTLD_LOCAL);
    if (!vk) return 0;
    typedef int32_t (*create_fn)(const void *, const void *, void **);
    typedef void (*destroy_fn)(void *, const void *);
    typedef int32_t (*enum_fn)(void *, uint32_t *, void **);
    typedef void (*props_fn)(void *, void *);
    create_fn create = (create_fn)dlsym(vk, "vkCreateInstance");
    destroy_fn destroy = (destroy_fn)dlsym(vk, "vkDestroyInstance");
    enum_fn enumerate = (enum_fn)dlsym(vk, "vkEnumeratePhysicalDevices");
    props_fn props = (props_fn)dlsym(vk, "vkGetPhysicalDeviceProperties");
    props_fn features2 = (props_fn)dlsym(vk, "vkGetPhysicalDeviceFeatures2");
    int best = 0;
    if (create && destroy && enumerate && props) {
        struct { uint32_t type; const void *next; const char *name; uint32_t ver; const char *engine; uint32_t engine_ver, api; }
            app = { 0, NULL, "gta_sa-linux", 1, NULL, 0, (1u << 22) | (1u << 12) };          /* VkApplicationInfo, API 1.1 */
        struct { uint32_t type; const void *next; uint32_t flags; const void *app; uint32_t nlayers; const void *layers; uint32_t next_; const void *exts; }
            info = { 1, NULL, 0, &app, 0, NULL, 0, NULL };                                   /* VkInstanceCreateInfo */
        void *inst = NULL, *devs[16]; uint32_t n = 16;
        if (create(&info, NULL, &inst) == 0 && inst) {
            if (enumerate(inst, &n, devs) >= 0)
                for (uint32_t i = 0; i < n; i++) {
                    uint32_t p[512] = { 0 };                                                    /* VkPhysicalDeviceProperties: apiVersion first, deviceType fifth */
                    props(devs[i], p);
                    int level = (int)(p[0] >> 22 & 0x7f) * 100 + (int)(p[0] >> 12 & 0x3ff);
                    if (p[4] == 4 || level <= best) continue;                                   /* 4 = a CPU (software) device */
                    best = level;
                    *descriptor_indexing = false;
                    if (level >= 102 && features2) {
                        struct { uint32_t type; void *next; uint32_t flag[47]; } v12 = { 51, NULL, { 0 } };          /* VkPhysicalDeviceVulkan12Features */
                        struct { uint32_t type; void *next; uint32_t flag[55]; } f2 = { 1000059000, &v12, { 0 } };  /* VkPhysicalDeviceFeatures2 */
                        features2(devs[i], &f2);
                        *descriptor_indexing = v12.flag[9] != 0;
                    }
                }
            destroy(inst, NULL);
        }
    }
    dlclose(vk);
    return best;
}

extern "C" IDirect3D9 *gl9_create(unsigned sdk_version);
extern "C" { extern const unsigned char bundle_dxvk_3_1_1[] __attribute__((weak)), bundle_dxvk_3_1_1_end[] __attribute__((weak)), bundle_dxvk_2_7_1[] __attribute__((weak)),
    bundle_dxvk_2_7_1_end[] __attribute__((weak)), bundle_dxvk_2_6_2[] __attribute__((weak)), bundle_dxvk_2_6_2_end[] __attribute__((weak)); }
static IDirect3D9 *(*create)(UINT);
static bool picked, use_gl;
static bool use_gl_now() { return use_gl; }
/* Decide once who draws: DXVK if one of the bundled versions accepts the graphics card, else our OpenGL renderer. */
static void pick_renderer()
{
    if (picked) return;
    picked = true;
    if (opt.opengl || getenv("SA_OPENGL")) { use_gl = true; LOG("drawing with the loader's own OpenGL renderer, as asked"); return; }
    /* DXVK refuses a device reset (a change of resolution, or alt-tab on Windows) while any object that a reset
     * destroys is still held. Windows' own Direct3D lets such a reset through, and plugins that draw overlays
     * hold a state block across the frame in which another plugin resets. Ask DXVK to do as Windows does. */
    setenv("DXVK_CONFIG", "d3d9.countLosableResources = False", 0);
    char self[PATH_MAX] = "";
    ssize_t n = readlink("/proc/self/exe", self, sizeof self - 1);
    std::string base = std::string(n > 0 ? dirname(self) : ".") + "/third_party/";
    /* Newest first. DXVK 3 needs Vulkan 1.4; DXVK 2 runs on the Vulkan 1.3 that older cards stop at. */
    /* DXVK 2.7 additionally wants descriptor indexing, which Intel's driver for Haswell and Broadwell lacks: 2.6.2 does without. */
    std::string v3 = base + "dxvk-native-3.1.1/usr/lib/libdxvk_d3d9.so", v27 = base + "dxvk-native-2.7.1/usr/lib/libdxvk_d3d9.so",
                v26 = base + "dxvk-native-2.6.2/usr/lib/libdxvk_d3d9.so";
    std::vector<std::string> paths;
    if (getenv("SA_DXVK_LIB")) paths.push_back(getenv("SA_DXVK_LIB"));
    else {
        bool indexing; int level = vulkan_level(&indexing);
        if (level) LOG("the graphics card offers Vulkan %d.%d%s", level / 100, level % 100, indexing ? "" : ", without descriptor indexing");
        if (!level || level >= 104) paths = { v3, v27, v26 };
        else if (level == 103 && indexing) paths = { v27, v26 };
        else if (level == 103) paths = { v26 };
        else LOG("DXVK needs Vulkan 1.3 or newer from the graphics driver; this one stops at %d.%d", level / 100, level % 100);
    }
    setenv("DXVK_WSI_DRIVER", "SDL3", 0);
    setenv("DXVK_LOG_PATH", "none", 0);                 /* log to stderr only, write no files */
    for (const std::string &path : paths) {
        void *lib = NULL;
        /* The one-file build carries the libraries inside itself: each is handed to the system from memory, nothing is written to disk. */
        static const struct { const char *version; const unsigned char *data, *end; } packed[] = {
            { "3.1.1", bundle_dxvk_3_1_1, bundle_dxvk_3_1_1_end }, { "2.7.1", bundle_dxvk_2_7_1, bundle_dxvk_2_7_1_end }, { "2.6.2", bundle_dxvk_2_6_2, bundle_dxvk_2_6_2_end } };
        std::string from = path;
        for (const auto &b : packed) {
            if (!b.data || getenv("SA_DXVK_LIB") || path.find(std::string("dxvk-native-") + b.version) == std::string::npos) continue;
            int fd = memfd_create("libdxvk_d3d9.so", MFD_CLOEXEC);
            size_t size = b.end - b.data, done = 0;
            while (fd >= 0 && done < size) { ssize_t w = write(fd, b.data + done, size - done); if (w <= 0) break; done += w; }
            if (fd >= 0 && done == size) { lib = dlopen(("/proc/self/fd/" + std::to_string(fd)).c_str(), RTLD_NOW | RTLD_LOCAL); from = std::string("inside this program (version ") + b.version + ")"; }
            if (fd >= 0) close(fd);
        }
        if (!lib) lib = dlopen(path.c_str(), RTLD_NOW | RTLD_LOCAL);
        if (!lib) { LOG("DXVK not loaded (%s)", dlerror()); continue; }
        IDirect3D9 *(*fn)(UINT) = (IDirect3D9 *(*)(UINT))dlsym(lib, "Direct3DCreate9");
        IDirect3D9 *d3d = NULL;
        try { d3d = fn ? fn(D3D_SDK_VERSION) : NULL; } catch (...) { }                         /* DXVK throws when no graphics card suits it */
        if (!d3d) { LOG("DXVK at %s cannot use this graphics card", from.c_str()); dlclose(lib); continue; }
        d3d->Release();
        create = fn;
        LOG("DXVK native Direct3D 9 loaded from %s", from.c_str());
        return;
    }
    use_gl = true;
    if (!bundle_dxvk_3_1_1 && access(v3.c_str(), R_OK) && access(v27.c_str(), R_OK) && access(v26.c_str(), R_OK) && !getenv("SA_DXVK_LIB"))
        LOG("This program was built without DXVK inside, and none was found in %s (tools/fetch-dxvk.sh puts it there; SA_DXVK_LIB=/path/libdxvk_d3d9.so names one elsewhere). The loader's own OpenGL renderer draws instead.", base.c_str());
    else
    LOG("No DXVK version can use this graphics card (its driver must offer Vulkan 1.3), so the loader's own OpenGL renderer draws instead. It is unfinished.");
}
extern "C" int d3d9_uses_opengl(void) { pick_renderer(); return use_gl; }
uint32_t d3d9_bridge_create(uint32_t sdk_version)
{
    pick_renderer();
    IDirect3D9 *d3d = use_gl ? gl9_create(sdk_version) : create ? create(sdk_version) : nullptr;
    if (!d3d) { LOG("Direct3DCreate9 failed"); return 0; }
    return wrap(d3d, I_D3D9, true);
}
