/*
 * mvc2_ui.c -- see mvc2_ui.h. Plain GDI, so the same code draws config.exe's window and the game's F1 and Esc menus.
 */
#include <stdio.h>
#include <string.h>

#include "mvc2_ui.h"

/* All text is UTF-8 (names and chat come from anywhere); what is not is taken as this PC's own code page. n < 0: all. */
#ifndef _WIN32                                      /* the port's GDI takes UTF-8 as it is (port/src/gdi.c) */
BOOL ui_extent(HDC dc, const char *s, int n, SIZE *sz) { return GetTextExtentPoint32A(dc, s, n < 0 ? (int)strlen(s) : n, sz); }
BOOL ui_textout(HDC dc, int x, int y, const char *s, int n) { return TextOutA(dc, x, y, s, n < 0 ? (int)strlen(s) : n); }
int  ui_drawtext(HDC dc, const char *s, int n, RECT *r, UINT fmt) { return DrawTextA(dc, s, n, r, fmt); }
void ui_window_text(HWND h, char *s, int cap) { if (GetWindowTextA(h, s, cap) <= 0) s[0] = 0; }
void ui_set_window_text(HWND h, const char *s) { SetWindowTextA(h, s); }
void ui_utf8(char *s, size_t cap) { (void)s; (void)cap; }
#else
#define UI_WIDE 1200
static int wide_of(const char *s, int n, wchar_t *w)
{
    int k;
    if (n < 0) n = (int)strlen(s);
    if (n > UI_WIDE - 10) { n = UI_WIDE - 10; while (n && ((unsigned char)s[n] & 0xC0) == 0x80) n--; }
    k = n ? MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, s, n, w, UI_WIDE - 1) : 0;
    if (n && !k) k = MultiByteToWideChar(CP_ACP, 0, s, n, w, UI_WIDE - 1);
    w[k] = 0;
    return k;
}
BOOL ui_extent(HDC dc, const char *s, int n, SIZE *sz) { wchar_t w[UI_WIDE]; n = wide_of(s, n, w); return GetTextExtentPoint32W(dc, w, n, sz); }
BOOL ui_textout(HDC dc, int x, int y, const char *s, int n) { wchar_t w[UI_WIDE]; n = wide_of(s, n, w); return TextOutW(dc, x, y, w, n); }
int  ui_drawtext(HDC dc, const char *s, int n, RECT *r, UINT fmt) { wchar_t w[UI_WIDE]; n = wide_of(s, n, w); return DrawTextW(dc, w, n, r, fmt); }
void ui_window_text(HWND h, char *s, int cap)       /* as much of it as fits, in whole letters */
{
    wchar_t w[UI_WIDE];
    int n = GetWindowTextW(h, w, UI_WIDE), k = 0;
    while (n > 0 && (k = WideCharToMultiByte(CP_UTF8, 0, w, n, s, cap - 1, NULL, NULL)) == 0) if (--n && (w[n - 1] & 0xFC00) == 0xD800) n--;
    s[k] = 0;
}
void ui_set_window_text(HWND h, const char *s) { wchar_t w[UI_WIDE]; wide_of(s, -1, w); SetWindowTextW(h, w); }
void ui_utf8(char *s, size_t cap)                   /* text from an old file or the environment */
{
    wchar_t w[UI_WIDE];
    int n = (int)strlen(s), k = 0;
    if (!n || MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, s, n, NULL, 0)) return;
    n = MultiByteToWideChar(CP_ACP, 0, s, n, w, UI_WIDE);
    while (n > 0 && (k = WideCharToMultiByte(CP_UTF8, 0, w, n, s, (int)cap - 1, NULL, NULL)) == 0) n--;
    s[k] = 0;
}
#endif

int ui_px(const UiFonts *f, int v) { return (int)(v * f->s + 0.5f); }

static int CALLBACK has_face_cb(const LOGFONTA *lf, const TEXTMETRICA *tm, DWORD type, LPARAM l)
{
    (void)lf; (void)tm; (void)type;
    *(int *)l = 1;
    return 0;
}

static int has_face(const char *name)
{
    LOGFONTA lf;
    HDC dc = GetDC(NULL);
    int found = 0;
    memset(&lf, 0, sizeof lf);
    lf.lfCharSet = DEFAULT_CHARSET;
    snprintf(lf.lfFaceName, sizeof lf.lfFaceName, "%s", name);
    EnumFontFamiliesExA(dc, &lf, has_face_cb, (LPARAM)&found, 0);
    ReleaseDC(NULL, dc);
    return found;
}

/* Bahnschrift (Windows 10 and later) is close to the guide's squared type; Impact is its heavy headings. */
static const char *body_face(void)
{
    static const char *pick;
    if (!pick) pick = has_face("Bahnschrift") ? "Bahnschrift" : "Segoe UI";
    return pick;
}

static const char *title_face(void)
{
    static const char *pick;
    if (!pick) pick = has_face("Impact") ? "Impact" : (has_face("Arial Black") ? "Arial Black" : body_face());
    return pick;
}

static HFONT mkfont(const char *face, int px, int weight, int italic)
{
    return CreateFontA(-px, 0, 0, 0, weight, (DWORD)italic, 0, 0, DEFAULT_CHARSET, OUT_TT_PRECIS, 0,
                       ANTIALIASED_QUALITY, 0, face);
}

void ui_fonts_make(UiFonts *f, float scale)
{
    if (scale < 0.3f) scale = 0.3f;
    f->s = scale;
    f->title = mkfont(title_face(), ui_px(f, 46), FW_NORMAL, 1);
    f->art = mkfont(title_face(), ui_px(f, 30), FW_NORMAL, 1);
    f->strip = mkfont(body_face(), ui_px(f, 15), FW_BOLD, 1);
    f->head = mkfont(body_face(), ui_px(f, 16), FW_BOLD, 0);
    f->body = mkfont(body_face(), ui_px(f, 16), FW_NORMAL, 0);
    f->fine = mkfont(body_face(), ui_px(f, 13), FW_NORMAL, 0);
    f->key = mkfont(body_face(), ui_px(f, 14), FW_SEMIBOLD, 0);
}

void ui_fonts_free(UiFonts *f)
{
    DeleteObject(f->title); DeleteObject(f->art); DeleteObject(f->strip); DeleteObject(f->head);
    DeleteObject(f->body); DeleteObject(f->fine); DeleteObject(f->key);
    memset(f, 0, sizeof *f);
}

static COLORREF lerp(COLORREF a, COLORREF b, int t, int n)
{
    if (n <= 0) return a;
    return RGB(GetRValue(a) + (GetRValue(b) - GetRValue(a)) * t / n,
               GetGValue(a) + (GetGValue(b) - GetGValue(a)) * t / n,
               GetBValue(a) + (GetBValue(b) - GetBValue(a)) * t / n);
}

static void fill(HDC dc, const RECT *r, COLORREF c)
{
    HBRUSH b = CreateSolidBrush(c);
    FillRect(dc, r, b);
    DeleteObject(b);
}

/* Comic halftone: dots on a grid, growing toward one corner, clipped by the caller. */
static void halftone(HDC dc, const RECT *r, COLORREF c, int cell, int grow_right, int grow_down)
{
    HBRUSH b = CreateSolidBrush(c);
    HPEN p = CreatePen(PS_SOLID, 1, c);
    HGDIOBJ ob = SelectObject(dc, b), op = SelectObject(dc, p);
    int w = r->right - r->left, h = r->bottom - r->top, x, y, row = 0;
    if (cell < 4) cell = 4;
    for (y = r->top; y < r->bottom; y += cell, row++)
        for (x = r->left + ((row & 1) ? cell / 2 : 0); x < r->right; x += cell) {
            int tx = grow_right ? (x - r->left) * 100 / (w ? w : 1) : (r->right - x) * 100 / (w ? w : 1);
            int ty = grow_down ? (y - r->top) * 100 / (h ? h : 1) : (r->bottom - y) * 100 / (h ? h : 1);
            int rad = cell * (tx + ty) / 400;
            if (rad > cell / 2) rad = cell / 2;
            if (rad >= 1) Ellipse(dc, x - rad, y - rad, x + rad + 1, y + rad + 1);
        }
    SelectObject(dc, ob); SelectObject(dc, op);
    DeleteObject(b); DeleteObject(p);
}

void ui_background(HDC dc, const RECT *r)
{
    int h = r->bottom - r->top, w = r->right - r->left, y, mid = h * 2 / 5, i, big = w > h ? w : h;
    HPEN pen, old;
    HGDIOBJ ob;
    int saved = SaveDC(dc);                             /* the caller's clipping is kept */
    for (y = 0; y < h; y += 2) {
        RECT b;
        SetRect(&b, r->left, r->top + y, r->right, r->top + y + 2);
        fill(dc, &b, y < mid ? lerp(UI_BG_TOP, UI_BG_MID, y, mid) : lerp(UI_BG_MID, UI_BG_BOT, y - mid, h - mid));
    }
    IntersectClipRect(dc, r->left, r->top, r->right, r->bottom);
    /* The back cover's rings, centred off the lower right corner. */
    ob = SelectObject(dc, GetStockObject(NULL_BRUSH));
    for (i = 1; i <= 10; i++) {
        int cx = r->right - w / 8, cy = r->bottom - h / 6, rad = big * i / 12;
        pen = CreatePen(PS_SOLID, big / 160 + 2, lerp(RGB(44, 40, 140), UI_BG_MID, i, 15));
        old = (HPEN)SelectObject(dc, pen);
        Ellipse(dc, cx - rad, cy - rad, cx + rad, cy + rad);
        SelectObject(dc, old);
        DeleteObject(pen);
    }
    SelectObject(dc, ob);
    /* Speed lines from the upper left, as behind the cover's fighters. */
    for (i = 0; i < 7; i++) {
        int x0 = r->left + w * (8 + i * 13) / 100, t = big / 300 + 1 + (i % 3);
        pen = CreatePen(PS_SOLID, t, lerp(RGB(52, 70, 170), UI_BG_MID, i % 4, 6));
        old = (HPEN)SelectObject(dc, pen);
        MoveToEx(dc, x0, r->top, NULL);
        LineTo(dc, x0 - h * 6 / 10, r->top + h);
        SelectObject(dc, old);
        DeleteObject(pen);
    }
    /* Halftone in the upper right and lower left corners. */
    {
        RECT c1, c2;
        SetRect(&c1, r->right - w * 30 / 100, r->top, r->right, r->top + h * 30 / 100);
        halftone(dc, &c1, RGB(34, 48, 128), big / 70 + 4, 1, 0);
        SetRect(&c2, r->left, r->bottom - h * 28 / 100, r->left + w * 28 / 100, r->bottom);
        halftone(dc, &c2, RGB(22, 30, 86), big / 80 + 4, 0, 1);
    }
    /* The guide's striped bars at the left edge. */
    for (i = 0; i < 6; i++) {
        RECT b;
        int bh = h / 90 + 1, by = r->top + h * 34 / 100 + i * bh * 2;
        SetRect(&b, r->left, by, r->left + w / 36 + 2, by + bh);
        fill(dc, &b, RGB(60, 80, 190));
    }
    RestoreDC(dc, saved);
}

/* A polygon in a colour, with halftone dots on it a little darker. */
static void comic_poly(HDC dc, const POINT *p, int n, COLORREF c, int cell, int right, int down)
{
    HRGN rg = CreatePolygonRgn(p, n, WINDING);
    HBRUSH b = CreateSolidBrush(c);
    RECT box;
    int saved = SaveDC(dc);
    FillRgn(dc, rg, b);
    GetRgnBox(rg, &box);
    ExtSelectClipRgn(dc, rg, RGN_AND);
    halftone(dc, &box, lerp(c, RGB(0, 0, 0), 30, 100), cell, right, down);
    RestoreDC(dc, saved);
    DeleteObject(b);
    DeleteObject(rg);
}

static void thick_line(HDC dc, int x0, int y0, int x1, int y1, int t, COLORREF c)
{
    HPEN pen = CreatePen(PS_SOLID, t, c);
    HGDIOBJ o = SelectObject(dc, pen);
    MoveToEx(dc, x0, y0, NULL);
    LineTo(dc, x1, y1);
    SelectObject(dc, o);
    DeleteObject(pen);
}

/* Outlined comic type: a thick black outline, a colour fill, a red drop shadow. */
int ui_trouble_icons(HDC dc, int x, int cy, int h, int flags, int draw)
{
    const COLORREF RED = RGB(255, 72, 56), AMBER = RGB(255, 176, 32), OFF = RGB(96, 104, 130), DARK = RGB(12, 14, 28);
    int x0 = x, i, y0 = cy - h / 2, y1 = y0 + h, gap = h / 5 > 2 ? h / 5 : 2, m = h / 8 > 1 ? h / 8 : 1;
    HGDIOBJ op, ob;
    if (flags & UI_WEAK_NET) {
        int bw = h / 6 > 2 ? h / 6 : 2, sp = bw / 2 > 1 ? bw / 2 : 1, w = 4 * bw + 3 * sp + 2 * m;
        if (draw) {
            RECT r;
            HBRUSH dk = CreateSolidBrush(DARK), on = CreateSolidBrush(RED), of = CreateSolidBrush(OFF);
            SetRect(&r, x, y0, x + w, y1);
            FillRect(dc, &r, dk);
            for (i = 0; i < 4; i++) {
                int bh = (h - 2 * m) * (i + 1) / 4;
                r.left = x + m + i * (bw + sp); r.right = r.left + bw; r.bottom = y1 - m; r.top = r.bottom - bh;
                FillRect(dc, &r, i ? of : on);
            }
            DeleteObject(dk); DeleteObject(on); DeleteObject(of);
        }
        x += w + gap;
    }
    if (flags & UI_SLOW_PC) {
        int w = h * 5 / 4, cx = x + w / 2, by = y1 - m - m / 2, rad = w / 2 - m, t = h / 7 > 2 ? h / 7 : 2;
        if (draw) {
            RECT r;
            HBRUSH dk = CreateSolidBrush(DARK);
            HPEN p1 = CreatePen(PS_SOLID, t, OFF), p2 = CreatePen(PS_SOLID, t, AMBER);
            SetRect(&r, x, y0, x + w, y1);
            FillRect(dc, &r, dk);
            op = SelectObject(dc, p1);
            ob = SelectObject(dc, GetStockObject(NULL_BRUSH));
            Arc(dc, cx - rad, by - rad, cx + rad, by + rad, cx + rad, by, cx - rad, by);                       /* the dial */
            SelectObject(dc, p2);
            Arc(dc, cx - rad, by - rad, cx + rad, by + rad, cx - rad / 2, by - rad * 87 / 100, cx - rad, by);   /* its low third */
            MoveToEx(dc, cx, by, NULL);
            LineTo(dc, cx - rad * 62 / 100, by - rad * 36 / 100);                                              /* the needle */
            SelectObject(dc, op); SelectObject(dc, ob);
            DeleteObject(p1); DeleteObject(p2); DeleteObject(dk);
        }
        x += w + gap;
    }
    return x > x0 ? x - x0 - gap : 0;
}

void ui_comic_text(HDC dc, HFONT font, COLORREF fill_c, const RECT *r, const char *s, UINT fmt, int outline)
{
    SIZE sz;
    TEXTMETRICA tm;
    int x, y, n = (int)strlen(s), saved = SaveDC(dc), pass;
    SelectObject(dc, font);
    ui_extent(dc, s, n, &sz);
    GetTextMetricsA(dc, &tm);
    x = (fmt & DT_CENTER) ? (r->left + r->right - sz.cx) / 2 : (fmt & DT_RIGHT) ? r->right - sz.cx - outline : r->left + outline;
    y = (r->top + r->bottom - tm.tmHeight) / 2;
    SetBkMode(dc, TRANSPARENT);
    for (pass = 0; pass < 2; pass++) {                 /* the shadow, then the letters */
        int ox = pass ? 0 : outline + outline / 2, oy = pass ? 0 : outline + outline / 2;
        LOGBRUSH lb;
        HPEN pen;
        HBRUSH br = CreateSolidBrush(pass ? fill_c : UI_RED);
        HGDIOBJ op, ob;
        lb.lbStyle = BS_SOLID; lb.lbColor = RGB(8, 6, 14); lb.lbHatch = 0;
        pen = ExtCreatePen(PS_GEOMETRIC | PS_SOLID | PS_JOIN_ROUND | PS_ENDCAP_ROUND, outline * 2, &lb, 0, NULL);
        op = SelectObject(dc, pen);
        ob = SelectObject(dc, br);
        BeginPath(dc);                                  /* the outline: stroked wide, then filled over */
        ui_textout(dc, x + ox, y + oy, s, n);
        EndPath(dc);
        StrokePath(dc);
        BeginPath(dc);
        ui_textout(dc, x + ox, y + oy, s, n);
        EndPath(dc);
        SetPolyFillMode(dc, WINDING);
        FillPath(dc);
        SelectObject(dc, op); SelectObject(dc, ob);
        DeleteObject(pen); DeleteObject(br);
    }
    RestoreDC(dc, saved);
}

void ui_art_panel(HDC dc, const UiFonts *f, const RECT *r, HICON icon, const char *name, const char *const *lines,
                  int nlines)
{
    /* The front cover: colour panels split by white diagonals around a dark diamond, the VS badge on it. */
    static const COLORREF PANEL_C[5] = { RGB(250, 206, 24), RGB(46, 150, 58), RGB(206, 28, 120), RGB(32, 96, 214),
                                         RGB(226, 36, 40) };
    int w = r->right - r->left, h = r->bottom - r->top, saved = SaveDC(dc), i, cx, cy, d, slant = w / 3;
    int cell = ui_px(f, 9);
    POINT p[6];
    IntersectClipRect(dc, r->left, r->top, r->right, r->bottom);
    {   /* the slanted left edge: the page shows through to the left of it */
        POINT clip[4];
        HRGN rg;
        clip[0].x = r->left + slant / 3; clip[0].y = r->top;
        clip[1].x = r->right; clip[1].y = r->top;
        clip[2].x = r->right; clip[2].y = r->bottom;
        clip[3].x = r->left; clip[3].y = r->bottom;
        rg = CreatePolygonRgn(clip, 4, WINDING);
        ExtSelectClipRgn(dc, rg, RGN_AND);
        DeleteObject(rg);
    }
    /* five bands running down to the left */
    for (i = 0; i < 5; i++) {
        int y0 = r->top - slant + (h + slant * 2) * i / 5, y1 = r->top - slant + (h + slant * 2) * (i + 1) / 5;
        p[0].x = r->left - w; p[0].y = y0 + slant * 2;
        p[1].x = r->right + w; p[1].y = y0 - slant * 2;
        p[2].x = r->right + w; p[2].y = y1 - slant * 2;
        p[3].x = r->left - w; p[3].y = y1 + slant * 2;
        comic_poly(dc, p, 4, PANEL_C[i], cell, i & 1, 1);
        thick_line(dc, p[0].x, p[0].y, p[1].x, p[1].y, ui_px(f, 5), UI_WHITE);
    }
    /* the dark diamond in the middle, with the back cover's rings in it */
    cx = r->left + w / 2 + slant / 6; cy = r->top + h * (name ? 36 : 50) / 100; d = w * 62 / 100;
    p[0].x = cx; p[0].y = cy - d; p[1].x = cx + d; p[1].y = cy; p[2].x = cx; p[2].y = cy + d; p[3].x = cx - d; p[3].y = cy;
    {
        HRGN rg = CreatePolygonRgn(p, 4, WINDING);
        HBRUSH b = CreateSolidBrush(RGB(40, 22, 110));
        int inner = SaveDC(dc), k;
        FillRgn(dc, rg, b);
        ExtSelectClipRgn(dc, rg, RGN_AND);
        SelectObject(dc, GetStockObject(NULL_BRUSH));
        for (k = 1; k <= 7; k++) {
            int rad = d * k / 6;
            HPEN pen = CreatePen(PS_SOLID, ui_px(f, 4), lerp(RGB(84, 56, 190), RGB(40, 22, 110), k, 9));
            HGDIOBJ o = SelectObject(dc, pen);
            Ellipse(dc, cx - rad, cy - rad, cx + rad, cy + rad);
            SelectObject(dc, o);
            DeleteObject(pen);
        }
        RestoreDC(dc, inner);
        DeleteObject(b);
        DeleteObject(rg);
    }
    {   /* its white edge */
        HPEN pen = CreatePen(PS_SOLID, ui_px(f, 6), UI_WHITE);
        HGDIOBJ op = SelectObject(dc, pen), ob = SelectObject(dc, GetStockObject(NULL_BRUSH));
        p[4] = p[0];
        Polyline(dc, p, 5);
        SelectObject(dc, op); SelectObject(dc, ob);
        DeleteObject(pen);
    }
    /* the VS badge */
    if (icon) {
        int s = w * 58 / 100;
        DrawIconEx(dc, cx - s / 2, cy - s / 2, icon, s, s, 0, NULL, DI_NORMAL);
    }
    RestoreDC(dc, saved);
    saved = SaveDC(dc);
    IntersectClipRect(dc, r->left, r->top, r->right, r->bottom);
    /* the name and the lines under it, on a dark plate (none without a name) */
    if (name) {
        RECT plate, t;
        int y = r->top + h * 68 / 100, k;
        SetRect(&plate, r->left + slant / 6, y, r->right - ui_px(f, 10), y + ui_px(f, 54) + nlines * ui_px(f, 18));
        ui_round(dc, &plate, ui_px(f, 12), RGB(8, 8, 24), UI_WHITE, ui_px(f, 3));
        SetRect(&t, plate.left, plate.top + ui_px(f, 6), plate.right, plate.top + ui_px(f, 44));
        ui_comic_text(dc, f->art, UI_YELLOW, &t, name, DT_CENTER, ui_px(f, 2));
        for (k = 0; k < nlines; k++) {
            SetRect(&t, plate.left, plate.top + ui_px(f, 44) + k * ui_px(f, 18), plate.right,
                    plate.top + ui_px(f, 62) + k * ui_px(f, 18));
            ui_text(dc, f->fine, UI_TEXT, &t, lines[k], DT_CENTER | DT_VCENTER | DT_SINGLELINE);
        }
    }
    RestoreDC(dc, saved);
    /* the slanted edge line */
    thick_line(dc, r->left + slant / 3, r->top, r->left, r->bottom, ui_px(f, 5), UI_WHITE);
}

void ui_round(HDC dc, const RECT *r, int radius, COLORREF fill_c, COLORREF edge, int edge_w)
{
    HBRUSH br = CreateSolidBrush(fill_c);
    HPEN pen = CreatePen(PS_SOLID, edge_w > 0 ? edge_w : 1, edge_w > 0 ? edge : fill_c);
    HGDIOBJ ob = SelectObject(dc, br), op = SelectObject(dc, pen);
    RoundRect(dc, r->left, r->top, r->right, r->bottom, radius * 2, radius * 2);
    SelectObject(dc, ob);
    SelectObject(dc, op);
    DeleteObject(br);
    DeleteObject(pen);
}

void ui_text(HDC dc, HFONT font, COLORREF color, const RECT *r, const char *s, UINT fmt)
{
    RECT t = *r;
    HGDIOBJ o = SelectObject(dc, font);
    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, color);
    ui_drawtext(dc, s, -1, &t, fmt | DT_NOPREFIX);
    SelectObject(dc, o);
}

void ui_heading(HDC dc, HFONT font, COLORREF color, const RECT *r, const char *s, UINT fmt, int shadow)
{
    RECT t = *r;
    if (shadow > 0) {
        OffsetRect(&t, shadow, shadow);
        ui_text(dc, font, UI_SHADOW, &t, s, fmt);
        t = *r;
    }
    ui_text(dc, font, color, &t, s, fmt);
}

int ui_text_w(HDC dc, HFONT font, const char *s)
{
    SIZE sz;
    HGDIOBJ o = SelectObject(dc, font);
    ui_extent(dc, s, (int)strlen(s), &sz);
    SelectObject(dc, o);
    return sz.cx;
}

/* Spaced-out caps, as the guide sets its labels. DrawText does not allow for the extra spacing when it aligns, so the
 * line is placed here: one line, centred vertically, aligned by fmt's DT_LEFT / DT_CENTER / DT_RIGHT. */
static int spaced_w(HDC dc, HFONT font, const char *s, int extra)
{
    SIZE sz;
    HGDIOBJ o = SelectObject(dc, font);
    int old = SetTextCharacterExtra(dc, extra), n = (int)strlen(s);
    ui_extent(dc, s, n, &sz);
    SetTextCharacterExtra(dc, old);
    SelectObject(dc, o);
    return sz.cx - (n > 0 ? extra : 0);                 /* no spacing after the last letter */
}

static void spaced(HDC dc, HFONT font, COLORREF color, const RECT *r, const char *s, UINT fmt, int extra)
{
    TEXTMETRICA tm;
    HGDIOBJ o;
    int old, w = spaced_w(dc, font, s, extra), x, y;
    x = (fmt & DT_CENTER) ? (r->left + r->right - w) / 2 : (fmt & DT_RIGHT) ? r->right - w : r->left;
    o = SelectObject(dc, font);
    GetTextMetricsA(dc, &tm);
    y = (r->top + r->bottom - tm.tmHeight) / 2;
    old = SetTextCharacterExtra(dc, extra);
    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, color);
    ui_textout(dc, x, y, s, (int)strlen(s));
    SetTextCharacterExtra(dc, old);
    SelectObject(dc, o);
}

void ui_header(HDC dc, const UiFonts *f, const RECT *band, const char *strip_text, const char *title,
               const char *const *tabs, int ntabs, int active, int hover, RECT *tab_rects)
{
    RECT strip, t;
    int x, i, sh = ui_px(f, 24), ex = ui_px(f, 3), tab_pad, gap = ui_px(f, 8);
    /* the white strip, its type in red at the right */
    SetRect(&strip, band->left - ui_px(f, 44), band->top, band->right + ui_px(f, 44), band->top + sh);
    fill(dc, &strip, UI_STRIP);
    for (i = 0; i < 3; i++) {                          /* red slashes at the strip's left end */
        POINT p[4];
        HBRUSH b = CreateSolidBrush(i == 1 ? UI_PANEL : UI_RED);
        HPEN pen = CreatePen(PS_SOLID, 1, i == 1 ? UI_PANEL : UI_RED);
        HGDIOBJ ob = SelectObject(dc, b), op = SelectObject(dc, pen);
        int x0 = band->left + i * ui_px(f, 22);
        p[0].x = x0 + ui_px(f, 12); p[0].y = strip.top;
        p[1].x = x0 + ui_px(f, 26); p[1].y = strip.top;
        p[2].x = x0 + ui_px(f, 14); p[2].y = strip.bottom;
        p[3].x = x0; p[3].y = strip.bottom;
        Polygon(dc, p, 4);
        SelectObject(dc, ob); SelectObject(dc, op);
        DeleteObject(b); DeleteObject(pen);
    }
    SetRect(&t, band->left, strip.top, band->right, strip.bottom);
    spaced(dc, f->strip, UI_RED, &t, strip_text, DT_RIGHT | DT_VCENTER | DT_SINGLELINE, ex);
    /* the title: outlined comic type, yellow on a red shadow */
    SetRect(&t, band->left, strip.bottom + ui_px(f, 4), band->right, band->bottom);
    ui_comic_text(dc, f->title, UI_YELLOW, &t, title, DT_LEFT, ui_px(f, 3));
    if (!tabs)
        return;
    x = t.left + ui_text_w(dc, f->title, title) + ui_px(f, 40);
    {   /* too many tabs for the band: less room around and between the letters; then nearer the title, closer together */
        int pad = ui_px(f, 34), total = 0;
        for (i = 0; i < ntabs; i++) total += spaced_w(dc, f->head, tabs[i], ex) + pad + ui_px(f, 8);
        if (x + total > band->right) {
            ex = ui_px(f, 1);
            pad = ui_px(f, 18);
            for (total = 0, i = 0; i < ntabs; i++) total += spaced_w(dc, f->head, tabs[i], ex) + pad + ui_px(f, 8);
            if (x + total > band->right) {
                ex = 0;
                pad = ui_px(f, 12);
                gap = ui_px(f, 4);
                x = t.left + ui_text_w(dc, f->title, title) + ui_px(f, 14);
                for (total = 0, i = 0; i < ntabs; i++) total += spaced_w(dc, f->head, tabs[i], ex) + pad + gap;
                if (ntabs && x + total - gap > band->right) {          /* a wide typeface: what is left around the letters */
                    pad -= (x + total - gap - band->right + ntabs - 1) / ntabs;
                    if (pad < ui_px(f, 4)) pad = ui_px(f, 4);
                }
            }
        }
        tab_pad = pad;
    }
    for (i = 0; i < ntabs; i++) {
        int w = spaced_w(dc, f->head, tabs[i], ex) + tab_pad;
        RECT tr;
        SetRect(&tr, x, t.top + (t.bottom - t.top) / 2 - ui_px(f, 17), x + w, t.top + (t.bottom - t.top) / 2 + ui_px(f, 17));
        if (i == active)
            ui_round(dc, &tr, ui_px(f, 10), UI_PANEL, UI_EDGE, ui_px(f, 2));
        else
            ui_round(dc, &tr, ui_px(f, 10), i == hover ? UI_BOX_HOT : UI_BOX, i == hover ? UI_EDGE : UI_BOX_EDGE, 1);
        spaced(dc, f->head, i == active ? UI_YELLOW : (i == hover ? UI_WHITE : UI_DIM), &tr, tabs[i],
               DT_CENTER | DT_VCENTER | DT_SINGLELINE, ex);
        if (tab_rects) tab_rects[i] = tr;
        x += w + gap;
    }
}

void ui_section(HDC dc, const UiFonts *f, const RECT *row, const char *text)
{
    RECT tab;
    HPEN pen;
    HGDIOBJ o;
    int ex = ui_px(f, 3), w = spaced_w(dc, f->head, text, ex) + ui_px(f, 30), mid;
    SetRect(&tab, row->left, row->top + ui_px(f, 2), row->left + w, row->bottom - ui_px(f, 2));
    ui_round(dc, &tab, ui_px(f, 9), UI_PANEL, UI_EDGE, ui_px(f, 2));
    spaced(dc, f->head, UI_YELLOW, &tab, text, DT_CENTER | DT_VCENTER | DT_SINGLELINE, ex);
    mid = (tab.top + tab.bottom) / 2;
    pen = CreatePen(PS_SOLID, ui_px(f, 2) > 0 ? ui_px(f, 2) : 1, UI_EDGE);
    o = SelectObject(dc, pen);
    MoveToEx(dc, tab.right + ui_px(f, 8), mid, NULL);
    LineTo(dc, row->right, mid);
    SelectObject(dc, o);
    DeleteObject(pen);
}

static void tri(HDC dc, int cx, int cy, int s, int dir, COLORREF c)
{
    POINT p[3];
    HBRUSH b = CreateSolidBrush(c);
    HPEN pen = CreatePen(PS_SOLID, 1, c);
    HGDIOBJ ob = SelectObject(dc, b), op = SelectObject(dc, pen);
    p[0].x = cx + dir * s; p[0].y = cy;
    p[1].x = cx - dir * s; p[1].y = cy - s;
    p[2].x = cx - dir * s; p[2].y = cy + s;
    Polygon(dc, p, 3);
    SelectObject(dc, ob); SelectObject(dc, op);
    DeleteObject(b); DeleteObject(pen);
}

void ui_option_row(HDC dc, const UiFonts *f, const RECT *row, const char *label, const char *value,
                   int selected, int hover, int disabled, RECT *left, RECT *right)
{
    RECT lr = *row, box, l, rr, v;
    int bw = (row->right - row->left) * 42 / 100, a;
    COLORREF lab = disabled ? UI_DIM : (selected ? UI_WHITE : UI_TEXT);
    ui_round(dc, row, ui_px(f, 9), selected ? UI_BOX_HOT : (hover ? RGB(11, 15, 42) : UI_BOX),
             selected ? UI_YELLOW : (hover ? UI_EDGE : UI_BOX_EDGE), selected ? ui_px(f, 2) : 1);
    lr.left += ui_px(f, 16);
    lr.right = row->right - bw - ui_px(f, 8);
    ui_text(dc, f->body, lab, &lr, label, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
    SetRect(&box, row->right - bw, row->top + ui_px(f, 4), row->right - ui_px(f, 5), row->bottom - ui_px(f, 4));
    ui_round(dc, &box, ui_px(f, 7), disabled ? UI_BOX : (selected || hover ? UI_PANEL_HOT : UI_PANEL),
             disabled ? UI_BOX_EDGE : UI_EDGE, 1);
    a = box.bottom - box.top;
    SetRect(&l, box.left, box.top, box.left + a, box.bottom);
    SetRect(&rr, box.right - a, box.top, box.right, box.bottom);
    if (!disabled) {
        tri(dc, (l.left + l.right) / 2, (l.top + l.bottom) / 2, ui_px(f, 5), -1, selected || hover ? UI_YELLOW : UI_EDGE);
        tri(dc, (rr.left + rr.right) / 2, (rr.top + rr.bottom) / 2, ui_px(f, 5), 1, selected || hover ? UI_YELLOW : UI_EDGE);
    }
    SetRect(&v, l.right, box.top, rr.left, box.bottom);
    ui_text(dc, f->key, disabled ? UI_DIM : UI_WHITE, &v, value, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
    if (disabled) { SetRectEmpty(&l); SetRectEmpty(&rr); }
    if (left) *left = l;
    if (right) *right = rr;
}

/* The font for a button's text in "room" pixels: closer letters first, then the smaller fonts. */
static HFONT button_font(HDC dc, const UiFonts *f, const char *text, int room, int *ex)
{
    *ex = ui_px(f, 2);
    if (spaced_w(dc, f->head, text, *ex) <= room) return f->head;
    *ex = 0;
    if (spaced_w(dc, f->head, text, 0) <= room) return f->head;
    return spaced_w(dc, f->body, text, 0) <= room ? f->body : f->fine;
}

void ui_button(HDC dc, const UiFonts *f, const RECT *r, const char *text, int primary, int selected, int hover)
{
    int ex;
    HFONT font = button_font(dc, f, text, r->right - r->left - ui_px(f, 16), &ex);
    COLORREF fill_c = primary ? (hover || selected ? UI_RED_HOT : UI_RED) : (hover || selected ? UI_PANEL_HOT : UI_PANEL);
    COLORREF edge = selected ? UI_YELLOW : (hover ? UI_WHITE : (primary ? RGB(255, 150, 150) : UI_EDGE));
    ui_round(dc, r, ui_px(f, 10), fill_c, edge, ui_px(f, 2));
    spaced(dc, font, primary ? UI_WHITE : (hover || selected ? UI_YELLOW : UI_WHITE), r, text,
           DT_CENTER | DT_VCENTER | DT_SINGLELINE, ex);
}

/* ---- button prompts ------------------------------------------------------------------------------------------ */
static void pen_line(HDC dc, int x0, int y0, int x1, int y1) { MoveToEx(dc, x0, y0, NULL); LineTo(dc, x1, y1); }

/* A face button: a dark disc, its ring and mark in the pad's colours. k: 0 bottom, 1 right, 2 left, 3 top. */
static void face(HDC dc, const UiFonts *f, int cx, int cy, int rad, int k, int style)
{
    static const COLORREF XB[4] = { RGB(96, 200, 72), RGB(236, 64, 56), RGB(64, 150, 255), RGB(255, 206, 36) };
    static const COLORREF PS[4] = { RGB(124, 178, 232), RGB(255, 102, 102), RGB(255, 105, 240), RGB(64, 224, 176) };
    static const char XL[4] = { 'A', 'B', 'X', 'Y' }, NL[4] = { 'B', 'A', 'Y', 'X' };   /* Nintendo: by place too */
    int ps = style == PR_PS4 || style == PR_PS5, nin = style == PR_NINTENDO, retro = style == PR_RETRO;
    COLORREF c = ps ? PS[k] : nin || retro ? RGB(236, 238, 246) : XB[k];
    int lw = ui_px(f, 2) > 1 ? ui_px(f, 2) : 1;
    HBRUSH br = CreateSolidBrush(RGB(14, 14, 22));
    HPEN pen = CreatePen(PS_SOLID, lw, c);
    HGDIOBJ ob = SelectObject(dc, br), op = SelectObject(dc, pen);
    Ellipse(dc, cx - rad, cy - rad, cx + rad + 1, cy + rad + 1);
    SelectObject(dc, ob); SelectObject(dc, op);
    DeleteObject(br); DeleteObject(pen);
    if (ps) {                                       /* the shapes, drawn: no font has them all */
        int s = rad * 45 / 100, w = rad / 5 > 1 ? rad / 5 : 1;
        HPEN mp = CreatePen(PS_SOLID, w, c);
        HGDIOBJ mo = SelectObject(dc, mp), mb = SelectObject(dc, GetStockObject(NULL_BRUSH));
        if (k == 0) { pen_line(dc, cx - s, cy - s, cx + s, cy + s); pen_line(dc, cx - s, cy + s, cx + s, cy - s); }
        else if (k == 1) Ellipse(dc, cx - s, cy - s, cx + s + 1, cy + s + 1);
        else if (k == 2) Rectangle(dc, cx - s * 9 / 10, cy - s * 9 / 10, cx + s * 9 / 10 + 1, cy + s * 9 / 10 + 1);
        else { POINT t[4] = { { cx, cy - s }, { cx + s, cy + s * 7 / 10 }, { cx - s, cy + s * 7 / 10 }, { cx, cy - s } }; Polyline(dc, t, 4); }
        SelectObject(dc, mo); SelectObject(dc, mb);
        DeleteObject(mp);
    } else {
        RECT t;
        char s[2] = { nin ? NL[k] : XL[k], 0 };
        SetRect(&t, cx - rad, cy - rad, cx + rad + 1, cy + rad + 1);
        ui_text(dc, rad > ui_px(f, 9) ? f->head : f->key, c, &t, s, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
    }
}

/* A pill with a word in it (LB, L1, ZL, OPTIONS, +), or a key cap (light, dark letters). */
static int pill(HDC dc, const UiFonts *f, int x, int cy, int h, const char *text, int key, int draw)
{
    HFONT font = h >= ui_px(f, 22) ? f->key : f->fine;
    HGDIOBJ of = SelectObject(dc, font);
    SIZE sz;
    int w;
    ui_extent(dc, text, (int)strlen(text), &sz);
    SelectObject(dc, of);
    w = sz.cx + h * 6 / 10;
    if (w < h) w = h;
    if (draw) {
        RECT r;
        SetRect(&r, x, cy - h / 2, x + w, cy - h / 2 + h);
        ui_round(dc, &r, h / 3, key ? RGB(222, 228, 244) : RGB(14, 14, 22), key ? RGB(150, 160, 200) : UI_EDGE, 1);
        ui_text(dc, font, key ? RGB(14, 18, 44) : UI_WHITE, &r, text, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
    }
    return w;
}

int ui_face_swap;

/* What a pad of this style calls a bumper, trigger, START or BACK; NULL for anything else. */
const char *ui_prompt_word(const char *tok, int style)
{
    static const char *const NAME[] = { "LB", "RB", "LT", "RT", "START", "BACK", "DPAD" };
    static const char *const XBW[] = { "LB", "RB", "LT", "RT", "MENU", "VIEW", "D-PAD" };
    static const char *const PSW[] = { "L1", "R1", "L2", "R2", "OPTIONS", "SHARE", "D-PAD" };
    static const char *const REW[] = { "L1", "R1", "L2", "R2", "START", "SELECT", "D-PAD" };
    static const char *const NIW[] = { "L", "R", "ZL", "ZR", "+", "-", "D-PAD" };
    int k;
    for (k = 0; k < 7; k++)
        if (!strcmp(tok, NAME[k])) {
            if (k == 5 && style == PR_PS5) return "CREATE";
            return style == PR_RETRO ? REW[k] : style == PR_NINTENDO ? NIW[k] : style == PR_PS4 || style == PR_PS5 ? PSW[k] : XBW[k];
        }
    return NULL;
}

int ui_prompt_icon(HDC dc, const UiFonts *f, int x, int cy, int h, const char *tok, int style, int draw)
{
    const char *w;
    int k;
    if (!strncmp(tok, "k:", 2)) return pill(dc, f, x, cy, h, tok + 2, 1, draw);
    if (style == PR_KEYS) style = PR_XBOX;          /* a pad's button with the keyboard in use: the Xbox one */
    if (tok[0] && !tok[1] && strchr("ABXY", tok[0])) {
        k = tok[0] == 'A' ? 0 : tok[0] == 'B' ? 1 : tok[0] == 'X' ? 2 : 3;
        if ((ui_face_swap & 1) && k < 2) k ^= 1;       /* swapped: the button pressed for it */
        if ((ui_face_swap & 2) && k >= 2) k = 5 - k;
        if (draw) face(dc, f, x + h / 2, cy, h / 2, k, style);
        return h;
    }
    if ((w = ui_prompt_word(tok, style)) != NULL) return pill(dc, f, x, cy, h, w, 0, draw);
    return pill(dc, f, x, cy, h, tok, 0, draw);     /* anything else: its own word */
}

/* One piece of prompt text: a run of words, or an icon ({...}). */
typedef struct { const char *p; int n, icon, w; } Piece;

void ui_prompt_text(HDC dc, const UiFonts *f, HFONT font, COLORREF color, const RECT *r, const char *s, UINT fmt, int style)
{
    Piece pc[160];
    int np = 0, i, lh, ih, sp, maxw = r->right - r->left, lines = 0, y;
    int ls[40], le[40], lw[40];                     /* each line's first and end piece, and width */
    TEXTMETRICA tm;
    HGDIOBJ of = SelectObject(dc, font);
    char tok[32];
    GetTextMetricsA(dc, &tm);
    lh = tm.tmHeight; ih = lh * 11 / 10; if (ih < ui_px(f, 14)) ih = ui_px(f, 14);
    if (ih > lh) lh = ih + ui_px(f, 2);
    { SIZE z; ui_extent(dc, " ", 1, &z); sp = z.cx; }
    /* the pieces: words (with the spaces after them) and icons */
    while (*s && np < 160) {
        const char *e;
        if (*s == '{' && (e = strchr(s, '}')) != NULL && e - s - 1 > 0 && e - s - 1 < (int)sizeof tok) {
            memcpy(tok, s + 1, (size_t)(e - s - 1)); tok[e - s - 1] = 0;
            pc[np].p = s + 1; pc[np].n = (int)(e - s - 1); pc[np].icon = 1;
            pc[np].w = ui_prompt_icon(dc, f, 0, 0, ih, tok, style, 0);
            SelectObject(dc, font);
            np++; s = e + 1;
            continue;
        }
        e = s;
        while (*e && *e != '{' && *e != ' ' && *e != '\n') e++;
        while (*e == ' ') e++;
        if (e == s) e = s + 1;                      /* a lone '{' or a new line */
        {
            SIZE z;
            ui_extent(dc, s, (int)(e - s), &z);
            pc[np].p = s; pc[np].n = (int)(e - s); pc[np].icon = 0; pc[np].w = z.cx;
        }
        np++; s = e;
    }
    /* the lines */
    for (i = 0; i < np && lines < 40; ) {
        int w = 0, j = i;
        while (j < np) {
            int add = pc[j].w + (pc[j].icon ? sp / 2 : 0);
            if (!pc[j].icon && pc[j].n == 1 && pc[j].p[0] == '\n') { j++; break; }
            if ((fmt & DT_WORDBREAK) && w + add > maxw && j > i) break;
            w += add; j++;
        }
        ls[lines] = i; le[lines] = j; lw[lines] = w; lines++;
        i = j;
    }
    y = r->top;
    if (fmt & DT_VCENTER) y = (r->top + r->bottom - lines * lh) / 2;
    for (i = 0; i < lines; i++, y += lh) {
        int x = r->left, j, cy = y + lh / 2;
        if (y + lh > r->bottom + lh / 3 && i) break;
        if (fmt & DT_CENTER) x = r->left + (maxw - lw[i]) / 2;
        else if (fmt & DT_RIGHT) x = r->right - lw[i];
        for (j = ls[i]; j < le[i]; j++) {
            if (pc[j].icon) {
                memcpy(tok, pc[j].p, (size_t)pc[j].n); tok[pc[j].n] = 0;
                ui_prompt_icon(dc, f, x, cy, ih, tok, style, 1);
                SelectObject(dc, font);
                x += pc[j].w + sp / 2;
            } else if (!(pc[j].n == 1 && pc[j].p[0] == '\n')) {
                RECT t;
                SetRect(&t, x, y, x + pc[j].w + 2, y + lh);
                SetBkMode(dc, TRANSPARENT);
                SetTextColor(dc, color);
                ui_drawtext(dc, pc[j].p, pc[j].n, &t, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX | DT_NOCLIP);
                x += pc[j].w;
            }
        }
    }
    SelectObject(dc, of);
}

/* One button's icon, or two held together ("BACK+Y") with a plus between them: the width, and drawn if draw. */
static int combo_icon(HDC dc, const UiFonts *f, int x, int cy, int h, const char *tok, int style, int draw)
{
    const char *plus = strchr(tok, '+');
    char a[12];
    int w, gap = h / 5 > 2 ? h / 5 : 2, arm = h / 6 > 2 ? h / 6 : 2, t = h / 12 > 1 ? h / 12 : 1;
    if (!plus) return ui_prompt_icon(dc, f, x, cy, h, tok, style, draw);
    snprintf(a, sizeof a, "%.*s", (int)(plus - tok), tok);
    w = ui_prompt_icon(dc, f, x, cy, h, a, style, draw) + gap;
    if (draw) {
        RECT r;
        HBRUSH br = CreateSolidBrush(UI_WHITE);
        SetRect(&r, x + w, cy - t, x + w + 2 * arm, cy + t); FillRect(dc, &r, br);
        SetRect(&r, x + w + arm - t, cy - arm, x + w + arm + t, cy + arm); FillRect(dc, &r, br);
        DeleteObject(br);
    }
    w += 2 * arm + gap;
    return w + ui_prompt_icon(dc, f, x + w, cy, h, plus + 1, style, draw);
}

/* ui_button with a pad button's icon (or two, "BACK+Y") before its text, centred together; the keyboard: none. */
void ui_button_glyph(HDC dc, const UiFonts *f, const RECT *r, const char *text, const char *tok, int style, int primary,
                     int selected, int hover)
{
    int ex, h = (r->bottom - r->top) * 6 / 10, gap = ui_px(f, 10), iw, tw, w, x;
    HFONT font;
    RECT t = *r;
    if (style == PR_KEYS || !tok || !tok[0]) { ui_button(dc, f, r, text, primary, selected, hover); return; }
    iw = combo_icon(dc, f, 0, 0, h, tok, style, 0);
    font = button_font(dc, f, text, r->right - r->left - ui_px(f, 16) - iw - gap, &ex);
    tw = spaced_w(dc, font, text, ex); w = iw + gap + tw; x = (r->left + r->right - w) / 2;
    ui_button(dc, f, r, "", primary, selected, hover);
    combo_icon(dc, f, x, (r->top + r->bottom) / 2, h, tok, style, 1);
    t.left = x + iw + gap;
    spaced(dc, font, primary ? UI_WHITE : (hover || selected ? UI_YELLOW : UI_WHITE), &t, text, DT_LEFT | DT_VCENTER | DT_SINGLELINE, ex);
}

void ui_progress(HDC dc, const UiFonts *f, const RECT *r, int permille, const char *text)
{
    RECT fill_r = *r, t = *r;
    ui_round(dc, r, ui_px(f, 8), UI_BOX, UI_EDGE, ui_px(f, 2));
    if (permille > 0) {
        int inner = ui_px(f, 3);
        InflateRect(&fill_r, -inner, -inner);
        fill_r.right = fill_r.left + (int)((long long)(fill_r.right - fill_r.left) * (permille > 1000 ? 1000 : permille) / 1000);
        if (fill_r.right > fill_r.left + ui_px(f, 6))
            ui_round(dc, &fill_r, ui_px(f, 6), UI_RED, UI_RED, 0);
    }
    InflateRect(&t, -ui_px(f, 12), 0);
    ui_text(dc, f->body, UI_WHITE, &t, text, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
}

int ui_note_box(HDC dc, const UiFonts *f, const RECT *r, const char *text)
{
    RECT t = *r, m;
    int pad = ui_px(f, 14), h;
    InflateRect(&t, -pad, 0);
    m = t;
    {
        HGDIOBJ o = SelectObject(dc, f->body);
        ui_drawtext(dc, text, -1, &m, DT_LEFT | DT_WORDBREAK | DT_CALCRECT | DT_NOPREFIX);
        SelectObject(dc, o);
    }
    h = (m.bottom - m.top) + pad * 2 * 3 / 4;
    {
        RECT box = *r;
        box.bottom = box.top + h;
        ui_round(dc, &box, ui_px(f, 12), UI_BOX, UI_EDGE, ui_px(f, 2));
        t.top = box.top + pad * 3 / 4;
        t.bottom = box.bottom;
        ui_text(dc, f->body, UI_TEXT, &t, text, DT_LEFT | DT_WORDBREAK);
    }
    return h;
}

void ui_key_slot(HDC dc, const UiFonts *f, const RECT *r, const char *name, int selected, int listening, int hover)
{
    COLORREF fill_c = listening ? RGB(70, 10, 12) : (selected ? UI_PANEL_HOT : (hover ? UI_BOX_HOT : UI_BOX));
    COLORREF edge = listening ? UI_RED_HOT : (selected ? UI_YELLOW : (hover ? UI_EDGE : UI_BOX_EDGE));
    ui_round(dc, r, ui_px(f, 7), fill_c, edge, selected || listening ? ui_px(f, 2) : 1);
    if (listening)
        ui_text(dc, f->fine, UI_YELLOW, r, "Press a key", DT_CENTER | DT_VCENTER | DT_SINGLELINE);
    else if (!name || !name[0])
        ui_text(dc, f->fine, UI_DIM, r, "-", DT_CENTER | DT_VCENTER | DT_SINGLELINE);
    else
        ui_text(dc, f->key, UI_WHITE, r, name, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
}
