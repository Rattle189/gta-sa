/* The Universal C Runtime (the api-ms-win-crt-*.dll family) as far as plugins
 * import it. Everything here is cdecl. Most calls map onto the host's C
 * library; the work is in translating pointers, 32-bit argument lists and the
 * few structures whose layout differs. */
#define _GNU_SOURCE
#include <pthread.h>
#include "loader.h"
#include <ctype.h>
#include <errno.h>
#include <limits.h>
#include <math.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#define SFN(name) static uint64_t name(uint32_t *a)
uint64_t k_CreateThread(uint32_t *a);
uint64_t k_ExitProcess(uint32_t *a);

static double dbl(const uint32_t *a) { double d; memcpy(&d, a, 8); return d; }
static float flt(const uint32_t *a) { float f; memcpy(&f, a, 4); return f; }
static uint64_t u64(const uint32_t *a) { return (uint64_t)a[1] << 32 | a[0]; }
static size_t wlen(const uint16_t *w) { size_t n = 0; while (w[n]) n++; return n; }
static char *narrow_dup(const uint16_t *w)     /* host copy; free() it */
{
    size_t n = wlen(w); char *o = malloc(n + 1);
    for (size_t i = 0; i <= n; i++) o[i] = w[i] < 0x100 ? (char)w[i] : '?';
    return o;
}

/* ---- errno ------------------------------------------------------------ */
static __thread uint32_t *errno_slot;
static uint32_t *guest_errno(void) { if (!errno_slot) errno_slot = lalloc(4, 1); return errno_slot; }
static void set_errno(int e) { *guest_errno() = (uint32_t)e; }
SFN(c_errno) { (void)a; return G(guest_errno()); }

/* ---- memory and strings ------------------------------------------------ */
SFN(c_malloc) { return G(lalloc(a[0] ? a[0] : 1, 0)); }
SFN(c_free) { if (a[0]) lfree(P(a[0])); return 0; }
SFN(c_realloc) { if (!a[0]) return G(lalloc(a[1] ? a[1] : 1, 0)); if (!a[1]) { lfree(P(a[0])); return 0; } return G(lrealloc(P(a[0]), a[1], 0)); }
SFN(c_msize) { return lsize(P(a[0])); }
SFN(c_aligned_malloc)
{
    uint32_t align = a[1] < 4 ? 4 : a[1];
    uint8_t *raw = lalloc(a[0] + align + 4, 0);
    uint32_t at = (G(raw) + 4 + align - 1) & ~(align - 1);
    ((uint32_t *)P(at))[-1] = G(raw);
    return at;
}
SFN(c_aligned_free) { if (a[0]) lfree(P(((uint32_t *)P(a[0]))[-1])); return 0; }

SFN(c_memchr) { return G(memchr(P(a[0]), (int)a[1], a[2])); }
SFN(c_memcmp) { return (uint32_t)memcmp(P(a[0]), P(a[1]), a[2]); }
SFN(c_memcpy) { memcpy(P(a[0]), P(a[1]), a[2]); return a[0]; }
SFN(c_memmove) { memmove(P(a[0]), P(a[1]), a[2]); return a[0]; }
SFN(c_memset) { memset(P(a[0]), (int)a[1], a[2]); return a[0]; }
SFN(c_strchr) { return G(strchr(P(a[0]), (int)a[1])); }
SFN(c_strstr) { return G(strstr(P(a[0]), P(a[1]))); }
SFN(c_strcmp) { return (uint32_t)strcmp(P(a[0]), P(a[1])); }
SFN(c_strncmp) { return (uint32_t)strncmp(P(a[0]), P(a[1]), a[2]); }
SFN(c_stricmp) { return (uint32_t)strcasecmp(P(a[0]), P(a[1])); }
SFN(c_strnicmp) { return (uint32_t)strncasecmp(P(a[0]), P(a[1]), a[2]); }
SFN(c_strcpy) { strcpy(P(a[0]), P(a[1])); return a[0]; }
SFN(c_strncpy) { strncpy(P(a[0]), P(a[1]), a[2]); return a[0]; }
SFN(c_strlen) { return strlen(P(a[0])); }
SFN(c_strnlen) { return strnlen(P(a[0]), a[1]); }
SFN(c_strdup) { return G(lstrdup(P(a[0]))); }
SFN(c_strtok_s)
{
    uint32_t *save = P(a[2]); char *s = a[0] ? P(a[0]) : P(*save); const char *delim = P(a[1]);
    if (!s) return 0;
    s += strspn(s, delim);
    if (!*s) { *save = G(s); return 0; }
    char *e = s + strcspn(s, delim);
    if (*e) *e++ = 0;
    *save = G(e);
    return G(s);
}
SFN(c_wcslen) { return wlen(P(a[0])); }
SFN(c_wcsnlen) { const uint16_t *w = P(a[0]); size_t n = 0; while (n < a[1] && w[n]) n++; return n; }
SFN(c_wcscmp) { const uint16_t *x = P(a[0]), *y = P(a[1]); while (*x && *x == *y) x++, y++; return (uint32_t)((int)*x - (int)*y); }
static int wfold(int c) { return c < 0x80 ? tolower(c) : c; }
SFN(c_wcsicmp) { const uint16_t *x = P(a[0]), *y = P(a[1]); while (*x && wfold(*x) == wfold(*y)) x++, y++; return (uint32_t)(wfold(*x) - wfold(*y)); }
SFN(c_wcsnicmp)
{
    const uint16_t *x = P(a[0]), *y = P(a[1]); size_t n = a[2];
    for (; n; n--, x++, y++) { if (wfold(*x) != wfold(*y)) return (uint32_t)(wfold(*x) - wfold(*y)); if (!*x) break; }
    return 0;
}
SFN(c_wcsncpy) { uint16_t *d = P(a[0]); const uint16_t *s = P(a[1]); size_t i = 0; for (; i < a[2] && s[i]; i++) d[i] = s[i]; for (; i < a[2]; i++) d[i] = 0; return a[0]; }
SFN(c_wcsrchr) { uint16_t *w = P(a[0]), *hit = NULL; for (;; w++) { if (*w == (uint16_t)a[1]) hit = w; if (!*w) break; } return G(hit); }

SFN(c_isalnum) { return a[0] < 256 && isalnum((int)a[0]); }
SFN(c_isalpha) { return a[0] < 256 && isalpha((int)a[0]); }
SFN(c_isdigit) { return a[0] < 256 && isdigit((int)a[0]); }
SFN(c_islower) { return a[0] < 256 && islower((int)a[0]); }
SFN(c_isspace) { return a[0] < 256 && isspace((int)a[0]); }
SFN(c_isxdigit) { return a[0] < 256 && isxdigit((int)a[0]); }
SFN(c_tolower) { return a[0] < 256 ? (uint32_t)tolower((int)a[0]) : a[0]; }
SFN(c_toupper) { return a[0] < 256 ? (uint32_t)toupper((int)a[0]) : a[0]; }
SFN(c_towlower) { return (a[0] & 0xffff) < 0x80 ? (uint32_t)tolower((int)(a[0] & 0xffff)) : (a[0] & 0xffff); }

/* ---- number conversion -------------------------------------------------- */
static void end_out(uint32_t endp, const char *base, const char *end) { if (endp) *(uint32_t *)P(endp) = G(base) + (uint32_t)(end - base); }
SFN(c_strtod) { char *s = P(a[0]), *e; errno = 0; double v = strtod(s, &e); end_out(a[1], s, e); if (errno) set_errno(34); return_double(v); return 0; }
SFN(c_strtof) { char *s = P(a[0]), *e; errno = 0; float v = strtof(s, &e); end_out(a[1], s, e); if (errno) set_errno(34); return_double(v); return 0; }
SFN(c_atof) { return_double(atof(P(a[0]))); return 0; }
static int32_t clamp32(long long v) { if (v > INT32_MAX) { set_errno(34); return INT32_MAX; } if (v < INT32_MIN) { set_errno(34); return INT32_MIN; } return (int32_t)v; }
SFN(c_strtol) { char *s = P(a[0]), *e; long long v = strtoll(s, &e, (int)a[2]); end_out(a[1], s, e); return (uint32_t)clamp32(v); }
SFN(c_strtoul)
{
    char *s = P(a[0]), *e; errno = 0; unsigned long long v = strtoull(s, &e, (int)a[2]); end_out(a[1], s, e);
    const char *p = s; while (isspace((unsigned char)*p)) p++;
    if (*p == '-') return (uint32_t)v;
    if (errno || v > UINT32_MAX) { set_errno(34); return UINT32_MAX; }
    return (uint32_t)v;
}
SFN(c_strtoll) { char *s = P(a[0]), *e; errno = 0; long long v = strtoll(s, &e, (int)a[2]); end_out(a[1], s, e); if (errno) set_errno(34); return (uint64_t)v; }
SFN(c_strtoull) { char *s = P(a[0]), *e; errno = 0; unsigned long long v = strtoull(s, &e, (int)a[2]); end_out(a[1], s, e); if (errno) set_errno(34); return v; }
SFN(c_atoi) { return (uint32_t)clamp32(strtoll(P(a[0]), NULL, 10)); }
SFN(c_atoll) { return (uint64_t)strtoll(P(a[0]), NULL, 10); }
static void wend_out(uint32_t endp, uint32_t wbase, const char *base, const char *end) { if (endp) *(uint32_t *)P(endp) = wbase + 2 * (uint32_t)(end - base); }
SFN(c_wcstoul) { char *s = narrow_dup(P(a[0])), *e; unsigned long long v = strtoull(s, &e, (int)a[2]); wend_out(a[1], a[0], s, e); free(s); return v > UINT32_MAX ? UINT32_MAX : (uint32_t)v; }
SFN(c_wcstoull) { char *s = narrow_dup(P(a[0])), *e; unsigned long long v = strtoull(s, &e, (int)a[2]); wend_out(a[1], a[0], s, e); free(s); return v; }
SFN(c_wtoi) { char *s = narrow_dup(P(a[0])); int32_t v = clamp32(strtoll(s, NULL, 10)); free(s); return (uint32_t)v; }
SFN(c_wtoi64) { char *s = narrow_dup(P(a[0])); long long v = strtoll(s, NULL, 10); free(s); return (uint64_t)v; }

/* Multibyte <-> wide in the "C" locale: one byte is one character. */
SFN(c_mbrtowc)
{
    if (!a[1]) return 0;
    if (!a[2]) return (uint32_t)-2;
    uint8_t c = *(uint8_t *)P(a[1]);
    if (a[0]) *(uint16_t *)P(a[0]) = c;
    return c != 0;
}
SFN(c_mbtowc_l) { if (!a[1]) return 0; uint8_t c = *(uint8_t *)P(a[1]); if (!a[2]) return (uint32_t)-1; if (a[0]) *(uint16_t *)P(a[0]) = c; return c != 0; }
SFN(c_mbrlen) { if (!a[0] || !a[1]) return 0; return *(uint8_t *)P(a[0]) != 0; }
SFN(c_mbsrtowcs)
{
    uint32_t *src = P(a[1]); const uint8_t *s = P(*src); uint16_t *d = a[0] ? P(a[0]) : NULL; size_t i = 0;
    if (!d) return strlen((const char *)s);
    for (; i < a[2]; i++) { d[i] = s[i]; if (!s[i]) { *src = 0; return i; } }
    *src += (uint32_t)i;
    return i;
}
SFN(c_wcrtomb) { if (!a[0]) return 1; uint16_t c = (uint16_t)a[1]; if (c > 0xff) { set_errno(42); return (uint32_t)-1; } *(uint8_t *)P(a[0]) = (uint8_t)c; return 1; }
SFN(c_wcrtomb_s)                               /* (size_t *ret, char *dst, size_t size, wchar_t c, mbstate_t *) */
{
    uint16_t c = (uint16_t)a[3];
    if (c > 0xff) { if (a[0]) *(uint32_t *)P(a[0]) = (uint32_t)-1; return 42; }
    if (a[1] && a[2]) *(uint8_t *)P(a[1]) = (uint8_t)c;
    if (a[0]) *(uint32_t *)P(a[0]) = 1;
    return 0;
}

/* ---- maths --------------------------------------------------------------- */
static char *format_guest(const char *fmt, uint32_t va, int wide_default, size_t *len_out);
#define MATH1(n) SFN(c_##n) { return_double(n(dbl(a))); return 0; }
#define MATH2(n) SFN(c_##n) { return_double(n(dbl(a), dbl(a + 2))); return 0; }
MATH1(acos) MATH1(asin) MATH1(atan) MATH1(ceil) MATH1(floor) MATH1(log) MATH1(log2)
MATH2(atan2) MATH2(fmax) MATH2(fmin) MATH2(pow)
SFN(c_lrint) { return (uint32_t)(int32_t)lrint(dbl(a)); }
/* _dclass and _fdclass: the kind of a floating-point number, in the C runtime's own codes */
static uint32_t fp_kind(double d) { int c = fpclassify(d); return c == FP_NAN ? 2 : c == FP_INFINITE ? 1 : c == FP_ZERO ? 0 : c == FP_SUBNORMAL ? (uint32_t)-2 : (uint32_t)-1; }
SFN(c_dclass) { return (uint16_t)fp_kind(dbl(a)); }
SFN(c_fdclass) { return (uint16_t)fp_kind(flt(a)); }
SFN(c_calloc) { uint64_t n = (uint64_t)a[0] * a[1]; return n > 0x7fffffff ? 0 : G(lalloc(n ? n : 1, 1)); }
SFN(c_recalloc)                                /* (block, count, size): realloc whose new part is zero */
{
    uint64_t n = (uint64_t)a[1] * a[2]; if (n > 0x7fffffff) return 0;
    uint8_t *q = lalloc(n ? n : 1, 1);
    if (q && a[0]) { size_t old = lsize(P(a[0])); memcpy(q, P(a[0]), old < n ? old : n); lfree(P(a[0])); }
    return G(q);
}
SFN(c_isprint) { return a[0] >= 0x20 && a[0] < 0x7f; }
SFN(c_strcspn) { return strcspn(P(a[0]), P(a[1])); }
/* More of the C runtime, as Wine's shader compiler (vkd3d, inside its wined3d.dll) uses it. */
SFN(c_fmaxf) { return_double(fmaxf(flt(a), flt(a + 1))); return 0; }
SFN(c_fminf) { return_double(fminf(flt(a), flt(a + 1))); return 0; }
SFN(c_exp2f) { return_double(exp2f(flt(a))); return 0; }
SFN(c_log2f) { return_double(log2f(flt(a))); return 0; }
SFN(c_truncf) { return_double(truncf(flt(a))); return 0; }
SFN(c_fmaf) { return_double(fmaf(flt(a), flt(a + 1), flt(a + 2))); return 0; }
SFN(c_fma) { return_double(fma(dbl(a), dbl(a + 2), dbl(a + 4))); return 0; }
SFN(c_modf) { double ip, r = modf(dbl(a), &ip); memcpy(P(a[2]), &ip, 8); return_double(r); return 0; }
SFN(c_dsign) { return signbit(dbl(a)) ? 0x8000 : 0; }
SFN(c_fdsign) { return signbit(flt(a)) ? 0x8000 : 0; }
SFN(c_strtof_l) { char *s = P(a[0]), *e; float v = strtof(s, &e); end_out(a[1], s, e); return_double(v); return 0; }
SFN(c_strcat) { strcat(P(a[0]), P(a[1])); return a[0]; }
SFN(c_strpbrk) { return G(strpbrk(P(a[0]), P(a[1]))); }
SFN(c_bsearch)         /* (key, base, count, size, compare): the comparator is the caller's */
{
    uint32_t lo = 0, hi = a[2];
    while (lo < hi) {
        uint32_t mid = lo + (hi - lo) / 2, at = a[1] + mid * a[3];
        int c = (int32_t)guest_call(a[4], 2, a[0], at);
        if (!c) return at;
        if (c < 0) hi = mid; else lo = mid + 1;
    }
    return 0;
}
SFN(c_strrchr) { return G(strrchr(P(a[0]), (int)a[1])); }
/* qsort(base, count, size, compare): the comparison is the caller's 32-bit routine, so the sorting is done here
 * (a plain merge sort, which also keeps equal elements in order) and it is called for every pair. */
static void sort_run(uint8_t *v, uint8_t *tmp, size_t n, size_t size, uint32_t cmp)
{
    if (n < 2) return;
    size_t h = n / 2, i = 0, j = h, k = 0;
    sort_run(v, tmp, h, size, cmp); sort_run(v + h * size, tmp, n - h, size, cmp);
    while (i < h && j < n) {
        int take_right = (int32_t)guest_call(cmp, 2, G(v + j * size), G(v + i * size)) < 0;
        memcpy(tmp + k++ * size, v + (take_right ? j++ : i++) * size, size);
    }
    while (i < h) memcpy(tmp + k++ * size, v + i++ * size, size);
    while (j < n) memcpy(tmp + k++ * size, v + j++ * size, size);
    memcpy(v, tmp, n * size);
}
SFN(c_qsort)
{
    if (a[1] < 2 || !a[2]) return 0;
    uint8_t *tmp = lalloc((size_t)a[1] * a[2], 0);
    sort_run(P(a[0]), tmp, a[1], a[2], a[3]);
    lfree(tmp);
    return 0;
}
SFN(c_nt_vsnprintf)                            /* ntdll's _vsnprintf(buffer, count, format, arguments) */
{
    size_t n; char *s = format_guest(P(a[2]), a[3], 0, &n); uint32_t r = (uint32_t)n;
    if (a[0] && a[1]) { size_t copy = n < a[1] ? n : a[1]; memcpy(P(a[0]), s, copy); if (copy < a[1]) ((char *)P(a[0]))[copy] = 0; }
    if (n > a[1]) r = (uint32_t)-1;
    free(s);
    return r;
}
SFN(c_cos) { return_double(cos(dbl(a))); return 0; }
SFN(c_sin) { return_double(sin(dbl(a))); return 0; }
SFN(c_tan) { return_double(tan(dbl(a))); return 0; }
SFN(c_tanh) { return_double(tanh(dbl(a))); return 0; }
SFN(c_exp) { return_double(exp(dbl(a))); return 0; }
SFN(c_sqrt) { return_double(sqrt(dbl(a))); return 0; }
SFN(c_hypot) { return_double(hypot(dbl(a), dbl(a + 2))); return 0; }
SFN(c_remainderf) { return_double(remainderf(flt(a), flt(a + 1))); return 0; }
SFN(c_lround) { return (uint32_t)(int32_t)lround(dbl(a)); }
SFN(c_lroundf) { return (uint32_t)(int32_t)lroundf(flt(a)); }
SFN(c_llround) { return (uint64_t)llround(dbl(a)); }
SFN(c_zero) { (void)a; return 0; }

/* ---- formatted output -----------------------------------------------------
 * The argument list is the guest's: 4-byte slots, 8 bytes for long long and
 * double. Each conversion is handed to the host's snprintf on its own. */
struct out { char *buf; size_t len, cap; };
static void put(struct out *o, const char *s, size_t n)
{
    if (o->len + n + 1 > o->cap) { o->cap = (o->len + n + 1) * 2; o->buf = realloc(o->buf, o->cap); }
    memcpy(o->buf + o->len, s, n); o->len += n; o->buf[o->len] = 0;
}
/* wide_default: in the wide printf family %s and %c take wide arguments. */
static char *format_guest(const char *fmt, uint32_t va, int wide_default, size_t *len_out)
{
    struct out o = { malloc(256), 0, 256 }; o.buf[0] = 0;
    const uint32_t *ap = P(va);
    while (*fmt) {
        const char *pct = strchr(fmt, '%');
        if (!pct) { put(&o, fmt, strlen(fmt)); break; }
        put(&o, fmt, (size_t)(pct - fmt));
        fmt = pct + 1;
        if (*fmt == '%') { put(&o, "%", 1); fmt++; continue; }
        char spec[48] = "%"; size_t sl = 1;
        while (*fmt && strchr("-+ #0", *fmt) && sl < 8) spec[sl++] = *fmt++;
        for (int part = 0; part < 2; part++) {
            if (part) { if (*fmt != '.') break; spec[sl++] = *fmt++; }
            if (*fmt == '*') { sl += (size_t)snprintf(spec + sl, 12, "%d", (int)*ap++); fmt++; }
            else while (isdigit((unsigned char)*fmt) && sl < 30) spec[sl++] = *fmt++;
        }
        int size = 4, is_wide = wide_default, is_narrow = 0;       /* size of an integer argument in bytes */
        for (;; fmt++) {
            if (*fmt == 'l') { if (fmt[1] == 'l') { size = 8; fmt++; } else is_wide = 1; }
            else if (*fmt == 'h') { is_narrow = 1; is_wide = 0; if (fmt[1] == 'h') fmt++; }
            else if (*fmt == 'j' || *fmt == 'L') size = 8;
            else if (*fmt == 'z' || *fmt == 't') size = 4;
            else if (*fmt == 'w') is_wide = 1;
            else if (*fmt == 'I') { if (fmt[1] == '6' && fmt[2] == '4') { size = 8; fmt += 2; } else if (fmt[1] == '3' && fmt[2] == '2') fmt += 2; }
            else break;
        }
        char conv = *fmt ? *fmt++ : 0, tmp[512]; int n = 0;
        if (conv == 'S') { conv = 's'; is_wide = !wide_default && !is_narrow; }
        if (conv == 'C') { conv = 'c'; is_wide = !wide_default && !is_narrow; }
        if (strchr("diuxXo", conv) && conv) {
            uint64_t v;
            if (size == 8) { v = u64(ap); ap += 2; } else { v = *ap++; if (conv == 'd' || conv == 'i') v = (uint64_t)(int64_t)(int32_t)v; }
            snprintf(spec + sl, sizeof spec - sl, "ll%c", conv);
            n = snprintf(tmp, sizeof tmp, spec, (unsigned long long)v);
        } else if (conv && strchr("eEfFgGaA", conv)) {
            double v = dbl(ap); ap += 2;
            spec[sl++] = conv; spec[sl] = 0;
            n = snprintf(tmp, sizeof tmp, spec, v);
        } else if (conv == 'c') {
            uint32_t v = *ap++;
            spec[sl++] = 'c'; spec[sl] = 0;
            n = snprintf(tmp, sizeof tmp, spec, is_wide && v > 0xff ? '?' : (int)(v & 0xff));
        } else if (conv == 'p') {
            n = snprintf(tmp, sizeof tmp, "%08X", *ap++);
        } else if (conv == 'n') {
            uint32_t at = *ap++; if (at) *(uint32_t *)P(at) = (uint32_t)o.len;
        } else if (conv == 's') {
            uint32_t at = *ap++; char *s, *own = NULL;
            if (!at) s = "(null)"; else if (is_wide) s = own = narrow_dup(P(at)); else s = P(at);
            spec[sl++] = 's'; spec[sl] = 0;
            int need = snprintf(NULL, 0, spec, s);
            char *big = malloc((size_t)need + 1);
            snprintf(big, (size_t)need + 1, spec, s);
            put(&o, big, (size_t)need);
            free(big); free(own);
        } else { put(&o, "%", 1); if (conv) put(&o, &conv, 1); }
        if (n > 0) put(&o, tmp, (size_t)n < sizeof tmp ? (size_t)n : sizeof tmp - 1);
    }
    *len_out = o.len;
    return o.buf;
}

/* ---- streams ---------------------------------------------------------------
 * A guest FILE* is a small block in low memory holding the host FILE*. */
static FILE *host_file(uint32_t g) { FILE *f; if (!g) return NULL; memcpy(&f, P(g), sizeof f); return f; }
/* The block is as large as the older runtime's own record: 32 bytes of FILE and, after it, the lock that MinGW's
 * stdio enters itself for any stream that is not one of the three standard ones (zeroes are an unowned lock). */
static uint32_t wrap_file(FILE *f) { if (!f) return 0; void *g = lalloc(64, 1); memcpy(g, &f, sizeof f); return G(g); }
SFN(c_iob)
{
    static uint32_t std[3];
    uint32_t i = a[0] < 3 ? a[0] : 2;
    if (!std[i]) std[i] = wrap_file(i == 0 ? stdin : stderr);      /* the loader's log is on stderr; plugin output joins it */
    return std[i];
}
static uint32_t open_stream(const char *name, const char *mode)
{
    char path[PATH_MAX * 2], m[8] = ""; size_t k = 0;
    int writes = strpbrk(mode, "wa+") != NULL;
    for (const char *c = mode; *c && k < 3; c++) if (strchr("rwa+", *c)) m[k++] = *c;
    loader_host_path(name, path, writes);
    if (writes && !loader_path_writable(path)) { set_errno(13); return 0; }
    FILE *f = fopen(path, m);
    if (!f) { if (getenv("SA_FILE_TRACE")) LOG("fopen(%s -> %s, %s) failed: %s", name, path, m, strerror(errno)); set_errno(errno == ENOENT ? 2 : 13); }
    return wrap_file(f);
}
SFN(c_fopen) { return open_stream(P(a[0]), P(a[1])); }
SFN(c_wfopen) { char *n = narrow_dup(P(a[0])), *m = narrow_dup(P(a[1])); uint32_t r = open_stream(n, m); free(n); free(m); return r; }
SFN(c_fclose) { FILE *f = host_file(a[0]); if (!f) return (uint32_t)-1; int r = f == stdin || f == stderr ? 0 : fclose(f); if (f != stdin && f != stderr) lfree(P(a[0])); return (uint32_t)r; }
SFN(c_ferror) { FILE *f = host_file(a[0]); return f ? (uint32_t)ferror(f) : 0; }
SFN(c_feof) { FILE *f = host_file(a[0]); return f ? (uint32_t)feof(f) : 1; }
SFN(c_clearerr) { FILE *f = host_file(a[0]); if (f) clearerr(f); return 0; }
SFN(c_fflush) { FILE *f = host_file(a[0]); return (uint32_t)(f ? fflush(f) : fflush(NULL)); }
SFN(c_fputc) { FILE *f = host_file(a[1]); return f ? (uint32_t)fputc((int)a[0], f) : (uint32_t)-1; }
SFN(c_fputwc) { FILE *f = host_file(a[1]); uint16_t c = (uint16_t)a[0]; if (!f) return 0xffff; fputc(c < 0x100 ? c : '?', f); return c; }
SFN(c_fputs) { FILE *f = host_file(a[1]); return f ? (uint32_t)fputs(P(a[0]), f) : (uint32_t)-1; }
SFN(c_fread) { FILE *f = host_file(a[3]); return f ? fread(P(a[0]), a[1], a[2], f) : 0; }
SFN(c_fwrite) { FILE *f = host_file(a[3]); return f ? fwrite(P(a[0]), a[1], a[2], f) : 0; }
SFN(c_getc) { FILE *f = host_file(a[0]); return f ? (uint32_t)getc(f) : (uint32_t)-1; }
SFN(c_ungetc) { FILE *f = host_file(a[1]); return f ? (uint32_t)ungetc((int)a[0], f) : (uint32_t)-1; }
SFN(c_fseeki64) { FILE *f = host_file(a[0]); return f ? (uint32_t)fseeko(f, (off_t)u64(a + 1), (int)a[3]) : (uint32_t)-1; }
SFN(c_ftelli64) { FILE *f = host_file(a[0]); return f ? (uint64_t)ftello(f) : ~0ull; }
/* (u64 options, stream, format, locale, va_list) */
SFN(c_vfprintf)
{
    FILE *f = host_file(a[2]); size_t n; char *s = format_guest(P(a[3]), a[5], 0, &n);
    if (f) fwrite(s, 1, n, f);
    free(s);
    return n;
}
SFN(c_vfwprintf)
{
    FILE *f = host_file(a[2]); char *fmt = narrow_dup(P(a[3])); size_t n; char *s = format_guest(fmt, a[5], 1, &n);
    if (f) fwrite(s, 1, n, f);
    free(s); free(fmt);
    return n;
}
/* (u64 options, buffer, count, format, locale, va_list); option bit 2 asks for C99 snprintf results */
SFN(c_vsprintf)
{
    size_t n; char *s = format_guest(P(a[4]), a[6], 0, &n); uint32_t r = (uint32_t)n;
    if (a[2] && a[3]) {
        size_t copy = n < a[3] ? n : a[3] - 1;
        memcpy(P(a[2]), s, copy); ((char *)P(a[2]))[copy] = 0;
    }
    if (a[2] && n >= a[3] && !(a[0] & 2)) r = (uint32_t)-1;
    free(s);
    return r;
}
SFN(c_vswprintf)
{
    char *fmt = narrow_dup(P(a[4])); size_t n; char *s = format_guest(fmt, a[6], 1, &n); uint32_t r = (uint32_t)n;
    if (a[2] && a[3]) {
        size_t copy = n < a[3] ? n : a[3] - 1; uint16_t *d = P(a[2]);
        for (size_t i = 0; i < copy; i++) d[i] = (uint8_t)s[i];
        d[copy] = 0;
    }
    if (a[2] && n >= a[3] && !(a[0] & 2)) r = (uint32_t)-1;
    free(s); free(fmt);
    return r;
}
/* Formatted input from a string: the usual conversions, stored at the guest's sizes. */
static int scan_guest(const char *in, const char *fmt, uint32_t va)
{
    const uint32_t *ap = P(va); const char *s = in; int stored = 0;
    while (*fmt) {
        if (isspace((unsigned char)*fmt)) { while (isspace((unsigned char)*s)) s++; fmt++; continue; }
        if (*fmt != '%') { if (*s != *fmt) break; s++; fmt++; continue; }
        fmt++;
        if (*fmt == '%') { if (*s != '%') break; s++; fmt++; continue; }
        int skip = 0, width = 0, size = 4, lflag = 0;
        if (*fmt == '*') { skip = 1; fmt++; }
        while (isdigit((unsigned char)*fmt)) width = width * 10 + (*fmt++ - '0');
        for (;; fmt++) {
            if (*fmt == 'l') { if (fmt[1] == 'l') { size = 8; fmt++; } else lflag = 1; }
            else if (*fmt == 'h') { size = fmt[1] == 'h' ? (fmt++, 1) : 2; }
            else if (*fmt == 'I' && fmt[1] == '6' && fmt[2] == '4') { size = 8; fmt += 2; }
            else if (*fmt == 'z' || *fmt == 'j' || *fmt == 't' || *fmt == 'L') { if (*fmt == 'j') size = 8; }
            else break;
        }
        char conv = *fmt ? *fmt++ : 0, piece[512]; char *e;
        if (conv != 'c' && conv != 'n' && conv != '[') while (isspace((unsigned char)*s)) s++;
        if (conv == 'n') { if (!skip) *(uint32_t *)P(*ap++) = (uint32_t)(s - in); continue; }
        if (!*s) { if (!stored) return -1; break; }
        size_t take = strlen(s); if (width && (size_t)width < take) take = (size_t)width; if (take > sizeof piece - 1) take = sizeof piece - 1;
        memcpy(piece, s, take); piece[take] = 0;
        if (strchr("diuxXo", conv) && conv) {
            int base = conv == 'd' || conv == 'u' ? 10 : conv == 'o' ? 8 : conv == 'i' ? 0 : 16;
            unsigned long long v = conv == 'd' || conv == 'i' ? (unsigned long long)strtoll(piece, &e, base) : strtoull(piece, &e, base);
            if (e == piece) break;
            if (!skip) { memcpy(P(*ap++), &v, (size_t)size); stored++; }
            s += e - piece;
        } else if (conv && strchr("eEfFgGaA", conv)) {
            double v = strtod(piece, &e);
            if (e == piece) break;
            if (!skip) { if (lflag) memcpy(P(*ap++), &v, 8); else { float f = (float)v; memcpy(P(*ap++), &f, 4); } stored++; }
            s += e - piece;
        } else if (conv == 's') {
            size_t n = 0; while (piece[n] && !isspace((unsigned char)piece[n])) n++;
            if (!skip) { char *d = P(*ap++); memcpy(d, piece, n); d[n] = 0; stored++; }
            s += n;
        } else if (conv == 'c') {
            size_t n = width ? (size_t)width : 1; if (n > take) break;
            if (!skip) { memcpy(P(*ap++), piece, n); stored++; }
            s += n;
        } else break;
    }
    return stored;
}
SFN(c_vsscanf) { return (uint32_t)scan_guest(P(a[2]), P(a[4]), a[6]); }      /* (u64 options, input, count, format, locale, va_list) */
SFN(c_vfscanf)                                 /* line-based: enough for reading settings files */
{
    FILE *f = host_file(a[2]); char line[2048];
    if (!f || !fgets(line, sizeof line, f)) return (uint32_t)-1;
    return (uint32_t)scan_guest(line, P(a[3]), a[5]);
}

/* ---- files, time, locale ----------------------------------------------------- */
SFN(c_stat64i32)
{
    char path[PATH_MAX * 2]; struct stat st;
    loader_host_path(P(a[0]), path, 0);
    if (stat(path, &st)) { set_errno(2); return (uint32_t)-1; }
    uint8_t *d = P(a[1]); memset(d, 0, 48);
    uint16_t mode = (S_ISDIR(st.st_mode) ? 0x4000 | 0111 : 0x8000) | 0666; int16_t nlink = 1;
    int32_t size = st.st_size > INT32_MAX ? INT32_MAX : (int32_t)st.st_size; int64_t t = st.st_mtime;
    memcpy(d + 6, &mode, 2); memcpy(d + 8, &nlink, 2); memcpy(d + 20, &size, 4);
    memcpy(d + 24, &t, 8); memcpy(d + 32, &t, 8); memcpy(d + 40, &t, 8);
    return 0;
}
SFN(c_time64) { int64_t t = time(NULL); if (a[0]) memcpy(P(a[0]), &t, 8); return (uint64_t)t; }
SFN(c_strftime_l)
{
    struct tm tm = { 0 }; memcpy(&tm, P(a[3]), 36);              /* the first nine ints are laid out the same */
    return strftime(P(a[0]), a[1], P(a[2]), &tm);
}
SFN(c_pctype)
{
    static uint16_t *table;
    if (!table) {
        table = (uint16_t *)lalloc(2 * 257, 1) + 1;
        for (int c = 0; c < 256; c++)
            table[c] = (uint16_t)((isupper(c) ? 1 : 0) | (islower(c) ? 2 : 0) | (isdigit(c) ? 4 : 0) | (isspace(c) ? 8 : 0) | (ispunct(c) ? 0x10 : 0) |
                                  (iscntrl(c) ? 0x20 : 0) | (c == ' ' || c == '\t' ? 0x40 : 0) | (isxdigit(c) ? 0x80 : 0) | (isalpha(c) ? 0x100 : 0));
    }
    return G(table);
}
SFN(c_one) { (void)a; return 1; }
SFN(c_setlocale) { static char *name; (void)a; if (!name) name = lstrdup("C"); return G(name); }
SFN(c_create_locale) { (void)a; return G(lalloc(16, 1)); }
SFN(c_free_locale) { if (a[0]) lfree(P(a[0])); return 0; }
SFN(c_localeconv)
{
    static uint32_t *lc;
    if (!lc) {
        char *dot = lstrdup("."), *none = lstrdup(""); uint16_t *wdot = lalloc(8, 1); wdot[0] = '.';
        lc = lalloc(96, 1);
        lc[0] = G(dot); for (int i = 1; i < 10; i++) lc[i] = G(none);
        memset(&lc[10], 0x7f, 8);
        lc[12] = G(wdot); for (int i = 13; i < 20; i++) lc[i] = G(wdot + 1);
    }
    return G(lc);
}

/* ---- start-up, shutdown, threads ------------------------------------------------ */
SFN(c_initterm) { for (uint32_t p = a[0]; p < a[1]; p += 4) { uint32_t fn = *(uint32_t *)P(p); if (fn) guest_call(fn, 0); } return 0; }
SFN(c_initterm_e) { for (uint32_t p = a[0]; p < a[1]; p += 4) { uint32_t fn = *(uint32_t *)P(p); if (fn) { uint32_t r = (uint32_t)guest_call(fn, 0); if (r) return r; } } return 0; }
SFN(c_init_onexit) { if (a[0]) memset(P(a[0]), 0, 12); return 0; }
SFN(c_beginthreadex) { uint32_t args[6] = { 0, a[1], a[2], a[3], a[4], a[5] }; return k_CreateThread(args); }
SFN(c_exit) { uint32_t code = a[0]; return k_ExitProcess(&code); }
SFN(c_abort) { (void)a; LOG("a plugin called abort()"); dump_recent_calls(); uint32_t code = 3; return k_ExitProcess(&code); }
SFN(c_assert)
{
    LOG("assertion failed in a plugin: %s (%s line %u)", (char *)P(a[0]), (char *)P(a[1]), a[2]);
    uint32_t code = 3; return k_ExitProcess(&code);
}
SFN(c_sys_nerr) { static uint32_t *n; (void)a; if (!n) { n = lalloc(4, 1); *n = 43; } return G(n); }
static __thread char *err_text;
SFN(c_strerror) { if (!err_text) err_text = lalloc(128, 1); snprintf(err_text, 128, "%s", strerror((int)a[0])); return G(err_text); }
SFN(c_strerror_s) { if (!a[0] || !a[1]) return 22; snprintf(P(a[0]), a[1], "%s", strerror((int)a[2])); return 0; }
SFN(c_rand_s) { uint32_t v = 0; FILE *f = fopen("/dev/urandom", "rb"); if (f) { if (fread(&v, 4, 1, f) != 1) v = (uint32_t)random(); fclose(f); } *(uint32_t *)P(a[0]) = v; return 0; }


/* ---- start-up of a whole program (not a plugin): arguments and environment ---- */
static uint32_t *g_argc, *g_wargv, *g_wenv, *g_zero;
static void build_args(void)
{
    if (g_argc) return;
    const char *c = loader_cmdline(); size_t len = strlen(c);
    uint32_t *vec = lalloc(4 * (len / 2 + 2), 1); int n = 0; char *tok = malloc(len + 1);
    for (const char *s = c; *s;) {                           /* quotes group, a backslash before a quote escapes it */
        while (*s == ' ' || *s == '\t') s++;
        if (!*s) break;
        size_t o = 0; int quoted = 0;
        for (; *s && (quoted || (*s != ' ' && *s != '\t')); s++) {
            if (*s == '\\' && s[1] == '"') { tok[o++] = '"'; s++; }
            else if (*s == '"') quoted = !quoted;
            else tok[o++] = *s;
        }
        uint16_t *w = lalloc(2 * (o + 1), 1);
        loader_utf8_to_wide((const uint8_t *)tok, (int)o, w, (int)o);
        vec[n++] = G(w);
    }
    free(tok);
    g_argc = lalloc(4, 1); *g_argc = (uint32_t)n;
    g_wargv = lalloc(4, 1); *g_wargv = G(vec);
    g_wenv = lalloc(8, 1); *g_wenv = G(g_wenv + 1);
    g_zero = lalloc(4, 1);
}
SFN(c_p_argc) { (void)a; build_args(); return G(g_argc); }
SFN(c_p_wargv) { (void)a; build_args(); return G(g_wargv); }
SFN(c_p_wenviron) { (void)a; build_args(); return G(g_wenv); }
SFN(c_p_zero_int) { (void)a; build_args(); return G(g_zero); }
SFN(c__exit) { _exit((int)a[0]); }
SFN(c_minus1) { (void)a; return 0xffffffffu; }

/* ---- the older C runtime, msvcrt.dll, that MinGW-built plugins link to ------------------------------------------
 * Its functions carry the same names as the newer runtime's and share the table below. These are the ones only
 * the older one has: plain printf-family functions (the newer one routes them through __stdio_common_*), a table of
 * the three standard streams, and setjmp/longjmp. */
SFN(c_fprintf) { FILE *f = host_file(a[0]); size_t n; char *s = format_guest(P(a[1]), G(a + 2), 0, &n); if (f) fwrite(s, 1, n, f); free(s); return (uint32_t)n; }
SFN(c_printf) { size_t n; char *s = format_guest(P(a[0]), G(a + 1), 0, &n); fwrite(s, 1, n, stderr); free(s); return (uint32_t)n; }
SFN(c_old_vfprintf) { FILE *f = host_file(a[0]); size_t n; char *s = format_guest(P(a[1]), a[2], 0, &n); if (f) fwrite(s, 1, n, f); free(s); return (uint32_t)n; }
SFN(c_old_vsnprintf)                       /* _vsnprintf: -1 when it does not fit, and then no terminating zero */
{
    size_t n; char *s = format_guest(P(a[2]), a[3], 0, &n); uint32_t r = (uint32_t)n;
    if (a[0]) { size_t copy = n < a[1] ? n : a[1]; memcpy(P(a[0]), s, copy); if (n < a[1]) ((char *)P(a[0]))[n] = 0; else r = (uint32_t)-1; }
    free(s);
    return r;
}
SFN(c_fseek) { FILE *f = host_file(a[0]); return f ? (uint32_t)fseek(f, (long)(int32_t)a[1], (int)a[2]) : (uint32_t)-1; }
SFN(c_ftell) { FILE *f = host_file(a[0]); return f ? (uint32_t)ftell(f) : (uint32_t)-1; }
SFN(c_ldexp) { return_double(ldexp(dbl(a), (int)a[2])); return 0; }
SFN(c_log10) { return_double(log10(dbl(a))); return 0; }
SFN(c_wcscpy) { const uint16_t *src = P(a[1]); memcpy(P(a[0]), src, 2 * (wlen(src) + 1)); return a[0]; }
SFN(c_wcsspn)
{
    const uint16_t *str = P(a[0]), *set = P(a[1]); uint32_t n = 0;
    for (; str[n]; n++) { const uint16_t *c = set; while (*c && *c != str[n]) c++; if (!*c) break; }
    return n;
}
SFN(c_wcstol) { char *s = narrow_dup(P(a[0])), *e; long long v = strtoll(s, &e, (int)a[2]); wend_out(a[1], a[0], s, e); free(s); return (uint32_t)(v > INT32_MAX ? INT32_MAX : v < INT32_MIN ? INT32_MIN : (int32_t)v); }
static pthread_mutex_t crt_locks[64]; static pthread_once_t crt_locks_once = PTHREAD_ONCE_INIT;
static void crt_locks_init(void)
{
    pthread_mutexattr_t at; pthread_mutexattr_init(&at); pthread_mutexattr_settype(&at, PTHREAD_MUTEX_RECURSIVE);
    for (int i = 0; i < 64; i++) pthread_mutex_init(&crt_locks[i], &at);
}
SFN(c_lock) { pthread_once(&crt_locks_once, crt_locks_init); pthread_mutex_lock(&crt_locks[a[0] & 63]); return 0; }
SFN(c_unlock) { pthread_once(&crt_locks_once, crt_locks_init); pthread_mutex_unlock(&crt_locks[a[0] & 63]); return 0; }
SFN(c_amsg_exit) { LOG("a plugin's C runtime start-up failed (message %u)", a[0]); uint32_t code = 255; return k_ExitProcess(&code); }
uint64_t k_ExitThread(uint32_t *a);
SFN(c_endthreadex) { uint32_t code = a[0]; return k_ExitThread(&code); }

/* Things a plugin imports from the runtime that are not functions the loader can stand in for with a call: two
 * variables, and setjmp/longjmp, which have to run as the plugin's own machine code because they save and restore
 * its registers. The buffer holds ebp, ebx, edi, esi, the stack pointer after the return, the return address and
 * the head of the exception handler chain. */
static const char *const crt_symbols[] = { "_iob", "__mb_cur_max", "_setjmp3", "_setjmp", "longjmp",
    /* std::exception of the 2010 runtime, whose members take "this" in ecx: a table pointer, the message, a flag */
    "??0exception@std@@QAE@ABQBD@Z", "??0exception@std@@QAE@ABV01@@Z", "??1exception@std@@UAE@XZ",
    "?what@exception@std@@UBEPBDXZ", "?_type_info_dtor_internal_method@type_info@@QAEXXZ" };
static uint32_t cxx_symbol(const char *name)
{
    static uint32_t at;                     /* one block: table (2 pointers), text, then the routines */
    enum { DEL = 0x20, WHAT = 0x28, CTOR = 0x38, COPY = 0x50, DTOR = 0x68 };
    if (!at) {
        uint8_t *b = lalloc(0x80, 1); uint32_t g = G(b), v;
        v = g + DEL; memcpy(b, &v, 4); v = g + WHAT; memcpy(b + 4, &v, 4);
        strcpy((char *)b + 8, "unknown exception");
        static const uint8_t del[] = { 0x8b,0xc1, 0xc2,0x04,0x00 };                      /* deleting destructor: return this */
        uint8_t what[] = { 0x8b,0x41,0x04, 0x85,0xc0, 0x75,0x05, 0xb8,0,0,0,0, 0xc3 };   /* the message, or the text above */
        uint8_t ctor[] = { 0x8b,0x44,0x24,0x04, 0x8b,0x00, 0x90, 0x89,0x41,0x04, 0xc7,0x41,0x08,0,0,0,0, 0xc7,0x01,0,0,0,0, 0x8b,0xc1, 0xc2,0x04,0x00 };
        uint8_t copy[] = { 0x8b,0x44,0x24,0x04, 0x8b,0x40,0x04, 0x89,0x41,0x04, 0xc7,0x41,0x08,0,0,0,0, 0xc7,0x01,0,0,0,0, 0x8b,0xc1, 0xc2,0x04,0x00 };
        v = g + 8; memcpy(what + 8, &v, 4); memcpy(ctor + 19, &g, 4); memcpy(copy + 19, &g, 4);
        memcpy(b + DEL, del, sizeof del); memcpy(b + WHAT, what, sizeof what);
        memcpy(b + CTOR, ctor, sizeof ctor); memcpy(b + COPY, copy, sizeof copy); b[DTOR] = 0xc3;
        at = g;
    }
    if (!strcmp(name, "??0exception@std@@QAE@ABQBD@Z")) return at + CTOR;
    if (!strcmp(name, "??0exception@std@@QAE@ABV01@@Z")) return at + COPY;
    if (!strcmp(name, "?what@exception@std@@UBEPBDXZ")) return at + WHAT;
    if (!strcmp(name, "??1exception@std@@UAE@XZ") || !strcmp(name, "?_type_info_dtor_internal_method@type_info@@QAEXXZ")) return at + DTOR;
    return 0;
}
int ucrt_symbol_known(const char *name)
{
    for (size_t i = 0; i < sizeof crt_symbols / sizeof crt_symbols[0]; i++) if (!strcmp(name, crt_symbols[i])) return 1;
    return 0;
}
uint32_t ucrt_symbol(const char *name)
{
    static const uint8_t setjmp_code[] = {
        0x8b,0x54,0x24,0x04,            /* mov edx, [esp+4]      the buffer */
        0x89,0x2a, 0x89,0x5a,0x04, 0x89,0x7a,0x08, 0x89,0x72,0x0c,      /* ebp, ebx, edi, esi */
        0x8d,0x4c,0x24,0x04, 0x89,0x4a,0x10,                            /* the stack pointer once this has returned */
        0x8b,0x0c,0x24, 0x89,0x4a,0x14,                                 /* where it returns to */
        0x64,0x8b,0x0d,0,0,0,0, 0x89,0x4a,0x18,                         /* fs:[0] */
        0x31,0xc0, 0xc3 };                                              /* return 0 */
    static const uint8_t longjmp_code[] = {
        0x8b,0x54,0x24,0x04, 0x8b,0x44,0x24,0x08,                       /* the buffer, the value */
        0x85,0xc0, 0x75,0x01, 0x40,                                     /* a value of 0 becomes 1 */
        0x8b,0x4a,0x18, 0x64,0x89,0x0d,0,0,0,0,                         /* fs:[0] */
        0x8b,0x2a, 0x8b,0x5a,0x04, 0x8b,0x7a,0x08, 0x8b,0x72,0x0c,      /* ebp, ebx, edi, esi */
        0x8b,0x62,0x10, 0xff,0x62,0x14 };                               /* the stack pointer, and jump back */
    static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER; static uint32_t iob, mb, sj, lj;
    uint32_t r = 0;
    pthread_mutex_lock(&lock);
    if (!strcmp(name, "_iob")) {
        if (!iob) {                         /* three 32-byte FILE records; the loader keeps its own stream in the first bytes */
            uint8_t *t = lalloc(3 * 32, 1); FILE *std[3] = { stdin, stderr, stderr };
            for (int i = 0; i < 3; i++) memcpy(t + 32 * i, &std[i], sizeof std[i]);
            iob = G(t);
        }
        r = iob;
    } else if (!strcmp(name, "__mb_cur_max")) {
        if (!mb) { uint32_t *v = lalloc(4, 1); *v = 1; mb = G(v); }
        r = mb;
    } else if (!strcmp(name, "_setjmp3") || !strcmp(name, "_setjmp")) {
        if (!sj) { void *c = lalloc(sizeof setjmp_code, 0); memcpy(c, setjmp_code, sizeof setjmp_code); sj = G(c); }
        r = sj;
    } else if (name[0] == '?') {
        r = cxx_symbol(name);
    } else if (!strcmp(name, "longjmp")) {
        if (!lj) { void *c = lalloc(sizeof longjmp_code, 0); memcpy(c, longjmp_code, sizeof longjmp_code); lj = G(c); }
        r = lj;
    }
    pthread_mutex_unlock(&lock);
    return r;
}

/* The 2010 runtime (msvcr100.dll, msvcp100.dll), for plugins built with Visual C++ 2010. Written from the public
 * documentation of each function; what it shares with the other runtimes is in the table already. */
SFN(c_strcpy_s) { char *d = P(a[0]); const char *s = P(a[2]); size_t n = a[2] ? strlen(s) : 0; if (!a[0] || !a[1]) return 22; if (!a[2] || n >= a[1]) { *d = 0; return a[2] ? 34 : 22; } memcpy(d, s, n + 1); return 0; }
SFN(c_strcat_s) { char *d = P(a[0]); const char *s = P(a[2]); if (!a[0] || !a[1]) return 22; size_t have = strnlen(d, a[1]), n = a[2] ? strlen(s) : 0; if (!a[2] || have + n >= a[1]) { *d = 0; return a[2] ? 34 : 22; } memcpy(d + have, s, n + 1); return 0; }
SFN(c_vsprintf_s)                           /* (buffer, size, format, arguments) */
{
    size_t n; char *s = format_guest(P(a[2]), a[3], 0, &n); uint32_t r = (uint32_t)n;
    if (!a[0] || !a[1]) r = (uint32_t)-1; else if (n < a[1]) memcpy(P(a[0]), s, n), ((char *)P(a[0]))[n] = 0; else { *(char *)P(a[0]) = 0; r = (uint32_t)-1; }
    free(s);
    return r;
}
SFN(c_old_sscanf) { return (uint32_t)scan_guest(P(a[0]), P(a[1]), G(a + 2)); }
SFN(c_first_arg) { return a[0]; }           /* _onexit, __dllonexit: taken note of; a plugin is never unloaded before the game ends */
SFN(c_cxx_fatal) { LOG("a plugin's C++ runtime gave up (an exception nobody catches, or a pure virtual call), called from 0x%x", a[-1]); _exit(3); }
SFN(c_length_error) { LOG("a plugin's C++ runtime gave up: %s, called from 0x%x", a[0] ? (char *)P(a[0]) : "length error", a[-1]); _exit(3); }
#define C "ucrt"
const struct import_def ucrt_defs[] = {
    {C,"_malloc_crt",-1,c_malloc}, {C,"??2@YAPAXI@Z",-1,c_malloc}, {C,"??3@YAXPAX@Z",-1,c_free}, {C,"_encoded_null",-1,c_zero},
    {C,"_crt_debugger_hook",-1,c_zero}, {C,"__clean_type_info_names_internal",-1,c_zero}, {C,"__CppXcptFilter",-1,c_zero},
    {C,"_except_handler4_common",-1,c_one}, {C,"_onexit",-1,c_first_arg}, {C,"__dllonexit",-1,c_first_arg},
    {C,"strcpy_s",-1,c_strcpy_s}, {C,"strcat_s",-1,c_strcat_s}, {C,"vsprintf_s",-1,c_vsprintf_s}, {C,"sscanf",-1,c_old_sscanf},
    {C,"?terminate@@YAXXZ",-1,c_cxx_fatal}, {C,"_purecall",-1,c_cxx_fatal}, {C,"_CxxThrowException",2,c_cxx_fatal},
    {C,"?_Xlength_error@std@@YAXPBD@Z",-1,c_length_error},
    {C,"malloc",-1,c_malloc}, {C,"free",-1,c_free}, {C,"realloc",-1,c_realloc}, {C,"_msize",-1,c_msize},
    {C,"_aligned_malloc",-1,c_aligned_malloc}, {C,"_aligned_free",-1,c_aligned_free},
    {C,"memchr",-1,c_memchr}, {C,"memcmp",-1,c_memcmp}, {C,"memcpy",-1,c_memcpy}, {C,"memmove",-1,c_memmove}, {C,"memset",-1,c_memset},
    {C,"strchr",-1,c_strchr}, {C,"strstr",-1,c_strstr}, {C,"strcmp",-1,c_strcmp}, {C,"strncmp",-1,c_strncmp},
    {C,"_stricmp",-1,c_stricmp}, {C,"_strnicmp",-1,c_strnicmp}, {C,"strcpy",-1,c_strcpy}, {C,"strncpy",-1,c_strncpy},
    {C,"strlen",-1,c_strlen}, {C,"strnlen",-1,c_strnlen}, {C,"_strdup",-1,c_strdup}, {C,"strtok_s",-1,c_strtok_s},
    {C,"wcslen",-1,c_wcslen}, {C,"wcsnlen",-1,c_wcsnlen}, {C,"wcscmp",-1,c_wcscmp}, {C,"_wcsicmp",-1,c_wcsicmp},
    {C,"_wcsnicmp",-1,c_wcsnicmp}, {C,"wcsncpy",-1,c_wcsncpy}, {C,"wcsrchr",-1,c_wcsrchr},
    {C,"isalnum",-1,c_isalnum}, {C,"isalpha",-1,c_isalpha}, {C,"isdigit",-1,c_isdigit}, {C,"islower",-1,c_islower},
    {C,"isspace",-1,c_isspace}, {C,"isxdigit",-1,c_isxdigit}, {C,"tolower",-1,c_tolower}, {C,"toupper",-1,c_toupper}, {C,"towlower",-1,c_towlower},
    {C,"strtod",-1,c_strtod}, {C,"_strtod_l",-1,c_strtod}, {C,"strtof",-1,c_strtof}, {C,"atof",-1,c_atof},
    {C,"strtol",-1,c_strtol}, {C,"strtoul",-1,c_strtoul}, {C,"strtoll",-1,c_strtoll}, {C,"_strtoi64",-1,c_strtoll},
    {C,"strtoull",-1,c_strtoull}, {C,"_strtoui64",-1,c_strtoull}, {C,"atoi",-1,c_atoi}, {C,"atol",-1,c_atoi}, {C,"atoll",-1,c_atoll},
    {C,"wcstoul",-1,c_wcstoul}, {C,"wcstoull",-1,c_wcstoull}, {C,"_wtoi",-1,c_wtoi}, {C,"_wtoi64",-1,c_wtoi64},
    {C,"mbrtowc",-1,c_mbrtowc}, {C,"_mbtowc_l",-1,c_mbtowc_l}, {C,"mbrlen",-1,c_mbrlen}, {C,"mbsrtowcs",-1,c_mbsrtowcs},
    {C,"wcrtomb",-1,c_wcrtomb}, {C,"wcrtomb_s",-1,c_wcrtomb_s},
    {C,"acos",-1,c_acos}, {C,"asin",-1,c_asin}, {C,"atan",-1,c_atan}, {C,"atan2",-1,c_atan2}, {C,"ceil",-1,c_ceil}, {C,"floor",-1,c_floor},
    {C,"fmax",-1,c_fmax}, {C,"fmin",-1,c_fmin}, {C,"log",-1,c_log}, {C,"log2",-1,c_log2}, {C,"pow",-1,c_pow}, {C,"lrint",-1,c_lrint},
    {C,"_dclass",-1,c_dclass}, {C,"_fdclass",-1,c_fdclass}, {C,"calloc",-1,c_calloc}, {C,"_recalloc",-1,c_recalloc},
    {C,"fmaxf",-1,c_fmaxf}, {C,"fminf",-1,c_fminf}, {C,"exp2f",-1,c_exp2f}, {C,"log2f",-1,c_log2f}, {C,"truncf",-1,c_truncf},
    {C,"fmaf",-1,c_fmaf}, {C,"fma",-1,c_fma}, {C,"modf",-1,c_modf}, {C,"_dsign",-1,c_dsign}, {C,"_fdsign",-1,c_fdsign},
    {C,"_strtof_l",-1,c_strtof_l}, {C,"strcat",-1,c_strcat}, {C,"strpbrk",-1,c_strpbrk}, {C,"bsearch",-1,c_bsearch},
    {C,"ferror",-1,c_ferror}, {C,"feof",-1,c_feof}, {C,"clearerr",-1,c_clearerr},
    {C,"isprint",-1,c_isprint}, {C,"strcspn",-1,c_strcspn}, {C,"strrchr",-1,c_strrchr}, {C,"qsort",-1,c_qsort},
    {"ntdll.dll","_vsnprintf",-1,c_nt_vsnprintf},
    {C,"cos",-1,c_cos}, {C,"sin",-1,c_sin}, {C,"tan",-1,c_tan}, {C,"tanh",-1,c_tanh}, {C,"exp",-1,c_exp}, {C,"sqrt",-1,c_sqrt},
    {C,"_hypot",-1,c_hypot}, {C,"remainderf",-1,c_remainderf}, {C,"lround",-1,c_lround}, {C,"lroundf",-1,c_lroundf},
    {C,"llround",-1,c_llround}, {C,"__setusermatherr",-1,c_zero},
    {C,"fprintf",-1,c_fprintf}, {C,"printf",-1,c_printf}, {C,"vfprintf",-1,c_old_vfprintf}, {C,"_vsnprintf",-1,c_old_vsnprintf}, {C,"fseek",-1,c_fseek}, {C,"ftell",-1,c_ftell},
    {C,"ldexp",-1,c_ldexp}, {C,"log10",-1,c_log10}, {C,"wcscpy",-1,c_wcscpy}, {C,"wcsspn",-1,c_wcsspn}, {C,"wcstol",-1,c_wcstol}, {C,"_lock",-1,c_lock}, {C,"_unlock",-1,c_unlock},
    {C,"_amsg_exit",-1,c_amsg_exit}, {C,"_endthreadex",-1,c_endthreadex}, {C,"_read",-1,c_minus1},
    {C,"__acrt_iob_func",-1,c_iob}, {C,"fopen",-1,c_fopen}, {C,"_wfopen",-1,c_wfopen}, {C,"fclose",-1,c_fclose}, {C,"fflush",-1,c_fflush},
    {C,"fputc",-1,c_fputc}, {C,"fputwc",-1,c_fputwc}, {C,"fputs",-1,c_fputs}, {C,"fread",-1,c_fread}, {C,"fwrite",-1,c_fwrite},
    {C,"getc",-1,c_getc}, {C,"ungetc",-1,c_ungetc}, {C,"setbuf",-1,c_zero}, {C,"_fseeki64",-1,c_fseeki64}, {C,"_ftelli64",-1,c_ftelli64},
    {C,"__stdio_common_vfprintf",-1,c_vfprintf}, {C,"__stdio_common_vfwprintf",-1,c_vfwprintf},
    {C,"__stdio_common_vsprintf",-1,c_vsprintf}, {C,"__stdio_common_vswprintf",-1,c_vswprintf},
    {C,"__stdio_common_vsscanf",-1,c_vsscanf}, {C,"__stdio_common_vfscanf",-1,c_vfscanf},
    {C,"_lock_file",-1,c_zero}, {C,"_unlock_file",-1,c_zero}, {C,"_stat64i32",-1,c_stat64i32},
    {C,"_time64",-1,c_time64}, {C,"_strftime_l",-1,c_strftime_l},
    {C,"___lc_codepage_func",-1,c_zero}, {C,"___mb_cur_max_func",-1,c_one}, {C,"__pctype_func",-1,c_pctype},
    {C,"_configthreadlocale",-1,c_zero}, {C,"_create_locale",-1,c_create_locale}, {C,"_free_locale",-1,c_free_locale},
    {C,"localeconv",-1,c_localeconv}, {C,"setlocale",-1,c_setlocale}, {C,"getenv",-1,c_zero},
    {C,"_errno",-1,c_errno}, {C,"__sys_nerr",-1,c_sys_nerr}, {C,"strerror",-1,c_strerror}, {C,"strerror_s",-1,c_strerror_s},
    {C,"__p___argc",-1,c_p_argc}, {C,"__p___wargv",-1,c_p_wargv}, {C,"__p__wenviron",-1,c_p_wenviron}, {C,"__p__commode",-1,c_p_zero_int}, {C,"__p__fmode",-1,c_p_zero_int},
    {C,"_configure_wide_argv",-1,c_zero}, {C,"_initialize_wide_environment",-1,c_zero}, {C,"_set_app_type",-1,c_zero}, {C,"_set_new_mode",-1,c_zero},
    {C,"_set_invalid_parameter_handler",-1,c_zero}, {C,"_seh_filter_exe",-1,c_zero}, {C,"_crt_atexit",-1,c_zero}, {C,"_cexit",-1,c_zero}, {C,"_exit",-1,c__exit},
    {C,"getchar",-1,c_minus1}, {C,"setvbuf",-1,c_zero}, {C,"_close",-1,c_minus1}, {C,"_get_osfhandle",-1,c_minus1}, {C,"_wopen",-1,c_minus1}, {C,"_fdopen",-1,c_zero},
    {C,"_initterm",-1,c_initterm}, {C,"_initterm_e",-1,c_initterm_e}, {C,"_initialize_onexit_table",-1,c_init_onexit},
    {C,"_register_onexit_function",-1,c_zero}, {C,"_execute_onexit_table",-1,c_zero},
    {C,"_beginthreadex",-1,c_beginthreadex}, {C,"exit",-1,c_exit}, {C,"abort",-1,c_abort}, {C,"_assert",-1,c_assert}, {C,"rand_s",-1,c_rand_s},
};
const int ucrt_def_count = sizeof ucrt_defs / sizeof ucrt_defs[0];
