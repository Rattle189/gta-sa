#ifndef LOADER_H
#define LOADER_H
#ifdef __cplusplus
extern "C" {
#endif
#include <stdint.h>
#include <stddef.h>
#include <stdio.h>

typedef uint64_t (*import_fn)(uint32_t *a);
struct import_def { const char *dll, *name; int nargs; import_fn fn; const void *ctx; };
extern const struct import_def import_defs[];
extern const int import_def_count;
extern const struct import_def extra_defs[];   /* winx.c: what plugins need beyond the game */
extern const int extra_def_count;
extern const struct import_def bass_defs[];    /* bass.c */
extern const int bass_def_count;
extern const struct import_def ucrt_defs[], net_defs[], gdi_defs[], curl_defs[];   /* ucrt.c, net.c, gdi.c */
extern const int ucrt_def_count, net_def_count, gdi_def_count, curl_def_count;
extern const struct import_def steam_defs[]; extern const int steam_def_count;   /* steam.c */
int steam_bridge_available(const char *asked);
void steam_notice(void);
void steam_bridge_handle(uint32_t handle);
extern const struct import_def compat_defs[];  /* compat.c: common extras for plugins */
extern const int compat_def_count;
void loader_host_path(const char *win, char *out, int for_write);
int loader_path_writable(const char *host);

#define P(x) ((void *)(uintptr_t)(uint32_t)(x))   /* guest pointer -> host */
#define G(p) ((uint32_t)(uintptr_t)(p))           /* host pointer -> guest */

/* main.c */
extern int trace;
extern uint32_t image_base, image_size;
extern char game_dir[];
uint64_t guest_call(uint32_t fn, int nargs, ...);
uint32_t *teb(void);
uint32_t loader_fault_entry(void);        /* compat.c: where a crashed thread continues */
uint32_t import_stub_for(const char *dll, const char *name);
uint32_t export_fn(const char *owner, const char *name, int nargs, import_fn fn, const void *ctx);
const void *call_ctx(void);
void dump_recent_calls(void);
void return_double(double v);   /* set a float/double result for the current call */   /* ctx of the exported function currently being dispatched */
void guest_thread_run(void (*fn)(void *), void *arg, size_t stack_size);
void logf_(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
#define LOG(...) logf_(__VA_ARGS__)

/* lowmem.c: memory below 4 GiB */
void *low_map(size_t size, uint32_t fixed);
void low_unmap(void *p, size_t size);
void low_set_limit(uint32_t limit);
uint32_t low_get_limit(void);
void low_stats(uint64_t *mapped, uint64_t *live);
void *lalloc(size_t size, int zero);
uint32_t ucrt_symbol(const char *name);     /* msvcrt.dll's variables and setjmp/longjmp: a guest address, or 0 */
int ucrt_symbol_known(const char *name);
void *lrealloc(void *p, size_t size, int zero);
void lfree(void *p);
size_t lsize(void *p);
char *lstrdup(const char *s);

/* win32.c: handle table shared by files and synchronisation objects */
enum { H_FREE, H_FILE, H_SYNC, H_FIND };
struct handle { int type, fd; void *obj; };
uint32_t new_handle(int type, int fd, void *obj);
struct handle *get_handle(uint32_t h, int type);
void set_err(uint32_t e);
#define INVALID 0xffffffffu

/* user.c */
void *user_sdl_window(uint32_t hwnd);
void user_post_message(uint32_t hwnd, uint32_t m, uint32_t wp, uint32_t lp);
void user_mouse_state(int32_t *out3, uint8_t *buttons8);
void user_set_client_size(uint32_t hwnd, int w, int h);   /* SDL_Window backing a game window, or NULL */

/* com.c: COM-style objects visible to the guest. Method handlers get a[0] = this. */
struct com_method { int slot; const char *name; int nargs; import_fn fn; const void *ctx; };
uint32_t com_new(const char *iface, const struct com_method *methods, int count, int slots, size_t extra);
#define COM_DATA(thisptr) ((void *)((uint32_t *)P(thisptr) + 2))

/* dx9.cpp: Direct3D 9 bridge to DXVK; returns 0 when DXVK cannot be loaded */
/* Command line options (main.c). Zero means "not given". */
struct options { int fullscreen, width, height, depth, reverb, opengl, fps, background; const char *audio_device; };   /* reverb: percent + 1, so 0 still means "not given" */
extern struct options opt;
void loader_state_path(char *out, size_t size, const char *name);
uint32_t sync_process_handle(int pid, int native);
uint32_t sync_process_ended(uint32_t exit_code);        /* sync.c: child processes */
int sync_process_pid(uint32_t h);
int sync_process_stop(uint32_t h);
extern char guest_exe_name[];                 /* main.c: the program's name inside its folder, e.g. gta_sa.exe */
const char *loader_cmdline(void);             /* the guest's command line, UTF-8 */
int loader_utf8_to_wide(const uint8_t *s, int n, uint16_t *d, int cap);
int loader_wide_to_utf8(const uint16_t *s, int n, uint8_t *d, int cap);
void module_main_tls(uint32_t tls_dir);       /* module.c: thread-local data of the main program */
int d3d9_uses_opengl(void);                  /* dx9.cpp: decides the renderer on first call */
uint64_t loader_memstats_call(uint32_t *a);     /* main.c: memory figures for plugins (kernel32!sa_loader_memstats) */
void loader_frame_tick(void);                 /* main.c: once per presented frame, on the game's thread */
void profile_report(void);                    /* main.c: SA_PROFILE sampling profiler */
void loader_restart(void);                    /* start the loader again with the same arguments */
/* module.c: extra Windows libraries (plugins and what they bring along) */
uint32_t module_load(const char *name);                    /* by name, searching the mods and game folders */
uint32_t module_load_file(const char *path, const char *name);
uint32_t module_find(const char *name);
uint32_t module_export(uint32_t base, const char *name);
int module_is_loaded(uint32_t base);
const char *module_file_name(uint32_t base);
const char *module_containing(uint32_t addr, uint32_t *offset);
const char *module_rel_at(uint32_t addr);
int module_list(uint32_t *out, int max);
uint32_t module_size(uint32_t base);
void module_tls_attach(void);
void module_load_plugins(void);
int module_check_plugins(void);                            /* --check-mods: report what each plugin lacks, loading nothing */
int import_available(const char *dll, const char *name);  /* 1 implemented, 0 a placeholder that stops the game, -1 unknown */
int import_dll_known(const char *dll);                     /* the loader has its own implementation of this library */
void loader_mods_dir(char *out, size_t size);
const char *loader_data_dir(void), *loader_conf_dir(void), *loader_saves_dir(void);   /* dirs.c */
int loader_find_file(const char *win_name, char *out, size_t size);
uint32_t d3d9_bridge_create(uint32_t sdk_version);
#ifdef __cplusplus
}
#endif
#endif
