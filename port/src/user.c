/* user.c - windows for the game's menus, panel and room on Linux and Android (port_user.h): each has a picture in
 * memory, and window.c lays them over the game with the graphics card. One lock guards the lists; a window's own
 * procedure always runs on window.c's thread, as Windows runs it on the thread that made it. */
#include <windows.h>
#include <ctype.h>
#include <pthread.h>
#include <SDL3/SDL.h>
#include "share.h"

typedef struct Cls { struct Cls *next; char name[48]; WNDPROC proc; } Cls;
typedef struct Wnd {
    struct Wnd *parent;                                /* or the owner, of a popup */
    char cls[48], text[512];
    WNDPROC proc;
    DWORD style, ex;
    int x, y, w, h, id, dirty, alive;                  /* x, y: from the parent's corner for a child, else on the screen */
    LONG_PTR user;
    unsigned uid, version;
    uint32_t *px; int pw, ph;
    HDC paint; HBITMAP pbm; uint32_t *pbits; int bw, bh;
    HFONT font; int limit, track; char hint[48];
} Wnd;
typedef struct { Wnd *w; UINT_PTR id; UINT ms; Uint64 due; } Timer;
#define MAXW 32
static Wnd *s_z[MAXW]; static int s_nz;                /* bottom first */
static Cls *s_cls;
static Timer s_timer[16];
static MSG s_q[256]; static unsigned s_qr, s_qw;
static pthread_mutex_t s_mx;
static pthread_once_t s_once = PTHREAD_ONCE_INIT;
static Wnd *s_focus, *s_over, s_game;
static Wnd *s_root;                                    /* the room's window: it is the real one, whole */
static Wnd *s_child; static Share *s_child_sh;         /* a game in it (share.h) */
static int s_quit;
static unsigned s_uid;
static int s_sw = 640, s_sh = 480, s_vis = 1, s_changed;
static HCURSOR s_cursor; static int s_cursor_set;
extern void port_window_wake(void);
static void init(void)
{
    pthread_mutexattr_t a;
    pthread_mutexattr_init(&a); pthread_mutexattr_settype(&a, PTHREAD_MUTEX_RECURSIVE); pthread_mutex_init(&s_mx, &a);
    s_game.alive = 1; s_game.style = WS_VISIBLE; strcpy(s_game.cls, "XboxFb");
}
void port_ui_lock(void) { pthread_once(&s_once, init); pthread_mutex_lock(&s_mx); }
void port_ui_unlock(void) { pthread_mutex_unlock(&s_mx); }
#define L port_ui_lock()
#define U port_ui_unlock()

HWND xbox_fb_window(void) { L; U; return (HWND)&s_game; }
static Wnd *W(HWND h)                                  /* a live window, or NULL */
{
    int i;
    if ((Wnd *)h == &s_game) return &s_game;
    for (i = 0; i < s_nz; i++) if (s_z[i] == (Wnd *)h) return s_z[i];
    return NULL;
}
static void origin(const Wnd *w, int *x, int *y)
{
    *x = w->x; *y = w->y;
    while (w->style & WS_CHILD && w->parent) { w = w->parent; *x += w->x; *y += w->y; }
}
static int shown(const Wnd *w)
{
    if (!(w->style & WS_VISIBLE)) return 0;
    return w->style & WS_CHILD && w->parent ? shown(w->parent) : 1;
}

/* ---- classes and windows ---- */
static LRESULT CALLBACK edit_proc(HWND h, UINT m, WPARAM w, LPARAM l);
static WNDPROC cls_find(const char *n)
{
    Cls *c;
    if (!strcasecmp(n, "EDIT")) return edit_proc;
    for (c = s_cls; c; c = c->next) if (!strcasecmp(c->name, n)) return c->proc;
    return NULL;
}
WORD RegisterClassA(const WNDCLASSA *k)
{
    Cls *c;
    L;
    if (!cls_find(k->lpszClassName) && (c = (Cls *)calloc(1, sizeof *c)) != NULL) { snprintf(c->name, sizeof c->name, "%s", k->lpszClassName); c->proc = k->lpfnWndProc; c->next = s_cls; s_cls = c; }
    U;
    return 1;
}
WORD RegisterClassW(const WNDCLASSW *k)
{
    WNDCLASSA a; char n[48];
    memset(&a, 0, sizeof a); port_w2a(k->lpszClassName, n, sizeof n);
    a.lpfnWndProc = k->lpfnWndProc; a.lpszClassName = n;
    return RegisterClassA(&a);
}
HWND CreateWindowExA(DWORD ex, LPCSTR cls, LPCSTR text, DWORD style, int x, int y, int w, int h, HWND parent, HMENU id, HMODULE inst, void *param)
{
    Wnd *n; WNDPROC p;
    (void)inst; (void)param;
    L;
    p = cls_find(cls);
    if (!p || s_nz >= MAXW || !(n = (Wnd *)calloc(1, sizeof *n))) { U; return NULL; }
    n->parent = W(parent); n->proc = p; n->style = style; n->ex = ex; n->x = x; n->y = y; n->w = w > 0 ? w : 1; n->h = h > 0 ? h : 1;
    n->id = (int)(LONG_PTR)id; n->dirty = 1; n->alive = 1; n->uid = ++s_uid; n->limit = 400;
    snprintf(n->cls, sizeof n->cls, "%s", cls); snprintf(n->text, sizeof n->text, "%s", text ? text : "");
    if ((style & WS_OVERLAPPEDWINDOW) == WS_OVERLAPPEDWINDOW && !parent) {      /* the real window takes its size */
        extern void port_window_request(int w, int h, const char *title);
        s_root = n; n->x = n->y = 0;
        port_window_request(n->w, n->h, n->text);
        n->w = s_sw; n->h = s_sh;
    }
    s_z[s_nz++] = n; s_changed = 1;
    U;
    p((HWND)n, WM_CREATE, 0, 0);
    p((HWND)n, WM_SIZE, 0, MAKELPARAM(n->w, n->h));
    return (HWND)n;
}
HWND CreateWindowExW(DWORD ex, LPCWSTR cls, LPCWSTR text, DWORD style, int x, int y, int w, int h, HWND parent, HMENU id, HMODULE inst, void *param)
{
    char c[48], t[300] = "";
    port_w2a(cls, c, sizeof c); if (text) port_w2a(text, t, sizeof t);
    return CreateWindowExA(ex, c, t, style, x, y, w, h, parent, id, inst, param);
}
#define WM_PORT_DESTROY 0xBFFFu
static pthread_t s_ui; static volatile int s_ui_set;     /* the thread that hands out messages and paints (port_ui_tick) */
BOOL DestroyWindow(HWND h)
{
    Wnd *w; int i;
    if (s_ui_set && !pthread_equal(pthread_self(), s_ui)) {     /* it may be painting this window now: that thread takes it away */
        L; w = W(h); U;
        if (!w || w == &s_game || !PostMessageA(h, WM_PORT_DESTROY, 0, 0)) return FALSE;
        for (i = 0; i < 400; i++) { L; w = W(h); U; if (!w) return TRUE; Sleep(5); }
        return FALSE;
    }
    L;
    if (!(w = W(h)) || w == &s_game) { U; return FALSE; }
    U;
    w->proc(h, WM_DESTROY, 0, 0);
    L;
    for (i = s_nz - 1; i >= 0; i--) if (s_z[i]->parent == w) { HWND c = (HWND)s_z[i]; U; DestroyWindow(c); L; i = s_nz; }
    for (i = 0; i < s_nz; i++) if (s_z[i] == w) { memmove(s_z + i, s_z + i + 1, sizeof *s_z * (size_t)(s_nz - i - 1)); s_nz--; break; }
    for (i = 0; i < 16; i++) if (s_timer[i].w == w) s_timer[i].w = NULL;
    if (s_focus == w) s_focus = NULL;
    if (s_over == w) s_over = NULL;
    if (s_root == w) s_root = NULL;
    if (s_child == w) s_child = NULL;
    free(w->px);
    if (w->paint) { DeleteDC(w->paint); DeleteObject(w->pbm); }
    free(w); s_changed = 1;
    U;
    return TRUE;
}
LRESULT DefWindowProcA(HWND h, UINT m, WPARAM w, LPARAM l)
{
    (void)w; (void)l;
    if (m == WM_NCHITTEST) return HTCLIENT;
    if (m == WM_PAINT) { PAINTSTRUCT ps; BeginPaint(h, &ps); EndPaint(h, &ps); }
    if (m == WM_CLOSE) DestroyWindow(h);
    return 0;
}
LRESULT CallWindowProcA(WNDPROC p, HWND h, UINT m, WPARAM w, LPARAM l) { return p(h, m, w, l); }
LRESULT SendMessageA(HWND h, UINT m, WPARAM w, LPARAM l)
{
    Wnd *n; WNDPROC p;
    L; n = W(h); p = n && n != &s_game ? n->proc : NULL; U;
    return p ? p(h, m, w, l) : 0;
}
BOOL PostMessageA(HWND h, UINT m, WPARAM w, LPARAM l)
{
    int ok = 0;
    L;
    if (s_qw - s_qr < 256) { MSG *q = &s_q[s_qw++ & 255]; q->hwnd = h; q->message = m; q->wParam = w; q->lParam = l; ok = 1; }
    U;
    port_window_wake();
    return ok;
}
void PostQuitMessage(int code) { (void)code; s_quit = 1; }
/* window.c's loop hands the messages out, so a thread that runs its own loop only has to stay until the end. Without a
 * display (RECOMP_HEADLESS: the room's own bots) there is no such loop: this one does it. */
static int s_headless;
void port_ui_headless(void) { s_headless = 1; }
int port_ui_tick(void);
BOOL GetMessageA(MSG *m, HWND h, UINT a, UINT b) { (void)h; (void)a; (void)b; memset(m, 0, sizeof *m); while (!s_quit) { if (s_headless) port_ui_tick(); Sleep(s_headless ? 10 : 20); } return FALSE; }
static void vis(Wnd *w, int on)
{
    if (on) { if (!(w->style & WS_VISIBLE)) w->dirty = 1; w->style |= WS_VISIBLE; } else w->style &= ~WS_VISIBLE;
    s_changed = 1;
}
BOOL ShowWindow(HWND h, int cmd)
{
    Wnd *w; int was = 0;
    L;
    if ((w = W(h)) != NULL && w != &s_game) {
        was = (w->style & WS_VISIBLE) != 0; vis(w, cmd != SW_HIDE);
        if (cmd == SW_HIDE && s_focus == w) s_focus = NULL;
    }
    U;
    port_window_wake();
    return was;
}
BOOL IsWindow(HWND h) { int r; L; r = W(h) != NULL; U; return r; }
BOOL IsWindowVisible(HWND h) { Wnd *w; int r; L; w = W(h); r = w && shown(w); U; return r; }
BOOL IsIconic(HWND h) { (void)h; return !s_vis; }
BOOL SetWindowPos(HWND h, HWND after, int x, int y, int cw, int ch, UINT f)
{
    Wnd *w; int i, size = 0;
    L;
    if (!(w = W(h)) || w == &s_game) { U; return FALSE; }
    if (w == s_root) {                                 /* only full screen on and off come this way */
        extern void port_window_fullscreen(int on);
        if (f & SWP_FRAMECHANGED) port_window_fullscreen(!(w->style & WS_CAPTION));
        U;
        return TRUE;
    }
    if (!(f & SWP_NOMOVE) && (w->x != x || w->y != y)) { w->x = x; w->y = y; s_changed = 1; }
    if (!(f & SWP_NOSIZE) && (w->w != cw || w->h != ch)) { w->w = cw > 0 ? cw : 1; w->h = ch > 0 ? ch : 1; w->dirty = 1; size = 1; s_changed = 1; }
    if (f & SWP_SHOWWINDOW) vis(w, 1);
    if (f & SWP_HIDEWINDOW) vis(w, 0);
    if (!(f & SWP_NOZORDER)) for (i = 0; i < s_nz; i++) if (s_z[i] == w) {
        memmove(s_z + i, s_z + i + 1, sizeof *s_z * (size_t)(s_nz - i - 1));
        if (after == HWND_BOTTOM) { memmove(s_z + 1, s_z, sizeof *s_z * (size_t)(s_nz - 1)); s_z[0] = w; } else s_z[s_nz - 1] = w;
        s_changed = 1;
        break;
    }
    U;
    if (size) w->proc(h, WM_SIZE, 0, MAKELPARAM(w->w, w->h));
    port_window_wake();
    return TRUE;
}
BOOL MoveWindow(HWND h, int x, int y, int w, int hh, BOOL p) { (void)p; return SetWindowPos(h, NULL, x, y, w, hh, SWP_NOZORDER); }
BOOL GetClientRect(HWND h, RECT *r) { Wnd *w; L; w = W(h); SetRect(r, 0, 0, w ? w->w : 0, w ? w->h : 0); U; return w != NULL; }
BOOL GetWindowRect(HWND h, RECT *r) { Wnd *w; int x = 0, y = 0; L; if ((w = W(h)) != NULL) origin(w, &x, &y); SetRect(r, x, y, x + (w ? w->w : 0), y + (w ? w->h : 0)); U; return w != NULL; }
BOOL AdjustWindowRect(RECT *r, DWORD s, BOOL m) { (void)r; (void)s; (void)m; return TRUE; }
int MapWindowPoints(HWND a, HWND b, POINT *p, UINT n)
{
    Wnd *w; int x = 0, y = 0, x1 = 0, y1 = 0; UINT i;
    L; if (a && (w = W(a)) != NULL) origin(w, &x, &y); if (b && (w = W(b)) != NULL) origin(w, &x1, &y1); U;
    for (i = 0; i < n; i++) { p[i].x += x - x1; p[i].y += y - y1; }
    return 1;
}
BOOL ClientToScreen(HWND h, POINT *p) { MapWindowPoints(h, NULL, p, 1); return TRUE; }
BOOL ScreenToClient(HWND h, POINT *p) { MapWindowPoints(NULL, h, p, 1); return TRUE; }
HWND GetParent(HWND h) { Wnd *w; HWND p; L; w = W(h); p = w ? (HWND)w->parent : NULL; U; return p; }
BOOL EnumChildWindows(HWND h, WNDENUMPROC cb, LPARAM l)
{
    HWND c[MAXW]; int i, n = 0;
    L; for (i = 0; i < s_nz; i++) if (s_z[i]->parent == (Wnd *)h && s_z[i]->style & WS_CHILD) c[n++] = (HWND)s_z[i]; U;
    for (i = 0; i < n; i++) if (!cb(c[i], l)) return FALSE;
    return TRUE;
}
int GetClassNameA(HWND h, LPSTR out, int n) { Wnd *w; L; w = W(h); snprintf(out, (size_t)n, "%s", w ? w->cls : ""); U; return (int)strlen(out); }
LONG_PTR GetWindowLongPtrA(HWND h, int i)
{
    Wnd *w; LONG_PTR r = 0;
    L; if ((w = W(h)) != NULL) r = i == GWL_STYLE ? (LONG_PTR)w->style : i == GWL_EXSTYLE ? (LONG_PTR)w->ex : i == GWLP_WNDPROC ? (LONG_PTR)w->proc : i == GWLP_USERDATA ? w->user : 0; U;
    return r;
}
LONG_PTR SetWindowLongPtrA(HWND h, int i, LONG_PTR v)
{
    Wnd *w; LONG_PTR r = GetWindowLongPtrA(h, i);
    L;
    if ((w = W(h)) != NULL) { if (i == GWL_STYLE) { w->style = (DWORD)v; s_changed = 1; } else if (i == GWL_EXSTYLE) w->ex = (DWORD)v; else if (i == GWLP_WNDPROC) w->proc = (WNDPROC)v; else if (i == GWLP_USERDATA) w->user = v; }
    U;
    return r;
}
BOOL port_set_text(HWND h, LPCSTR t)
{
    Wnd *w;
    L; if ((w = W(h)) != NULL && w != &s_game) { snprintf(w->text, sizeof w->text, "%s", t ? t : ""); w->dirty = 1; } U;
    if (w == s_root && w) { extern void port_window_request(int w, int h, const char *title); port_window_request(0, 0, t); return TRUE; }
    port_window_wake();
    return w != NULL;
}
int port_get_text(HWND h, LPSTR out, int n) { Wnd *w; L; w = W(h); snprintf(out, (size_t)n, "%.*s", 511, !w ? "" : w == s_child && s_child_sh ? s_child_sh->title : w->text); U; return (int)strlen(out); }

/* ---- painting ---- */
BOOL InvalidateRect(HWND h, const RECT *r, BOOL e) { Wnd *w; (void)r; (void)e; L; if ((w = W(h)) != NULL) w->dirty = 1; U; port_window_wake(); return TRUE; }
BOOL UpdateWindow(HWND h) { return InvalidateRect(h, NULL, FALSE); }
static HDC win_dc(Wnd *w)                              /* a window's own picture to draw in */
{
    BITMAPINFO bi; void *bits = NULL;
    if (w->paint && w->bw == w->w && w->bh == w->h) return w->paint;
    if (w->paint) { DeleteDC(w->paint); DeleteObject(w->pbm); }
    memset(&bi, 0, sizeof bi);
    bi.bmiHeader.biWidth = w->w; bi.bmiHeader.biHeight = -w->h; bi.bmiHeader.biPlanes = 1; bi.bmiHeader.biBitCount = 32;
    w->paint = CreateCompatibleDC(NULL); w->pbm = CreateDIBSection(NULL, &bi, 0, &bits, NULL, 0);
    w->pbits = (uint32_t *)bits; w->bw = w->w; w->bh = w->h;
    if (w->pbm) SelectObject(w->paint, w->pbm);
    return w->paint;
}
static void win_done(Wnd *w)                           /* drawn: opaque, to be shown */
{
    size_t i, n = (size_t)w->bw * w->bh;
    if (!w->pbits) return;
    if (w->pw != w->bw || w->ph != w->bh) { free(w->px); w->px = (uint32_t *)malloc(n * 4); w->pw = w->bw; w->ph = w->bh; }
    if (!w->px) { w->pw = w->ph = 0; return; }
    for (i = 0; i < n; i++) w->px[i] = w->pbits[i] | 0xFF000000u;
    w->version++; s_changed = 1;
}
HDC BeginPaint(HWND h, PAINTSTRUCT *ps)
{
    Wnd *w;
    memset(ps, 0, sizeof *ps);
    L;
    if ((w = W(h)) != NULL && w != &s_game) { ps->hdc = win_dc(w); SelectClipRgn(ps->hdc, NULL); SetRect(&ps->rcPaint, 0, 0, w->w, w->h); w->dirty = 0; }
    U;
    return ps->hdc;
}
BOOL EndPaint(HWND h, const PAINTSTRUCT *ps) { Wnd *w; (void)ps; L; if ((w = W(h)) != NULL && w != &s_game) win_done(w); U; return TRUE; }
HDC GetDC(HWND h) { Wnd *w; HDC d = NULL; if (h) { L; if ((w = W(h)) != NULL && w != &s_game) d = win_dc(w); U; } return d ? d : CreateCompatibleDC(NULL); }
int ReleaseDC(HWND h, HDC dc)
{
    Wnd *w; int i, own = 0;
    L;
    for (i = 0; i < s_nz; i++) if (s_z[i]->paint == dc) { own = 1; if ((w = W(h)) != NULL) win_done(w); }
    U;
    if (!own) DeleteDC(dc);
    return 1;
}
BOOL UpdateLayeredWindow(HWND h, HDC s, POINT *pos, SIZE *sz, HDC src, POINT *sp, COLORREF key, BLENDFUNCTION *bf, DWORD f)
{
    Wnd *w; int sw, sh, pitch, y, x; const uint32_t *b; int ca = bf ? bf->SourceConstantAlpha : 255;
    (void)s; (void)key; (void)f;
    L;
    if (!(w = W(h)) || w == &s_game) { U; return FALSE; }
    if (pos) { w->x = pos->x; w->y = pos->y; }
    if (src && sz) {
        b = port_dc_bits(src, &sw, &sh, &pitch);
        w->w = sz->cx; w->h = sz->cy;
        if (w->pw != w->w || w->ph != w->h) { free(w->px); w->px = (uint32_t *)malloc((size_t)w->w * w->h * 4); w->pw = w->w; w->ph = w->h; }
        if (!w->px) { w->pw = w->ph = 0; U; return FALSE; }
        for (y = 0; y < w->h; y++) for (x = 0; x < w->w; x++) {
            int u = x + (sp ? sp->x : 0), v = y + (sp ? sp->y : 0);
            uint32_t c = u < sw && v < sh && u >= 0 && v >= 0 ? b[(ptrdiff_t)v * pitch + u] : 0;
            if (ca < 255) c = (((c & 0xFF00FF) * (uint32_t)ca / 255) & 0xFF00FF) | ((((c >> 8) & 0xFF00FF) * (uint32_t)ca / 255) & 0xFF00FF) << 8;
            w->px[(size_t)y * w->w + x] = c;
        }
        w->version++;
    }
    w->dirty = 0; s_changed = 1;
    U;
    port_window_wake();
    return TRUE;
}
static int layer(PortLayer *o, int n, int max, Wnd *w)         /* a window, its children right over it, and theirs */
{
    int k;
    if (!shown(w)) return n;
    if (n < max && w->px) { origin(w, &o[n].x, &o[n].y); o[n].w = w->pw; o[n].h = w->ph; o[n].opaque = !(w->ex & WS_EX_LAYERED); o[n].id = w->uid; o[n].version = w->version; o[n].px = w->px; n++; }
    for (k = 0; k < s_nz; k++) if (s_z[k] != w && s_z[k]->parent == w && s_z[k]->style & WS_CHILD) n = layer(o, n, max, s_z[k]);
    return n;
}
int port_ui_layers(PortLayer *o, int max)
{
    int i, n = 0;
    for (i = 0; i < s_nz; i++) if (!(s_z[i]->style & WS_CHILD) || !s_z[i]->parent || s_z[i]->parent == &s_game) n = layer(o, n, max, s_z[i]);
    return n;
}

/* ---- time, messages ---- */
UINT_PTR SetTimer(HWND h, UINT_PTR id, UINT ms, TIMERPROC cb)
{
    int i, k = -1; Wnd *w;
    (void)cb;
    L;
    if ((w = W(h)) != NULL) {
        for (i = 0; i < 16; i++) { if (s_timer[i].w == w && s_timer[i].id == id) { k = i; break; } if (k < 0 && !s_timer[i].w) k = i; }
        if (k >= 0) { s_timer[k].w = w; s_timer[k].id = id; s_timer[k].ms = ms < 10 ? 10 : ms; s_timer[k].due = SDL_GetTicks() + s_timer[k].ms; }
    }
    U;
    return id;
}
BOOL KillTimer(HWND h, UINT_PTR id) { int i; L; for (i = 0; i < 16; i++) if (s_timer[i].w == (Wnd *)h && s_timer[i].id == id) s_timer[i].w = NULL; U; return TRUE; }
static void sized(Wnd *w)
{
    if (!w) return;
    w->w = s_sw; w->h = s_sh; w->dirty = 1; s_changed = 1;
    SendMessageA((HWND)w, WM_SIZE, 0, MAKELPARAM(w->w, w->h));
}
void port_ui_size(int w, int h, int visible)
{
    int ch;
    L; ch = s_game.w != w || s_game.h != h; if (ch) s_changed = 1; s_game.w = s_sw = w; s_game.h = s_sh = h; s_vis = visible; U;
    if (ch && s_root) sized(s_root);
}
HWND port_ui_root(void) { return (HWND)s_root; }

/* ---- the game in the room's window: what Windows' child window does, over shared memory ---- */
static void to_game(int type, uint32_t a, uint32_t b, uint32_t c, const char *text)
{
    ShEvent e; memset(&e, 0, sizeof e);
    e.type = (uint32_t)type; e.a = a; e.b = b; e.c = c;
    if (text) snprintf(e.text, sizeof e.text, "%s", text);
    if (s_child_sh) port_share_put(&s_child_sh->to_game, &e);
}
static LRESULT CALLBACK child_proc(HWND h, UINT m, WPARAM w, LPARAM l)
{
    uint32_t xy = (uint32_t)l;
    switch (m) {
    case WM_SIZE: if (s_child_sh) { s_child_sh->w = (uint32_t)((Wnd *)h)->w; s_child_sh->h = (uint32_t)((Wnd *)h)->h; } return 0;
    case WM_CLOSE: to_game(SE_CLOSE, 0, 0, 0, NULL); return 0;
    case WM_KILLFOCUS: to_game(SE_CLEAR, 0, 0, 0, NULL); return 0;
    case WM_MOUSEMOVE: to_game(SE_MOUSE, xy, 0, 0, NULL); return 0;
    case WM_LBUTTONDOWN: case WM_LBUTTONDBLCLK: to_game(SE_MOUSE, xy, 1, 1, NULL); return 0;
    case WM_LBUTTONUP: to_game(SE_MOUSE, xy, 1, 0, NULL); return 0;
    case WM_RBUTTONDOWN: to_game(SE_MOUSE, xy, 3, 1, NULL); return 0;
    case WM_MOUSEWHEEL: { POINT p; p.x = GET_X_LPARAM(l); p.y = GET_Y_LPARAM(l); ScreenToClient(h, &p); to_game(SE_MOUSE, (uint32_t)MAKELPARAM(p.x, p.y), 0x100u + (uint32_t)((int)(short)((DWORD)w >> 16) / 120 + 64), 0, NULL); return 0; }
    case WM_PAINT: ((Wnd *)h)->dirty = 0; return 0;
    }
    return DefWindowProcA(h, m, w, l);
}
Share *port_ui_child(int *x, int *y, int *w, int *h)   /* the game to draw in the window, and where */
{
    if (!s_child || !s_child_sh || !shown(s_child)) return NULL;
    origin(s_child, x, y); *w = s_child->w; *h = s_child->h;
    return s_child_sh;
}
static void child_follow(void)
{
    Share *s = port_share_room(); ShEvent e;
    if (s_child && s != s_child_sh) { DestroyWindow((HWND)s_child); s_child = NULL; s_child_sh = NULL; }
    if (!s || !s_root) return;
    if (!s_child && s->hello) {
        WNDCLASSA c; memset(&c, 0, sizeof c); c.lpfnWndProc = child_proc; c.lpszClassName = "XboxRecompFramebuffer"; RegisterClassA(&c);
        s_child_sh = s;
        s_child = (Wnd *)CreateWindowExA(0, "XboxRecompFramebuffer", "", WS_CHILD | WS_VISIBLE, s_sw + 16, 0, 640, 480, (HWND)s_root, NULL, NULL, NULL);
        if (s_child) s_child->dirty = 0;
    }
    if (s_child) { extern int port_window_is_full(void); s->full = (uint32_t)port_window_is_full(); s->visible = (uint32_t)s_vis; }
    while (port_share_get(&s->to_room, &e)) if (e.type == SE_FULL) PostMessageA((HWND)s_root, WM_APP + 0x46, 0, 0);
}
int port_ui_tick(void)
{
    int i, r; Uint64 now = SDL_GetTicks();
    if (!s_ui_set) { s_ui = pthread_self(); s_ui_set = 1; }
    child_follow();
    for (i = 0; i < 256; i++) {
        MSG m;
        L; if (s_qr == s_qw) { U; break; } m = s_q[s_qr++ & 255]; U;
        if (m.message == WM_PORT_DESTROY) DestroyWindow(m.hwnd); else SendMessageA(m.hwnd, m.message, m.wParam, m.lParam);
    }
    for (i = 0; i < 16; i++) {
        Wnd *w; UINT_PTR id = 0;
        L; w = s_timer[i].w; if (w && s_timer[i].due <= now) { id = s_timer[i].id; s_timer[i].due = now + s_timer[i].ms; } else w = NULL; U;
        if (w) SendMessageA((HWND)w, WM_TIMER, id, 0);
    }
#ifdef MVC2_BOT_ONLY                                  /* nobody sees the windows: nothing is painted */
    L; r = s_changed; s_changed = 0; U;
    return r;
#endif
    for (i = 0; i < MAXW; i++) {
        Wnd *w = NULL;
        L; if (i < s_nz && s_z[i]->dirty && shown(s_z[i]) && !(s_z[i]->ex & WS_EX_LAYERED)) w = s_z[i]; U;
        if (w) { SendMessageA((HWND)w, WM_PAINT, 0, 0); L; if (W((HWND)w)) w->dirty = 0; U; }
    }
    L; r = s_changed; s_changed = 0; U;
    return r;
}

/* ---- keys, the mouse ---- */
static BYTE s_ks[256];
SHORT GetKeyState(int vk) { return (SHORT)(s_ks[vk & 255] & 0x80 ? 0x8000 : 0); }
BOOL GetKeyboardState(BYTE *k) { memcpy(k, s_ks, 256); return TRUE; }
static const char *s_key_text;                         /* what the key being handled types */
int ToUnicode(UINT vk, UINT scan, const BYTE *ks, WCHAR *out, int n, UINT f)
{
    (void)vk; (void)scan; (void)ks; (void)f;
    if (!s_key_text || !s_key_text[0] || n < 1) return 0;
    out[0] = (WCHAR)(uint8_t)s_key_text[0];
    return 1;
}
int port_ui_quitting(void) { return s_quit; }
HWND SetFocus(HWND h)
{
    Wnd *w, *old;
    L; w = W(h); if (w == &s_game) w = NULL; old = s_focus; s_focus = w; U;
    if (old == w) return (HWND)old;
    if (old) SendMessageA((HWND)old, WM_KILLFOCUS, 0, 0);
    if (w) SendMessageA((HWND)w, WM_SETFOCUS, 0, 0);
    return (HWND)old;
}
HWND GetFocus(void) { return s_focus ? (HWND)s_focus : (HWND)&s_game; }
HWND GetForegroundWindow(void) { return !s_vis ? NULL : s_root ? (HWND)s_root : (HWND)&s_game; }
int port_ui_key(unsigned vk, long l, int down, const char *text)
{
    extern int (*xbox_fb_key_hook)(unsigned vk, long lparam, int down);
    Wnd *f; int r = 0;
    vk &= 255; s_ks[vk] = down ? 0x80 : 0;
    s_key_text = text;
    L; f = s_focus && shown(s_focus) ? s_focus : s_root; U;
    if (f && f == s_child) { to_game(SE_KEY, vk, (uint32_t)l, (uint32_t)down, text); r = 1; }
    else if (f) {
        SendMessageA((HWND)f, down ? WM_KEYDOWN : WM_KEYUP, vk, l);
        if (down && text && *text) for (; *text; text++) SendMessageA((HWND)f, WM_CHAR, (uint8_t)*text, l);
        else if (down && (vk == VK_BACK || vk == VK_RETURN || vk == VK_ESCAPE)) SendMessageA((HWND)f, WM_CHAR, vk, l);
        r = 1;
    } else if (xbox_fb_key_hook) r = xbox_fb_key_hook(vk, l, down);
    s_key_text = NULL;
    return r;
}
/* The phone's keyboard was put away: the line loses the keys too. */
void port_ui_blur(void) { int e; L; e = s_focus && !strcasecmp(s_focus->cls, "EDIT"); U; if (e) SetFocus((HWND)s_root); }
static Wnd *hit(int x, int y)
{
    PortLayer *unused = NULL; Wnd *best = NULL; int i, k, ox, oy;
    (void)unused;
    L;
    for (i = s_nz - 1; i >= 0 && !best; i--) {
        Wnd *w = s_z[i];
        if (w->style & WS_CHILD && w->parent && w->parent != &s_game) continue;
        if (!shown(w) || w->ex & WS_EX_TRANSPARENT) continue;
        origin(w, &ox, &oy);
        if (x < ox || y < oy || x >= ox + w->w || y >= oy + w->h) continue;
        best = w;
        for (k = s_nz - 1; k >= 0; k--) if (s_z[k]->parent == best && s_z[k]->style & WS_CHILD && shown(s_z[k])) {
            origin(s_z[k], &ox, &oy);
            if (x >= ox && y >= oy && x < ox + s_z[k]->w && y < oy + s_z[k]->h) { best = s_z[k]; k = s_nz; }        /* and its own */
        }
        U;
        if (SendMessageA((HWND)best, WM_NCHITTEST, 0, MAKELPARAM(x, y)) == HTTRANSPARENT) best = NULL;
        L;
    }
    U;
    return best;
}
int port_ui_mouse(int x, int y, int button, int down, int wheel)
{
    static Uint64 last; static int lx, ly;
    Wnd *w = hit(x, y); int ox = 0, oy = 0; LPARAM l;
    if (s_over != w) { Wnd *o = s_over; s_over = w; if (o && IsWindow((HWND)o) && o->track) { o->track = 0; SendMessageA((HWND)o, WM_MOUSELEAVE, 0, 0); } }
    if (!w) { if (!button && !s_cursor_set) SDL_HideCursor(); if (button && down && s_focus) SetFocus(s_child ? (HWND)s_child : NULL); return 0; }
    L; origin(w, &ox, &oy); U;
    l = MAKELPARAM(x - ox, y - oy);
    if (w != s_child || s_root == NULL) SDL_ShowCursor(); else SDL_HideCursor();
    if (wheel) SendMessageA((HWND)w, WM_MOUSEWHEEL, (WPARAM)(DWORD)(wheel * 120) << 16, MAKELPARAM(x, y));
    else if (button == 1) {
        Uint64 now = SDL_GetTicks(); int dbl = down && now - last < 400 && abs(x - lx) < 5 && abs(y - ly) < 5;
        if (down) { last = dbl ? 0 : now; lx = x; ly = y; if (!strcasecmp(w->cls, "EDIT") || w == s_child) SetFocus((HWND)w); }
        SendMessageA((HWND)w, down ? dbl ? WM_LBUTTONDBLCLK : WM_LBUTTONDOWN : WM_LBUTTONUP, 0, l);
    } else if (button == 3 && down) SendMessageA((HWND)w, WM_RBUTTONDOWN, 0, l);
    else if (!button) SendMessageA((HWND)w, WM_MOUSEMOVE, 0, l);
    return 1;
}
BOOL TrackMouseEvent(TRACKMOUSEEVENT *t) { Wnd *w; L; if ((w = W(t->hwndTrack)) != NULL) w->track = 1; U; return TRUE; }
BOOL FlashWindowEx(FLASHWINFO *f) { extern void port_window_flash(void); (void)f; port_window_flash(); return TRUE; }
HCURSOR SetCursor(HCURSOR c) { HCURSOR o = s_cursor; s_cursor = c; return o; }
HCURSOR LoadCursorA(HMODULE m, LPCSTR id) { (void)m; return (HCURSOR)(void *)id; }

/* ---- the text box (the room's chat line) ---- */
void port_edit_hint(HWND h, const char *t) { Wnd *w; L; if ((w = W(h)) != NULL && strcmp(w->hint, t)) { snprintf(w->hint, sizeof w->hint, "%s", t); w->dirty = 1; } U; }   /* shown while it is empty */
static LRESULT CALLBACK edit_proc(HWND h, UINT m, WPARAM w, LPARAM l)
{
    Wnd *e = (Wnd *)h; size_t n = strlen(e->text);
    switch (m) {
    case WM_SETFONT: e->font = (HFONT)w; InvalidateRect(h, NULL, FALSE); return 0;
    case EM_LIMITTEXT: e->limit = w && w < sizeof e->text - 1 ? (int)w : (int)sizeof e->text - 1; return 0;
    case WM_SETFOCUS: case WM_KILLFOCUS:
        if (e->parent) SendMessageA((HWND)e->parent, WM_COMMAND, (WPARAM)(DWORD)((e->id & 0xFFFF) | (m == WM_SETFOCUS ? EN_SETFOCUS : EN_KILLFOCUS) << 16), (LPARAM)h);
        { extern void port_window_text_input(int on, int x, int y, int cw, int ch); int x, y; origin(e, &x, &y); port_window_text_input(m == WM_SETFOCUS, x, y, e->w, e->h); }
        InvalidateRect(h, NULL, FALSE);
        return 0;
    case WM_CHAR:
        if (w == 8) { if (n) { n--; while (n && ((uint8_t)e->text[n] & 0xC0) == 0x80) n--; e->text[n] = 0; } }
        else if (w >= 32 && w != 127 && (int)n < e->limit) { e->text[n] = (char)w; e->text[n + 1] = 0; }
        else return 0;
        InvalidateRect(h, NULL, FALSE);
        if (e->parent) SendMessageA((HWND)e->parent, WM_COMMAND, (WPARAM)(DWORD)((e->id & 0xFFFF) | EN_CHANGE << 16), (LPARAM)h);
        return 0;
    case WM_PAINT: {
        PAINTSTRUCT ps; HDC dc = BeginPaint(h, &ps); RECT r; SIZE z = { 0, 0 }; HBRUSH b, own = CreateSolidBrush(0xFFFFFF); HGDIOBJ of; int x;
        SetTextColor(dc, 0); SetBkColor(dc, 0xFFFFFF);
        b = e->parent ? (HBRUSH)SendMessageA((HWND)e->parent, WM_CTLCOLOREDIT, (WPARAM)dc, (LPARAM)h) : NULL;
        SetRect(&r, 0, 0, e->w, e->h);
        FillRect(dc, &r, b ? b : own);
        of = e->font ? SelectObject(dc, e->font) : NULL;
        SetBkMode(dc, TRANSPARENT);
        GetTextExtentPoint32A(dc, e->text, (int)n, &z);
        x = z.cx > e->w - 6 ? e->w - 6 - z.cx : 2;      /* the end stays in view */
        TextOutA(dc, x, (e->h - z.cy) / 2, e->text, (int)n);
        if (!n && s_focus != e && e->hint[0]) { COLORREF c = SetTextColor(dc, RGB(128, 142, 198)); GetTextExtentPoint32A(dc, e->hint, (int)strlen(e->hint), &z); TextOutA(dc, x, (e->h - z.cy) / 2, e->hint, (int)strlen(e->hint)); SetTextColor(dc, c); z.cx = 0; }
        if (s_focus == e) { COLORREF c = SetTextColor(dc, 0); HBRUSH k = CreateSolidBrush(c); SetTextColor(dc, c); SetRect(&r, x + z.cx + 1, 2, x + z.cx + 3, e->h - 2); FillRect(dc, &r, k); DeleteObject(k); }
        if (of) SelectObject(dc, of);
        DeleteObject(own);
        EndPaint(h, &ps);
        return 0; }
    }
    return DefWindowProcA(h, m, w, l);
}

/* ---- the screen, resources ---- */
HMONITOR MonitorFromWindow(HWND h, DWORD f) { (void)h; (void)f; return (HMONITOR)&s_game; }
BOOL GetMonitorInfoA(HMONITOR m, MONITORINFO *mi)
{
    (void)m;
    SetRect(&mi->rcMonitor, 0, 0, s_sw, s_sh); mi->rcWork = mi->rcMonitor; mi->dwFlags = 1;
    if (mi->cbSize >= sizeof(MONITORINFOEXA)) strcpy(((MONITORINFOEXA *)mi)->szDevice, "screen");
    return TRUE;
}
BOOL EnumDisplaySettingsA(LPCSTR dev, DWORD mode, DEVMODEA *dm)
{
    const SDL_DisplayMode *m = SDL_GetCurrentDisplayMode(SDL_GetPrimaryDisplay());
    (void)dev; (void)mode;
    if (!m) return FALSE;
    dm->dmPelsWidth = (DWORD)m->w; dm->dmPelsHeight = (DWORD)m->h; dm->dmDisplayFrequency = (DWORD)(m->refresh_rate + 0.5f);
    return TRUE;
}
BOOL SystemParametersInfoA(UINT a, UINT b, void *p, UINT f) { (void)b; (void)f; if (a == SPI_GETWORKAREA) { SetRect((RECT *)p, 0, 0, s_sw, s_sh); return TRUE; } return FALSE; }
LPSTR CharUpperA(LPSTR s) { char *p; if ((uintptr_t)s < 0x10000) return (LPSTR)(uintptr_t)toupper((int)(uintptr_t)s); for (p = s; *p; p++) if (*p >= 'a' && *p <= 'z') *p -= 32; return s; }
HMODULE GetModuleHandleA(LPCSTR n) { (void)n; return (HMODULE)&s_game; }
HMODULE GetModuleHandleW(LPCWSTR n) { (void)n; return (HMODULE)&s_game; }
#include "badge.h"
HANDLE LoadImageA(HMODULE m, LPCSTR id, UINT type, int w, int h, UINT f)     /* the program's icon: the VS badge */
{
    static HICON i;
    (void)m; (void)id; (void)type; (void)w; (void)h; (void)f;
    if (!i) i = port_badge();
    return (HANDLE)i;
}
HICON LoadIconA(HMODULE m, LPCSTR id) { return (HICON)LoadImageA(m, id, IMAGE_ICON, 0, 0, 0); }
