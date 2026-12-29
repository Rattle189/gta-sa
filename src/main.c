/* gta_sa-linux (once sa-loader): maps a 32-bit Windows PE image into a 64-bit Linux process,
 * binds its imports to host implementations, and runs it in a 32-bit
 * compatibility-mode code segment. */
#define _GNU_SOURCE
#include "loader.h"
#include <sys/auxv.h>
#include <sys/uio.h>
#include <time.h>
#include <sys/time.h>
#include <dlfcn.h>
#include <asm/ldt.h>
#include <asm/prctl.h>
#include <fcntl.h>
#include <libgen.h>
#include <pthread.h>
#include <limits.h>
#include <signal.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <ucontext.h>
#include <unistd.h>

extern char thunk_blob_start[], thunk_blob_end[], thunk_disp[], thunk_in64[], thunk_ret64[];
uint64_t call32(uint32_t fn, const uint32_t *args, int nargs, uint32_t fssel, uint32_t ret_stub);
void run_on_stack(void *top, void (*fn)(void));

int trace;
uint32_t image_base, image_size;
char game_dir[PATH_MAX];
static uint32_t entry_point, ret_stub;
static __thread uint32_t *cur_teb;
static __thread uint32_t fs_sel;
static __thread int depth;
static __thread const void *cur_ctx;
const void *call_ctx(void) { return cur_ctx; }

struct bound { const struct import_def *def; uint32_t iat; };
static struct bound *bound;
static int nbound;

static int quiet;                           /* --quiet: only what stops the game is printed */
void logf_(const char *fmt, ...)
{
    if (quiet) return;
    va_list ap; va_start(ap, fmt);
    fputs("[sa] ", stderr); vfprintf(stderr, fmt, ap); fputc('\n', stderr);
    va_end(ap);
}

static void die(const char *fmt, ...)
{
    va_list ap; va_start(ap, fmt);
    fputs("[sa] fatal: ", stderr); vfprintf(stderr, fmt, ap); fputc('\n', stderr);
    va_end(ap);
    exit(1);
}

uint32_t *teb(void) { return cur_teb; }

uint64_t guest_call(uint32_t fn, int nargs, ...)
{
    uint32_t args[16];
    va_list ap; va_start(ap, nargs);
    for (int i = 0; i < nargs; i++) args[i] = va_arg(ap, uint32_t);
    va_end(ap);
    return call32(fn, args, nargs, fs_sel, ret_stub);
}

/* The most recent import calls, kept for diagnostics (see dump_recent_calls). */
#define RING 64
static struct { const struct import_def *def; uint32_t ret, arg0, arg1; } ring[RING];
static unsigned ring_pos;
void dump_recent_calls(void)
{
    for (unsigned i = 0; i < RING; i++) {
        unsigned s = (ring_pos + i) % RING;
        if (ring[s].def) LOG("  recent: %s!%s(%#x, %#x, ...) from %#x", ring[s].def->dll, ring[s].def->name, ring[s].arg0, ring[s].arg1, ring[s].ret);
    }
}

/* Called from thunk_in64 on the guest thread's stack. */
struct call_out { uint32_t pop, has_fp; double fp; };
static __thread struct call_out *cur_out;
/* A handler whose Windows counterpart returns float or double calls this with the value. */
void return_double(double v) { cur_out->has_fp = 1; cur_out->fp = v; }

static uint64_t import_dispatch(uint32_t idx, uint32_t *args, struct call_out *out)
{
    uint32_t *pop = &out->pop;
    struct call_out *saved_out = cur_out;
    cur_out = out;
    const struct import_def *d = bound[idx].def;
    *pop = d->nargs < 0 ? 0 : d->nargs * 4;
    /* SA_WATCH=c920d0: say when that word of the game's memory changes, and between which two calls it happened */
    static uint32_t watch_at, watch_was; static int watch_read; static const struct import_def *watch_prev; static uint32_t watch_prev_ret;
    if (!watch_read) { const char *w = getenv("SA_WATCH"); watch_read = 1; if (w) { watch_at = (uint32_t)strtoul(w, NULL, 16); watch_was = *(uint32_t *)P(watch_at); } }
    if (watch_at) {
        uint32_t v = *(uint32_t *)P(watch_at);
        if (v != watch_was) { LOG("WATCH %#x: %#x -> %#x, between %s (from %#x) and %s (from %#x)", watch_at, watch_was, v,
                                  watch_prev ? watch_prev->name : "start", watch_prev_ret, d->name, args[-1]); watch_was = v; }
        watch_prev = d; watch_prev_ret = args[-1];
    }
    static const char *only; static int only_read;        /* SA_TRACE_ONLY=ReadFile,CloseHandle narrows SA_TRACE to those names */
    if (!only_read) { only = getenv("SA_TRACE_ONLY"); only_read = 1; }
    int shown = trace && (!only || strstr(only, d->name));
    if (shown || !d->fn) {
        char buf[256]; int n = 0;
        int na = d->nargs < 0 ? 4 : d->nargs;
        for (int i = 0; i < na && n < 230; i++)
            n += snprintf(buf + n, sizeof buf - n, "%s%#x", i ? ", " : "", args[i]);
        buf[n] = 0;
        LOG("%*s%s%s!%s(%s) from %#x", depth * 2, "", d->fn ? "" : "STUB ", d->dll, d->name, buf, args[-1]);
    }
    unsigned slot = __atomic_fetch_add(&ring_pos, 1, __ATOMIC_RELAXED) % RING;
    ring[slot].def = d; ring[slot].ret = args[-1]; ring[slot].arg0 = args[0]; ring[slot].arg1 = args[1];
    if (d->nargs == -2) die("guest called %s::%s, which has no definition yet", d->dll, d->name);
    if (!d->fn) { cur_out = saved_out; return 0; }
    depth++;
    const void *saved = cur_ctx;
    cur_ctx = d->ctx;
    uint64_t r = d->fn(args);
    cur_ctx = saved;
    cur_out = saved_out;
    depth--;
    if (shown) LOG("%*s-> %#llx", depth * 2 + 2, "", (unsigned long long)r);
    return r;
}

/* ---- PE mapping ------------------------------------------------------- */

static uint8_t *file; static size_t file_size;
#define RD16(o) (*(uint16_t *)(file + (o)))
#define RD32(o) (*(uint32_t *)(file + (o)))

/* Every table of functions the loader provides. The C runtime's many small DLL names count as one. */
static const struct { const struct import_def *defs; const int *count; } def_tables[] = {
    { gdi_defs, &gdi_def_count },                           /* first: replaces the older GDI placeholders */
    { compat_defs, &compat_def_count },                     /* before the older tables, whose placeholders it replaces */
    { import_defs, &import_def_count }, { extra_defs, &extra_def_count }, { bass_defs, &bass_def_count },
    { ucrt_defs, &ucrt_def_count }, { net_defs, &net_def_count }, { steam_defs, &steam_def_count }, { curl_defs, &curl_def_count },
};
static const char *def_dll(const char *dll) { return !strncasecmp(dll, "api-ms-win-crt-", 15) || !strcasecmp(dll, "ucrtbase.dll") || !strcasecmp(dll, "msvcrt.dll") || !strcasecmp(dll, "msvcr100.dll") || !strcasecmp(dll, "msvcp100.dll") ? "ucrt" : dll; }
static const struct import_def *find_def(const char *dll, const char *name)
{
    for (size_t t = 0; t < sizeof def_tables / sizeof def_tables[0]; t++)
        for (int i = 0; i < *def_tables[t].count; i++) {
            const struct import_def *d = &def_tables[t].defs[i];
            if (!strcasecmp(d->dll, def_dll(dll)) && !strcmp(d->name, name)) return d;
        }
    return NULL;
}

int import_available(const char *dll, const char *name)
{
    if (!strcmp(def_dll(dll), "ucrt") && ucrt_symbol_known(name)) return 1;
    const struct import_def *d = find_def(dll, name);
    return !d ? -1 : d->fn != NULL;
}
int import_dll_known(const char *dll)
{
    for (size_t t = 0; t < sizeof def_tables / sizeof def_tables[0]; t++)
        for (int i = 0; i < *def_tables[t].count; i++)
            if (!strcasecmp(def_tables[t].defs[i].dll, def_dll(dll))) return 1;
    return 0;
}
static uint32_t stub_base; static int stub_cap = 16384;
static pthread_mutex_t stub_lock = PTHREAD_MUTEX_INITIALIZER;

/* ---- traffic variety -------------------------------------------------------------------------
 * The game picks the model of each new traffic car from the car models it has loaded, weighted by
 * each model's "frequency" number and nothing else, so the same common car comes up again and
 * again. Once a second this lowers the weight of every model by how many of it are already on the
 * road and restores it as they leave. Only that one number per model is touched: no game code,
 * nothing that is saved. -no-traffic-variety (or SA_STOCK_TRAFFIC=1) leaves the game's own weights. */
int traffic_variety = 1;
void loader_frame_tick(void)
{
    static int16_t orig[212]; static uint8_t have[212]; static unsigned frames; static uint32_t last_ms;
    if (!traffic_variety || image_base != 0x400000 || image_size < 0x200000) return;
    if (++frames % 8) return;
    struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts);
    uint32_t now = (uint32_t)(ts.tv_sec * 1000 + ts.tv_nsec / 1000000);
    if (now - last_ms < 1000) return;
    last_ms = now;
    uint32_t pool = *(uint32_t *)P(0xB74494);               /* vehicle pool: { objects, flags, size }, 2584 bytes each, model at +0x22 */
    if (pool < 0x10000) return;
    const uint32_t *vp = P(pool);
    if (vp[0] < 0x10000 || vp[1] < 0x10000 || vp[2] > 4096) return;
    uint8_t count[212] = { 0 };
    const int8_t *fl = P(vp[1]);
    for (uint32_t k = 0; k < vp[2]; k++) {
        if (fl[k] < 0) continue;
        unsigned id = *(uint16_t *)((uint8_t *)P(vp[0]) + k * 2584 + 0x22);
        if (id >= 400 && id <= 611 && count[id - 400] < 255) count[id - 400]++;
    }
    const uint32_t *models = P(0xA9B0C8);                   /* model table; a vehicle model keeps its frequency at +0x52 */
    for (int i = 0; i < 212; i++) {
        if (models[400 + i] < 0x10000) continue;
        int16_t *freq = (int16_t *)((uint8_t *)P(models[400 + i]) + 0x52);
        if (!have[i]) { orig[i] = *freq; have[i] = 1; }
        if (orig[i] <= 0) continue;                         /* a model the game never picks stays that way */
        int w = orig[i] * 4 / (1 + 3 * count[i]);           /* none on the road: 4x; one: 1x; two: about half; ... */
        *freq = (int16_t)(w < 1 ? 1 : w);
    }
}

/* San Andreas 1.0 US sizes its pools with plain numbers in the routine that creates them. Two of
 * them are too small once a mod puts more people on the street than the game ever did: every
 * person needs about five "task" slots and the game has 500, so near 95 people the next task has
 * nowhere to go and the game crashes. Each number is only changed if the expected instruction is
 * there, so another version of the game, or a limit adjuster that got there first, is left alone.
 * SA_STOCK_LIMITS=1 keeps the game's own sizes. */
static uint32_t *store_extra_n[5];
static int reference_records = 3000;
static time_t start_time;
static int stream_mb = -1, addrspace_mb = 3840;   /* -streammem and -addrspace */
/* The radio leaves a playing station alone (same track, same bass mode) when the game is paused and something starts
 * the station that is already on: that is how the music carries on into the pause menu's audio settings, with a
 * motorbike's equaliser intact. Mods that keep the game running while the menu is open (co-op has to) defeat the
 * check, and the radio restarts there with no bass mode and never gets it back. Count the menu being open as paused.
 * SA_STOCK_RADIO=1 leaves the game's own check. */
static void radio_menu_guard(void)
{
    /* Both places read "mov al,[user pause] / test / jne paused / mov al,[code pause] / test / jcc": 18 bytes, rewritten as
     * "mov ax,[code pause, user pause] / or al,ah / or al,[menu open] / jcc / nop nop".
     * 0x4eb3d3, starting a station: when paused, the station already playing is left alone.
     * 0x4eb9d9, the radio's service: when paused it runs the menu's station changes, otherwise the in-game retune. */
    static const struct { uint32_t at; uint8_t jcc_was[4], jcc_now[2]; } spots[] = {
        { 0x4eb3d3, { 0x75, 0x09, 0x74, 0x3d }, { 0x74, 0x3f } },
        { 0x4eb9d9, { 0x75, 0x19, 0x75, 0x10 }, { 0x75, 0x12 } },
        /* 0x4dd480, "is a retune being heard?": paused it reads the menu's flag, otherwise the in-game one. The menu
         * will not close while the answer is yes. With the service above on the menu's side, an in-game retune that
         * was under way when the menu opened was never finished, and the menu (a save's "OK" screen) stayed for good. */
        { 0x4dd480, { 0x75, 0x10, 0x75, 0x07 }, { 0x75, 0x09 } },
    };
    if (image_base != 0x400000 || image_size < 0x200000 || getenv("SA_STOCK_RADIO")) return;
    int done = 0;
    for (size_t i = 0; i < sizeof spots / sizeof spots[0]; i++) {
        uint8_t *q = P(spots[i].at);
        const uint8_t was[18] = { 0xa0,0x49,0xcb,0xb7,0x00, 0x84,0xc0, spots[i].jcc_was[0],spots[i].jcc_was[1],
                                  0xa0,0x48,0xcb,0xb7,0x00, 0x84,0xc0, spots[i].jcc_was[2],spots[i].jcc_was[3] };
        const uint8_t now[18] = { 0x66,0xa1,0x48,0xcb,0xb7,0x00, 0x0a,0xc4, 0x0a,0x05,0xa4,0x67,0xba,0x00,
                                  spots[i].jcc_now[0],spots[i].jcc_now[1], 0x90,0x90 };
        if (memcmp(q, was, sizeof was)) continue;
        memcpy(q, now, sizeof now); done++;
    }
    {   /* 0x4e82a4, a station picked by the player: when paused it goes to the menu's handler and starts at once,
         * otherwise to the in-game retune, which does not run while the menu is open. Same test with dl, 20 bytes. */
        static const uint8_t was[20] = { 0x8a,0x15,0x49,0xcb,0xb7,0x00, 0x84,0xd2, 0x75,0x13, 0x8a,0x15,0x48,0xcb,0xb7,0x00, 0x84,0xd2, 0x75,0x09 };
        static const uint8_t now[20] = { 0x66,0x8b,0x15,0x48,0xcb,0xb7,0x00,  /* mov dx, [code pause, user pause] */
                                         0x0a,0xd6,                           /* or  dl, dh */
                                         0x0a,0x15,0xa4,0x67,0xba,0x00,       /* or  dl, [menu open] */
                                         0x75,0x0c, 0x90,0x90,0x90 };         /* jnz paused */
        uint8_t *q = P(0x4e82a4);
        if (!memcmp(q, was, sizeof was)) { memcpy(q, now, sizeof now); done++; }
    }
    if (done) LOG("radio: an open menu counts as a pause (%d of 4 checks), so the audio settings keep and change the station as in a paused game", done);
}
/* Fixes for faults in the game's own code, the same on every system. SA_STOCK_BUGS=1 leaves them in. */
static void game_bug_fixes(void)
{
    if (image_base != 0x400000 || image_size < 0x300000 || getenv("SA_STOCK_BUGS")) return;
    /* 0x64e7d1, "where does a ped stand to open this car door?": the routine knows doors 8, 9, 10, 11 and 18. For any
     * other number (-1 arrives from the code that moves a ped out of a collision) it takes the door's index from a
     * stack slot that was never written, a leftover float, and reads the vehicle's door table far out of range: a
     * crash at 0x6e3d17 after hours of play. Use index 0, the front door, instead: "mov eax,[esp+0x48]" -> "xor eax,eax". */
    static const uint8_t was[8] = { 0x8b,0x44,0x24,0x48, 0x0f,0xb6,0x89,0xde };
    uint8_t *q = P(0x64e7d1);
    if (!memcmp(q, was, sizeof was)) {
        q[0] = 0x33; q[1] = 0xc0; q[2] = 0x90; q[3] = 0x90;
        LOG("game fix: an unknown car door number no longer reads a stray value as the door (crash at 0x6e3d17)");
    }
}
static void widen_model_stores(void);
static void raise_game_limits(void)
{
    static const struct { uint32_t at, was, now; const char *what; } limits[] = {
        { 0x55113e, 500, 2000, "tasks" },
        { 0x551176, 200, 800, "events" },
        { 0x551106, 10150, 20000, "collision models" },
        /* The five pools that graphics mods with longer draw distances fill, and that Proper Shaders asks a limit
         * adjuster to have raised (it compares these very numbers with the game's own and warns when one is unchanged). */
        { 0x550f45, 70000, 100000, "links" },
        { 0x550f81, 3200, 6000, "double links" },
        { 0x550fb9, 500, 2000, "entry info" },
        { 0x551096, 350, 700, "objects" },
        { 0x5510ce, 2500, 5000, "dummies" },
        { 0x55105e, 13000, 40000, "buildings" },     /* map packs: The Improved Classic places more than 13000 */
    };
    /* One structure per loaded vehicle model, 50 in the game: "push 50" with a one-byte operand, so 127 is the most it can say. */
    if (image_base == 0x400000 && image_size >= 0x200000 && !getenv("SA_STOCK_LIMITS")) {
        uint8_t *q = P(0x5b8fe3);
        if (q[0] == 0x6a && q[1] == 50) { q[1] = 127; LOG("room for vehicle structures raised from 50 to 127"); }
    }
    if (image_base != 0x400000 || image_size < 0x200000 || getenv("SA_STOCK_LIMITS")) return;
    for (size_t i = 0; i < sizeof limits / sizeof limits[0]; i++) {
        uint8_t *q = P(limits[i].at); uint32_t v; memcpy(&v, q + 1, 4);
        if (q[0] != 0x68 || v != limits[i].was) continue;           /* push <count> */
        memcpy(q + 1, &limits[i].now, 4);
        LOG("room for %s raised from %u to %u", limits[i].what, limits[i].was, limits[i].now);
    }
    /* Streaming memory: how many bytes of models and textures the game keeps loaded before it throws some out. Its
     * start-up routine sets 50 MiB ("mov [limit], 0x3200000" at 0x5b8e64), which high-resolution mods overrun at once;
     * the game then drops what it has just loaded and things stay undrawn. A plugin that patches the same instruction
     * or writes the limit later still wins, and so does a "memory" line in the game's stream.ini. */
    {
        uint8_t *q = P(0x5b8e64); uint32_t v; memcpy(&v, q + 6, 4);
        int mb = stream_mb >= 0 ? stream_mb : addrspace_mb >= 3072 ? 1024 : addrspace_mb / 4;
        if (mb && q[0] == 0xc7 && q[1] == 0x05 && *(uint32_t *)(q + 2) == 0x8A5A80 && v == 0x3200000) {
            /* Seven places compare the bytes in use with a target as signed numbers ("cmp eax, reg / jl" after reading
             * 0x8E4CB4), which goes wrong from 2048 MiB on: a target of 2 GiB or more counts as negative, so the
             * clean-up routines never think they are done and throw out all they can reach. Make them unsigned
             * (jl -> jb, jge -> jae); the routine that calls them (0x40e125) compares unsigned already. */
            static const struct { uint32_t at; uint8_t len, was[2], now[2]; } cmp[] = {
                { 0x4099c0, 1, { 0x7c }, { 0x72 } }, { 0x409a69, 1, { 0x7c }, { 0x72 } }, { 0x40d2c8, 1, { 0x7c }, { 0x72 } },
                { 0x40d3a7, 1, { 0x7c }, { 0x72 } }, { 0x40d7ce, 2, { 0x0f, 0x8c }, { 0x0f, 0x82 } },
                { 0x40e0ff, 1, { 0x7c }, { 0x72 } }, { 0x40e115, 1, { 0x7d }, { 0x73 } } };
            int ok = 1;
            for (unsigned i = 0; i < sizeof cmp / sizeof *cmp; i++) if (memcmp(P(cmp[i].at), cmp[i].was, cmp[i].len)) ok = 0;
            if (ok) for (unsigned i = 0; i < sizeof cmp / sizeof *cmp; i++) memcpy(P(cmp[i].at), cmp[i].now, cmp[i].len);
            else if (mb > 2047) { LOG("streaming memory kept to 2047 MiB: this executable's comparisons are not the known ones"); mb = 2047; }
            v = (uint32_t)mb << 20; memcpy(q + 6, &v, 4);
            LOG("streaming memory raised from 50 to %d MiB (-streammem MB changes it, -streammem 0 keeps the game's own)", mb);
        }
    }
    /* Entity reference records: 3000 in a fixed table, used only as a linked list. The routine at 0x5719b0 strings
     * them together: "mov eax, table / mov [free], eax / mov edx, 3000 / ... / mov [last record], 0". When the
     * list runs dry a pointer to an entity goes unrecorded and dangles once the entity is deleted, which crashes
     * later in whatever still uses it. Point the routine at a larger table of our own. */
    {
        enum { RECORDS = 24000 };
        uint8_t *q = P(0x5719b0); uint32_t table, count, last;
        memcpy(&table, q + 1, 4); memcpy(&count, q + 11, 4); memcpy(&last, q + 35, 4);
        if (q[0] == 0xb8 && table == 0xB9B9A8 && q[10] == 0xba && count == 3000 && q[33] == 0xc7 && q[34] == 0x05 && last == 0xBA1760) {
            uint32_t mine = G(lalloc(RECORDS * 8, 1)), n = RECORDS, end = mine + 8 * (RECORDS - 1);
            memcpy(q + 1, &mine, 4); memcpy(q + 11, &n, 4); memcpy(q + 35, &end, 4);
            reference_records = RECORDS;
            LOG("room for entity reference records raised from 3000 to %d", RECORDS);
        }
    }
    widen_model_stores();
    /* Draw lists. Each frame the game notes what is on screen in two arrays of 1000 pointers, things at 0xB75898
     * and far-detail models at 0xB748F8, with no check; their counts sit right after the first, so the 1003rd thing
     * on screen overwrites a count and the game writes through it (0x5534f2). A map pack with more objects in view
     * gets there. Every use reads "[index*4 + array]", so both are moved to room of our own with 10000 places. */
    {
        enum { PLACES = 10000 };
        static const uint32_t lod_at[] = { 0x5534F5, 0x553923, 0x553CB3 }, ent_at[] = { 0x553529, 0x553944, 0x553A53, 0x553B03 };
        int ok = 1; uint32_t v;
        for (int i = 0; i < 3; i++) { memcpy(&v, P(lod_at[i]), 4); if (v != 0xB748F8) ok = 0; }
        for (int i = 0; i < 4; i++) { memcpy(&v, P(ent_at[i]), 4); if (v != 0xB75898) ok = 0; }
        if (ok) {
            uint32_t lod = G(lalloc(PLACES * 4, 1)), ent = G(lalloc(PLACES * 4, 1));
            for (int i = 0; i < 3; i++) memcpy(P(lod_at[i]), &lod, 4);
            for (int i = 0; i < 4; i++) memcpy(P(ent_at[i]), &ent, 4);
            LOG("room for things drawn in one frame raised from 1000 to %d", PLACES);
        } else LOG("room for things drawn in one frame left alone: the code is not the game's own");
    }
    /* Things that hold a loaded model are kept in a list of 1000 links of 12 bytes ("push 12000" at 0x5b8e54 makes
     * it, "mov ecx, 12000" at 0x5b8eaf strings it together). When it is full the game takes the model away from the
     * oldest entry, so with a map pack pieces of the world come and go. */
    {
        enum { LINKS = 6000 };
        uint8_t *q1 = P(0x5b8e54), *q2 = P(0x5b8eaf); uint32_t v1, v2, now = LINKS * 12;
        memcpy(&v1, q1 + 1, 4); memcpy(&v2, q2 + 1, 4);
        if (q1[0] == 0x68 && v1 == 12000 && q2[0] == 0xb9 && v2 == 12000) {
            memcpy(q1 + 1, &now, 4); memcpy(q2 + 1, &now, 4);
            LOG("room for things holding a model raised from 1000 to %d", LINKS);
        }
    }
    /* Files in a model archive that belong to no object type (textures and models that scripts and mods ask for
     * by name) go into a list of 550 entries of 32 bytes ("push 550" at 0x5b8ddf, handed to the list's set-up
     * routine at 0x5322a0, which allocates by that number). Past 550 the game warns "Too many objects without
     * modelinfo structures" and drops the file, so whatever needed it later comes up empty. */
    {
        enum { FILES = 3000 };
        uint8_t *q = P(0x5b8ddf); uint32_t v, now = FILES, dest; memcpy(&v, q + 1, 4); memcpy(&dest, q + 8, 4);
        if (q[0] == 0x68 && v == 550 && q[7] == 0xe8 && 0x5b8ddf + 12 + dest == 0x5322a0) {
            memcpy(q + 1, &now, 4);
            LOG("room for archive files without an object type raised from 550 to %d", FILES);
        }
    }
}

/* Model stores. Every object type a map file defines gets a record from a fixed store, one store per kind: 92 for
 * animated objects ("anim" lines), 169 for timed ones, 70 for breakable ones, 51 for weapons. A map mod that defines
 * one more makes the game take the record after the last, which is the next store's memory, and it dies reading its
 * .ide files (0x4c675a at the 93rd animated object). The stores are plain arrays that the game also walks when it
 * shuts down, so they stay where they are. The routine that hands out a record is taken over instead, with a few
 * instructions of our own: while the game's store has room they do what the game did; after that the record comes
 * from extra room of ours, made as a copy of the store's last record, taken while it is still unused.
 * The takeover sits on the five bytes after the routine's first instruction, where no number is that a limit
 * adjuster would change, and is only made when the routine reads as the game's own. */
static void widen_model_stores(void)
{
    /* mid: what follows the routine's first instruction, up to the one that adds the store's address:
     * "push esi / lea esi, [eax+eax*N] / inc eax", or for the plain store "push esi / mov esi, eax / shl esi, 5". */
    static const struct { uint32_t fn, count_at, base, size, own, now; uint8_t midlen, mid[6]; const char *what; } st[5] = {
        { 0x4c6740, 0xB1E958, 0xB1E95C, 0x24, 92, 500, 5, { 0x56, 0x8d, 0x34, 0xc0, 0x40 }, "animated objects" },
        { 0x4c66b0, 0xB1C960, 0xB1C964, 0x24, 169, 1000, 5, { 0x56, 0x8d, 0x34, 0xc0, 0x40 }, "timed objects" },
        { 0x4c6650, 0xB1BF58, 0xB1BF5C, 0x24, 70, 300, 5, { 0x56, 0x8d, 0x34, 0xc0, 0x40 }, "breakable objects" },
        { 0x4c6710, 0xB1E158, 0xB1E15C, 0x28, 51, 200, 5, { 0x56, 0x8d, 0x34, 0x80, 0x40 }, "weapon models" },
        { 0x4c6620, 0xAAE950, 0xAAE954, 0x20, 14000, 30000, 6, { 0x56, 0x8b, 0xf0, 0xc1, 0xe6, 0x05 }, "plain objects" },
    };
    uint8_t *page = NULL;
    for (int i = 0; i < 5; i++) {
        uint8_t *q = P(st[i].fn); uint32_t a, b; memcpy(&a, q + 1, 4); memcpy(&b, q + 0xd, 4);
        if (q[0] != 0xa1 || a != st[i].count_at || memcmp(q + 5, st[i].mid, st[i].midlen) || b != st[i].base) {
            LOG("room for %s left alone: the routine is not the game's own (a limit adjuster changed it, or this is not 1.0 US)", st[i].what); continue;
        }
        if (!page && !(page = low_map(0x1000, 0))) return;      /* five times 0x200 fits */
        uint8_t *c = page + i * 0x200, *d = c + 0x100;                   /* code, then the template and the count of extras */
        uint32_t tmpl = G(d), extra_n = G(d + 0x30), cap = st[i].now - st[i].own;
        uint32_t extra = G(lalloc(cap * st[i].size, 1)), last = st[i].base + (st[i].own - 1) * st[i].size, words = st[i].size / 4;
        memset(d, 0, 0x40);
        int n = 0, j_l1, j_extra, orig, j_ok, j_s1, j_s2;
#define B(...) do { const uint8_t t_[] = { __VA_ARGS__ }; memcpy(c + n, t_, sizeof t_); n += sizeof t_; } while (0)
#define D(v) do { uint32_t v_ = (v); memcpy(c + n, &v_, 4); n += 4; } while (0)
        /* a limit adjuster loaded after us may point the routine at a store of its own: then it is its store, its rules */
        B(0x81, 0x3d); D(st[i].fn + 0xd); D(st[i].base); B(0x75, 0); j_s1 = n;
        B(0x81, 0x3d); D(st[i].fn + 1); D(st[i].count_at); B(0x75, 0); j_s2 = n;
        B(0x3d); D(st[i].own); B(0x73, 0); j_extra = n;                  /* cmp eax, own / jae EXTRA */
        B(0xc7, 0x05); D(extra_n); D(0);                                 /* the game's own store has room (again): ours starts afresh */
        B(0x83, 0x3d); D(tmpl); B(0x00, 0x75, 0); j_l1 = n;              /* template already taken? */
        B(0x56, 0x57, 0x51, 0xbe); D(last); B(0xbf); D(tmpl); B(0xb9); D(words); B(0xf3, 0xa5, 0x59, 0x5f, 0x5e);   /* the last record is still as the game made it */
        c[j_l1 - 1] = (uint8_t)(n - j_l1);
        orig = n;
        c[j_s1 - 1] = (uint8_t)(orig - j_s1); c[j_s2 - 1] = (uint8_t)(orig - j_s2);
        memcpy(c + n, st[i].mid, st[i].midlen); n += st[i].midlen;
        B(0xe9); D(st[i].fn + 5 + st[i].midlen - (G(c + n) + 4));   /* the game's own way on */
        c[j_extra - 1] = (uint8_t)(n - j_extra);
        B(0x83, 0x3d); D(tmpl); B(0x00, 0x74, 0); c[n - 1] = (uint8_t)(orig - n);        /* no template: as the game would */
        B(0xa1); D(extra_n); B(0x3d); D(cap); B(0x72, 0); j_ok = n;
        B(0xa1); D(st[i].count_at); B(0xeb, 0); c[n - 1] = (uint8_t)(orig - n);          /* our room is full too */
        c[j_ok - 1] = (uint8_t)(n - j_ok);
        B(0x69, 0xc0); D(st[i].size); B(0x05); D(extra);                 /* record = extra + n * size */
        B(0x56, 0x57, 0x51, 0x89, 0xc7, 0xbe); D(tmpl); B(0xb9); D(words); B(0xf3, 0xa5, 0x59, 0x5f, 0x89, 0xc6);
        B(0xff, 0x05); D(extra_n);
        B(0x8b, 0x06, 0x8b, 0xce, 0xff, 0x50, 0x18);                     /* the record's Init */
        B(0x8b, 0x4c, 0x24, 0x08, 0x89, 0x34, 0x8d); D(0xA9B0C8);        /* models[id] = record */
        B(0x8b, 0xc6, 0x5e, 0xc3);
#undef B
#undef D
        uint32_t rel = G(c) - (st[i].fn + 10);
        q[5] = 0xe9; memcpy(q + 6, &rel, 4);
        store_extra_n[i] = (uint32_t *)(d + 0x30);
        LOG("room for %s raised from %u to %u", st[i].what, st[i].own, st[i].now);
    }
}

/* A few Windows functions are so small and called so often (the game's C runtime asks for its
 * per-thread data on every rand() call, through three of them) that they are given as plain
 * 32-bit code, with no switch into the loader at all. They work on the thread block that FS
 * points at: the last error at +0x34 and the thread-local slots at +0xe10. */
static uint32_t fast_code[4];
static void setup_fast_calls(uint8_t *at)
{
    static const uint8_t get_error[] = { 0x64, 0xa1, 0x34, 0, 0, 0, 0xc3 };
    static const uint8_t set_error[] = { 0x8b, 0x44, 0x24, 0x04, 0x64, 0xa3, 0x34, 0, 0, 0, 0xc2, 0x04, 0 };
    static const uint8_t tls_get[] = { 0x8b, 0x4c, 0x24, 0x04, 0x83, 0xf9, 0x40, 0x73, 0x16, 0x64, 0x8b, 0x04, 0x8d, 0x10, 0x0e, 0, 0,
                                       0x64, 0xc7, 0x05, 0x34, 0, 0, 0, 0, 0, 0, 0, 0xc2, 0x04, 0, 0x31, 0xc0, 0xc2, 0x04, 0 };
    static const uint8_t tls_set[] = { 0x8b, 0x4c, 0x24, 0x04, 0x83, 0xf9, 0x40, 0x73, 0x14, 0x8b, 0x44, 0x24, 0x08, 0x64, 0x89, 0x04, 0x8d, 0x10, 0x0e, 0, 0,
                                       0xb8, 1, 0, 0, 0, 0xc2, 0x08, 0, 0x31, 0xc0, 0xc2, 0x08, 0 };
    const struct { const uint8_t *code; size_t size; } all[4] = { { get_error, sizeof get_error }, { set_error, sizeof set_error }, { tls_get, sizeof tls_get }, { tls_set, sizeof tls_set } };
    for (int i = 0; i < 4; i++) { memcpy(at, all[i].code, all[i].size); fast_code[i] = G(at); at += 64; }
}
static uint32_t fast_call_for(const struct import_def *d)
{
    static const char *const names[4] = { "GetLastError", "SetLastError", "TlsGetValue", "TlsSetValue" };
    if (trace || !fast_code[0] || strcasecmp(d->dll, "KERNEL32.dll")) return 0;
    for (int i = 0; i < 4; i++) if (!strcmp(d->name, names[i])) return fast_code[i];
    return 0;
}

static uint32_t make_stub(const struct import_def *d, uint32_t iat)
{
    uint32_t fast = fast_call_for(d);
    if (fast) return fast;
    if (nbound == stub_cap) die("too many imports");
    uint8_t *s = P(stub_base + nbound * 12);
    s[0] = 0x68; memcpy(s + 1, &nbound, 4);                  /* push idx */
    uint32_t in64 = stub_base - 4096 + (thunk_in64 - thunk_blob_start);
    s[5] = 0xea; memcpy(s + 6, &in64, 4); s[10] = 0x33; s[11] = 0;   /* jmp far 0x33:in64 */
    bound[nbound].def = d; bound[nbound].iat = iat;
    nbound++;
    return G(s);
}

uint32_t import_stub_for(const char *dll, const char *name)
{
    const struct import_def *d = find_def(dll, name);
    if (!d) return 0;
    pthread_mutex_lock(&stub_lock);
    uint32_t r = 0;
    for (int i = 0; i < nbound && !r; i++)
        if (bound[i].def == d) r = stub_base + i * 12;
    if (!r) r = make_stub(d, 0);
    pthread_mutex_unlock(&stub_lock);
    return r;
}

/* Make a host function callable from guest code (stdcall, or cdecl if nargs < 0). */
uint32_t export_fn(const char *owner, const char *name, int nargs, import_fn fn, const void *ctx)
{
    struct import_def *d = malloc(sizeof *d);
    d->dll = owner; d->name = name; d->nargs = nargs; d->fn = fn; d->ctx = ctx;
    pthread_mutex_lock(&stub_lock);
    uint32_t r = make_stub(d, 0);
    pthread_mutex_unlock(&stub_lock);
    return r;
}

static int missing;
static uint32_t main_tls_callbacks;

static void bind_thunks(const char *dll, uint32_t ilt, uint32_t iat)
{
    uint32_t *lookup = P(image_base + ilt), *slots = P(image_base + iat);
    for (int i = 0; lookup[i]; i++) {
        char ord[16]; const char *name;
        if (lookup[i] & 0x80000000u) { snprintf(ord, sizeof ord, "#%u", lookup[i] & 0xffff); name = ord; }
        else name = (char *)P(image_base + lookup[i] + 2);
        const struct import_def *d = find_def(dll, name);
        if (!d) { LOG("no definition for %s!%s", dll, name); missing++; continue; }
        slots[i] = make_stub(d, image_base + iat + 4 * i);
    }
}

static void map_image(const char *path)
{
    int fd = open(path, O_RDONLY);
    if (fd < 0) die("cannot open %s", path);
    file_size = lseek(fd, 0, SEEK_END);
    file = mmap(NULL, file_size, PROT_READ, MAP_PRIVATE, fd, 0);
    close(fd);
    if (file == MAP_FAILED || file_size < 0x200 || RD16(0) != 0x5a4d) die("not a PE file");
    uint32_t pe = RD32(0x3c), opt = pe + 24;
    if (RD32(pe) != 0x4550 || RD16(pe + 4) != 0x14c || RD16(opt) != 0x10b) die("not a 32-bit x86 PE image");
    int nsec = RD16(pe + 6);
    image_base = RD32(opt + 28); image_size = RD32(opt + 56);
    entry_point = image_base + RD32(opt + 16);
    if (!low_map(image_size, image_base)) die("cannot map image at %#x", image_base);
    memcpy(P(image_base), file, RD32(opt + 60));             /* headers */
    uint32_t sec = opt + RD16(pe + 20);
    for (int i = 0; i < nsec; i++, sec += 40) {
        uint32_t va = RD32(sec + 12), rsz = RD32(sec + 16), raw = RD32(sec + 20), vsz = RD32(sec + 8);
        if (rsz > vsz && vsz) rsz = vsz;
        if (raw + rsz > file_size || va + rsz > image_size) die("bad section %d", i);
        memcpy(P(image_base + va), file + raw, rsz);
        if (trace) LOG("section %-8.8s -> %#x (%#x bytes)", file + sec, image_base + va, vsz);
    }
    /* static imports */
    for (uint32_t *d = P(image_base + RD32(opt + 96 + 8)); RD32(opt + 96 + 8) && d[3]; d += 5)
        bind_thunks(P(image_base + d[3]), d[0] ? d[0] : d[4], d[4]);
    /* delay imports: bind eagerly instead of going through the image's own helper */
    for (uint32_t *d = P(image_base + RD32(opt + 96 + 8 * 13)); RD32(opt + 96 + 8 * 13) && d[1]; d += 8) {
        uint32_t fix = (d[0] & 1) ? 0 : image_base;
        bind_thunks(P(image_base + d[1] - fix), d[4] - fix, d[3] - fix);
    }
    if (missing) die("%d imports have no definition", missing);
    if (RD32(opt + 96 + 8 * 9)) {                            /* thread-local data of the program itself */
        uint32_t t = image_base + RD32(opt + 96 + 8 * 9);
        module_main_tls(t);
        main_tls_callbacks = *(uint32_t *)P(t + 12);
    }
    LOG("mapped %s at %#x-%#x, entry %#x, %d imports bound", path, image_base, image_base + image_size, entry_point, nbound);
}

/* ---- thread environment ----------------------------------------------- */

static void setup_thunks(void)
{
    uint8_t *page = low_map(4096 + stub_cap * 12, 0);
    if (!page) die("no low memory for thunks");
    memcpy(page, thunk_blob_start, thunk_blob_end - thunk_blob_start);
    /* Every call from the game into the loader has to put the host's thread pointer back. The
     * portable way is a system call; where the processor and kernel allow it, the one-instruction
     * way (wrfsbase) replaces it, which matters when the game makes such calls by the hundred
     * thousand per frame. */
    if ((getauxval(AT_HWCAP2) & 2) && !getenv("SA_NO_FSGSBASE")) {
        static const uint8_t slow[12] = { 0xbf, 0x02, 0x10, 0, 0, 0xb8, 0x9e, 0, 0, 0, 0x0f, 0x05 };   /* mov $ARCH_SET_FS,%edi; mov $158,%eax; syscall */
        static const uint8_t fast[12] = { 0xf3, 0x48, 0x0f, 0xae, 0xd6, 0x0f, 0x1f, 0x80, 0, 0, 0, 0 };   /* wrfsbase %rsi; 7-byte nop */
        int patched = 0;
        for (uint8_t *q = page; q + 12 <= page + (thunk_blob_end - thunk_blob_start); q++)
            if (!memcmp(q, slow, 12)) { memcpy(q, fast, 12); patched++; }
        if (trace) LOG("fast thread-pointer switch in %d places", patched);
    }
    *(uint64_t *)(page + (thunk_disp - thunk_blob_start)) = (uint64_t)import_dispatch;
    uint8_t *r = page + 4096 - 16;                            /* return stub for call32 */
    uint32_t ret64 = G(page) + (thunk_ret64 - thunk_blob_start);
    r[0] = 0xea; memcpy(r + 1, &ret64, 4); r[5] = 0x33; r[6] = 0;
    ret_stub = G(r);
    if (!getenv("SA_NO_FAST_CALLS")) setup_fast_calls(page + 2048);
    stub_base = G(page) + 4096;
    bound = calloc(stub_cap, sizeof *bound);
}

static void setup_teb(uint32_t stack_top, uint32_t stack_bottom)
{
    static int next_ldt = 1;
    uint32_t *t = low_map(0x3000, 0);
    uint32_t *peb = (uint32_t *)((char *)t + 0x2000);
    uint64_t hostfs;
    syscall(SYS_arch_prctl, ARCH_GET_FS, &hostfs);
    t[0] = 0xffffffff;                      /* SEH chain end */
    t[1] = stack_top; t[2] = stack_bottom;
    t[6] = G(t);                            /* self */
    t[8] = getpid(); t[9] = syscall(SYS_gettid);
    t[12] = G(peb);
    peb[2] = image_base;
    {   /* PEB+0x10: the process parameters. Newer C runtimes read a flag word in it when a thread starts; an empty block will do. */
        static uint32_t params;
        if (!params) params = G(low_map(0x1000, 0));
        peb[4] = params;
    }
    *(uint64_t *)((char *)t + 0x1000) = hostfs;
    struct user_desc d = { .entry_number = __atomic_fetch_add(&next_ldt, 1, __ATOMIC_RELAXED),
                           .base_addr = G(t), .limit = 0xfffff, .seg_32bit = 1,
                           .limit_in_pages = 1, .useable = 1 };
    if (syscall(SYS_modify_ldt, 0x11, &d, sizeof d)) die("modify_ldt failed; the kernel must allow 32-bit segments");
    cur_teb = t;
    fs_sel = (d.entry_number << 3) | 7;
}

static __thread void (*thread_fn)(void *);
static __thread void *thread_arg;
static void thread_tramp(void) { thread_fn(thread_arg); }

static struct { uint32_t base, size; } guest_stacks[64]; static int nguest_stacks;   /* for the memory log */
/* Give the calling host thread a guest stack, TEB and FS selector, then run fn on that stack. */
void guest_thread_run(void (*fn)(void *), void *arg, size_t stack_size)
{
    if (stack_size < (1u << 20)) stack_size = 1u << 20;
    char *stack = low_map(stack_size, 0);
    if (!stack) die("no memory for a guest stack");
    { int i = __atomic_fetch_add(&nguest_stacks, 1, __ATOMIC_RELAXED); if (i < 64) { guest_stacks[i].base = G(stack); guest_stacks[i].size = (uint32_t)stack_size; } else nguest_stacks = 64; }
    setup_teb(G(stack + stack_size), G(stack));
    module_tls_attach();
    thread_fn = fn; thread_arg = arg;
    run_on_stack(stack + stack_size - 64, thread_tramp);
}

/* More for a crash report: where each address belongs, what the registers point at, and how full the game's tables are.
 * Memory is read through the kernel, so a wild pointer gives "unreadable" and not a second crash. */
static int safe_read(uint32_t at, void *out, size_t n)
{
    struct iovec l = { out, n }, r = { (void *)(uintptr_t)at, n };
    return process_vm_readv(getpid(), &l, 1, &r, 1, 0) == (ssize_t)n;
}
static void where(const char *label, uint32_t a)
{
    uint32_t off = 0; const char *m = module_containing(a, &off);
    if (m) fprintf(stderr, "[sa]   %s %08x is %s+%#x\n", label, a, m, off);
    else if (a >= image_base && a < image_base + image_size) fprintf(stderr, "[sa]   %s %08x is in the game\n", label, a);
}
static int free_references(void);
static void crash_details(greg_t *g, uint32_t *sp)
{
    static const struct { int reg; const char *name; } regs[] = { { REG_RAX, "eax" }, { REG_RCX, "ecx" }, { REG_RDX, "edx" }, { REG_RSI, "esi" }, { REG_RDI, "edi" }, { REG_RBP, "ebp" } };
    where("ip", (uint32_t)g[REG_RIP]);
    for (int i = 0; i < 48; i++) { uint32_t v; if (!safe_read((uint32_t)(uintptr_t)(sp + i), &v, 4)) break; if (v >= 0x401000) { char l[16]; snprintf(l, sizeof l, "stack+%d", i * 4); where(l, v); } }
    for (size_t i = 0; i < sizeof regs / sizeof regs[0]; i++) {
        uint32_t a = (uint32_t)g[regs[i].reg], w[8];
        if (a < 0x10000) continue;
        if (!safe_read(a, w, sizeof w)) { fprintf(stderr, "[sa]   %s points at unreadable memory\n", regs[i].name); continue; }
        fprintf(stderr, "[sa]   at %s: %08x %08x %08x %08x %08x %08x %08x %08x\n", regs[i].name, w[0], w[1], w[2], w[3], w[4], w[5], w[6], w[7]);
    }
    if (image_base != 0x400000) return;
    static const struct { uint32_t at; const char *name; } pools[] = { { 0xB74490, "peds" }, { 0xB74494, "vehicles" }, { 0xB7449C, "objects" }, { 0xB744A8, "tasks" }, { 0xB744AC, "events" }, { 0xB744C0, "ped minds" } };
    fprintf(stderr, "[sa]   in use:");
    for (size_t i = 0; i < sizeof pools / sizeof pools[0]; i++) {
        uint32_t pool, q[3]; int8_t flags[4096]; uint32_t used = 0;
        if (!safe_read(pools[i].at, &pool, 4) || !safe_read(pool, q, 12) || q[2] > sizeof flags || !safe_read(q[1], flags, q[2])) continue;
        for (uint32_t k = 0; k < q[2]; k++) used += flags[k] >= 0;
        fprintf(stderr, " %s %u/%u,", pools[i].name, used, q[2]);
    }
    fprintf(stderr, " reference records free %d; %llu s since start\n", free_references(), (unsigned long long)(time(NULL) - start_time));
    {   /* model lists: the game's own count, plus what went into our extra room */
        static const struct { uint32_t count_at; const char *what; } ml[5] = { { 0xB1E958, "animated" }, { 0xB1C960, "timed" }, { 0xB1BF58, "breakable" }, { 0xB1E158, "weapon" }, { 0xAAE950, "plain" } };
        fprintf(stderr, "[sa]   model lists:");
        for (int i = 0; i < 5; i++) if (store_extra_n[i]) fprintf(stderr, " %s %u+%u%s", ml[i].what, *(uint32_t *)P(ml[i].count_at), *store_extra_n[i], *(store_extra_n[i] - 12) ? "" : " (no template)");
        fprintf(stderr, "\n");
    }
}
/* -memlog: one line a second about where the game's memory stands, written out at once so that the
 * last line survives a crash. Runs on its own thread and only reads. */
static uint32_t stack_touched(int i)                        /* bytes of a guest stack that were ever used */
{
    unsigned char vec[2048]; uint32_t pages = guest_stacks[i].size / 4096, n = 0;
    if (pages > sizeof vec) pages = sizeof vec;             /* the top 8 MiB at most */
    uintptr_t from = (uintptr_t)guest_stacks[i].base + guest_stacks[i].size - pages * 4096u;
    if (mincore((void *)from, pages * 4096u, vec)) return 0;
    for (uint32_t k = 0; k < pages; k++) n += vec[k] & 1;
    return n * 4096u;
}
/* One reading of where memory stands, in KiB: shared by the memory log and by what plugins may ask (sa_loader_memstats). */
struct mem_sample { uint64_t limit, mapped, resident, free_, largest_free, heap, outside; uint32_t main_stack, other_stack; int threads; };
static void mem_sample_take(struct mem_sample *m)
{
    /* the kernel's list of mappings with what is resident of each: below the limit is the game's side, above is ours, DXVK's and the driver's */
    uint64_t low_map = 0, low_rss = 0, high_rss = 0, largest = 0, prev = 0x10000, limit = low_get_limit(), a = 0, b = 0;
    FILE *f = fopen("/proc/self/smaps", "r"); char line[512];
    if (f) {
        while (fgets(line, sizeof line, f)) {
            unsigned long long x, y, kb;
            if (sscanf(line, "%llx-%llx ", &x, &y) == 2 && strchr(line, '-') < strchr(line, ' ')) {
                a = x; b = y;
                if (a < limit) { if (a > prev && a - prev > largest) largest = a - prev; low_map += (b < limit ? b : limit) - a; if (b > prev) prev = b; }
            } else if (sscanf(line, "Rss: %llu kB", &kb) == 1) { if (a < 0x100000000ull) low_rss += kb; else high_rss += kb; }
        }
        fclose(f);
        if (prev < limit && limit - prev > largest) largest = limit - prev;
    }
    uint64_t mapped, live; low_stats(&mapped, &live);
    int n = nguest_stacks;
    m->main_stack = (n ? stack_touched(0) : 0) / 1024; m->other_stack = 0; m->threads = n;
    for (int i = 1; i < n; i++) { uint32_t t = stack_touched(i) / 1024; if (t > m->other_stack) m->other_stack = t; }
    m->limit = limit / 1024; m->mapped = low_map / 1024; m->resident = low_rss; m->free_ = (limit - 0x10000 - low_map) / 1024;
    m->largest_free = largest / 1024; m->heap = live / 1024; m->outside = high_rss;
}
/* For plugins: GetProcAddress(GetModuleHandleA("kernel32.dll"), "sa_loader_memstats") gives this function here and
 * nothing on Windows. stdcall (uint32_t *out, uint32_t bytes): fills as many 32-bit fields as fit, all sizes in KiB,
 * and returns the bytes written. Reading the kernel's list takes a few milliseconds: call it once a second, not per frame.
 * Fields: version (1), limit, mapped, resident, free, largest free block, loader heap, resident outside the game's
 * range, main stack peak, deepest other stack peak, guest threads, renderer (0 DXVK, 1 OpenGL). */
uint64_t loader_memstats_call(uint32_t *a)
{
    struct mem_sample m; mem_sample_take(&m);
    uint32_t v[12] = { 1, (uint32_t)m.limit, (uint32_t)m.mapped, (uint32_t)m.resident, (uint32_t)m.free_, (uint32_t)m.largest_free, (uint32_t)m.heap,
                       m.outside > 0xffffffffu ? 0xffffffffu : (uint32_t)m.outside, m.main_stack, m.other_stack, (uint32_t)m.threads, (uint32_t)(d3d9_uses_opengl() != 0) };
    uint32_t n = a[1] < sizeof v ? a[1] & ~3u : sizeof v;
    if (!a[0]) return 0;
    memcpy(P(a[0]), v, n);
    return n;
}
/* SA_PEDLOG=1: a count of the street pedestrians the game has made, by kind, with what decides whether one of
 * them draws a weapon when a fight starts: who made it (the game's population code or a script), the random
 * number it was given at birth, and whether it holds a weapon already. For finding out why armed pedestrians
 * have become rare with some set of mods. Reads the game's memory only. */
static void *pedlog_thread(void *arg)
{
    (void)arg;
    static uint8_t seen[1024]; enum { KINDS = 5 }; static const char *kind_name[KINDS] = { "gang", "dealer", "criminal", "prostitute", "other" };
    unsigned made[KINDS] = { 0 }, by_script[KINDS] = { 0 }, low200[KINDS] = { 0 }, low400[KINDS] = { 0 }, armed[KINDS] = { 0 }, pending[KINDS] = { 0 }, ticks = 0;
    for (;;) {
        usleep(250000);
        uint32_t pool = *(uint32_t *)P(0xB74490);
        if (!pool) continue;
        uint32_t objs = ((uint32_t *)P(pool))[0], flags = ((uint32_t *)P(pool))[1]; int size = (int)((uint32_t *)P(pool))[2];
        for (int i = 0; objs && flags && i < size && i < 1024; i++) {
            uint8_t f = *(uint8_t *)P(flags + (uint32_t)i);
            if (f & 0x80) { seen[i] = 0; continue; }
            if (seen[i] == (uint8_t)(f | 0x80)) continue;
            uint8_t *ped = P(objs + (uint32_t)i * 0x7C4); uint32_t type = *(uint32_t *)(ped + 0x598);
            if (type < 2) { seen[i] = f | 0x80; continue; }                       /* the players */
            if (!*(uint32_t *)(ped + 0x18)) continue;                              /* not drawn yet: look again next time */
            seen[i] = f | 0x80;
            int k = type >= 7 && type <= 16 ? 0 : type == 17 ? 1 : type == 20 ? 2 : type == 22 ? 3 : 4, has = 0;
            unsigned seed = *(uint16_t *)(ped + 0x20) & 0x3ff;
            for (int w = 1; w < 13; w++) if (*(uint32_t *)(ped + 0x5A0 + w * 0x1C)) has = 1;
            made[k]++; by_script[k] += ped[0x484] == 2; low200[k] += seed < 200; low400[k] += seed < 400; armed[k] += has; pending[k] += *(uint32_t *)(ped + 0x710) != 0x37;
        }
        if (ticks == 239 && strchr(getenv("SA_PEDLOG"), '/')) {            /* a minute in: which parts of the game's code have plugins rewritten? */
            char exe[PATH_MAX + 16]; snprintf(exe, sizeof exe, "%s/gta_sa.exe", game_dir);
            FILE *in = fopen(exe, "rb"), *out = fopen(getenv("SA_PEDLOG"), "w"); enum { AT = 0x401000, OFF = 0x400, LEN = 0x456000 };
            uint8_t *file = malloc(LEN);
            if (in && out && !fseek(in, OFF, SEEK_SET) && fread(file, 1, LEN, in) == LEN) {
                const uint8_t *mem = P(AT);
                for (uint32_t i = 0; i < LEN; i++) if (mem[i] != file[i]) { uint32_t j = i; while (j < LEN && (mem[j] != file[j] || (j + 4 < LEN && memcmp(mem + j, file + j, 5)))) j++; fprintf(out, "%x %x\n", AT + i, AT + j); i = j; }
            }
            if (in) fclose(in);
            if (out) fclose(out);
            free(file);
        }
        if (++ticks % 40 == 0)
            for (int k = 0; k < KINDS; k++)
                LOG("pedestrians %-10s made %4u | by a script %3u | number under 200: %3u, under 400: %3u (of 1024) | armed when first seen %3u, weapon on its way %3u",
                    kind_name[k], made[k], by_script[k], low200[k], low400[k], armed[k], pending[k]);
    }
    return NULL;
}
static void *memlog_thread(void *arg)
{
    FILE *out = arg;
    fprintf(out, "seconds,low_mapped_mb,low_resident_mb,low_free_mb,low_largest_free_mb,low_limit_mb,loader_heap_mb,outside_resident_mb,total_resident_mb,"
                 "main_stack_kb,deepest_other_stack_kb,threads,streaming_used_mb,streaming_limit_mb,peds,vehicles,objects,tasks,events,references_free\n");
    for (;;) {
        struct mem_sample m; mem_sample_take(&m);
        uint32_t su = 0, sl = 0; int refs = -1; uint32_t used[5] = { 0 };
        if (image_base == 0x400000) {
            static const uint32_t pools[5] = { 0xB74490, 0xB74494, 0xB7449C, 0xB744A8, 0xB744AC };
            safe_read(0x8E4CB4, &su, 4); safe_read(0x8A5A80, &sl, 4);
            for (int i = 0; i < 5; i++) {
                uint32_t pool, q[3]; int8_t flags[8192];
                if (!safe_read(pools[i], &pool, 4) || pool < 0x10000 || !safe_read(pool, q, 12) || q[2] > sizeof flags || !safe_read(q[1], flags, q[2])) continue;
                for (uint32_t k = 0; k < q[2]; k++) used[i] += flags[k] >= 0;
            }
            uint32_t r; refs = 0;
            if (safe_read(0xBA1768, &r, 4)) while (r >= 0x10000 && refs <= reference_records && safe_read(r, &r, 4)) refs++;
        }
        fprintf(out, "%llu,%.1f,%.1f,%.1f,%.1f,%.0f,%.1f,%.1f,%.1f,%u,%u,%d,%.1f,%.1f,%u,%u,%u,%u,%u,%d\n",
                (unsigned long long)(time(NULL) - start_time), m.mapped / 1024.0, m.resident / 1024.0, m.free_ / 1024.0, m.largest_free / 1024.0, m.limit / 1024.0,
                m.heap / 1024.0, m.outside / 1024.0, (m.resident + m.outside) / 1024.0, m.main_stack, m.other_stack, m.threads,
                su / 1048576.0, sl / 1048576.0, used[0], used[1], used[2], used[3], used[4], refs);
        fflush(out);
        sleep(1);
    }
    return NULL;
}
static void memlog_start(void)
{
    const char *env = getenv("SA_MEMLOG"); char path[PATH_MAX];
    if (env && *env && strcmp(env, "1")) snprintf(path, sizeof path, "%s", env);
    else {
        char dir[PATH_MAX - 64]; struct tm tm; time_t now = time(NULL); localtime_r(&now, &tm);
        snprintf(dir, sizeof dir, "%s", loader_data_dir());
        snprintf(path, sizeof path, "%s/memlog-%04d%02d%02d-%02d%02d%02d.csv", dir, tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday, tm.tm_hour, tm.tm_min, tm.tm_sec);
    }
    FILE *out = fopen(path, "w");
    if (!out) { LOG("memory log: cannot write %s", path); return; }
    LOG("memory log: one line a second goes to %s", path);
    pthread_t t; pthread_create(&t, NULL, memlog_thread, out); pthread_detach(t);
}
/* ImVehFt 2.1.1 (the build whose emergency-light loop is at +0x57d3): its .eml files list the flashing lights of a
 * model, and it expects that model to carry a "light_em" part for every one of them, as the vehicle models made for
 * the mod do. For any other model of that id (the game's own, or an HD replacement) the list entries keep a null
 * pointer, and the loop reads through it as soon as such a vehicle's siren is on. Leave that one light out and go on
 * with the next. Returns 1 when the fault was this one. Runs before anything else in the handler: no library calls. */
static int imvehft_light_guard(greg_t *g)
{
    static const uint8_t sig[] = { 0x8b,0x50,0x0c, 0x88,0x58,0x08, 0x8a,0x52,0x02, 0x88,0x50,0x09, 0x8b,0x70,0x0c, 0x38,0x5e,0x03 };
    static int told;
    uint32_t ip = (uint32_t)g[REG_RIP], off = ip & 0xffff, base = ip - off;
    if ((g[REG_CSGSFS] & 0xffff) != 0x23 || (off != 0x57fb && off != 0x5804)) return 0;
    if (off == 0x57fb ? g[REG_RDX] != 0 : g[REG_RSI] != 0) return 0;
    const uint8_t *q = P(base + 0x57f5), *next = P(base + 0x5848);
    for (unsigned i = 0; i < sizeof sig; i++) if (q[i] != sig[i]) return 0;
    if (next[0] != 0x8b || next[1] != 0x15 || next[6] != 0x33 || next[7] != 0xdb || next[8] != 0x42) return 0;
    g[REG_RIP] = base + 0x5848;                 /* "mov edx, [light counter] / xor ebx, ebx / inc edx": on to the next light */
    if (!told) {
        static const char msg[] = "[sa] ImVehFt: a vehicle with its siren on has no \"light_em\" parts for the lights its .eml file lists "
            "(the model is not one made for ImVehFt). Those lights are left out instead of stopping the game; removing that model's "
            ".eml from ImVehFt/eml stops this message.\n";
        told = 1;
        long r;                                 /* a bare system call: the C library's write() needs the host's FS base */
        __asm__ volatile("syscall" : "=a"(r) : "a"((long)SYS_write), "D"(2L), "S"(msg), "d"((long)(sizeof msg - 1)) : "rcx", "r11", "memory");
        (void)r;
    }
    return 1;
}
/* The same build, its routine for each material of a vehicle being prepared for drawing (+0x76f0). It works out the
 * address of its own record for "the vehicle now being drawn", which it noted earlier, and at +0x7986 reads a flag in
 * it. When that vehicle is gone by then (blown up and removed, while another one is being built, as a mission does)
 * the record's address comes out as null. The flag only chooses extra treatment for certain materials: take the
 * "flag is off" way, which is where the instruction's own branch leads. */
static int imvehft_record_guard(greg_t *g)
{
    static const uint8_t sig[] = { 0x8b,0x45,0xf8, 0x80,0x78,0x20,0x00, 0x0f,0x84,0x9d,0x00,0x00,0x00 };
    static int told;
    uint32_t ip = (uint32_t)g[REG_RIP], off = ip & 0xffff, base = ip - off;
    if ((g[REG_CSGSFS] & 0xffff) != 0x23 || off != 0x7986 || g[REG_RAX] != 0) return 0;
    const uint8_t *q = P(base + 0x7983);
    for (unsigned i = 0; i < sizeof sig; i++) if (q[i] != sig[i]) return 0;
    g[REG_RIP] = base + 0x7a2d;
    if (!told) {
        static const char msg[] = "[sa] ImVehFt: it had no record for the vehicle it believed was being drawn (that vehicle is gone); "
            "its extra material treatment is left out for this one instead of stopping the game.\n";
        told = 1;
        long r;
        __asm__ volatile("syscall" : "=a"(r) : "a"((long)SYS_write), "D"(2L), "S"(msg), "d"((long)(sizeof msg - 1)) : "rcx", "r11", "memory");
        (void)r;
    }
    return 1;
}
static void on_fault(int sig, siginfo_t *si, void *uc_)
{
    if (sig == SIGSEGV && imvehft_light_guard(((ucontext_t *)uc_)->uc_mcontext.gregs)) return;
    if (sig == SIGSEGV && imvehft_record_guard(((ucontext_t *)uc_)->uc_mcontext.gregs)) return;
    /* FS may still be the guest selector, whose base is the TEB: restore the host TLS base first. */
    unsigned sel; uint64_t hostfs;
    __asm__ volatile("mov %%fs, %0" : "=r"(sel));
    if (sel) {
        __asm__ volatile("mov %%fs:0x1000, %0" : "=r"(hostfs));
        __asm__ volatile("syscall" : : "a"((long)SYS_arch_prctl), "D"((long)ARCH_SET_FS), "S"(hostfs) : "rcx", "r11", "memory");
    }
    ucontext_t *uc = uc_; greg_t *g = uc->uc_mcontext.gregs;
    fprintf(stderr, "[sa] signal %d at ip=%#llx cs=%#llx addr=%p\n"
            "[sa] eax=%08llx ebx=%08llx ecx=%08llx edx=%08llx esi=%08llx edi=%08llx ebp=%08llx esp=%08llx\n",
            sig, g[REG_RIP], g[REG_CSGSFS] & 0xffff, si->si_addr, g[REG_RAX], g[REG_RBX], g[REG_RCX],
            g[REG_RDX], g[REG_RSI], g[REG_RDI], g[REG_RBP], g[REG_RSP]);
    if ((g[REG_CSGSFS] & 0xffff) == 0x23 && g[REG_RSP] < 0xfffffff0u) {
        uint32_t *sp = (uint32_t *)g[REG_RSP];
        fprintf(stderr, "[sa] stack:");
        for (int i = 0; i < 12; i++) fprintf(stderr, " %08x", sp[i]);
        fputc('\n', stderr);
        crash_details(g, sp);
        /* Describe the crash the Windows way on the thread's own stack, a little below where it happened, and let
         * the thread continue in the loader's dispatch routine (compat.c): handlers that guard the failing code get
         * their turn, then a crash reporter plugin, then the program ends. */
        if (g[REG_RSP] > 0x20000 && loader_fault_entry()) {
            uint32_t esp = ((uint32_t)g[REG_RSP] - 0x2000) & ~15u, *rec = P(esp + 0x400), *ctx = P(esp + 0x500), *frame = P(esp);
            memset(rec, 0, 80); memset(ctx, 0, 716);
            rec[0] = sig == SIGFPE ? 0xC0000094u : sig == SIGILL ? 0xC000001Du : sig == SIGBUS ? 0xC0000006u : 0xC0000005u;
            rec[3] = (uint32_t)g[REG_RIP];
            if (sig == SIGSEGV) { rec[4] = 2; rec[5] = (g[REG_ERR] & 2) ? 1 : 0; rec[6] = (uint32_t)(uintptr_t)si->si_addr; }
            ctx[0] = 0x10007;
            ctx[35] = ctx[36] = ctx[37] = ctx[38] = 0x2b;                      /* gs fs es ds as a 32-bit Windows program has them */
            ctx[39] = (uint32_t)g[REG_RDI]; ctx[40] = (uint32_t)g[REG_RSI]; ctx[41] = (uint32_t)g[REG_RBX]; ctx[42] = (uint32_t)g[REG_RDX];
            ctx[43] = (uint32_t)g[REG_RCX]; ctx[44] = (uint32_t)g[REG_RAX]; ctx[45] = (uint32_t)g[REG_RBP]; ctx[46] = (uint32_t)g[REG_RIP];
            ctx[47] = 0x23; ctx[48] = (uint32_t)g[REG_EFL]; ctx[49] = (uint32_t)g[REG_RSP]; ctx[50] = 0x2b;
            frame[0] = 0; frame[1] = esp + 0x400; frame[2] = esp + 0x500; frame[3] = (uint32_t)(128 + sig);
            g[REG_RIP] = loader_fault_entry(); g[REG_RSP] = esp;
            if (sel) __asm__ volatile("mov %0, %%fs" : : "r"(sel));            /* the game's own thread block again, as it was at the crash */
            return;
        }
    }
    _exit(128 + sig);
}

char guest_exe_name[PATH_MAX] = "gta_sa.exe";
static char *guest_cmdline;
static int plain_program;                     /* not the game: a helper program run on its own, without plugins */
const char *loader_cmdline(void) { return guest_cmdline; }

static void start_guest(void *unused)
{
    for (uint32_t c = main_tls_callbacks; c && *(uint32_t *)P(c); c += 4) guest_call(*(uint32_t *)P(c), 3, image_base, 1, 0);
    if (!plain_program) { raise_game_limits(); radio_menu_guard(); game_bug_fixes(); module_load_plugins(); }
    loader_fault_entry();                     /* made now, so that nothing has to be set up while handling a crash */
    LOG("entering guest entry point %#x in 32-bit mode", entry_point);
    uint64_t r = guest_call(entry_point, 0);
    LOG("guest entry point returned %#x", (uint32_t)r);
}

/* A helper program started by the game leaves when the game is gone, however the game ended. */
static void *watch_parent(void *arg)
{
    pid_t parent = (pid_t)(intptr_t)arg;
    while (getppid() == parent) sleep(1);
    _exit(0);
}


/* ---- SA_PROFILE=1: a sampling profiler, reported with the frame rate lines of SA_FPS ---- */
#define NSAMP 65536
static uint64_t samples[NSAMP]; static volatile unsigned nsamp;
static void on_prof(int sig, siginfo_t *si, void *uc_)
{
    ucontext_t *uc = uc_; greg_t *g = uc->uc_mcontext.gregs;
    unsigned i = __atomic_fetch_add(&nsamp, 1, __ATOMIC_RELAXED);
    if (i < NSAMP) samples[i] = (uint64_t)g[REG_RIP] | ((g[REG_CSGSFS] & 0xffff) == 0x23 ? 1ull << 63 : 0);
}
static int cmp_u64(const void *a, const void *b) { uint64_t x = *(const uint64_t *)a, y = *(const uint64_t *)b; return x < y ? -1 : x > y; }
/* SA_POOLS=1 (with SA_FPS=1): how full the game's fixed-size object pools are. The addresses are
 * the widely documented pool pointers of San Andreas 1.0 US; each pool is { objects, flags, size },
 * and a flag byte with its top bit clear marks a slot in use. */
/* The game keeps a fixed list of 3000 records of "this pointer refers to that entity", so it can clear the
 * pointers when the entity is deleted. Free records hang off the pointer at 0xBA1768 (SA 1.0 US). When none
 * is left a new pointer goes unrecorded, and is left dangling once its entity is deleted. */
static int free_references(void)
{
    if (image_base != 0x400000) return -1;
    int n = 0;
    for (uint32_t r = *(uint32_t *)P(0xBA1768); r >= 0x10000 && n <= reference_records; r = *(uint32_t *)P(r)) n++;
    return n;
}
static void pools_report(void)
{
    static int on = -1;
    if (on < 0) on = getenv("SA_POOLS") != NULL && image_base == 0x400000;
    if (!on) return;
    static const struct { uint32_t at; const char *name; } pools[] = {
        { 0xB74490, "peds" }, { 0xB74494, "vehicles" }, { 0xB7449C, "objects" }, { 0xB744A4, "collision models" }, { 0xB744A8, "tasks" },
        { 0xB744AC, "events" }, { 0xB744B0, "point routes" }, { 0xB744B8, "node routes" }, { 0xB744BC, "task allocators" },
        { 0xB744C0, "ped minds" }, { 0xB744C4, "ped attractors" }, { 0xB4E680, "vehicle structures" },
    };
    char line[512]; int n = 0;
    for (size_t i = 0; i < sizeof pools / sizeof pools[0]; i++) {
        uint32_t pool = *(uint32_t *)P(pools[i].at);
        if (pool < 0x10000) continue;
        const uint32_t *q = P(pool); uint32_t size = q[2], used = 0;
        if (q[1] < 0x10000 || size > 1000000) continue;
        const int8_t *flags = P(q[1]);
        for (uint32_t k = 0; k < size; k++) used += flags[k] >= 0;
        n += snprintf(line + n, sizeof line - n, "%s%s %u/%u", n ? ", " : "", pools[i].name, used, size);
    }
    if (n) fprintf(stderr, "[sa] pools: %s; entity reference records free %d of %d\n", line, free_references(), reference_records);
    /* streaming: memory in use and allowed (the documented counters of 1.0 US), in MiB */
    /* loaded models: the streaming table has 20 bytes per model with its load state at +0x10 (1 = in memory);
     * models 400 to 611 are vehicles, 7 to 288 ordinary pedestrians */
    { const char *want = getenv("SA_VEHICLE_MODELS");      /* experiment: how many vehicle models the game tries to keep loaded */
      if (want && *(uint32_t *)P(0x8A5A84) == 22) *(uint32_t *)P(0x8A5A84) = (uint32_t)atoi(want); }
    const uint8_t *info = P(0x8E4CC0); int cars = 0, peds = 0;
    static uint8_t ever[212], before[212]; int distinct = 0, changed = 0;
    for (int id = 400; id <= 611; id++) {
        int in = info[id * 20 + 0x10] == 1;
        cars += in; ever[id - 400] |= in; distinct += ever[id - 400];
        changed += in && !before[id - 400]; before[id - 400] = in;
    }
    {   /* which models are on the road: the vehicle pool has 2584-byte entries with the model number at +0x22 */
        const uint32_t *vp = P(*(uint32_t *)P(0xB74494)); char list[700]; int n = 0;
        if (vp && vp[0] > 0x10000) {
            const int8_t *fl = P(vp[1]);
            for (uint32_t k = 0; k < vp[2] && n < 680; k++)
                if (fl[k] >= 0) n += snprintf(list + n, sizeof list - n, " %u", *(uint16_t *)((uint8_t *)P(vp[0]) + k * 2584 + 0x22));
            list[n] = 0;
            fprintf(stderr, "[sa] on the road:%s\n", list);
        }
    }
    fprintf(stderr, "[sa] vehicle models: %d new since the last report, %d different ones seen so far\n", changed, distinct);
    for (int id = 7; id <= 288; id++) peds += info[id * 20 + 0x10] == 1;
    fprintf(stderr, "[sa] streaming: %.1f of %.1f MiB; %d vehicle models loaded (wanted: %u), %d pedestrian models\n",
            *(uint32_t *)P(0x8E4CB4) / 1048576.0, *(uint32_t *)P(0x8A5A80) / 1048576.0, cars, *(uint32_t *)P(0x8A5A84), peds);
}
void profile_report(void)
{
    pools_report();
    static int on = -1;
    if (on < 0) {
        on = getenv("SA_PROFILE") != NULL;
        if (on) {
            struct sigaction sa = { .sa_sigaction = on_prof, .sa_flags = SA_SIGINFO | SA_RESTART };
            sigaction(SIGPROF, &sa, NULL);
            struct itimerval it = { { 0, 2000 }, { 0, 2000 } };
            setitimer(ITIMER_PROF, &it, NULL);
        }
        return;
    }
    if (!on) return;
    unsigned n = nsamp < NSAMP ? nsamp : NSAMP, guest = 0;
    if (!n) return;
    static struct { char name[96]; unsigned count; } top[4096]; int ntop = 0;
    for (unsigned i = 0; i < n; i++) {
        char name[96]; uint64_t v = samples[i];
        if (v >> 63) { guest++; uint32_t off; const char *m = module_containing((uint32_t)v, &off); if (m) snprintf(name, sizeof name, "%s+%#x", m, off & ~0x3fu); else snprintf(name, sizeof name, "guest %#x", (uint32_t)v & ~0x3fu); }
        else { Dl_info d = { 0 }; if (!dladdr((void *)v, &d)) memset(&d, 0, sizeof d); if (d.dli_sname) snprintf(name, sizeof name, "%s", d.dli_sname); else if (d.dli_fname) snprintf(name, sizeof name, "%s+%#lx", strrchr(d.dli_fname, '/') ? strrchr(d.dli_fname, '/') + 1 : d.dli_fname, (unsigned long)(v - (uint64_t)d.dli_fbase) & ~0xffful); else snprintf(name, sizeof name, "host %#lx", (unsigned long)v & ~0xffful); }
        int k = 0; for (; k < ntop && strcmp(top[k].name, name); k++) ;
        if (k == ntop) { if (ntop == 4096) continue; strcpy(top[ntop].name, name); top[ntop++].count = 0; }
        top[k].count++;
    }
    fprintf(stderr, "[sa] profile: %u samples, %u%% in game or plugin code\n", n, guest * 100 / n);
    for (int r = 0; r < 14; r++) {
        int best = -1; for (int k = 0; k < ntop; k++) if (top[k].count && (best < 0 || top[k].count > top[best].count)) best = k;
        if (best < 0) break;
        fprintf(stderr, "[sa]   %5.1f%%  %s\n", top[best].count * 100.0 / n, top[best].name); top[best].count = 0;
    }
    (void)cmp_u64;
    nsamp = 0;
}

struct options opt = { .fullscreen = 1 };                    /* borderless fullscreen unless -windowed or -exclusive */
static char **saved_argv;
void loader_restart(void)
{
    setenv("SA_RESTARTED", "1", 1);
    execv("/proc/self/exe", saved_argv);
    die("cannot restart the loader");
}

extern const char bundle_notices[] __attribute__((weak));
extern const char bundle_d3dx_notice[] __attribute__((weak));
static int is_file(const char *p) { struct stat st; return !stat(p, &st) && S_ISREG(st.st_mode); }
static int exe_in(char *out, const char *dir)
{
    static const char *const names[] = { "gta_sa.exe", "gta-sa.exe", "GTA_SA.EXE" };
    for (int i = 0; i < 3; i++) { snprintf(out, PATH_MAX, "%s/%s", dir, names[i]); if (is_file(out)) return 1; }
    return 0;
}
/* The game when no path was given: SA_GAME_EXE, the place saved with --game, beside this program, the current folder. */
static const char *find_game(const char *given, int save)
{
    static char game[PATH_MAX]; char conf[PATH_MAX], self[PATH_MAX] = "", buf[PATH_MAX + 32];
    snprintf(conf, sizeof conf, "%s", loader_conf_dir());
    if (given) {
        struct stat st;
        if (stat(given, &st)) return given;                   /* reported as missing later */
        if (S_ISDIR(st.st_mode)) { if (!exe_in(game, given)) { fprintf(stderr, "no gta_sa.exe in %s\n", given); exit(2); } }
        else snprintf(game, sizeof game, "%s", given);
        if (save) {
            char full[PATH_MAX];
            if (realpath(game, full)) { mkdir(conf, 0755); snprintf(buf, sizeof buf, "%s/game", conf); FILE *f = fopen(buf, "w");
                if (f) { fprintf(f, "%s\n", full); fclose(f); printf("Saved. From now on the game is started from %s\n", full); } }
        }
        return game;
    }
    const char *env = getenv("SA_GAME_EXE");
    if (env && is_file(env)) return env;
    snprintf(buf, sizeof buf, "%s/game", conf);
    FILE *f = fopen(buf, "r");
    if (f) { if (fgets(game, sizeof game, f)) game[strcspn(game, "\n")] = 0; fclose(f); if (is_file(game)) return game; }
    ssize_t n = readlink("/proc/self/exe", self, sizeof self - 1);
    if (n > 0 && exe_in(game, dirname(self))) return game;
    if (exe_in(game, ".")) return game;
    return NULL;
}
static void usage(const char *self, int code)
{
    fprintf(code ? stderr : stdout,
        "usage: %s [options] [/path/to/gta_sa.exe or the game's folder]\n"
        "\n"
        "Without a path the game is looked for in SA_GAME_EXE, the place saved with --game, the\n"
        "folder this program is in and the current folder.\n"
        "\n"
        "  --game PATH          remember where the game is, for later starts without a path\n"
        "  --licenses           show the licences of the libraries packed into this program\n"
        "  -fullscreen          fill the screen without changing its mode (borderless; the default).\n"
        "                       The game's picture is stretched to the screen.\n"
        "  -audiodevice NAME    play through the sound output whose name contains NAME instead of the\n"
        "                       system's default (SA_AUDIO_DEVICE=NAME too); an unknown name lists the outputs\n"
        "  --quiet, -Q          print nothing but what stops the game (a crash report, a missing file);\n"
        "                       the sound is not affected\n"
        "  -background          keep the game and its sound running while another window has focus;\n"
        "                       keyboard and mouse do not reach the game meanwhile (SA_BACKGROUND=1 too)\n"
        "  -exclusive           fullscreen that switches the screen to the game's resolution, as old\n"
        "                       games did (on Wayland the desktop scales the picture instead)\n"
        "  -opengl              draw with the loader's own OpenGL 3.3 renderer instead of DXVK (unfinished;\n"
        "                       used by itself when the graphics card has no Vulkan that DXVK accepts)\n"
        "  -fps N               hold the game to N frames per second, evenly paced (its physics\n"
        "                       misbehave at high frame rates; 60 is a good value)\n"
        "  -windowed            run in a window of the game's resolution\n"
        "  -width N, -w N       resolution for this run, together with -height\n"
        "  -height N, -h N\n"
        "  -colormode 16|32     colour depth for this run\n"
        "  -reverb N            strength of the indoor reverb in percent (default 100, 0 turns it off)\n"
        "  -gamedir DIR         run a helper program (such as a mod's server) that belongs to the\n"
        "                       game in DIR; arguments after -- are passed on to it\n"
        "  -no-traffic-variety  let the game pick traffic cars its own way (the loader otherwise\n"
        "                       steers it away from models that are already on the road)\n"
        "  -memlog              write one line a second about the game's memory (address space, heap,\n"
        "                       stacks, streaming, pools) to ~/.local/share/gta_sa-linux/memlog-<time>.csv\n"
        "  -streammem MB        memory for loaded models and textures (default 1024; the game's own is 50,\n"
        "                       which -streammem 0 keeps). A mod or stream.ini that sets it still wins\n"
        "  -addrspace MB        keep the game inside MB megabytes of address space (2048 imitates a\n"
        "                       32-bit Windows; the default is 3840)\n"
        "  --check-mods         list what each plugin in the mods folder needs that the loader\n"
        "                       lacks, without starting the game\n"
        "  --help, -help, /?    this text (quote '/?' in a shell)\n"
        "\n"
        "Options may be written with one or two dashes and may come before or after the path.\n"
        "Without -width and -height the game uses the resolution chosen in its own display options,\n"
        "whose list also holds widescreen sizes and the screen's own. San Andreas 1.0 itself only\n"
        "accepts 4:3, 5:4, 5:3 and 16:10 sizes (1280x960, 1280x1024, 1280x800, 1680x1050 ...) and\n"
        "falls back to 800x600 with any other; a widescreen fix plugin lifts that.\n"
        "Saves are kept in \"GTA San Andreas User Files\" in your Documents folder, mods and logs in\n"
        "~/.local/share/gta_sa-linux, small settings in ~/.config/gta_sa-linux.\n"
        "\n"
        "With thanks to Amelia, who tests everything first and breaks it best.\n", self);
    exit(code);
}
static int number_arg(int argc, char **argv, int *i, const char *self)
{
    char *end; long v = *i + 1 < argc ? strtol(argv[*i + 1], &end, 10) : 0;
    if (*i + 1 >= argc || *end || v <= 0 || v > 16384) { fprintf(stderr, "%s: %s needs a number\n\n", self, argv[*i]); usage(self, 2); }
    (*i)++;
    return (int)v;
}

int main(int argc, char **argv)
{
    start_time = time(NULL);
    trace = getenv("SA_TRACE") != NULL;
    {   /* Steam's overlay watches the keyboard through X11 only: on a Wayland desktop it draws but never sees Shift+Tab.
         * When its library is preloaded, use X11 (through XWayland) unless a video driver was chosen by hand. */
        const char *pre = getenv("LD_PRELOAD");
        if (pre && strstr(pre, "gameoverlayrenderer") && !getenv("SDL_VIDEODRIVER") && getenv("DISPLAY")) {
            setenv("SDL_VIDEODRIVER", "x11", 1);
            fprintf(stderr, "[sa] Steam overlay preloaded: using X11 for the window so the overlay can see the keyboard\n");
        }
    }
    if (getenv("SA_STOCK_TRAFFIC")) traffic_variety = 0;
    saved_argv = argv;
    int check_mods = 0, save_game = 0, memlog = getenv("SA_MEMLOG") != NULL; const char *path = NULL, *dir_arg = getenv("SA_GAME_DIR");
    int first_guest_arg = argc;
    for (int i = 1; i < argc; i++) {
        const char *a = argv[i], *o = a;
        if (!strcmp(a, "--")) { first_guest_arg = i + 1; break; }
        if (!strcmp(a, "/?")) usage(argv[0], 0);
        if (*a != '-') {
            if (path) { fprintf(stderr, "%s: more than one executable given (%s and %s)\n\n", argv[0], path, a); usage(argv[0], 2); }
            path = a; continue;
        }
        o += o[1] == '-' ? 2 : 1;
        if (!strcmp(o, "help") || !strcmp(o, "?")) usage(argv[0], 0);
        else if (!strcmp(o, "h") && (i + 1 >= argc || argv[i + 1][0] < '0' || argv[i + 1][0] > '9')) usage(argv[0], 0);   /* -h alone asks for help */
        else if (!strcmp(o, "fullscreen") || !strcmp(o, "borderless")) opt.fullscreen = 1;
        else if (!strcmp(o, "exclusive")) opt.fullscreen = 2;
        else if (!strcmp(o, "windowed")) opt.fullscreen = 0;
        else if (!strcmp(o, "background")) opt.background = 1;
        else if (!strcmp(o, "quiet") || !strcmp(o, "Q")) { quiet = 1; setenv("DXVK_LOG_LEVEL", "none", 0); }
        else if (!strcmp(o, "audiodevice") && i + 1 < argc) opt.audio_device = argv[++i];
        else if (!strcmp(o, "opengl")) opt.opengl = 1;
        else if (!strcmp(o, "vulkan")) opt.opengl = 0;
        else if (!strcmp(o, "fps")) opt.fps = number_arg(argc, argv, &i, argv[0]);
        else if (!strcmp(o, "gamedir") && i + 1 < argc) dir_arg = argv[++i];
        else if (!strcmp(o, "width") || !strcmp(o, "w")) opt.width = number_arg(argc, argv, &i, argv[0]);
        else if (!strcmp(o, "height") || !strcmp(o, "h")) opt.height = number_arg(argc, argv, &i, argv[0]);
        else if (!strcmp(o, "colormode") || !strcmp(o, "colourmode")) {
            opt.depth = number_arg(argc, argv, &i, argv[0]);
            if (opt.depth != 16 && opt.depth != 32) { fprintf(stderr, "%s: -colormode takes 16 or 32\n\n", argv[0]); usage(argv[0], 2); }
        }
        else if (!strcmp(o, "reverb")) {
            char *end; long v = i + 1 < argc ? strtol(argv[i + 1], &end, 10) : -1;
            if (i + 1 >= argc || *end || v < 0 || v > 1000) { fprintf(stderr, "%s: -reverb takes a percentage from 0 to 1000\n\n", argv[0]); usage(argv[0], 2); }
            opt.reverb = (int)v + 1; i++;
        }
        else if (!strcmp(o, "check-mods")) check_mods = 1;
        else if (!strcmp(o, "memlog")) memlog = 1;
        else if (!strcmp(o, "addrspace")) {
            int mb = number_arg(argc, argv, &i, argv[0]);
            if (mb < 1024 || mb > 3840) { fprintf(stderr, "%s: -addrspace takes megabytes from 1024 to 3840\n\n", argv[0]); usage(argv[0], 2); }
            addrspace_mb = mb;
            low_set_limit((uint32_t)mb << 20); LOG("the game is kept below %d MiB of address space, as asked", mb);
        }
        else if (!strcmp(o, "streammem")) {
            if (i + 1 < argc && !strcmp(argv[i + 1], "0")) { stream_mb = 0; i++; } else stream_mb = number_arg(argc, argv, &i, argv[0]);
            if (stream_mb && (stream_mb < 50 || stream_mb > 3840)) { fprintf(stderr, "%s: -streammem takes megabytes from 50 to 3840, or 0 for the game's own 50\n\n", argv[0]); usage(argv[0], 2); }
        }
        else if (!strcmp(o, "game") && i + 1 < argc) { path = argv[++i]; save_game = 1; }
        else if (!strcmp(o, "licenses") || !strcmp(o, "licences")) {
            if (bundle_notices) fputs(bundle_notices, stdout);
            if (bundle_d3dx_notice) fputs(bundle_d3dx_notice, stdout);
            else puts("This build has no libraries packed into it: DXVK is loaded from the third_party folder beside it,\nwhere its licence is found.");
            exit(0);
        }
        else if (!strcmp(o, "no-traffic-variety")) traffic_variety = 0;
        else { fprintf(stderr, "%s: unknown option %s\n\n", argv[0], a); usage(argv[0], 2); }
    }
    path = find_game(path, save_game);
    if (check_mods) {
        if (path && realpath(path, game_dir)) dirname(game_dir);     /* libraries may also sit in the game folder */
        exit(module_check_plugins() ? 1 : 0);
    }
    if (!path) usage(argv[0], 2);
    if (!opt.width != !opt.height) { fprintf(stderr, "%s: -width and -height must be given together\n\n", argv[0]); usage(argv[0], 2); }
    if (opt.width && (opt.width < 640 || opt.height < 480)) { fprintf(stderr, "%s: the game needs at least 640x480\n\n", argv[0]); usage(argv[0], 2); }
    char exe[PATH_MAX];
    if (!realpath(path, exe)) die("cannot resolve %s", path);
    strcpy(game_dir, exe); dirname(game_dir);
    if (dir_arg) {                                           /* a helper program that lives in the game's or the mods folder */
        char mods[PATH_MAX]; loader_mods_dir(mods, sizeof mods);
        if (!realpath(dir_arg, game_dir)) die("cannot resolve %s", dir_arg);
        size_t g = strlen(game_dir), m = strlen(mods);
        const char *rel = !strncmp(exe, game_dir, g) && exe[g] == '/' ? exe + g + 1 : !strncmp(exe, mods, m) && exe[m] == '/' ? exe + m + 1 : strrchr(exe, '/') + 1;
        snprintf(guest_exe_name, PATH_MAX, "%s", rel);
        for (char *c = guest_exe_name; *c; c++) if (*c == '/') *c = '\\';
        plain_program = 1;
    }
    if (getenv("SA_CMDLINE")) guest_cmdline = strdup(getenv("SA_CMDLINE"));
    else {
        size_t cap = 64 + strlen(guest_exe_name); for (int i = first_guest_arg; i < argc; i++) cap += strlen(argv[i]) + 3;
        guest_cmdline = malloc(cap);
        int n = sprintf(guest_cmdline, "\"C:\\GTASA\\%s\"", guest_exe_name);
        for (int i = first_guest_arg; i < argc; i++) n += sprintf(guest_cmdline + n, strchr(argv[i], ' ') || !*argv[i] ? " \"%s\"" : " %s", argv[i]);
    }
    if (memlog) memlog_start();
    if (getenv("SA_PEDLOG")) { pthread_t t; pthread_create(&t, NULL, pedlog_thread, NULL); pthread_detach(t); }
    if (getenv("SA_PARENT_PID")) { pthread_t t; pthread_create(&t, NULL, watch_parent, (void *)(intptr_t)atoi(getenv("SA_PARENT_PID"))); pthread_detach(t); }
    unsetenv("SA_CMDLINE"); unsetenv("SA_GAME_DIR"); unsetenv("SA_PARENT_PID");

    static char altstack[1 << 16];
    stack_t ss = { .ss_sp = altstack, .ss_size = sizeof altstack };
    sigaltstack(&ss, NULL);
    struct sigaction sa = { .sa_sigaction = on_fault, .sa_flags = SA_SIGINFO | SA_ONSTACK };
    sigaction(SIGSEGV, &sa, NULL); sigaction(SIGILL, &sa, NULL);
    sigaction(SIGBUS, &sa, NULL); sigaction(SIGFPE, &sa, NULL); sigaction(SIGTRAP, &sa, NULL);

    setup_thunks();
    map_image(exe);
    guest_thread_run(start_guest, NULL, 8u << 20);
    return 0;
}
