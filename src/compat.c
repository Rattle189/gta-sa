/* compat.c: small Windows functions that plugins built with Visual C++ often import, written from
 * Microsoft's public documentation of what each one does. Nothing here is needed by the game. */
#define _GNU_SOURCE
#include <pthread.h>
#include <sched.h>
#include <stdlib.h>
#include <string.h>
#include <sys/statvfs.h>
#include <time.h>
#include <unistd.h>
#include "loader.h"

#define SFN(name) static uint64_t name(uint32_t *a)
#define K "KERNEL32.dll"
enum { LANG_EN_US = 0x409 };

/* ---- strings ---- */
SFN(c_lstrlenW) { const uint16_t *s = P(a[0]); int n = 0; if (s) while (s[n]) n++; return n; }
SFN(c_lstrcpyW) { uint16_t *d = P(a[0]); const uint16_t *s = P(a[1]); int i = 0; do d[i] = s[i]; while (s[i++]); return a[0]; }
SFN(c_lstrcmpA) { int r = strcmp(P(a[0]), P(a[1])); return (uint32_t)(r < 0 ? -1 : r > 0); }
SFN(c_IsDBCSLeadByte) { (void)a; return 0; }
static uint64_t put_wide(uint32_t dst, uint32_t cap, const char *s)   /* returns the length with the terminator, 0 if it does not fit */
{
    uint32_t n = strlen(s) + 1;
    if (!dst || !cap) return n;
    if (cap < n) { set_err(122); return 0; }
    for (uint32_t i = 0; i < n; i++) ((uint16_t *)P(dst))[i] = (uint8_t)s[i];
    return n;
}
static uint64_t put_narrow(uint32_t dst, uint32_t cap, const char *s)   /* returns the length without the terminator, or the size needed */
{
    uint32_t n = strlen(s);
    if (cap <= n) return n + 1;
    memcpy(P(dst), s, n + 1);
    return n;
}

/* ---- system and version ---- */
SFN(c_GetVersion) { (void)a; return 5 | 1 << 8 | 2600u << 16; }                 /* Windows XP, as GetVersionExA reports */
SFN(c_GetVersionExW)
{
    uint32_t *v = P(a[0]), size = v[0];
    v[1] = 5; v[2] = 1; v[3] = 2600; v[4] = 2;
    memset(v + 5, 0, 256);
    static const char sp[] = "Service Pack 3";
    for (size_t i = 0; i < sizeof sp; i++) ((uint16_t *)(v + 5))[i] = sp[i];
    if (size >= 284) { uint16_t *x = (uint16_t *)((uint8_t *)v + 276); x[0] = 3; x[1] = 0; x[2] = 0x100; x[3] = 1; }   /* service pack 3, single user, workstation */
    return 1;
}
SFN(c_VerSetConditionMask) { return (uint64_t)a[1] << 32 | a[0]; }
SFN(c_VerifyVersionInfoW) { const uint32_t *v = P(a[0]); if (v[1] < 5 || (v[1] == 5 && v[2] <= 1)) return 1; set_err(1150); return 0; }   /* "is this at least X": yes up to XP */
SFN(c_IsWow64Process) { if (a[1]) *(uint32_t *)P(a[1]) = 0; return 1; }
SFN(c_GetNativeSystemInfo)
{
    uint32_t *s = P(a[0]); long n = sysconf(_SC_NPROCESSORS_ONLN);
    memset(s, 0, 36); s[1] = 4096; s[2] = 0x10000; s[3] = 0x7ffeffff;
    s[4] = n >= 32 ? 0xffffffffu : (1u << n) - 1; s[5] = n > 32 ? 32 : n; s[6] = 586; s[7] = 0x10000; ((uint16_t *)s)[16] = 6;
    return 0;
}
SFN(c_GetCurrentProcessorNumber) { (void)a; int c = sched_getcpu(); return c < 0 ? 0 : c & 31; }
SFN(c_GetProcessAffinityMask)
{
    long n = sysconf(_SC_NPROCESSORS_ONLN); uint32_t m = n >= 32 ? 0xffffffffu : (1u << n) - 1;
    if (a[1]) *(uint32_t *)P(a[1]) = m;
    if (a[2]) *(uint32_t *)P(a[2]) = m;
    return 1;
}
SFN(c_SetThreadAffinityMask) { long n = sysconf(_SC_NPROCESSORS_ONLN); (void)a; return n >= 32 ? 0xffffffffu : (1u << n) - 1; }   /* accepted, not applied */
SFN(c_GetLogicalProcessorInformation) { (void)a; set_err(120); return 0; }
SFN(c_GetComputerNameA) { uint32_t *n = P(a[1]); if (*n < 6) { *n = 6; set_err(111); return 0; } strcpy(P(a[0]), "LINUX"); *n = 5; return 1; }
SFN(c_GetComputerNameW) { uint32_t *n = P(a[1]); if (*n < 6) { *n = 6; set_err(111); return 0; } put_wide(a[0], 6, "LINUX"); *n = 5; return 1; }
SFN(c_GetWindowsDirectoryA) { return put_narrow(a[0], a[1], "C:\\WINDOWS"); }
SFN(c_GetWindowsDirectoryW) { uint32_t n = strlen("C:\\WINDOWS"); if (a[1] <= n) return n + 1; put_wide(a[0], a[1], "C:\\WINDOWS"); return n; }
SFN(c_GetLogicalDrives) { (void)a; return 1 << 2; }                              /* C: only */
SFN(c_GetDiskFreeSpaceExA)
{
    struct statvfs v; if (statvfs(game_dir, &v)) { set_err(3); return 0; }
    if (a[1]) *(uint64_t *)P(a[1]) = (uint64_t)v.f_bavail * v.f_frsize;
    if (a[2]) *(uint64_t *)P(a[2]) = (uint64_t)v.f_blocks * v.f_frsize;
    if (a[3]) *(uint64_t *)P(a[3]) = (uint64_t)v.f_bfree * v.f_frsize;
    return 1;
}
SFN(c_GetErrorMode) { (void)a; return 0; }
SFN(c_ExpandEnvironmentStringsA) { const char *s = P(a[0]); uint32_t n = strlen(s) + 1; if (a[1] && a[2] >= n) memcpy(P(a[1]), s, n); return n; }   /* no variables are defined, so nothing expands */

/* ---- language: the loader presents itself as US English throughout ---- */
SFN(c_lang) { (void)a; return LANG_EN_US; }
SFN(c_SetThreadLocale) { (void)a; return 1; }
SFN(c_ConvertDefaultLocale) { return a[0] == 0 || a[0] == 0x400 || a[0] == 0x800 ? LANG_EN_US : a[0]; }
SFN(c_GetUserDefaultLocaleName) { return put_wide(a[0], a[1], "en-US"); }
SFN(c_LCIDToLocaleName) { return put_wide(a[1], a[2], "en-US"); }

/* A few facts about the US English locale; LOCALE_RETURN_NUMBER (0x20000000) asks for a number instead of text. */
SFN(c_GetLocaleInfoW)
{
    uint32_t type = a[1] & 0x0fffffff; const char *text = NULL; uint32_t number = 0; int has_number = 0;
    switch (type) {
    case 0x01: text = "0409"; break;                        /* language id */
    case 0x0e: text = "."; break;                           /* decimal separator */
    case 0x0f: text = ","; break;                           /* thousands separator */
    case 0x59: text = "en"; break;
    case 0x5a: text = "US"; break;
    case 0x5c: text = "en-US"; break;
    case 0x1001: text = "English"; break;
    case 0x1002: text = "United States"; break;
    case 0x1004: text = "1252"; number = 1252; has_number = 1; break;   /* ANSI code page */
    case 0x0b: text = "437"; number = 437; has_number = 1; break;       /* OEM code page */
    }
    if (a[1] & 0x20000000) {
        if (!has_number) { set_err(87); return 0; }
        if (a[3] == 0) return 2;
        if (a[3] < 2) { set_err(122); return 0; }
        *(uint32_t *)P(a[2]) = number; return 2;
    }
    if (!text) { set_err(87); return 0; }
    return put_wide(a[2], a[3], text);
}

/* ---- time ---- */
static void put_systemtime(uint16_t *st, const struct tm *t, int ms)
{
    st[0] = t->tm_year + 1900; st[1] = t->tm_mon + 1; st[2] = t->tm_wday; st[3] = t->tm_mday;
    st[4] = t->tm_hour; st[5] = t->tm_min; st[6] = t->tm_sec; st[7] = ms;
}
SFN(c_GetSystemTime) { struct timespec ts; struct tm t; clock_gettime(CLOCK_REALTIME, &ts); gmtime_r(&ts.tv_sec, &t); put_systemtime(P(a[0]), &t, ts.tv_nsec / 1000000); return 0; }
SFN(c_SystemTimeToFileTime)
{
    const uint16_t *st = P(a[0]);
    struct tm t = { .tm_year = st[0] - 1900, .tm_mon = st[1] - 1, .tm_mday = st[3], .tm_hour = st[4], .tm_min = st[5], .tm_sec = st[6] };
    if (st[0] < 1601 || st[1] < 1 || st[1] > 12 || st[3] < 1 || st[3] > 31 || st[4] > 23 || st[5] > 59 || st[6] > 59 || st[7] > 999) { set_err(87); return 0; }
    int64_t secs = timegm(&t);
    *(uint64_t *)P(a[1]) = (uint64_t)(secs + 11644473600ll) * 10000000ull + st[7] * 10000ull;   /* 100 ns units since 1601 */
    return 1;
}
SFN(c_QueryUnbiasedInterruptTime) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); *(uint64_t *)P(a[0]) = t.tv_sec * 10000000ull + t.tv_nsec / 100; return 1; }
SFN(c_SleepEx) { struct timespec t = { a[0] / 1000, (a[0] % 1000) * 1000000l }; if (a[0]) nanosleep(&t, NULL); else sched_yield(); return 0; }

/* ---- locks and atomics ---- */
SFN(c_InterlockedCompareExchange) { uint32_t expect = a[2]; __atomic_compare_exchange_n((uint32_t *)P(a[0]), &expect, a[1], 0, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST); return expect; }
SFN(c_InterlockedExchangeAdd) { return __atomic_fetch_add((uint32_t *)P(a[0]), a[1], __ATOMIC_SEQ_CST); }
SFN(c_TryEnterCriticalSection)                                                   /* same layout as win32.c: [2] recursion count, [3] owner */
{
    uint32_t *cs = P(a[0]), me = teb()[9], expect = 0;
    if (cs[3] == me) { cs[2]++; return 1; }
    if (!__atomic_compare_exchange_n(&cs[3], &expect, me, 0, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST)) return 0;
    cs[2] = 1;
    return 1;
}
SFN(c_zero_pointer) { *(uint32_t *)P(a[0]) = 0; return 0; }                      /* InitializeSRWLock, InitializeConditionVariable */
/* One-time initialisation: the word is 0 before, 1 while the callback runs, 2 after it succeeded. */
SFN(c_InitOnceExecuteOnce)
{
    uint32_t *once = P(a[0]);
    for (;;) {
        uint32_t expect = 0;
        if (__atomic_load_n(once, __ATOMIC_SEQ_CST) == 2) return 1;
        if (__atomic_compare_exchange_n(once, &expect, 1, 0, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST)) break;
        sched_yield();
    }
    uint32_t ok = (uint32_t)guest_call(a[1], 3, a[0], a[2], a[3]);
    __atomic_store_n(once, ok ? 2 : 0, __ATOMIC_SEQ_CST);
    return ok != 0;
}
/* Singly linked lists with a header of { first entry, depth (16 bits), sequence (16 bits) }. */
static pthread_mutex_t slist_lock = PTHREAD_MUTEX_INITIALIZER;
SFN(c_InterlockedPushEntrySList)
{
    uint32_t *head = P(a[0]), *entry = P(a[1]);
    pthread_mutex_lock(&slist_lock);
    uint32_t old = head[0];
    entry[0] = old; head[0] = a[1]; ((uint16_t *)head)[2]++; ((uint16_t *)head)[3]++;
    pthread_mutex_unlock(&slist_lock);
    return old;
}
SFN(c_InterlockedPopEntrySList)
{
    uint32_t *head = P(a[0]);
    pthread_mutex_lock(&slist_lock);
    uint32_t first = head[0];
    if (first) { head[0] = *(uint32_t *)P(first); ((uint16_t *)head)[2]--; ((uint16_t *)head)[3]++; }
    pthread_mutex_unlock(&slist_lock);
    return first;
}
SFN(c_InterlockedFlushSList)
{
    uint32_t *head = P(a[0]);
    pthread_mutex_lock(&slist_lock);
    uint32_t first = head[0];
    head[0] = 0; ((uint16_t *)head)[2] = 0; ((uint16_t *)head)[3]++;
    pthread_mutex_unlock(&slist_lock);
    return first;
}

/* ---- this process's own memory through the "other process" functions ---- */
SFN(c_ReadProcessMemory)
{
    if (a[0] != 0xffffffffu) { set_err(5); return 0; }
    memmove(P(a[2]), P(a[1]), a[3]);
    if (a[4]) *(uint32_t *)P(a[4]) = a[3];
    return 1;
}
SFN(c_WriteProcessMemory)
{
    if (a[0] != 0xffffffffu) { set_err(5); return 0; }
    memmove(P(a[1]), P(a[2]), a[3]);
    if (a[4]) *(uint32_t *)P(a[4]) = a[3];
    return 1;
}

/* ---- structured exception handling (32-bit Windows) ---------------------------------------
 * Every thread keeps a chain of { next, handler } records at the start of its thread block; a C++
 * "try" pushes one. RaiseException offers the exception to each handler in turn:
 *     handler(record, frame, context, dispatcher_context), C calling convention,
 * which answers 0 "carry on where it was raised" or 1 "not mine, ask the next". A handler that
 * takes the exception does not answer at all: it calls RtlUnwind to pop the frames above its own
 * (each of those handlers is called once more with the "unwinding" flag so it can clean up) and
 * then jumps into its catch block. */
enum { EXC_NONCONTINUABLE = 1, EXC_UNWINDING = 2, EXC_EXIT_UNWIND = 4, CHAIN_END = 0xffffffffu };
struct exc_record { uint32_t code, flags, inner, address, nparams, info[15]; };
static __thread uint8_t *exc_ring; static __thread unsigned exc_next;
static void *exc_scratch(size_t size)                        /* low memory that outlives this call: a catch block may still read it */
{
    enum { SLOT = 1024, SLOTS = 16 };
    if (!exc_ring) exc_ring = lalloc(SLOT * SLOTS, 1);
    void *p = exc_ring + SLOT * (exc_next++ % SLOTS);
    memset(p, 0, size < SLOT ? size : SLOT);
    return p;
}
SFN(c_RaiseException)
{
    struct exc_record *rec = exc_scratch(sizeof *rec + 720 + 8);
    uint32_t *ctx = (uint32_t *)(rec + 1), *disp = ctx + 180;
    rec->code = a[0]; rec->flags = a[1] & EXC_NONCONTINUABLE; rec->address = a[-1];
    rec->nparams = a[3] && a[2] ? (a[2] > 15 ? 15 : a[2]) : 0;
    memcpy(rec->info, P(a[3]), rec->nparams * 4);
    ctx[0] = 0x10007;                                       /* CONTEXT_FULL; only the instruction and stack pointers are known */
    ctx[46] = a[-1]; ctx[49] = G(a + 4);                     /* Eip, Esp as they are after the call returns */
    for (uint32_t frame = teb()[0]; frame != CHAIN_END && frame; frame = *(uint32_t *)P(frame)) {
        uint32_t handler = ((uint32_t *)P(frame))[1];
        if ((uint32_t)guest_call(handler, 4, G(rec), frame, G(ctx), G(disp)) == 0) {
            if (rec->flags & EXC_NONCONTINUABLE) break;
            return 0;                                       /* continue after the RaiseException call */
        }
    }
    LOG("fatal: exception %#x raised at %#x was not handled by the game or any plugin", a[0], a[-1]);
    if (a[0] == 0xe06d7363 && rec->nparams >= 3)             /* a C++ exception: the thrown type's name helps to find the cause */
        LOG("  it is a C++ exception (object at %#x)", rec->info[1]);
    dump_recent_calls();
    abort();
}
/* A crash in the game or a plugin (a bad memory access, a division by zero) is an exception too. The loader's signal
 * handler describes it the Windows way and sends the crashed thread here. The handlers on the thread's chain are
 * asked first, exactly as for RaiseException: code that expects a read to fail guards it with one of those and
 * carries on from there. When none takes it, the routine a crash reporter registered is called, and the program ends. */
uint32_t unhandled_filter;                    /* SetUnhandledExceptionFilter's argument */
static uint64_t fault_dispatch(uint32_t *a)   /* (record, context, exit code), all prepared on the thread's stack */
{
    static int faults;
    struct exc_record *rec = P(a[0]); uint32_t *ctx = P(a[1]), *disp = exc_scratch(8), ptrs[2] = { a[0], a[1] }, code = a[2];
    if (__atomic_add_fetch(&faults, 1, __ATOMIC_SEQ_CST) > 500) { LOG("fatal: crash after crash; ending"); _exit((int)code); }
    for (uint32_t frame = teb()[0]; frame != CHAIN_END && frame; frame = *(uint32_t *)P(frame)) {
        uint32_t handler = ((uint32_t *)P(frame))[1];
        if ((uint32_t)guest_call(handler, 4, a[0], frame, a[1], G(disp)) == 0) {
            LOG("fatal: a handler asked to carry on after the crash at %#x, which is not possible here", rec->address);
            _exit((int)code);
        }
    }
    if (unhandled_filter) {
        uint32_t *gp = exc_scratch(8); gp[0] = ptrs[0]; gp[1] = ptrs[1];
        LOG("handing the crash at %#x to the plugin that asked for crash reports", rec->address);
        guest_call(unhandled_filter, 1, G(gp));
        LOG("the crash report is done; ending");
    }
    (void)ctx;
    _exit((int)code);
}
uint32_t loader_fault_entry(void) { static uint32_t at; if (!at) at = export_fn("loader", "crash dispatch", 0, fault_dispatch, NULL); return at; }
SFN(c_SetUnhandledExceptionFilter) { uint32_t was = unhandled_filter; unhandled_filter = a[0]; return was; }

SFN(c_RtlUnwind)
{
    struct exc_record *rec = P(a[2]);
    uint32_t *disp = exc_scratch(8);
    if (!rec) { rec = exc_scratch(sizeof *rec); rec->code = 0xc0000027; rec->address = a[-1]; }   /* STATUS_UNWIND */
    rec->flags |= EXC_UNWINDING | (a[0] ? 0 : EXC_EXIT_UNWIND);
    uint32_t *ctx = exc_scratch(720); ctx[0] = 0x10007; ctx[44] = a[3];   /* Eax carries the return value */
    for (uint32_t frame = teb()[0]; frame != CHAIN_END && frame && frame != a[0]; frame = teb()[0]) {
        uint32_t next = ((uint32_t *)P(frame))[0], handler = ((uint32_t *)P(frame))[1];
        guest_call(handler, 4, G(rec), frame, G(ctx), G(disp));
        teb()[0] = next;                                    /* that frame is gone */
    }
    return a[3];
}

/* ---- heap checks, consoles, files: nothing to do on this side ---- */
SFN(c_one) { (void)a; return 1; }
SFN(c_zero) { (void)a; return 0; }
SFN(c_HeapWalk) { (void)a; set_err(259); return 0; }                             /* no more entries */
SFN(c_AttachConsole) { (void)a; set_err(6); return 0; }
SFN(c_GetConsoleScreenBufferInfo) { (void)a; set_err(6); return 0; }
SFN(c_WriteConsoleA) { fwrite(P(a[1]), 1, a[2], stderr); if (a[3]) *(uint32_t *)P(a[3]) = a[2]; return 1; }
SFN(c_GetHandleInformation) { if (a[1]) *(uint32_t *)P(a[1]) = 0; return 1; }
SFN(c_MulDiv)
{
    int64_t n = (int64_t)(int32_t)a[0] * (int32_t)a[1], d = (int32_t)a[2];
    if (!d) return 0xffffffffu;
    int64_t r = (n < 0) == (d < 0) ? (n + d / 2) / d : (n - d / 2) / d;         /* rounded to nearest */
    return r > 0x7fffffffll || r < -0x80000000ll ? 0xffffffffu : (uint32_t)r;
}
SFN(c_DebugBreak) { (void)a; LOG("a plugin asked for a debugger break; carrying on"); return 0; }
SFN(c_GetCurrentPackageId) { (void)a; return 15700; }                            /* "this program has no package identity" */
SFN(c_GetLastActivePopup) { return a[0]; }

/* ---- text comparison and date/time text ---- */
static int wide_cmp(const uint16_t *x, int nx, const uint16_t *y, int ny, int nocase)
{
    if (nx < 0) for (nx = 0; x[nx]; nx++) ;
    if (ny < 0) for (ny = 0; y[ny]; ny++) ;
    for (int i = 0; i < nx && i < ny; i++) {
        uint32_t c = x[i], d = y[i];
        if (nocase) { if (c >= 'a' && c <= 'z') c -= 32; if (d >= 'a' && d <= 'z') d -= 32; }
        if (c != d) return c < d ? 1 : 3;
    }
    return nx == ny ? 2 : nx < ny ? 1 : 3;                    /* 1 less, 2 equal, 3 greater, as documented */
}
SFN(c_CompareStringW) { return (uint32_t)wide_cmp(P(a[2]), (int)a[3], P(a[4]), (int)a[5], a[1] & 1); }
SFN(c_CompareStringEx) { return (uint32_t)wide_cmp(P(a[2]), (int)a[3], P(a[4]), (int)a[5], a[1] & 1); }
/* A date or time picture ("yyyy-MM-dd", "HH:mm:ss", text in 'quotes') filled in from a SYSTEMTIME, or from now. */
static uint64_t format_time(uint32_t st_, uint32_t fmt_, uint32_t out_, uint32_t cch, const char *standard)
{
    uint16_t now[8]; const uint16_t *st = st_ ? P(st_) : now, *f = fmt_ ? P(fmt_) : NULL; char pic[128], text[256]; size_t o = 0;
    if (!st_) { struct timespec t; struct tm tm; clock_gettime(CLOCK_REALTIME, &t); localtime_r(&t.tv_sec, &tm);
        now[0] = (uint16_t)(tm.tm_year + 1900); now[1] = (uint16_t)(tm.tm_mon + 1); now[2] = (uint16_t)tm.tm_wday; now[3] = (uint16_t)tm.tm_mday;
        now[4] = (uint16_t)tm.tm_hour; now[5] = (uint16_t)tm.tm_min; now[6] = (uint16_t)tm.tm_sec; now[7] = 0; }
    if (f) { size_t i = 0; for (; f[i] && i < sizeof pic - 1; i++) pic[i] = f[i] < 128 ? (char)f[i] : '?'; pic[i] = 0; } else snprintf(pic, sizeof pic, "%s", standard);
    for (const char *p = pic; *p && o < sizeof text - 8; ) {
        int n = 1; while (p[n] == *p) n++;
        unsigned v = 0; int field = 1;
        switch (*p) {
        case 'y': v = n >= 3 ? st[0] : st[0] % 100u; n = n >= 3 ? (n > 4 ? 4 : n) : n; break;
        case 'M': v = st[1]; break;
        case 'd': v = st[3]; break;
        case 'H': v = st[4]; break;
        case 'h': v = st[4] % 12 ? st[4] % 12 : 12; break;
        case 'm': v = st[5]; break;
        case 's': v = st[6]; break;
        case 't': o += (size_t)snprintf(text + o, 4, "%s", st[4] < 12 ? (n > 1 ? "AM" : "A") : (n > 1 ? "PM" : "P")); p += n; continue;
        case '\'': { const char *e = strchr(p + 1, '\''); size_t len = e ? (size_t)(e - p - 1) : strlen(p + 1);
                     if (len > sizeof text - 8 - o) len = sizeof text - 8 - o;
                     memcpy(text + o, p + 1, len); o += len; p = e ? e + 1 : p + 1 + len; continue; }
        default: field = 0;
        }
        if (!field) { text[o++] = *p++; continue; }
        o += (size_t)snprintf(text + o, 8, (*p == 'y' && n >= 3) ? "%04u" : n >= 2 ? "%02u" : "%u", v);
        p += n;
    }
    text[o] = 0;
    return put_wide(out_, cch, text);
}
SFN(c_GetTimeFormatW) { return format_time(a[2], a[3], a[4], a[5], "HH:mm:ss"); }
SFN(c_GetDateFormatW) { return format_time(a[2], a[3], a[4], a[5], "yyyy-MM-dd"); }
SFN(c_SystemTimeToTzSpecificLocalTime)                        /* (time zone or NULL, UTC time, local time out) */
{
    const uint16_t *u = P(a[1]); uint16_t *l = P(a[2]); struct tm tm = { 0 }, out;
    tm.tm_year = u[0] - 1900; tm.tm_mon = u[1] - 1; tm.tm_mday = u[3]; tm.tm_hour = u[4]; tm.tm_min = u[5]; tm.tm_sec = u[6];
    time_t t = timegm(&tm); localtime_r(&t, &out);
    l[0] = (uint16_t)(out.tm_year + 1900); l[1] = (uint16_t)(out.tm_mon + 1); l[2] = (uint16_t)out.tm_wday; l[3] = (uint16_t)out.tm_mday;
    l[4] = (uint16_t)out.tm_hour; l[5] = (uint16_t)out.tm_min; l[6] = (uint16_t)out.tm_sec; l[7] = u[7];
    return 1;
}
/* ---- things that have no meaning here and say so in the documented way ---- */
SFN(c_ShellExecuteW) { (void)a; LOG("a plugin asked the desktop to open something; not done"); return 2; }
SFN(c_ShellExecuteA)                                          /* open a file or web page with the desktop: not done, the caller is told "not found" */
{
    LOG("a plugin wanted the desktop to open \"%s\"; that is not done", a[2] ? (char *)P(a[2]) : "");
    return 2;
}
/* DuplicateHandle: plugins built with MinGW's thread library use it to turn "the current thread" into a handle they
 * can keep. A thread's handle is also its id here, so that is the answer; any other handle is handed back as it is. */
SFN(c_DuplicateHandle)
{
    extern uint64_t k_GetCurrentThreadId(uint32_t *);
    uint32_t h = a[1] == 0xfffffffe ? (uint32_t)k_GetCurrentThreadId(a) : a[1] == 0xffffffff ? 0xffffffff : a[1];
    if (a[3]) *(uint32_t *)P(a[3]) = h;
    return 1;
}
SFN(c_SetProcessAffinityMask) { (void)a; return 1; }                    /* the Linux scheduler places the threads */
SFN(c_SetThreadIdealProcessor) { (void)a; return 0; }                   /* the previous ideal processor */
SFN(c_GetLargePageMinimum) { (void)a; return 0; }                       /* no large pages */
SFN(c_GetWindowThreadProcessId) { extern uint64_t k_GetCurrentThreadId(uint32_t *); if (a[1]) *(uint32_t *)P(a[1]) = (uint32_t)getpid(); return a[0] ? k_GetCurrentThreadId(a) : 0; }
SFN(c_reg_not_found) { (void)a; return 2; }                             /* ERROR_FILE_NOT_FOUND: there is no registry */
uint64_t wo_Open(uint32_t *), wo_Close(uint32_t *), wo_PrepareHeader(uint32_t *), wo_UnprepareHeader(uint32_t *), wo_Write(uint32_t *), wo_Reset(uint32_t *), wo_GetNumDevs(uint32_t *);   /* dsound.c */
/* Small things plugins of map and graphics packs ask for. */
#include <sys/random.h>
/* For CLEO 5 and its plugins. StrStrIA: find text in text without regard to case. GetKeyboardState: no key is reported
 * as held. GetFileTime: the three times are given as zero. PostMessageA and SendInput: nothing is delivered. */
SFN(c_StrStrIA) { if (!a[0] || !a[1]) return 0; char *r = strcasestr((char *)P(a[0]), (char *)P(a[1])); return r ? G(r) : 0; }
SFN(c_GetKeyboardState) { memset(P(a[0]), 0, 256); return 1; }
SFN(c_GetFileTime) { for (int i = 1; i <= 3; i++) if (a[i]) memset(P(a[i]), 0, 8); return 1; }
SFN(c_random_bytes) { uint8_t *p = P(a[0]); size_t left = a[1]; while (left) { ssize_t n = getrandom(p, left, 0); if (n <= 0) return 0; p += n; left -= (size_t)n; } return 1; }   /* SystemFunction036 (RtlGenRandom) */
SFN(c_no_more) { (void)a; return 0; }                    /* Process32First/Next: no other processes to show */
SFN(c_no_controller) { (void)a; return 1167; }           /* XInputGetState/SetState: ERROR_DEVICE_NOT_CONNECTED */
SFN(c_no_mixer) { (void)a; return 2; }                   /* mixerOpen: MMSYSERR_BADDEVICEID */
SFN(c_acm_no) { if (a[2]) *(uint32_t *)P(a[2]) = 0; return 512; }   /* acmStreamSize: ACMERR_NOTPOSSIBLE */
SFN(c_not_supported) { (void)a; return 50; }             /* DisplayConfigGetDeviceInfo: ERROR_NOT_SUPPORTED */
const struct import_def compat_defs[] = {
    {"ADVAPI32.dll","SystemFunction036",2,c_random_bytes}, {"KERNEL32.dll","FreeResource",1,c_zero},
    {"KERNEL32.dll","Process32First",2,c_no_more}, {"KERNEL32.dll","Process32Next",2,c_no_more},
    {"SHLWAPI.dll","StrStrIA",2,c_StrStrIA}, {"USER32.dll","GetKeyboardState",1,c_GetKeyboardState}, {"KERNEL32.dll","GetFileTime",4,c_GetFileTime},
    {"USER32.dll","PostMessageA",4,c_one}, {"USER32.dll","SendInput",3,c_zero},
    {"KERNEL32.dll","SetDllDirectoryA",1,c_one}, {"KERNEL32.dll","SetPriorityClass",2,c_one},
    {"USER32.dll","DisplayConfigGetDeviceInfo",1,c_not_supported},
    {"XINPUT1_3.dll","#2",2,c_no_controller}, {"XINPUT1_3.dll","#100",2,c_no_controller}, {"XINPUT1_3.dll","#3",2,c_no_controller},
    {"XINPUT1_3.dll","XInputGetState",2,c_no_controller}, {"XINPUT1_3.dll","XInputSetState",2,c_no_controller},
    {"WINMM.DLL","mixerOpen",5,c_no_mixer}, {"MSACM32.dll","acmStreamSize",4,c_acm_no},
    {"WINMM.DLL","waveOutOpen",6,wo_Open}, {"WINMM.DLL","waveOutClose",1,wo_Close}, {"WINMM.DLL","waveOutPrepareHeader",3,wo_PrepareHeader},
    {"WINMM.DLL","waveOutUnprepareHeader",3,wo_UnprepareHeader}, {"WINMM.DLL","waveOutWrite",3,wo_Write}, {"WINMM.DLL","waveOutReset",1,wo_Reset},
    {"WINMM.DLL","waveOutGetNumDevs",0,wo_GetNumDevs},
    {K,"DuplicateHandle",7,c_DuplicateHandle}, {K,"SetProcessAffinityMask",2,c_SetProcessAffinityMask}, {K,"SetThreadIdealProcessor",2,c_SetThreadIdealProcessor},
    {K,"GetLargePageMinimum",0,c_GetLargePageMinimum}, {"USER32.dll","GetWindowThreadProcessId",2,c_GetWindowThreadProcessId},
    {"ADVAPI32.dll","OpenProcessToken",3,c_zero}, {"ADVAPI32.dll","LookupPrivilegeValueW",3,c_zero}, {"ADVAPI32.dll","AdjustTokenPrivileges",6,c_zero},
    {"ADVAPI32.dll","RegOpenKeyExW",5,c_reg_not_found}, {"ADVAPI32.dll","RegQueryValueExW",6,c_reg_not_found},
    {K,"lstrlenW",1,c_lstrlenW}, {K,"lstrcpyW",2,c_lstrcpyW}, {K,"lstrcmpA",2,c_lstrcmpA}, {K,"IsDBCSLeadByte",1,c_IsDBCSLeadByte}, {K,"IsDBCSLeadByteEx",2,c_IsDBCSLeadByte},
    {K,"GetVersion",0,c_GetVersion}, {K,"GetVersionExW",1,c_GetVersionExW}, {K,"VerSetConditionMask",4,c_VerSetConditionMask}, {K,"VerifyVersionInfoW",4,c_VerifyVersionInfoW},
    {K,"IsWow64Process",2,c_IsWow64Process}, {K,"GetNativeSystemInfo",1,c_GetNativeSystemInfo}, {K,"GetCurrentProcessorNumber",0,c_GetCurrentProcessorNumber},
    {K,"GetProcessAffinityMask",3,c_GetProcessAffinityMask}, {K,"SetThreadAffinityMask",2,c_SetThreadAffinityMask}, {K,"GetLogicalProcessorInformation",2,c_GetLogicalProcessorInformation},
    {K,"GetComputerNameA",2,c_GetComputerNameA}, {K,"GetComputerNameW",2,c_GetComputerNameW}, {K,"GetWindowsDirectoryA",2,c_GetWindowsDirectoryA}, {K,"GetWindowsDirectoryW",2,c_GetWindowsDirectoryW},
    {K,"GetLogicalDrives",0,c_GetLogicalDrives}, {K,"GetDiskFreeSpaceExA",4,c_GetDiskFreeSpaceExA}, {K,"GetDiskFreeSpaceExW",4,c_GetDiskFreeSpaceExA}, {K,"GetErrorMode",0,c_GetErrorMode},
    {K,"ExpandEnvironmentStringsA",3,c_ExpandEnvironmentStringsA},
    {K,"GetThreadLocale",0,c_lang}, {K,"GetSystemDefaultLangID",0,c_lang}, {K,"GetUserDefaultLangID",0,c_lang}, {K,"GetSystemDefaultUILanguage",0,c_lang},
    {K,"LocaleNameToLCID",2,c_lang}, {K,"SetThreadLocale",1,c_SetThreadLocale}, {K,"ConvertDefaultLocale",1,c_ConvertDefaultLocale},
    {K,"GetLocaleInfoW",4,c_GetLocaleInfoW}, {K,"SetStdHandle",2,c_one},
    {K,"GetUserDefaultLocaleName",2,c_GetUserDefaultLocaleName}, {K,"LCIDToLocaleName",4,c_LCIDToLocaleName},
    {K,"GetSystemTime",1,c_GetSystemTime}, {K,"SystemTimeToFileTime",2,c_SystemTimeToFileTime}, {K,"QueryUnbiasedInterruptTime",1,c_QueryUnbiasedInterruptTime}, {K,"SleepEx",2,c_SleepEx},
    {K,"InterlockedCompareExchange",3,c_InterlockedCompareExchange}, {K,"InterlockedExchangeAdd",2,c_InterlockedExchangeAdd}, {K,"TryEnterCriticalSection",1,c_TryEnterCriticalSection},
    {K,"InitializeSRWLock",1,c_zero_pointer}, {K,"InitializeConditionVariable",1,c_zero_pointer}, {K,"InitOnceExecuteOnce",4,c_InitOnceExecuteOnce},
    {K,"InterlockedPushEntrySList",2,c_InterlockedPushEntrySList}, {K,"InterlockedPopEntrySList",1,c_InterlockedPopEntrySList}, {K,"InterlockedFlushSList",1,c_InterlockedFlushSList},
    {K,"ReadProcessMemory",5,c_ReadProcessMemory}, {K,"WriteProcessMemory",5,c_WriteProcessMemory},
    {K,"HeapLock",1,c_one}, {K,"HeapUnlock",1,c_one}, {K,"HeapCompact",2,c_zero}, {K,"HeapSetInformation",4,c_one}, {K,"HeapWalk",2,c_HeapWalk},
    {K,"GetConsoleWindow",0,c_zero}, {K,"AllocConsole",0,c_one}, {K,"FreeConsole",0,c_one}, {K,"AttachConsole",1,c_AttachConsole}, {K,"SetConsoleTextAttribute",2,c_one},
    {K,"SetConsoleMode",2,c_one}, {K,"GetConsoleScreenBufferInfo",2,c_GetConsoleScreenBufferInfo}, {K,"WriteConsoleA",5,c_WriteConsoleA},
    {K,"GetHandleInformation",2,c_GetHandleInformation}, {K,"SetHandleInformation",3,c_one}, {K,"CancelIo",1,c_one},
    {K,"LockFile",5,c_one}, {K,"UnlockFile",5,c_one}, {K,"LockFileEx",6,c_one}, {K,"UnlockFileEx",5,c_one},
    {K,"RaiseException",4,c_RaiseException}, {K,"SetUnhandledExceptionFilter",1,c_SetUnhandledExceptionFilter}, {K,"RtlUnwind",4,c_RtlUnwind}, {"ntdll.dll","RtlUnwind",4,c_RtlUnwind},
    {K,"MulDiv",3,c_MulDiv}, {K,"Beep",2,c_one}, {K,"DebugBreak",0,c_DebugBreak}, {K,"SetThreadDescription",2,c_zero}, {K,"GetCurrentPackageId",2,c_GetCurrentPackageId},
    {K,"CompareStringW",6,c_CompareStringW}, {K,"CompareStringEx",9,c_CompareStringEx}, {K,"GetTimeFormatW",6,c_GetTimeFormatW}, {K,"GetDateFormatW",6,c_GetDateFormatW},
    {K,"SystemTimeToTzSpecificLocalTime",3,c_SystemTimeToTzSpecificLocalTime},
    {"SHELL32.dll","ShellExecuteW",6,c_ShellExecuteW}, {"USER32.dll","IsWindowUnicode",1,c_zero},
    {"IMM32.dll","ImmGetContext",1,c_zero}, {"IMM32.dll","ImmReleaseContext",2,c_one}, {"IMM32.dll","ImmSetCompositionWindow",2,c_zero}, {"IMM32.dll","ImmSetCandidateWindow",2,c_zero},
    {"SHELL32.dll","ShellExecuteA",6,c_ShellExecuteA}, {"COMCTL32.dll","#17",0,c_zero}, {"COMCTL32.dll","InitCommonControls",0,c_zero},
    {"USER32.dll","EndDialog",2,c_one}, {"USER32.dll","GetDlgItem",2,c_zero},
    {K,"WerRegisterRuntimeExceptionModule",2,c_zero}, {"USER32.dll","GetLastActivePopup",1,c_GetLastActivePopup},
};
const int compat_def_count = sizeof compat_defs / sizeof compat_defs[0];
