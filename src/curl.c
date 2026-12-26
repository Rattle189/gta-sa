/* libcurl.dll for plugins: the small part of curl's "easy" interface that a plugin needs to fetch one file, carried
 * out by the system's own curl library. Written from curl's public documentation of these functions.
 *
 * Only plain downloads over http and https are done, each is named in the log, and nothing is ever sent except the
 * request for the address the plugin gave. SA_NO_PLUGIN_DOWNLOADS=1 turns it off: plugins are then told curl could
 * not start, which they treat as being offline. Without a curl library on the system the same happens. */
#define _GNU_SOURCE
#include <dlfcn.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include "loader.h"

#define SFN(name) static uint64_t name(uint32_t *a)
#define CURL "libcurl.dll"
enum { OPT_WRITEDATA = 10001, OPT_URL = 10002, OPT_TIMEOUT = 13, OPT_NOPROGRESS = 43, OPT_FOLLOW = 52, OPT_CONNECTTIMEOUT = 78, OPT_WRITEFUNCTION = 20011,
       OPT_MAXFILESIZE = 114, OPT_PROTOCOLS_STR = 318, OPT_NOSIGNAL = 99, E_FAILED_INIT = 2, E_UNKNOWN_OPTION = 48, MAX_BYTES = 32 << 20 };
struct easy { char *url; uint32_t write_fn, write_data; long timeout, connect_timeout; };
struct body { char *data; size_t len; };

static void *lib; static void *(*h_init)(void); static int (*h_setopt)(void *, int, ...); static int (*h_perform)(void *); static void (*h_cleanup)(void *);
static int host_curl(void)
{
    static int tried;
    if (!tried++ && !getenv("SA_NO_PLUGIN_DOWNLOADS") && (lib = dlopen("libcurl.so.4", RTLD_NOW | RTLD_LOCAL))) {
        h_init = dlsym(lib, "curl_easy_init"); h_setopt = dlsym(lib, "curl_easy_setopt"); h_perform = dlsym(lib, "curl_easy_perform"); h_cleanup = dlsym(lib, "curl_easy_cleanup");
        if (!h_init || !h_setopt || !h_perform || !h_cleanup) lib = NULL;
    }
    if (!lib) { static int said; if (!said++) LOG("a plugin asked for an internet download; %s, so it is told it is offline",
                                                  getenv("SA_NO_PLUGIN_DOWNLOADS") ? "SA_NO_PLUGIN_DOWNLOADS is set" : "the system has no curl library (libcurl.so.4)"); }
    return lib != NULL;
}
static size_t collect(char *data, size_t size, size_t n, void *to)
{
    struct body *b = to; size_t add = size * n;
    if (b->len + add > MAX_BYTES) return 0;
    char *grown = realloc(b->data, b->len + add + 1);
    if (!grown) return 0;
    b->data = grown; memcpy(b->data + b->len, data, add); b->len += add;
    return add;
}
SFN(c_global_init) { (void)a; return host_curl() ? 0 : E_FAILED_INIT; }
SFN(c_easy_init) { (void)a; if (!host_curl()) return 0; struct easy *e = lalloc(sizeof *e, 1); return G(e); }
SFN(c_easy_setopt)
{
    if (!a[0]) return E_FAILED_INIT;
    struct easy *e = P(a[0]);
    switch (a[1]) {
    case OPT_URL: free(e->url); e->url = a[2] ? strdup(P(a[2])) : NULL; return 0;
    case OPT_WRITEFUNCTION: e->write_fn = a[2]; return 0;
    case OPT_WRITEDATA: e->write_data = a[2]; return 0;
    case OPT_TIMEOUT: e->timeout = (long)a[2]; return 0;
    case OPT_CONNECTTIMEOUT: e->connect_timeout = (long)a[2]; return 0;
    case 41: case OPT_NOPROGRESS: case OPT_FOLLOW: case 64: case 81: case 10018: case OPT_NOSIGNAL: return 0;   /* verbose, progress, redirects, certificate checks (always on here), user agent */
    }
    LOG("a plugin set curl option %u, which is not carried over", a[1]);
    return E_UNKNOWN_OPTION;
}
SFN(c_easy_perform)
{
    if (!a[0]) return E_FAILED_INIT;
    struct easy *e = P(a[0]); struct body body = { 0 }; int r;
    if (!e->url || (strncasecmp(e->url, "https://", 8) && strncasecmp(e->url, "http://", 7))) { LOG("a plugin asked curl for \"%s\"; only http and https downloads are done", e->url ? e->url : ""); return 1; }
    if (!e->write_fn) { LOG("a plugin asked for a download of %s without a routine to receive it; not done", e->url); return E_FAILED_INIT; }
    LOG("a plugin downloads %s", e->url);
    void *h = h_init();
    if (!h) return E_FAILED_INIT;
    h_setopt(h, OPT_URL, e->url); h_setopt(h, OPT_FOLLOW, 1L); h_setopt(h, OPT_NOSIGNAL, 1L); h_setopt(h, OPT_MAXFILESIZE, (long)MAX_BYTES);
    h_setopt(h, OPT_PROTOCOLS_STR, "http,https");
    h_setopt(h, OPT_TIMEOUT, e->timeout > 0 ? e->timeout : 30L); h_setopt(h, OPT_CONNECTTIMEOUT, e->connect_timeout > 0 ? e->connect_timeout : 10L);
    h_setopt(h, OPT_WRITEFUNCTION, collect); h_setopt(h, OPT_WRITEDATA, &body);
    r = h_perform(h);
    h_cleanup(h);
    if (r) LOG("  the download failed (curl error %d)", r);
    else {                                                     /* hand it to the plugin's own routine, piece by piece, from memory the plugin can reach */
        enum { PIECE = 16384 }; char *piece = lalloc(PIECE, 0);
        for (size_t at = 0; at < body.len && !r; at += PIECE) {
            size_t n = body.len - at < PIECE ? body.len - at : PIECE;
            memcpy(piece, body.data + at, n);
            if ((uint32_t)guest_call(e->write_fn, 4, G(piece), 1, (uint32_t)n, e->write_data) != n) r = 23;   /* CURLE_WRITE_ERROR */
        }
        lfree(piece);
        if (!r) LOG("  %zu bytes received", body.len);
    }
    free(body.data);
    return (uint32_t)r;
}
SFN(c_easy_cleanup) { if (a[0]) { struct easy *e = P(a[0]); free(e->url); lfree(e); } return 0; }
SFN(c_nothing) { (void)a; return 0; }
SFN(c_no_info) { (void)a; return E_UNKNOWN_OPTION; }

const struct import_def curl_defs[] = {
    {CURL,"curl_global_init",-1,c_global_init}, {CURL,"curl_global_cleanup",-1,c_nothing}, {CURL,"curl_easy_init",-1,c_easy_init}, {CURL,"curl_easy_cleanup",-1,c_easy_cleanup},
    {CURL,"curl_easy_setopt",-1,c_easy_setopt}, {CURL,"curl_easy_perform",-1,c_easy_perform}, {CURL,"curl_easy_getinfo",-1,c_no_info}, {CURL,"curl_easy_strerror",-1,c_nothing},
    {CURL,"curl_slist_append",-1,c_nothing}, {CURL,"curl_slist_free_all",-1,c_nothing},
};
const int curl_def_count = sizeof curl_defs / sizeof curl_defs[0];
