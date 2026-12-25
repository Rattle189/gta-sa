/* A small part of GDI: memory bitmaps, text and filled paths. Plugins that
 * draw their own windows build a font atlas this way: write glyphs into a
 * 32-bit bitmap, read the pixels back, upload them as a texture. Glyphs come
 * from FreeType, the font file from fontconfig. */
#define _GNU_SOURCE
#include "loader.h"
#include <ft2build.h>
#include FT_FREETYPE_H
#include <fontconfig/fontconfig.h>
#include <math.h>
#include <pthread.h>
#include <stdlib.h>
#include <string.h>

#define SFN(name) static uint64_t name(uint32_t *a)
enum { O_FREE, O_DC, O_BITMAP, O_FONT, O_STOCK };
struct point { float x, y; };
struct gobj {
    int kind;
    /* bitmap */ int w, h, top_down; uint32_t *bits;
    /* font */ FT_Face face; int ascent, descent, weight;
    /* dc */ struct gobj *bitmap, *font; uint32_t text_color; int fill_mode; float px, py;
             struct point *pts; int npts, cap; int *starts, nstarts, in_path;
    /* stock */ uint32_t color;
};
#define NOBJ 256
#define GDI_BASE 0x00770000u
static struct gobj objs[NOBJ];
static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static FT_Library ft;

static struct gobj *obj(uint32_t h, int kind)
{
    uint32_t i = h - GDI_BASE;
    return i < NOBJ && objs[i].kind == kind ? &objs[i] : NULL;
}
static uint32_t new_obj(int kind, struct gobj **out)
{
    for (uint32_t i = 1; i < NOBJ; i++) if (objs[i].kind == O_FREE) {
        memset(&objs[i], 0, sizeof objs[i]); objs[i].kind = kind; *out = &objs[i];
        return GDI_BASE + i;
    }
    *out = NULL;
    return 0;
}
static uint32_t handle_of(struct gobj *o) { return o ? GDI_BASE + (uint32_t)(o - objs) : 0; }

SFN(g_CreateCompatibleDC)
{
    struct gobj *o; (void)a;
    pthread_mutex_lock(&lock);
    uint32_t h = new_obj(O_DC, &o);
    if (o) { o->fill_mode = 1; o->text_color = 0; }
    pthread_mutex_unlock(&lock);
    return h;
}
SFN(g_CreateDIBSection)                        /* (dc, BITMAPINFO*, usage, bits**, section, offset) */
{
    const int32_t *bi = P(a[1]); int w = bi[1], h = bi[2], bpp = *(const uint16_t *)((const uint8_t *)bi + 14);
    if (bpp != 32 || w <= 0 || !h || w > 16384 || abs(h) > 16384) { LOG("CreateDIBSection: %dx%d at %d bits is not supported", w, h, bpp); return 0; }
    struct gobj *o;
    pthread_mutex_lock(&lock);
    uint32_t hnd = new_obj(O_BITMAP, &o);
    if (o) { o->w = w; o->h = abs(h); o->top_down = h < 0; o->bits = lalloc((size_t)w * (size_t)abs(h) * 4, 1); if (a[3]) *(uint32_t *)P(a[3]) = G(o->bits); }
    pthread_mutex_unlock(&lock);
    return hnd;
}
static char *find_font(const char *family, int bold, int italic)
{
    FcPattern *pat = FcPatternCreate(), *match; FcResult res; FcChar8 *file = NULL; char *out = NULL;
    if (family && *family) FcPatternAddString(pat, FC_FAMILY, (const FcChar8 *)family);
    FcPatternAddString(pat, FC_FAMILY, (const FcChar8 *)"sans-serif");
    FcPatternAddInteger(pat, FC_WEIGHT, bold ? FC_WEIGHT_BOLD : FC_WEIGHT_REGULAR);
    FcPatternAddInteger(pat, FC_SLANT, italic ? FC_SLANT_ITALIC : FC_SLANT_ROMAN);
    FcPatternAddBool(pat, FC_SCALABLE, FcTrue);
    FcConfigSubstitute(NULL, pat, FcMatchPattern); FcDefaultSubstitute(pat);
    if ((match = FcFontMatch(NULL, pat, &res))) {
        if (FcPatternGetString(match, FC_FILE, 0, &file) == FcResultMatch) out = strdup((const char *)file);
        FcPatternDestroy(match);
    }
    FcPatternDestroy(pat);
    return out;
}
SFN(g_CreateFontW)                             /* (height, width, esc, orient, weight, italic, underline, strike, charset, ..., face) */
{
    char family[64] = ""; int height = (int)a[0];
    if (a[13]) { const uint16_t *w = P(a[13]); size_t i = 0; for (; w[i] && i < 63; i++) family[i] = w[i] < 0x80 ? (char)w[i] : '?'; family[i] = 0; }
    pthread_mutex_lock(&lock);
    if (!ft && FT_Init_FreeType(&ft)) { pthread_mutex_unlock(&lock); return 0; }
    char *file = find_font(family, a[4] >= 600, a[5] != 0); struct gobj *o = NULL; uint32_t h = 0; FT_Face face;
    if (file && !FT_New_Face(ft, file, 0, &face)) {
        int em = height < 0 ? -height : height ? height : 16;
        if (height > 0 && face->units_per_EM)             /* positive: the whole cell (ascent + descent) is that tall */
            em = (int)lround((double)height * face->units_per_EM / (face->ascender - face->descender));
        if (em < 1) em = 1;
        FT_Set_Pixel_Sizes(face, 0, (FT_UInt)em);
        h = new_obj(O_FONT, &o);
        if (o) {
            o->face = face; o->weight = (int)a[4];
            o->ascent = (int)((face->size->metrics.ascender + 63) >> 6); o->descent = (int)((-face->size->metrics.descender + 63) >> 6);
            static int told; if (!told++) LOG("plugin text uses the font %s (asked for \"%s\")", file, family);
        } else FT_Done_Face(face);
    } else LOG("CreateFontW: no font file found for \"%s\"", family);
    free(file);
    pthread_mutex_unlock(&lock);
    return h;
}
SFN(g_SelectObject)
{
    struct gobj *dc = obj(a[0], O_DC), *o; uint32_t prev = 0;
    if (!dc) return 0;
    if ((o = obj(a[1], O_BITMAP))) { prev = dc->bitmap ? handle_of(dc->bitmap) : GDI_BASE; dc->bitmap = o; }
    else if ((o = obj(a[1], O_FONT))) { prev = dc->font ? handle_of(dc->font) : GDI_BASE; dc->font = o; }
    else prev = GDI_BASE;                                   /* brushes, pens and the placeholder for "nothing selected" */
    return prev;
}
SFN(g_DeleteObject)
{
    struct gobj *o;
    pthread_mutex_lock(&lock);
    if ((o = obj(a[0], O_BITMAP))) { lfree(o->bits); o->kind = O_FREE; }
    else if ((o = obj(a[0], O_FONT))) { FT_Done_Face(o->face); o->kind = O_FREE; }
    for (int i = 0; i < NOBJ; i++) if (objs[i].kind == O_DC) { if (objs[i].bitmap == o) objs[i].bitmap = NULL; if (objs[i].font == o) objs[i].font = NULL; }
    pthread_mutex_unlock(&lock);
    return 1;
}
SFN(g_DeleteDC) { struct gobj *dc = obj(a[0], O_DC); if (dc) { free(dc->pts); free(dc->starts); dc->kind = O_FREE; } return 1; }
SFN(g_SetTextColor) { struct gobj *dc = obj(a[0], O_DC); if (!dc) return 0xffffffffu; uint32_t prev = dc->text_color; dc->text_color = a[1]; return prev; }
SFN(g_SetBkMode) { (void)a; return 2; }       /* text is always drawn without a background box */
SFN(g_SetPolyFillMode) { struct gobj *dc = obj(a[0], O_DC); if (!dc) return 0; int prev = dc->fill_mode; dc->fill_mode = (int)a[1]; return (uint32_t)prev; }
SFN(g_one) { (void)a; return 1; }
SFN(g_GetStockObject) { return GDI_BASE; }

static uint32_t *pixel(struct gobj *b, int x, int y)
{
    if (x < 0 || y < 0 || x >= b->w || y >= b->h) return NULL;
    return &b->bits[(size_t)(b->top_down ? y : b->h - 1 - y) * (size_t)b->w + (size_t)x];
}
static int advance_of(struct gobj *f, uint32_t ch)
{
    if (FT_Load_Char(f->face, ch, FT_LOAD_DEFAULT)) return 0;
    return (int)((f->face->glyph->advance.x + 32) >> 6);
}
SFN(g_GetTextMetricsW)
{
    struct gobj *dc = obj(a[0], O_DC); struct gobj *f = dc ? dc->font : NULL;
    if (!f) return 0;
    int32_t *t = P(a[1]); memset(t, 0, 60);
    pthread_mutex_lock(&lock);
    t[0] = f->ascent + f->descent; t[1] = f->ascent; t[2] = f->descent;
    t[3] = t[0] - (int32_t)f->face->size->metrics.y_ppem; if (t[3] < 0) t[3] = 0;
    t[5] = advance_of(f, 'x'); t[6] = (int32_t)(f->face->size->metrics.max_advance >> 6); t[7] = f->weight ? f->weight : 400;
    pthread_mutex_unlock(&lock);
    ((uint16_t *)t)[22] = 0x20; ((uint16_t *)t)[23] = 0xffff; ((uint16_t *)t)[24] = '?'; ((uint16_t *)t)[25] = ' ';
    ((uint8_t *)t)[55] = 0x06;                              /* a scalable TrueType font */
    return 1;
}
SFN(g_GetTextExtentPoint32W)
{
    struct gobj *dc = obj(a[0], O_DC); struct gobj *f = dc ? dc->font : NULL;
    if (!f) return 0;
    const uint16_t *s = P(a[1]); int w = 0;
    pthread_mutex_lock(&lock);
    for (uint32_t i = 0; i < a[2]; i++) w += advance_of(f, s[i]);
    pthread_mutex_unlock(&lock);
    int32_t *size = P(a[3]); size[0] = w; size[1] = f->ascent + f->descent;
    return 1;
}
SFN(g_GetGlyphIndicesW)
{
    struct gobj *dc = obj(a[0], O_DC); struct gobj *f = dc ? dc->font : NULL;
    if (!f) return 0xffffffffu;
    const uint16_t *s = P(a[1]); uint16_t *out = P(a[3]);
    pthread_mutex_lock(&lock);
    for (uint32_t i = 0; i < a[2]; i++) { FT_UInt g = FT_Get_Char_Index(f->face, s[i]); out[i] = g ? (uint16_t)g : (a[4] & 1) ? 0xffff : 0; }
    pthread_mutex_unlock(&lock);
    return a[2];
}
SFN(g_TextOutW)                                /* (dc, x, y, text, count): anti-aliased, colour scaled by coverage like GDI does */
{
    struct gobj *dc = obj(a[0], O_DC); struct gobj *f = dc ? dc->font : NULL, *b = dc ? dc->bitmap : NULL;
    if (!f || !b) return 0;
    const uint16_t *s = P(a[3]); int pen = (int)a[1], base = (int)a[2] + f->ascent;
    uint32_t cr = dc->text_color & 0xff, cg = dc->text_color >> 8 & 0xff, cb = dc->text_color >> 16 & 0xff;
    pthread_mutex_lock(&lock);
    for (uint32_t i = 0; i < a[4]; i++) {
        if (FT_Load_Char(f->face, s[i], FT_LOAD_RENDER)) continue;
        FT_GlyphSlot g = f->face->glyph;
        for (unsigned y = 0; y < g->bitmap.rows; y++) for (unsigned x = 0; x < g->bitmap.width; x++) {
            uint32_t cov = g->bitmap.pixel_mode == FT_PIXEL_MODE_GRAY ? g->bitmap.buffer[y * (unsigned)g->bitmap.pitch + x] : 0;
            uint32_t *p = cov ? pixel(b, pen + g->bitmap_left + (int)x, base - g->bitmap_top + (int)y) : NULL;
            if (!p) continue;
            uint32_t dr = *p >> 16 & 0xff, dg = *p >> 8 & 0xff, db = *p & 0xff;
            dr += (cr - dr) * cov / 255 * (cr >= dr) - (dr - cr) * cov / 255 * (cr < dr);
            dg += (cg - dg) * cov / 255 * (cg >= dg) - (dg - cg) * cov / 255 * (cg < dg);
            db += (cb - db) * cov / 255 * (cb >= db) - (db - cb) * cov / 255 * (cb < db);
            *p = (*p & 0xff000000u) | dr << 16 | dg << 8 | db;
        }
        pen += (int)((g->advance.x + 32) >> 6);
    }
    pthread_mutex_unlock(&lock);
    return 1;
}

/* ---- paths: outlines collected between BeginPath and EndPath, then filled ---- */
static void add_point(struct gobj *dc, float x, float y, int start)
{
    if (dc->npts == dc->cap) { dc->cap = dc->cap ? dc->cap * 2 : 64; dc->pts = realloc(dc->pts, sizeof *dc->pts * (size_t)dc->cap); dc->starts = realloc(dc->starts, sizeof *dc->starts * (size_t)dc->cap); }
    if (start) dc->starts[dc->nstarts++] = dc->npts;
    dc->pts[dc->npts++] = (struct point){ x, y };
    dc->px = x; dc->py = y;
}
SFN(g_BeginPath) { struct gobj *dc = obj(a[0], O_DC); if (!dc) return 0; dc->npts = dc->nstarts = 0; dc->in_path = 1; return 1; }
SFN(g_EndPath) { struct gobj *dc = obj(a[0], O_DC); if (!dc) return 0; dc->in_path = 0; return 1; }
SFN(g_MoveToEx)
{
    struct gobj *dc = obj(a[0], O_DC); if (!dc) return 0;
    if (a[3]) { int32_t *p = P(a[3]); p[0] = (int32_t)dc->px; p[1] = (int32_t)dc->py; }
    if (dc->in_path) add_point(dc, (float)(int32_t)a[1], (float)(int32_t)a[2], 1); else { dc->px = (float)(int32_t)a[1]; dc->py = (float)(int32_t)a[2]; }
    return 1;
}
SFN(g_LineTo) { struct gobj *dc = obj(a[0], O_DC); if (!dc) return 0; if (dc->in_path) { if (!dc->nstarts) add_point(dc, dc->px, dc->py, 1); add_point(dc, (float)(int32_t)a[1], (float)(int32_t)a[2], 0); } return 1; }
SFN(g_PolyBezierTo)
{
    struct gobj *dc = obj(a[0], O_DC); if (!dc || !dc->in_path) return dc != NULL;
    const int32_t *p = P(a[1]);
    if (!dc->nstarts) add_point(dc, dc->px, dc->py, 1);
    for (uint32_t i = 0; i + 2 < a[2]; i += 3) {
        float x0 = dc->px, y0 = dc->py;
        for (int s = 1; s <= 16; s++) {
            float t = (float)s / 16, u = 1 - t;
            add_point(dc, u * u * u * x0 + 3 * u * u * t * (float)p[2 * i] + 3 * u * t * t * (float)p[2 * i + 2] + t * t * t * (float)p[2 * i + 4],
                          u * u * u * y0 + 3 * u * u * t * (float)p[2 * i + 1] + 3 * u * t * t * (float)p[2 * i + 3] + t * t * t * (float)p[2 * i + 5], 0);
        }
    }
    return 1;
}
SFN(g_CloseFigure)
{
    struct gobj *dc = obj(a[0], O_DC); if (!dc || !dc->nstarts) return dc != NULL;
    struct point first = dc->pts[dc->starts[dc->nstarts - 1]];
    dc->px = first.x; dc->py = first.y;
    return 1;
}
static int cmp_cross(const void *x, const void *y) { float d = ((const float *)x)[0] - ((const float *)y)[0]; return d < 0 ? -1 : d > 0; }
SFN(g_FillPath)                                /* white, one sample per pixel centre, each figure closed */
{
    struct gobj *dc = obj(a[0], O_DC); struct gobj *b = dc ? dc->bitmap : NULL;
    if (!dc || !b) return 0;
    float (*cross)[2] = malloc(sizeof *cross * (size_t)(dc->npts + 1));
    for (int y = 0; y < b->h; y++) {
        float sy = (float)y + 0.5f; int n = 0;
        for (int f = 0; f < dc->nstarts; f++) {
            int s = dc->starts[f], e = f + 1 < dc->nstarts ? dc->starts[f + 1] : dc->npts;
            for (int i = s; i < e; i++) {
                struct point p = dc->pts[i], q = dc->pts[i + 1 < e ? i + 1 : s];
                if ((p.y <= sy) == (q.y <= sy)) continue;
                cross[n][0] = p.x + (sy - p.y) * (q.x - p.x) / (q.y - p.y); cross[n][1] = q.y > p.y ? 1 : -1; n++;
            }
        }
        qsort(cross, (size_t)n, sizeof *cross, cmp_cross);
        int wind = 0;
        for (int i = 0; i + 1 < n; i++) {
            wind += dc->fill_mode == 2 ? (int)cross[i][1] : 1;
            if (dc->fill_mode == 2 ? wind == 0 : !(wind & 1)) continue;
            int x0 = (int)ceilf(cross[i][0] - 0.5f), x1 = (int)ceilf(cross[i + 1][0] - 0.5f);
            for (int x = x0 < 0 ? 0 : x0; x < x1 && x < b->w; x++) *pixel(b, x, y) |= 0x00ffffffu;
        }
    }
    free(cross);
    dc->npts = dc->nstarts = 0;
    return 1;
}

#define D "GDI32.dll"
const struct import_def gdi_defs[] = {
    {D,"CreateCompatibleDC",1,g_CreateCompatibleDC}, {D,"CreateDIBSection",6,g_CreateDIBSection}, {D,"CreateFontW",14,g_CreateFontW},
    {D,"SelectObject",2,g_SelectObject}, {D,"DeleteObject",1,g_DeleteObject}, {D,"DeleteDC",1,g_DeleteDC}, {D,"GetStockObject",1,g_GetStockObject},
    {D,"SetTextColor",2,g_SetTextColor}, {D,"SetBkMode",2,g_SetBkMode}, {D,"SetPolyFillMode",2,g_SetPolyFillMode}, {D,"GdiFlush",0,g_one},
    {D,"GetTextMetricsW",2,g_GetTextMetricsW}, {D,"GetTextExtentPoint32W",4,g_GetTextExtentPoint32W}, {D,"GetGlyphIndicesW",5,g_GetGlyphIndicesW},
    {D,"TextOutW",5,g_TextOutW}, {D,"BeginPath",1,g_BeginPath}, {D,"EndPath",1,g_EndPath}, {D,"MoveToEx",4,g_MoveToEx}, {D,"LineTo",3,g_LineTo},
    {D,"PolyBezierTo",3,g_PolyBezierTo}, {D,"CloseFigure",1,g_CloseFigure}, {D,"FillPath",1,g_FillPath},
};
const int gdi_def_count = sizeof gdi_defs / sizeof gdi_defs[0];
