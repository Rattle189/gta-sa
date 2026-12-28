/* Host implementations of the Windows API functions the game imports.
 * Each handler receives the guest's 32-bit stack arguments. Entries with a
 * NULL handler are logged when called and return 0. */
#define _GNU_SOURCE
#include "loader.h"
#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fnmatch.h>
#include <fcntl.h>
#include <limits.h>
#include <pthread.h>
#include <sched.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <poll.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/sysinfo.h>
#include <time.h>
#include <unistd.h>

#define FN(name) uint64_t name(uint32_t *a)   /* not static: winx.c builds on some of these */
#define VROOT "C:\\GTASA"

void set_err(uint32_t e) { teb()[13] = e; }

/* ---- strings ---------------------------------------------------------- */
static size_t wlen(const uint16_t *w) { size_t n = 0; while (w[n]) n++; return n; }

/* ---- paths ------------------------------------------------------------ */
static char vcwd[PATH_MAX] = "";             /* host directory acting as the current directory */
#define VUSER "C:\\Documents"                 /* what the game sees as "My Documents" */
static char user_dir[PATH_MAX] = "";         /* host directory behind VUSER; the only place the game may write */
static char mods_dir[PATH_MAX] = "";         /* laid over the game folder: read first, and where writes to the game folder go */

static void init_dirs(void)
{
    if (*user_dir) return;
    snprintf(user_dir, sizeof user_dir, "%s/Documents", loader_data_dir());
    char tmp[PATH_MAX]; snprintf(tmp, sizeof tmp, "%s", user_dir);
    for (char *c = tmp + 1; *c; c++) if (*c == '/') { *c = 0; mkdir(tmp, 0755); *c = '/'; }
    mkdir(tmp, 0755);
    /* The game's "GTA San Andreas User Files" (saves, settings, gallery) lies in the user's real documents folder.
     * The game reaches it through a link in its private Documents folder, so that it can write there and nowhere
     * else in the user's documents. */
    char link[PATH_MAX + 32], now[PATH_MAX]; const char *saves = loader_saves_dir(); struct stat st; ssize_t n;
    snprintf(link, sizeof link, "%s/GTA San Andreas User Files", user_dir);
    if (strcmp(link, saves)) {
        snprintf(tmp, sizeof tmp, "%s", saves);
        for (char *c = tmp + 1; *c; c++) if (*c == '/') { *c = 0; mkdir(tmp, 0755); *c = '/'; }
        mkdir(tmp, 0755);
        if ((n = readlink(link, now, sizeof now - 1)) >= 0) { now[n] = 0; if (strcmp(now, saves)) { unlink(link); if (symlink(saves, link)) LOG("saves: cannot link %s", link); } }
        else if (lstat(link, &st)) { if (symlink(saves, link)) LOG("saves: cannot link %s (%s)", link, strerror(errno)); }
        else if (!rmdir(link)) { if (symlink(saves, link)) LOG("saves: cannot link %s", link); }       /* an empty folder gives way */
        else LOG("saves: %s is a folder with files in it, so it is used instead of %s", link, saves);
    }
    snprintf(mods_dir, sizeof mods_dir, "%.*s/mods", (int)(strrchr(user_dir, '/') - user_dir), user_dir);
    mkdir(mods_dir, 0755);
    strcpy(vcwd, game_dir);
}
void loader_mods_dir(char *out, size_t size) { init_dirs(); snprintf(out, size, "%s", mods_dir); }
/* Path of a file the loader keeps for itself, next to the game's Documents folder. */
void loader_state_path(char *out, size_t size, const char *name)
{
    init_dirs();
    snprintf(out, size, "%.*s/%s", (int)(strrchr(user_dir, '/') - user_dir), user_dir, name);
}
static int writable(const char *host)
{
    return !strncmp(host, user_dir, strlen(user_dir)) || !strncmp(host, mods_dir, strlen(mods_dir));
}

/* Resolve one path component case-insensitively inside dir. */
static int fix_case(const char *dir, char *comp)
{
    DIR *d = opendir(*dir ? dir : "/");
    if (!d) return 0;
    struct dirent *e; int ok = 0;
    while ((e = readdir(d)))
        if (!strcasecmp(e->d_name, comp)) { strcpy(comp, e->d_name); ok = 1; break; }
    closedir(d);
    return ok;
}

/* Walk the components of a Windows-style relative path below a host directory, matching
 * names without regard to case. Missing trailing components keep their spelling so that
 * files can be created. */
static void walk(char *out, const char *root, const char *win)
{
    char rest[PATH_MAX];
    snprintf(rest, sizeof rest, "%s", win);
    char *save = NULL;                                        /* several threads translate paths at once */
    for (char *c = strtok_r(rest, "\\/", &save); c; c = strtok_r(NULL, "\\/", &save)) {
        if (!strcmp(c, ".")) continue;
        if (!strcmp(c, "..")) { char *s = strrchr(out, '/'); if (s && strlen(out) > strlen(root)) *s = 0; continue; }
        char comp[NAME_MAX + 1]; snprintf(comp, sizeof comp, "%s", c);
        for (size_t n = strlen(comp); n && (comp[n - 1] == ' ' || comp[n - 1] == '.'); ) comp[--n] = 0;   /* Windows ignores trailing spaces and dots */
        if (!*comp) continue;
        struct stat st; char probe[PATH_MAX + NAME_MAX + 2];
        snprintf(probe, sizeof probe, "%s/%s", out, comp);
        if (lstat(probe, &st)) fix_case(out, comp);
        strcat(out, "/"); strcat(out, comp);
    }
}
/* Translate a Windows path to a host path. Paths in the game folder are looked up in the mods
 * folder first; with for_write, a file that is not in the mods folder yet is placed there, so
 * the game folder itself is never written. */
static void host_path_ex(const char *win, char *out, int for_write)
{
    const char *root = game_dir;
    init_dirs();
    if (!strcasecmp(win, "NUL") || !strcasecmp(win, "NUL:")) { strcpy(out, "/dev/null"); return; }   /* the Windows null device: reads as empty, swallows writes */
    if (!strncmp(win, "\\\\?\\", 4) && win[4] && win[5] == ':') win += 4;       /* \\?\C:\... is an ordinary path written the long way */
    if (win[0] == '\\' && win[1] == '\\') { strcpy(out, "/nonexistent/windows-device"); return; }   /* pipes, devices, network shares */
    if (!strncasecmp(win, VUSER, strlen(VUSER))) { strcpy(out, user_dir); win += strlen(VUSER); root = user_dir; }
    else if (!strncasecmp(win, VROOT, strlen(VROOT))) { strcpy(out, game_dir); win += strlen(VROOT); }
    else if (win[0] && win[1] == ':') { strcpy(out, game_dir); win += 2; }
    else if (win[0] == '\\' || win[0] == '/') strcpy(out, game_dir);
    else { strcpy(out, vcwd); if (writable(vcwd)) root = !strncmp(vcwd, user_dir, strlen(user_dir)) ? user_dir : mods_dir; }
    walk(out, root, win);
    /* The game folder and the mods folder are two layers of one tree. A file comes from the mods
     * folder when it is there, otherwise from the game folder; a folder present in both is the
     * game's. New files go to the mods folder. */
    size_t g = strlen(game_dir), m = strlen(mods_dir);
    const char *rel;
    if (!strncmp(out, mods_dir, m) && (!out[m] || out[m] == '/')) rel = out + m;
    else if (!strncmp(out, game_dir, g) && (!out[g] || out[g] == '/')) rel = out + g;
    else return;
    char over[PATH_MAX * 2], game[PATH_MAX * 2], r[PATH_MAX]; struct stat so, sg;
    snprintf(r, sizeof r, "%s", rel);
    strcpy(over, mods_dir); walk(over, mods_dir, r);
    strcpy(game, game_dir); walk(game, game_dir, r);
    int in_over = !stat(over, &so), in_game = !stat(game, &sg);
    if (in_over && !(S_ISDIR(so.st_mode) && in_game)) { strcpy(out, over); return; }
    if (in_game || !for_write) { strcpy(out, game); return; }
    for (char *c = over + m + 1; *c; c++) if (*c == '/') { *c = 0; mkdir(over, 0755); *c = '/'; }
    strcpy(out, over);
}
static void host_path(const char *win, char *out) { host_path_ex(win, out, 0); }
void loader_host_path(const char *win, char *out, int for_write) { host_path_ex(win, out, for_write); }
int loader_path_writable(const char *host) { return writable(host); }
/* Host path of a library or other file named by the game or a plugin, if it exists. */
int loader_find_file(const char *win_name, char *out, size_t size)
{
    char path[PATH_MAX * 2]; struct stat st;
    host_path(win_name, path);
    if (stat(path, &st) || !S_ISREG(st.st_mode)) {
        const char *file = win_name;                       /* a bare name is also looked for next to the game */
        for (const char *p = win_name; *p; p++) if (*p == '\\' || *p == '/') file = p + 1;
        char rooted[PATH_MAX]; snprintf(rooted, sizeof rooted, VROOT "\\%s", file);
        host_path(rooted, path);
        if (stat(path, &st) || !S_ISREG(st.st_mode)) return 0;
    }
    snprintf(out, size, "%s", path);
    return 1;
}

/* ---- handles ---------------------------------------------------------- */
static struct handle handles[1024];
static pthread_mutex_t handle_lock = PTHREAD_MUTEX_INITIALIZER;

uint32_t new_handle(int type, int fd, void *obj)
{
    uint32_t r = INVALID;
    pthread_mutex_lock(&handle_lock);
    for (int i = 1; i < 1024; i++)
        if (handles[i].type == H_FREE) { handles[i].type = type; handles[i].fd = fd; handles[i].obj = obj; r = 0x100 + i * 4; break; }
    pthread_mutex_unlock(&handle_lock);
    return r;
}
struct handle *get_handle(uint32_t h, int type)
{
    uint32_t i = (h - 0x100) / 4;
    return (h >= 0x104 && i < 1024 && handles[i].type == type) ? &handles[i] : NULL;
}

/* ---- process and module information ----------------------------------- */
FN(k_GetVersionExA) { uint32_t *v = P(a[0]); v[1] = 5; v[2] = 1; v[3] = 2600; v[4] = 2;
                      strcpy((char *)&v[5], "Service Pack 2"); return 1; }
FN(k_GetCommandLineA) { static char *s; if (!s) s = lstrdup(loader_cmdline()); return G(s); }
FN(k_GetStartupInfoA) { memset(P(a[0]), 0, 68); *(uint32_t *)P(a[0]) = 68; return 0; }
/* Libraries we provide ourselves get a token handle; their functions come from the import table. */
/* dpnhpast is only probed for presence by the game's DirectX version check */
static const char *const modules[] = { "ddraw", "dinput", "dinput8", "d3d8", "d3d9", "dsound", "dpnhpast", "steam_api", "user32", "kernel32",
                                       "kernelbase", "advapi32", "shell32", "gdi32", "ole32", "winmm", "version", "shlwapi", "comctl32", "psapi", "ntdll", "xinput1_3", "bass" };
#define STEAM_MOD 7
#define NMOD (int)(sizeof modules / sizeof *modules)
static uint32_t module_handle(const char *name, int loadable)
{
    const char *leaf = strrchr(name, '\\'); if (!leaf) leaf = strrchr(name, '/');
    /* CLEO 5 asks for its sound library by whole path; the real one cannot play here, so the silent stand-in answers */
    char base[64]; snprintf(base, sizeof base, "%s", leaf && !strcasecmp(leaf + 1, "bass.dll") ? leaf + 1 : name);
    char *dot = strrchr(base, '.'); if (dot && !strcasecmp(dot, ".dll")) *dot = 0;
    /* steam_api.dll is asked for by its whole path in a plugin's folder; it exists only when the Linux Steam library does */
    if (leaf && !strcasecmp(leaf + 1, "steam_api.dll")) {
        if (!steam_bridge_available(name)) return 0;
        steam_bridge_handle(0x7f000000u + (STEAM_MOD << 16));
        return 0x7f000000u + (STEAM_MOD << 16);
    }
    for (int i = 0; i < NMOD; i++)
        if (!strcasecmp(base, modules[i])) {
            /* The silent sound stand-in is given to whoever loads bass.dll, but not shown to those who only look
             * whether it is there: a sound mod that finds it tries to route real BASS channels through it and waits forever. */
            if (!loadable && !strcmp(modules[i], "bass")) return 0;
            if (i == STEAM_MOD) { if (!steam_bridge_available(NULL)) return 0; steam_bridge_handle(0x7f000000u + (i << 16)); }
            return 0x7f000000u + (i << 16);
        }
    return 0;
}
FN(k_GetModuleHandleA)
{
    if (!a[0]) return image_base;
    uint32_t h = module_handle(P(a[0]), 0);
    if (h >= 0x7f080000u) return h;
    if ((h = module_find(P(a[0])))) return h;
    char base[64]; snprintf(base, sizeof base, "%s", (char *)P(a[0]));
    return !strcasecmp(base, "gta_sa.exe") || !strcasecmp(base, "gta_sa") ? image_base : 0;
}
FN(k_GetModuleFileNameA)
{
    const char *name = module_is_loaded(a[0]) ? module_file_name(a[0]) : guest_exe_name;
    snprintf(P(a[1]), a[2], VROOT "\\%s", name);
    return strlen(P(a[1]));
}
FN(k_LoadLibraryA)
{
    uint32_t h = module_handle(P(a[0]), 1);
    const char *how = "provided by the loader";
    const char *nm = P(a[0]); size_t nl = strlen(nm);
    int steam = nl >= 13 && !strcasecmp(nm + nl - 13, "steam_api.dll");   /* the Windows Steam library cannot work here: never load it */
    if (!h && !steam && (h = module_load(P(a[0])))) how = "loaded from disk";
    if (trace || (h && strcmp(how, "provided by the loader")) || (!h && strncasecmp(nm, "api-ms-win-", 11) && strncasecmp(nm, "ext-ms-", 7)))      /* the api-ms-win-* names are probed by every C runtime and never exist here */
        LOG("LoadLibraryA(\"%s\") -> %s", (char *)P(a[0]), h ? how : "not available");
    if (!h) set_err(126);
    return h;
}
FN(k_GetProcAddress) {
    uint32_t i = (a[0] - 0x7f000000u) >> 16, r = 0; char dll[80], ord[16];
    const char *name = a[1] > 0xffff ? (char *)P(a[1]) : (snprintf(ord, sizeof ord, "#%u", a[1]), ord);
    if (module_is_loaded(a[0])) r = module_export(a[0], name);
    else if (i < (uint32_t)NMOD) {
        snprintf(dll, sizeof dll, "%s.dll", modules[i]); r = import_stub_for(dll, name);
        if (!r && (!strcmp(modules[i], "kernelbase") || !strcmp(modules[i], "psapi") || !strcmp(modules[i], "ntdll"))) r = import_stub_for("kernel32.dll", name);   /* the same functions under another library's name */
    }
    if (!r || trace) LOG("GetProcAddress(%#x, \"%s\") -> %#x", a[0], name, r);
    if (!r) set_err(127);
    return r; }
FN(k_FreeLibrary) { return 1; }
FN(k_GetCurrentProcess) { return 0xffffffff; }
FN(k_GetCurrentProcessId) { return getpid(); }
FN(k_GetCurrentThread) { return 0xfffffffe; }
FN(k_GetCurrentThreadId) { return teb()[9]; }
FN(k_GetLastError) { return teb()[13]; }
FN(k_SetLastError) { set_err(a[0]); return 0; }
FN(k_ExitProcess) { LOG("ExitProcess(%u)", a[0]); if (getenv("SA_EXIT_TRACE")) dump_recent_calls(); _exit(a[0]); }   /* no host destructors: other threads may still be in game code */
FN(k_TerminateProcess) { if (sync_process_stop(a[0])) return 1; LOG("TerminateProcess(%#x, %u)", a[0], a[1]); exit(a[1]); }
FN(k_FatalAppExitA) { LOG("FatalAppExit: %s", (char *)P(a[1])); exit(3); }
/* Plugins' debug messages. One that repeats (compared without its digits, as times and numbers change) is shown
 * three times, then only at its 100th, 1000th, 10000th... repeat, so that a script retrying every frame cannot bury the log. */
FN(k_OutputDebugStringA)
{
    static struct { uint32_t hash, n; } seen[64]; static unsigned next;
    const char *m = P(a[0]); uint32_t h = 2166136261u; int ink = 0;
    for (const char *q = m; *q; q++) { if (*q > ' ') ink = 1; if (*q < '0' || *q > '9') h = (h ^ (uint8_t)*q) * 16777619u; }
    if (!ink) return 0;
    int k; for (k = 0; k < 64 && seen[k].hash != h; k++) ;
    if (k == 64) { k = next++ % 64; seen[k].hash = h; seen[k].n = 0; }
    uint32_t n = ++seen[k].n, p10 = 100; while (p10 < n && p10 < 1000000000u) p10 *= 10;
    if (n <= 3) LOG("debug: %s", m);
    else if (n == p10) LOG("debug: %s  (a message of this kind has now come %u times; most are not shown)", m, n);
    return 0;
}
FN(k_OutputDebugStringW) { uint8_t b[1024]; const uint16_t *w = P(a[0]); int n = 0; while (w[n]) n++; n = loader_wide_to_utf8(w, n, b, sizeof b - 1); b[n < 0 ? 0 : n] = 0; LOG("debug: %s", (char *)b); return 0; }
/* Debug builds of plugins check the heap as they go: ours has no Windows bookkeeping to check. */
FN(k_HeapValidate) { return 1; }
FN(k_HeapQueryInformation) { if (a[1] == 0 && a[2] && a[3] >= 4) { *(uint32_t *)P(a[2]) = 0; if (a[4]) *(uint32_t *)P(a[4]) = 4; return 1; } set_err(87); return 0; }
FN(k_SetUnhandledExceptionFilter) { return 0; }   /* replaced by the one in compat.c */
FN(k_SetErrorMode) { return 0; }
FN(k_SetHandleCount) { return a[0]; }
FN(k_GetStdHandle) { return 0; }
FN(k_GetFileType) { return get_handle(a[0], H_FILE) ? 1 : 0; }
FN(k_SetConsoleCtrlHandler) { return 1; }
FN(k_IsProcessorFeaturePresent) { return a[0] == 3 || a[0] == 6 || a[0] == 10; }
FN(k_GetSystemInfo) { uint32_t *s = P(a[0]); memset(s, 0, 36); s[1] = 4096; s[2] = 0x10000; s[3] = 0x7ffeffff;
                      s[4] = 1; s[5] = 1; s[6] = 586; s[7] = 0x10000; ((uint16_t *)s)[16] = 6; return 0; }
FN(k_GlobalMemoryStatus) { uint32_t *m = P(a[0]); m[0] = 32; m[1] = 25; m[2] = m[4] = m[6] = 0x7fffffff;
                           m[3] = m[5] = m[7] = 0x60000000; return 0; }
FN(k_GetSystemDirectoryA) { snprintf(P(a[0]), a[1], "C:\\WINDOWS\\system32"); return 19; }
FN(k_GetEnvironmentStringsW) { return G(lalloc(8, 1)); }
FN(k_GetEnvironmentStrings) { return G(lalloc(4, 1)); }
FN(k_FreeEnvironmentStrings) { lfree(P(a[0])); return 1; }
FN(k_SetEnvironmentVariableA) { return 1; }
FN(k_IsBadPtr) { return a[0] < 0x10000; }
FN(k_UnhandledExceptionFilter) { LOG("UnhandledExceptionFilter called"); return 0; }

/* ---- locale ----------------------------------------------------------- */
FN(k_GetACP) { return 1252; }
FN(k_GetOEMCP) { return 437; }
FN(k_IsValidCodePage) { return a[0] == 1252 || a[0] == 437; }
FN(k_GetCPInfo) { uint8_t *c = P(a[1]); memset(c, 0, 20); *(uint32_t *)c = 1; c[4] = '?'; return 1; }
FN(k_GetLCID) { return 0x409; }
FN(k_IsValidLocale) { return 1; }
FN(k_GetLocaleInfoA) {                       /* enough for the C runtime's "C"/English setup */
    const char *v = a[1] == 0x1004 ? "1252" : a[1] == 0x1001 ? "English" : a[1] == 0x1002 ? "United States" : "";
    if (a[3]) snprintf(P(a[2]), a[3], "%s", v);
    return strlen(v) + 1;
}
static uint16_t ctype1(unsigned c)
{
    uint16_t t = 0;
    if (c > 255) return 0;
    if (isupper(c)) t |= 1;
    if (islower(c)) t |= 2;
    if (isdigit(c)) t |= 4;
    if (isspace(c)) t |= 8;
    if (ispunct(c)) t |= 0x10;
    if (iscntrl(c)) t |= 0x20;
    if (c == ' ' || c == '\t') t |= 0x40;
    if (isxdigit(c)) t |= 0x80;
    if (isalpha(c)) t |= 0x100;
    return t;
}
FN(k_GetStringTypeW) { uint16_t *s = P(a[1]), *o = P(a[3]); int n = (int)a[2] < 0 ? (int)wlen(s) + 1 : (int)a[2];
                       for (int i = 0; i < n; i++) o[i] = a[0] == 1 ? ctype1(s[i]) : 0; return 1; }
FN(k_GetStringTypeA) { uint8_t *s = P(a[2]); uint16_t *o = P(a[4]); int n = (int)a[3] < 0 ? (int)strlen((char *)s) + 1 : (int)a[3];
                       for (int i = 0; i < n; i++) o[i] = a[1] == 1 ? ctype1(s[i]) : 0; return 1; }
static unsigned mapch(uint32_t flags, unsigned c)
{
    if (c > 127) return c;
    return (flags & 0x100) ? (unsigned)tolower(c) : (flags & 0x200) ? (unsigned)toupper(c) : c;
}
FN(k_LCMapStringW) { uint16_t *s = P(a[2]), *d = P(a[4]); int n = (int)a[3] < 0 ? (int)wlen(s) + 1 : (int)a[3];
                     if (!a[5]) return n;
                     if ((int)a[5] < n) return 0;
                     for (int i = 0; i < n; i++) d[i] = mapch(a[1], s[i]);
                     return n; }
FN(k_LCMapStringA) { uint8_t *s = P(a[2]), *d = P(a[4]); int n = (int)a[3] < 0 ? (int)strlen((char *)s) + 1 : (int)a[3];
                     if (!a[5]) return n;
                     if ((int)a[5] < n) return 0;
                     for (int i = 0; i < n; i++) d[i] = mapch(a[1], s[i]);
                     return n; }
/* UTF-8 (code page 65001) is converted properly; every other code page is treated as Latin-1. */
int loader_utf8_to_wide(const uint8_t *s, int n, uint16_t *d, int cap)
{
    int o = 0;
    for (int i = 0; i < n;) {
        uint32_t c = s[i++]; int more = c >= 0xf0 ? 3 : c >= 0xe0 ? 2 : c >= 0xc0 ? 1 : 0;
        if (more) c &= 0x3f >> more;
        for (; more && i < n && (s[i] & 0xc0) == 0x80; more--) c = c << 6 | (s[i++] & 0x3f);
        if (more) c = 0xfffd;
        if (c >= 0x10000) { c -= 0x10000; if (d) { if (o + 2 > cap) return 0; d[o] = (uint16_t)(0xd800 | c >> 10); d[o + 1] = (uint16_t)(0xdc00 | (c & 0x3ff)); } o += 2; }
        else { if (d) { if (o + 1 > cap) return 0; d[o] = (uint16_t)c; } o++; }
    }
    return o;
}
int loader_wide_to_utf8(const uint16_t *s, int n, uint8_t *d, int cap)
{
    int o = 0;
    for (int i = 0; i < n; i++) {
        uint32_t c = s[i]; uint8_t b[4]; int len;
        if (c >= 0xd800 && c < 0xdc00 && i + 1 < n && s[i + 1] >= 0xdc00 && s[i + 1] < 0xe000) c = 0x10000 + ((c - 0xd800) << 10) + (s[++i] - 0xdc00);
        if (c < 0x80) { b[0] = (uint8_t)c; len = 1; }
        else if (c < 0x800) { b[0] = (uint8_t)(0xc0 | c >> 6); b[1] = (uint8_t)(0x80 | (c & 0x3f)); len = 2; }
        else if (c < 0x10000) { b[0] = (uint8_t)(0xe0 | c >> 12); b[1] = (uint8_t)(0x80 | (c >> 6 & 0x3f)); b[2] = (uint8_t)(0x80 | (c & 0x3f)); len = 3; }
        else { b[0] = (uint8_t)(0xf0 | c >> 18); b[1] = (uint8_t)(0x80 | (c >> 12 & 0x3f)); b[2] = (uint8_t)(0x80 | (c >> 6 & 0x3f)); b[3] = (uint8_t)(0x80 | (c & 0x3f)); len = 4; }
        if (d) { if (o + len > cap) return 0; memcpy(d + o, b, (size_t)len); }
        o += len;
    }
    return o;
}
FN(k_MultiByteToWideChar) { uint8_t *s = P(a[2]); uint16_t *d = P(a[4]); int n = (int)a[3] < 0 ? (int)strlen((char *)s) + 1 : (int)a[3];
                            if (a[0] == 65001) { int r = loader_utf8_to_wide(s, n, a[5] ? d : NULL, (int)a[5]); if (!r && n) set_err(122); return (uint32_t)r; }
                            if (!a[5]) return n;
                            if ((int)a[5] < n) n = a[5];
                            for (int i = 0; i < n; i++) d[i] = s[i];
                            return n; }
FN(k_WideCharToMultiByte) { uint16_t *s = P(a[2]); uint8_t *d = P(a[4]); int n = (int)a[3] < 0 ? (int)wlen(s) + 1 : (int)a[3];
                            if (a[0] == 65001) { int r = loader_wide_to_utf8(s, n, a[5] ? d : NULL, (int)a[5]); if (!r && n) set_err(122); return (uint32_t)r; }
                            if (!a[5]) return n;
                            if ((int)a[5] < n) n = a[5];
                            for (int i = 0; i < n; i++) d[i] = s[i] < 256 ? s[i] : '?';
                            return n; }
FN(k_CompareStringA) { const char *x = P(a[2]), *y = P(a[4]); int nx = (int)a[3] < 0 ? (int)strlen(x) : (int)a[3], ny = (int)a[5] < 0 ? (int)strlen(y) : (int)a[5];
                       int n = nx < ny ? nx : ny, r = (a[1] & 1) ? strncasecmp(x, y, n) : strncmp(x, y, n);
                       if (!r) r = nx - ny;
                       return r < 0 ? 1 : r > 0 ? 3 : 2; }
FN(k_lstrlenA) { return a[0] ? strlen(P(a[0])) : 0; }
FN(k_lstrcpyA) { strcpy(P(a[0]), P(a[1])); return a[0]; }
FN(k_lstrcatA) { strcat(P(a[0]), P(a[1])); return a[0]; }
FN(k_lstrcmpiA) { return (uint32_t)strcasecmp(P(a[0]), P(a[1])); }

/* ---- memory ----------------------------------------------------------- */
FN(k_HeapCreate) { return 0x00a50000; }      /* one shared heap; the value is only a token */
FN(k_HeapDestroy) { return 1; }
FN(k_HeapAlloc) { return G(lalloc(a[2] ? a[2] : 1, a[1] & 8)); }
FN(k_HeapReAlloc) { if (a[1] & 0x10) return lsize(P(a[2])) >= a[3] ? a[2] : 0;
                    return G(lrealloc(P(a[2]), a[3] ? a[3] : 1, a[1] & 8)); }
FN(k_HeapFree) { lfree(P(a[2])); return 1; }
FN(k_HeapSize) { return lsize(P(a[2])); }
FN(k_LocalAlloc) { return G(lalloc(a[1] ? a[1] : 1, a[0] & 0x40)); }
FN(k_LocalFree) { lfree(P(a[0])); return 0; }
struct vregion { uint32_t base, size; };
static struct vregion vregions[256];
FN(k_VirtualAlloc) {
    for (int i = 0; i < 256; i++)             /* commit inside an existing reservation */
        if (a[0] && a[0] >= vregions[i].base && a[0] - vregions[i].base < vregions[i].size) return a[0] & ~0xfffu;
    void *p = low_map(a[1], a[0] & ~0xffffu);
    if (!p) return 0;
    for (int i = 0; i < 256; i++)
        if (!vregions[i].size) { vregions[i].base = G(p); vregions[i].size = (a[1] + 4095) & ~4095u; break; }
    return G(p);
}
FN(k_VirtualFree) {
    if (!(a[2] & 0x8000)) return 1;           /* decommit: keep the pages */
    for (int i = 0; i < 256; i++)
        if (vregions[i].size && vregions[i].base == a[0]) { low_unmap(P(a[0]), vregions[i].size); vregions[i].size = 0; return 1; }
    return 0;
}
FN(k_VirtualProtect) { if (a[3]) *(uint32_t *)P(a[3]) = 0x40; return 1; }   /* everything is mapped RWX */
FN(k_VirtualQuery) { uint32_t *m = P(a[1]); memset(m, 0, 28); m[0] = m[1] = a[0] & ~0xfffu; m[2] = 0x40; m[3] = 4096;
                     m[4] = 0x1000; m[5] = 0x40; m[6] = 0x20000; return 28; }

/* ---- thread-local storage, interlocked, critical sections ------------- */
#define tls_slots (teb() + 0xe10 / 4)       /* in the thread block, where Windows keeps them: 32-bit code reads them directly (main.c) */
static uint64_t tls_used = 1;
FN(k_TlsAlloc) { for (int i = 1; i < 64; i++) if (!(tls_used >> i & 1)) { tls_used |= 1ull << i; tls_slots[i] = 0; return i; } return INVALID; }
FN(k_TlsFree) { tls_used &= ~(1ull << (a[0] & 63)); return 1; }
FN(k_TlsGetValue) { set_err(0); return a[0] < 64 ? tls_slots[a[0]] : 0; }
FN(k_TlsSetValue) { if (a[0] >= 64) return 0; tls_slots[a[0]] = a[1]; return 1; }
FN(k_InterlockedIncrement) { return __atomic_add_fetch((uint32_t *)P(a[0]), 1, __ATOMIC_SEQ_CST); }
FN(k_InterlockedDecrement) { return __atomic_sub_fetch((uint32_t *)P(a[0]), 1, __ATOMIC_SEQ_CST); }
FN(k_InterlockedExchange) { return __atomic_exchange_n((uint32_t *)P(a[0]), a[1], __ATOMIC_SEQ_CST); }
/* CRITICAL_SECTION: [2] recursion count, [3] owning thread id */
FN(k_InitializeCriticalSection) { memset(P(a[0]), 0, 24); return 0; }
FN(k_DeleteCriticalSection) { return 0; }
FN(k_EnterCriticalSection) {
    uint32_t *cs = P(a[0]), me = teb()[9], expect;
    if (cs[3] == me) { cs[2]++; return 0; }
    static int trace = -1; if (trace < 0) trace = getenv("SA_LOCK_TRACE") != NULL;     /* debugging: who holds a lock someone waits long for */
    unsigned spins = 0;
    while (expect = 0, !__atomic_compare_exchange_n(&cs[3], &expect, me, 0, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST)) {
        sched_yield();
        if (trace && ++spins == 20000000) LOG("lock %#x: thread %u (from %#x) is waiting for thread %u, which took it from %#x", a[0], me, a[-1], cs[3], cs[4]);
    }
    cs[2] = 1;
    if (trace) cs[4] = a[-1];
    return 0;
}
FN(k_LeaveCriticalSection) { uint32_t *cs = P(a[0]); if (cs[3] == teb()[9] && !--cs[2]) __atomic_store_n(&cs[3], 0, __ATOMIC_SEQ_CST); return 0; }

/* ---- time ------------------------------------------------------------- */
static uint64_t now_ns(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec * 1000000000ull + t.tv_nsec; }
FN(k_GetTickCount) { return (uint32_t)(now_ns() / 1000000); }
FN(k_QueryPerformanceCounter) { *(uint64_t *)P(a[0]) = now_ns() / 100; return 1; }
FN(k_QueryPerformanceFrequency) { *(uint64_t *)P(a[0]) = 10000000; return 1; }
FN(k_Sleep) { struct timespec t = { a[0] / 1000, (a[0] % 1000) * 1000000l }; if (a[0]) nanosleep(&t, NULL); else sched_yield(); return 0; }
FN(k_GetSystemTimeAsFileTime) { struct timespec t; clock_gettime(CLOCK_REALTIME, &t);
                                *(uint64_t *)P(a[0]) = (t.tv_sec + 11644473600ull) * 10000000ull + t.tv_nsec / 100; return 0; }
FN(k_GetLocalTime) { struct timespec t; clock_gettime(CLOCK_REALTIME, &t); struct tm tm; localtime_r(&t.tv_sec, &tm);
                     uint16_t *s = P(a[0]); s[0] = tm.tm_year + 1900; s[1] = tm.tm_mon + 1; s[2] = tm.tm_wday; s[3] = tm.tm_mday;
                     s[4] = tm.tm_hour; s[5] = tm.tm_min; s[6] = tm.tm_sec; s[7] = t.tv_nsec / 1000000; return 0; }
FN(k_GetTimeZoneInformation) { memset(P(a[0]), 0, 172); return 0; }
FN(w_timePeriod) { return 0; }
FN(w_timeGetDevCaps) { uint32_t *c = P(a[0]); c[0] = 1; c[1] = 1000000; return 0; }

/* ---- files ------------------------------------------------------------ */
/* Discord's local pipe: a program shows its status in Discord by talking to \\.\pipe\discord-ipc-N. On Linux
 * Discord listens on a socket of the same name in the user's runtime folder (in a subfolder for Flatpak and Snap). */
static int discord_connect(const char *win)
{
    static const char *const sub[] = { "", "app/com.discordapp.Discord/", "snap.discord/", "app/dev.vencord.Vesktop/", ".flatpak/dev.vencord.Vesktop/xdg-run/" };
    const char *run = getenv("XDG_RUNTIME_DIR"), *leaf = strrchr(win, '\\') + 1;
    static int said;
    for (size_t i = 0; run && i < sizeof sub / sizeof *sub; i++) {
        struct sockaddr_un sa = { .sun_family = AF_UNIX };
        if (snprintf(sa.sun_path, sizeof sa.sun_path, "%s/%s%s", run, sub[i], leaf) >= (int)sizeof sa.sun_path) continue;
        int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
        if (fd < 0) break;
        if (!connect(fd, (struct sockaddr *)&sa, sizeof sa)) { LOG("Discord: a plugin's status display is connected to %s", sa.sun_path); said = 0; return fd; }
        close(fd);
    }
    if (!said++) LOG("Discord: not running, so a plugin's status display stays off");
    return -1;
}
/* A status line of the user's own, for chosen hours of the day. Read from the file discord-status in the loader's
 * settings folder (~/.config/gta_sa-linux), which does not exist unless the user makes it:
 *     text = what to show in place of the plugin's first status line
 *     from = 18:00        to = 06:00        (local to utc_offset; from after to runs past midnight; leave both out for always)
 *     utc_offset = +8     (hours; left out: the computer's own time zone)
 * Without the file, or outside the hours, what the plugin sends goes to Discord unchanged. */
#define DISCORD_HANDLE ((void *)1)
static int discord_override(char *text, size_t size)
{
    char path[PATH_MAX], line[512];
    snprintf(path, sizeof path, "%s/discord-status", loader_conf_dir());
    FILE *f = fopen(path, "r");
    if (!f) return 0;
    int from = -1, to = -1, have_off = 0; double off = 0; *text = 0;
    while (fgets(line, sizeof line, f)) {
        char *k = line + strspn(line, " \t"), *eq = strchr(k, '='); int h, m = 0;
        if (*k == '#' || *k == ';' || !eq) continue;
        char *v = eq + 1 + strspn(eq + 1, " \t"); v[strcspn(v, "\r\n")] = 0;
        for (char *e = v + strlen(v); e > v && (e[-1] == ' ' || e[-1] == '\t'); ) *--e = 0;
        if (!strncasecmp(k, "text", 4)) snprintf(text, size, "%s", v);
        else if (!strncasecmp(k, "from", 4) && sscanf(v, "%d:%d", &h, &m) >= 1) from = h * 60 + m;
        else if (!strncasecmp(k, "to", 2) && sscanf(v, "%d:%d", &h, &m) >= 1) to = h * 60 + m;
        else if (!strncasecmp(k, "utc_offset", 10)) { off = atof(v); have_off = 1; }
    }
    fclose(f);
    if (!*text) return 0;
    if (from < 0 || to < 0 || from == to) return 1;
    time_t now = time(NULL); struct tm tm; int t;
    if (have_off) { now += (time_t)(off * 3600); gmtime_r(&now, &tm); } else localtime_r(&now, &tm);
    t = tm.tm_hour * 60 + tm.tm_min;
    return from < to ? (t >= from && t < to) : (t >= from || t < to);
}
/* One frame from a plugin to Discord: 4 bytes of kind, 4 of length, then JSON. In a SET_ACTIVITY frame the value of
 * "details" is exchanged for the user's text when one applies. Returns 1 when it wrote the frame itself. */
static int discord_write(int fd, const uint8_t *buf, uint32_t len)
{
    char text[200], esc[420]; uint32_t op, jl;
    if (len < 8 || len > 60000) return 0;
    memcpy(&op, buf, 4); memcpy(&jl, buf + 4, 4);
    if (op != 1 || jl != len - 8 || !memmem(buf + 8, jl, "SET_ACTIVITY", 12)) return 0;
    const char *key = "\"details\":\""; const uint8_t *d = memmem(buf + 8, jl, key, strlen(key));
    if (!d || !discord_override(text, sizeof text)) return 0;
    const uint8_t *v = d + strlen(key), *e = v, *end = buf + len;
    while (e < end && *e != '"') e += (*e == '\\' && e + 1 < end) ? 2 : 1;
    if (e >= end) return 0;
    size_t n = 0;
    for (const char *c = text; *c && n < sizeof esc - 8; c++) {
        if (*c == '"' || *c == '\\') { esc[n++] = '\\'; esc[n++] = *c; }
        else if ((unsigned char)*c < 0x20) n += snprintf(esc + n, 8, "\\u%04x", *c);
        else esc[n++] = *c;
    }
    uint8_t out[61000]; uint32_t nl = (uint32_t)((v - buf - 8) + n + (end - e));
    memcpy(out, &op, 4); memcpy(out + 4, &nl, 4);
    memcpy(out + 8, buf + 8, v - buf - 8); memcpy(out + (v - buf), esc, n); memcpy(out + (v - buf) + n, e, end - e);
    static int said; if (!said++) LOG("Discord: the status line is the one from your discord-status file for now");
    return send(fd, out, 8 + nl, MSG_NOSIGNAL) == (ssize_t)(8 + nl);
}
FN(k_PeekNamedPipe)                          /* how much can be read without waiting; fails once the other side is gone */
{
    struct handle *h = get_handle(a[0], H_FILE); int avail = 0;
    if (!h) { set_err(6); return 0; }
    struct pollfd p = { .fd = h->fd, .events = POLLIN };
    if (poll(&p, 1, 0) < 0 || ioctl(h->fd, FIONREAD, &avail) < 0 || ((p.revents & (POLLHUP | POLLERR)) && !avail)) { set_err(109); return 0; }
    if (a[1] && a[2] && avail) { ssize_t n = recv(h->fd, P(a[1]), a[2] < (uint32_t)avail ? a[2] : (uint32_t)avail, MSG_PEEK); if (a[3]) *(uint32_t *)P(a[3]) = n > 0 ? n : 0; }
    else if (a[3]) *(uint32_t *)P(a[3]) = 0;
    if (a[4]) *(uint32_t *)P(a[4]) = avail;
    if (a[5]) *(uint32_t *)P(a[5]) = 0;
    return 1;
}
static __thread uint32_t file_caller;       /* who called CreateFileW, which passes the work on to CreateFileA */
FN(k_CreateFileA) {
    char path[PATH_MAX * 2];
    if (!strncasecmp(P(a[0]), "\\\\.\\pipe\\discord-ipc-", 21)) {
        int fd = discord_connect(P(a[0]));
        if (fd < 0) { set_err(2); return INVALID; }
        return new_handle(H_FILE, fd, DISCORD_HANDLE);
    }
    host_path_ex(P(a[0]), path, (a[1] & 0x40000000u) != 0);
    int wr = (a[1] & 0x40000000u) != 0, fl = wr ? ((a[1] & 0x80000000u) ? O_RDWR : O_WRONLY) : O_RDONLY;
    if (wr && !writable(path)) {
        LOG("CreateFileA(\"%s\") for writing refused: outside the user files and mods folders", (char *)P(a[0]));
        set_err(5); return INVALID;
    }
    if (wr) switch (a[4]) {                   /* creation disposition */
        case 1: fl |= O_CREAT | O_EXCL; break; case 2: fl |= O_CREAT | O_TRUNC; break;
        case 4: fl |= O_CREAT; break; case 5: fl |= O_TRUNC; break;
    }
    int fd = open(path, fl | O_CLOEXEC, 0644);
    /* A plugin that asks for "resources/x" means the folder it lies in, when there is no such file in the game folder.
     * (Mod Loader arranges the same for plugins in its folders by patching their imports, which does not catch every call.) */
    if (fd < 0 && !wr && errno == ENOENT) {
        const char *name = P(a[0]), *rel = module_rel_at(file_caller ? file_caller : a[-1]), *cut = rel ? strrchr(rel, '\\') : NULL;
        if (cut && *name && name[0] != '\\' && name[0] != '/' && name[1] != ':' && strncmp(name, "..", 2)) {
            char win[PATH_MAX]; snprintf(win, sizeof win, VROOT "\\%.*s\\%s", (int)(cut - rel), rel, name);
            host_path_ex(win, path, 0);
            fd = open(path, fl | O_CLOEXEC, 0644);
            if (fd < 0) errno = ENOENT;
        }
    }
    if (trace || (fd < 0 && wr)) LOG("CreateFileA(\"%s\") -> %s", (char *)P(a[0]), fd < 0 ? strerror(errno) : path);
    if (fd < 0) { set_err(errno == EEXIST ? 80 : 2); return INVALID; }
    return new_handle(H_FILE, fd, NULL);
}
FN(k_WriteFile) {
    struct handle *h = get_handle(a[0], H_FILE);
    if (!h) {                                 /* console output of the C runtime */
        if (a[3]) *(uint32_t *)P(a[3]) = a[2];
        return 1;
    }
    if (h->obj == DISCORD_HANDLE && discord_write(h->fd, P(a[1]), a[2])) { if (a[3]) *(uint32_t *)P(a[3]) = a[2]; return 1; }
    ssize_t n = h->obj == DISCORD_HANDLE ? send(h->fd, P(a[1]), a[2], MSG_NOSIGNAL) : write(h->fd, P(a[1]), a[2]);
    if (n < 0) { set_err(h->obj == DISCORD_HANDLE ? 109 : 5); return 0; }
    if (a[3]) *(uint32_t *)P(a[3]) = n;
    return 1;
}
FN(k_SetEndOfFile) { struct handle *h = get_handle(a[0], H_FILE); return h && !ftruncate(h->fd, lseek(h->fd, 0, SEEK_CUR)); }
FN(k_FlushFileBuffers) { return 1; }
/* The Windows name of a host path: the reverse of host_path_ex, for paths inside the folders the game can see. */
static int win_path_of(const char *host, char *out, size_t size)
{
    init_dirs();
    static char real_mods[PATH_MAX], real_game[PATH_MAX], real_user[PATH_MAX], real_saves[PATH_MAX];
    if (!*real_game) { if (!realpath(mods_dir, real_mods)) strcpy(real_mods, mods_dir); if (!realpath(game_dir, real_game)) strcpy(real_game, game_dir);
                       if (!realpath(user_dir, real_user)) strcpy(real_user, user_dir); if (!realpath(loader_saves_dir(), real_saves)) strcpy(real_saves, loader_saves_dir()); }
    const struct { const char *host, *win; } roots[] = { { real_mods, VROOT }, { real_game, VROOT }, { real_saves, VUSER "\\GTA San Andreas User Files" }, { real_user, VUSER },
                                                        { mods_dir, VROOT }, { game_dir, VROOT }, { user_dir, VUSER } };
    for (size_t i = 0; i < sizeof roots / sizeof roots[0]; i++) {
        size_t n = strlen(roots[i].host);
        if (n && !strncmp(host, roots[i].host, n) && (!host[n] || host[n] == '/')) {
            snprintf(out, size, "%s%s", roots[i].win, host + n);
            for (char *c = out; *c; c++) if (*c == '/') *c = '\\';
            return 1;
        }
    }
    return 0;
}
/* GetFinalPathNameByHandleW(file, buffer, size in characters, flags): the full name of an open file. Flag 4 asks
 * for the name without the drive; otherwise it starts with \\?\ as documented. */
FN(k_GetFinalPathNameByHandleW)
{
    struct handle *h = get_handle(a[0], H_FILE); char link[64], host[PATH_MAX], win[PATH_MAX + 16], full[PATH_MAX + 32]; ssize_t n;
    if (!h || h->fd < 0) { set_err(6); return 0; }
    snprintf(link, sizeof link, "/proc/self/fd/%d", h->fd);
    if ((n = readlink(link, host, sizeof host - 1)) <= 0) { set_err(6); return 0; }
    host[n] = 0;
    if (!win_path_of(host, win, sizeof win)) { set_err(2); return 0; }
    if ((a[3] & 7) == 4) snprintf(full, sizeof full, "%s", win + 2); else snprintf(full, sizeof full, "\\\\?\\%s", win);
    size_t len = strlen(full);
    if (a[2] < len + 1 || !a[1]) return (uint32_t)len + 1;       /* too small: the size that is needed */
    uint16_t *o = P(a[1]); for (size_t i = 0; i <= len; i++) o[i] = (uint8_t)full[i];
    return (uint32_t)len;
}
FN(k_CreateFileW) { const uint16_t *w = P(a[0]); size_t n = 0; while (w[n]) n++;
                    char *name = lalloc(n + 1, 0); for (size_t k = 0; k <= n; k++) name[k] = w[k] < 0x80 ? (char)w[k] : '?';
                    uint32_t args[7]; memcpy(args, a, sizeof args); args[0] = G(name);
                    file_caller = a[-1]; uint64_t r = k_CreateFileA(args); file_caller = 0; lfree(name); return r; }
FN(k_DeleteFileA) { char path[PATH_MAX * 2]; host_path(P(a[0]), path);
                    if (!writable(path) || unlink(path)) { set_err(writable(path) ? 2 : 5); return 0; }
                    return 1; }
FN(k_CreateDirectoryA) { char path[PATH_MAX * 2]; host_path_ex(P(a[0]), path, 1);
                         if (!writable(path)) { set_err(5); return 0; }
                         if (mkdir(path, 0755)) { set_err(errno == EEXIST ? 183 : 3); return 0; }
                         return 1; }

/* FindFirstFile / FindNextFile: a directory scan with a case-insensitive wildcard */
struct finder { DIR *dir; char dirpath[PATH_MAX * 2], pattern[NAME_MAX + 1]; };
static int find_next(struct finder *f, uint32_t out)
{
    struct dirent *e;
    while ((e = readdir(f->dir))) {
        if (fnmatch(f->pattern, e->d_name, FNM_CASEFOLD)) continue;
        char full[PATH_MAX * 3]; struct stat st;
        snprintf(full, sizeof full, "%s/%s", f->dirpath, e->d_name);
        if (stat(full, &st)) continue;
        uint32_t *d = P(out);
        memset(d, 0, 320);
        d[0] = S_ISDIR(st.st_mode) ? 0x10 : 0x80;
        uint64_t ft = (st.st_mtime + 11644473600ull) * 10000000ull;
        memcpy(&d[1], &ft, 8); memcpy(&d[3], &ft, 8); memcpy(&d[5], &ft, 8);
        d[7] = (uint64_t)st.st_size >> 32; d[8] = (uint32_t)st.st_size;
        snprintf((char *)&d[11], 260, "%s", e->d_name);
        return 1;
    }
    return 0;
}
FN(k_FindFirstFileA) {
    struct finder *f = calloc(1, sizeof *f);
    char win[PATH_MAX]; snprintf(win, sizeof win, "%s", (char *)P(a[0]));
    char *sep = strrchr(win, '\\'); char *alt = strrchr(win, '/'); if (alt > sep) sep = alt;
    const char *pat = sep ? sep + 1 : win;
    snprintf(f->pattern, sizeof f->pattern, "%s", !strcmp(pat, "*.*") ? "*" : pat);
    if (sep) { *sep = 0; host_path(win, f->dirpath); } else host_path(".", f->dirpath);
    f->dir = opendir(f->dirpath);
    if (!f->dir || !find_next(f, a[1])) { if (f->dir) closedir(f->dir); free(f); set_err(2); return INVALID; }
    return new_handle(H_FIND, -1, f);
}
FN(k_FindNextFileA) { struct handle *h = get_handle(a[0], H_FIND);
                      if (!h || !find_next(h->obj, a[1])) { set_err(18); return 0; }
                      return 1; }
FN(k_FindClose) { struct handle *h = get_handle(a[0], H_FIND); if (!h) return 0;
                  struct finder *f = h->obj; closedir(f->dir); free(f); h->type = H_FREE; return 1; }
FN(k_CloseHandle) { struct handle *h = get_handle(a[0], H_FILE); if (h) { close(h->fd); h->type = H_FREE; }
                    else if ((h = get_handle(a[0], H_SYNC))) h->type = H_FREE;   /* the object itself may still be in use by a thread */
                    return 1; }
FN(k_GetDiskFreeSpaceA) { *(uint32_t *)P(a[1]) = 8; *(uint32_t *)P(a[2]) = 512; *(uint32_t *)P(a[3]) = 0x400000; *(uint32_t *)P(a[4]) = 0x800000; return 1; }
FN(k_GetDriveTypeA) { return 3; }
FN(k_GetLogicalDriveStringsA) { if (a[0] >= 5) memcpy(P(a[1]), "C:\\\0", 5); return 4; }
FN(k_GetOverlappedResult) { if (a[2]) *(uint32_t *)P(a[2]) = ((uint32_t *)P(a[1]))[1]; return 1; }
FN(k_ReadFile) {
    struct handle *h = get_handle(a[0], H_FILE);
    if (!h) {                                  /* a caller that retries this forever would hang without a word */
        static unsigned streak;
        if (__atomic_add_fetch(&streak, 1, __ATOMIC_RELAXED) == 2000)
            LOG("WARNING: the game or a plugin keeps reading from a file that is not open (handle %#x, asked from %#x). "
                "If the game now stands still, it is waiting for that read. An incomplete mod archive is the usual cause.", a[0], a[-1]);
        set_err(6); return 0;
    }
    uint32_t *ov = P(a[4]);
    ssize_t n = a[4] ? pread(h->fd, P(a[1]), a[2], ov[2] | (uint64_t)ov[3] << 32) : read(h->fd, P(a[1]), a[2]);
    if (n < 0) { set_err(30); return 0; }
    if (a[3]) *(uint32_t *)P(a[3]) = n;
    if (a[4]) { ov[0] = 0; ov[1] = n; }
    return 1;
}
FN(k_SetFilePointer) {
    struct handle *h = get_handle(a[0], H_FILE);
    if (!h) { set_err(6); return INVALID; }
    int64_t off = a[2] ? (int64_t)((uint64_t)*(uint32_t *)P(a[2]) << 32 | a[1]) : (int32_t)a[1];
    off_t r = lseek(h->fd, off, a[3] == 0 ? SEEK_SET : a[3] == 1 ? SEEK_CUR : SEEK_END);
    if (r < 0) { set_err(131); return INVALID; }
    if (a[2]) *(uint32_t *)P(a[2]) = r >> 32;
    return (uint32_t)r;
}
FN(k_GetFileSize) { struct handle *h = get_handle(a[0], H_FILE); struct stat st;
                    if (!h || fstat(h->fd, &st)) return INVALID;
                    if (a[1]) *(uint32_t *)P(a[1]) = st.st_size >> 32;
                    return (uint32_t)st.st_size; }
FN(k_GetFileAttributesA) { char path[PATH_MAX * 2]; struct stat st; host_path(P(a[0]), path);
                           if (stat(path, &st)) {
                               const char *n = P(a[0]); size_t len = strlen(n);     /* the Steam library a plugin looks for in its folder is ours */
                               if (len >= 13 && !strcasecmp(n + len - 13, "steam_api.dll") && steam_bridge_available(n)) return 0x80;
                               set_err(2); return INVALID; }
                           return S_ISDIR(st.st_mode) ? 0x10 : 0x80; }
FN(k_GetCurrentDirectoryA) {                 /* report the current directory as a Windows path */
    char buf[PATH_MAX]; init_dirs();
    int in_user = !strncmp(vcwd, user_dir, strlen(user_dir)), in_mods = !strncmp(vcwd, mods_dir, strlen(mods_dir));
    const char *base = in_user ? user_dir : in_mods ? mods_dir : game_dir;
    snprintf(buf, sizeof buf, "%s%s", in_user ? VUSER : VROOT, vcwd + strlen(base));
    for (char *c = buf; *c; c++) if (*c == '/') *c = '\\';
    snprintf(P(a[1]), a[0], "%s", buf);
    return strlen(buf);
}
FN(k_SetCurrentDirectoryA) { char path[PATH_MAX * 2]; struct stat st; host_path(P(a[0]), path);
                             if (stat(path, &st) || !S_ISDIR(st.st_mode)) { set_err(3); return 0; }
                             snprintf(vcwd, sizeof vcwd, "%s", path); return 1; }
FN(k_GetFullPathNameA) { const char *s = P(a[0]); char buf[1024];
                         if (s[0] && s[1] == ':') snprintf(buf, sizeof buf, "%s", s); else snprintf(buf, sizeof buf, VROOT "\\%s", s);
                         if (strlen(buf) + 1 > a[1]) return strlen(buf) + 1;
                         strcpy(P(a[2]), buf);
                         if (a[3]) { char *b = strrchr(P(a[2]), '\\'); *(uint32_t *)P(a[3]) = b ? G(b + 1) : a[2]; }
                         return strlen(buf); }

/* ---- registry: nothing is stored yet ---------------------------------- */
FN(r_NotFound) { return 2; }
FN(r_Close) { return 0; }
/* The game finds "My Documents" through the Shell Folders key; that is the one key answered. */
#define KEY_SHELL_FOLDERS 0x5001u
static uint32_t reg_open(const char *subkey, uint32_t out)
{
    if (subkey && strcasestr(subkey, "Shell Folders")) { *(uint32_t *)P(out) = KEY_SHELL_FOLDERS; return 0; }
    return 2;
}
FN(r_OpenKeyExA) { return reg_open(a[1] ? P(a[1]) : NULL, a[4]); }
FN(r_OpenKeyA) { return reg_open(a[1] ? P(a[1]) : NULL, a[2]); }
FN(r_QueryValueExA) {
    if (a[0] != KEY_SHELL_FOLDERS || !a[1] || strcasecmp(P(a[1]), "Personal")) return 2;
    uint32_t need = strlen(VUSER) + 1;
    if (a[3]) *(uint32_t *)P(a[3]) = 1;        /* REG_SZ */
    if (a[4] && a[5]) { if (*(uint32_t *)P(a[5]) < need) { *(uint32_t *)P(a[5]) = need; return 234; } strcpy(P(a[4]), VUSER); }
    if (a[5]) *(uint32_t *)P(a[5]) = need;
    return 0;
}

/* ---- user32 basics ---------------------------------------------------- */
FN(u_MessageBoxA) { LOG("MessageBox \"%s\": %s", a[2] ? (char *)P(a[2]) : "", a[1] ? (char *)P(a[1]) : ""); return 1; }
FN(u_wsprintfA) {                            /* cdecl; supports the common conversions */
    char *out = P(a[0]); const char *f = P(a[1]); int ai = 2; char spec[32];
    while (*f) {
        if (*f != '%') { *out++ = *f++; continue; }
        int n = 0; spec[n++] = *f++;
        while (*f && strchr("-+ #0123456789.l", *f) && n < 28) { if (*f != 'l') spec[n++] = *f; f++; }
        char c = *f ? *f++ : 0; spec[n++] = c; spec[n] = 0;
        if (c == '%') *out++ = '%';
        else if (c == 's') out += sprintf(out, spec, a[ai] ? (char *)P(a[ai]) : "(null)"), ai++;
        else if (c && strchr("diuxXc", c)) out += sprintf(out, spec, a[ai++]);
        else break;
    }
    *out = 0;
    return (uint32_t)(out - (char *)P(a[0]));
}


/* handlers defined in sync.c, user.c and dx.c */
#define EXT(n) uint64_t n(uint32_t *a);
EXT(k_FindResourceW) EXT(k_LoadResource) EXT(k_SizeofResource) EXT(k_LockResource) EXT(k_CreateEventA) EXT(k_CreateSemaphoreA) EXT(k_ReleaseSemaphore) EXT(k_CreateMutexA) EXT(k_ReleaseMutex)
EXT(k_ResetEvent) EXT(k_WaitForSingleObject) EXT(k_CreateThread) EXT(k_ResumeThread) EXT(k_SuspendThread) EXT(k_GetExitCodeThread) EXT(k_GetThreadId) EXT(k_ExitThread) EXT(k_FreeLibraryAndExitThread) EXT(k_NtGetNextThread) EXT(k_SetThreadPriority)
EXT(k_GetThreadPriority) EXT(k_TerminateThread)
EXT(u_SystemParametersInfoA) EXT(u_GetKeyboardLayout) EXT(u_RegisterClassA) EXT(u_CreateWindowExA) EXT(u_DefWindowProcA)
EXT(u_True) EXT(u_Zero1) EXT(u_Zero0) EXT(u_Zero2) EXT(u_Zero4) EXT(u_GetRect) EXT(u_AdjustRect) EXT(u_SetWindowPos) EXT(u_GetWindowLongA)
EXT(u_SetWindowLongA) EXT(u_PeekMessageA) EXT(u_DispatchMessageA) EXT(u_PostQuitMessage) EXT(u_SendMessageA)
EXT(u_ShowWindow) EXT(u_DestroyWindow) EXT(u_GetWindowPlacement) EXT(u_LoadResourceHandle) EXT(u_DialogBoxParamA) EXT(u_SetWindowTextA) EXT(u_GetKeyState) EXT(u_MapVirtualKeyA)
EXT(d_DirectDrawCreateEx) EXT(d_DirectDrawCreate) EXT(d_DirectInputCreateA) EXT(d_DirectInput8Create) EXT(d_Direct3DCreate9)
EXT(v_ov_open_callbacks) EXT(v_ov_clear) EXT(v_ov_time_total) EXT(v_ov_time_tell) EXT(v_ov_read) EXT(v_ov_info) EXT(v_ov_time_seek)
EXT(d_Direct3DCreate8) EXT(d_CoInitialize) EXT(d_CoCreateInstance) EXT(d_DirectSoundCreate8)

#define K "KERNEL32.dll"
#define U "USER32.dll"
/* FindResourceA: names and types are numbers or text; text goes to the wide version as 16-bit characters. */
static uint64_t k_FindResourceA(uint32_t *a)
{
    uint32_t b[3] = { a[0], a[1], a[2] }; uint16_t *w[2] = { 0, 0 };
    for (int i = 0; i < 2; i++) if (b[1 + i] > 0xffff) {
        const unsigned char *t = P(b[1 + i]); size_t n = strlen((const char *)t);
        w[i] = lalloc(2 * n + 2, 1); for (size_t k = 0; k < n; k++) w[i][k] = t[k];
        b[1 + i] = G(w[i]);
    }
    uint64_t r = k_FindResourceW(b);
    for (int i = 0; i < 2; i++) if (w[i]) lfree(w[i]);
    return r;
}
static uint64_t k_one_(uint32_t *a) { (void)a; return 1; }
const struct import_def import_defs[] = {
    {K,"VirtualProtect",4,k_VirtualProtect}, {K,"GetOEMCP",0,k_GetOEMCP}, {K,"GetACP",0,k_GetACP},
    {K,"IsBadCodePtr",1,k_IsBadPtr}, {K,"IsBadReadPtr",2,k_IsBadPtr}, {K,"IsBadWritePtr",2,k_IsBadPtr},
    {K,"GetStringTypeW",4,k_GetStringTypeW}, {K,"GetStringTypeA",5,k_GetStringTypeA},
    {K,"IsValidCodePage",1,k_IsValidCodePage}, {K,"IsValidLocale",2,k_IsValidLocale}, {K,"EnumSystemLocalesA",2,k_one_},
    {K,"GetLocaleInfoA",4,k_GetLocaleInfoA}, {K,"GetLocaleInfoW",4,NULL}, {K,"GetCPInfo",2,k_GetCPInfo},
    {K,"GetDateFormatA",6,NULL}, {K,"GetTimeFormatA",6,NULL}, {K,"VirtualQuery",3,k_VirtualQuery},
    {K,"GetTickCount",0,k_GetTickCount}, {K,"sa_loader_memstats",2,loader_memstats_call}, {K,"GetModuleHandleA",1,k_GetModuleHandleA}, {K,"GetProcAddress",2,k_GetProcAddress},
    {K,"LoadLibraryA",1,k_LoadLibraryA}, {K,"FreeLibrary",1,k_FreeLibrary}, {K,"GetFileSize",2,k_GetFileSize},
    {K,"CloseHandle",1,k_CloseHandle}, {K,"LocalFree",1,k_LocalFree}, {K,"LocalAlloc",2,k_LocalAlloc},
    {K,"WaitForSingleObjectEx",3,k_WaitForSingleObject}, {K,"GetOverlappedResult",4,k_GetOverlappedResult}, {K,"WaitForSingleObject",2,k_WaitForSingleObject},
    {K,"ReleaseSemaphore",3,k_ReleaseSemaphore}, {K,"SetFilePointer",4,k_SetFilePointer}, {K,"GetLastError",0,k_GetLastError},
    {K,"ReadFile",5,k_ReadFile}, {K,"SetLastError",1,k_SetLastError}, {K,"CreateFileA",7,k_CreateFileA},
    {K,"CreateFileW",7,k_CreateFileW}, {K,"ResumeThread",1,k_ResumeThread}, {K,"SetThreadPriority",2,k_SetThreadPriority}, {K,"GetThreadPriority",1,k_GetThreadPriority},
    {K,"GetCurrentThread",0,k_GetCurrentThread}, {K,"CreateThread",6,k_CreateThread}, {K,"CreateSemaphoreA",4,k_CreateSemaphoreA},
    {K,"GetDiskFreeSpaceA",5,k_GetDiskFreeSpaceA}, {K,"Sleep",1,k_Sleep}, {K,"ResetEvent",1,k_ResetEvent}, {K,"QueryPerformanceCounter",1,k_QueryPerformanceCounter},
    {K,"QueryPerformanceFrequency",1,k_QueryPerformanceFrequency}, {K,"InterlockedIncrement",1,k_InterlockedIncrement},
    {K,"InterlockedDecrement",1,k_InterlockedDecrement}, {K,"InterlockedExchange",2,k_InterlockedExchange},
    {K,"lstrcpyA",2,k_lstrcpyA}, {K,"lstrcatA",2,k_lstrcatA}, {K,"lstrlenA",1,k_lstrlenA}, {K,"lstrcmpiA",2,k_lstrcmpiA},
    {K,"InitializeCriticalSection",1,k_InitializeCriticalSection}, {K,"DeleteCriticalSection",1,k_DeleteCriticalSection},
    {K,"EnterCriticalSection",1,k_EnterCriticalSection}, {K,"LeaveCriticalSection",1,k_LeaveCriticalSection},
    {K,"GetExitCodeThread",2,k_GetExitCodeThread}, {K,"GetThreadId",1,k_GetThreadId}, {K,"ExitThread",1,k_ExitThread},
    {K,"FreeLibraryAndExitThread",2,k_FreeLibraryAndExitThread}, {"ntdll.dll","NtGetNextThread",6,k_NtGetNextThread},
    {K,"SuspendThread",1,k_SuspendThread}, {K,"TerminateThread",2,k_TerminateThread}, {K,"MultiByteToWideChar",6,k_MultiByteToWideChar},
    {K,"WideCharToMultiByte",8,k_WideCharToMultiByte}, {K,"DeleteFileA",1,k_DeleteFileA}, {K,"FindClose",1,k_FindClose},
    {K,"FindNextFileA",2,k_FindNextFileA}, {K,"FindFirstFileA",2,k_FindFirstFileA}, {K,"GetFileAttributesA",1,k_GetFileAttributesA},
    {K,"OutputDebugStringA",1,k_OutputDebugStringA}, {K,"OutputDebugStringW",1,k_OutputDebugStringW}, {K,"HeapValidate",3,k_HeapValidate},
    {K,"HeapQueryInformation",5,k_HeapQueryInformation}, {"ntdll.dll","RtlUnwind",4,NULL}, {K,"GetLocalTime",1,k_GetLocalTime}, {K,"CreateDirectoryA",2,k_CreateDirectoryA},
    {K,"GetUserDefaultLCID",0,k_GetLCID}, {K,"GetSystemDefaultLCID",0,k_GetLCID}, {K,"SetStdHandle",2,NULL},
    {K,"GetFinalPathNameByHandleW",4,k_GetFinalPathNameByHandleW}, {K,"CreateEventA",4,k_CreateEventA}, {K,"GetVolumeInformationA",8,NULL}, {K,"GetDriveTypeA",1,k_GetDriveTypeA},
    {K,"GetLogicalDriveStringsA",2,k_GetLogicalDriveStringsA}, {K,"SetErrorMode",1,k_SetErrorMode}, {K,"GlobalMemoryStatus",1,k_GlobalMemoryStatus},
    {K,"GetVersionExA",1,k_GetVersionExA}, {K,"GetCommandLineA",0,k_GetCommandLineA}, {K,"GetFullPathNameA",4,k_GetFullPathNameA},
    {K,"GetSystemInfo",1,k_GetSystemInfo}, {K,"IsProcessorFeaturePresent",1,k_IsProcessorFeaturePresent},
    {K,"LockResource",1,k_LockResource}, {K,"LoadResource",2,k_LoadResource}, {K,"SizeofResource",2,k_SizeofResource}, {K,"FindResourceA",3,k_FindResourceA},
    {K,"FindResourceW",3,k_FindResourceW},
    {K,"ReleaseMutex",1,k_ReleaseMutex}, {K,"CreateMutexA",3,k_CreateMutexA}, {K,"GetCurrentProcessId",0,k_GetCurrentProcessId}, {K,"PeekNamedPipe",6,k_PeekNamedPipe},
    {K,"GetSystemDirectoryA",2,k_GetSystemDirectoryA}, {K,"GetModuleFileNameA",3,k_GetModuleFileNameA},
    {K,"FreeEnvironmentStringsA",1,k_FreeEnvironmentStrings}, {K,"FreeEnvironmentStringsW",1,k_FreeEnvironmentStrings},
    {K,"GetEnvironmentStringsW",0,k_GetEnvironmentStringsW}, {K,"GetEnvironmentStrings",0,k_GetEnvironmentStrings},
    {K,"UnhandledExceptionFilter",1,k_UnhandledExceptionFilter}, {K,"VirtualAlloc",4,k_VirtualAlloc},
    {K,"VirtualFree",3,k_VirtualFree}, {K,"HeapCreate",3,k_HeapCreate}, {K,"HeapDestroy",1,k_HeapDestroy},
    {K,"GetFileType",1,k_GetFileType}, {K,"GetStdHandle",1,k_GetStdHandle}, {K,"SetHandleCount",1,k_SetHandleCount},
    {K,"FlushFileBuffers",1,k_FlushFileBuffers}, {K,"LCMapStringW",6,k_LCMapStringW}, {K,"LCMapStringA",6,k_LCMapStringA},
    {K,"WriteFile",5,k_WriteFile}, {K,"FatalAppExitA",2,k_FatalAppExitA}, {K,"SetUnhandledExceptionFilter",1,k_SetUnhandledExceptionFilter},
    {K,"HeapSize",3,k_HeapSize}, {K,"TlsAlloc",0,k_TlsAlloc}, {K,"TlsGetValue",1,k_TlsGetValue}, {K,"TlsSetValue",2,k_TlsSetValue},
    {K,"TlsFree",1,k_TlsFree}, {K,"GetCurrentThreadId",0,k_GetCurrentThreadId}, {K,"GetStartupInfoA",1,k_GetStartupInfoA},
    {K,"HeapReAlloc",4,k_HeapReAlloc}, {K,"HeapAlloc",3,k_HeapAlloc}, {K,"HeapFree",3,k_HeapFree},
    {K,"GetSystemTimeAsFileTime",1,k_GetSystemTimeAsFileTime}, {K,"GetCurrentProcess",0,k_GetCurrentProcess},
    {K,"TerminateProcess",2,k_TerminateProcess}, {K,"ExitProcess",1,k_ExitProcess}, {K,"RtlUnwind",4,NULL},
    {K,"RaiseException",4,NULL}, {K,"SetConsoleCtrlHandler",2,k_SetConsoleCtrlHandler}, {K,"CompareStringA",6,k_CompareStringA},
    {K,"CompareStringW",6,NULL}, {K,"SetEnvironmentVariableA",2,k_SetEnvironmentVariableA},
    {K,"GetTimeZoneInformation",1,k_GetTimeZoneInformation}, {K,"SetEndOfFile",1,k_SetEndOfFile},
    {K,"GetCurrentDirectoryA",2,k_GetCurrentDirectoryA}, {K,"SetCurrentDirectoryA",1,k_SetCurrentDirectoryA},

    {U,"wsprintfA",-1,u_wsprintfA}, {U,"IsIconic",1,u_Zero1}, {U,"GetWindowLongA",2,u_GetWindowLongA}, {U,"GetMenu",1,u_Zero1},
    {U,"AdjustWindowRectEx",4,u_AdjustRect}, {U,"SystemParametersInfoA",4,u_SystemParametersInfoA}, {U,"DestroyWindow",1,u_DestroyWindow},
    {U,"SetWindowLongA",3,u_SetWindowLongA}, {U,"ShowWindow",2,u_ShowWindow}, {U,"LoadIconA",2,u_LoadResourceHandle}, {U,"LoadCursorA",2,u_LoadResourceHandle},
    {U,"RegisterClassA",1,u_RegisterClassA}, {U,"ReleaseCapture",0,u_True}, {U,"GetWindowPlacement",2,u_GetWindowPlacement}, {U,"SetTimer",4,u_True},
    {U,"ClipCursor",1,u_True}, {U,"PostQuitMessage",1,u_PostQuitMessage}, {U,"SetCursor",1,u_Zero1}, {U,"SetCapture",1,u_Zero1},
    {U,"DefWindowProcA",4,u_DefWindowProcA}, {U,"MapVirtualKeyA",2,u_MapVirtualKeyA}, {U,"UpdateWindow",1,u_True}, {U,"GetKeyState",1,u_GetKeyState},
    {U,"FindWindowA",2,u_Zero2}, {U,"SetForegroundWindow",1,u_True}, {U,"PeekMessageA",5,u_PeekMessageA}, {U,"DispatchMessageA",1,u_DispatchMessageA},
    {U,"TranslateMessage",1,u_Zero1}, {U,"GetKeyboardLayout",1,u_GetKeyboardLayout}, {U,"DialogBoxParamA",5,u_DialogBoxParamA}, {U,"EndDialog",2,NULL},
    {U,"GetDlgItem",2,NULL}, {U,"SetFocus",1,u_Zero1}, {U,"SendMessageA",4,u_SendMessageA}, {U,"SetWindowPos",7,u_SetWindowPos},
    {U,"AdjustWindowRect",3,u_AdjustRect}, {U,"CreateWindowExA",12,u_CreateWindowExA}, {U,"ShowCursor",1,u_Zero1}, {U,"GetWindowRect",2,u_GetRect},
    {U,"MessageBoxA",4,u_MessageBoxA}, {U,"SetWindowTextA",2,u_SetWindowTextA}, {U,"ClientToScreen",2,u_True}, {U,"SetCursorPos",2,u_True},
    {U,"GetClientRect",2,u_GetRect},

    {"WINMM.dll","timeEndPeriod",1,w_timePeriod}, {"WINMM.dll","timeBeginPeriod",1,w_timePeriod},
    {"WINMM.dll","timeGetTime",0,k_GetTickCount}, {"WINMM.dll","timeGetDevCaps",2,w_timeGetDevCaps},
    /* vorbisfile uses the C calling convention: the caller pops */
    {"vorbisfile.dll","ov_open_callbacks",-1,v_ov_open_callbacks}, {"vorbisfile.dll","ov_clear",-1,v_ov_clear}, {"vorbisfile.dll","ov_time_total",-1,v_ov_time_total},
    {"vorbisfile.dll","ov_time_tell",-1,v_ov_time_tell}, {"vorbisfile.dll","ov_read",-1,v_ov_read}, {"vorbisfile.dll","ov_info",-1,v_ov_info},
    {"vorbisfile.dll","ov_time_seek",-1,v_ov_time_seek},
    /* winsock by ordinal: recv, send, closesocket, htons, inet_addr, connect, WSAGetLastError, WSAStartup, WSACleanup, socket */
    {"WS2_32.dll","#16",4,NULL}, {"WS2_32.dll","#19",4,NULL}, {"WS2_32.dll","#3",1,NULL}, {"WS2_32.dll","#9",1,NULL},
    {"WS2_32.dll","#11",1,NULL}, {"WS2_32.dll","#4",3,NULL}, {"WS2_32.dll","#111",0,NULL}, {"WS2_32.dll","#115",2,NULL},
    {"WS2_32.dll","#116",0,NULL}, {"WS2_32.dll","#23",3,NULL},
    {"EAX.DLL","#6",3,d_DirectSoundCreate8},                 /* EAXDirectSoundCreate8 */
    {"GDI32.dll","DeleteObject",1,u_True},
    {"ADVAPI32.dll","RegCloseKey",1,r_Close}, {"ADVAPI32.dll","RegCreateKeyExA",9,r_NotFound},
    {"ADVAPI32.dll","RegOpenKeyExA",5,r_OpenKeyExA}, {"ADVAPI32.dll","RegQueryValueExA",6,r_QueryValueExA},
    {"ADVAPI32.dll","RegOpenKeyA",3,r_OpenKeyA}, {"ADVAPI32.dll","RegSetValueExA",6,r_NotFound},
    {"ole32.dll","CoCreateInstance",5,d_CoCreateInstance}, {"ole32.dll","CoInitialize",1,d_CoInitialize}, {"ole32.dll","CoUninitialize",0,d_CoInitialize},
    {"d3d9.dll","Direct3DCreate9",1,d_Direct3DCreate9}, {"DINPUT8.dll","DirectInput8Create",5,d_DirectInput8Create},
    {"DSOUND.dll","#11",3,d_DirectSoundCreate8},             /* DirectSoundCreate8 */
    {"DDRAW.dll","DirectDrawCreateEx",4,d_DirectDrawCreateEx},
    /* reachable only through GetProcAddress (the game's DirectX version probe) */
    {"DDRAW.dll","DirectDrawCreate",3,d_DirectDrawCreate}, {"DINPUT.dll","DirectInputCreateA",4,d_DirectInputCreateA},
    {"D3D8.dll","Direct3DCreate8",1,d_Direct3DCreate8},
};
const int import_def_count = sizeof import_defs / sizeof import_defs[0];
