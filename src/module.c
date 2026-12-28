/* Loading of additional 32-bit Windows libraries next to the game: plugins
 * (.asi) and the DLLs they bring along. A library is mapped below 4 GiB,
 * relocated if its preferred address is taken, linked against the loader's
 * own implementations of the Windows API and against other loaded libraries,
 * and its entry point is called like Windows would.
 *
 * What a library imports and the loader does not have becomes a stub that
 * stops with the function's name when it is actually called, so a plugin
 * that never reaches a missing function still works. */
#define _GNU_SOURCE
#include <sys/mman.h>
#include "loader.h"
#include <ctype.h>
#include <dirent.h>
#include <fcntl.h>
#include <limits.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <unistd.h>

struct module {
    char name[64], path[PATH_MAX];           /* file name as given, host path */
    char rel[300];                           /* where it sits inside the game folder, Windows style: scripts\Some.asi */
    uint32_t base, size, entry, exports, exports_size;
    uint32_t tls_start, tls_end, tls_zero, tls_index;   /* static thread-local data, if any */
    int has_tls, missing;
};
static struct module mods[64];
static int nmods;
static pthread_mutex_t mod_lock = PTHREAD_MUTEX_INITIALIZER;   /* recursive: imports load further libraries */
static pthread_once_t mod_once = PTHREAD_ONCE_INIT;
static void mod_init(void)
{
    pthread_mutexattr_t at; pthread_mutexattr_init(&at); pthread_mutexattr_settype(&at, PTHREAD_MUTEX_RECURSIVE);
    pthread_mutex_init(&mod_lock, &at);
}

#define R16(b, o) (*(uint16_t *)P((b) + (o)))
#define R32(b, o) (*(uint32_t *)P((b) + (o)))

static void base_name(const char *name, char *out, size_t size)   /* "C:\x\Foo.DLL" -> "foo" */
{
    const char *s = name, *p;
    for (p = name; *p; p++) if (*p == '\\' || *p == '/') s = p + 1;
    snprintf(out, size, "%s", s);
    char *dot = strrchr(out, '.');
    if (dot && (!strcasecmp(dot, ".dll") || !strcasecmp(dot, ".asi"))) *dot = 0;
    for (char *c = out; *c; c++) *c = tolower((unsigned char)*c);
}
static struct module *find_module(const char *name)
{
    char want[64], have[64]; base_name(name, want, sizeof want);
    for (int i = 0; i < nmods; i++) { base_name(mods[i].name, have, sizeof have); if (!strcmp(want, have)) return &mods[i]; }
    return NULL;
}
static struct module *module_at(uint32_t base)
{
    for (int i = 0; i < nmods; i++) if (mods[i].base == base) return &mods[i];
    return NULL;
}
uint32_t module_find(const char *name) { struct module *m = find_module(name); return m ? m->base : 0; }
int module_is_loaded(uint32_t base) { return module_at(base) != NULL; }
const char *module_file_name(uint32_t base) { struct module *m = module_at(base); return m ? (m->rel[0] ? m->rel : m->name) : NULL; }
uint32_t module_size(uint32_t base) { struct module *m = module_at(base); return m ? m->size : 0; }
/* The library whose code contains this address, for diagnostics. */
int module_list(uint32_t *out, int max)        /* the bases of the loaded libraries, in the order they were loaded */
{
    int n = 0;
    pthread_mutex_lock(&mod_lock);
    for (int i = 0; i < nmods; i++) { if (n < max) out[n] = mods[i].base; n++; }
    pthread_mutex_unlock(&mod_lock);
    return n;
}
const char *module_rel_at(uint32_t addr)       /* the game-relative Windows path of the library whose code holds addr */
{
    for (int i = 0; i < nmods; i++) if (addr >= mods[i].base && addr - mods[i].base < mods[i].size) return mods[i].rel[0] ? mods[i].rel : mods[i].name;
    return NULL;
}
const char *module_containing(uint32_t addr, uint32_t *offset)
{
    for (int i = 0; i < nmods; i++)
        if (addr >= mods[i].base && addr < mods[i].base + mods[i].size) { if (offset) *offset = addr - mods[i].base; return mods[i].name; }
    return NULL;
}

static uint32_t resolve(const char *dll, const char *name, struct module *for_whom);

/* Address of an exported function, by name or by ordinal ("#12"). */
static uint32_t export_of(struct module *m, const char *name)
{
    if (!m->exports) return 0;
    uint32_t e = m->base + m->exports, ord_base = R32(e, 16), nfunc = R32(e, 20), nname = R32(e, 24);
    uint32_t funcs = m->base + R32(e, 28), names = m->base + R32(e, 32), ords = m->base + R32(e, 36), idx = ~0u;
    if (name[0] == '#') idx = (uint32_t)atoi(name + 1) - ord_base;
    else for (uint32_t i = 0; i < nname; i++)
        if (!strcmp(P(m->base + R32(names, 4 * i)), name)) { idx = R16(ords, 2 * i); break; }
    if (idx >= nfunc) return 0;
    uint32_t rva = R32(funcs, 4 * idx);
    if (!rva) return 0;
    if (rva >= m->exports && rva < m->exports + m->exports_size) {      /* forwarder: "OTHERDLL.Function" */
        char fwd[128]; snprintf(fwd, sizeof fwd, "%s", (char *)P(m->base + rva));
        char *dot = strchr(fwd, '.');
        if (!dot) return 0;
        *dot = 0;
        char dll[140]; snprintf(dll, sizeof dll, "%s.dll", fwd);
        return resolve(dll, dot + 1, m);
    }
    return m->base + rva;
}
uint32_t module_export(uint32_t base, const char *name) { struct module *m = module_at(base); return m ? export_of(m, name) : 0; }

extern const unsigned char bundle_d3dx[] __attribute__((weak)), bundle_d3dx_end[] __attribute__((weak));
extern const unsigned char bundle_d3dc[] __attribute__((weak)), bundle_d3dc_end[] __attribute__((weak)), bundle_wined3d[] __attribute__((weak)), bundle_wined3d_end[] __attribute__((weak));
/* A real d3dx9_NN.dll: beside the mod or the game, one named in SA_D3DX_LIB ("none" for none at all), the copy packed into this
 * program when it was built with one, or the free build that Wine installs. The file is only read. */
static int find_d3dx(const char *dll, char *path, size_t n)
{
    const char *named = getenv("SA_D3DX_LIB"), *prefix = getenv("WINEPREFIX"), *home = getenv("HOME"); char tries[4][PATH_MAX]; struct stat st;
    *path = 0;
    if (named && !strcmp(named, "none")) return 0;
    if (named && !strncasecmp(dll, "d3dx9_", 6) && !stat(named, &st)) { snprintf(path, n, "%s", named); return 1; }
    if (loader_find_file(dll, path, n)) return 1;
    {   /* a copy packed into this program, handed over as a file */
        static const struct { const char *name; const unsigned char *from, *to; } packed[] = {
            { "d3dx9_43.dll", bundle_d3dx, bundle_d3dx_end }, { "d3dcompiler_43.dll", bundle_d3dc, bundle_d3dc_end },
            { "wined3d.dll", bundle_wined3d, bundle_wined3d_end } };
        static int fds[3] = { -1, -1, -1 };
        for (int i = 0; i < 3; i++) {
            if (!packed[i].from || strcasecmp(dll, packed[i].name)) continue;
            if (fds[i] < 0) {
                size_t len = packed[i].to - packed[i].from, done = 0; ssize_t w;
                fds[i] = memfd_create(packed[i].name, MFD_CLOEXEC);
                while (fds[i] >= 0 && done < len && (w = write(fds[i], packed[i].from + done, len - done)) > 0) done += w;
                if (fds[i] >= 0 && done < len) { close(fds[i]); fds[i] = -1; }
            }
            if (fds[i] >= 0) { snprintf(path, n, "/proc/self/fd/%d", fds[i]); return 1; }
        }
    }
    snprintf(tries[0], PATH_MAX, "%s/drive_c/windows/syswow64/%s", prefix ? prefix : "", dll);
    snprintf(tries[1], PATH_MAX, "%s/.wine/drive_c/windows/syswow64/%s", home ? home : "", dll);
    snprintf(tries[2], PATH_MAX, "/usr/lib/wine/i386-windows/%s", dll);
    snprintf(tries[3], PATH_MAX, "/usr/lib/i386-linux-gnu/wine/i386-windows/%s", dll);
    for (int i = (prefix ? 0 : 1); i < 4; i++) if (!stat(tries[i], &st) && S_ISREG(st.st_mode)) { snprintf(path, n, "%s", tries[i]); return 1; }
    *path = 0;
    return 0;
}

/* Where an import points: another loaded library, a library found on disk, the loader's own
 * implementation, or a stub that reports the missing function when called. */
static uint32_t resolve(const char *dll, const char *name, struct module *for_whom)
{
    struct module *m = find_module(dll);
    uint32_t r;
    if (!m && (!strcasecmp(dll, "msvcrt.dll") || !strcasecmp(dll, "msvcr100.dll") || !strcasecmp(dll, "msvcp100.dll")) && (r = ucrt_symbol(name))) return r;      /* variables, setjmp and longjmp */
    /* Microsoft's Direct3D helper library, d3dx9_NN.dll: the loader has a few of its functions. For any other one a
     * real library is used when there is one: beside the mod or the game, or the free build that Wine installs. */
    if (!m && !strncasecmp(dll, "d3dx9_", 6) && import_available(dll, name) != 1) {
        static int told; char path[PATH_MAX * 2] = "";
        find_d3dx(dll, path, sizeof path);
        if (*path) {
            if (!told++) LOG("%s needs %s: using %s", for_whom ? for_whom->name : "a plugin", dll, !strncmp(path, "/proc/self/fd/", 14) ? "the copy of Wine's free build packed into this program" : path);
            uint32_t base = module_load_file(path, dll);
            m = base ? module_at(base) : NULL;
        }
        if (m && (r = export_of(m, name))) return r;
        m = NULL;
    }
    else if (m && !strncasecmp(dll, "d3dx9_", 6) && import_available(dll, name) == 1) m = NULL;   /* ours stays in use where it was before */
    /* The HLSL compiler, d3dcompiler_NN.dll, for mods that compile their shaders when the game starts: Wine's free
     * build when there is one (it brings Wine's wined3d.dll, of which only the compiler inside is used). Without
     * it the loader's stand-in answers that compiling failed. */
    if (!m && (!strncasecmp(dll, "d3dcompiler_", 12) || (!strcasecmp(dll, "wined3d.dll") && for_whom && !strncasecmp(for_whom->name, "d3dcompiler_", 12)))) {
        static int told; char path[PATH_MAX * 2] = "";
        if (find_d3dx(dll, path, sizeof path)) {
            if (!told++) LOG("%s needs %s: using %s", for_whom ? for_whom->name : "a plugin", dll, !strncmp(path, "/proc/self/fd/", 14) ? "the copy of Wine's free build packed into this program" : path);
            uint32_t base = module_load_file(path, dll);
            m = base ? module_at(base) : NULL;
            if (m && (r = export_of(m, name))) return r;
            m = NULL;
        }
    }
    if (!m && !import_dll_known(dll)) {                     /* not a library the loader stands in for: look on disk */
        uint32_t base = module_load(dll);
        m = base ? module_at(base) : NULL;
    }
    if (m) { if ((r = export_of(m, name))) return r; }
    else if ((r = import_stub_for(dll, name))) return r;
    if (for_whom) {
        if ((for_whom->missing < 12 && strcasecmp(for_whom->name, "wined3d.dll")) || trace) LOG("  %s needs %s!%s, which is not available", for_whom->name, dll, name);
        for_whom->missing++;
    }
    return export_fn(strdup(dll), strdup(name), -2, NULL, NULL);
}

static uint32_t next_index;
/* The main program's own thread-local data takes a slot like a library's does. */
void module_main_tls(uint32_t t)
{
    pthread_once(&mod_once, mod_init);
    struct module *m = &mods[nmods++];
    memset(m, 0, sizeof *m); strcpy(m->name, "<main program>"); m->base = 0xfffffff0u;
    m->tls_start = R32(t, 0); m->tls_end = R32(t, 4); m->tls_zero = R32(t, 16); m->tls_index = next_index++;
    if (R32(t, 8)) *(uint32_t *)P(R32(t, 8)) = m->tls_index;
    m->has_tls = 1;
}

/* Static thread-local storage: give the calling thread its copy of every library's template. */
void module_tls_attach(void)
{
    uint32_t *t = teb();
    if (!t) return;
    for (int i = 0; i < nmods; i++) {
        struct module *m = &mods[i];
        if (!m->has_tls) continue;
        uint32_t *slots = t[11] ? P(t[11]) : NULL;         /* TEB+0x2c: ThreadLocalStoragePointer */
        if (!slots) { slots = lalloc(64 * 4, 1); t[11] = G(slots); }
        if (slots[m->tls_index]) continue;
        uint32_t len = m->tls_end - m->tls_start;
        uint8_t *block = lalloc(len + m->tls_zero + 16, 1);
        memcpy(block, P(m->tls_start), len);
        slots[m->tls_index] = G(block);
    }
}

static int read_file(const char *path, uint8_t **data, size_t *size)
{
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    struct stat st;
    if (fd < 0 || fstat(fd, &st) || st.st_size < 0x200) { if (fd >= 0) close(fd); return 0; }
    *data = malloc(st.st_size); *size = st.st_size;
    size_t got = 0; ssize_t n;
    while (got < *size && (n = read(fd, *data + got, *size - got)) > 0) got += n;
    close(fd);
    return got == *size;
}

/* Map one library from a host file. Returns its base address, or 0. */
uint32_t module_load_file(const char *path, const char *name)
{
    pthread_once(&mod_once, mod_init);
    uint8_t *f; size_t fsize;
    if (!read_file(path, &f, &fsize)) return 0;
#define F16(o) (*(uint16_t *)(f + (o)))
#define F32(o) (*(uint32_t *)(f + (o)))
    uint32_t pe = F16(0) == 0x5a4d ? F32(0x3c) : 0, opt = pe + 24;
    if (!pe || pe + 0x100 > fsize || F32(pe) != 0x4550 || F16(pe + 4) != 0x14c || F16(opt) != 0x10b) {
        LOG("%s is not a 32-bit Windows library; skipped", name);
        free(f); return 0;
    }
    pthread_mutex_lock(&mod_lock);
    if (nmods == 64) { pthread_mutex_unlock(&mod_lock); free(f); LOG("too many libraries loaded"); return 0; }
    uint32_t want = F32(opt + 28), size = F32(opt + 56), hdr = F32(opt + 60);
    uint8_t *mem = low_map(size, want);
    if (!mem) mem = low_map(size, 0);
    if (!mem) { pthread_mutex_unlock(&mod_lock); free(f); LOG("no room below 4 GiB for %s", name); return 0; }
    uint32_t base = G(mem);
    memcpy(mem, f, hdr < fsize ? hdr : fsize);
    int nsec = F16(pe + 6); uint32_t sec = opt + F16(pe + 20);
    for (int i = 0; i < nsec; i++, sec += 40) {
        uint32_t vsz = F32(sec + 8), va = F32(sec + 12), rsz = F32(sec + 16), raw = F32(sec + 20);
        if (vsz && rsz > vsz) rsz = vsz;
        if (raw + rsz > fsize || va + rsz > size) { LOG("%s: damaged section table", name); pthread_mutex_unlock(&mod_lock); free(f); return 0; }
        memcpy(mem + va, f + raw, rsz);
    }
    uint32_t dir = opt + 96;
#define DIR_RVA(n) F32(dir + 8 * (n))
#define DIR_SIZE(n) F32(dir + 8 * (n) + 4)
    if (base != want) {                                     /* relocate */
        uint32_t delta = base - want, rva = DIR_RVA(5), end = rva + DIR_SIZE(5);
        if (!rva) { LOG("%s cannot be moved from %#x, where something else already is", name, want); pthread_mutex_unlock(&mod_lock); free(f); return 0; }
        while (rva + 8 <= end) {
            uint32_t page = R32(base, rva), blk = R32(base, rva + 4);
            if (blk < 8) break;
            for (uint32_t i = 8; i + 2 <= blk; i += 2) {
                uint16_t e = R16(base, rva + i);
                if ((e >> 12) == 3) R32(base, page + (e & 0xfff)) += delta;      /* HIGHLOW; type 0 is padding */
            }
            rva += blk;
        }
    }
    struct module *m = &mods[nmods++];
    memset(m, 0, sizeof *m);
    snprintf(m->name, sizeof m->name, "%s", name); snprintf(m->path, sizeof m->path, "%s", path);
    {   /* A plugin that asks for its own path (to find its settings beside itself) must hear about its subfolder. */
        char md[PATH_MAX]; loader_mods_dir(md, sizeof md);
        size_t ml = strlen(md), gl = strlen(game_dir);
        const char *r = !strncmp(path, md, ml) && path[ml] == '/' ? path + ml + 1 : !strncmp(path, game_dir, gl) && path[gl] == '/' ? path + gl + 1 : name;
        snprintf(m->rel, sizeof m->rel, "%s", r);
        for (char *c = m->rel; *c; c++) if (*c == '/') *c = '\\';
    }
    m->base = base; m->size = size; m->entry = F32(opt + 16);
    m->exports = DIR_RVA(0); m->exports_size = DIR_SIZE(0);
    uint32_t imports = DIR_RVA(1), tls = DIR_RVA(9), delay = DIR_RVA(13), tls_callbacks = 0;
    free(f);

    /* A plugin built against Microsoft's Visual C++ runtime as separate DLLs cannot work without those DLLs: every
     * second thing it does goes through them. Say so and leave the plugin out, rather than let it stop the game. */
    for (uint32_t d = base + imports; imports && R32(d, 12); d += 20) {
        const char *dll = P(base + R32(d, 12)); char disk[PATH_MAX]; int ver = 0;
        if (strncasecmp(dll, "msvcr", 5) && strncasecmp(dll, "msvcp", 5) && strncasecmp(dll, "vcruntime", 9) && strncasecmp(dll, "concrt", 6) && strncasecmp(dll, "mfc", 3) && strncasecmp(dll, "vcomp", 5)) continue;
        if (!strcasecmp(dll, "msvcrt.dll") || find_module(dll) || import_dll_known(dll) || loader_find_file(dll, disk, sizeof disk)) continue;
        for (const char *c = dll; *c && !ver; c++) if (*c >= '0' && *c <= '9') ver = atoi(c);
        const char *year = ver == 80 ? "2005" : ver == 90 ? "2008" : ver == 100 ? "2010" : ver == 110 ? "2012" : ver == 120 ? "2013" : ver >= 140 ? "2015-2022" : "";
        LOG("%s is NOT loaded: it needs %s from Microsoft's Visual C++ %s runtime, which is not part of this program."
            " The game goes on without this plugin; a build of it that carries its own runtime would load.", name, dll, year);
        nmods--;
        pthread_mutex_unlock(&mod_lock);
        return 0;
    }
    /* The same for Microsoft's Direct3D helper library, where the plugin wants more of it than the loader has. */
    for (uint32_t d = base + imports; imports && R32(d, 12); d += 20) {
        const char *dll = P(base + R32(d, 12)); char disk[PATH_MAX * 2];
        if (strncasecmp(dll, "d3dx9_", 6) || find_module(dll) || find_d3dx(dll, disk, sizeof disk)) continue;
        uint32_t ilt = base + (R32(d, 0) ? R32(d, 0) : R32(d, 16));
        for (int i = 0; R32(ilt, 4 * i); i++) {
            uint32_t v = R32(ilt, 4 * i);
            if ((v & 0x80000000u) || import_available(dll, P(base + v + 2)) == 1) continue;
            LOG("%s is NOT loaded: it needs %s (first for %s), Microsoft's Direct3D helper library, which is not part of this program."
                " The game goes on without this plugin. With Wine installed its free build of that file is found by itself;"
                " otherwise put a 32-bit %s beside the plugin, or name one in SA_D3DX_LIB.", name, dll, (char *)P(base + v + 2), dll);
            nmods--;
            pthread_mutex_unlock(&mod_lock);
            return 0;
        }
    }
    for (uint32_t d = base + imports; imports && R32(d, 12); d += 20) {
        const char *dll = P(base + R32(d, 12));
        uint32_t ilt = base + (R32(d, 0) ? R32(d, 0) : R32(d, 16)), iat = base + R32(d, 16);
        for (int i = 0; R32(ilt, 4 * i); i++) {
            uint32_t v = R32(ilt, 4 * i); char ord[16]; const char *fn;
            if (v & 0x80000000u) { snprintf(ord, sizeof ord, "#%u", v & 0xffff); fn = ord; } else fn = P(base + v + 2);
            R32(iat, 4 * i) = resolve(dll, fn, m);
        }
    }
    /* delay-loaded imports are bound now as well, so the library's own helper is never needed */
    for (uint32_t d = base + delay; delay && R32(d, 4); d += 32) {
        uint32_t fix = (R32(d, 0) & 1) ? base : 0;          /* old format holds addresses, new format offsets */
        const char *dll = P(fix + R32(d, 4));
        uint32_t iat = fix + R32(d, 12), ilt = fix + R32(d, 16);
        for (int i = 0; R32(ilt, 4 * i); i++) {
            uint32_t v = R32(ilt, 4 * i); char ord[16]; const char *fn;
            if (v & 0x80000000u) { snprintf(ord, sizeof ord, "#%u", v & 0xffff); fn = ord; } else fn = P(fix + v + 2);
            R32(iat, 4 * i) = resolve(dll, fn, m);
        }
    }
    if (tls) {
        uint32_t t = base + tls;
        m->tls_start = R32(t, 0); m->tls_end = R32(t, 4); m->tls_zero = R32(t, 16); m->tls_index = next_index++;
        if (R32(t, 8)) *(uint32_t *)P(R32(t, 8)) = m->tls_index;
        m->has_tls = m->tls_index < 64;
        module_tls_attach();
        tls_callbacks = R32(t, 12);
    }
    LOG("loaded %s at %#x-%#x%s", name, base, base + size, base != want ? " (relocated)" : "");
    if (m->missing && strcasecmp(name, "wined3d.dll")) LOG("  %s: %d imported functions are not available; it stops if it calls one", name, m->missing);
    uint32_t entry = m->entry;
    pthread_mutex_unlock(&mod_lock);
    for (uint32_t c = tls_callbacks; c && R32(c, 0); c += 4) guest_call(R32(c, 0), 3, base, 1, 0);   /* thread-local callbacks come first */
    if (!strcasecmp(name, "wined3d.dll")) entry = 0;     /* Wine's renderer is not started: only the shader compiler in it is called */
    if (entry && !guest_call(base + entry, 3, base, 1, 0)) LOG("%s: its start routine reported failure", name);
    return base;
}

/* Find a library by name: in the mods folder first, then in the game folder. */
uint32_t module_load(const char *name)
{
    pthread_once(&mod_once, mod_init);
    pthread_mutex_lock(&mod_lock);
    struct module *m = find_module(name);
    uint32_t base = m ? m->base : 0;
    if (!base) {
        char path[PATH_MAX * 2];
        const char *file = name;
        for (const char *p = name; *p; p++) if (*p == '\\' || *p == '/') file = p + 1;
        if (loader_find_file(name, path, sizeof path)) base = module_load_file(path, file);
    }
    pthread_mutex_unlock(&mod_lock);
    return base;
}

/* Load every .asi plugin from the mods folder, as an ASI loader would at start-up. */
static int by_name(const struct dirent **a, const struct dirent **b) { return strcasecmp((*a)->d_name, (*b)->d_name); }
static int load_plugins_in(const char *dir)
{
    struct dirent **list; int n = scandir(dir, &list, NULL, by_name), count = 0;
    for (int i = 0; i < n; i++) {
        const char *dot = strrchr(list[i]->d_name, '.');
        if (dot && !strcasecmp(dot, ".asi") && !module_find(list[i]->d_name)) {
            char path[PATH_MAX * 2]; snprintf(path, sizeof path, "%s/%s", dir, list[i]->d_name);
            LOG("plugin %s", list[i]->d_name);
            if (!strcasecmp(list[i]->d_name, "coop.asi")) steam_notice();
            if (module_load_file(path, list[i]->d_name)) count++;
        }
        free(list[i]);
    }
    if (n >= 0) free(list);
    return count;
}
/* Plugins sit at the top of the mods folder or in its "scripts" folder, as with the usual ASI loaders. */
void module_check_archives(void);
void module_load_plugins(void)
{
    char dir[PATH_MAX], sub[PATH_MAX + 16]; loader_mods_dir(dir, sizeof dir);
    snprintf(sub, sizeof sub, "%s/scripts", dir);
    int count = load_plugins_in(dir) + load_plugins_in(sub);
    module_check_archives();
    if (count) LOG("%d plugin%s loaded from %s", count, count == 1 ? "" : "s", dir);
}

/* ---- --check-mods: what does each plugin ask for that the loader cannot give? -------------
 * Only the import tables are read; nothing is loaded or run. */
/* Does the real d3dx9 or compiler library that would be loaded at run time export this function? Read from its file. */
static int real_lib_has(const char *dll, const char *fn, char *path, size_t pathn)
{
    static char cached[64]; static uint8_t *img; static uint32_t size, exp; static char cpath[PATH_MAX * 2];
    if (strcasecmp(cached, dll)) {
        uint8_t *f; size_t fsize;
        free(img); img = NULL; size = exp = 0; snprintf(cached, sizeof cached, "%s", dll);
        if (!find_d3dx(dll, cpath, sizeof cpath) || !read_file(cpath, &f, &fsize)) { cpath[0] = 0; return 0; }
        uint32_t pe = fsize > 0x40 && F16(0) == 0x5a4d ? F32(0x3c) : 0, opt = pe + 24;
        if (pe && pe + 0x100 <= fsize && F32(pe) == 0x4550 && F16(opt) == 0x10b) {
            size = F32(opt + 56); exp = F32(opt + 96);
            int nsec = F16(pe + 6); uint32_t sec = opt + F16(pe + 20);
            img = calloc(1, (size_t)size + 8);
            for (int i = 0; i < nsec && sec + 40 <= fsize; i++, sec += 40) {
                uint32_t vsz = F32(sec + 8), va = F32(sec + 12), rsz = F32(sec + 16), raw = F32(sec + 20);
                if (vsz && rsz > vsz) rsz = vsz;
                if ((uint64_t)raw + rsz <= fsize && (uint64_t)va + rsz <= size) memcpy(img + va, f + raw, rsz);
            }
        }
        free(f);
    }
    if (path) snprintf(path, pathn, "%s", cpath);
    if (!img || !exp || (uint64_t)exp + 40 > size) return 0;
#define X32(o) ((uint64_t)(o) + 4 <= size ? *(uint32_t *)(img + (o)) : 0)
    uint32_t n = X32(exp + 24), names = X32(exp + 32);
    for (uint32_t i = 0; i < n; i++) {
        uint32_t o = X32(names + 4 * i);
        if (o < size && memchr(img + o, 0, size - o) && !strcmp((const char *)img + o, fn)) return 1;
    }
#undef X32
    return 0;
}
static char checked[512][64]; static int nchecked;
static int check_file(const char *path, const char *name, int depth)
{
    for (int i = 0; i < nchecked; i++) if (!strcasecmp(checked[i], name)) return 0;
    if (nchecked < 512) snprintf(checked[nchecked++], 64, "%s", name);
    uint8_t *f; size_t fsize;
    if (!read_file(path, &f, &fsize)) { printf("%*s%s: cannot be read\n", depth * 2, "", name); return 1; }
    uint32_t pe = fsize > 0x40 && F16(0) == 0x5a4d ? F32(0x3c) : 0, opt = pe + 24;
    if (!pe || pe + 0x100 > fsize || F32(pe) != 0x4550) { printf("%*s%s: not a Windows library\n", depth * 2, "", name); free(f); return 1; }
    if (F16(pe + 4) != 0x14c || F16(opt) != 0x10b) { printf("%*s%s: built for 64-bit Windows; the game needs 32-bit plugins\n", depth * 2, "", name); free(f); return 1; }
    uint32_t size = F32(opt + 56), hdr = F32(opt + 60);
    int nsec = F16(pe + 6); uint32_t sec = opt + F16(pe + 20);
    uint8_t *img = calloc(1, (size_t)size + 8);
    memcpy(img, f, hdr < fsize ? (hdr < size ? hdr : size) : fsize < size ? fsize : size);
    for (int i = 0; i < nsec && sec + 40 <= fsize; i++, sec += 40) {
        uint32_t vsz = F32(sec + 8), va = F32(sec + 12), rsz = F32(sec + 16), raw = F32(sec + 20);
        if (vsz && rsz > vsz) rsz = vsz;
        if ((uint64_t)raw + rsz <= fsize && (uint64_t)va + rsz <= size) memcpy(img + va, f + raw, rsz);
    }
    uint32_t imp = F32(opt + 96 + 8), problems = 0, total = 0, placeholders = 0;
    free(f);
#define I32(o) ((uint64_t)(o) + 4 <= size ? *(uint32_t *)(img + (o)) : 0)
#define ISTR(o) ((o) < size && memchr(img + (o), 0, size - (o)) ? (const char *)(img + (o)) : "?")
    char lines[16384]; int used = 0; lines[0] = 0; char from_real[PATH_MAX * 2 + 128] = "";
    for (; imp && I32(imp + 12); imp += 20) {
        const char *dll = ISTR(I32(imp + 12));
        uint32_t thunk = I32(imp) ? I32(imp) : I32(imp + 16);
        int known = import_dll_known(dll); char disk[PATH_MAX];
        if (!known && loader_find_file(dll, disk, sizeof disk)) {       /* a library the mod brings along: look inside it too */
            for (; I32(thunk); thunk += 4) total++;
            problems += check_file(disk, dll, depth + 1);
            continue;
        }
        int missing_here = 0;
        for (; I32(thunk); thunk += 4) {
            uint32_t t = I32(thunk); char ord[24]; const char *fn;
            total++;
            if (t & 0x80000000u) { snprintf(ord, sizeof ord, "#%u", t & 0xffff); fn = ord; } else fn = ISTR(t + 2);
            int have = known ? import_available(dll, fn) : -1;
            if (have == 1) continue;
            if (!strncasecmp(dll, "d3dx9_", 6) || !strncasecmp(dll, "d3dcompiler_", 12)) {     /* taken from a real library at run time */
                char real[PATH_MAX * 2];
                if (real_lib_has(dll, fn, real, sizeof real)) {
                    if (!from_real[0]) snprintf(from_real, sizeof from_real, "%*s    (%s functions come from %s)\n", depth * 2, "", dll, !strncmp(real, "/proc/self/fd/", 14) ? "the copy packed into this program" : real);
                    continue;
                }
            }
            if (have == 0) placeholders++;
            problems++;
            if (!known) { missing_here++; continue; }
            if (used < (int)sizeof lines - 200) used += snprintf(lines + used, sizeof lines - used, "%*s    %s  %s%s\n", depth * 2, "", dll, fn, have == 0 ? "  (known, not written yet)" : "");
        }
        if (missing_here && used < (int)sizeof lines - 200)
            used += snprintf(lines + used, sizeof lines - used, "%*s    %s  the whole library is missing (%d function%s)\n", depth * 2, "", dll, missing_here, missing_here == 1 ? "" : "s");
    }
    if (!problems) printf("%*s%-32s ok, all %u functions it imports are there\n%s", depth * 2, "", name, total, from_real);
    else printf("%*s%-32s %u of %u imported functions are missing:\n%s", depth * 2, "", name, problems, total, lines);
    free(img);
    return problems ? 1 : 0;
}
/* Every .asi, .cleo, .dll and .flt below dir, however deep: Mod Loader and CLEO keep plugins in folders of their own. */
static int check_plugins_in(const char *dir, const char *rel, int *seen)
{
    char here[PATH_MAX * 2]; snprintf(here, sizeof here, "%s%s%s", dir, *rel ? "/" : "", rel);
    struct dirent **list; int n = scandir(here, &list, NULL, by_name), bad = 0;
    for (int i = 0; i < n; i++) {
        const char *name = list[i]->d_name, *dot = strrchr(name, '.'); char path[PATH_MAX * 3], sub[PATH_MAX * 2]; struct stat st;
        snprintf(path, sizeof path, "%s/%s", here, name); snprintf(sub, sizeof sub, "%s%s%s", rel, *rel ? "/" : "", name);
        if (strcmp(name, ".") && strcmp(name, "..") && !stat(path, &st)) {
            if (S_ISDIR(st.st_mode)) bad += check_plugins_in(dir, sub, seen);
            else if (dot && (!strcasecmp(dot, ".asi") || !strcasecmp(dot, ".cleo") || !strcasecmp(dot, ".dll") || !strcasecmp(dot, ".flt"))) {
                int before = nchecked;
                int r = check_file(path, name, 0);
                if (nchecked != before) { (*seen)++; bad += r; if (*rel) printf("    (in %s)\n", rel); }
            }
        }
        free(list[i]);
    }
    if (n >= 0) free(list);
    return bad;
}
/* Model archives (.img, version 2: "VER2", a count, then 32 bytes per file with its place and size in 2048-byte
 * sectors) below dir. One whose directory lists files beyond the end of the archive was cut short while it was
 * downloaded or unpacked, and the game waits forever or crashes when it asks for one of those files. */
static int check_archives_in(const char *dir, const char *rel, int to_log)
{
    char here[PATH_MAX * 2]; snprintf(here, sizeof here, "%s%s%s", dir, *rel ? "/" : "", rel);
    struct dirent **list; int n = scandir(here, &list, NULL, by_name), bad = 0;
    for (int i = 0; i < n; i++) {
        const char *name = list[i]->d_name, *dot = strrchr(name, '.'); char path[PATH_MAX * 3], sub[PATH_MAX * 2]; struct stat st;
        snprintf(path, sizeof path, "%s/%s", here, name); snprintf(sub, sizeof sub, "%s%s%s", rel, *rel ? "/" : "", name);
        if (strcmp(name, ".") && strcmp(name, "..") && !stat(path, &st)) {
            if (S_ISDIR(st.st_mode)) bad += check_archives_in(dir, sub, to_log);
            else if (dot && !strcasecmp(dot, ".img")) {
                FILE *f = fopen(path, "rb"); uint32_t head[2] = { 0, 0 };
                if (f && fread(head, 4, 2, f) == 2 && head[0] == 0x32524556 && head[1] && head[1] <= 2000000) {
                    uint32_t *e = malloc((size_t)head[1] * 32); uint64_t need = 0; unsigned cut = 0;
                    if (e && fread(e, 32, head[1], f) == head[1])
                        for (uint32_t k = 0; k < head[1]; k++) {
                            uint16_t a = (uint16_t)e[k * 8 + 1], b = (uint16_t)(e[k * 8 + 1] >> 16);
                            uint64_t end = ((uint64_t)e[k * 8] + (a > b ? a : b)) * 2048;
                            if (end > need) need = end;
                            cut += end > (uint64_t)st.st_size;
                        }
                    free(e);
                    if (cut) {
                        bad++;
                        if (to_log) LOG("WARNING: the archive %s is incomplete: it is %.2f GiB but its contents need %.2f GiB, and %u of its %u files lie beyond its end. "
                                        "It was cut short while being downloaded or unpacked; the game may wait forever or crash until it is replaced by a whole copy.",
                                        sub, st.st_size / 1073741824.0, need / 1073741824.0, cut, head[1]);
                        else printf("%s\n    INCOMPLETE: the file is %.2f GiB but its contents need %.2f GiB; %u of its %u files lie beyond its end.\n"
                                    "    It was cut short while being downloaded or unpacked. Unpack or download it again.\n",
                                    sub, st.st_size / 1073741824.0, need / 1073741824.0, cut, head[1]);
                    }
                }
                if (f) fclose(f);
            }
        }
        free(list[i]);
    }
    if (n >= 0) free(list);
    return bad;
}
void module_check_archives(void) { char dir[PATH_MAX]; loader_mods_dir(dir, sizeof dir); check_archives_in(dir, "", 1); }
int module_check_plugins(void)
{
    char dir[PATH_MAX]; loader_mods_dir(dir, sizeof dir);
    int seen = 0, bad;
    printf("Plugins in %s and the folders below it\n\n", dir);
    bad = check_plugins_in(dir, "", &seen);
    if (!seen) printf("No plugins found. Put .asi files there or in its \"scripts\" folder.\n");
    else if (!bad) printf("\nAll %d plugins have what they import.\n", seen);
    else printf("\n%d of %d plugins import functions the loader lacks. Such a plugin still loads, and often\n"
                "works: the game only stops if it actually calls one of them. Functions a plugin looks up\n"
                "by name while running are not in this list.\n", bad, seen);
    printf("\nModel archives (.img)\n\n");
    int cut = check_archives_in(dir, "", 0);
    if (!cut) printf("None is cut short.\n");
    return bad + cut;
}

/* ResolveDelayLoadedAPI(module, descriptor, hook, system hook, thunk, flags): a library that loads another one only
 * when it is first needed calls this with the slot to fill. The descriptor (Microsoft's IMAGE_DELAYLOAD_DESCRIPTOR)
 * names the other library and has the slot table and the name table side by side. */
uint64_t k_ResolveDelayLoadedAPI(uint32_t *a)
{
    uint32_t base = a[0], d = a[1], thunk = a[4];
    uint32_t fix = (R32(d, 0) & 1) ? base : 0;
    const char *dll = P(fix + R32(d, 4));
    uint32_t iat = fix + R32(d, 12), ilt = fix + R32(d, 16), i = (thunk - iat) / 4, v = R32(ilt, 4 * i);
    char ord[16]; const char *fn;
    if (v & 0x80000000u) { snprintf(ord, sizeof ord, "#%u", v & 0xffff); fn = ord; } else fn = P(fix + v + 2);
    pthread_mutex_lock(&mod_lock);
    uint32_t r = resolve(dll, fn, module_at(base));
    pthread_mutex_unlock(&mod_lock);
    if (trace) LOG("  delay-loaded %s!%s -> %#x", dll, fn, r);
    R32(thunk, 0) = r;
    return r;
}

/* ---- resources -------------------------------------------------------------
 * The resource tree has three levels: type, name, language. A found resource
 * is identified by the address of its data entry { rva, size, codepage, 0 }. */
static uint32_t res_root(uint32_t base)
{
    const uint8_t *img = P(base); uint32_t pe = *(const uint32_t *)(img + 0x3c);
    uint32_t rva = *(const uint32_t *)(img + pe + 0x78 + 2 * 8);
    return rva ? base + rva : 0;
}
static int res_name_is(uint32_t root, uint32_t entry_name, uint32_t want)
{
    if (want < 0x10000) return !(entry_name & 0x80000000u) && entry_name == want;
    const uint16_t *w = P(want);
    if (w[0] == '#') { uint32_t id = 0; for (w++; *w >= '0' && *w <= '9'; w++) id = id * 10 + (*w - '0'); return entry_name == id; }
    if (!(entry_name & 0x80000000u)) return 0;
    const uint16_t *s = P(root + (entry_name & 0x7fffffffu)); uint32_t n = s[0];
    for (uint32_t i = 0; i < n; i++) { uint32_t x = s[1 + i], y = w[i]; if (x < 0x80) x = (uint32_t)toupper((int)x); if (y < 0x80) y = (uint32_t)toupper((int)y); if (!y || x != y) return 0; }
    return w[n] == 0;
}
static uint32_t res_step(uint32_t root, uint32_t dir, uint32_t want, int any)
{
    const uint8_t *d = P(dir); uint32_t count = *(const uint16_t *)(d + 12) + *(const uint16_t *)(d + 14);
    for (uint32_t i = 0; i < count; i++) {
        const uint32_t *e = (const uint32_t *)(d + 16 + 8 * i);
        if (any || res_name_is(root, e[0], want)) return e[1];
    }
    return 0;
}
uint64_t k_FindResourceW(uint32_t *a)          /* (module, name, type) */
{
    uint32_t base = a[0] ? a[0] : image_base, root = res_root(base), e;
    if (!root || (a[0] && a[0] != image_base && !module_is_loaded(a[0]))) { set_err(1812); return 0; }
    if (!((e = res_step(root, root, a[2], 0)) & 0x80000000u)) { set_err(1813); return 0; }
    if (!((e = res_step(root, root + (e & 0x7fffffffu), a[1], 0)) & 0x80000000u)) { set_err(1814); return 0; }
    e = res_step(root, root + (e & 0x7fffffffu), 0, 1);
    if (!e || (e & 0x80000000u)) { set_err(1815); return 0; }
    return root + e;
}
uint64_t k_LoadResource(uint32_t *a) { if (!a[1]) return 0; return (a[0] ? a[0] : image_base) + *(uint32_t *)P(a[1]); }
uint64_t k_SizeofResource(uint32_t *a) { return a[1] ? ((uint32_t *)P(a[1]))[1] : 0; }
uint64_t k_LockResource(uint32_t *a) { return a[0]; }
