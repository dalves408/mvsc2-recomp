/* gdi.c - the part of Windows GDI the game's menus and room draw with (port_gdi.h): memory DCs, shapes, pens, clip
 * regions, bitmaps, and text from the system's TrueType fonts. mvc2_ui.c and the files that use it build unchanged.
 *
 * Shapes are filled by scan lines, 4 to 8 to a pixel row with exact cover along each, so everything is anti-aliased.
 * A pen's line is the union of its segments and round joints. Text: glyf outlines (no hinting), scaled so a line is as
 * wide as the Windows fonts the menus were laid out with. */
#include <windows.h>
#include <math.h>
#include <pthread.h>
#include <dirent.h>
#include "port_gdi.h"

enum { O_PEN = 1, O_BRUSH, O_FONT, O_BITMAP, O_RGN, O_ICON };
typedef struct { int kind, stock; } Obj;
typedef struct { Obj o; int style, w; COLORREF c; } Pen;
typedef struct { Obj o; int null; COLORREF c; } Brush;
typedef struct { Obj o; int px, bold, italic, heavy; } Font;
typedef struct { Obj o; int w, h, flip, own; uint32_t *bits; } Bitmap;     /* flip: the bottom row first in memory */
typedef struct { float x, y; } Pt;
typedef struct { Obj o; int box, mode, n; RECT r; Pt *p; } Rgn;            /* box: r is all of it */
typedef struct { Obj o; int w, h; uint32_t *px; } Icon;
typedef struct { int refs; uint8_t a[]; } Mask;                            /* clip cover, the bitmap's size */
typedef struct {
    Pen *pen; Brush *brush; Font *font;
    COLORREF text, back; int bk, extra, poly;
    RECT clip; Mask *mask;
    int x, y;
} State;
typedef struct { Pt *p; int n, cap; int *end; int c, ccap; } Shape;        /* closed contours */
typedef struct port_dc { Bitmap *bm; State s, saved[16]; int nsaved, in_path; Shape path; } DC;

static Pen   s_pens[3]   = { { { O_PEN, 1 }, PS_SOLID, 1, 0xFFFFFF }, { { O_PEN, 1 }, PS_SOLID, 1, 0 }, { { O_PEN, 1 }, PS_NULL, 0, 0 } };
static Brush s_brush[6]  = { { { O_BRUSH, 1 }, 0, 0xFFFFFF }, { { O_BRUSH, 1 }, 0, 0xC0C0C0 }, { { O_BRUSH, 1 }, 0, 0x808080 }, { { O_BRUSH, 1 }, 0, 0x404040 }, { { O_BRUSH, 1 }, 0, 0 }, { { O_BRUSH, 1 }, 1, 0 } };
static Font  s_sysfont   = { { O_FONT, 1 }, 14, 0, 0, 0 };
static uint32_t s_onepx;
static Bitmap s_nobm     = { { O_BITMAP, 1 }, 1, 1, 0, 0, &s_onepx };

static inline uint32_t *row(const Bitmap *b, int y) { return b->bits + (size_t)(b->flip ? b->h - 1 - y : y) * (size_t)b->w; }
static inline uint32_t bgr(COLORREF c) { return (c & 0xFF) << 16 | (c & 0xFF00) | (c >> 16 & 0xFF); }
static inline uint32_t mix(uint32_t d, uint32_t s, uint32_t a)             /* a 0-256; the alpha byte becomes 0 */
{
    uint32_t rb = d & 0xFF00FF, g = d & 0xFF00;
    rb += (((s & 0xFF00FF) - rb) * a) >> 8;
    g  += (((s & 0xFF00) - g) * a) >> 8;
    return (rb & 0xFF00FF) | (g & 0xFF00);
}

/* ---- DCs, objects ---- */
static void mask_drop(Mask *m) { if (m && --m->refs == 0) free(m); }
static void clip_reset(DC *d)
{
    d->s.clip.left = d->s.clip.top = 0; d->s.clip.right = d->bm->w; d->s.clip.bottom = d->bm->h;
    mask_drop(d->s.mask); d->s.mask = NULL;
}
HDC CreateCompatibleDC(HDC like)
{
    DC *d = (DC *)calloc(1, sizeof *d);
    (void)like;
    if (!d) return NULL;
    d->bm = &s_nobm; d->s.pen = &s_pens[1]; d->s.brush = &s_brush[0]; d->s.font = &s_sysfont;
    d->s.back = 0xFFFFFF; d->s.bk = OPAQUE; d->s.poly = ALTERNATE;
    clip_reset(d);
    return (HDC)d;
}
BOOL DeleteDC(HDC h)
{
    DC *d = (DC *)h;
    if (!d) return FALSE;
    while (d->nsaved) mask_drop(d->saved[--d->nsaved].mask);
    mask_drop(d->s.mask);
    free(d->path.p); free(d->path.end); free(d);
    return TRUE;
}
int SaveDC(HDC h)
{
    DC *d = (DC *)h;
    if (!d || d->nsaved >= 16) return 0;
    d->saved[d->nsaved] = d->s;
    if (d->s.mask) d->s.mask->refs++;
    return ++d->nsaved;
}
BOOL RestoreDC(HDC h, int level)
{
    DC *d = (DC *)h;
    if (!d) return FALSE;
    if (level < 0) level = d->nsaved + 1 + level;
    if (level < 1 || level > d->nsaved) return FALSE;
    while (d->nsaved > level) mask_drop(d->saved[--d->nsaved].mask);
    mask_drop(d->s.mask);
    d->s = d->saved[--d->nsaved];
    return TRUE;
}
HGDIOBJ SelectObject(HDC h, HGDIOBJ ob)
{
    DC *d = (DC *)h; Obj *o = (Obj *)ob; void *old = NULL;
    if (!d || !o) return NULL;
    switch (o->kind) {
    case O_PEN:    old = d->s.pen;   d->s.pen = (Pen *)o; break;
    case O_BRUSH:  old = d->s.brush; d->s.brush = (Brush *)o; break;
    case O_FONT:   old = d->s.font;  d->s.font = (Font *)o; break;
    case O_BITMAP: old = d->bm;      d->bm = (Bitmap *)o; clip_reset(d); break;
    case O_RGN:    SelectClipRgn(h, ob); old = (void *)(uintptr_t)SIMPLEREGION; break;
    }
    return old;
}
HGDIOBJ GetStockObject(int i)
{
    if (i >= WHITE_BRUSH && i <= NULL_BRUSH) return &s_brush[i];
    if (i >= WHITE_PEN && i <= NULL_PEN) return &s_pens[i - WHITE_PEN];
    return &s_sysfont;
}
BOOL DeleteObject(HGDIOBJ ob)
{
    Obj *o = (Obj *)ob;
    if (!o) return FALSE;
    if (o->stock) return TRUE;
    if (o->kind == O_BITMAP && ((Bitmap *)o)->own) free(((Bitmap *)o)->bits);
    if (o->kind == O_RGN) free(((Rgn *)o)->p);
    if (o->kind == O_ICON) return FALSE;
    free(o);
    return TRUE;
}
int GetObjectA(HGDIOBJ ob, int n, void *out)
{
    Obj *o = (Obj *)ob;
    if (o && o->kind == O_BITMAP && n >= (int)sizeof(BITMAP)) {
        BITMAP *b = (BITMAP *)out; Bitmap *m = (Bitmap *)o;
        memset(b, 0, sizeof *b);
        b->bmWidth = m->w; b->bmHeight = m->h; b->bmWidthBytes = m->w * 4; b->bmPlanes = 1; b->bmBitsPixel = 32; b->bmBits = m->bits;
        return (int)sizeof *b;
    }
    return 0;
}
static Bitmap *bitmap(int w, int h, int flip)
{
    Bitmap *b;
    if (w <= 0 || h <= 0 || (int64_t)w * h > (1 << 27) || !(b = (Bitmap *)calloc(1, sizeof *b))) return NULL;
    b->o.kind = O_BITMAP; b->w = w; b->h = h; b->flip = flip; b->own = 1;
    if (!(b->bits = (uint32_t *)calloc((size_t)w * h, 4))) { free(b); return NULL; }
    return b;
}
HBITMAP CreateDIBSection(HDC dc, const BITMAPINFO *bi, UINT use, void **bits, HANDLE sec, DWORD off)
{
    Bitmap *b = bi->bmiHeader.biBitCount == 32 ? bitmap(bi->bmiHeader.biWidth, abs(bi->bmiHeader.biHeight), bi->bmiHeader.biHeight > 0) : NULL;
    (void)dc; (void)use; (void)sec; (void)off;
    if (bits) *bits = b ? b->bits : NULL;
    return (HBITMAP)b;
}
HBITMAP CreateCompatibleBitmap(HDC dc, int w, int h) { (void)dc; return (HBITMAP)bitmap(w, h, 0); }
HBRUSH CreateSolidBrush(COLORREF c) { Brush *b = (Brush *)calloc(1, sizeof *b); if (b) { b->o.kind = O_BRUSH; b->c = c; } return b; }
HPEN CreatePen(int style, int w, COLORREF c) { Pen *p = (Pen *)calloc(1, sizeof *p); if (p) { p->o.kind = O_PEN; p->style = style & 15; p->w = w; p->c = c; } return p; }
HPEN ExtCreatePen(DWORD style, DWORD w, const LOGBRUSH *b, DWORD n, const DWORD *s) { (void)n; (void)s; return CreatePen((int)(style & 15), (int)w, b->lbColor); }
BOOL GdiFlush(void) { return TRUE; }
HICON port_icon(int w, int h, const uint32_t *px)
{
    Icon *i = (Icon *)calloc(1, sizeof *i);
    if (i) { i->o.kind = O_ICON; i->w = w; i->h = h; i->px = (uint32_t *)px; }
    return (HICON)i;
}
const uint32_t *port_dc_bits(HDC h, int *w, int *hh, int *pitch)
{
    DC *d = (DC *)h;
    *w = d->bm->w; *hh = d->bm->h; *pitch = d->bm->flip ? -d->bm->w : d->bm->w;
    return row(d->bm, 0);
}

/* ---- shapes ---- */
static void sh_pt(Shape *s, float x, float y)
{
    if (s->n == s->cap) { int c = s->cap ? s->cap * 2 : 64; Pt *p = (Pt *)realloc(s->p, sizeof(Pt) * (size_t)c); if (!p) return; s->p = p; s->cap = c; }
    s->p[s->n].x = x; s->p[s->n++].y = y;
}
static void sh_close(Shape *s)
{
    if (s->n == (s->c ? s->end[s->c - 1] : 0)) return;
    if (s->c == s->ccap) { int c = s->ccap ? s->ccap * 2 : 8; int *e = (int *)realloc(s->end, sizeof(int) * (size_t)c); if (!e) return; s->end = e; s->ccap = c; }
    s->end[s->c++] = s->n;
}
static void sh_free(Shape *s) { free(s->p); free(s->end); memset(s, 0, sizeof *s); }

typedef struct { float x, dx, y0, y1; int dir; } Edge;
typedef struct { float x; int dir; } Cross;
static int edge_cmp(const void *a, const void *b) { float d = ((const Edge *)a)->y0 - ((const Edge *)b)->y0; return (d > 0) - (d < 0); }

/* The shape's cover: 0-256 for each pixel of a row, given to put. */
typedef void (*PutRow)(void *u, int y, int x0, int x1, const float *cov);
static void raster(const Shape *s, int wind, const RECT *clip, PutRow put, void *u)
{
    float ymin = 1e9f, ymax = -1e9f, *cov, *acc;
    Edge *e, **act;
    Cross *cr;
    int i, c, k, ne = 0, na = 0, next = 0, y, y0, y1, W = clip->right - clip->left, sub;
    if (s->n < 3 || W <= 0) return;
    e = (Edge *)malloc(sizeof(Edge) * (size_t)s->n); act = (Edge **)malloc(sizeof(Edge *) * (size_t)s->n); cr = (Cross *)malloc(sizeof(Cross) * (size_t)s->n);
    cov = (float *)malloc(sizeof(float) * (size_t)(W + 2) * 2);
    if (!e || !act || !cr || !cov) goto out;
    acc = cov + W + 2;
    for (c = k = 0; c < s->c; c++) {
        int b = k, n = s->end[c];
        for (; k < n; k++) {
            Pt p = s->p[k], q = s->p[k + 1 < n ? k + 1 : b];
            if (p.y < ymin) ymin = p.y;
            if (p.y > ymax) ymax = p.y;
            if (p.y == q.y) continue;
            e[ne].dir = p.y < q.y ? 1 : -1;
            if (p.y > q.y) { Pt t = p; p = q; q = t; }
            e[ne].y0 = p.y; e[ne].y1 = q.y; e[ne].dx = (q.x - p.x) / (q.y - p.y); e[ne].x = p.x - p.y * e[ne].dx; ne++;
        }
    }
    qsort(e, (size_t)ne, sizeof *e, edge_cmp);
    y0 = (int)floorf(ymin); y1 = (int)ceilf(ymax);
    sub = y1 - y0 < 80 ? 8 : 4;
    if (y0 < clip->top) y0 = clip->top;
    if (y1 > clip->bottom) y1 = clip->bottom;
    for (y = y0; y < y1; y++) {
        int lo = W, hi = 0, m, any = 0;
        for (m = 0; m < sub; m++) {
            float yy = (float)y + ((float)m + 0.5f) / (float)sub, xs = 0;
            int nc = 0, w = 0;
            while (next < ne && e[next].y0 <= yy) act[na++] = &e[next++];
            for (i = 0; i < na; ) {
                if (act[i]->y1 <= yy) { act[i] = act[--na]; continue; }
                {   /* sorted as they come */
                    float x = act[i]->x + act[i]->dx * yy; int j = nc++;
                    while (j > 0 && cr[j - 1].x > x) { cr[j] = cr[j - 1]; j--; }
                    cr[j].x = x; cr[j].dir = act[i]->dir;
                }
                i++;
            }
            if (!any && nc) { memset(cov, 0, sizeof(float) * (size_t)(W + 2) * 2); any = 1; }
            for (i = 0; i < nc; i++) {
                int was = wind == WINDING ? w != 0 : w & 1;
                w += wind == WINDING ? cr[i].dir : 1;
                if (!was) xs = cr[i].x;
                else if (!(wind == WINDING ? w != 0 : w & 1)) {
                    float a = xs - (float)clip->left, b = cr[i].x - (float)clip->left;
                    int ia, ib;
                    if (a < 0) a = 0;
                    if (b > (float)W) b = (float)W;
                    if (b <= a) continue;
                    ia = (int)a; ib = (int)b;
                    if (ia < lo) lo = ia;
                    if (ib + 1 > hi) hi = ib + 1;
                    if (ia == ib) cov[ia] += b - a;
                    else { cov[ia] += (float)(ia + 1) - a; cov[ib] += b - (float)ib; acc[ia + 1] += 1; acc[ib] -= 1; }
                }
            }
        }
        if (any && lo < hi) {
            float r = 0, f = 256.0f / (float)sub;
            if (hi > W) hi = W;
            for (i = lo; i < hi; i++) { r += acc[i]; cov[i] = (cov[i] + r) * f; }
            put(u, y, clip->left + lo, clip->left + hi, cov + lo);
        }
    }
out:
    free(e); free(act); free(cr); free(cov);
}
typedef struct { DC *d; uint32_t c; } Paint;
static void put_paint(void *u, int y, int x0, int x1, const float *cov)
{
    Paint *p = (Paint *)u;
    uint32_t *r = row(p->d->bm, y);
    const uint8_t *m = p->d->s.mask ? p->d->s.mask->a + (size_t)y * p->d->bm->w : NULL;
    int x;
    for (x = x0; x < x1; x++) {
        uint32_t a = (uint32_t)(cov[x - x0] + 0.5f);
        if (a > 256) a = 256;
        if (m) a = a * (m[x] + (m[x] >> 7)) >> 8;
        if (a >= 256) r[x] = p->c;
        else if (a) r[x] = mix(r[x], p->c, a);
    }
}
/* Shapes as they were filled before, for the same reason as the words further down: the lines round a heading's letters and
 * the circles of the background are the same at every painting of the room's panel. Kept from the second time on. */
typedef struct { int y, x0, x1; uint32_t at; } FillRow;
typedef struct { uint64_t hash; uint32_t used, n, nr, bytes; int wind; RECT clip; FillRow *r; uint16_t *a; } Fill;
#define FILLS 256
#define FILL_BYTES (4u << 20)
static Fill s_fill[FILLS];
static uint64_t s_fill_seen[1024];
static uint32_t s_fill_tick, s_fill_bytes;
static pthread_mutex_t s_fill_mx = PTHREAD_MUTEX_INITIALIZER;
static void fill_drop(Fill *f) { s_fill_bytes -= f->bytes; free(f->r); free(f->a); memset(f, 0, sizeof *f); }
typedef struct { Paint p; Fill *f; uint32_t cr, ca, na; int bad; } FillRec;
static void put_keep(void *u, int y, int x0, int x1, const float *cov)
{
    FillRec *k = (FillRec *)u; Fill *f = k->f;
    uint32_t n = (uint32_t)(x1 - x0), i;
    put_paint(&k->p, y, x0, x1, cov);
    if (k->bad) return;
    if (f->nr == k->cr) { FillRow *r = (FillRow *)realloc(f->r, sizeof *r * (k->cr = k->cr * 2 + 64)); if (!r) { k->bad = 1; return; } f->r = r; }
    if (k->na + n > k->ca) { uint16_t *a = (uint16_t *)realloc(f->a, 2 * (size_t)(k->ca = (k->ca + n) * 2)); if (!a) { k->bad = 1; return; } f->a = a; }
    f->r[f->nr++] = (FillRow){ y, x0, x1, k->na };
    for (i = 0; i < n; i++) { uint32_t a = (uint32_t)(cov[i] + 0.5f); f->a[k->na + i] = (uint16_t)(a > 256 ? 256 : a); }
    k->na += n;
    if (k->na > FILL_BYTES / 8) k->bad = 1;
}
static void paint(DC *d, const Shape *s, int wind, COLORREF c)
{
    Paint p = { d, bgr(c) };
    uint64_t h = 14695981039346656037ull;
    uint32_t i, x;
    int k, old = 0;
    const RECT *q = &d->s.clip;
    if (s->n < 3) return;
    for (k = 0; k < s->n; k++) { uint64_t v; memcpy(&v, &s->p[k], 8); h = (h ^ v) * 1099511628211ull; h ^= h >> 29; }
    for (k = 0; k < s->c; k++) h = (h ^ (uint32_t)s->end[k]) * 1099511628211ull;
    h = (h ^ (uint64_t)(uint32_t)q->left << 32 ^ (uint32_t)q->top) * 1099511628211ull; h = (h ^ (uint64_t)(uint32_t)q->right << 32 ^ (uint32_t)q->bottom ^ (uint32_t)wind << 24) * 1099511628211ull;
    h ^= h >> 31;
    pthread_mutex_lock(&s_fill_mx);
    for (i = 0; i < FILLS; i++) {
        Fill *f = &s_fill[i];
        if (f->nr && f->hash == h && f->n == (uint32_t)s->n && f->wind == wind && !memcmp(&f->clip, q, sizeof *q)) {
            f->used = ++s_fill_tick;
            for (x = 0; x < f->nr; x++) {
                const FillRow *o = &f->r[x];
                const uint16_t *a = f->a + o->at;
                uint32_t *r = row(d->bm, o->y);
                const uint8_t *m = d->s.mask ? d->s.mask->a + (size_t)o->y * d->bm->w : NULL;
                int xx;
                for (xx = o->x0; xx < o->x1; xx++, a++) {
                    uint32_t v = *a;
                    if (!v) continue;
                    if (m) v = v * (m[xx] + (m[xx] >> 7)) >> 8;
                    if (v >= 256) r[xx] = p.c; else if (v) r[xx] = mix(r[xx], p.c, v);
                }
            }
            pthread_mutex_unlock(&s_fill_mx);
            return;
        }
        if (!f->nr) old = (int)i; else if (s_fill[old].nr && f->used < s_fill[old].used) old = (int)i;
    }
    if (s_fill_seen[h & 1023] != h) {           /* the first time: only its number */
        s_fill_seen[h & 1023] = h;
        pthread_mutex_unlock(&s_fill_mx);
        raster(s, wind, q, put_paint, &p);
        return;
    }
    {
        FillRec rec = { p, &s_fill[old], 0, 0, 0, 0 };
        Fill *f = rec.f;
        fill_drop(f);
        while (s_fill_bytes > FILL_BYTES) { Fill *w = NULL; for (i = 0; i < FILLS; i++) if (s_fill[i].nr && (!w || s_fill[i].used < w->used)) w = &s_fill[i]; if (!w) break; fill_drop(w); }
        raster(s, wind, q, put_keep, &rec);
        if (rec.bad || !f->nr) { free(f->r); free(f->a); memset(f, 0, sizeof *f); }
        else { f->hash = h; f->n = (uint32_t)s->n; f->wind = wind; f->clip = *q; f->used = ++s_fill_tick; f->bytes = rec.na * 2 + f->nr * (uint32_t)sizeof(FillRow); s_fill_bytes += f->bytes;
            { uint16_t *a = (uint16_t *)realloc(f->a, (size_t)rec.na * 2 + 2); if (a) f->a = a; } }
    }
    pthread_mutex_unlock(&s_fill_mx);
}

static void seg(Shape *s, Pt a, Pt b, float h)                              /* one segment of a line, 2h wide */
{
    float dx = b.x - a.x, dy = b.y - a.y, l = sqrtf(dx * dx + dy * dy);
    if (l < 1e-4f) return;
    dx *= h / l; dy *= h / l;
    sh_pt(s, a.x - dy, a.y + dx); sh_pt(s, a.x + dy, a.y - dx); sh_pt(s, b.x + dy, b.y - dx); sh_pt(s, b.x - dy, b.y + dx);
    sh_close(s);
}
static void dot(Shape *s, Pt c, float h)
{
    int i, n = h < 2 ? 8 : h < 8 ? 14 : 28;
    for (i = 0; i < n; i++) { float a = 6.2831853f * (float)i / (float)n; sh_pt(s, c.x + h * cosf(a), c.y + h * sinf(a)); }   /* the same way round as seg */
    sh_close(s);
}
static void outline(DC *d, const Pt *p, int n, int closed, float w, COLORREF c)
{
    Shape s = { 0 };
    int i, m = closed ? n : n - 1;
    float h = w / 2;
    for (i = 0; i < m; i++) seg(&s, p[i], p[(i + 1) % n], h);
    if (w > 1.5f) for (i = 0; i < n; i++) {
        if (n > 24) {                                                       /* a curve's joints: only where it turns */
            Pt a = p[(i + n - 1) % n], b = p[i], q = p[(i + 1) % n];
            float x0 = b.x - a.x, y0 = b.y - a.y, x1 = q.x - b.x, y1 = q.y - b.y, k = x0 * x1 + y0 * y1, l = sqrtf((x0 * x0 + y0 * y0) * (x1 * x1 + y1 * y1));
            if (l > 0 && k > l * 0.9999f && w < 6) continue;
        }
        dot(&s, p[i], h);
    }
    paint(d, &s, WINDING, c);
    sh_free(&s);
}
static float penw(const Pen *p) { return p->w > 1 ? (float)p->w : 1.0f; }
static void draw_shape(DC *d, const Pt *p, int n)                           /* filled, then its edge */
{
    if (!d->s.brush->null) {
        Shape s = { 0 }; int i;
        for (i = 0; i < n; i++) sh_pt(&s, p[i].x, p[i].y);
        sh_close(&s);
        paint(d, &s, d->s.poly, d->s.brush->c);
        sh_free(&s);
    }
    if (d->s.pen->style != PS_NULL) outline(d, p, n, 1, penw(d->s.pen), d->s.pen->c);
}
/* An outline's box in the middle of its pixels; inside it for PS_INSIDEFRAME. 0 if nothing is left. */
static int edge_box(const DC *d, int l, int t, int r, int b, float *x0, float *y0, float *x1, float *y1)
{
    float i = d->s.pen->style == PS_INSIDEFRAME ? (penw(d->s.pen) - 1) / 2 : 0;
    if (l > r) { int k = l; l = r; r = k; }
    if (t > b) { int k = t; t = b; b = k; }
    *x0 = (float)l + 0.5f + i; *y0 = (float)t + 0.5f + i; *x1 = (float)r - 0.5f - i; *y1 = (float)b - 0.5f - i;
    if (d->s.pen->style == PS_NULL) { *x0 = (float)l; *y0 = (float)t; *x1 = (float)r; *y1 = (float)b; }
    return *x1 >= *x0 && *y1 >= *y0;
}
static int arc_steps(float r) { int n = (int)(sqrtf(r) * 7); return n < 12 ? 12 : n > 240 ? 240 : n; }
static void flat(DC *d, int l, int t, int r, int b, uint32_t c)
{
    int x, y;
    const uint8_t *m;
    if (l < d->s.clip.left) l = d->s.clip.left;
    if (t < d->s.clip.top) t = d->s.clip.top;
    if (r > d->s.clip.right) r = d->s.clip.right;
    if (b > d->s.clip.bottom) b = d->s.clip.bottom;
    for (y = t; y < b; y++) {
        uint32_t *w = row(d->bm, y);
        m = d->s.mask ? d->s.mask->a + (size_t)y * d->bm->w : NULL;
        if (!m) for (x = l; x < r; x++) w[x] = c;
        else for (x = l; x < r; x++) if (m[x]) w[x] = mix(w[x], c, m[x] + (m[x] >> 7));
    }
}
int FillRect(HDC h, const RECT *r, HBRUSH b)
{
    if (h && b && !((Brush *)b)->null) flat((DC *)h, r->left, r->top, r->right, r->bottom, bgr(((Brush *)b)->c));
    return 1;
}
int FrameRect(HDC h, const RECT *r, HBRUSH b)
{
    uint32_t c = bgr(((Brush *)b)->c); DC *d = (DC *)h;
    flat(d, r->left, r->top, r->right, r->top + 1, c); flat(d, r->left, r->bottom - 1, r->right, r->bottom, c);
    flat(d, r->left, r->top, r->left + 1, r->bottom, c); flat(d, r->right - 1, r->top, r->right, r->bottom, c);
    return 1;
}
BOOL Rectangle(HDC h, int l, int t, int r, int b)
{
    DC *d = (DC *)h; float x0, y0, x1, y1; int w = (int)penw(d->s.pen), i;
    uint32_t c = bgr(d->s.pen->c);
    if (!edge_box(d, l, t, r, b, &x0, &y0, &x1, &y1)) return TRUE;
    if (!d->s.brush->null) flat(d, l, t, r, b, bgr(d->s.brush->c));
    if (d->s.pen->style == PS_NULL) return TRUE;
    i = d->s.pen->style == PS_INSIDEFRAME ? 0 : w / 2;                       /* square corners, on whole pixels */
    if (l > r) { int k = l; l = r; r = k; }
    if (t > b) { int k = t; t = b; b = k; }
    l -= i; t -= i;
    if (i || d->s.pen->style != PS_INSIDEFRAME) { r += w - 1 - i; b += w - 1 - i; }
    flat(d, l, t, r, t + w, c); flat(d, l, b - w, r, b, c); flat(d, l, t, l + w, b, c); flat(d, r - w, t, r, b, c);
    return TRUE;
}
static int round_pts(Pt *p, float x0, float y0, float x1, float y1, float rx, float ry)
{
    int k, i, n = 0, q = arc_steps(rx > ry ? rx : ry) / 4 + 2;
    float cx[4], cy[4];
    if (q > 40) q = 40;
    if (rx > (x1 - x0) / 2) rx = (x1 - x0) / 2;
    if (ry > (y1 - y0) / 2) ry = (y1 - y0) / 2;
    cx[0] = cx[3] = x1 - rx; cx[1] = cx[2] = x0 + rx; cy[0] = cy[1] = y0 + ry; cy[2] = cy[3] = y1 - ry;
    for (k = 0; k < 4; k++) for (i = 0; i <= q; i++) {
        float a = 1.5707963f * ((float)k + (float)i / (float)q);
        p[n].x = cx[k] + rx * cosf(a); p[n++].y = cy[k] - ry * sinf(a);
    }
    return n;
}
BOOL RoundRect(HDC h, int l, int t, int r, int b, int ew, int eh)
{
    DC *d = (DC *)h; Pt p[200]; float x0, y0, x1, y1;
    if (edge_box(d, l, t, r, b, &x0, &y0, &x1, &y1)) draw_shape(d, p, round_pts(p, x0, y0, x1, y1, (float)ew / 2, (float)eh / 2));
    return TRUE;
}
BOOL Ellipse(HDC h, int l, int t, int r, int b)
{
    DC *d = (DC *)h; Pt p[240]; float x0, y0, x1, y1; int i, n;
    if (!edge_box(d, l, t, r, b, &x0, &y0, &x1, &y1)) return TRUE;
    n = arc_steps((x1 - x0) / 2);
    for (i = 0; i < n; i++) { float a = 6.2831853f * (float)i / (float)n; p[i].x = (x0 + x1) / 2 + (x1 - x0) / 2 * cosf(a); p[i].y = (y0 + y1) / 2 + (y1 - y0) / 2 * sinf(a); }
    if (d->s.pen->style != PS_NULL && !d->s.brush->null && d->s.pen->c == d->s.brush->c && d->s.pen->w <= 1) {   /* one colour: one shape */
        Shape s = { 0 };
        for (i = 0; i < n; i++) sh_pt(&s, p[i].x + 0.5f * cosf(6.2831853f * (float)i / (float)n), p[i].y + 0.5f * sinf(6.2831853f * (float)i / (float)n));
        sh_close(&s); paint(d, &s, WINDING, d->s.brush->c); sh_free(&s);
        return TRUE;
    }
    draw_shape(d, p, n);
    return TRUE;
}
BOOL Arc(HDC h, int l, int t, int r, int b, int xa, int ya, int xb, int yb)  /* from a to b, anticlockwise */
{
    DC *d = (DC *)h; Pt p[241]; float x0, y0, x1, y1, cx, cy, a0, a1; int i, n;
    if (d->s.pen->style == PS_NULL || !edge_box(d, l, t, r, b, &x0, &y0, &x1, &y1)) return TRUE;
    cx = (x0 + x1) / 2; cy = (y0 + y1) / 2;
    a0 = atan2f(cy - ((float)ya + 0.5f), (float)xa + 0.5f - cx); a1 = atan2f(cy - ((float)yb + 0.5f), (float)xb + 0.5f - cx);
    if (a1 <= a0) a1 += 6.2831853f;
    n = (int)((float)arc_steps((x1 - x0) / 2) * (a1 - a0) / 6.2831853f) + 2;
    for (i = 0; i <= n; i++) { float a = a0 + (a1 - a0) * (float)i / (float)n; p[i].x = cx + (x1 - x0) / 2 * cosf(a); p[i].y = cy - (y1 - y0) / 2 * sinf(a); }
    outline(d, p, n + 1, 0, penw(d->s.pen), d->s.pen->c);
    return TRUE;
}
static void poly(HDC h, const POINT *q, int n, int closed)
{
    DC *d = (DC *)h; Pt st[64], *p = n > 64 ? (Pt *)malloc(sizeof(Pt) * (size_t)n) : st; int i;
    if (!p) return;
    for (i = 0; i < n; i++) { p[i].x = (float)q[i].x + 0.5f; p[i].y = (float)q[i].y + 0.5f; }
    if (closed) draw_shape(d, p, n);
    else if (d->s.pen->style != PS_NULL) outline(d, p, n, 0, penw(d->s.pen), d->s.pen->c);
    if (p != st) free(p);
}
BOOL Polygon(HDC h, const POINT *p, int n) { if (n >= 2) poly(h, p, n, 1); return TRUE; }
BOOL Polyline(HDC h, const POINT *p, int n) { if (n >= 2) poly(h, p, n, 0); return TRUE; }
BOOL MoveToEx(HDC h, int x, int y, POINT *old) { DC *d = (DC *)h; if (old) { old->x = d->s.x; old->y = d->s.y; } d->s.x = x; d->s.y = y; return TRUE; }
BOOL LineTo(HDC h, int x, int y) { DC *d = (DC *)h; POINT p[2] = { { d->s.x, d->s.y }, { x, y } }; poly(h, p, 2, 0); d->s.x = x; d->s.y = y; return TRUE; }
COLORREF SetPixel(HDC h, int x, int y, COLORREF c) { flat((DC *)h, x, y, x + 1, y + 1, bgr(c)); return c; }
COLORREF GetPixel(HDC h, int x, int y) { DC *d = (DC *)h; return x < 0 || y < 0 || x >= d->bm->w || y >= d->bm->h ? CLR_INVALID : bgr(row(d->bm, y)[x] & 0xFFFFFF); }
int SetPolyFillMode(HDC h, int m) { DC *d = (DC *)h; int o = d->s.poly; d->s.poly = m; return o; }
BOOL BeginPath(HDC h) { DC *d = (DC *)h; d->path.n = d->path.c = 0; d->in_path = 1; return TRUE; }
BOOL EndPath(HDC h) { ((DC *)h)->in_path = 0; return TRUE; }
BOOL StrokePath(HDC h)
{
    DC *d = (DC *)h; int c, k = 0; Shape s = { 0 }; float w = penw(d->s.pen) / 2;
    for (c = 0; c < d->path.c; c++) {
        int b = k, n = d->path.end[c];
        for (; k < n; k++) { seg(&s, d->path.p[k], d->path.p[k + 1 < n ? k + 1 : b], w); dot(&s, d->path.p[k], w); }
    }
    paint(d, &s, WINDING, d->s.pen->c);
    sh_free(&s); d->path.n = d->path.c = 0;
    return TRUE;
}
BOOL FillPath(HDC h) { DC *d = (DC *)h; if (!d->s.brush->null) paint(d, &d->path, d->s.poly, d->s.brush->c); d->path.n = d->path.c = 0; return TRUE; }
BOOL StrokeAndFillPath(HDC h) { DC *d = (DC *)h; if (!d->s.brush->null) paint(d, &d->path, d->s.poly, d->s.brush->c); return StrokePath(h); }

/* ---- regions and clipping ---- */
static Rgn *rgn(int l, int t, int r, int b)
{
    Rgn *g = (Rgn *)calloc(1, sizeof *g);
    if (g) { g->o.kind = O_RGN; g->box = 1; g->mode = WINDING; g->r.left = l; g->r.top = t; g->r.right = r; g->r.bottom = b; }
    return g;
}
HRGN CreateRectRgn(int l, int t, int r, int b) { return rgn(l, t, r, b); }
HRGN CreatePolygonRgn(const POINT *p, int n, int mode)
{
    Rgn *g; int i;
    if (n < 3 || !(g = rgn(p[0].x, p[0].y, p[0].x, p[0].y))) return NULL;
    g->box = 0; g->mode = mode; g->n = n;
    if (!(g->p = (Pt *)malloc(sizeof(Pt) * (size_t)n))) { free(g); return NULL; }
    for (i = 0; i < n; i++) {
        g->p[i].x = (float)p[i].x; g->p[i].y = (float)p[i].y;
        if (p[i].x < g->r.left) g->r.left = p[i].x;
        if (p[i].x > g->r.right) g->r.right = p[i].x;
        if (p[i].y < g->r.top) g->r.top = p[i].y;
        if (p[i].y > g->r.bottom) g->r.bottom = p[i].y;
    }
    return g;
}
HRGN CreateRoundRectRgn(int l, int t, int r, int b, int ew, int eh)
{
    Rgn *g = rgn(l, t, r, b);
    if (g && (g->p = (Pt *)malloc(sizeof(Pt) * 200))) { g->box = 0; g->n = round_pts(g->p, (float)l, (float)t, (float)r, (float)b, (float)ew / 2, (float)eh / 2); }
    return g;
}
static void rgn_shape(const Rgn *g, Shape *s) { int i; for (i = 0; i < g->n; i++) sh_pt(s, g->p[i].x, g->p[i].y); sh_close(s); }
BOOL FillRgn(HDC h, HRGN r, HBRUSH b)
{
    Rgn *g = (Rgn *)r; Shape s = { 0 };
    if (!g || !b || ((Brush *)b)->null) return FALSE;
    if (g->box) return FillRect(h, &g->r, b);
    rgn_shape(g, &s); paint((DC *)h, &s, g->mode, ((Brush *)b)->c); sh_free(&s);
    return TRUE;
}
int GetRgnBox(HRGN r, RECT *out) { Rgn *g = (Rgn *)r; if (!g) return 0; *out = g->r; return g->box ? SIMPLEREGION : COMPLEXREGION; }
int GetClipBox(HDC h, RECT *r) { *r = ((DC *)h)->s.clip; return SIMPLEREGION; }
int IntersectClipRect(HDC h, int l, int t, int r, int b)
{
    RECT *c = &((DC *)h)->s.clip;
    if (l > c->left) c->left = l;
    if (t > c->top) c->top = t;
    if (r < c->right) c->right = r;
    if (b < c->bottom) c->bottom = b;
    if (c->right < c->left) c->right = c->left;
    if (c->bottom < c->top) c->bottom = c->top;
    return SIMPLEREGION;
}
typedef struct { uint8_t *a; const uint8_t *old; int w; } MaskPut;
static void put_mask(void *u, int y, int x0, int x1, const float *cov)
{
    MaskPut *m = (MaskPut *)u; int x;
    for (x = x0; x < x1; x++) {
        int a = (int)(cov[x - x0] * 255.0f / 256.0f + 0.5f);
        if (a > 255) a = 255;
        m->a[(size_t)y * m->w + x] = (uint8_t)(m->old ? a * m->old[(size_t)y * m->w + x] / 255 : a);
    }
}
int ExtSelectClipRgn(HDC h, HRGN r, int mode)
{
    DC *d = (DC *)h; Rgn *g = (Rgn *)r; Mask *m; Shape s = { 0 }; MaskPut u;
    size_t n = (size_t)d->bm->w * d->bm->h;
    if (mode == RGN_COPY) clip_reset(d);
    if (!g) return SIMPLEREGION;
    IntersectClipRect(h, g->r.left, g->r.top, g->r.right, g->r.bottom);
    if (g->box || !(m = (Mask *)calloc(1, sizeof *m + n))) return SIMPLEREGION;
    m->refs = 1; u.a = m->a; u.old = d->s.mask ? d->s.mask->a : NULL; u.w = d->bm->w;
    rgn_shape(g, &s); raster(&s, g->mode, &d->s.clip, put_mask, &u); sh_free(&s);
    mask_drop(d->s.mask); d->s.mask = m;
    return COMPLEXREGION;
}
int SelectClipRgn(HDC h, HRGN r) { if (!r) { clip_reset((DC *)h); return SIMPLEREGION; } return ExtSelectClipRgn(h, r, RGN_COPY); }

/* ---- pictures ---- */
typedef struct { const uint32_t *top; int w, h, pitch; } Src;               /* pitch in pixels, downwards */
static Src src_dc(HDC h) { Src s; s.top = port_dc_bits(h, &s.w, &s.h, &s.pitch); return s; }
/* mode 0 copy, 1 constant alpha, 2 the picture's alpha (premultiplied) and the constant, 3 straight alpha */
static void blit(DC *d, int x, int y, int w, int h, Src s, int sx, int sy, int sw, int sh, int mode, int ca, int smooth)
{
    int i, j, x0 = x > d->s.clip.left ? x : d->s.clip.left, y0 = y > d->s.clip.top ? y : d->s.clip.top;
    int x1 = x + w < d->s.clip.right ? x + w : d->s.clip.right, y1 = y + h < d->s.clip.bottom ? y + h : d->s.clip.bottom;
    float fx, fy;
    if (w <= 0 || h <= 0 || sw <= 0 || sh <= 0) return;
    fx = (float)sw / (float)w; fy = (float)sh / (float)h;
    if (sw == w && sh == h) smooth = 0;
    for (j = y0; j < y1; j++) {
        uint32_t *o = row(d->bm, j);
        const uint8_t *m = d->s.mask ? d->s.mask->a + (size_t)j * d->bm->w : NULL;
        for (i = x0; i < x1; i++) {
            uint32_t c, a = 256;
            if (!smooth) {
                int u = sx + (int)(((float)(i - x) + 0.5f) * fx), v = sy + (int)(((float)(j - y) + 0.5f) * fy);
                if (u < 0 || v < 0 || u >= s.w || v >= s.h) continue;
                c = s.top[(ptrdiff_t)v * s.pitch + u];
            } else {                                                        /* the average of what the pixel covers, at least 2x2 blended */
                float u0 = (float)sx + (float)(i - x) * fx, u1 = u0 + fx, v0 = (float)sy + (float)(j - y) * fy, v1 = v0 + fy, t[4] = { 0 }, tw = 0;
                int u, v;
                if (fx < 1) { u0 += fx / 2 - 0.5f; u1 = u0 + 1; }
                if (fy < 1) { v0 += fy / 2 - 0.5f; v1 = v0 + 1; }
                for (v = (int)floorf(v0); (float)v < v1; v++) {
                    float wy = (v1 < (float)(v + 1) ? v1 : (float)(v + 1)) - (v0 > (float)v ? v0 : (float)v);
                    int vv = v < sy ? sy : v >= sy + sh ? sy + sh - 1 : v;
                    if (wy <= 0 || vv < 0 || vv >= s.h) continue;
                    for (u = (int)floorf(u0); (float)u < u1; u++) {
                        float ww = wy * ((u1 < (float)(u + 1) ? u1 : (float)(u + 1)) - (u0 > (float)u ? u0 : (float)u)), al;
                        int uu = u < sx ? sx : u >= sx + sw ? sx + sw - 1 : u;
                        if (ww <= 0 || uu < 0 || uu >= s.w) continue;
                        c = s.top[(ptrdiff_t)vv * s.pitch + uu];
                        al = mode == 3 ? ww * (float)(c >> 24) / 255.0f : ww;
                        t[0] += (float)(c & 255) * al; t[1] += (float)(c >> 8 & 255) * al; t[2] += (float)(c >> 16 & 255) * al; t[3] += (float)(c >> 24) * ww; tw += ww;
                    }
                }
                if (tw <= 0) continue;
                {   float q = mode == 3 ? (t[3] > 0 ? 255.0f / t[3] : 0) : 1 / tw;
                    c = (uint32_t)(t[0] * q + 0.5f) | (uint32_t)(t[1] * q + 0.5f) << 8 | (uint32_t)(t[2] * q + 0.5f) << 16 | (uint32_t)(t[3] / tw + 0.5f) << 24; }
            }
            if (mode == 1) a = (uint32_t)(ca + (ca >> 7));
            else if (mode == 3) a = (c >> 24) + (c >> 31);
            if (m) a = a * (m[i] + (m[i] >> 7)) >> 8;
            if (mode == 2) {
                uint32_t k = (uint32_t)(ca + (ca >> 7)) * a >> 8, ia = 256 - ((((c >> 24) + (c >> 31)) * k) >> 8), p = o[i];
                uint32_t rb = (((c & 0xFF00FF) * k + (p & 0xFF00FF) * ia) >> 8) & 0xFF00FF, g = (((c & 0xFF00) * k + (p & 0xFF00) * ia) >> 8) & 0xFF00;
                uint32_t al = ((c >> 24) * k + (p >> 24) * ia) >> 8;
                o[i] = rb | g | (al > 255 ? 255 : al) << 24;
            } else if (a >= 256) o[i] = mode == 0 ? c : c & 0xFFFFFF;
            else if (a) o[i] = mix(o[i], c, a);
        }
    }
}
BOOL BitBlt(HDC h, int x, int y, int w, int hh, HDC s, int sx, int sy, DWORD rop) { (void)rop; if (!h || !s) return FALSE; blit((DC *)h, x, y, w, hh, src_dc(s), sx, sy, w, hh, 0, 255, 0); return TRUE; }
BOOL StretchBlt(HDC h, int x, int y, int w, int hh, HDC s, int sx, int sy, int sw, int sh, DWORD rop) { (void)rop; if (!h || !s) return FALSE; blit((DC *)h, x, y, w, hh, src_dc(s), sx, sy, sw, sh, 0, 255, 1); return TRUE; }
BOOL GdiAlphaBlend(HDC h, int x, int y, int w, int hh, HDC s, int sx, int sy, int sw, int sh, BLENDFUNCTION bf)
{
    if (!h || !s) return FALSE;
    blit((DC *)h, x, y, w, hh, src_dc(s), sx, sy, sw, sh, bf.AlphaFormat & AC_SRC_ALPHA ? 2 : 1, bf.SourceConstantAlpha, sw > 1 || sh > 1);
    return TRUE;
}
int StretchDIBits(HDC h, int x, int y, int w, int hh, int sx, int sy, int sw, int sh, const void *bits, const BITMAPINFO *bi, UINT use, DWORD rop)
{
    Src s; int bh = abs(bi->bmiHeader.biHeight);
    (void)use; (void)rop;
    if (bi->bmiHeader.biBitCount != 32) return 0;
    s.w = bi->bmiHeader.biWidth; s.h = bh; s.pitch = s.w; s.top = (const uint32_t *)bits;
    if (bi->bmiHeader.biHeight > 0) { s.top += (size_t)(bh - 1) * s.w; s.pitch = -s.w; sy = bh - sy - sh; }
    blit((DC *)h, x, y, w, hh, s, sx, sy, sw, sh, 0, 255, 1);
    return sh;
}
int  SetStretchBltMode(HDC h, int m) { (void)h; (void)m; return HALFTONE; }
BOOL SetBrushOrgEx(HDC h, int x, int y, POINT *old) { (void)h; (void)x; (void)y; if (old) old->x = old->y = 0; return TRUE; }
BOOL DrawIconEx(HDC h, int x, int y, HICON i, int w, int hh, UINT step, HBRUSH b, UINT f)
{
    Icon *c = (Icon *)i; Src s;
    (void)step; (void)b; (void)f;
    if (!c || !c->px) return FALSE;
    s.top = c->px; s.w = s.pitch = c->w; s.h = c->h;
    blit((DC *)h, x, y, w ? w : c->w, hh ? hh : c->h, s, 0, 0, c->w, c->h, 3, 255, 1);
    return TRUE;
}

/* ---- TrueType ---- */
typedef struct { uint8_t *d; size_t n; uint32_t glyf, loca, hmtx, cmap; int nh, ng, locl, cfmt; float em, cap, lower, upper; } Face;
static Face s_face[2];                                                      /* regular, bold (the same as regular if there is none) */
static int s_real_bold;
static pthread_once_t s_font_once = PTHREAD_ONCE_INIT;

static uint32_t u16(const Face *f, size_t o) { return o + 2 <= f->n ? (uint32_t)f->d[o] << 8 | f->d[o + 1] : 0; }
static int      i16(const Face *f, size_t o) { return (int16_t)u16(f, o); }
static uint32_t u32(const Face *f, size_t o) { return u16(f, o) << 16 | u16(f, o + 2); }
static int glyph_of(const Face *f, uint32_t c)
{
    uint32_t t = f->cmap, i, n;
    if (f->cfmt == 12) {
        n = u32(f, t + 12);
        for (i = 0; i < n; i++) { uint32_t g = t + 16 + i * 12; if (c <= u32(f, g + 4)) return c >= u32(f, g) ? (int)(u32(f, g + 8) + c - u32(f, g)) : 0; }
        return 0;
    }
    n = u16(f, t + 6) / 2;
    for (i = 0; i < n; i++) if (c <= u16(f, t + 14 + i * 2)) {
        uint32_t st = u16(f, t + 16 + n * 2 + i * 2), dl = u16(f, t + 16 + n * 4 + i * 2), ro = t + 16 + n * 6 + i * 2, r = u16(f, ro), g;
        if (c < st) return 0;
        if (!r) return (int)((c + dl) & 0xFFFF);
        g = u16(f, ro + r + (c - st) * 2);
        return g ? (int)((g + dl) & 0xFFFF) : 0;
    }
    return 0;
}
static float advance(const Face *f, int g) { return (float)u16(f, f->hmtx + (uint32_t)(g < f->nh ? g : f->nh - 1) * 4) / f->em; }

typedef struct { float a, b, c, d, e, f; } Mat;                             /* x' = a x + c y + e */
static void at(Shape *s, const Mat *m, float x, float y) { sh_pt(s, m->a * x + m->c * y + m->e, m->b * x + m->d * y + m->f); }
static void curve(Shape *s, const Mat *m, float x0, float y0, float x1, float y1, float x2, float y2)
{
    float px = fabsf(m->a) + fabsf(m->c), l = (fabsf(x1 - x0) + fabsf(y1 - y0) + fabsf(x2 - x1) + fabsf(y2 - y1)) * px;
    int i, n = l < 3 ? 2 : l < 12 ? 4 : l < 60 ? 7 : 12;
    for (i = 1; i <= n; i++) { float t = (float)i / (float)n, u = 1 - t; at(s, m, u * u * x0 + 2 * u * t * x1 + t * t * x2, u * u * y0 + 2 * u * t * y1 + t * t * y2); }
}
static void glyph(const Face *f, int g, const Mat *m, Shape *s, int depth)
{
    uint32_t o, e;
    int nc, i, k, np;
    if (g < 0 || g >= f->ng || depth > 5) return;
    o = f->locl ? u32(f, f->loca + (uint32_t)g * 4) : u16(f, f->loca + (uint32_t)g * 2) * 2;
    e = f->locl ? u32(f, f->loca + (uint32_t)g * 4 + 4) : u16(f, f->loca + (uint32_t)g * 2 + 2) * 2;
    if (e <= o) return;
    o += f->glyf; nc = i16(f, o); o += 10;
    if (nc < 0) {                                                           /* made of others */
        uint32_t fl;
        do {
            Mat t = { 1, 0, 0, 1, 0, 0 }, r; int gi;
            fl = u16(f, o); gi = (int)u16(f, o + 2); o += 4;
            if (fl & 1) { if (fl & 2) { t.e = (float)i16(f, o); t.f = (float)i16(f, o + 2); } o += 4; }
            else { if (fl & 2) { t.e = (float)(int8_t)f->d[o]; t.f = (float)(int8_t)f->d[o + 1]; } o += 2; }
            if (fl & 8) { t.a = t.d = (float)i16(f, o) / 16384.0f; o += 2; }
            else if (fl & 0x40) { t.a = (float)i16(f, o) / 16384.0f; t.d = (float)i16(f, o + 2) / 16384.0f; o += 4; }
            else if (fl & 0x80) { t.a = (float)i16(f, o) / 16384.0f; t.b = (float)i16(f, o + 2) / 16384.0f; t.c = (float)i16(f, o + 4) / 16384.0f; t.d = (float)i16(f, o + 6) / 16384.0f; o += 8; }
            r.a = m->a * t.a + m->c * t.b; r.b = m->b * t.a + m->d * t.b; r.c = m->a * t.c + m->c * t.d; r.d = m->b * t.c + m->d * t.d;
            r.e = m->a * t.e + m->c * t.f + m->e; r.f = m->b * t.e + m->d * t.f + m->f;
            glyph(f, gi, &r, s, depth + 1);
        } while (fl & 0x20 && o + 4 < f->n);
        return;
    }
    {
        uint32_t ends = o, q; uint8_t *fl; float *xy; int v = 0, st = 0;
        if (!nc) return;
        np = (int)u16(f, ends + (uint32_t)nc * 2 - 2) + 1;
        q = ends + (uint32_t)nc * 2; q += 2 + u16(f, q);
        if (np <= 0 || np > 8000 || !(fl = (uint8_t *)malloc((size_t)np * 9 + 8))) return;
        xy = (float *)(void *)(((uintptr_t)fl + (size_t)np + 7) & ~(uintptr_t)7);
        for (i = 0; i < np && q < f->n; ) { uint8_t b = f->d[q++]; int rep = b & 8 && q < f->n ? f->d[q++] : 0; do fl[i++] = b; while (rep-- && i < np); }
        for (; i < np; i++) fl[i] = 0;
        for (i = 0; i < np; i++) { if (fl[i] & 2) { int dv = q < f->n ? f->d[q] : 0; q++; v += fl[i] & 16 ? dv : -dv; } else if (!(fl[i] & 16)) { v += i16(f, q); q += 2; } xy[i * 2] = (float)v; }
        for (i = v = 0; i < np; i++) { if (fl[i] & 4) { int dv = q < f->n ? f->d[q] : 0; q++; v += fl[i] & 32 ? dv : -dv; } else if (!(fl[i] & 32)) { v += i16(f, q); q += 2; } xy[i * 2 + 1] = (float)v; }
        for (k = 0; k < nc; k++) {
            int en = (int)u16(f, ends + (uint32_t)k * 2), n = en - st + 1, j;
            if (n >= 2 && en < np) {
                #define X(i) xy[(st + (i) % n) * 2]
                #define Y(i) xy[(st + (i) % n) * 2 + 1]
                #define ON(i) (fl[st + (i) % n] & 1)
                int b = 0; float cx, cy;
                while (b < n && !ON(b)) b++;
                if (b == n) { b = 0; cx = (X(0) + X(n - 1)) / 2; cy = (Y(0) + Y(n - 1)) / 2; b = n - 1; } else { cx = X(b); cy = Y(b); }
                at(s, m, cx, cy);
                for (j = 1; j <= n; j++) {
                    int c = b + j;
                    if (ON(c)) { at(s, m, X(c), Y(c)); cx = X(c); cy = Y(c); }
                    else { float ex, ey; if (ON(c + 1)) { ex = X(c + 1); ey = Y(c + 1); } else { ex = (X(c) + X(c + 1)) / 2; ey = (Y(c) + Y(c + 1)) / 2; }
                           curve(s, m, cx, cy, X(c), Y(c), ex, ey); cx = ex; cy = ey; if (ON(c + 1)) j++; }
                }
                sh_close(s);
                #undef X
                #undef Y
                #undef ON
            }
            st = en + 1;
        }
        free(fl);
    }
}
static int face_load(Face *f, const char *path)
{
    FILE *fp = (fopen)(path, "rb");
    long n; int i, nt; uint32_t head = 0, hhea = 0, maxp = 0, cm = 0, c;
    if (!fp) return 0;
    memset(f, 0, sizeof *f);
    fseek(fp, 0, SEEK_END); n = ftell(fp); fseek(fp, 0, SEEK_SET);
    if (n < 1000 || n > (40 << 20) || !(f->d = (uint8_t *)malloc((size_t)n)) || fread(f->d, 1, (size_t)n, fp) != (size_t)n) { fclose(fp); free(f->d); f->d = NULL; return 0; }
    fclose(fp); f->n = (size_t)n;
    for (i = 0, nt = (int)u16(f, 4); i < nt; i++) {
        uint32_t t = u32(f, 12 + (size_t)i * 16), o = u32(f, 20 + (size_t)i * 16);
        if (t == 0x68656164) head = o; else if (t == 0x68686561) hhea = o; else if (t == 0x6D617870) maxp = o; else if (t == 0x636D6170) cm = o;
        else if (t == 0x676C7966) f->glyf = o; else if (t == 0x6C6F6361) f->loca = o; else if (t == 0x686D7478) f->hmtx = o;
    }
    if (!head || !hhea || !maxp || !cm || !f->glyf || !f->loca || !f->hmtx) goto bad;
    f->em = (float)u16(f, head + 18); f->locl = i16(f, head + 50); f->nh = (int)u16(f, hhea + 34); f->ng = (int)u16(f, maxp + 4);
    for (i = 0, nt = (int)u16(f, cm + 2); i < nt; i++) {
        uint32_t o = cm + u32(f, cm + 8 + (size_t)i * 8), fm = u16(f, o), pl = u16(f, cm + 4 + (size_t)i * 8);
        if ((pl == 0 || pl == 3) && (fm == 4 || fm == 12) && (int)fm > f->cfmt) { f->cfmt = (int)fm; f->cmap = o; }
    }
    if (!f->cfmt || f->em < 16 || !f->nh || !glyph_of(f, 'H') || !glyph_of(f, 'a')) goto bad;
    {   /* the capitals' height, the letters' mean widths */
        Shape s = { 0 }; Mat m = { 1, 0, 0, 1, 0, 0 }; const char *t = "the quick brown fox jumps over the lazy dog";
        glyph(f, glyph_of(f, 'H'), &m, &s, 0);
        for (i = 0; i < s.n; i++) if (s.p[i].y / f->em > f->cap) f->cap = s.p[i].y / f->em;
        sh_free(&s);
        for (i = 0; t[i]; i++) f->lower += advance(f, glyph_of(f, (uint8_t)t[i])) / 43.0f;
        for (c = 'A'; c <= 'Z'; c++) f->upper += advance(f, glyph_of(f, c)) / 26.0f;
        if (f->cap < 0.3f || f->lower < 0.1f || f->upper < 0.1f) goto bad;
    }
    return 1;
bad:
    free(f->d); memset(f, 0, sizeof *f);
    return 0;
}
static const char *const WANT[2][12] = {
    { "OpenSans-Regular.ttf", "NotoSans-Regular.ttf", "Roboto-Regular.ttf", "LiberationSans-Regular.ttf", "DejaVuSans.ttf", "NotoSans[wght].ttf", "NotoSans-VF.ttf", "Ubuntu-R.ttf", "Cantarell-Regular.ttf", "FreeSans.ttf", "Arimo-Regular.ttf", NULL },
    { "OpenSans-Bold.ttf", "NotoSans-Bold.ttf", "Roboto-Bold.ttf", "LiberationSans-Bold.ttf", "DejaVuSans-Bold.ttf", "Ubuntu-B.ttf", "FreeSansBold.ttf", "Arimo-Bold.ttf", NULL } };
static char s_hit[2][400], s_any[400];
static int s_rank[2] = { 99, 99 };
static void font_scan(const char *dir, int depth)
{
    DIR *d = opendir(dir); struct dirent *e; char p[400]; int k, i;
    if (!d) return;
    while ((e = readdir(d)) != NULL) {
        size_t n = strlen(e->d_name);
        if (e->d_name[0] == '.' || snprintf(p, sizeof p, "%s/%s", dir, e->d_name) >= (int)sizeof p) continue;
        if (n > 4 && !strcasecmp(e->d_name + n - 4, ".ttf")) {
            for (k = 0; k < 2; k++) for (i = 0; WANT[k][i]; i++) if (i < s_rank[k] && !strcasecmp(e->d_name, WANT[k][i])) { s_rank[k] = i; strcpy(s_hit[k], p); }
            if (!s_any[0]) strcpy(s_any, p);
        } else if (depth < 5) font_scan(p, depth + 1);
    }
    closedir(d);
}
static void fonts_open(void)
{
    const char *e = getenv("MVC2_FONT"), *b = getenv("MVC2_FONT_BOLD"), *home = getenv("HOME");
    char p[400]; int ok;
    font_scan("/system/fonts", 5); font_scan("/usr/share/fonts", 0); font_scan("/usr/local/share/fonts", 0);
    if (home) { snprintf(p, sizeof p, "%s/.local/share/fonts", home); font_scan(p, 0); snprintf(p, sizeof p, "%s/.fonts", home); font_scan(p, 0); }
    if (getenv("APPDIR")) { snprintf(p, sizeof p, "%s/usr/share/fonts", getenv("APPDIR")); font_scan(p, 0); }      /* the AppImage's, when nothing better is installed */
    ok = (e && face_load(&s_face[0], e)) || (s_hit[0][0] && face_load(&s_face[0], s_hit[0])) || (s_any[0] && face_load(&s_face[0], s_any));
    if (!ok) { fprintf(stderr, "[UI] no TrueType font found: the menus have no text (MVC2_FONT=<file.ttf> names one)\n"); return; }
    s_real_bold = (b && face_load(&s_face[1], b)) || (s_hit[1][0] && face_load(&s_face[1], s_hit[1]));
    if (!s_real_bold) s_face[1] = s_face[0];
    fprintf(stderr, "[UI] fonts: %s, bold %s\n", e ? e : s_hit[0][0] ? s_hit[0] : s_any, s_real_bold ? (b ? b : s_hit[1]) : "made from it");
}

/* The Windows fonts the menus were laid out with: Bahnschrift (text) and Impact (headings). In ems. */
typedef struct { const Face *f; float sx, sy, asc, h, bold, slant; } Look;
static Look look(const Font *t)
{
    Look l; float px = (float)t->px;
    pthread_once(&s_font_once, fonts_open);
    l.f = &s_face[t->bold || t->heavy];
    if (!l.f->d) { memset(&l, 0, sizeof l); l.h = px; return l; }
    if (t->heavy) { l.sy = 0.79f / l.f->cap; l.sx = 0.500f / l.f->upper; l.asc = 1.009f; l.h = 1.22f; l.bold = s_real_bold ? 0.016f : 0.035f; }
    else {
        l.sy = 0.71f / l.f->cap; l.sx = 0.46f / l.f->lower * (t->bold ? 1.04f : 1.0f); l.asc = 0.794f; l.h = 1.0f; l.bold = t->bold && !s_real_bold ? 0.018f : 0;
        if (l.sx > l.sy * 1.05f) l.sx = l.sy * 1.05f;
    }
    l.sx *= px; l.sy *= px; l.asc *= px; l.h = ceilf(l.h * px); l.bold *= px; l.slant = t->italic ? 0.2f : 0;
    return l;
}
HFONT CreateFontA(int h, int w, int esc, int ori, int weight, DWORD it, DWORD ul, DWORD so, DWORD cs, DWORD op, DWORD cp, DWORD q, DWORD pf, LPCSTR face)
{
    Font *f = (Font *)calloc(1, sizeof *f);
    (void)w; (void)esc; (void)ori; (void)ul; (void)so; (void)cs; (void)op; (void)cp; (void)q; (void)pf;
    if (!f) return NULL;
    f->o.kind = O_FONT; f->px = h < 0 ? -h : h ? h : 14; f->bold = weight >= 600; f->italic = it != 0;
    f->heavy = face && (!strcasecmp(face, "Impact") || !strcasecmp(face, "Arial Black"));
    return f;
}
HFONT CreateFontIndirectA(const LOGFONTA *l) { return CreateFontA(l->lfHeight, 0, 0, 0, l->lfWeight, l->lfItalic, 0, 0, 0, 0, 0, 0, 0, l->lfFaceName); }
int EnumFontFamiliesExA(HDC dc, LOGFONTA *lf, FONTENUMPROCA cb, LPARAM l, DWORD f)
{
    TEXTMETRICA tm;
    (void)dc; (void)f;
    memset(&tm, 0, sizeof tm);
    return !strcasecmp(lf->lfFaceName, "Impact") || !strcasecmp(lf->lfFaceName, "Bahnschrift") ? cb(lf, &tm, 4, l) : 1;
}
static uint32_t next_char(const char **s, const char *e)                    /* UTF-8; a byte that is not, as Latin-1 */
{
    const uint8_t *p = (const uint8_t *)*s; uint32_t c = *p; int n = c < 0x80 ? 0 : (c & 0xE0) == 0xC0 ? 1 : (c & 0xF0) == 0xE0 ? 2 : (c & 0xF8) == 0xF0 ? 3 : 0, i;
    if (n && *s + n < e) {
        uint32_t v = c & (0x3Fu >> n);
        for (i = 1; i <= n && (p[i] & 0xC0) == 0x80; i++) v = v << 6 | (p[i] & 0x3F);
        if (i > n) { *s += n + 1; return v; }
    }
    (*s)++;
    return c;
}
static float char_w(const Look *l, uint32_t c, int extra)
{
    int g;
    if (!l->f || !l->f->d) return 0;
    if (c < 32) return 0;
    g = glyph_of(l->f, c);
    if (!g && c > 127) g = glyph_of(l->f, '?');
    return advance(l->f, g) * l->sx + l->bold + (float)extra;
}
static float text_w(const Look *l, const char *s, int n, int extra)
{
    const char *e = s + n; float w = 0;
    while (s < e) w += char_w(l, next_char(&s, e), extra);
    return w;
}
/* Words as they were drawn before: a page is mostly the same words again (the room's panel, each time a number on it
 * changes), and working out their outlines was a tenth of a small core during a fight. What is kept is how much of each
 * pixel the word covers; colour, clipping and mask are the caller's. */
typedef struct { uint32_t hash, used; int n, extra, x0, y0, w, h; float sx, sy, slant, bold, fx; const Face *f; char *s; uint16_t *a; } Word;
#define WORDS 256
#define WORD_BYTES (3u << 20)
static Word s_word[WORDS];
static uint32_t s_word_tick, s_word_bytes;
static pthread_mutex_t s_word_mx = PTHREAD_MUTEX_INITIALIZER;
static void word_drop(Word *w) { if (w->a) s_word_bytes -= (uint32_t)(w->w * w->h) * 2; free(w->a); free(w->s); memset(w, 0, sizeof *w); }
static void put_word(void *u, int y, int x0, int x1, const float *cov)
{
    Word *w = (Word *)u;
    uint16_t *r = w->a + (size_t)y * (size_t)w->w;
    int x;
    for (x = x0; x < x1; x++) { uint32_t a = (uint32_t)(cov[x - x0] + 0.5f), was = r[x]; a = a > 256 ? 256 : a; r[x] = (uint16_t)(was + a - (was * a + 128) / 256); }
}
static void text_shapes(DC *d, const Look *l, float x, float base, const char *s, int n, Shape *own, Shape *o);
static int text_word(DC *d, const Look *l, float x, float base, const char *s, int n)
{
    uint32_t h = 2166136261u, i, old = 0;
    float fx = x - floorf(x);
    int left = (int)floorf(x), top = (int)base, k, yy, xx, ok = 0;
    Word *w = NULL;
    if (n < 1 || n > 160 || base != floorf(base)) return 0;
    for (k = 0; k < n; k++) h = (h ^ (uint8_t)s[k]) * 16777619u;
    pthread_mutex_lock(&s_word_mx);
    for (i = 0; i < WORDS; i++) {
        Word *q = &s_word[i];
        if (q->a && q->hash == h && q->n == n && q->f == l->f && q->sx == l->sx && q->sy == l->sy && q->slant == l->slant && q->bold == l->bold
            && q->extra == d->s.extra && q->fx == fx && !memcmp(q->s, s, (size_t)n)) { w = q; break; }
        if (!q->a) { if (s_word[old].a) old = i; } else if (s_word[old].a && q->used < s_word[old].used) old = i;
    }
    if (!w) {
        Shape own = { 0 }, o = { 0 };
        float x0 = 1e9f, y0 = 1e9f, x1 = -1e9f, y1 = -1e9f;
        RECT c;
        w = &s_word[old];
        word_drop(w);
        while (s_word_bytes > WORD_BYTES) { Word *q = NULL; for (i = 0; i < WORDS; i++) if (s_word[i].a && (!q || s_word[i].used < q->used)) q = &s_word[i]; if (!q) break; word_drop(q); }
        text_shapes(d, l, 4.0f + fx, 0.0f, s, n, &own, &o);
        for (k = 0; k < own.n; k++) { Pt p = own.p[k]; if (p.x < x0) x0 = p.x; if (p.x > x1) x1 = p.x; if (p.y < y0) y0 = p.y; if (p.y > y1) y1 = p.y; }
        for (k = 0; k < o.n; k++) { Pt p = o.p[k]; if (p.x < x0) x0 = p.x; if (p.x > x1) x1 = p.x; if (p.y < y0) y0 = p.y; if (p.y > y1) y1 = p.y; }
        if (own.n >= 3 && x1 - x0 < 4000 && y1 - y0 < 400) {
            int ox = (int)floorf(x0) - 1, oy = (int)floorf(y0) - 1;
            w->w = (int)ceilf(x1) + 1 - ox; w->h = (int)ceilf(y1) + 1 - oy; w->x0 = ox - 4; w->y0 = oy;
            w->a = (uint16_t *)calloc((size_t)w->w * (size_t)w->h, 2); w->s = (char *)malloc((size_t)n);
            if (w->a && w->s) {
                for (k = 0; k < own.n; k++) { own.p[k].x -= (float)ox; own.p[k].y -= (float)oy; }
                for (k = 0; k < o.n; k++) { o.p[k].x -= (float)ox; o.p[k].y -= (float)oy; }
                SetRect(&c, 0, 0, w->w, w->h);
                if (o.n) raster(&o, WINDING, &c, put_word, w);
                raster(&own, WINDING, &c, put_word, w);
                memcpy(w->s, s, (size_t)n);
                w->hash = h; w->n = n; w->f = l->f; w->sx = l->sx; w->sy = l->sy; w->slant = l->slant; w->bold = l->bold; w->extra = d->s.extra; w->fx = fx;
                s_word_bytes += (uint32_t)(w->w * w->h) * 2;
            } else { free(w->a); free(w->s); memset(w, 0, sizeof *w); }
        }
        sh_free(&own); sh_free(&o);
    }
    if (w->a) {
        const RECT *c = &d->s.clip;
        uint32_t col = bgr(d->s.text);
        w->used = ++s_word_tick;
        for (yy = 0; yy < w->h; yy++) {
            int y = top + w->y0 + yy, xl = left + w->x0, a0 = xl < c->left ? c->left - xl : 0, a1 = xl + w->w > c->right ? c->right - xl : w->w;
            const uint16_t *a = w->a + (size_t)yy * (size_t)w->w;
            const uint8_t *m;
            uint32_t *r;
            if (y < c->top || y >= c->bottom) continue;
            r = row(d->bm, y); m = d->s.mask ? d->s.mask->a + (size_t)y * d->bm->w : NULL;
            for (xx = a0; xx < a1; xx++) {
                uint32_t v = a[xx];
                if (!v) continue;
                if (m) v = v * (m[xl + xx] + (m[xl + xx] >> 7)) >> 8;
                if (v >= 256) r[xl + xx] = col; else if (v) r[xl + xx] = mix(r[xl + xx], col, v);
            }
        }
        ok = 1;
    }
    pthread_mutex_unlock(&s_word_mx);
    return ok;
}
/* The outlines of a run of letters, and (heavier) of the line round them. */
static void text_shapes(DC *d, const Look *l, float x, float base, const char *s, int n, Shape *own, Shape *o)
{
    const char *e = s + n;
    while (s < e) {
        uint32_t c = next_char(&s, e); int g = glyph_of(l->f, c);
        Mat m = { l->sx / l->f->em, 0, l->sy * l->slant / l->f->em, -l->sy / l->f->em, x + l->bold / 2, base };
        if (!g && c > 127) g = glyph_of(l->f, '?');
        if (c >= 32) glyph(l->f, g, &m, own, 0);
        x += char_w(l, c, d->s.extra);
    }
    if (l->bold > 0) { int c, k = 0; for (c = 0; c < own->c; c++) { int b = k; for (; k < own->end[c]; k++) seg(o, own->p[k], own->p[k + 1 < own->end[c] ? k + 1 : b], l->bold); } }
}
static void text_at(DC *d, const Look *l, float x, float base, const char *s, int n)
{
    const char *e = s + n;
    Shape own = { 0 }, *t = d->in_path ? &d->path : &own;
    if (!l->f || !l->f->d) return;
    if (!d->in_path && text_word(d, l, x, base, s, n)) return;
    while (s < e) {
        uint32_t c = next_char(&s, e); int g = glyph_of(l->f, c);
        Mat m = { l->sx / l->f->em, 0, l->sy * l->slant / l->f->em, -l->sy / l->f->em, x + l->bold / 2, base };
        if (!g && c > 127) g = glyph_of(l->f, '?');
        if (c >= 32) glyph(l->f, g, &m, t, 0);
        x += char_w(l, c, d->s.extra);
    }
    if (d->in_path) return;
    if (l->bold > 0) {                                                      /* heavier: the letters and a line round them */
        Shape o = { 0 }; int c, k = 0;
        for (c = 0; c < own.c; c++) { int b = k; for (; k < own.end[c]; k++) seg(&o, own.p[k], own.p[k + 1 < own.end[c] ? k + 1 : b], l->bold); }
        paint(d, &o, WINDING, d->s.text); sh_free(&o);
    }
    paint(d, &own, WINDING, d->s.text);
    sh_free(&own);
}
int  SetBkMode(HDC h, int m) { DC *d = (DC *)h; int o = d->s.bk; d->s.bk = m; return o; }
COLORREF SetTextColor(HDC h, COLORREF c) { DC *d = (DC *)h; COLORREF o = d->s.text; d->s.text = c; return o; }
COLORREF SetBkColor(HDC h, COLORREF c) { DC *d = (DC *)h; COLORREF o = d->s.back; d->s.back = c; return o; }
int  SetTextCharacterExtra(HDC h, int e) { DC *d = (DC *)h; int o = d->s.extra; d->s.extra = e; return o; }
static void line_out(DC *d, const Look *l, float x, int y, const char *s, int n)
{
    if (d->s.bk == OPAQUE && !d->in_path) flat(d, (int)x, y, (int)(x + text_w(l, s, n, d->s.extra) + 0.5f), y + (int)l->h, bgr(d->s.back));
    text_at(d, l, x, floorf((float)y + l->asc + 0.5f), s, n);
}
BOOL TextOutA(HDC h, int x, int y, LPCSTR s, int n) { DC *d = (DC *)h; Look l = look(d->s.font); line_out(d, &l, (float)x, y, s, n); return TRUE; }
BOOL GetTextExtentPoint32A(HDC h, LPCSTR s, int n, SIZE *z) { DC *d = (DC *)h; Look l = look(d->s.font); z->cx = (LONG)(text_w(&l, s, n, d->s.extra) + 0.5f); z->cy = (LONG)l.h; return TRUE; }
BOOL GetTextExtentExPointA(HDC h, LPCSTR s, int n, int max, int *fit, int *dx, SIZE *z)
{
    DC *d = (DC *)h; Look l = look(d->s.font); const char *p = s, *e = s + n; float w = 0; int k = 0;
    while (p < e) {
        const char *q = p;
        w += char_w(&l, next_char(&p, e), d->s.extra);
        for (; q < p; q++, k++) if (dx) dx[k] = (int)(w + 0.5f);
        if (fit && w <= (float)max) *fit = (int)(p - s);
        else if (fit && p - s == 1) *fit = 0;
    }
    if (fit && !n) *fit = 0;
    if (z) { z->cx = (LONG)(w + 0.5f); z->cy = (LONG)l.h; }
    return TRUE;
}
BOOL GetTextMetricsA(HDC h, TEXTMETRICA *t)
{
    Look l = look(((DC *)h)->s.font);
    memset(t, 0, sizeof *t);
    t->tmHeight = (LONG)l.h; t->tmAscent = (LONG)(l.asc + 0.5f); t->tmDescent = t->tmHeight - t->tmAscent;
    t->tmAveCharWidth = l.f && l.f->d ? (LONG)(l.f->lower * l.sx + 0.5f) : 1; t->tmMaxCharWidth = t->tmAveCharWidth * 2;
    return TRUE;
}
int DrawTextA(HDC h, LPCSTR s, int n, RECT *r, UINT fmt)
{
    DC *d = (DC *)h; Look l = look(d->s.font);
    struct { const char *s; int n; float w; } ln[128];
    int nl = 0, i, H = (int)l.h, wide = 0, y, saved = 0;
    float W = (float)(r->right - r->left);
    const char *p = s, *e;
    if (n < 0) n = (int)strlen(s);
    e = s + n;
    if (fmt & DT_SINGLELINE) { ln[0].s = s; ln[0].n = n; ln[0].w = text_w(&l, s, n, d->s.extra); nl = 1; }
    else while (p <= e && nl < 128) {                                       /* lines at \n, and where the words end */
        const char *q = p, *cut = NULL, *b; float w = 0;
        while (q < e && *q != '\n' && *q != '\r') {
            uint32_t c; b = q; c = next_char(&q, e);
            if (c == ' ') cut = b;
            w += char_w(&l, c, d->s.extra);
            if (fmt & DT_WORDBREAK && w > W && c != ' ' && b > p) { q = cut && cut > p ? cut : b; break; }
        }
        ln[nl].s = p; ln[nl].n = (int)(q - p); ln[nl].w = text_w(&l, p, (int)(q - p), d->s.extra); nl++;
        if (q >= e) break;
        if (*q == '\r') q++;
        if (q < e && *q == '\n') q++;
        else while (q < e && *q == ' ') q++;
        p = q;
        if (p >= e) break;
    }
    for (i = 0; i < nl; i++) if ((int)(ln[i].w + 0.99f) > wide) wide = (int)(ln[i].w + 0.99f);
    if (fmt & DT_CALCRECT) { r->right = r->left + wide; r->bottom = r->top + nl * H; return nl * H; }
    y = r->top;
    if (fmt & DT_SINGLELINE) { if (fmt & DT_VCENTER) y = (r->top + r->bottom - H) / 2; else if (fmt & DT_BOTTOM) y = r->bottom - H; }
    if (!(fmt & DT_NOCLIP)) { saved = SaveDC(h); IntersectClipRect(h, r->left, r->top, r->right, r->bottom); }
    for (i = 0; i < nl; i++, y += H) {
        char cut[512]; const char *t = ln[i].s; int m = ln[i].n; float w = ln[i].w, x;
        if (fmt & DT_END_ELLIPSIS && w > W && m > 0 && m < 500) {
            float dots = text_w(&l, "...", 3, d->s.extra);
            memcpy(cut, t, (size_t)m);
            while (m > 0 && text_w(&l, cut, m, d->s.extra) + dots > W) { m--; while (m > 0 && ((uint8_t)cut[m] & 0xC0) == 0x80) m--; }
            memcpy(cut + m, "...", 3); m += 3; t = cut; w = text_w(&l, t, m, d->s.extra);
        }
        x = fmt & DT_CENTER ? (float)r->left + (W - w) / 2 : fmt & DT_RIGHT ? (float)r->right - w : (float)r->left;
        line_out(d, &l, floorf(x + 0.5f), y, t, m);
    }
    if (saved) RestoreDC(h, saved);
    return nl * H;
}
