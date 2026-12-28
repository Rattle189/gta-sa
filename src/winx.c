/* Windows API used by plugins but not by the game itself: wide-character
 * variants, configuration (.ini) files, path helpers and a few calls that
 * only need a plausible answer. */
#define _GNU_SOURCE
#include "loader.h"
#include <dlfcn.h>
#include <signal.h>
#include <sys/prctl.h>
#include <sys/wait.h>
#include <fcntl.h>
#include <unistd.h>
#include <SDL3/SDL.h>
#include <ctype.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <unistd.h>
#include <time.h>
#include <sched.h>
#include <errno.h>
#include <sys/stat.h>

#define FN(name) uint64_t name(uint32_t *a)
#define SFN(name) static uint64_t name(uint32_t *a)
#include <pthread.h>
FN(k_WaitForSingleObject);
FN(k_GetExitCodeProcess); FN(k_OpenEventW); FN(k_LoadLibraryA); FN(k_GetModuleHandleA); FN(k_GetModuleFileNameA); FN(k_CreateSemaphoreA); FN(k_InitializeCriticalSection);
FN(k_FindFirstFileA); FN(k_DeleteFileA); FN(k_CreateDirectoryA); FN(k_SetEvent); FN(u_GetKeyState); FN(u_GetForegroundWindow); FN(u_GetCursorPos); FN(u_PeekMessageA); FN(u_MapVirtualKeyA); FN(k_GetTickCount); FN(k_TlsAlloc); FN(k_TlsGetValue); FN(k_TlsSetValue); FN(k_TlsFree); FN(k_GetSystemTimeAsFileTime); FN(k_CreateEventA); FN(k_CreateFileW); FN(k_GetFileAttributesA); FN(k_FindNextFileA); FN(k_GetCurrentDirectoryA); FN(k_SetCurrentDirectoryA); FN(k_GetFullPathNameA); FN(k_LCMapStringW); FN(k_GetCommandLineA); FN(u_GetWindowLongA); FN(u_SetWindowLongA); FN(u_SendMessageA);

SFN(zero) { return 0; }
SFN(one) { return 1; }

/* ---- strings ---------------------------------------------------------- */
static size_t wlen(const uint16_t *w) { size_t n = 0; while (w[n]) n++; return n; }
/* Narrow copy of a wide string, in low memory so it can be handed to the narrow functions. */
static char *narrow(uint32_t w)
{
    if (!w) return NULL;
    const uint16_t *s = P(w); size_t n = wlen(s);
    char *o = lalloc(n + 1, 0);
    for (size_t i = 0; i <= n; i++) o[i] = s[i] < 0x80 ? (char)s[i] : s[i] ? '?' : 0;
    return o;
}
static void widen(uint16_t *o, const char *s, size_t cap) { size_t i = 0; for (; s[i] && i + 1 < cap; i++) o[i] = (unsigned char)s[i]; if (cap) o[i] = 0; }
static void wcpy(uint16_t *o, const uint16_t *s) { size_t n = wlen(s); memcpy(o, s, 2 * (n + 1)); }

/* ---- libraries -------------------------------------------------------- */
SFN(k_LoadLibraryW) { char *n = narrow(a[0]); uint32_t arg = G(n); uint64_t r = k_LoadLibraryA(&arg); lfree(n); return r; }
SFN(k_LoadLibraryExA) { return k_LoadLibraryA(a); }
SFN(k_LoadLibraryExW) { return k_LoadLibraryW(a); }
SFN(k_GetModuleHandleW) { if (!a[0]) return image_base; char *n = narrow(a[0]); uint32_t arg = G(n); uint64_t r = k_GetModuleHandleA(&arg); lfree(n); return r; }
SFN(k_GetModuleHandleExW)
{
    uint32_t h = 0;
    if (a[0] & 4) {                                         /* from an address inside the module */
        if (a[1] >= image_base && a[1] < image_base + image_size) h = image_base;
        else { uint32_t off; if (module_containing(a[1], &off)) h = a[1] - off; }
    } else if (!a[1]) h = image_base;
    else h = (uint32_t)k_GetModuleHandleW(&a[1]);
    *(uint32_t *)P(a[2]) = h;
    return h != 0;
}
/* EnumProcessModules(process, list, bytes, needed): the game itself first, then every plugin and library loaded
 * from a file. Plugins look through this list for each other (SilentPatch leaves licence plates to ImVehFt). */
SFN(k_EnumProcessModules)
{
    static uint32_t all[1024]; uint32_t *out = P(a[1]); int n = module_list(all, 1024), room = a[2] / 4;
    if (n > 1024) n = 1024;
    if (a[1] && room > 0) out[0] = image_base;
    for (int i = 0; i < n && a[1] && i + 1 < room; i++) out[i + 1] = all[i];
    if (a[3]) *(uint32_t *)P(a[3]) = (uint32_t)(n + 1) * 4;
    return 1;
}
SFN(k_GetModuleFileNameW)
{
    char *buf = lalloc(520, 0); uint32_t args[3] = { a[0], G(buf), 520 };
    k_GetModuleFileNameA(args);
    widen(P(a[1]), buf, a[2]);
    size_t n = strlen(buf); lfree(buf);
    return n < a[2] ? n : a[2];
}
SFN(k_GetCommandLineW)
{
    static uint16_t *w;
    if (!w) { const char *s = P((uint32_t)k_GetCommandLineA(NULL)); w = lalloc(2 * (strlen(s) + 1), 0); widen(w, s, strlen(s) + 1); }
    return G(w);
}

/* ---- files ------------------------------------------------------------ */
SFN(k_SetFilePointerEx)
{
    struct handle *h = get_handle(a[0], H_FILE);
    if (!h) { set_err(6); return 0; }
    off_t r = lseek(h->fd, (off_t)((uint64_t)a[2] << 32 | a[1]), a[4] == 1 ? SEEK_CUR : a[4] == 2 ? SEEK_END : SEEK_SET);
    if (r < 0) { set_err(131); return 0; }
    if (a[3]) *(uint64_t *)P(a[3]) = r;
    return 1;
}
SFN(k_GetFileSizeEx)
{
    struct handle *h = get_handle(a[0], H_FILE);
    if (!h) { set_err(6); return 0; }
    off_t cur = lseek(h->fd, 0, SEEK_CUR), end = lseek(h->fd, 0, SEEK_END);
    lseek(h->fd, cur, SEEK_SET);
    *(uint64_t *)P(a[1]) = end;
    return 1;
}
SFN(k_FindFirstFileExA) { uint32_t args[2] = { a[0], a[2] }; return k_FindFirstFileA(args); }

/* ---- configuration files ----------------------------------------------
 * GetPrivateProfile*: the file is read afresh on every call, like Windows does. */
static char *trim(char *s)
{
    while (isspace((unsigned char)*s)) s++;
    char *e = s + strlen(s);
    while (e > s && isspace((unsigned char)e[-1])) *--e = 0;
    return s;
}
/* Calls each(key, value, ctx) for every entry of one section; stops when it returns nonzero. */
static int ini_section(const char *win_file, const char *section, int (*each)(const char *, const char *, void *), void *ctx)
{
    char path[PATH_MAX * 2], line[2048]; int in = 0, found = 0;
    loader_host_path(win_file, path, 0);
    FILE *f = fopen(path, "r");
    static int tell = -1; if (tell < 0) tell = getenv("SA_FILE_TRACE") != NULL;
    if (tell) LOG("settings file \"%s\" [%s] -> %s%s", win_file, section, path, f ? "" : " (not found)");
    if (!f) return 0;
    while (fgets(line, sizeof line, f)) {
        char *s = trim(line);
        if (*s == ';' || *s == '#' || !*s) continue;
        if (*s == '[') { char *e = strchr(s, ']'); if (e) *e = 0; in = !strcasecmp(trim(s + 1), section); found |= in; continue; }
        if (!in) continue;
        char *eq = strchr(s, '=');
        if (eq) *eq = 0;
        if (each(trim(s), eq ? trim(eq + 1) : "", ctx)) break;
    }
    fclose(f);
    return found;
}
struct int_query { const char *key; int value, hit; };
static int ini_int(const char *k, const char *v, void *ctx)
{
    struct int_query *q = ctx;
    if (strcasecmp(k, q->key)) return 0;
    q->value = (int)strtol(v, NULL, 0); q->hit = 1;
    return 1;
}
static uint64_t profile_int(const char *app, const char *key, uint32_t def, const char *file)
{
    struct int_query q = { key, 0, 0 };
    if (app && key && file) ini_section(file, app, ini_int, &q);
    return q.hit ? (uint32_t)q.value : def;
}
SFN(k_GetPrivateProfileIntA) { return profile_int(a[0] ? P(a[0]) : NULL, a[1] ? P(a[1]) : NULL, a[2], a[3] ? P(a[3]) : NULL); }
SFN(k_GetPrivateProfileIntW)
{
    char *app = narrow(a[0]), *key = narrow(a[1]), *file = narrow(a[3]);
    uint64_t r = profile_int(app, key, a[2], file);
    lfree(app); lfree(key); lfree(file);
    return r;
}
struct sect_out { uint16_t *out; uint32_t cap, len; };
static int ini_collect(const char *k, const char *v, void *ctx)
{
    struct sect_out *o = ctx; char entry[2100];
    int n = snprintf(entry, sizeof entry, *v ? "%s=%s" : "%s", k, v);
    if (o->len + n + 2 > o->cap) return 1;
    widen(o->out + o->len, entry, n + 1);
    o->len += n + 1;
    return 0;
}
SFN(k_GetPrivateProfileSectionW)              /* "key=value\0key=value\0\0" */
{
    char *app = narrow(a[0]), *file = narrow(a[3]);
    struct sect_out o = { P(a[1]), a[2], 0 };
    if (a[2] >= 2) { o.out[0] = o.out[1] = 0; if (app && file) ini_section(file, app, ini_collect, &o); o.out[o.len] = 0; }
    lfree(app); lfree(file);
    return o.len ? o.len - 1 : 0;
}

static int ini_collect_a(const char *k, const char *v, void *ctx)
{
    struct sect_out *o = ctx; char entry[2100];
    int n = snprintf(entry, sizeof entry, *v ? "%s=%s" : "%s", k, v);
    if (o->len + n + 2 > o->cap) return 1;
    memcpy((char *)o->out + o->len, entry, n + 1);
    o->len += n + 1;
    return 0;
}
SFN(k_GetPrivateProfileSectionA)              /* (section, buffer, size, file): "key=value\0key=value\0\0", returns the characters written */
{
    struct sect_out o = { P(a[1]), a[2], 0 }; char *out = P(a[1]);
    if (a[2] < 2) return 0;
    out[0] = out[1] = 0;
    if (a[0] && a[3]) ini_section(P(a[3]), P(a[0]), ini_collect_a, &o);
    out[o.len] = 0;
    return o.len ? o.len - 1 : 0;
}


/* ---- more file calls --------------------------------------------------- */
static void find_widen(uint32_t out, const uint8_t *tmp)
{
    uint8_t *w = P(out);
    memcpy(w, tmp, 44);
    widen((uint16_t *)(w + 44), (const char *)tmp + 44, 260);
    memset(w + 44 + 520, 0, 28);
}
SFN(k_FindFirstFileExW)
{
    char *name = narrow(a[0]); uint8_t *tmp = lalloc(320, 1);
    uint32_t args[2] = { G(name), G(tmp) };
    uint64_t h = k_FindFirstFileA(args);
    if (trace) LOG("  FindFirstFileExW(\"%s\") -> %#x", name, (uint32_t)h);
    if ((uint32_t)h != INVALID) find_widen(a[2], tmp);
    lfree(name); lfree(tmp);
    return h;
}
SFN(k_FindNextFileW)
{
    uint8_t *tmp = lalloc(320, 1); uint32_t args[2] = { a[0], G(tmp) };
    uint64_t r = k_FindNextFileA(args);
    if (r) find_widen(a[1], tmp);
    lfree(tmp);
    return r;
}
SFN(k_GetCurrentDirectoryW)
{
    char *buf = lalloc(520, 0); uint32_t args[2] = { 520, G(buf) };
    k_GetCurrentDirectoryA(args);
    size_t n = strlen(buf);
    if (n + 1 > a[0]) { lfree(buf); return n + 1; }
    widen(P(a[1]), buf, a[0]); lfree(buf);
    return n;
}
SFN(k_SetCurrentDirectoryW) { char *n = narrow(a[0]); uint32_t arg = G(n); uint64_t r = k_SetCurrentDirectoryA(&arg); lfree(n); return r; }
SFN(k_GetFullPathNameW)
{
    char *in = narrow(a[0]), *buf = lalloc(1040, 0); uint32_t args[4] = { G(in), 1040, G(buf), 0 };
    k_GetFullPathNameA(args);
    size_t n = strlen(buf);
    if (n + 1 > a[1]) { lfree(in); lfree(buf); return n + 1; }
    uint16_t *o = P(a[2]); widen(o, buf, a[1]);
    if (a[3]) { char *b = strrchr(buf, '\\'); *(uint32_t *)P(a[3]) = G(o + (b ? b + 1 - buf : 0)); }
    lfree(in); lfree(buf);
    return n;
}
/* Changes are only ever made under the mods folder or the user's documents. */
static int out_path(uint32_t win, char *path)
{
    loader_host_path(P(win), path, 1);
    if (loader_path_writable(path)) return 1;
    set_err(5);
    return 0;
}
static int copy_file(const char *from, const char *to)
{
    FILE *i = fopen(from, "rb"); if (!i) return 0;
    FILE *o = fopen(to, "wb"); if (!o) { fclose(i); return 0; }
    char buf[65536]; size_t n; int ok = 1;
    while ((n = fread(buf, 1, sizeof buf, i))) if (fwrite(buf, 1, n, o) != n) { ok = 0; break; }
    fclose(i);
    return !fclose(o) && ok;
}
SFN(k_CopyFileA)
{
    char from[PATH_MAX * 2], to[PATH_MAX * 2]; struct stat st;
    loader_host_path(P(a[0]), from, 0);
    if (!out_path(a[1], to)) return 0;
    if (a[2] && !stat(to, &st)) { set_err(80); return 0; }
    if (!copy_file(from, to)) { set_err(2); return 0; }
    return 1;
}
SFN(k_MoveFileA)
{
    char from[PATH_MAX * 2], to[PATH_MAX * 2];
    if (!out_path(a[0], from) || !out_path(a[1], to)) return 0;
    if (rename(from, to)) { set_err(2); return 0; }
    return 1;
}
SFN(k_MoveFileExA)                             /* flag 1: an existing file at the new name is replaced, which rename does anyway */
{
    char from[PATH_MAX * 2], to[PATH_MAX * 2];
    if (!a[1]) return 1;                       /* "delete at the next restart": nothing to do */
    if (!out_path(a[0], from) || !out_path(a[1], to)) return 0;
    if (!(a[2] & 1) && !access(to, F_OK)) { set_err(183); return 0; }
    if (rename(from, to)) { set_err(2); return 0; }
    return 1;
}
SFN(u_GetWindowTextA) { const char *t = "GTA: San Andreas"; if (!a[1] || !a[2]) return 0; snprintf(P(a[1]), a[2], "%s", t); return strlen(P(a[1])); }
SFN(u_IsClipboardFormatAvailable) { return (a[0] == 1 || a[0] == 13) && SDL_HasClipboardText(); }
SFN(k_RemoveDirectoryA)
{
    char path[PATH_MAX * 2];
    if (!out_path(a[0], path)) return 0;
    if (rmdir(path)) { set_err(errno == ENOENT ? 3 : 145); return 0; }
    return 1;
}
SFN(k_SetFileAttributesA)
{
    char path[PATH_MAX * 2]; struct stat st;
    loader_host_path(P(a[0]), path, 0);
    if (stat(path, &st)) { set_err(2); return 0; }
    return 1;
}

struct str_query { const char *key; char *out; uint32_t cap; int hit; };
static int ini_str(const char *k, const char *v, void *ctx)
{
    struct str_query *q = ctx;
    if (strcasecmp(k, q->key)) return 0;
    size_t n = strlen(v);
    if (n >= 2 && (v[0] == '"' || v[0] == '\'') && v[n - 1] == v[0]) { v++; n -= 2; }
    snprintf(q->out, q->cap, "%.*s", (int)n, v); q->hit = 1;
    return 1;
}
SFN(k_GetPrivateProfileStringA)
{
    char *out = P(a[3]);
    if (!a[4]) return 0;
    struct str_query q = { a[1] ? P(a[1]) : NULL, out, a[4], 0 };
    if (a[0] && a[1] && a[5]) ini_section(P(a[5]), P(a[0]), ini_str, &q);
    if (!q.hit) snprintf(out, a[4], "%s", a[2] ? (char *)P(a[2]) : "");
    return strlen(out);
}
SFN(k_WritePrivateProfileStringA)             /* rewrites the file with the one key set (or removed) */
{
    char path[PATH_MAX * 2], line[2048];
    if (!a[0] || !a[1] || !a[3]) return 0;
    const char *app = P(a[0]), *key = P(a[1]), *val = a[2] ? P(a[2]) : NULL;
    loader_host_path(P(a[3]), path, 1);
    char *text = NULL; size_t len = 0;
    FILE *o = open_memstream(&text, &len), *f = fopen(path, "r");
    int in = 0, done = 0;
    while (f && fgets(line, sizeof line, f)) {
        char copy[2048]; strcpy(copy, line);
        char *s = trim(copy);
        if (*s == '[') {
            if (in && !done && val) { fprintf(o, "%s=%s\n", key, val); done = 1; }
            char *e = strchr(s, ']'); if (e) *e = 0;
            in = !strcasecmp(trim(s + 1), app);
        } else if (in && *s && *s != ';') {
            char *eq = strchr(s, '='); if (eq) *eq = 0;
            if (!strcasecmp(trim(s), key)) { if (val && !done) fprintf(o, "%s=%s\n", key, val); done = 1; continue; }
        }
        fputs(line, o);
        if (!strchr(line, '\n')) fputc('\n', o);
    }
    if (f) fclose(f);
    if (!done && val) { if (!in) fprintf(o, "[%s]\n", app); fprintf(o, "%s=%s\n", key, val); }
    fclose(o);
    int ok = 0;
    if (!loader_path_writable(path)) {                      /* the file is the game's own: put the changed copy in the mods folder */
        char win[1024], over[PATH_MAX * 2];
        snprintf(win, sizeof win, "%s.sa-loader-new", (char *)P(a[3]));
        loader_host_path(win, over, 1);
        size_t n = strlen(over);
        if (loader_path_writable(over) && n > 14) { over[n - 14] = 0; snprintf(path, sizeof path, "%s", over); }
        else { free(text); set_err(5); return 0; }
    }
    if ((f = fopen(path, "w"))) { ok = fwrite(text, 1, len, f) == len; ok &= !fclose(f); }
    free(text);
    return ok;
}
SFN(k_InitCSEx) { k_InitializeCriticalSection(a); return 1; }
SFN(k_LCMapStringEx) { uint32_t args[6] = { 0, a[1], a[2], a[3], a[4], a[5] }; return k_LCMapStringW(args); }
SFN(k_Three) { return 3; }


/* ---- newer Windows calls that modern C++ runtimes inside plugins use ---- */
/* Fiber-local slots. There are no fibers here, so they are thread-local, but they get a table of their own: every
 * plugin built with a recent C runtime takes one, and with CLEO 5's dozen plugins the 63 thread-local slots ran
 * out, after which the next plugin's start-up failed. */
enum { FLS_SLOTS = 1024 };
static uint8_t fls_used[FLS_SLOTS];
static __thread uint32_t fls_val[FLS_SLOTS];
static pthread_mutex_t fls_lock = PTHREAD_MUTEX_INITIALIZER;
SFN(k_FlsAlloc)
{
    (void)a; uint32_t r = 0xffffffff;
    pthread_mutex_lock(&fls_lock);
    for (int i = 1; i < FLS_SLOTS; i++) if (!fls_used[i]) { fls_used[i] = 1; r = i; break; }
    pthread_mutex_unlock(&fls_lock);
    if (r != 0xffffffff) fls_val[r] = 0;
    return r;
}
SFN(k_FlsFree) { if (a[0] && a[0] < FLS_SLOTS) fls_used[a[0]] = 0; return 1; }
SFN(k_FlsGetValue) { set_err(0); return a[0] < FLS_SLOTS ? fls_val[a[0]] : 0; }
SFN(k_FlsSetValue) { if (a[0] >= FLS_SLOTS) return 0; fls_val[a[0]] = a[1]; return 1; }
SFN(k_FindFirstFileW) { uint32_t args[6] = { a[0], 0, a[1], 0, 0, 0 }; return k_FindFirstFileExW(args); }
SFN(k_GetFileAttributesW) { char *n = narrow(a[0]); uint32_t arg = G(n); uint64_t r = k_GetFileAttributesA(&arg); if (trace) LOG("  GetFileAttributesW(\"%s\") -> %#x", n, (uint32_t)r); lfree(n); return r; }
SFN(k_GetFileAttributesExW)
{
    char *n = narrow(a[0]); char path[PATH_MAX * 2]; struct stat st;
    loader_host_path(n, path, 0);
    if (trace) LOG("  GetFileAttributesExW(\"%s\") = %s", n, path);
    lfree(n);
    if (stat(path, &st)) { set_err(2); return 0; }
    uint32_t *d = P(a[2]);
    uint64_t ft = (st.st_mtime + 11644473600ull) * 10000000ull;
    d[0] = S_ISDIR(st.st_mode) ? 0x10 : 0x80;
    memcpy(&d[1], &ft, 8); memcpy(&d[3], &ft, 8); memcpy(&d[5], &ft, 8);
    d[7] = (uint64_t)st.st_size >> 32; d[8] = (uint32_t)st.st_size;
    return 1;
}
SFN(k_CreateFile2) { uint32_t args[7] = { a[0], a[1], a[2], 0, a[3], 0x80, 0 }; return k_CreateFileW(args); }
SFN(k_MoveFileW)
{
    char *f = narrow(a[0]), *t = narrow(a[1]); uint32_t args[2] = { G(f), G(t) };
    uint64_t r = k_MoveFileA(args); lfree(f); lfree(t);
    return r;
}
SFN(k_GetModuleHandleExA)
{
    uint32_t h = 0;
    if (a[0] & 4) {
        if (a[1] >= image_base && a[1] < image_base + image_size) h = image_base;
        else { uint32_t off; if (module_containing(a[1], &off)) h = a[1] - off; }
    } else if (!a[1]) h = image_base;
    else h = (uint32_t)k_GetModuleHandleA(&a[1]);
    *(uint32_t *)P(a[2]) = h;
    return h != 0;
}
/* Slim reader/writer lock: one word, 0 when free. */
SFN(k_TryAcquireSRW) { return __sync_bool_compare_and_swap((uint32_t *)P(a[0]), 0, 1); }
SFN(k_AcquireSRW) { uint32_t *l = P(a[0]); while (!__sync_bool_compare_and_swap(l, 0, 1)) sched_yield(); return 0; }
SFN(k_ReleaseSRW) { __sync_lock_release((uint32_t *)P(a[0])); return 0; }
/* Condition variable, the simplest valid kind: every wait is a short sleep and may wake early. */
SFN(k_SleepCondSRW) { uint32_t *l = P(a[1]); __sync_lock_release(l); usleep(500); while (!__sync_bool_compare_and_swap(l, 0, 1)) sched_yield(); return 1; }
/* Condition variables with a critical section (Microsoft's documentation of SleepConditionVariableCS and
 * WakeConditionVariable). The variable's word counts wake-ups: a sleeper leaves the section, waits for the count to
 * move, and enters again. Waking more sleepers than asked is allowed, since callers must test their condition again. */
FN(k_EnterCriticalSection); FN(k_LeaveCriticalSection);
SFN(k_SleepCondCS)
{
    uint32_t *cv = P(a[0]), seen = __atomic_load_n(cv, __ATOMIC_SEQ_CST), cs[1] = { a[1] }, ok = 1;
    struct timespec t0, t; clock_gettime(CLOCK_MONOTONIC, &t0);
    k_LeaveCriticalSection(cs);
    for (unsigned spins = 0; __atomic_load_n(cv, __ATOMIC_SEQ_CST) == seen; spins++) {
        if (a[2] != INVALID) {
            clock_gettime(CLOCK_MONOTONIC, &t);
            if ((t.tv_sec - t0.tv_sec) * 1000ll + (t.tv_nsec - t0.tv_nsec) / 1000000 >= (long long)a[2]) { ok = 0; break; }
        }
        if (spins < 200) sched_yield(); else usleep(200);
    }
    k_EnterCriticalSection(cs);
    if (!ok) set_err(1460);
    return ok;
}
SFN(k_WakeCond) { __atomic_add_fetch((uint32_t *)P(a[0]), 1, __ATOMIC_SEQ_CST); return 0; }
/* One-time initialisation: word is 0 before, 2 once done. */
SFN(k_InitOnceBegin)
{
    uint32_t *once = P(a[0]);
    if (a[2]) *(uint32_t *)P(a[2]) = *once != 2;
    if (a[3]) *(uint32_t *)P(a[3]) = 0;
    return 1;
}
SFN(k_InitOnceComplete) { *(uint32_t *)P(a[0]) = 2; return 1; }
SFN(k_SwitchToThread) { (void)a; sched_yield(); return 1; }
SFN(k_WaitableTimer) { (void)a; uint32_t args[4] = { 0, 1, 1, 0 }; return k_CreateEventA(args); }   /* always due: waits on it return at once */
SFN(k_GlobalMemoryStatusEx)
{
    uint32_t *d = P(a[0]); uint64_t v[7] = { 8ull << 30, 6ull << 30, 16ull << 30, 12ull << 30, 0xfffe0000ull, 0xe0000000ull, 0 };
    d[1] = 25; memcpy(&d[2], v, sizeof v);
    return 1;
}
SFN(u_MonitorFromWindow) { (void)a; return 0x10001; }
SFN(u_GetMonitorInfoW)
{
    uint32_t *d = P(a[1]);
    const SDL_DisplayMode *m = SDL_GetDesktopDisplayMode(SDL_GetPrimaryDisplay());
    uint32_t w = m ? m->w : 1920, h = m ? m->h : 1080;
    d[1] = d[2] = 0; d[3] = w; d[4] = h; d[5] = d[6] = 0; d[7] = w; d[8] = h; d[9] = 1;
    return 1;
}
SFN(fail_hresult3) { (void)a; return 0x80004005u; }
SFN(fail_hresult) { (void)a; return 0x80004005u; }
SFN(x_CreateTextureFromResource) { if (a[14]) *(uint32_t *)P(a[14]) = 0; return 0x80004005u; }
/* ---- textures from PNG files for a real d3dx9 library -------------------------------------
 * A real d3dx9 library (see resolve() in module.c) reads DDS, BMP and TGA files by itself and hands every other
 * format to Windows' imaging component, which is not here. PNG files are therefore decoded by the system's libpng
 * (its "simplified API": png_image_begin_read_from_file, png_image_finish_read), wrapped as an uncompressed DDS
 * image in memory and passed to the library's own D3DXCreateTextureFromFileInMemoryEx, which does the rest
 * (size, mip levels, format, filtering) as it would have. Every other file goes to the library unchanged. */
struct png_image_s { void *opaque; uint32_t version, width, height, format, flags, colormap_entries, warning_or_error; char message[64]; };
static uint8_t *png_as_dds(const char *host_file, uint32_t *size_out)
{
    static void *png; static int (*begin)(struct png_image_s *, const char *), (*finish)(struct png_image_s *, const void *, void *, int32_t, void *);
    static void (*done)(struct png_image_s *); static int tried;
    if (!tried++) {
        png = dlopen("libpng16.so.16", RTLD_NOW);
        if (png) { begin = dlsym(png, "png_image_begin_read_from_file"); finish = dlsym(png, "png_image_finish_read"); done = dlsym(png, "png_image_free"); }
        if (!png || !begin || !finish || !done) { LOG("WARNING: libpng16 was not found on this system; PNG textures of plugins cannot be loaded"); png = NULL; }
    }
    if (!png) return NULL;
    struct png_image_s im; memset(&im, 0, sizeof im); im.version = 1;
    if (!begin(&im, host_file)) return NULL;
    im.format = 0x13;                                        /* 8-bit blue, green, red, alpha */
    uint32_t bytes = im.width * im.height * 4, *dds = lalloc(128 + bytes, 1);
    if (!dds || !finish(&im, NULL, dds + 32, 0, NULL)) { done(&im); if (dds) lfree(dds); return NULL; }
    dds[0] = 0x20534444; dds[1] = 124; dds[2] = 0x100f; dds[3] = im.height; dds[4] = im.width; dds[5] = im.width * 4;
    dds[19] = 32; dds[20] = 0x41; dds[22] = 32; dds[23] = 0xff0000; dds[24] = 0xff00; dds[25] = 0xff; dds[26] = 0xff000000u; dds[27] = 0x1000;
    *size_out = 128 + bytes;
    return (uint8_t *)dds;
}
static uint32_t real_d3dx(const char *fn) { uint32_t m = module_find("d3dx9_43.dll"); return m ? module_export(m, fn) : 0; }
static int is_png(const char *host_file)
{
    uint8_t sig[8] = { 0 }; FILE *f = fopen(host_file, "rb"); if (!f) return 0;
    size_t n = fread(sig, 1, 8, f); fclose(f);
    return n == 8 && !memcmp(sig, "\x89PNG\r\n\x1a\n", 8);
}
static __thread uint32_t tex_caller;
SFN(x_CreateTextureFromFileExA)                /* (device, file, width, height, mips, usage, format, pool, filter, mip filter, colour key, info, palette, out) */
{
    char host[PATH_MAX * 2], *full = NULL; const char *name = P(a[1]); struct stat st; uint32_t file_arg = a[1];
    loader_host_path(name, host, 0);
    if (stat(host, &st)) {                     /* "resources/x" from a plugin means the plugin's own folder (see CreateFileA) */
        const char *rel = module_rel_at(tex_caller ? tex_caller : a[-1]), *cut = rel ? strrchr(rel, '\\') : NULL;
        if (cut && *name && name[0] != '\\' && name[0] != '/' && name[1] != ':') {
            full = lalloc(PATH_MAX, 0); snprintf(full, PATH_MAX, "C:\\GTASA\\%.*s\\%s", (int)(cut - rel), rel, name);
            loader_host_path(full, host, 0); file_arg = G(full);
        }
    }
    uint32_t mem = real_d3dx("D3DXCreateTextureFromFileInMemoryEx"), file = real_d3dx("D3DXCreateTextureFromFileExA"), size = 0;
    if (!mem || !file) { if (a[13]) *(uint32_t *)P(a[13]) = 0; if (full) lfree(full); return 0x80004005u; }
    if (!is_png(host)) {
        uint32_t r = (uint32_t)guest_call(file, 14, a[0], file_arg, a[2], a[3], a[4], a[5], a[6], a[7], a[8], a[9], a[10], a[11], a[12], a[13]);
        if (full) lfree(full);
        return r;
    }
    if (full) lfree(full);
    uint8_t *dds = png_as_dds(host, &size);
    if (!dds) { LOG("the PNG texture %s could not be read", (char *)P(a[1])); if (a[13]) *(uint32_t *)P(a[13]) = 0; return 0x80004005u; }
    uint32_t r = (uint32_t)guest_call(mem, 15, a[0], G(dds), size, a[2], a[3], a[4], a[5], a[6], a[7], a[8], a[9], a[10], a[11], a[12], a[13]);
    lfree(dds);
    return r;
}
SFN(x_CreateTextureFromFileA)                  /* (device, file, out): the same with every setting at "default" */
{
    uint32_t b[14] = { a[0], a[1], 0xffffffffu, 0xffffffffu, 0xffffffffu, 0, 0, 1, 0xffffffffu, 0xffffffffu, 0, 0, 0, a[2] };
    tex_caller = a[-1]; uint64_t r = x_CreateTextureFromFileExA(b); tex_caller = 0;
    return r;
}
SFN(x_CreateEffectFromResource)
{
    static int told;
    if (!told++) LOG("a plugin asked for a D3DX shader effect; those are not available, so that feature of the plugin is off");
    if (a[7]) *(uint32_t *)P(a[7]) = 0;
    if (a[8]) *(uint32_t *)P(a[8]) = 0;
    return 0x80004005u;
}


/* ---- the rest of what larger plugins import ------------------------------ */
SFN(k_CopyFileW) { char *f = narrow(a[0]), *t = narrow(a[1]); uint32_t args[3] = { G(f), G(t), a[2] }; uint64_t r = k_CopyFileA(args); lfree(f); lfree(t); return r; }
SFN(k_CreateDirectoryW) { char *n = narrow(a[0]); uint32_t args[2] = { G(n), 0 }; uint64_t r = k_CreateDirectoryA(args); lfree(n); return r; }
SFN(k_DeleteFileW) { char *n = narrow(a[0]); uint32_t arg = G(n); uint64_t r = k_DeleteFileA(&arg); lfree(n); return r; }
SFN(k_CompareFileTime) { uint64_t x, y; memcpy(&x, P(a[0]), 8); memcpy(&y, P(a[1]), 8); return x < y ? 0xffffffffu : x > y; }
SFN(k_CopyFileTime) { memcpy(P(a[1]), P(a[0]), 8); return 1; }
SFN(k_FileTimeToSystemTime)
{
    uint64_t ft; memcpy(&ft, P(a[0]), 8);
    time_t t = (time_t)(ft / 10000000ull - 11644473600ull); struct tm tm; gmtime_r(&t, &tm);
    uint16_t *st = P(a[1]);
    st[0] = (uint16_t)(tm.tm_year + 1900); st[1] = (uint16_t)(tm.tm_mon + 1); st[2] = (uint16_t)tm.tm_wday; st[3] = (uint16_t)tm.tm_mday;
    st[4] = (uint16_t)tm.tm_hour; st[5] = (uint16_t)tm.tm_min; st[6] = (uint16_t)tm.tm_sec; st[7] = (uint16_t)(ft / 10000 % 1000);
    return 1;
}
SFN(k_CopyStringW3)                            /* (source, destination, size): returned unchanged, e.g. environment strings without variables */
{
    const uint16_t *s = P(a[0]); size_t n = wlen(s);
    if (a[1] && n + 1 <= a[2]) wcpy(P(a[1]), s);
    return n + 1;
}
SFN(k_GetShortPathNameW) { const uint16_t *s = P(a[0]); size_t n = wlen(s); if (n + 1 > a[2]) return n + 1; wcpy(P(a[1]), s); return n; }
SFN(k_NoVariable) { (void)a; set_err(203); return 0; }
SFN(k_GetFileInformationByHandle)
{
    struct handle *h = get_handle(a[0], H_FILE); struct stat st;
    if (!h || fstat(h->fd, &st)) { set_err(6); return 0; }
    uint32_t *d = P(a[1]); memset(d, 0, 52);
    uint64_t ft = (st.st_mtime + 11644473600ull) * 10000000ull;
    d[0] = S_ISDIR(st.st_mode) ? 0x10 : 0x80;
    memcpy(&d[1], &ft, 8); memcpy(&d[3], &ft, 8); memcpy(&d[5], &ft, 8);
    d[8] = (uint64_t)st.st_size >> 32; d[9] = (uint32_t)st.st_size; d[10] = 1; d[11] = (uint32_t)(st.st_ino >> 32); d[12] = (uint32_t)st.st_ino;
    return 1;
}
SFN(k_GetPrivateProfileStringW)
{
    char *app = narrow(a[0]), *key = narrow(a[1]), *def = narrow(a[2]), *file = narrow(a[5]), *out = lalloc(a[4] + 1, 1);
    uint32_t args[6] = { G(app), G(key), G(def), G(out), a[4], G(file) };
    uint64_t r = k_GetPrivateProfileStringA(args);
    if (a[4]) widen(P(a[3]), out, a[4]);
    lfree(app); lfree(key); lfree(def); lfree(file); lfree(out);
    return r;
}
SFN(k_WritePrivateProfileStringW)
{
    char *app = narrow(a[0]), *key = narrow(a[1]), *val = narrow(a[2]), *file = narrow(a[3]);
    uint32_t args[4] = { G(app), G(key), G(val), G(file) };
    uint64_t r = k_WritePrivateProfileStringA(args);
    lfree(app); lfree(key); lfree(val); lfree(file);
    return r;
}

SFN(k_GetSystemDirectoryW) { static const char dir[] = "C:\\WINDOWS\\system32"; if (a[1] < sizeof dir) return sizeof dir; widen(P(a[0]), dir, a[1]); return sizeof dir - 1; }
SFN(k_GetTickCount64) { struct timespec t; (void)a; clock_gettime(CLOCK_MONOTONIC, &t); return (uint64_t)t.tv_sec * 1000 + (uint64_t)t.tv_nsec / 1000000; }
SFN(k_Language) { (void)a; return 0x409; }
SFN(k_GlobalAlloc) { return G(lalloc(a[1] ? a[1] : 1, a[0] & 0x40)); }
SFN(k_GlobalFree) { if (a[0]) lfree(P(a[0])); return 0; }
SFN(k_identity1) { return a[0]; }
SFN(k_GetModuleInformation)                    /* { base, size, entry point }: known for the game itself */
{
    if (a[1] && a[1] != image_base) { set_err(6); return 0; }
    uint32_t *d = P(a[2]); const uint8_t *img = P(image_base); uint32_t pe = *(const uint32_t *)(img + 0x3c);
    d[0] = image_base; d[1] = image_size; d[2] = image_base + *(const uint32_t *)(img + pe + 0x28);
    return 1;
}
SFN(k_AcquireSRWShared) { uint32_t *l = P(a[0]); while (!__sync_bool_compare_and_swap(l, 0, 1)) sched_yield(); return 0; }   /* readers take it exclusively: correct, only slower */
SFN(k_invalid) { (void)a; set_err(50); return INVALID; }
/* Snapshots of threads and processes are empty: a hooking library that wants to pause other threads finds none. */
/* ---- file mappings (written from Microsoft's documentation of CreateFileMapping, OpenFileMapping and MapViewOfFile) ----
 * A mapping here is a block of the game's memory: named ones are found again by name, which is how a plugin shares
 * data between its own libraries; one made from a file holds a copy of the file and is not written back. */
static struct mapping { char name[128]; uint8_t *mem; uint64_t size; } mappings[64];
static int nmappings;
static pthread_mutex_t mapping_lock = PTHREAD_MUTEX_INITIALIZER;
#define MAPPING_BASE 0x6d000000u
static int mapping_named(const char *name) { for (int i = 0; i < nmappings; i++) if (*mappings[i].name && !strcasecmp(mappings[i].name, name)) return i; return -1; }
static int mapping_free(void) { for (int i = 0; i < nmappings; i++) if (!mappings[i].mem) return i; return -1; }   /* a slot whose view was unmapped */
SFN(k_CreateFileMappingA)
{
    const char *name = a[5] ? P(a[5]) : ""; uint64_t size = (uint64_t)a[3] << 32 | a[4];
    pthread_mutex_lock(&mapping_lock);
    int i = *name ? mapping_named(name) : -1; uint32_t r = 0;
    if (i >= 0) { set_err(183); r = MAPPING_BASE + i; }                    /* exists already: the same one, as Windows does */
    else if (nmappings < 64 || mapping_free() >= 0) {
        struct handle *f = a[0] != INVALID ? get_handle(a[0], H_FILE) : NULL; struct stat st;
        if (f && !fstat(f->fd, &st) && (!size || size > (uint64_t)st.st_size)) { if (!size) size = st.st_size; }
        if (a[0] != INVALID && !f) set_err(6);
        else if (!size || size > (1u << 30)) set_err(87);
        else {
            uint8_t *mem = lalloc(size, 1);
            if (!mem) set_err(8);
            else {
                if (f) { uint64_t done = 0; ssize_t n; while (done < size && (n = pread(f->fd, mem + done, size - done, done)) > 0) done += n; }
                i = mapping_free() >= 0 ? mapping_free() : nmappings++; snprintf(mappings[i].name, sizeof mappings[i].name, "%s", name); mappings[i].mem = mem; mappings[i].size = size;
                set_err(0); r = MAPPING_BASE + i;
            }
        }
    } else set_err(8);
    pthread_mutex_unlock(&mapping_lock);
    if (trace) LOG("  CreateFileMappingA(\"%s\", %llu bytes) -> %#x", name, (unsigned long long)size, r);
    return r;
}
SFN(k_OpenFileMappingA)
{
    pthread_mutex_lock(&mapping_lock);
    int i = a[2] ? mapping_named(P(a[2])) : -1;
    pthread_mutex_unlock(&mapping_lock);
    if (i < 0) { set_err(2); return 0; }
    return MAPPING_BASE + i;
}
SFN(k_MapViewOfFile)
{
    uint32_t i = a[0] - MAPPING_BASE; uint64_t off = (uint64_t)a[2] << 32 | a[3];
    if (i >= (uint32_t)nmappings || off + a[4] > mappings[i].size) { set_err(i >= (uint32_t)nmappings ? 6 : 87); return 0; }
    return G(mappings[i].mem + off);
}
SFN(k_UnmapViewOfFile)                         /* a named block stays, since other views may still look at it; a nameless one is given back */
{
    pthread_mutex_lock(&mapping_lock);
    for (int i = 0; i < nmappings; i++)
        if (mappings[i].mem && G(mappings[i].mem) == a[0] && !*mappings[i].name) { lfree(mappings[i].mem); mappings[i].mem = NULL; mappings[i].size = 0; break; }
    pthread_mutex_unlock(&mapping_lock);
    return 1;
}
uint64_t k_ResolveDelayLoadedAPI(uint32_t *a);
SFN(k_CreateFileMappingW)
{
    uint32_t b[6]; memcpy(b, a, sizeof b); char *name = NULL;
    if (a[5]) { const uint16_t *w = P(a[5]); size_t n = 0; while (w[n]) n++; name = lalloc(n + 1, 0); for (size_t k = 0; k <= n; k++) name[k] = w[k] < 0x80 ? (char)w[k] : '?'; b[5] = G(name); }
    uint64_t r = k_CreateFileMappingA(b);
    if (name) lfree(name);
    return r;
}
SFN(u_IntersectRect)                           /* (out, a, b): the overlap of two rectangles; empty gives zeros and FALSE */
{
    int32_t *o = P(a[0]), *x = P(a[1]), *y = P(a[2]);
    int32_t l = x[0] > y[0] ? x[0] : y[0], t = x[1] > y[1] ? x[1] : y[1], r = x[2] < y[2] ? x[2] : y[2], b = x[3] < y[3] ? x[3] : y[3];
    if (l >= r || t >= b) { o[0] = o[1] = o[2] = o[3] = 0; return 0; }
    o[0] = l; o[1] = t; o[2] = r; o[3] = b; return 1;
}


/* Wait for one or all of several objects, by asking each in turn (Microsoft's documentation of WaitForMultipleObjects). */
SFN(k_WaitForMultipleObjects)
{
    uint32_t n = a[0], *h = P(a[1]), all = a[2], ms = a[3], waited = 0;
    if (!n || n > 64) { set_err(87); return INVALID; }
    if (all) {
        for (uint32_t i = 0; i < n; i++) { uint32_t args[2] = { h[i], ms }; uint32_t r = (uint32_t)k_WaitForSingleObject(args); if (r) return r; }
        return 0;
    }
    for (;;) {
        for (uint32_t i = 0; i < n; i++) { uint32_t args[2] = { h[i], 0 }; uint32_t r = (uint32_t)k_WaitForSingleObject(args); if (!r) return i; if (r == INVALID) return INVALID; }
        if (ms != INVALID && waited >= ms) return 0x102;
        usleep(2000); waited += 2;
    }
}
/* Watching a folder for changes: accepted, and no change is ever reported. A plugin that reloads files when they
 * change on disk then simply never does. */
SFN(k_ReadDirectoryChangesW) { if (a[5]) *(uint32_t *)P(a[5]) = 0; return 1; }
SFN(k_GetFileAttributesExA)
{
    char path[PATH_MAX * 2]; struct stat st;
    loader_host_path(P(a[0]), path, 0);
    if (stat(path, &st)) { set_err(2); return 0; }
    uint32_t *d = P(a[2]);
    uint64_t ft = (st.st_mtime + 11644473600ull) * 10000000ull;
    d[0] = S_ISDIR(st.st_mode) ? 0x10 : 0x80;
    memcpy(&d[1], &ft, 8); memcpy(&d[3], &ft, 8); memcpy(&d[5], &ft, 8);
    d[7] = (uint64_t)st.st_size >> 32; d[8] = (uint32_t)st.st_size;
    return 1;
}
/* dbghelp: only asked for when a plugin writes its own crash report; there are no Windows symbols to give it. */
SFN(k_SymFalse) { (void)a; set_err(50); return 0; }
SFN(k_SymSetOptions) { return a[0]; }
SFN(k_SymCleanup) { (void)a; return 1; }
SFN(k_Snapshot) { (void)a; uint32_t args[4] = { 0, 1, 1, 0 }; return k_CreateEventA(args); }
SFN(k_NoMore) { (void)a; set_err(18); return 0; }
/* Module32First/Next: the libraries loaded from files, in load order. Mod Loader walks this list to find CLEO's
 * plugins and point their file calls at the mod folders; without it scripts never found settings files kept there.
 * MODULEENTRY32: size, id, process, two counts, base, size, handle, name[256], path[260] (wide: the same in WCHAR). */
static __thread int snap_at;
static int module_entry(uint32_t out, int wide)
{
    uint32_t bases[128]; int n = module_list(bases, 128);
    if (n > 128) n = 128;
    if (snap_at >= n) { set_err(18); return 0; }
    uint32_t base = bases[snap_at++], *e = P(out);
    const char *rel = module_file_name(base); if (!rel) rel = "";
    const char *leaf = strrchr(rel, '\\'); leaf = leaf ? leaf + 1 : rel;
    char full[300]; snprintf(full, sizeof full, "C:\\GTASA\\%s", rel);
    e[1] = 1; e[2] = (uint32_t)getpid(); e[3] = e[4] = 1; e[5] = base; e[6] = module_size(base); e[7] = base;
    if (wide) { widen((uint16_t *)(e + 8), leaf, 256); widen((uint16_t *)(e + 8) + 256, full, 260); }
    else { snprintf((char *)(e + 8), 256, "%s", leaf); snprintf((char *)(e + 8) + 256, 260, "%.259s", full); }
    return 1;
}
SFN(k_Module32First) { snap_at = 0; return module_entry(a[1], 0); }
SFN(k_Module32Next) { return module_entry(a[1], 0); }
SFN(k_Module32FirstW) { snap_at = 0; return module_entry(a[1], 1); }
SFN(k_Module32NextW) { return module_entry(a[1], 1); }
/* The thread list holds the calling thread only, which is the one a caller never needs to pause. */
SFN(k_Thread32First) { uint32_t *e = P(a[1]); e[1] = 0; e[2] = teb()[9]; e[3] = (uint32_t)getpid(); e[4] = 8; e[5] = e[6] = 0; return 1; }
SFN(k_declined) { (void)a; set_err(50); return 0; }
SFN(u_CallWindowProcW) { return guest_call(a[0], 4, a[1], a[2], a[3], a[4]); }
SFN(u_CharLowerBuffW) { uint16_t *w = P(a[0]); for (uint32_t i = 0; i < a[1]; i++) if (w[i] < 0x80) w[i] = (uint16_t)tolower(w[i]); return a[1]; }
SFN(u_CharUpperW)
{
    if (a[0] < 0x10000) return a[0] < 0x80 ? (uint32_t)toupper((int)a[0]) : a[0];
    for (uint16_t *w = P(a[0]); *w; w++) if (*w < 0x80) *w = (uint16_t)toupper(*w);
    return a[0];
}
SFN(u_IsCharAlphaW) { uint32_t c = a[0] & 0xffff; return c < 0x80 ? isalpha((int)c) != 0 : c >= 0xc0; }
SFN(u_GetSystemMetrics)
{
    const SDL_DisplayMode *m = SDL_GetDesktopDisplayMode(SDL_GetPrimaryDisplay());
    switch (a[0]) { case 0: case 78: return m ? (uint32_t)m->w : 1920; case 1: case 79: return m ? (uint32_t)m->h : 1080; case 80: return 1; }
    return 0;
}
SFN(o_VariantInit) { memset(P(a[0]), 0, 16); return 0; }
SFN(o_CoTaskMemAlloc) { return G(lalloc(a[0] ? a[0] : 1, 0)); }
SFN(s_SHGetFolderPathW) { widen(P(a[4]), "C:\\Documents", 260); return 0; }
SFN(a_CryptAcquireContext) { *(uint32_t *)P(a[0]) = 1; return 1; }
SFN(a_CryptGenRandom) { FILE *f = fopen("/dev/urandom", "rb"); int ok = f && fread(P(a[2]), 1, a[1], f) == a[1]; if (f) fclose(f); return ok; }
SFN(m_no_device) { (void)a; return 2; }       /* MMSYSERR_BADDEVICEID: no microphone or wave output through this route */



/* ---- a native Linux program in place of a Windows one --------------------------------------
 * When a plugin starts NAME.exe and an executable file NAME lies beside it, that Linux program is started instead,
 * so a plugin can ship one helper for each system and stay the same itself. The command line is split the way
 * Windows programs split theirs, and arguments that are Windows paths (C:\..., also after an =) become host paths.
 * Returns the process id, or 0 when there is no native file or it could not be started. */
static pid_t start_native(const char *exe_host, const char *cmd, const char *cwd_host)
{
    char native[PATH_MAX]; struct stat st; size_t n = strlen(exe_host);
    if (n < 5 || strcasecmp(exe_host + n - 4, ".exe")) return 0;
    snprintf(native, sizeof native, "%.*s", (int)(n - 4), exe_host);
    if (stat(native, &st) || !S_ISREG(st.st_mode)) return 0;
    if (access(native, X_OK)) { LOG("%s is there but is not marked executable (chmod +x), so the Windows one is used", native); return 0; }
    /* split: spaces separate, "..." keeps spaces, \" is a quote; the first piece is the program */
    char **argv = malloc(sizeof *argv * (strlen(cmd) / 2 + 3)); int argc = 0; const char *s = cmd;
    while (*s) {
        while (*s == ' ' || *s == '\t') s++;
        if (!*s) break;
        char *arg = malloc(strlen(s) + 1), *o = arg; int quoted = 0;
        for (; *s && (quoted || (*s != ' ' && *s != '\t')); s++) {
            if (*s == '\\' && s[1] == '"') { *o++ = '"'; s++; }
            else if (*s == '"') quoted = !quoted;
            else *o++ = *s;
        }
        *o = 0;
        if (argc) {                                             /* a Windows path, alone or after "name=" */
            char *v = arg, *eq = strchr(arg, '=');
            if (eq && eq[1] && eq[2] == ':' && (eq[3] == '\\' || eq[3] == '/')) v = eq + 1;
            if (v[0] && v[1] == ':' && (v[2] == '\\' || v[2] == '/')) {
                char host[PATH_MAX], *full; loader_host_path(v, host, 0);
                if (access(host, F_OK)) loader_host_path(v, host, 1);      /* not there yet: where it would be written */
                if (asprintf(&full, "%.*s%s", (int)(v - arg), arg, host) > 0) { free(arg); arg = full; }
            }
        }
        argv[argc++] = arg;
    }
    if (!argc) { free(argv); return 0; }
    free(argv[0]); argv[0] = strdup(native); argv[argc] = NULL;
    int fail[2]; if (pipe2(fail, O_CLOEXEC)) fail[0] = fail[1] = -1;
    pid_t pid = fork();
    if (pid == 0) {
        prctl(PR_SET_PDEATHSIG, SIGTERM);                       /* the helper ends when the game does */
        if (cwd_host && *cwd_host && chdir(cwd_host)) { }
        unsetenv("LD_PRELOAD");
        execv(native, argv);
        int e = errno; if (write(fail[1], &e, sizeof e)) { }
        _exit(127);
    }
    if (fail[1] >= 0) close(fail[1]);
    int e = 0, started = pid > 0 && (fail[0] < 0 || read(fail[0], &e, sizeof e) <= 0);
    if (fail[0] >= 0) close(fail[0]);
    if (started) {                                              /* started, but a program whose libraries are missing ends at once with 127 */
        int status; usleep(150000);
        if (waitpid(pid, &status, WNOHANG) == pid) {
            if (WIFEXITED(status) && WEXITSTATUS(status) == 127) { started = 0; e = ENOEXEC; pid = -1; }
            else { for (int i = 0; i < argc; i++) free(argv[i]); free(argv); return -(WIFEXITED(status) ? WEXITSTATUS(status) : 1) - 1000; }   /* ran and ended already */
        }
    } else if (pid > 0) waitpid(pid, NULL, 0);
    if (!started) LOG("%s could not be started (%s), so the Windows one is used", native, e == ENOEXEC && pid < 0 ? "it ended at once; a library it needs is probably missing or too old, run it in a terminal to see" : strerror(e ? e : ECHILD));
    else { LOG("started the Linux program %s as process %d", native, (int)pid); for (int i = 1; i < argc; i++) LOG("  argument %s", argv[i]); }
    for (int i = 0; i < argc; i++) free(argv[i]);
    free(argv);
    return started ? pid : 0;
}

/* ---- starting another Windows program: a second copy of the loader runs it ---- */
SFN(k_CreateProcessW)                          /* (app, cmdline, ..., cwd, startup info, process info out) */
{
    const uint16_t *wcmd = a[1] ? P(a[1]) : a[0] ? P(a[0]) : NULL;
    if (!wcmd) { set_err(87); return 0; }
    int wn = (int)wlen(wcmd); char *cmd = malloc(3 * (size_t)wn + 1);
    cmd[loader_wide_to_utf8(wcmd, wn, (uint8_t *)cmd, 3 * wn)] = 0;
    char win[520], host[PATH_MAX]; const char *s = cmd; size_t o = 0;
    if (a[0]) { const uint16_t *w = P(a[0]); for (; w[o] && o < 519; o++) win[o] = (char)w[o]; }
    else if (*s == '"') { for (s++; *s && *s != '"' && o < 519; s++) win[o++] = *s; }
    else for (; *s && *s != ' ' && o < 519; s++) win[o++] = *s;
    win[o] = 0;
    loader_host_path(win, host, 0);
    if (access(host, R_OK)) { LOG("CreateProcess: %s is not there", win); free(cmd); set_err(2); return 0; }
    {
        char cwd[PATH_MAX] = "", cwin[520]; size_t c = 0;
        if (a[7]) { const uint16_t *w = P(a[7]); for (; w[c] && c < 519; c++) cwin[c] = (char)w[c]; cwin[c] = 0; loader_host_path(cwin, cwd, 0); }
        else { snprintf(cwd, sizeof cwd, "%s", host); char *sl = strrchr(cwd, '/'); if (sl) *sl = 0; }
        pid_t np = start_native(host, cmd, cwd);
        if (np) {
            uint32_t *pi = P(a[9]); free(cmd);
            if (np < 0) { pi[0] = sync_process_ended((uint32_t)(-np - 1000)); pi[1] = 0; pi[2] = pi[3] = 0; return 1; }   /* it ran and has ended */
            pi[0] = sync_process_handle(np, 1); pi[1] = 0; pi[2] = pi[3] = (uint32_t)np;
            return 1;
        }
    }
    char *env_cmd, *env_dir, *env_parent; int n = 0;
    if (asprintf(&env_cmd, "SA_CMDLINE=%s", cmd) < 0 || asprintf(&env_dir, "SA_GAME_DIR=%s", game_dir) < 0 ||
        asprintf(&env_parent, "SA_PARENT_PID=%d", (int)getpid()) < 0) { free(cmd); set_err(8); return 0; }   /* the helper ends when the game does */
    extern char **environ; while (environ[n]) n++;
    char **envp = malloc(sizeof *envp * (size_t)(n + 4));
    memcpy(envp, environ, sizeof *envp * (size_t)n); envp[n] = env_cmd; envp[n + 1] = env_dir; envp[n + 2] = env_parent; envp[n + 3] = NULL;
    char *argv[] = { "gta_sa", host, NULL };
    pid_t pid = fork();
    if (pid == 0) {
        execve("/proc/self/exe", argv, envp);
        _exit(127);
    }
    free(envp); free(env_cmd); free(env_dir); free(env_parent);
    if (pid < 0) { free(cmd); set_err(8); return 0; }
    LOG("started %s as process %d", cmd, (int)pid);
    free(cmd);
    uint32_t *pi = P(a[9]);
    pi[0] = sync_process_handle(pid, 0); pi[1] = 0; pi[2] = pi[3] = (uint32_t)pid;
    return 1;
}
SFN(k_GetProcessId) { int pid = sync_process_pid(a[0]); return pid ? (uint32_t)pid : (uint32_t)getpid(); }

/* ---- clipboard: text only, through SDL ------------------------------------ */
static void *clip_block;                      /* what the last GetClipboardData returned */
SFN(u_GetClipboardData)                        /* 1 = text, 13 = wide text; the "global memory handle" is the pointer itself */
{
    if (a[0] != 1 && a[0] != 13) return 0;
    char *text = SDL_GetClipboardText();
    if (!text || !*text) { SDL_free(text); return 0; }
    size_t n = strlen(text);
    if (clip_block) lfree(clip_block);
    if (a[0] == 1) { clip_block = lalloc(n + 1, 1); memcpy(clip_block, text, n); }
    else {
        uint16_t *w = clip_block = lalloc(2 * (n + 1), 1); size_t o = 0;
        for (size_t i = 0; i < n;) {                        /* UTF-8 to UTF-16, basic plane */
            uint32_t c = (uint8_t)text[i++]; int more = c >= 0xf0 ? 3 : c >= 0xe0 ? 2 : c >= 0xc0 ? 1 : 0;
            if (more) c &= 0x3f >> more;
            for (; more && i < n; more--) c = c << 6 | ((uint8_t)text[i++] & 0x3f);
            w[o++] = c < 0x10000 ? (uint16_t)c : '?';
        }
    }
    SDL_free(text);
    return G(clip_block);
}
SFN(u_SetClipboardData)
{
    if (!a[1] || (a[0] != 1 && a[0] != 13)) return 0;
    if (a[0] == 1) SDL_SetClipboardText(P(a[1]));
    else {
        const uint16_t *w = P(a[1]); size_t n = wlen(w); char *out = malloc(3 * n + 1); size_t o = 0;
        for (size_t i = 0; i < n; i++) {
            uint32_t c = w[i];
            if (c < 0x80) out[o++] = (char)c;
            else if (c < 0x800) { out[o++] = (char)(0xc0 | c >> 6); out[o++] = (char)(0x80 | (c & 0x3f)); }
            else { out[o++] = (char)(0xe0 | c >> 12); out[o++] = (char)(0x80 | (c >> 6 & 0x3f)); out[o++] = (char)(0x80 | (c & 0x3f)); }
        }
        out[o] = 0; SDL_SetClipboardText(out); free(out);
    }
    return a[1];
}

/* ---- path helpers (shlwapi, shell32) ----------------------------------- */
SFN(s_PathRemoveFileSpecW)
{
    uint16_t *p = P(a[0]), *cut = NULL;
    for (uint16_t *c = p; *c; c++) if (*c == '\\' || *c == '/') cut = c;
    if (!cut) return 0;
    *(cut == p || cut[-1] == ':' ? cut + 1 : cut) = 0;
    return 1;
}
SFN(s_PathRenameExtensionW)
{
    uint16_t *p = P(a[0]), *dot = NULL;
    for (uint16_t *c = p; *c; c++) { if (*c == '.') dot = c; else if (*c == '\\' || *c == '/') dot = NULL; }
    wcpy(dot ? dot : p + wlen(p), P(a[1]));
    return 1;
}
SFN(s_PathAppendW)
{
    uint16_t *p = P(a[0]); const uint16_t *more = P(a[1]); size_t n = wlen(p);
    while (*more == '\\') more++;
    if (n && p[n - 1] != '\\') p[n++] = '\\';
    wcpy(p + n, more);
    return 1;
}
SFN(s_PathAppendA)
{
    char *p = P(a[0]); const char *more = P(a[1]); size_t n = strlen(p);
    while (*more == '\\') more++;
    if (n && p[n - 1] != '\\') p[n++] = '\\';
    strcpy(p + n, more);
    return 1;
}
SFN(s_PathCombineA)
{
    char tmp[1040] = "";
    if (a[1]) snprintf(tmp, 520, "%s", (char *)P(a[1]));
    if (a[2]) {
        const char *more = P(a[2]);
        if (more[0] && (more[1] == ':' || more[0] == '\\')) snprintf(tmp, 520, "%s", more);      /* already rooted */
        else { size_t n = strlen(tmp); if (n && tmp[n - 1] != '\\') tmp[n++] = '\\'; snprintf(tmp + n, 520, "%s", more); }
    }
    if (!a[0]) return 0;
    strcpy(P(a[0]), tmp);
    return a[0];
}
SFN(s_CommandLineToArgvW)                     /* one argument: the program itself */
{
    const uint16_t *cmd = a[0] ? P(a[0]) : P((uint32_t)k_GetCommandLineW(NULL));
    size_t n = wlen(cmd);
    uint32_t *block = lalloc(8 + 2 * (n + 1), 1);
    uint16_t *s = (uint16_t *)(block + 2); size_t o = 0;
    for (size_t i = 0; i < n; i++) if (cmd[i] != '"') s[o++] = cmd[i];
    block[0] = G(s); block[1] = 0;
    if (a[1]) *(uint32_t *)P(a[1]) = 1;
    return G(block);
}
SFN(s_SHGetFolderPathA) { strcpy(P(a[4]), "C:\\Documents"); return 0; }

/* ---- small answers ---------------------------------------------------- */
SFN(k_identity) { return a[0]; }
SFN(b_fail) { (void)a; return 0xc00000bbu; }   /* STATUS_NOT_SUPPORTED: no hashing service yet */
SFN(k_CreateSemaphoreW) { return k_CreateSemaphoreA(a); }
SFN(k_InitCSSpin) { k_InitializeCriticalSection(a); return 1; }
SFN(k_CreateActCtxW) { return INVALID; }      /* no visual-style contexts */
SFN(k_GetProcessHeap) { return 0x00a50000; }
SFN(k_GetStartupInfoW) { memset(P(a[0]), 0, 68); *(uint32_t *)P(a[0]) = 68; return 0; }
SFN(k_InitializeSListHead) { memset(P(a[0]), 0, 8); return 0; }
SFN(u_MessageBoxW)
{
    char *text = narrow(a[1]), *title = narrow(a[2]);
    LOG("MessageBox \"%s\": %s", title ? title : "", text ? text : "");
    lfree(text); lfree(title);
    return 1;
}
SFN(u_DialogBoxParamW) { LOG("a plugin wanted to show a dialog; dialogs are not available, answered as cancelled"); return 2; }
SFN(u_EnumDisplaySettingsW)                   /* only the current mode */
{
    if (a[1] != 0xffffffffu && a[1] != 0xfffffffeu && a[1] != 0) return 0;
    uint8_t *dm = P(a[2]);
    const SDL_DisplayMode *m = SDL_GetDesktopDisplayMode(SDL_GetPrimaryDisplay());
    *(uint32_t *)(dm + 72) = 0x5c0000;                      /* bits per pixel, width, height, frequency are valid */
    *(uint32_t *)(dm + 168) = 32; *(uint32_t *)(dm + 172) = m ? m->w : 1920; *(uint32_t *)(dm + 176) = m ? m->h : 1080;
    *(uint32_t *)(dm + 184) = m && m->refresh_rate > 1 ? (uint32_t)(m->refresh_rate + 0.5f) : 60;
    return 1;
}

#define K "KERNEL32.dll"
#define U "USER32.dll"
#define SL "SHLWAPI.dll"
#define SH "SHELL32.dll"
const struct import_def extra_defs[] = {
    {K,"LoadLibraryW",1,k_LoadLibraryW}, {K,"LoadLibraryExA",3,k_LoadLibraryExA}, {K,"LoadLibraryExW",3,k_LoadLibraryExW},
    {K,"GetModuleHandleW",1,k_GetModuleHandleW}, {K,"GetModuleHandleExW",3,k_GetModuleHandleExW},
    {K,"GetModuleFileNameW",3,k_GetModuleFileNameW}, {K,"GetCommandLineW",0,k_GetCommandLineW},
    {K,"SetFilePointerEx",5,k_SetFilePointerEx}, {K,"GetFileSizeEx",2,k_GetFileSizeEx}, {K,"FindFirstFileExA",6,k_FindFirstFileExA},
    {K,"GetPrivateProfileIntA",4,k_GetPrivateProfileIntA}, {K,"GetPrivateProfileIntW",4,k_GetPrivateProfileIntW},
    {K,"GetPrivateProfileSectionW",4,k_GetPrivateProfileSectionW}, {K,"GetPrivateProfileSectionA",4,k_GetPrivateProfileSectionA},
    {K,"FlushInstructionCache",3,one}, {K,"CreateSemaphoreW",4,k_CreateSemaphoreW},
    {K,"CreateActCtxW",1,k_CreateActCtxW}, {K,"ActivateActCtx",2,zero}, {K,"DeactivateActCtx",2,one}, {K,"ReleaseActCtx",1,zero},
    {K,"GetConsoleCP",0,zero}, {K,"GetConsoleMode",2,zero}, {K,"WriteConsoleW",5,zero}, {K,"ReadConsoleW",5,zero},
    {K,"GetProcessHeap",0,k_GetProcessHeap}, {K,"IsDebuggerPresent",0,zero}, {K,"GetStartupInfoW",1,k_GetStartupInfoW},
    {K,"InitializeSListHead",1,k_InitializeSListHead}, {K,"InterlockedFlushSList",1,zero},
    {K,"EncodePointer",1,k_identity}, {K,"DecodePointer",1,k_identity}, {K,"InitializeCriticalSectionAndSpinCount",2,k_InitCSSpin},
    {K,"FindFirstFileExW",6,k_FindFirstFileExW}, {K,"FindNextFileW",2,k_FindNextFileW},
    {K,"GetCurrentDirectoryW",2,k_GetCurrentDirectoryW}, {K,"SetCurrentDirectoryW",1,k_SetCurrentDirectoryW},
    {K,"GetFullPathNameW",4,k_GetFullPathNameW}, {K,"GetDriveTypeW",1,k_Three}, {K,"SetEnvironmentVariableW",2,one},
    {K,"EnumSystemLocalesW",2,one}, {K,"LCMapStringEx",9,k_LCMapStringEx}, {K,"InitializeCriticalSectionEx",3,k_InitCSEx},
    {K,"CopyFileA",3,k_CopyFileA}, {K,"MoveFileA",2,k_MoveFileA}, {K,"RemoveDirectoryA",1,k_RemoveDirectoryA},
    {K,"SetFileAttributesA",2,k_SetFileAttributesA}, {K,"GetPrivateProfileStringA",6,k_GetPrivateProfileStringA},
    {K,"WritePrivateProfileStringA",4,k_WritePrivateProfileStringA},
    {K,"FlsAlloc",1,k_FlsAlloc}, {K,"FlsGetValue",1,k_FlsGetValue}, {K,"FlsSetValue",2,k_FlsSetValue}, {K,"FlsFree",1,k_FlsFree},
    {K,"AddVectoredExceptionHandler",2,one}, {K,"RemoveVectoredExceptionHandler",1,one},
    {K,"CreateWaitableTimerW",3,k_WaitableTimer}, {K,"SetWaitableTimer",6,one}, {K,"CreateTimerQueueTimer",7,zero},
    {K,"MoveFileW",2,k_MoveFileW}, {K,"GetModuleHandleExA",3,k_GetModuleHandleExA}, {K,"GetConsoleOutputCP",0,zero},
    {K,"ReleaseSRWLockExclusive",1,k_ReleaseSRW}, {K,"AcquireSRWLockExclusive",1,k_AcquireSRW}, {K,"TryAcquireSRWLockExclusive",1,k_TryAcquireSRW},
    {K,"SwitchToThread",0,k_SwitchToThread}, {K,"FormatMessageA",7,zero}, {K,"GetLocaleInfoEx",4,zero},
    {K,"FindFirstFileW",2,k_FindFirstFileW}, {K,"GetFileAttributesW",1,k_GetFileAttributesW}, {K,"GetFileAttributesExW",3,k_GetFileAttributesExW},
    {K,"CreateFile2",5,k_CreateFile2}, {K,"AreFileApisANSI",0,one}, {K,"GetFileInformationByHandleEx",4,zero},
    {K,"RtlCaptureStackBackTrace",4,zero}, {K,"InitOnceBeginInitialize",4,k_InitOnceBegin}, {K,"InitOnceComplete",3,k_InitOnceComplete},
    {K,"GetSystemTimePreciseAsFileTime",1,k_GetSystemTimeAsFileTime}, {K,"WakeAllConditionVariable",1,k_WakeCond}, {K,"WakeConditionVariable",1,k_WakeCond}, {K,"SleepConditionVariableCS",3,k_SleepCondCS},
    {K,"SleepConditionVariableSRW",4,k_SleepCondSRW}, {K,"GlobalMemoryStatusEx",1,k_GlobalMemoryStatusEx},
    {U,"FillRect",3,one}, {U,"InvalidateRect",3,one}, {U,"EndPaint",2,one}, {U,"BeginPaint",2,zero}, {U,"IsWindow",1,one},
    {U,"MonitorFromWindow",2,u_MonitorFromWindow}, {U,"GetMonitorInfoW",2,u_GetMonitorInfoW},
    {"GDI32.dll","GetStockObject",1,zero},
    {"COMCTL32.dll","#410",4,zero}, {"COMCTL32.dll","#412",3,zero}, {"COMCTL32.dll","#413",4,zero},   /* window subclassing: declined */
    {"d3dx9_43.dll","D3DXCreateTextureFromFileExA",14,x_CreateTextureFromFileExA}, {"d3dx9_43.dll","D3DXCreateTextureFromFileA",3,x_CreateTextureFromFileA},
    {"windowscodecs.dll","WICCreateImagingFactory_Proxy",2,fail_hresult},
    {"d3dx9_43.dll","D3DXCreateTextureFromResourceExW",15,x_CreateTextureFromResource},
    {"d3dx9_43.dll","D3DXGetImageInfoFromResourceW",3,fail_hresult3}, {"d3dx9_43.dll","D3DXCreateEffectFromResourceW",9,x_CreateEffectFromResource},
    {K,"CopyFileW",3,k_CopyFileW}, {K,"CreateDirectoryW",2,k_CreateDirectoryW}, {K,"DeleteFileW",1,k_DeleteFileW}, {K,"MoveFileExW",3,k_MoveFileW},
    {K,"CompareFileTime",2,k_CompareFileTime}, {K,"FileTimeToLocalFileTime",2,k_CopyFileTime}, {K,"FileTimeToSystemTime",2,k_FileTimeToSystemTime},
    {K,"ExpandEnvironmentStringsW",3,k_CopyStringW3}, {K,"GetShortPathNameW",3,k_GetShortPathNameW},
    {K,"GetEnvironmentVariableA",3,k_NoVariable}, {K,"GetEnvironmentVariableW",3,k_NoVariable}, {K,"GetDllDirectoryA",2,zero},
    {K,"GetFileInformationByHandle",2,k_GetFileInformationByHandle}, {K,"GetPrivateProfileStringW",6,k_GetPrivateProfileStringW},
    {K,"WritePrivateProfileStringW",4,k_WritePrivateProfileStringW}, {K,"GetProcessId",1,k_GetProcessId},
    {K,"GetSystemDirectoryW",2,k_GetSystemDirectoryW}, {K,"GetTickCount64",0,k_GetTickCount64}, {K,"GetUserDefaultUILanguage",0,k_Language},
    {K,"GlobalAlloc",2,k_GlobalAlloc}, {K,"GlobalFree",1,k_GlobalFree}, {K,"GlobalLock",1,k_identity1}, {K,"GlobalUnlock",1,one},
    {K,"K32GetModuleInformation",4,k_GetModuleInformation}, {K,"K32EnumProcessModules",4,k_EnumProcessModules}, {K,"EnumProcessModules",4,k_EnumProcessModules},
    {K,"AcquireSRWLockShared",1,k_AcquireSRWShared}, {K,"ReleaseSRWLockShared",1,k_ReleaseSRW}, {K,"SetEvent",1,k_SetEvent},
    {K,"DisableThreadLibraryCalls",1,one}, {K,"SetThreadStackGuarantee",1,one}, {K,"FormatMessageW",7,zero},
    /* other processes, thread inspection and job objects: declined */
    {K,"CreateFileMappingW",6,k_CreateFileMappingW}, {K,"IsBadStringPtrA",2,zero}, {K,"IsBadStringPtrW",2,zero},
    {K,"DelayLoadFailureHook",2,zero}, {K,"ResolveDelayLoadedAPI",6,k_ResolveDelayLoadedAPI}, {U,"IntersectRect",3,u_IntersectRect},
    {"ole32.dll","CreateStreamOnHGlobal",3,fail_hresult},
    /* What a real d3dx9 library imports but only uses for fonts, for compiling shader source and for .x files: answered
     * with "failed", so that those of its functions fail cleanly and the rest (effects, textures, maths) works. */
    {"d3dcompiler_43.dll","D3DCompile",11,fail_hresult}, {"d3dcompiler_43.dll","D3DDisassemble",5,fail_hresult}, {"d3dcompiler_43.dll","D3DPreprocess",7,fail_hresult},
    {"d3dxof.dll","DirectXFileCreate",1,fail_hresult},
    {"GDI32.dll","CreateFontIndirectW",1,zero}, {"GDI32.dll","GetCharacterPlacementW",6,zero}, {"GDI32.dll","GetCurrentObject",2,zero},
    {"GDI32.dll","GetGlyphOutlineW",7,zero}, {"GDI32.dll","GetObjectW",3,zero}, {"GDI32.dll","GetOutlineTextMetricsW",3,zero},
    {"GDI32.dll","GetTextExtentExPointW",7,zero}, {"GDI32.dll","GetTextMetricsA",2,zero}, {"GDI32.dll","ScriptBreak",4,fail_hresult},
    {K,"CreateFileMappingA",6,k_CreateFileMappingA}, {K,"OpenFileMappingA",3,k_OpenFileMappingA}, {K,"MapViewOfFile",5,k_MapViewOfFile},
    {K,"UnmapViewOfFile",1,k_UnmapViewOfFile}, {K,"WaitForMultipleObjects",4,k_WaitForMultipleObjects}, {K,"ReadDirectoryChangesW",8,k_ReadDirectoryChangesW},
    {K,"GetFileAttributesExA",3,k_GetFileAttributesExA}, {K,"Module32First",2,k_Module32First}, {K,"Module32Next",2,k_Module32Next},
    {"dbghelp.dll","SymInitialize",3,k_SymFalse}, {"dbghelp.dll","StackWalk64",9,k_SymFalse}, {"dbghelp.dll","SymFromAddr",5,k_SymFalse},
    {"dbghelp.dll","SymCleanup",1,k_SymCleanup}, {"dbghelp.dll","SymSetOptions",1,k_SymSetOptions},
    {K,"CreateToolhelp32Snapshot",2,k_Snapshot}, {K,"Thread32First",2,k_Thread32First}, {K,"Thread32Next",2,k_NoMore},
    {K,"Module32FirstW",2,k_Module32FirstW}, {K,"Module32NextW",2,k_Module32NextW}, {K,"Process32FirstW",2,k_NoMore}, {K,"Process32NextW",2,k_NoMore},
    {K,"OpenThread",3,k_declined}, {K,"OpenProcess",3,k_declined}, {K,"OpenEventW",3,k_OpenEventW}, {K,"GetThreadContext",2,k_declined},
    {K,"SetThreadContext",2,k_declined}, {K,"CreateProcessA",10,k_declined}, {K,"CreateProcessW",10,k_CreateProcessW}, {K,"CreateEventW",4,k_CreateEventA}, {K,"SetConsoleCP",1,one}, {K,"SetConsoleOutputCP",1,one}, {K,"SetConsoleTitleW",1,one},
    {K,"CreateHardLinkW",3,k_declined}, {K,"CreateSymbolicLinkW",3,k_declined}, {K,"DeviceIoControl",8,k_declined}, {K,"SetFileInformationByHandle",4,k_declined},
    {"bcrypt.dll","BCryptOpenAlgorithmProvider",4,b_fail}, {"bcrypt.dll","BCryptCloseAlgorithmProvider",2,zero}, {"bcrypt.dll","BCryptCreateHash",7,b_fail}, {"bcrypt.dll","BCryptDestroyHash",1,zero},
    {"bcrypt.dll","BCryptFinishHash",4,b_fail}, {"bcrypt.dll","BCryptGetProperty",6,b_fail}, {"bcrypt.dll","BCryptHashData",4,b_fail},
    {K,"GetExitCodeProcess",2,k_GetExitCodeProcess}, {K,"QueryFullProcessImageNameW",4,k_declined},
    {K,"CreateJobObjectW",2,k_declined}, {K,"AssignProcessToJobObject",2,k_declined}, {K,"SetInformationJobObject",4,k_declined},
    {U,"CallWindowProcW",5,u_CallWindowProcW}, {U,"CallWindowProcA",5,u_CallWindowProcW}, {U,"ChangeWindowMessageFilterEx",4,one}, {U,"CharLowerBuffW",2,u_CharLowerBuffW},
    {U,"CharUpperW",1,u_CharUpperW}, {U,"IsCharAlphaW",1,u_IsCharAlphaW}, {U,"GetSystemMetrics",1,u_GetSystemMetrics},
    {U,"GetAsyncKeyState",1,u_GetKeyState}, {U,"GetCursorPos",1,u_GetCursorPos}, {U,"ScreenToClient",2,one},
    {U,"GetForegroundWindow",0,u_GetForegroundWindow}, {U,"PeekMessageW",5,u_PeekMessageA}, {U,"MapVirtualKeyW",2,u_MapVirtualKeyA},
    {K,"MoveFileExA",3,k_MoveFileExA}, {U,"GetWindowTextA",3,u_GetWindowTextA}, {U,"IsClipboardFormatAvailable",1,u_IsClipboardFormatAvailable}, {U,"GetActiveWindow",0,u_GetForegroundWindow},
    {U,"OpenClipboard",1,one}, {U,"CloseClipboard",0,one}, {U,"EmptyClipboard",0,one}, {U,"GetClipboardData",1,u_GetClipboardData}, {U,"SetClipboardData",2,u_SetClipboardData},
    {U,"FlashWindowEx",1,zero}, {U,"GetKeyNameTextW",3,zero}, {U,"SetWindowTextW",2,one}, {U,"SystemParametersInfoW",4,zero},
    /* text and shape drawing into bitmaps: declined, so plugin-drawn text is missing */
    {"GDI32.dll","CreateCompatibleDC",1,zero}, {"GDI32.dll","CreateDIBSection",6,zero}, {"GDI32.dll","CreateFontW",14,zero},
    {"GDI32.dll","DeleteDC",1,one}, {"GDI32.dll","SelectObject",2,zero}, {"GDI32.dll","SetBkMode",2,zero}, {"GDI32.dll","SetTextColor",2,zero},
    {"GDI32.dll","SetPolyFillMode",2,zero}, {"GDI32.dll","TextOutW",5,zero}, {"GDI32.dll","GetTextExtentPoint32W",4,zero},
    {"GDI32.dll","GetTextMetricsW",2,zero}, {"GDI32.dll","GetGlyphIndicesW",5,k_invalid}, {"GDI32.dll","GdiFlush",0,one},
    {"GDI32.dll","BeginPath",1,zero}, {"GDI32.dll","EndPath",1,zero}, {"GDI32.dll","FillPath",1,zero}, {"GDI32.dll","CloseFigure",1,zero},
    {"GDI32.dll","MoveToEx",4,zero}, {"GDI32.dll","LineTo",3,zero}, {"GDI32.dll","PolyBezierTo",3,zero},
    {"WINMM.DLL","waveInOpen",6,m_no_device}, {"WINMM.DLL","waveInClose",1,m_no_device}, {"WINMM.DLL","waveInStart",1,m_no_device},
    {"WINMM.DLL","waveInReset",1,m_no_device}, {"WINMM.DLL","waveInAddBuffer",3,m_no_device}, {"WINMM.DLL","waveInPrepareHeader",3,m_no_device},
    {"WINMM.DLL","waveInUnprepareHeader",3,m_no_device}, {"WINMM.DLL","waveOutOpen",6,m_no_device}, {"WINMM.DLL","waveOutClose",1,m_no_device},
    {"WINMM.DLL","waveOutReset",1,m_no_device}, {"WINMM.DLL","waveOutWrite",3,m_no_device}, {"WINMM.DLL","waveOutPrepareHeader",3,m_no_device},
    {"WINMM.DLL","waveOutUnprepareHeader",3,m_no_device},
    {"ole32.dll","CoInitializeEx",2,zero}, {"ole32.dll","CoTaskMemAlloc",1,o_CoTaskMemAlloc},
    {"OLEAUT32.dll","SysFreeString",1,zero}, {"OLEAUT32.dll","VariantClear",1,o_VariantInit}, {"OLEAUT32.dll","VariantInit",1,o_VariantInit},
    {SH,"SHGetFolderPathW",5,s_SHGetFolderPathW}, {SH,"ShellExecuteExW",1,zero},
    {"ADVAPI32.dll","CryptAcquireContextA",5,a_CryptAcquireContext}, {"ADVAPI32.dll","CryptGenRandom",3,a_CryptGenRandom},
    {U,"MessageBoxW",4,u_MessageBoxW}, {U,"MapWindowPoints",4,zero}, {U,"DialogBoxParamW",5,u_DialogBoxParamW},
    {U,"GetWindowLongW",2,u_GetWindowLongA}, {U,"SetWindowLongW",3,u_SetWindowLongA}, {U,"SendMessageW",4,u_SendMessageA},
    {U,"GetDesktopWindow",0,zero}, {U,"LoadIconW",2,zero}, {U,"CreateWindowExW",12,zero},
    {U,"EnumDisplaySettingsW",3,u_EnumDisplaySettingsW}, {U,"IsDlgButtonChecked",2,zero},
    {SL,"PathRemoveFileSpecW",1,s_PathRemoveFileSpecW}, {SL,"PathRenameExtensionW",2,s_PathRenameExtensionW},
    {SL,"PathAppendW",2,s_PathAppendW}, {SL,"PathAppendA",2,s_PathAppendA}, {SL,"PathCombineA",3,s_PathCombineA},
    {SH,"CommandLineToArgvW",2,s_CommandLineToArgvW}, {SH,"SHGetFolderPathA",5,s_SHGetFolderPathA},
};
const int extra_def_count = sizeof extra_defs / sizeof extra_defs[0];
