/* COM-style objects for the guest: a vtable of 32-bit stubs followed by host data.
 * Object layout in guest memory: [vtable pointer][reference count][extra bytes]. */
#include "loader.h"
#include <stdlib.h>
#include <string.h>

static uint64_t com_qi(uint32_t *a)
{
    uint32_t *obj = P(a[0]);
    obj[1]++;
    *(uint32_t *)P(a[2]) = a[0];            /* every interface of an object shares one vtable for now */
    return 0;
}
static uint64_t com_addref(uint32_t *a) { return ++((uint32_t *)P(a[0]))[1]; }
static uint64_t com_release(uint32_t *a) { uint32_t *o = P(a[0]); return o[1] ? --o[1] : 0; }

struct vt_cache { const struct com_method *methods; uint32_t vtbl; };
static struct vt_cache cache[64];

uint32_t com_new(const char *iface, const struct com_method *methods, int count, int slots, size_t extra)
{
    uint32_t vtbl = 0;
    int c;
    for (c = 0; c < 64 && cache[c].methods; c++)
        if (cache[c].methods == methods) { vtbl = cache[c].vtbl; break; }
    if (!vtbl) {
        uint32_t *vt = lalloc(slots * 4, 1);
        for (int i = 0; i < count; i++)
            vt[methods[i].slot] = export_fn(iface, methods[i].name, methods[i].nargs, methods[i].fn, methods[i].ctx);
        if (!vt[0]) vt[0] = export_fn(iface, "QueryInterface", 3, com_qi, NULL);
        if (!vt[1]) vt[1] = export_fn(iface, "AddRef", 1, com_addref, NULL);
        if (!vt[2]) vt[2] = export_fn(iface, "Release", 1, com_release, NULL);
        for (int i = 3; i < slots; i++)
            if (!vt[i]) {
                char *nm = malloc(24); snprintf(nm, 24, "method #%d", i);
                vt[i] = export_fn(iface, nm, -2, NULL, NULL);      /* argument count unknown: stop if called */
            }
        vtbl = G(vt);
        if (c < 64) { cache[c].methods = methods; cache[c].vtbl = vtbl; }
    }
    uint32_t *obj = lalloc(8 + extra, 1);
    obj[0] = vtbl; obj[1] = 1;
    return G(obj);
}
