/* safixes.asi: the fixes gta_sa-linux makes to San Andreas 1.0 US, for the same game on Windows.
 *
 * A plugin for any ASI loader. It gives the game more room (pools, entity reference records, streaming
 * memory), keeps the radio right in the audio menu while a mod keeps the game unpaused, and varies the
 * traffic. Everything is a small change to a number or a test in the game's code, made at start, and
 * every change is only made when the bytes it expects are there: another version of the game, or a
 * limit adjuster that got to a place first, is left alone. Each fix has its own line in safixes.ini,
 * and safixes.log beside the plugin says what was done.
 *
 * What it cannot do is give the game more than 2 GB of address space: that is a flag in the header of
 * gta_sa.exe, read by Windows before any plugin runs. set-laa.bat in this folder sets it. The plugin
 * only looks at how much room the game was given and sizes the streaming memory to it.
 *
 * No C library and no Windows headers are used: the few declarations needed are below.
 * By Amelia; MIT licence like the loader. */
typedef unsigned char u8;
typedef unsigned short u16;
typedef unsigned int u32;
typedef __SIZE_TYPE__ uptr;
#define IMP(ret) __declspec(dllimport) ret __stdcall
IMP(u32) GetModuleHandleA(const char *);
IMP(u32) GetProcAddress(u32, const char *);
IMP(u32) GetModuleFileNameA(u32, char *, u32);
IMP(u32) GetPrivateProfileIntA(const char *, const char *, int, const char *);
IMP(int) VirtualProtect(void *, u32, u32, u32 *);
IMP(u32) VirtualAlloc(void *, u32, u32, u32);
IMP(void) GetSystemInfo(void *);
IMP(u32) GetTickCount(void);
IMP(u32) GetCurrentProcess(void);
IMP(int) FlushInstructionCache(u32, const void *, u32);
IMP(u32) CreateFileA(const char *, u32, u32, void *, u32, u32, u32);
IMP(u32) SetFilePointer(u32, int, int *, u32);
IMP(int) WriteFile(u32, const void *, u32, u32 *, void *);
IMP(int) CloseHandle(u32);

void *memset(void *d, int c, uptr n) { volatile u8 *p = d; while (n--) *p++ = (u8)c; return d; }
void *memcpy(void *d, const void *s, uptr n) { volatile u8 *p = d; const u8 *q = s; while (n--) *p++ = *q++; return d; }
#define AT(a) ((u8 *)(uptr)(u32)(a))                         /* an address in the game */
static int same(const u8 *a, const u8 *b, u32 n) { while (n--) if (*a++ != *b++) return 0; return 1; }
static u32 rd32(u32 at) { u32 v; memcpy(&v, AT(at), 4); return v; }

/* ---- the log ---------------------------------------------------------------------------------- */
static char dir[600]; static u32 dir_len;                    /* the plugin's own path up to and with "safixes." */
static int cfg_log = 1;
struct out { char *p, *end; };
static void s(struct out *o, const char *t) { while (*t && o->p < o->end) *o->p++ = *t++; *o->p = 0; }
static void n(struct out *o, u32 v)
{
    char b[12]; int i = 0;
    do b[i++] = (char)('0' + v % 10); while (v /= 10);
    while (i && o->p < o->end) *o->p++ = b[--i];
    *o->p = 0;
}
static void say(const char *text, int fresh)
{
    static char path[620];
    if (!cfg_log || !dir_len) return;
    memcpy(path, dir, dir_len); memcpy(path + dir_len, "log", 4);
    /* GENERIC_WRITE, share read; CREATE_ALWAYS for the first line of a run, OPEN_ALWAYS and the end after that */
    u32 h = CreateFileA(path, 0x40000000, 1, 0, fresh ? 2 : 4, 0x80, 0), done, len = 0;
    if (!h || h == 0xffffffffu) return;
    if (!fresh) SetFilePointer(h, 0, 0, 2);
    while (text[len]) len++;
    WriteFile(h, text, len, &done, 0); WriteFile(h, "\r\n", 2, &done, 0);
    CloseHandle(h);
}
#define LINE(o) char line_[300]; struct out o = { line_, line_ + sizeof line_ - 1 }; line_[0] = 0
#define SAY(o) say(line_, 0)

/* ---- settings --------------------------------------------------------------------------------- */
static char ini[620];
static int setting(const char *section, const char *key, int def) { return ini[0] ? (int)GetPrivateProfileIntA(section, key, def, ini) : def; }

/* ---- changing the game's code ----------------------------------------------------------------- */
static int poke(u32 at, const void *bytes, u32 len)
{
    u32 old = 0;
    if (!VirtualProtect(AT(at), len, 0x40, &old)) return 0;
    memcpy(AT(at), bytes, len);
    VirtualProtect(AT(at), len, old, &old);
    FlushInstructionCache(GetCurrentProcess(), AT(at), len);
    return 1;
}

/* ---- room: pools ------------------------------------------------------------------------------
 * The game sizes its pools with plain numbers in the routine that creates them ("push <count>"). Some are too small
 * once mods put more on the street or draw further than the game ever did: every person needs about five "task"
 * slots and the game has 500, so near 95 people the next task has nowhere to go and the game crashes. */
static const struct { u32 at, was, now; const char *key, *what; } limits[] = {
    { 0x55113e, 500, 2000, "Tasks", "tasks" },
    { 0x551176, 200, 800, "Events", "events" },
    { 0x551106, 10150, 20000, "CollisionModels", "collision models" },
    { 0x550f45, 70000, 100000, "Links", "links" },
    { 0x550f81, 3200, 6000, "DoubleLinks", "double links" },
    { 0x550fb9, 500, 2000, "EntryInfo", "entry info" },
    { 0x551096, 350, 700, "Objects", "objects" },
    { 0x5510ce, 2500, 5000, "Dummies", "dummies" },
};
static void raise_limits(void)
{
    for (u32 i = 0; i < sizeof limits / sizeof limits[0]; i++) {
        LINE(o);
        int want = setting("limits", limits[i].key, (int)limits[i].now);
        if (want <= 0) { s(&o, "limits: "); s(&o, limits[i].what); s(&o, " left alone (safixes.ini)"); SAY(o); continue; }
        if ((u32)want <= limits[i].was || want > 1000000) want = (int)limits[i].now;
        if (*AT(limits[i].at) != 0x68 || rd32(limits[i].at + 1) != limits[i].was) {
            s(&o, "limits: "); s(&o, limits[i].what); s(&o, " left alone: the game's own "); n(&o, limits[i].was);
            s(&o, " is not there (another mod changed it, or this is not 1.0 US)"); SAY(o); continue;
        }
        u32 v = (u32)want;
        s(&o, "limits: "); s(&o, limits[i].what);
        if (poke(limits[i].at + 1, &v, 4)) { s(&o, " raised from "); n(&o, limits[i].was); s(&o, " to "); n(&o, v); }
        else s(&o, " NOT changed: Windows refused the write");
        SAY(o);
    }
    {   /* One structure per loaded vehicle model, 50 in the game: "push 50" with a one-byte operand, so 127 is the most it can say. */
        LINE(o);
        int want = setting("limits", "VehicleStructures", 127);
        if (want > 127 || (want > 0 && want <= 50)) want = 127;
        if (want <= 0) s(&o, "limits: vehicle structures left alone (safixes.ini)");
        else if (AT(0x5b8fe3)[0] != 0x6a || AT(0x5b8fe3)[1] != 50) s(&o, "limits: vehicle structures left alone: the game's own 50 is not there");
        else { u8 v = (u8)want; if (poke(0x5b8fe4, &v, 1)) { s(&o, "limits: vehicle structures raised from 50 to "); n(&o, v); } else s(&o, "limits: vehicle structures NOT changed: Windows refused the write"); }
        SAY(o);
    }
}

/* ---- room: entity reference records --------------------------------------------------------------
 * 3000 in a fixed table, used only as a linked list. The routine at 0x5719b0 strings them together:
 * "mov eax, table / mov [free], eax / mov edx, 3000 / ... / mov [last record], 0". When the list runs dry a pointer
 * to an entity goes unrecorded and dangles once the entity is deleted, which crashes later in whatever still uses
 * it. The routine is pointed at a larger table of our own. */
static void raise_references(void)
{
    LINE(o);
    int want = setting("limits", "EntityReferences", 24000);
    if (want <= 0) { say("limits: entity reference records left alone (safixes.ini)", 0); return; }
    if (want <= 3000 || want > 1000000) want = 24000;
    const u8 *q = AT(0x5719b0);
    if (q[0] != 0xb8 || rd32(0x5719b0 + 1) != 0xB9B9A8 || q[10] != 0xba || rd32(0x5719b0 + 11) != 3000 || q[33] != 0xc7 || q[34] != 0x05 || rd32(0x5719b0 + 35) != 0xBA1760) {
        say("limits: entity reference records left alone: the game's own 3000 are not there (another mod changed it, or this is not 1.0 US)", 0); return;
    }
    u32 count = (u32)want, table = VirtualAlloc(0, count * 8, 0x3000, 4);      /* MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE: zeroed */
    if (!table) { say("limits: entity reference records NOT raised: no memory for the table", 0); return; }
    u32 last = table + 8 * (count - 1);
    if (poke(0x5719b0 + 1, &table, 4) && poke(0x5719b0 + 11, &count, 4) && poke(0x5719b0 + 35, &last, 4)) { s(&o, "limits: entity reference records raised from 3000 to "); n(&o, count); }
    else s(&o, "limits: entity reference records NOT fully changed: Windows refused a write");
    SAY(o);
}

/* ---- room: streaming memory ----------------------------------------------------------------------
 * How many bytes of models and textures the game keeps loaded before it throws some out. Its start-up routine sets
 * 50 MiB ("mov [limit], 0x3200000" at 0x5b8e64), which high-resolution mods overrun at once; the game then drops what
 * it has just loaded and things stay undrawn. A plugin that changes the same instruction or writes the limit later
 * still wins, and so does a "memory" line in the game's stream.ini.
 * On Windows the right size hangs on the address space: 2 GB for the stock exe, 4 GB (3 GB on a 32-bit Windows
 * started with more user space) once the exe carries the large-address flag. */
static u32 address_space_mb;
static void raise_streaming(void)
{
    LINE(o);
    int want = setting("streaming", "MemoryMB", -1);          /* -1: by the address space; 0: the game's own 50 */
    if (want == 0) { say("streaming: memory left alone (safixes.ini)", 0); return; }
    if (want > 0 && want < 50) want = 50;
    if (want > 3840) want = 3840;
    u32 mb = want > 0 ? (u32)want : address_space_mb >= 3800 ? 1024 : address_space_mb >= 2900 ? 768 : 256;
    if (want > 0 && mb + 512 > address_space_mb) {
        LINE(w); s(&w, "streaming: WARNING: "); n(&w, mb); s(&w, " MB asked for with only "); n(&w, address_space_mb);
        s(&w, " MB of address space; the game will run out of room before it reaches that"); SAY(w);
    }
    const u8 *q = AT(0x5b8e64);
    if (q[0] != 0xc7 || q[1] != 0x05 || rd32(0x5b8e64 + 2) != 0x8A5A80 || rd32(0x5b8e64 + 6) != 0x3200000) {
        say("streaming: memory left alone: the game's own 50 MB is not there (another mod changed it, or this is not 1.0 US)", 0); return;
    }
    /* Seven places compare the bytes in use with a target as signed numbers ("cmp eax, reg / jl" after reading
     * 0x8E4CB4), which goes wrong from 2048 MiB on: a target of 2 GiB or more counts as negative, so the clean-up
     * routines never think they are done and throw out all they can reach. Make them unsigned (jl -> jb, jge -> jae);
     * the routine that calls them (0x40e125) compares unsigned already. Only needed, and only done, above 2047. */
    static const struct { u32 at; u8 len, was[2], now[2]; } cmp[] = {
        { 0x4099c0, 1, { 0x7c, 0 }, { 0x72, 0 } }, { 0x409a69, 1, { 0x7c, 0 }, { 0x72, 0 } }, { 0x40d2c8, 1, { 0x7c, 0 }, { 0x72, 0 } },
        { 0x40d3a7, 1, { 0x7c, 0 }, { 0x72, 0 } }, { 0x40d7ce, 2, { 0x0f, 0x8c }, { 0x0f, 0x82 } },
        { 0x40e0ff, 1, { 0x7c, 0 }, { 0x72, 0 } }, { 0x40e115, 1, { 0x7d, 0 }, { 0x73, 0 } } };
    if (mb > 2047) {
        int ok = 1;
        for (u32 i = 0; i < sizeof cmp / sizeof cmp[0]; i++) if (!same(AT(cmp[i].at), cmp[i].was, cmp[i].len)) ok = 0;
        if (ok) for (u32 i = 0; i < sizeof cmp / sizeof cmp[0]; i++) ok &= poke(cmp[i].at, cmp[i].now, cmp[i].len);
        if (!ok) { say("streaming: kept to 2047 MB: this executable's comparisons are not the known ones", 0); mb = 2047; }
    }
    u32 v = mb << 20;
    if (poke(0x5b8e64 + 6, &v, 4)) { s(&o, "streaming: memory raised from 50 to "); n(&o, mb); s(&o, want > 0 ? " MB (safixes.ini)" : " MB (chosen for "); if (want <= 0) { n(&o, address_space_mb); s(&o, " MB of address space)"); } }
    else s(&o, "streaming: memory NOT changed: Windows refused the write");
    SAY(o);
}

/* ---- the radio in the audio menu -----------------------------------------------------------------
 * The radio leaves a playing station alone (same track, same bass mode) when the game is paused and something starts
 * the station that is already on: that is how the music carries on into the pause menu's audio settings, with a
 * motorbike's equaliser intact. Mods that keep the game running while the menu is open (co-op has to) defeat the
 * check: the radio restarts there with no bass mode and never gets it back, and a station picked in the menu only
 * starts back in the game. Count the menu being open as paused, in the three places that ask. */
static void radio_menu_guard(void)
{
    /* Two places read "mov al,[user pause] / test / jne paused / mov al,[code pause] / test / jcc": 18 bytes, rewritten as
     * "mov ax,[code pause, user pause] / or al,ah / or al,[menu open] / jcc / nop nop".
     * 0x4eb3d3, starting a station: when paused, the station already playing is left alone.
     * 0x4eb9d9, the radio's service: when paused it runs the menu's station changes, otherwise the in-game retune. */
    static const struct { u32 at; u8 jcc_was[4], jcc_now[2]; } spots[] = {
        { 0x4eb3d3, { 0x75, 0x09, 0x74, 0x3d }, { 0x74, 0x3f } },
        { 0x4eb9d9, { 0x75, 0x19, 0x75, 0x10 }, { 0x75, 0x12 } },
    };
    u32 done = 0;
    if (!setting("radio", "MenuCountsAsPause", 1)) { say("radio: left alone (safixes.ini)", 0); return; }
    for (u32 i = 0; i < sizeof spots / sizeof spots[0]; i++) {
        const u8 was[18] = { 0xa0,0x49,0xcb,0xb7,0x00, 0x84,0xc0, spots[i].jcc_was[0],spots[i].jcc_was[1],
                             0xa0,0x48,0xcb,0xb7,0x00, 0x84,0xc0, spots[i].jcc_was[2],spots[i].jcc_was[3] };
        const u8 now[18] = { 0x66,0xa1,0x48,0xcb,0xb7,0x00, 0x0a,0xc4, 0x0a,0x05,0xa4,0x67,0xba,0x00,
                             spots[i].jcc_now[0],spots[i].jcc_now[1], 0x90,0x90 };
        if (same(AT(spots[i].at), was, sizeof was) && poke(spots[i].at, now, sizeof now)) done++;
    }
    {   /* 0x4e82a4, a station picked by the player: when paused it goes to the menu's handler and starts at once,
         * otherwise to the in-game retune, which does not run while the menu is open. Same test with dl, 20 bytes. */
        static const u8 was[20] = { 0x8a,0x15,0x49,0xcb,0xb7,0x00, 0x84,0xd2, 0x75,0x13, 0x8a,0x15,0x48,0xcb,0xb7,0x00, 0x84,0xd2, 0x75,0x09 };
        static const u8 now[20] = { 0x66,0x8b,0x15,0x48,0xcb,0xb7,0x00,  /* mov dx, [code pause, user pause] */
                                    0x0a,0xd6,                           /* or  dl, dh */
                                    0x0a,0x15,0xa4,0x67,0xba,0x00,       /* or  dl, [menu open] */
                                    0x75,0x0c, 0x90,0x90,0x90 };         /* jnz paused */
        if (same(AT(0x4e82a4), was, sizeof was) && poke(0x4e82a4, now, sizeof now)) done++;
    }
    LINE(o); s(&o, "radio: an open menu counts as a pause in "); n(&o, done); s(&o, " of 3 checks");
    if (done < 3) s(&o, " (the others are not the game's own code: another mod changed them, or this is not 1.0 US)");
    SAY(o);
}

/* ---- traffic variety -----------------------------------------------------------------------------
 * The game picks the model of each new traffic car from the car models it has loaded, weighted by each model's
 * "frequency" number and nothing else, so the same common car comes up again and again. Once a second this lowers
 * the weight of every model by how many of it are already on the road and restores it as they leave. Only that one
 * number per model is touched: no game code, nothing that is saved. It runs from the call that draws the HUD. */
#define HUD_CALL 0x53E4FFu                                   /* the call to CHud::Draw in the 2D pass */
#define HUD_DRAW 0x58FAE0u
static void (__cdecl *hud_draw_before)(void);
static void traffic_tick(void)
{
    static short orig[212]; static u8 have[212]; static u32 last_ms; static int told;
    u32 now = GetTickCount();
    if (now - last_ms < 1000) return;
    last_ms = now;
    u32 pool = rd32(0xB74494);                               /* vehicle pool: { objects, flags, size }, 2584 bytes each, model at +0x22 */
    if (pool < 0x10000) return;
    u32 objects = rd32(pool), flags = rd32(pool + 4), size = rd32(pool + 8);
    if (objects < 0x10000 || flags < 0x10000 || size > 4096) return;
    u8 count[212]; memset(count, 0, sizeof count);
    for (u32 k = 0; k < size; k++) {
        if ((signed char)*AT(flags + k) < 0) continue;
        u32 id = *(u16 *)AT(objects + k * 2584 + 0x22);
        if (id >= 400 && id <= 611 && count[id - 400] < 255) count[id - 400]++;
    }
    for (u32 i = 0; i < 212; i++) {                          /* model table at 0xA9B0C8; a vehicle model keeps its frequency at +0x52 */
        u32 model = rd32(0xA9B0C8 + 4 * (400 + i));
        if (model < 0x10000) continue;
        short *freq = (short *)AT(model + 0x52);
        if (!have[i]) { orig[i] = *freq; have[i] = 1; }
        if (orig[i] <= 0) continue;                          /* a model the game never picks stays that way */
        int w = orig[i] * 4 / (1 + 3 * count[i]);            /* none on the road: 4x; one: 1x; two: about half; ... */
        *freq = (short)(w < 1 ? 1 : w);
    }
    if (!told) { told = 1; say("traffic: variety is running (first pass over the cars on the road done)", 0); }
}
static void __cdecl hud_hook(void) { hud_draw_before(); traffic_tick(); }
static void traffic_variety(u32 exe, u32 exe_end)
{
    if (!setting("traffic", "Variety", 1)) { say("traffic: variety off (safixes.ini)", 0); return; }
    /* The call must be there, going to CHud::Draw or to another plugin that took it first (which is then called in turn). */
    u32 target = HUD_CALL + 5 + rd32(HUD_CALL + 1);
    if (*AT(HUD_CALL) != 0xE8 || (target != HUD_DRAW && target >= exe && target < exe_end)) { say("traffic: variety off: the game's HUD call is not where 1.0 US has it", 0); return; }
    u32 rel = (u32)(uptr)hud_hook - (HUD_CALL + 5);
    hud_draw_before = (void (__cdecl *)(void))(uptr)target;
    if (poke(HUD_CALL + 1, &rel, 4)) say("traffic: variety on (it reports once more when the game first draws its HUD)", 0);
    else say("traffic: variety off: Windows refused the write", 0);
}

/* ---- start ------------------------------------------------------------------------------------ */
int __stdcall DllMain(u32 self, u32 reason, void *reserved)
{
    (void)reserved;
    if (reason != 1) return 1;
    u32 len = GetModuleFileNameA(self, dir, 520);
    if (len && len < 520) {
        while (len && dir[len - 1] != '.' && dir[len - 1] != '\\' && dir[len - 1] != '/') len--;
        if (len && dir[len - 1] == '.') { dir_len = len; memcpy(ini, dir, len); memcpy(ini + len, "ini", 4); }
    }
    cfg_log = setting("log", "Write", 1);
    say("safixes: gta_sa-linux's fixes for San Andreas 1.0 US on Windows", 1);

    u32 exe = GetModuleHandleA(0);
    if (exe != 0x400000 || *(u16 *)AT(exe) != 0x5a4d || rd32(exe + rd32(exe + 0x3c)) != 0x4550 || rd32(exe + rd32(exe + 0x3c) + 0x50) < 0x800000) {
        say("this is not San Andreas 1.0 (wrong place or size in memory); nothing was changed", 0); return 1;
    }
    u32 pe = exe + rd32(exe + 0x3c), exe_end = exe + rd32(pe + 0x50);
    if (GetProcAddress(GetModuleHandleA("kernel32.dll"), "sa_loader_memstats")) {
        say("this is gta_sa-linux, which does all of this itself; nothing was changed. The plugin is for Windows.", 0); return 1;
    }
    {
        u32 si[9]; memset(si, 0, sizeof si);
        GetSystemInfo(si);                                   /* [3] is the highest address a program may use */
        address_space_mb = ((si[3] ? si[3] : 0x7ffeffffu) >> 20) + 1;
        int flag = (*(u16 *)AT(pe + 22) & 0x20) != 0;
        LINE(o); s(&o, "address space: "); n(&o, address_space_mb); s(&o, " MB; large-address flag in the exe: "); s(&o, flag ? "set" : "NOT set");
        if (address_space_mb < 2100) s(&o, flag ? " (Windows still gives 2 GB: a 32-bit Windows needs its own switch for more)" : " (run set-laa.bat to give the game 4 GB)");
        SAY(o);
    }
    raise_limits();
    raise_references();
    raise_streaming();
    radio_menu_guard();
    traffic_variety(exe, exe_end);
    say("done", 0);
    return 1;
}
