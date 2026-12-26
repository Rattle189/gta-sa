/* memhud.asi: memory figures drawn over the game, for San Andreas 1.0 US.
 *
 * A plugin for sa-loader and for a real Windows with any ASI loader. It draws with the game's own
 * text functions from inside the game's HUD pass, so it does not care which renderer is behind
 * Direct3D (DXVK, the loader's OpenGL, or Windows' own). A second thread takes the figures once a
 * second; the game's thread only prints lines that are already made.
 *
 * Where the figures come from:
 *  - under sa-loader: the loader's sa_loader_memstats (address space below the limit, what is in
 *    RAM on the game's side and outside it, the loader's heap, stack peaks);
 *  - on Windows: VirtualQuery over the whole address space and GetProcessMemoryInfo;
 *  - on both: the game's own counters for streaming memory, its pools and its entity reference
 *    records, and the main thread's stack from its thread block.
 *
 * No C library and no Windows headers are used: the few declarations needed are below.
 * By Amelia; MIT licence like the loader. */
typedef unsigned char u8;
typedef unsigned int u32;
#define IMP(ret) __declspec(dllimport) ret __stdcall
IMP(u32) GetModuleHandleA(const char *);
IMP(u32) GetProcAddress(u32, const char *);
IMP(u32) LoadLibraryA(const char *);
IMP(u32) GetModuleFileNameA(u32, char *, u32);
IMP(u32) GetPrivateProfileIntA(const char *, const char *, int, const char *);
IMP(int) VirtualProtect(void *, u32, u32, u32 *);
IMP(u32) VirtualQuery(const void *, void *, u32);
IMP(void) GetSystemInfo(void *);
IMP(u32) GetTickCount(void);
IMP(u32) CreateThread(void *, u32, void *, void *, u32, u32 *);
IMP(void) Sleep(u32);
IMP(void) OutputDebugStringA(const char *);
IMP(u32) GetCurrentProcess(void);
IMP(int) FlushInstructionCache(u32, const void *, u32);
IMP(short) GetAsyncKeyState(int);

int _fltused = 1;                                           /* the Microsoft linker asks for it wherever floats are used */
void *memset(void *d, int c, u32 n) { volatile u8 *p = d; while (n--) *p++ = (u8)c; return d; }
void *memcpy(void *d, const void *s, u32 n) { volatile u8 *p = d; const u8 *q = s; while (n--) *p++ = *q++; return d; }

/* ---- the game, 1.0 US ---------------------------------------------------------------------- */
#define HUD_CALL        0x53E4FFu                           /* the call to CHud::Draw in the 2D pass */
#define HUD_DRAW        0x58FAE0u
#define SCREEN_W        (*(int *)0xC17044)                  /* RsGlobal.maximumWidth, .maximumHeight */
#define SCREEN_H        (*(int *)0xC17048)
#define STREAM_USED     (*(u32 *)0x8E4CB4)
#define STREAM_LIMIT    (*(u32 *)0x8A5A80)
#define FREE_REFERENCES (*(u32 *)0xBA1768)                  /* head of the list of unused entity reference records */
#define FONT_FN(type, at) ((type)(at))
#define Font_SetScale          FONT_FN(void (__cdecl *)(float, float), 0x719380)
#define Font_SetColor          FONT_FN(void (__cdecl *)(u32), 0x719430)        /* r, g, b, a from the low byte up */
#define Font_SetFontStyle      FONT_FN(void (__cdecl *)(int), 0x719490)
#define Font_SetWrapx          FONT_FN(void (__cdecl *)(float), 0x7194D0)
#define Font_SetDropColor      FONT_FN(void (__cdecl *)(u32), 0x719510)
#define Font_SetDropShadow     FONT_FN(void (__cdecl *)(int), 0x719570)
#define Font_SetEdge           FONT_FN(void (__cdecl *)(int), 0x719590)
#define Font_SetProportional   FONT_FN(void (__cdecl *)(int), 0x7195B0)
#define Font_SetBackground     FONT_FN(void (__cdecl *)(int, int), 0x7195C0)
#define Font_SetJustify        FONT_FN(void (__cdecl *)(int), 0x719600)
#define Font_SetOrientation    FONT_FN(void (__cdecl *)(int), 0x719610)        /* 0 centre, 1 left, 2 right */
#define Font_PrintString       FONT_FN(void (__cdecl *)(float, float, const char *), 0x71A700)
static const u32 font_fns[] = { 0x719380, 0x719430, 0x719490, 0x7194D0, 0x719510, 0x719570, 0x719590, 0x7195B0, 0x7195C0, 0x719600, 0x719610, 0x71A700, HUD_DRAW };
static const struct { u32 at; const char *name; u8 row; } pools[] = {
    { 0xB74490, "peds", 0 }, { 0xB74494, "vehicles", 0 }, { 0xB7449C, "objects", 0 }, { 0xB744C0, "ped minds", 0 },
    { 0xB744A8, "tasks", 1 }, { 0xB744AC, "events", 1 }, { 0xB74498, "buildings", 1 },
    { 0xB744A0, "dummies", 2 }, { 0xB744A4, "collision", 2 }, { 0xB7448C, "entry info", 2 },
    { 0xB74484, "links", 3 }, { 0xB74488, "double links", 3 },
};
#define NPOOLS (sizeof pools / sizeof pools[0])
#define POOL_ROWS 4

/* ---- text ---------------------------------------------------------------------------------- */
#define LINE_LEN 144
#define MAX_LINES 14
struct line { char text[LINE_LEN]; u8 level; };              /* level: 0 fine, 1 getting tight, 2 nearly out, 3 heading */
static struct line sets[2][MAX_LINES];
static volatile int set_lines[2], set_now;                   /* the sampler fills the other set, then switches */
struct out { char *p, *end; };
static void s(struct out *o, const char *t) { while (*t && o->p < o->end) *o->p++ = *t++; *o->p = 0; }
static void n(struct out *o, u32 v)
{
    char b[12]; int i = 0;
    do b[i++] = (char)('0' + v % 10); while (v /= 10);
    while (i && o->p < o->end) *o->p++ = b[--i];
    *o->p = 0;
}
static void mb(struct out *o, u32 kb) { n(o, (kb + 512) >> 10); }           /* KiB in, whole MiB out */
static u32 percent(u32 part, u32 whole) { return whole ? (u32)((part >> 7) * 100u / ((whole >> 7) ? (whole >> 7) : 1)) : 0; }
static u8 level_of(u32 pc) { return pc >= 90 ? 2 : pc >= 75 ? 1 : 0; }

/* ---- settings ------------------------------------------------------------------------------ */
static int cfg_key = 0x78, cfg_mode = 1, cfg_x = 1, cfg_y = 30, cfg_scale = 100, cfg_interval = 1000;
static volatile int mode;                                    /* 0 hidden, 1 everything, 2 one line */
static void say(const char *t) { OutputDebugStringA(t); }

/* ---- sampling (its own thread) ---------------------------------------------------------------- */
typedef u32 (__stdcall *memstats_fn)(u32 *, u32);
typedef int (__stdcall *procmem_fn)(u32, u32 *, u32);
static memstats_fn loader_stats;                             /* only under sa-loader */
static procmem_fn process_memory;                            /* only on Windows */
static int loader_too_old;                                   /* an sa-loader from before sa_loader_memstats: it has no figures to give */
static volatile u32 stack_base, stack_low, stack_now, stack_peak, stack_size;   /* main thread, bytes, noted by the game's thread */

static u32 pool_use(u32 at, u32 *size)
{
    u32 p = *(u32 *)at, used = 0;
    *size = 0;
    if (p < 0x10000) return 0;
    u32 flags = ((u32 *)p)[1], count = ((u32 *)p)[2];
    if (flags < 0x10000 || !count || count > 4000000) return 0;
    for (u32 k = 0; k < count; k++) used += ((signed char *)flags)[k] >= 0;
    *size = count;
    return used;
}

static void sample(void)
{
    int w = !set_now, k = 0;
    struct line *L = sets[w];
    struct out o;
#define BEGIN(lv) do { o.p = L[k].text; o.end = L[k].text + LINE_LEN - 1; L[k].level = (lv); L[k].text[0] = 0; } while (0)
    u32 total = 0, used = 0, largest = 0, outside = 0;       /* KiB, for the short line */
    int full = mode != 2;

    if (loader_too_old) {
        BEGIN(2); s(&o, "memhud: this gta_sa-linux is too old to give memory figures. Rebuild it from the current source."); k++;
        set_lines[w] = k; set_now = w;
        return;
    }

    if (loader_stats) {
        u32 v[12]; memset(v, 0, sizeof v);
        loader_stats(v, sizeof v);
        total = v[1]; used = v[2]; largest = v[5]; outside = v[7];
        if (full) {
            BEGIN(3); s(&o, "Memory: Linux, "); s(&o, v[11] ? "OpenGL" : "DXVK"); s(&o, ", "); mb(&o, total); s(&o, " MB for the game"); k++;
            u32 pc = percent(used, total);
            BEGIN(largest < (64u << 10) ? 2 : largest < (192u << 10) && level_of(pc) < 1 ? 1 : level_of(pc));
            s(&o, "Address space: "); mb(&o, used); s(&o, " MB used ("); n(&o, pc); s(&o, "%), "); mb(&o, v[4]); s(&o, " free, largest block "); mb(&o, largest); k++;
            BEGIN(0); s(&o, "In RAM: "); mb(&o, v[3]); s(&o, " MB game side, "); mb(&o, outside); s(&o, " MB outside (loader, renderer, driver)"); k++;
            BEGIN(0); s(&o, "Game heap: "); mb(&o, v[6]); s(&o, " MB"); k++;
            if (stack_size) {
                u32 peak = v[8] << 10; if (peak < stack_peak) peak = stack_peak;
                BEGIN(level_of(percent(peak, stack_size)));
                s(&o, "Main stack: "); n(&o, stack_now >> 10); s(&o, " KB now, peak "); n(&o, peak >> 10); s(&o, " of "); n(&o, stack_size >> 10);
                s(&o, " KB; other threads peak "); n(&o, v[9]); s(&o, " KB ("); n(&o, v[10]); s(&o, " threads)"); k++;
            }
        }
    } else {
        /* Windows: walk the address space. State: 0x1000 committed, 0x2000 reserved, 0x10000 free. Type: 0x20000 private. */
        u32 si[9], m[7], commit = 0, priv = 0, reserve = 0, fre = 0, at = 0x10000, top;
        memset(si, 0, sizeof si);
        GetSystemInfo(si);
        top = si[3] ? si[3] : 0x7ffeffff;
        while (at < top && VirtualQuery((void *)at, m, 28) >= 28 && m[3]) {
            u32 kb = m[3] >> 10;
            if (m[4] == 0x1000) { commit += kb; if (m[6] == 0x20000) priv += kb; }
            else if (m[4] == 0x2000) reserve += kb;
            else { fre += kb; if (kb > largest) largest = kb; }
            if (at + m[3] <= at) break;
            at += m[3];
        }
        total = (top - 0xffff) >> 10; used = commit + reserve;
        if (full) {
            BEGIN(3); s(&o, "Memory: Windows, "); mb(&o, total); s(&o, " MB of address space"); k++;
            u32 pc = percent(used, total);
            BEGIN(largest < (64u << 10) ? 2 : largest < (192u << 10) && level_of(pc) < 1 ? 1 : level_of(pc));
            s(&o, "Address space: "); mb(&o, used); s(&o, " MB used ("); n(&o, pc); s(&o, "%), "); mb(&o, fre); s(&o, " free, largest block "); mb(&o, largest); k++;
            BEGIN(0); s(&o, "Committed: "); mb(&o, commit); s(&o, " MB (private "); mb(&o, priv); s(&o, ", files "); mb(&o, commit - priv); s(&o, "), reserved "); mb(&o, reserve); k++;
            u32 pm[10]; memset(pm, 0, sizeof pm); pm[0] = sizeof pm;
            if (process_memory && process_memory(GetCurrentProcess(), pm, sizeof pm)) {   /* [2] peak working set, [3] working set, bytes */
                BEGIN(0); s(&o, "In RAM: "); mb(&o, pm[3] >> 10); s(&o, " MB, peak "); mb(&o, pm[2] >> 10); k++;
            }
            if (stack_size) {
                u32 peak = stack_base - stack_low; if (peak < stack_peak) peak = stack_peak;
                BEGIN(level_of(percent(peak, stack_size)));
                s(&o, "Main stack: "); n(&o, stack_now >> 10); s(&o, " KB now, peak "); n(&o, peak >> 10); s(&o, " of "); n(&o, stack_size >> 10); s(&o, " KB"); k++;
            }
        }
    }

    u32 su = STREAM_USED >> 10, sl = STREAM_LIMIT >> 10;
    if (full) {
        BEGIN(level_of(percent(su, sl)));
        s(&o, "Streaming: "); mb(&o, su); s(&o, " of "); mb(&o, sl); s(&o, " MB ("); n(&o, percent(su, sl)); s(&o, "%)"); k++;
        for (int row = 0; row < POOL_ROWS; row++) {
            u8 lv = 0; int any = 0;
            BEGIN(0); s(&o, row ? "   " : "Pools: ");
            for (u32 i = 0; i < NPOOLS; i++) {
                if (pools[i].row != row) continue;
                u32 size, in_use = pool_use(pools[i].at, &size);
                if (!size) continue;
                u8 l = size ? level_of(in_use * 100 / size) : 0; if (l > lv) lv = l;
                if (any++) s(&o, ",  ");
                s(&o, pools[i].name); s(&o, " "); n(&o, in_use); s(&o, "/"); n(&o, size);
            }
            L[k].level = lv;
            if (any) k++;
        }
        u32 r = FREE_REFERENCES, refs = 0;
        while (r >= 0x10000 && refs < 200000) { r = *(u32 *)r; refs++; }
        BEGIN(refs < 100 ? 2 : refs < 400 ? 1 : 0); s(&o, "Entity reference records free: "); n(&o, refs); k++;
    } else {
        u32 pc = percent(used, total), ps = percent(su, sl);
        u8 lv = level_of(pc); if (level_of(ps) > lv) lv = level_of(ps); if (largest < (64u << 10)) lv = 2;
        BEGIN(lv);
        s(&o, "Mem "); mb(&o, used); s(&o, "/"); mb(&o, total); s(&o, " MB, block "); mb(&o, largest); s(&o, ", stream "); mb(&o, su); s(&o, "/"); mb(&o, sl);
        if (loader_stats) { s(&o, ", outside "); mb(&o, outside); }
        k++;
    }
    set_lines[w] = k;
    set_now = w;
#undef BEGIN
}

static u32 __stdcall sampler(void *arg)
{
    (void)arg;
    for (;;) {
        if (mode) sample();
        /* a key press that changes the layout shows at once, not a second later */
        for (int waited = 0, was = mode; waited < cfg_interval && mode == was; waited += 50) Sleep(50);
    }
    return 0;
}

/* ---- drawing (the game's thread) ------------------------------------------------------------- */
static void (__cdecl *hud_draw_before)(void);
static void note_stack(void)
{
    u32 base, low, sp;
    __asm__("movl %%fs:4, %0" : "=r"(base));
    __asm__("movl %%fs:8, %0" : "=r"(low));
    sp = (u32)&sp;
    if (!stack_size) {
        if (loader_stats) stack_size = base - low;           /* the loader's thread block holds the whole stack's bounds */
        else { u32 m[7]; if (VirtualQuery(&sp, m, 28) >= 28 && m[1] && m[1] < base) stack_size = base - m[1]; else stack_size = base - low; }
    }
    stack_base = base; stack_low = low; stack_now = base - sp;
    if (stack_now > stack_peak) stack_peak = stack_now;
}

static void __cdecl hud_draw(void)
{
    static int key_was, started;
    static const u32 colours[4] = { 0xffebebebu, 0xff3cd2ffu, 0xff4650ffu, 0xffffc896u };   /* a b g r: white, amber, red, light blue */
    hud_draw_before();
    int down = (GetAsyncKeyState(cfg_key) & 0x8000) != 0;
    if (down && !key_was) mode = (mode + 1) % 3;
    key_was = down;
    note_stack();
    if (!started) { started = 1; if (!CreateThread(0, 0, (void *)sampler, 0, 0, 0)) say("memhud: no thread for sampling; nothing will be shown"); }
    if (!mode) return;
    int w = SCREEN_W, h = SCREEN_H, set = set_now, count = set_lines[set];
    if (w < 320 || h < 200 || !count) return;
    float k = (float)h / 448.0f * 0.5f * (float)cfg_scale / 100.0f;
    float x = (float)w * (float)cfg_x / 100.0f, y = (float)h * (float)cfg_y / 100.0f;
    Font_SetFontStyle(1);                                    /* the subtitle font: has every character used here */
    Font_SetScale(0.5f * k, 1.0f * k);
    Font_SetProportional(1);
    Font_SetBackground(0, 0);
    Font_SetJustify(0);
    Font_SetOrientation(1);
    Font_SetWrapx((float)w);
    Font_SetDropShadow(0);
    Font_SetEdge(1);
    Font_SetDropColor(0xff000000u);
    for (int i = 0; i < count && i < MAX_LINES; i++) {
        Font_SetColor(colours[sets[set][i].level & 3]);
        Font_PrintString(x, y, sets[set][i].text);
        y += 20.0f * k;
    }
}

/* ---- start ---------------------------------------------------------------------------------- */
/* Every function of this exe starts on a 16-byte boundary, after padding or the end of the one before. */
static int looks_like_function(u32 at)
{
    const u8 *p = (const u8 *)at;
    if (at & 15) return 0;
    return p[-1] == 0x90 || p[-1] == 0xCC || p[-1] == 0xC3 || p[-3] == 0xC2 || p[-5] == 0xE9 || p[-2] == 0xEB;
}

static void read_settings(u32 self)
{
    static char path[600];
    u32 len = GetModuleFileNameA(self, path, 520);
    if (!len || len >= 520) return;
    while (len && path[len - 1] != '.' && path[len - 1] != '\\' && path[len - 1] != '/') len--;
    if (!len || path[len - 1] != '.') return;
    path[len] = 'i'; path[len + 1] = 'n'; path[len + 2] = 'i'; path[len + 3] = 0;
    cfg_key = (int)GetPrivateProfileIntA("memhud", "key", cfg_key, path);
    cfg_mode = (int)GetPrivateProfileIntA("memhud", "show", cfg_mode, path);
    cfg_x = (int)GetPrivateProfileIntA("memhud", "x", cfg_x, path);
    cfg_y = (int)GetPrivateProfileIntA("memhud", "y", cfg_y, path);
    cfg_scale = (int)GetPrivateProfileIntA("memhud", "scale", cfg_scale, path);
    cfg_interval = (int)GetPrivateProfileIntA("memhud", "interval", cfg_interval, path);
    if (cfg_key < 1 || cfg_key > 255) cfg_key = 0x78;
    if (cfg_mode < 0 || cfg_mode > 2) cfg_mode = 1;
    if (cfg_x < 0 || cfg_x > 95) cfg_x = 1;
    if (cfg_y < 0 || cfg_y > 95) cfg_y = 30;
    if (cfg_scale < 40 || cfg_scale > 400) cfg_scale = 100;
    if (cfg_interval < 100 || cfg_interval > 60000) cfg_interval = 1000;
}

int __stdcall DllMain(u32 self, u32 reason, void *reserved)
{
    (void)reserved;
    if (reason != 1) return 1;
    /* Is this the exe the addresses above belong to? The call must be there, going to CHud::Draw or to
     * another plugin that took it first (which is then called in turn), and each function must start
     * where a function can start. Otherwise nothing is touched. */
    u32 exe = GetModuleHandleA(0);
    const u8 *call = (const u8 *)HUD_CALL;
    if (exe != 0x400000 || *(unsigned short *)exe != 0x5a4d || *(u32 *)(exe + *(u32 *)(exe + 0x3c) + 0x50) < 0x800000) { say("memhud: this is not San Andreas 1.0; switched off"); return 1; }
    u32 target = HUD_CALL + 5 + *(u32 *)(call + 1);
    u32 exe_end = exe + *(u32 *)(exe + *(u32 *)(exe + 0x3c) + 0x50);
    if (call[0] != 0xE8 || (target != HUD_DRAW && target >= exe && target < exe_end)) { say("memhud: this is not San Andreas 1.0 US; switched off"); return 1; }
    for (u32 i = 0; i < sizeof font_fns / sizeof font_fns[0]; i++)
        if (!looks_like_function(font_fns[i])) { say("memhud: the game's text functions are not where 1.0 US has them; switched off"); return 1; }

    read_settings(self);
    mode = cfg_mode;
    u32 k32 = GetModuleHandleA("kernel32.dll");
    loader_stats = (memstats_fn)GetProcAddress(k32, "sa_loader_memstats");
    if (!loader_stats) {
        /* Windows calls the page at address 0 free. A loader that has no figures calls everything committed. */
        u32 m[7]; memset(m, 0, sizeof m);
        if (VirtualQuery((void *)0, m, 28) >= 28 && m[4] == 0x1000) loader_too_old = 1;
        process_memory = (procmem_fn)GetProcAddress(k32, "K32GetProcessMemoryInfo");
        if (!process_memory) { u32 ps = LoadLibraryA("psapi.dll"); if (ps) process_memory = (procmem_fn)GetProcAddress(ps, "GetProcessMemoryInfo"); }
    }
    u32 old = 0;
    if (!VirtualProtect((void *)HUD_CALL, 5, 0x40, &old)) { say("memhud: the game's code cannot be changed; switched off"); return 1; }
    hud_draw_before = (void (__cdecl *)(void))target;
    *(u32 *)(call + 1) = (u32)hud_draw - (HUD_CALL + 5);
    VirtualProtect((void *)HUD_CALL, 5, old, &old);
    FlushInstructionCache(GetCurrentProcess(), (void *)HUD_CALL, 5);
    say(loader_too_old ? "memhud: this gta_sa-linux is too old to give memory figures; rebuild it from the current source. Until then the overlay only says so." :
        loader_stats ? "memhud: on, with the loader's figures (F9 or the key in memhud.ini switches the view)" : "memhud: on, with Windows' figures (F9 or the key in memhud.ini switches the view)");
    return 1;
}
