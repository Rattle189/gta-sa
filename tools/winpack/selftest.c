/* A stand-in for the game, to try safixes.c without it and without Windows: a Linux program that puts the bytes the
 * plugin expects at the addresses it uses, plays Windows for the handful of functions it imports, runs the plugin's
 * start and checks every byte it changed or left alone. It says nothing about whether the addresses are right in the
 * real game (they are the ones gta_sa-linux uses there every day); it checks everything else.
 *   cc -O1 -o build/selftest selftest.c && build/selftest */
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#define __declspec(x)
#define __stdcall
#define __cdecl
#define memset plugin_memset
#define memcpy plugin_memcpy
#define DllMain plugin_main
#define __thiscall
static int inits; static void *last_init;
#define CALL_INIT(p) (inits++, last_init = (p))
#include "safixes.c"
#undef memset
#undef memcpy
#undef s
#undef n

static int as_loader, top_mb, fails, checks; static u32 tick;
static struct { const char *key; int value; } overrides[32]; static int n_over;
static char logged[65536];
u32 GetModuleHandleA(const char *name) { return name ? 1 : 0x400000; }
u32 GetProcAddress(u32 h, const char *name) { (void)h; return as_loader && !strcmp(name, "sa_loader_memstats") ? 1 : 0; }
u32 GetModuleFileNameA(u32 h, char *out, u32 size) { (void)size; strcpy(out, h == 0x400000 ? "C:\\Games\\GTA\\gta_sa.exe" : "C:\\Games\\GTA\\scripts\\safixes.asi"); return (u32)strlen(out); }
u32 GetPrivateProfileIntA(const char *sec, const char *key, int def, const char *file)
{
    (void)sec;
    if (strcmp(file, "C:\\Games\\GTA\\scripts\\safixes.ini")) { printf("FAIL: settings read from %s\n", file); fails++; }
    for (int i = 0; i < n_over; i++) if (!strcmp(overrides[i].key, key)) return (u32)overrides[i].value;
    return (u32)def;
}
int VirtualProtect(void *at, u32 len, u32 prot, u32 *old) { (void)at; (void)len; (void)prot; *old = 0x20; return 1; }
u32 VirtualAlloc(void *at, u32 len, u32 type, u32 prot) { (void)at; (void)type; (void)prot; void *p = mmap(0, len, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_32BIT, -1, 0); return p == MAP_FAILED ? 0 : (u32)(uptr)p; }
void GetSystemInfo(void *out) { ((u32 *)out)[3] = (u32)(((unsigned long long)top_mb << 20) - 0x10001); }
u32 GetTickCount(void) { return tick; }
static u32 fake_free_mb, fake_block_mb;                      /* the address space as VirtualQuery tells it: used at the bottom, then free pieces of one size with a used page between them */
u32 VirtualQuery(const void *at, void *out, u32 size)
{
    u32 a = (u32)(uptr)at, *m = out, top = (u32)(((unsigned long long)top_mb << 20) - 0x10000), piece = fake_block_mb << 20, period = piece + 0x10000;
    u32 start = top - (fake_free_mb / fake_block_mb) * period;
    (void)size; memset(m, 0, 28); m[0] = a & ~0xfffu;
    if (a >= 0x401000 && a < 0x856000) { m[1] = 0x400000; m[3] = 0x856000 - a; m[4] = 0x1000; m[5] = 0x20; m[6] = 0x1000000; return 28; }   /* the game's code */
    if (a < start) { m[3] = start - a; m[4] = 0x1000; m[5] = 4; }
    else if (a < top) { u32 in = (a - start) % period; if (in < piece) { m[3] = piece - in; m[4] = 0x10000; } else { m[3] = period - in; m[4] = 0x1000; } }
    return 28;
}
u32 GetCurrentProcess(void) { return 0xffffffffu; }
u32 GetCurrentThreadId(void) { return 4242; }
int FlushInstructionCache(u32 h, const void *at, u32 len) { (void)h; (void)at; (void)len; return 1; }
u32 CreateFileA(const char *path, u32 a, u32 b, void *c, u32 how, u32 d, u32 e)
{
    (void)b; (void)c; (void)d; (void)e;
    if (a == 0x80000000u && how == 3 && !strcmp(path, "C:\\Games\\GTA\\gta_sa.exe")) return 9;   /* the game's file, opened to read and never to write */
    if (strcmp(path, "C:\\Games\\GTA\\scripts\\safixes.log")) { printf("FAIL: log written to %s\n", path); fails++; }
    if (how == 2) logged[0] = 0;
    return 7;
}
static u32 disk_pos;
u32 SetFilePointer(u32 h, int a, int *b, u32 c) { (void)h; (void)b; if (c == 0) disk_pos = (u32)a; return 0; }
int WriteFile(u32 h, const void *data, u32 len, u32 *done, void *o) { (void)h; (void)o; strncat(logged, data, len); *done = len; return 1; }
int CloseHandle(u32 h) { (void)h; return 1; }
/* gta_sa.exe "on disk": the game as it is in memory, behind a header with one section, except for the bytes a test says a mod changed */
static u32 disk_was_at; static u8 disk_was[8]; static int disk_was_len;
int ReadFile(u32 h, void *to, u32 len, u32 *done, void *o)
{
    (void)h; (void)o; u8 *out = to;
    for (u32 i = 0; i < len; i++) {
        u32 off = disk_pos + i;
        if (off < 0x400) { static u8 head[0x400]; u32 v; memset(head, 0, sizeof head); v = 0x80; memcpy(head + 0x3c, &v, 4); head[0x86] = 1; head[0x94] = 0xe0;
            u32 sec = 0x80 + 24 + 0xe0; v = 0x1000; memcpy(head + sec + 12, &v, 4); v = 0x8ff000; memcpy(head + sec + 16, &v, 4); v = 0x400; memcpy(head + sec + 20, &v, 4); out[i] = head[off]; }
        else { u32 va = off - 0x400 + 0x401000; out[i] = disk_was_len && va >= disk_was_at && va < disk_was_at + (u32)disk_was_len ? disk_was[va - disk_was_at] : *AT(va); }
    }
    *done = len; return 1;
}

#define W(at, ...) do { const u8 b_[] = { __VA_ARGS__ }; memcpy(AT(at), b_, sizeof b_); } while (0)
static void w32(u32 at, u32 v) { memcpy(AT(at), &v, 4); }
static void fresh_game(int flag)
{
    memset(AT(0x400000), 0xCC, 0x900000);
    memset(AT(0x400000), 0, 0x1000);
    W(0x400000, 'M', 'Z'); w32(0x40003c, 0x80); w32(0x400080, 0x4550); w32(0x4000d0, 0x900000); *(u16 *)AT(0x400096) = (u16)(0x10f | (flag ? 0x20 : 0));
    for (u32 i = 0; i < sizeof limits / sizeof limits[0]; i++) { *AT(limits[i].at) = 0x68; w32(limits[i].at + 1, limits[i].was); }
    W(0x5b8fe3, 0x6a, 50);
    W(0x64e7d1, 0x8b, 0x44, 0x24, 0x48, 0x0f, 0xb6, 0x89, 0xde);
    { static const u32 l[] = { 0x5534f5, 0x553923, 0x553cb3 }, e[] = { 0x553529, 0x553944, 0x553a53, 0x553b03 }; for (int i = 0; i < 3; i++) w32(l[i], 0xB748F8); for (int i = 0; i < 4; i++) w32(e[i], 0xB75898); w32(0xB76844, 0); w32(0xB76840, 0); }
    W(0x5b8e54, 0x68); w32(0x5b8e55, 12000); W(0x5b8eaf, 0xb9); w32(0x5b8eb0, 12000); w32(0x9654F8, 0x9654FC);
    for (u32 i = 0; i < sizeof stores / sizeof stores[0]; i++) {     /* each store's hand-out routine, its count at zero and its records as the game makes them */
        struct store *st = &stores[i]; u32 fn = st->fn;
        W(fn, 0xa1); w32(fn + 1, st->count_at); memcpy(AT(fn + 5), st->mid, st->mid_len); W(fn + 0xB, 0x81, 0xc6); w32(fn + 0xD, st->base);
        w32(st->count_at, 0);
        for (u32 k = 0; k < st->own; k++) { memset(AT(st->base + k * st->size), 0, st->size); w32(st->base + k * st->size, 0x85BD30); w32(st->base + k * st->size + 8, 0xffffffff); }
        st->extra_at = st->extra_cap = st->extra_n = st->on = 0; st->have_tmpl = st->tried_tmpl = st->told = st->told_full = st->told_moved = 0;
    }
    W(0x5719b0, 0xb8); w32(0x5719b1, 0xB9B9A8); W(0x5719ba, 0xba); w32(0x5719bb, 3000); W(0x5719d1, 0xc7, 0x05); w32(0x5719d3, 0xBA1760);
    W(0x5b8e64, 0xc7, 0x05); w32(0x5b8e66, 0x8A5A80); w32(0x5b8e6a, 0x3200000);
    W(0x4099c0, 0x7c); W(0x409a69, 0x7c); W(0x40d2c8, 0x7c); W(0x40d3a7, 0x7c); W(0x40d7ce, 0x0f, 0x8c); W(0x40e0ff, 0x7c); W(0x40e115, 0x7d);
    W(0x4eb3d3, 0xa0,0x49,0xcb,0xb7,0x00, 0x84,0xc0, 0x75,0x09, 0xa0,0x48,0xcb,0xb7,0x00, 0x84,0xc0, 0x74,0x3d);
    W(0x4eb9d9, 0xa0,0x49,0xcb,0xb7,0x00, 0x84,0xc0, 0x75,0x19, 0xa0,0x48,0xcb,0xb7,0x00, 0x84,0xc0, 0x75,0x10);
    W(0x4e82a4, 0x8a,0x15,0x49,0xcb,0xb7,0x00, 0x84,0xd2, 0x75,0x13, 0x8a,0x15,0x48,0xcb,0xb7,0x00, 0x84,0xd2, 0x75,0x09);
    W(HUD_CALL, 0xE8); w32(HUD_CALL + 1, HUD_DRAW - (HUD_CALL + 5));
    w32(0xB1F650, 0); w32(0xB478F8, 0); memset(AT(0xB74480), 0, 0x48); memset(AT(0xA9B0C8), 0, 4 * 700);
    n_over = 0; as_loader = 0; top_mb = 2048; hud_draw_before = 0; stream_set = 0; fake_free_mb = 1500; fake_block_mb = 500; w32(STREAM_LIMIT, 0); w32(STREAM_USED, 0);
}
static void set(const char *key, int value) { overrides[n_over].key = key; overrides[n_over++].value = value; }
static void check(int ok, const char *what) { checks++; if (!ok) { fails++; printf("FAIL: %s\n", what); } }
static void run(const char *name) { plugin_main(1, 1, 0); printf("---- %s\n%s", name, logged); }
/* What the game would run after the changes, read back from its bytes. */
static int menu_pause_a(u32 at, int user, int code, int menu)   /* returns 1 when the changed test takes its jump */
{
    const u8 *q = AT(at);
    int al = (code | user | menu) != 0;
    check(q[0] == 0x66 && q[1] == 0xa1 && rd32(at + 2) == 0xB7CB48 && q[6] == 0x0a && q[7] == 0xc4 && q[8] == 0x0a && q[9] == 0x05 && rd32(at + 10) == 0xBA67A4 && q[16] == 0x90 && q[17] == 0x90, "radio: rewritten test");
    return q[14] == 0x75 ? al : !al;
}

int main(void)
{
    if (mmap(AT(0x400000), 0x900000, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE, -1, 0) != (void *)AT(0x400000)) { puts("no room at 0x400000"); return 2; }

    fresh_game(0); run("stock exe, 2 GB");
    for (u32 i = 0; i < sizeof limits / sizeof limits[0]; i++) check(*AT(limits[i].at) == 0x68 && rd32(limits[i].at + 1) == limits[i].now, limits[i].what);
    check(AT(0x5b8fe3)[0] == 0x6a && AT(0x5b8fe3)[1] == 127, "vehicle structures");
    check(rd32(0x64e7d1) == 0x9090c033 && *AT(0x64e7d5) == 0x0f && strstr(logged, "doors: a door number the game does not know") != 0, "doors: the unknown door takes entry 0");
    check(rd32(0x5534f5) != 0xB748F8 && rd32(0x5534f5) == rd32(0x553923) && rd32(0x553923) == rd32(0x553cb3) && rd32(0x553529) == rd32(0x553b03) && rd32(0x553944) == rd32(0x553a53)
          && rd32(0x553529) - rd32(0x5534f5) >= 40000 && strstr(logged, "things in view at once raised from 1000 to 10000") != 0, "things in view: both lists moved, every use");
    check(rd32(0x5b8e55) == 72000 && rd32(0x5b8eb0) == 72000 && strstr(logged, "models drawn at once raised from 1000 to 6000") != 0, "models drawn at once: both sizes");
    check(rd32(0x5b8e6a) == 256u << 20 && rd32(0x5b8e66) == 0x8A5A80, "streaming 256 on 2 GB");
    check(*AT(0x4099c0) == 0x7c && *AT(0x40e115) == 0x7d, "comparisons untouched below 2048");
    {   /* the game's routine, as it would now run: string the records together and end the list */
        u32 table = rd32(0x5719b1), count = rd32(0x5719bb), last = rd32(0x5719d3);
        check(table != 0xB9B9A8 && table >= 0x10000 && count == 24000 && last == table + 8 * (count - 1), "reference table");
        for (u32 i = 0; i < count; i++) { w32(table + 8 * i, table + 8 * (i + 1)); w32(table + 8 * i + 4, 0); }
        w32(last, 0);
        u32 walked = 0; for (u32 r = table; r; r = rd32(r)) walked++;
        check(walked == 24000, "reference list length");
    }
    /* radio: a station that is already on is left alone (jump taken at 0x4eb3d3 means "not paused, restart") */
    check(menu_pause_a(0x4eb3d3, 0, 0, 0) == 1 && menu_pause_a(0x4eb3d3, 0, 0, 1) == 0 && menu_pause_a(0x4eb3d3, 1, 0, 0) == 0 && menu_pause_a(0x4eb3d3, 0, 1, 0) == 0, "radio: start check");
    check(AT(0x4eb3d3)[15] == 0x3f && 0x4eb3d3 + 16 + 0x3f == 0x4eb3d3 + 18 + 0x3d, "radio: start check lands where the old jump did");
    check(menu_pause_a(0x4eb9d9, 0, 0, 0) == 0 && menu_pause_a(0x4eb9d9, 0, 0, 1) == 1, "radio: service check");
    check(0x4eb9d9 + 16 + AT(0x4eb9d9)[15] == 0x4eb9d9 + 18 + 0x10 && 0x4eb9d9 + 18 + 0x10 == 0x4eb9d9 + 9 + 0x19, "radio: service check lands where the old jumps did");
    {   const u8 *q = AT(0x4e82a4);
        check(q[0] == 0x66 && q[1] == 0x8b && q[2] == 0x15 && rd32(0x4e82a4 + 3) == 0xB7CB48 && q[7] == 0x0a && q[8] == 0xd6 && q[9] == 0x0a && q[10] == 0x15 && rd32(0x4e82a4 + 11) == 0xBA67A4 && q[15] == 0x75, "radio: picked station test");
        check(0x4e82a4 + 17 + q[16] == 0x4e82a4 + 10 + 0x13 && 0x4e82a4 + 10 + 0x13 == 0x4e82a4 + 20 + 0x09, "radio: picked station lands where the old jumps did"); }
    check(rd32(HUD_CALL + 1) == (u32)(uptr)hud_hook - (HUD_CALL + 5) && (uptr)hud_draw_before == HUD_DRAW, "HUD call taken, old target kept");

    /* traffic: three cars of model 400 and one of 401 on the road; 402 loaded but absent; 403 never picked */
    {   enum { POOL = 0x900000, OBJ = 0x910000, FLAGS = 0xA00000, MODELS = 0xA10000 };
        w32(0xB74494, POOL); w32(POOL, OBJ); w32(POOL + 4, FLAGS); w32(POOL + 8, 20);
        memset(AT(FLAGS), 0x80, 20);
        for (int k = 0; k < 4; k++) { *AT(FLAGS + k) = 1; *(u16 *)AT(OBJ + k * 2584 + 0x22) = (u16)(k < 3 ? 400 : 401); }
        for (int i = 0; i < 4; i++) { w32(0xA9B0C8 + 4 * (400 + i), MODELS + 0x100 * i); *(short *)AT(MODELS + 0x100 * i + 0x52) = (short)(i == 3 ? 0 : 10); w32(MODELS + 0x100 * i, 0x85C5C8); }
        tick = 5000; traffic_tick();
        check(*(short *)AT(MODELS + 0x52) == 4 && *(short *)AT(MODELS + 0x152) == 10 && *(short *)AT(MODELS + 0x252) == 40 && *(short *)AT(MODELS + 0x352) == 0, "traffic weights");
        *AT(FLAGS) = 0x80; *AT(FLAGS + 1) = 0x80; *AT(FLAGS + 2) = 0x80;
        tick = 5500; traffic_tick(); check(*(short *)AT(MODELS + 0x52) == 4, "traffic: not more than once a second");
        tick = 6100; traffic_tick(); check(*(short *)AT(MODELS + 0x52) == 40, "traffic weights restored as cars leave");
        check(strstr(logged, "variety is running") != 0, "traffic reports its first pass");
    }

    fresh_game(1); top_mb = 4096; run("flag set, 4 GB");
    check(rd32(0x5b8e6a) == 512u << 20, "streaming 512 on 4 GB");
    {   /* the low-space watch, with the game's start-up routine having stored the limit */
        w32(STREAM_LIMIT, rd32(0x5b8e6a)); w32(STREAM_USED, 500u << 20);
        tick = 10000; streaming_guard(); check(rd32(STREAM_LIMIT) == 512u << 20, "watch: plenty free, limit kept");
        fake_free_mb = 300; fake_block_mb = 150; tick = 11000; streaming_guard(); check(rd32(STREAM_LIMIT) == 512u << 20, "watch: not more than every two seconds");
        tick = 12100; streaming_guard(); check(rd32(STREAM_LIMIT) == (500u << 20) - (500u << 20) / 8, "watch: low, limit an eighth below what is loaded");
        w32(STREAM_USED, 100u << 20); tick = 15000; streaming_guard(); check(rd32(STREAM_LIMIT) == 96u << 20, "watch: never under 96 MB");
        tick = 18000; streaming_guard(); check(rd32(STREAM_LIMIT) == 96u << 20, "watch: stays there while low");
        fake_free_mb = 920; fake_block_mb = 40; tick = 21000; streaming_guard(); check(rd32(STREAM_LIMIT) == 96u << 20, "watch: a small largest piece counts as low");
        fake_free_mb = 1000; fake_block_mb = 500; tick = 24000; streaming_guard(); check(rd32(STREAM_LIMIT) == 112u << 20, "watch: creeps back up when plenty is free");
        for (int i = 0; i < 30; i++) { tick += 3000; streaming_guard(); }
        check(rd32(STREAM_LIMIT) == 512u << 20, "watch: back up to what was set and no further");
        check(strstr(logged, "limit lowered from 512 to 437 MB") != 0, "watch: reports");
        /* another mod writes its own limit: that becomes the ceiling, and it is guarded all the same */
        w32(STREAM_LIMIT, 1535u << 20); w32(STREAM_USED, 1529u << 20); tick += 3000; streaming_guard(); check(rd32(STREAM_LIMIT) == 1535u << 20, "watch: another mod's limit kept while there is room");
        fake_free_mb = 300; fake_block_mb = 150; tick += 3000; streaming_guard(); check(rd32(STREAM_LIMIT) == (1529u << 20) - (1529u << 20) / 8, "watch: another mod's limit lowered when room runs out");
        fake_free_mb = 1000; fake_block_mb = 500; for (int i = 0; i < 30; i++) { tick += 3000; streaming_guard(); }
        check(rd32(STREAM_LIMIT) == 1535u << 20, "watch: and let back up to that mod's number");
        printf("%s", strstr(logged, "streaming: address"));
    }
    check(strstr(logged, "4096 MB; large-address flag in the exe: set") != 0, "address space line");

    fresh_game(1); top_mb = 3072; run("flag set, 3 GB");
    check(rd32(0x5b8e6a) == 384u << 20, "streaming 384 on 3 GB");

    fresh_game(1); top_mb = 4096; set("MemoryMB", 4096); run("4 GB, 4096 MB asked for");
    check(rd32(0x5b8e6a) == 1365u << 20 && *AT(0x4099c0) == 0x7c && strstr(logged, "cut to 1365") != 0, "streaming cut to a third of the address space");
    fresh_game(1); top_mb = 4096; set("MemoryMB", 1000); run("4 GB, 1000 MB asked for");
    check(rd32(0x5b8e6a) == 1000u << 20 && strstr(logged, "WARNING") != 0, "warning above a sixth");

    fresh_game(1); top_mb = 4096; 
    fresh_game(1); top_mb = 4096; set("MemoryMB", 600); run("4 GB, 600 MB asked for");
    check(rd32(0x5b8e6a) == 600u << 20 && strstr(logged, "WARNING") == 0, "no warning for a size that fits");
    fresh_game(1); top_mb = 4096; set("LowSpaceFreeMB", 0); set("Variety", 0); set("DrawnAtOnce", 0); set("VisibleAtOnce", 0); run("4 GB, watch and traffic off");
    check(rd32(HUD_CALL + 1) == HUD_DRAW - (HUD_CALL + 5) && !guard_on && strstr(logged, "low-space watch off (safixes.ini)") != 0, "HUD call untouched when nothing needs it");
    fresh_game(1); top_mb = 4096; set("Variety", 0); run("4 GB, traffic off, watch on");
    check(rd32(HUD_CALL + 1) == (u32)(uptr)hud_hook - (HUD_CALL + 5) && guard_on && !traffic_on, "HUD call taken for the watch alone");
    fresh_game(0); set("MemoryMB", 2000); run("2 GB, 2000 MB asked for");
    check(rd32(0x5b8e6a) == 682u << 20, "cut on 2 GB");

    fresh_game(0); w32(0x55113f, 5000); W(0x5b8fe3, 0x6a, 100); w32(0x5719bb, 9000); w32(0x5b8e6a, 512u << 20); W(0x4eb3d3, 0xe9); w32(HUD_CALL + 1, 0x500000 - (HUD_CALL + 5));
    run("another mod got there first: tasks, vehicle structures, references, streaming, one radio check, the HUD call inside the exe");
    check(rd32(0x55113f) == 5000 && AT(0x5b8fe3)[1] == 100 && rd32(0x5719bb) == 9000 && rd32(0x5719b1) == 0xB9B9A8 && rd32(0x5b8e6a) == 512u << 20 && *AT(0x4eb3d3) == 0xe9 && AT(0x4eb3d3)[1] == 0x49, "another mod's values kept");
    check(rd32(0x551177) == 800 && AT(0x4eb9d9)[0] == 0x66 && AT(0x4e82a4)[0] == 0x66 && !guard_on && !traffic_on, "the rest still done; no watch on a limit that is not ours");
    check(rd32(HUD_CALL + 1) == 0x500000 - (HUD_CALL + 5) && strstr(logged, "2 of 3 checks") != 0, "HUD call kept, radio count");

    fresh_game(0); w32(HUD_CALL + 1, 0x10000000 - (HUD_CALL + 5)); run("another plugin took the HUD call first");
    check((uptr)hud_draw_before == 0x10000000 && rd32(HUD_CALL + 1) == (u32)(uptr)hud_hook - (HUD_CALL + 5), "chained after the other plugin");

    fresh_game(0);
    for (u32 i = 0; i < sizeof limits / sizeof limits[0]; i++) set(limits[i].key, 0);
    set("VehicleStructures", 0); set("DrawnAtOnce", 0); set("VisibleAtOnce", 0); set("UnknownDoorGuard", 0); set("EntityReferences", 0); for (u32 i = 0; i < sizeof stores / sizeof stores[0]; i++) set(stores[i].key, 0); set("MemoryMB", 0); set("MenuCountsAsPause", 0); set("Variety", 0); set("LowSpaceFreeMB", 0);
    {   static u8 before[0x900000]; memcpy(before, AT(0x400000), sizeof before);
        run("everything switched off in safixes.ini");
        check(!memcmp(before, AT(0x400000), sizeof before), "nothing changed when everything is off");
        fresh_game(0); as_loader = 1; memcpy(before, AT(0x400000), sizeof before); run("under gta_sa-linux");
        check(!memcmp(before, AT(0x400000), sizeof before), "nothing changed under the loader");
        fresh_game(0); w32(0x4000d0, 0x300000); memcpy(before, AT(0x400000), sizeof before); run("some other exe");
        check(!memcmp(before, AT(0x400000), sizeof before), "nothing changed in another exe"); }

    fresh_game(0); set("Tasks", 3000); set("Links", 5); set("EntityReferences", 50000); set("VehicleStructures", 90); set("Write", 0); logged[0] = 0; run("own numbers, no log");
    check(rd32(0x55113f) == 3000 && rd32(0x550f46) == 100000 && rd32(0x5719bb) == 50000 && AT(0x5b8fe3)[1] == 90 && !logged[0], "numbers from safixes.ini; a number below the game's own falls back to ours; no log");

    /* the first HUD draw: what is in force, and a model table that is not the game's own */
    fresh_game(1); top_mb = 4096; run("4 GB, then the first HUD draw");
    {   enum { POOL = 0x900000, MODELS = 0xA10000 };
        w32(0xB744A8, POOL); w32(POOL + 8, 50000); w32(STREAM_LIMIT, 1535u << 20);
        w32(0x5719bb, 60000);                                /* another mod changed the count after us */
        report_in_force(); printf("%s", strstr(logged, "in force"));
        check(strstr(logged, "tasks 50000") != 0 && strstr(logged, "1535 MB (changed by another mod") != 0 && strstr(logged, "That mix can crash") != 0, "report: another mod's numbers and the mixed reference routine");
        w32(0xA9B0C8 + 4 * 400, MODELS); w32(MODELS, 0x85C5C8); *(short *)AT(MODELS + 0x52) = 10;
        w32(0xA9B0C8 + 4 * 401, MODELS + 0x100); w32(MODELS + 0x100, 0x12345678); *(short *)AT(MODELS + 0x152) = 10;
        w32(0xB74494, 0); traffic_told = 0; tick = 900000; traffic_tick(); tick += 2000; traffic_tick();
        check(*(short *)AT(MODELS + 0x52) == 10 && strstr(logged, "vehicle model table is not as 1.0 US has it") != 0, "traffic: a foreign model table is not written to"); }

    /* model stores: 95 animated objects where the game has room for 92 */
    fresh_game(1); top_mb = 4096; set("AnimatedObjects", 95); set("TimedObjects", 0); run("4 GB, then 97 animated objects with room for 95");
    {   struct store *st = &stores[0]; u32 after = st->base + st->own * st->size, guard = rd32(after);
        check(*AT(st->fn + 5) == 0xe9 && rd32(st->fn + 6) == (u32)(uptr)add_animated - (st->fn + 10) && rd32(st->fn + 1) == st->count_at && rd32(st->fn + 0xD) == st->base, "store: taken over between the two numbers");
        check(*AT(stores[1].fn + 5) == 0x56, "store: one switched off is untouched");
        inits = 0;
        for (int id = 3000; id < 3092; id++) add_animated(id);
        check(rd32(st->count_at) == 92 && rd32(MODEL_TABLE + 4 * 3091) == st->base + 91 * st->size && inits == 92, "store: the game's own records first");
        void *p = add_animated(3092);
        check(rd32(st->count_at) == 92 && (u32)(uptr)p == st->extra_at && rd32(MODEL_TABLE + 4 * 3092) == st->extra_at && rd32(st->extra_at) == 0x85BD30 && rd32(st->extra_at + 8) == 0xffffffff && last_init == p, "store: the 93rd comes from the extra room, made like the game's");
        add_animated(3093); add_animated(3094);
        check(rd32(after) == guard && st->extra_n == 3 && strstr(logged, "the game's own 92 are used up (model 3092)") != 0, "store: nothing written past the game's store");
        add_animated(3095);
        check(strstr(logged, "animated objects FULL at 95") != 0 && rd32(st->count_at) == 93, "store: full is said, then the game's own behaviour");
        report_in_force(); check(strstr(logged, "animated objects 96/95") != 0 && strstr(logged, "timed objects 0/169") != 0, "store: use in the report");
        w32(st->count_at, 0); add_animated(3000); check(st->extra_n == 0 && rd32(st->count_at) == 1, "store: starts afresh with the game");
        w32(st->fn + 1, 0xC00000); w32(st->fn + 0xD, 0xC00004); w32(0xC00000, 7); p = add_animated(3001);
        check((u32)(uptr)p == 0xC00004 + 7 * st->size && rd32(0xC00000) == 8 && strstr(logged, "another mod moved this store") != 0, "store: a store moved by another mod afterwards is followed"); }
    /* plain object types: the game itself puts a few in before the routine is first called */
    fresh_game(1); top_mb = 4096; set("ObjectTypes", 14010); run("4 GB, then 14005 plain object types");
    {   struct store *st = &stores[3]; u32 after = st->base + st->own * st->size, guard = rd32(after);
        check(*AT(st->fn + 5) == 0xe9 && *AT(st->fn + 10) == 0x90 && rd32(st->fn + 0xD) == st->base, "plain store: six bytes taken over");
        w32(st->count_at, 6);
        for (int id = 0; id < 14005 - 6; id++) add_plain(1000 + id % 15000);
        check(rd32(st->count_at) == 14000 && st->extra_n == 5 && rd32(after) == guard && rd32(st->extra_at + 4 * st->size) == 0x85BD30, "plain store: 14000 of the game's, then ours");
        report_in_force(); check(strstr(logged, "plain object types 14005/14010") != 0, "plain store: use in the report"); }

    fresh_game(1); W(stores[0].fn + 0xD, 0x11, 0x22, 0x33, 0x44); run("a store another mod already moved");
    check(*AT(stores[0].fn + 5) == 0x56 && strstr(logged, "animated objects left alone: the game's own 92 are not there") != 0 && *AT(stores[1].fn + 5) == 0xe9, "store: stand down for a store already changed");

    /* the crash recorder: a write to address 8 from the game's code, called from two places in it */
    fresh_game(1); top_mb = 4096; run("4 GB, then a fault");
    {   u32 rec[20] = { 0xC0000005u, 0, 0, 0x4C5A3D, 2, 1, 8 }, ctx[60]; memset(ctx, 0, sizeof ctx);
        enum { STACK = 0xB00000 };
        ctx[0xB0 / 4] = 0x11111111; ctx[0xC4 / 4] = STACK; ctx[0xB4 / 4] = STACK + 0x40;
        memset(AT(STACK), 0, 0x8000); w32(STACK + 4, 0x53BF10); w32(STACK + 8, 0x12345); w32(STACK + 0x20, 0x748DA5); w32(STACK + 0x30, 0xA10000);
        u32 *info[2] = { rec, ctx };
        ctx[0xA4 / 4] = 0xB22CE4; w32(0xA9B0C8 + 418 * 4, 0xB22CE4); w32(0xB22CE4 + 0x1C, 0); *AT(0x8E4CC0 + 418 * 20 + 0x10) = 0;
        /* a mod's jump in the model code, and a changed entry in the model's table of routines */
        w32(0xB22CE4, 0x85C5C8); memcpy(disk_was, AT(0x4C9687), 5); disk_was_at = 0x4C9687; disk_was_len = 5; *AT(0x4C9687) = 0xe9; w32(0x4C9688, 0x748DA5 - 0x4C968C);
        int r = on_fault(info); printf("%s", strstr(logged, "CRASH"));
        check(strstr(logged, "CRASH: the game at 0x004c9687 is not what gta_sa.exe holds") != 0 && strstr(logged, ", a jump to gta_sa.exe+0x00348da5") != 0, "recorder: a change in the code against the file, and where its jump leads");
        memcpy(AT(0x4C9687), disk_was, 5); disk_was_len = 0;
        check(strstr(logged, "CRASH: a register holds the record of model 418; its data in memory: NO (nothing loaded for it), load state 0") != 0, "recorder: a model's record in a register, and whether it is loaded");
        check(r == 0, "recorder passes the fault on");
        check(strstr(logged, "CRASH: bad memory access (0xc0000005) at gta_sa.exe+0x000c5a3d, writing 0x00000008, thread 4242") != 0, "recorder: what and where");
        check(strstr(logged, "eax 0x11111111") != 0 && strstr(logged, "esp 0x00b00000") != 0, "recorder: registers");
        check(strstr(logged, "called from gta_sa.exe+0x0013bf10, gta_sa.exe+0x00348da5\r\n") != 0, "recorder: only code addresses in the trail");
        {   /* ImVehFt's siren-light fault: stepped over only at its two places, with a null pointer, and with ImVehFt 2.1.1's bytes around */
            static const u8 sig[] = { 0x8b,0x50,0x0c, 0x88,0x58,0x08, 0x8a,0x52,0x02, 0x88,0x50,0x09, 0x8b,0x70,0x0c, 0x38,0x5e,0x03 }, nx[] = { 0x8b,0x15,1,2,3,4,0x33,0xdb,0x42 };
            u32 lr[20] = { 0xC0000005u, 0, 0, 0x4057fb, 2, 0, 2 }, lc[60]; u32 *li[2] = { lr, lc }; int seen = crash_seen;
            memset(lc, 0, sizeof lc); lc[0xC4 / 4] = 0xB00000; lc[0xA0 / 4] = 0x1234; lc[0xB8 / 4] = 0x4057fb;
            memcpy(AT(0x4057f5), sig, sizeof sig); memcpy(AT(0x405848), nx, sizeof nx);
            check(on_fault(li) == -1 && lc[0xB8 / 4] == 0x405848 && crash_seen == seen && strstr(logged, "ImVehFt: a vehicle with its siren on") != 0, "ImVehFt: the missing light is stepped over, and it is not a crash record");
            lc[0xB8 / 4] = 0x4057fb; lc[0xA8 / 4] = 0x777;
            check(on_fault(li) == 0 && lc[0xB8 / 4] == 0x4057fb, "ImVehFt: a real pointer there is not ours to step over");
            lc[0xA8 / 4] = 0; *AT(0x4057f8) = 0x90;
            check(on_fault(li) == 0 && lc[0xB8 / 4] == 0x4057fb, "ImVehFt: other bytes around it (another build) are left alone");
            lr[3] = 0x405804; lc[0xB8 / 4] = 0x405804; lc[0xA0 / 4] = 0; *AT(0x4057f8) = 0x88;
            check(on_fault(li) == -1 && lc[0xB8 / 4] == 0x405848, "ImVehFt: the second place");
            {   static const u8 rs[] = { 0x8b,0x45,0xf8, 0x80,0x78,0x20,0x00, 0x0f,0x84,0x9d,0x00,0x00,0x00 };
                memcpy(AT(0x407983), rs, sizeof rs); lr[3] = 0x407986; lr[6] = 0x20; lc[0xB8 / 4] = 0x407986; lc[0xB0 / 4] = 0;
                check(on_fault(li) == -1 && lc[0xB8 / 4] == 0x407a2d && strstr(logged, "ImVehFt: it had no record for the vehicle") != 0, "ImVehFt: the missing vehicle record takes the flag-off way");
                lc[0xB8 / 4] = 0x407986; lc[0xB0 / 4] = 0x5000;
                check(on_fault(li) == 0 && lc[0xB8 / 4] == 0x407986, "ImVehFt: a real record there is left alone");
                memset(AT(0x407983), 0xCC, sizeof rs);
            }
            memset(AT(0x4057f5), 0xCC, sizeof sig); memset(AT(0x405848), 0xCC, sizeof nx); crash_seen = seen;
        }
        u32 cpp[20] = { 0xE06D7363u }; u32 *info2[2] = { cpp, ctx }; int before = crash_seen;
        check(on_fault(info2) == 0 && crash_seen == before, "recorder: a C++ exception is not a crash");
        for (int i = 0; i < 20; i++) on_fault(info);
        check(crash_seen == 12, "recorder: twelve records at most");
        plugin_main(1, 0, (void *)1); check(strstr(logged, "ending through ExitProcess, after the fault above") != 0, "exit note"); }

    printf("\n%d checks, %d failed\n", checks, fails);
    return fails != 0;
}
