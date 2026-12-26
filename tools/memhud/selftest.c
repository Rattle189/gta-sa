/* A stand-in for the game, to try memhud.c without it: a 32-bit Linux program that puts made-up
 * pools, counters and do-nothing text functions at the addresses the plugin uses, plays Windows for
 * the handful of functions it imports, and prints what the plugin would have drawn. It says nothing
 * about whether the addresses are right in the real game; it checks everything else.
 *   gcc -m32 -O1 -o build/selftest selftest.c -lpthread && build/selftest loader && build/selftest windows && build/selftest old */
#define _GNU_SOURCE
#include <asm/ldt.h>
#include <pthread.h>
#include <stdio.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/syscall.h>
#include <unistd.h>
#define __declspec(x)
#define __stdcall __attribute__((stdcall))
#define __cdecl
#define memset plugin_memset
#define memcpy plugin_memcpy
#define DllMain plugin_main
#include "memhud.c"
#undef memset
#undef memcpy
#undef s
#undef n

static int as_loader, old_loader, key, printed;
static u32 __stdcall fake_memstats(u32 *out, u32 bytes)
{
    u32 v[12] = { 1, 3840u << 10, 2950u << 10, 1400u << 10, 890u << 10, 150u << 10, 700u << 10, 5000u << 10, 96, 40, 9, 0 };
    memcpy(out, v, bytes < sizeof v ? bytes : sizeof v);
    return sizeof v;
}
static int __stdcall fake_procmem(u32 h, u32 *pm, u32 size) { pm[2] = 1300u << 20; pm[3] = 1100u << 20; return 1; }
__stdcall u32 GetModuleHandleA(const char *name) { return name ? 1 : 0x400000; }
__stdcall u32 GetProcAddress(u32 h, const char *name)
{
    if (!strcmp(name, "sa_loader_memstats")) return as_loader ? (u32)fake_memstats : 0;
    return !strcmp(name, "K32GetProcessMemoryInfo") ? (u32)fake_procmem : 0;
}
__stdcall u32 LoadLibraryA(const char *name) { return 0; }
__stdcall u32 GetModuleFileNameA(u32 h, char *out, u32 size) { strcpy(out, "C:\\GTASA\\scripts\\memhud.asi"); return strlen(out); }
__stdcall u32 GetPrivateProfileIntA(const char *app, const char *k, int def, const char *file)
{
    if (strcmp(file, "C:\\GTASA\\scripts\\memhud.ini")) printf("FAIL settings file is %s\n", file);
    return !strcmp(k, "interval") ? 200 : def;
}
__stdcall int VirtualProtect(void *at, u32 size, u32 prot, u32 *old) { *old = 0x20; return 1; }
/* a made-up Windows address space: 1.5 GiB committed, a 300 MiB hole, the rest reserved */
__stdcall u32 VirtualQuery(const void *at, void *out, u32 size)
{
    u32 a = (u32)at, *m = out;
    if (old_loader) { memset(m, 0, 28); m[0] = m[1] = a & ~0xfffu; m[3] = 4096; m[4] = 0x1000; m[6] = 0x20000; return 28; }   /* what the loader answers */
    static const struct { u32 from, to, state, type; } r[] = {
        { 0x10000, 0x400000, 0x10000, 0 }, { 0x400000, 0x1000000, 0x1000, 0x1000000 }, { 0x1000000, 0x5e000000, 0x1000, 0x20000 },
        { 0x5e000000, 0x70c00000, 0x10000, 0 }, { 0x70c00000, 0x7ffe0000, 0x2000, 0x20000 }, { 0x7ffe0000, 0x7fff0000, 0x10000, 0 } };
    for (unsigned i = 0; i < sizeof r / sizeof r[0]; i++)
        if (a >= r[i].from && a < r[i].to) { memset(m, 0, 28); m[0] = a; m[1] = r[i].from; m[3] = r[i].to - a; m[4] = r[i].state; m[6] = r[i].type; return 28; }
    if (a > 0x80000000u) { memset(m, 0, 28); m[0] = a; m[1] = a - 0x100000 + 0x3000; m[3] = 4096; m[4] = 0x1000; m[6] = 0x20000; return 28; }   /* the stack */
    return 0;
}
__stdcall void GetSystemInfo(void *out) { ((u32 *)out)[3] = 0x7ffeffff; }
__stdcall u32 GetTickCount(void) { return 0; }
static void *thread_start(void *fn) { ((u32 (__stdcall *)(void *))fn)(0); return 0; }
__stdcall u32 CreateThread(void *a, u32 b, void *fn, void *arg, u32 c, u32 *d) { pthread_t t; pthread_create(&t, 0, thread_start, fn); return 1; }
__stdcall void Sleep(u32 ms) { usleep(ms * 1000); }
__stdcall void OutputDebugStringA(const char *t) { printf("  debug: %s\n", t); }
__stdcall u32 GetCurrentProcess(void) { return 0xffffffff; }
__stdcall int FlushInstructionCache(u32 a, const void *b, u32 c) { return 1; }
__stdcall short GetAsyncKeyState(int k) { return k == 0x78 && key ? (short)0x8000 : 0; }

static int hud_calls;
static void game_hud(void) { hud_calls++; }
static void nothing(void) { }
static u32 colour;
static void set_colour(u32 c) { colour = c; }
static void print(float x, float y, const char *t) { printf("  %4.0f,%4.0f %08x  %s\n", x, y, colour, t); printed++; if (strlen(t) > 120 || strchr(t, '~')) printf("FAIL line too long or with a tilde\n"); }
static void stub(u32 at, void *fn) { u8 *p = (u8 *)at; p[-1] = 0xC3; p[0] = 0xB8; memcpy(p + 1, &fn, 4); p[5] = 0xFF; p[6] = 0xE0; }
static void pool(u32 at, u32 size, u32 used)
{
    static u32 next = 0xC80000;
    u32 *p = (u32 *)next; next += 16;
    signed char *flags = (signed char *)next; next += (size + 15) & ~15u;
    memset(flags, 0x80, size); memset(flags, 1, used);
    p[0] = 0x900000; p[1] = (u32)flags; p[2] = size;
    *(u32 *)at = (u32)p;
}
static void frame(void) { u32 site = 0x53E4FF; ((void (*)(void))(site + 5 + *(u32 *)(site + 1)))(); }

int main(int argc, char **argv)
{
    as_loader = argc > 1 && !strcmp(argv[1], "loader");
    old_loader = argc > 1 && !strcmp(argv[1], "old");
    setvbuf(stdout, 0, _IONBF, 0);
    if (mmap((void *)0x400000, 0x900000, PROT_READ | PROT_WRITE | PROT_EXEC, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE, -1, 0) != (void *)0x400000) { puts("cannot map the stand-in image"); return 2; }
    memset((void *)0x401000, 0xCC, 0x456000);
    u8 *img = (u8 *)0x400000; img[0] = 'M'; img[1] = 'Z'; *(u32 *)(img + 0x3c) = 0x80; *(u32 *)(img + 0x80 + 0x50) = 0x900000;
    for (unsigned i = 0; i < sizeof font_fns / sizeof font_fns[0]; i++) stub(font_fns[i], nothing);
    stub(0x719430, set_colour); stub(0x71A700, print); stub(HUD_DRAW, game_hud);
    *(u8 *)0x53E4FF = 0xE8; *(u32 *)0x53E500 = HUD_DRAW - 0x53E504;
    SCREEN_W = 1920; SCREEN_H = 1080;
    STREAM_USED = 480u << 20; STREAM_LIMIT = 512u << 20;
    pool(0xB74490, 140, 31); pool(0xB74494, 110, 85); pool(0xB7449C, 350, 349); pool(0xB744C0, 140, 31); pool(0xB744A8, 2000, 220); pool(0xB744AC, 800, 15);
    pool(0xB74498, 13000, 9000); pool(0xB744A0, 2500, 1200); pool(0xB744A4, 10150, 9800); pool(0xB7448C, 500, 100); pool(0xB74484, 70000, 30000); pool(0xB74488, 3200, 900);
    u32 *refs = (u32 *)0xC00000; for (int i = 0; i < 2999; i++) refs[i * 2] = (u32)&refs[i * 2 + 2];
    FREE_REFERENCES = (u32)refs;

    /* a thread block behind FS, as Windows and the loader give every thread */
    static u32 teb[16]; u32 sp = (u32)&sp;
    teb[1] = (sp + 0x3000) & ~0xfffu; teb[2] = as_loader ? teb[1] - 0x100000 : teb[1] - 0x20000;
    struct user_desc d = { .entry_number = 1, .base_addr = (u32)teb, .limit = 0xfffff, .seg_32bit = 1, .limit_in_pages = 1, .useable = 1 };
    if (syscall(SYS_modify_ldt, 0x11, &d, sizeof d)) { puts("no LDT entry"); return 2; }
    __asm__("movw %w0, %%fs" : : "r"((1 << 3) | 7));

    printf("as %s\n", as_loader ? "sa-loader" : old_loader ? "an sa-loader without figures" : "Windows");
    plugin_main(0x10000000, 1, 0);
    if (*(u32 *)0x53E500 + 0x53E504 == HUD_DRAW) { puts("FAIL the call was not redirected"); return 1; }
    frame(); usleep(400000);
    puts(" everything:"); printed = 0; frame(); int full = printed;
    key = 1; frame(); key = 0; usleep(400000);
    puts(" one line:"); printed = 0; frame(); int one = printed;
    key = 1; frame(); key = 0; usleep(400000);
    printed = 0; frame(); int hidden = printed;
    printf(" game HUD drawn %d times of 6; lines: %d, %d, %d\n", hud_calls, full, one, hidden);
    int ok = hud_calls == 6 && (old_loader ? full == 1 : full >= 9) && one == 1 && hidden == 0;

    /* an exe that is not 1.0 US: the plugin must leave it alone */
    *(u32 *)0x53E500 = 0x58FB00 - 0x53E504;
    plugin_main(0x10000000, 1, 0);
    ok = ok && *(u32 *)0x53E500 + 0x53E504 == 0x58FB00;
    puts(ok ? "PASS" : "FAIL");
    return !ok;
}
