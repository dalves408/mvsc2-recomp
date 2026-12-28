/* touch.c - the controls on a touch screen: a stick for eight directions, the six buttons the game plays with in the
 * arcade's two rows, START, BACK and MENU (F1), and ROOM while a room's panel is hidden (F2). They come when the screen is touched, or when there is no controller, and
 * go when a controller is used. What they press is part of the first pad (input/sdl3_pad.h).
 * The menu can turn them off (Android): then a touch only brings MENU (and ROOM), which fade away again.
 * MVC2_TOUCH=1 shows them always, 0 never.
 * The player can arrange them (port_touch_edit, the menu's "Edit touch controls"): move, size, remove and add, held
 * upright and sideways apart. Kept in settings.ini, [touch_wide] and [touch_tall]: the middle in 1/10000 of the controls'
 * place (or -), the size in percent of the usual one, 1 when it is there. */
#include <windows.h>
#include <SDL3/SDL.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include "input/sdl3_pad.h"
#include "mvc2_ui.h"
#include "touch.h"
#include "share.h"
#include "port_user.h"

enum { STICK, BX, BY, RT, BA, BB, LT, LB, RB, START, BACK, MENU, ROOM, N };
static const struct { const char *name; WORD bit; COLORREF c; } K[N] = {
    { "", 0, RGB(235, 238, 250) },
    { "X", XINPUT_GAMEPAD_X, RGB(70, 130, 255) }, { "Y", XINPUT_GAMEPAD_Y, RGB(255, 205, 40) }, { "RT", 0, RGB(235, 238, 250) },
    { "A", XINPUT_GAMEPAD_A, RGB(70, 205, 90) }, { "B", XINPUT_GAMEPAD_B, RGB(240, 65, 65) }, { "LT", 0, RGB(235, 238, 250) },
    { "LB", XINPUT_GAMEPAD_LEFT_SHOULDER, RGB(235, 238, 250) }, { "RB", XINPUT_GAMEPAD_RIGHT_SHOULDER, RGB(235, 238, 250) },
    { "START", XINPUT_GAMEPAD_START, RGB(235, 238, 250) }, { "BACK", XINPUT_GAMEPAD_BACK, RGB(235, 238, 250) }, { "MENU", 0, RGB(255, 225, 40) }, { "ROOM", 0, RGB(120, 160, 255) },
};
typedef struct { int x, y, w, h; uint32_t version; uint32_t *px[2]; } Ctl;     /* its picture let go and pressed */
static Ctl s_c[N], s_knob;
typedef struct { int x, y, pct, on; } Own;              /* the player's own place for one; x OWN_NOT: the usual one */
#define OWN_NOT 1000000
static Own s_own[2][N];
static const char *const OWN_KEY[N] = { "stick", "x", "y", "rt", "a", "b", "lt", "lb", "rb", "start", "back", "menu", "room" };
static int s_ready, s_tall, s_bx, s_by, s_bw, s_bh;     /* laid out once; held upright; where a control may be */
static SDL_Rect s_usual[N], s_at;                       /* the usual places, and the place they are measured in */
/* the editor */
enum { T_SMALL, T_BIG, T_REMOVE, T_RESET, T_DONE, T_HINT, TOOLS };
enum { ID_TOOL = 40, ID_CHIP = 50, ID_DIM = 70 };
static _Atomic int s_edit_want;
static int s_edit, s_edit_room, s_sel = -1, s_drag = -1, s_moved, s_px, s_py, s_ew, s_eh;     /* s_drag: a control, or N: the tools */
static struct { uint64_t id; int on, x, y; } s_e[2];
static float s_pinch;
static int s_pinch_pct;
static Uint64 s_sure;                                   /* RESET was tapped once */
static Ctl s_tool[TOOLS], s_chip[N];
static int s_tool_sel = -2, s_tool_sure = -1;
static struct { uint64_t id; int k, on; } s_f[10];
static int s_show, s_down[N], s_kx, s_ky, s_ax, s_ay, s_aw, s_ah, s_room, s_changed;
static float s_sx, s_sy;                                /* the stick's finger from its middle, in radii */
static uint32_t s_ver;
static Uint64 s_touched;
static _Atomic int s_want = -1;                         /* the menu's setting; -1: not read yet */
static int s_full, s_lay_full = -1;                     /* all the controls, not only MENU */
static float s_fade;                                    /* how much of MENU and ROOM shows when they come alone */

extern const char *mvc2_data_dir(void);
static void ini_path(char *o, size_t n) { snprintf(o, n, "%s\\settings.ini", mvc2_data_dir()); }
int port_touch_setting(void)
{
    if (s_want < 0) { char p[MAX_PATH]; ini_path(p, sizeof p); s_want = GetPrivateProfileIntA("input", "touch_controls", 1, p) != 0; }
    return s_want;
}
void port_touch_set(int on)
{
    char p[MAX_PATH];
    s_want = on != 0;
    ini_path(p, sizeof p);
    WritePrivateProfileStringA("input", "touch_controls", on ? "1" : "0", p);
}
int port_touch_controls(void) { return s_show && s_full; }

static void own_usual(int t) { int i; for (i = 0; i < N; i++) { s_own[t][i].x = s_own[t][i].y = OWN_NOT; s_own[t][i].pct = 100; s_own[t][i].on = i != LB && i != RB; } }
static void own_load(void)
{
    char p[MAX_PATH], v[64];
    int t, i;
    ini_path(p, sizeof p);
    for (t = 0; t < 2; t++) {
        own_usual(t);
        for (i = 0; i < N; i++) {
            Own o = { OWN_NOT, OWN_NOT, 100, 1 };
            GetPrivateProfileStringA(t ? "touch_tall" : "touch_wide", OWN_KEY[i], "", v, sizeof v, p);
            if (sscanf(v, "%d,%d,%d,%d", &o.x, &o.y, &o.pct, &o.on) != 4 && (o.x = o.y = OWN_NOT, sscanf(v, "-,%d,%d", &o.pct, &o.on) != 2)) continue;
            if (o.pct < 40 || o.pct > 300) o.pct = 100;
            o.on = o.on != 0 || i == MENU || i == ROOM;
            s_own[t][i] = o;
        }
    }
}
static void own_save(int i)
{
    char p[MAX_PATH], v[64];
    const Own *o = &s_own[s_tall][i];
    ini_path(p, sizeof p);
    if (o->x == OWN_NOT) snprintf(v, sizeof v, "-,%d,%d", o->pct, o->on); else snprintf(v, sizeof v, "%d,%d,%d,%d", o->x, o->y, o->pct, o->on);
    WritePrivateProfileStringA(s_tall ? "touch_tall" : "touch_wide", OWN_KEY[i], v, p);
}
/* The menu, here or in a room's game (that one asks through the shared memory). */
int port_touch_editing(void) { Share *g = port_share_game(); return g ? g->edit != 0 : s_edit || s_edit_want; }
void port_touch_edit(void) { Share *g = port_share_game(); port_touch_set(1); if (g) { g->edit = 1; port_share_wake(g); } else s_edit_want = 1; }

static float cover(float d) { return d <= -0.5f ? 1.0f : d >= 0.5f ? 0.0f : 0.5f - d; }

/* A rounded shape with a ring in the control's colour and its name, premultiplied. cross: 1 the stick's arrows, 2 the editor's buttons (darker). */
static uint32_t *paint(int w, int h, const char *name, COLORREF c, int on, int cross)
{
    uint32_t *o = (uint32_t *)malloc((size_t)w * (size_t)h * 4), *t = NULL;
    BITMAPINFO bi;
    HDC dc = CreateCompatibleDC(NULL);
    HBITMAP bm;
    UiFonts f;
    RECT r;
    float R = (float)(w < h ? w : h) / 2 - 1, ring = R * 0.09f < 2 ? 2 : R * 0.09f;
    int x, y;
    memset(&bi, 0, sizeof bi);
    bi.bmiHeader.biSize = sizeof bi.bmiHeader; bi.bmiHeader.biWidth = w; bi.bmiHeader.biHeight = -h; bi.bmiHeader.biPlanes = 1; bi.bmiHeader.biBitCount = 32;
    bm = CreateDIBSection(dc, &bi, DIB_RGB_COLORS, (void **)&t, NULL, 0);
    if (!o || !bm) { DeleteDC(dc); return o; }
    SelectObject(dc, bm);
    memset(t, 0, (size_t)w * (size_t)h * 4);
    if (name[0]) { ui_fonts_make(&f, (float)h / (w > h * 3 / 2 ? 34.0f : 46.0f)); SetRect(&r, 0, 0, w, h); ui_text(dc, f.head, RGB(255, 255, 255), &r, name, DT_CENTER | DT_VCENTER | DT_SINGLELINE); ui_fonts_free(&f); }
    for (y = 0; y < h; y++) for (x = 0; x < w; x++) {
        float px = (float)x + 0.5f - (float)w / 2, py = (float)y + 0.5f - (float)h / 2, qx = fabsf(px) - ((float)w / 2 - 1 - R), qy = fabsf(py) - ((float)h / 2 - 1 - R);
        float d = sqrtf((qx > 0 ? qx * qx : 0) + (qy > 0 ? qy * qy : 0)) - R, in = cover(d), edge = in - cover(d + ring);
        float txt = (float)(t[y * w + x] >> 8 & 255) / 255, base = cross == 2 ? 0.86f : on ? 0.62f : 0.30f, a, cr, cg, cb;
        if (cross == 1) { float u = fabsf(px) / R, v = fabsf(py) / R, m = u > v ? u : v, l = u > v ? v : u; if (m > 0.62f && m < 0.86f && l < (0.86f - m)) txt = 0.8f; }
        cr = on ? GetRValue(c) * 0.75f : 14; cg = on ? GetGValue(c) * 0.75f : 18; cb = on ? GetBValue(c) * 0.75f : 48;
        a = in * base; cr *= a; cg *= a; cb *= a;
        cr = cr * (1 - edge) + GetRValue(c) * edge * 0.9f; cg = cg * (1 - edge) + GetGValue(c) * edge * 0.9f; cb = cb * (1 - edge) + GetBValue(c) * edge * 0.9f; a = a * (1 - edge) + edge * 0.9f;
        cr = cr * (1 - txt) + 255 * txt * 0.95f; cg = cg * (1 - txt) + 255 * txt * 0.95f; cb = cb * (1 - txt) + 255 * txt * 0.95f; a = a * (1 - txt) + txt * 0.95f;
        o[y * w + x] = (uint32_t)(a * 255 + 0.5f) << 24 | (uint32_t)(cr + 0.5f) << 16 | (uint32_t)(cg + 0.5f) << 8 | (uint32_t)(cb + 0.5f);
    }
    DeleteDC(dc); DeleteObject(bm);
    return o;
}
static void place(int k, int x, int y, int w, int h) { SDL_Rect r = { x, y, w, h }; s_usual[k] = r; }
static int room_hidden(void)
{
    extern int mvc2_panel_hidden(void);
    return mvc2_panel_hidden();
}
int port_touch_shown(void) { return s_show; }
#ifdef __ANDROID__
int port_touch_strip(int W, int H) { int a = W * 40 / 100, b = H * 28 / 100; return W >= H ? 0 : a < b ? a : b; }
#else
int port_touch_strip(int W, int H) { (void)W; (void)H; return 0; }
#endif
static void unpaint(Ctl *c) { int j; for (j = 0; j < 2; j++) { free(c->px[j]); c->px[j] = NULL; } }
/* One control where it belongs now: the usual place or the player's, inside what it may use; pictures only when its size changed. */
static void settle(int i)
{
    const Own *o = &s_own[s_tall][i];
    Ctl *c = &s_c[i];
    int w = s_usual[i].w * o->pct / 100, h = s_usual[i].h * o->pct / 100, cx = s_usual[i].x + s_usual[i].w / 2, cy = s_usual[i].y + s_usual[i].h / 2;
    if (!o->on) { unpaint(c); c->w = c->h = 0; return; }
    if (o->x != OWN_NOT) { cx = s_at.x + (int)((int64_t)o->x * s_at.w / 10000); cy = s_at.y + (int)((int64_t)o->y * s_at.h / 10000); }
    if (w > s_bw) w = s_bw;
    if (h > s_bh) h = s_bh;
    if (w < 12) w = 12;
    if (h < 12) h = 12;
    if (o->x != OWN_NOT || o->pct != 100) {
        if (cx - w / 2 < s_bx) cx = s_bx + w / 2;
        if (cy - h / 2 < s_by) cy = s_by + h / 2;
        if (cx - w / 2 + w > s_bx + s_bw) cx = s_bx + s_bw - w + w / 2;
        if (cy - h / 2 + h > s_by + s_bh) cy = s_by + s_bh - h + h / 2;
    }
    c->x = cx - w / 2; c->y = cy - h / 2;
    if (c->w == w && c->h == h && c->px[0]) return;
    unpaint(c);
    c->w = w; c->h = h;
    c->px[0] = paint(w, h, K[i].name, K[i].c, 0, i == STICK); c->px[1] = paint(w, h, K[i].name, K[i].c, 1, i == STICK);
    c->version = ++s_ver * 2;
    if (i == STICK) {
        s_knob.w = s_knob.h = w * 36 / 100 > 4 ? w * 36 / 100 : 4;
        free(s_knob.px[0]); s_knob.px[0] = paint(s_knob.w, s_knob.h, "", RGB(235, 238, 250), 1, 0); s_knob.version = s_ver;
    }
}
static void layout(int x, int y, int w, int h, int strip, int W, int H)
{
    int i, b = h * 17 / 100, g = b * 12 / 100, m = h * 4 / 100, bx, by, s = h * 42 / 100, th = h * 7 / 100, tw = th * 22 / 10;
    if (strip) { int u = h * 5 / 2; b = u * 13 / 100; s = u * 34 / 100; g = b * 11 / 100; m = u * 3 / 100; }
    else if (w < h * 3 / 2) { b = b * 85 / 100; s = s * 80 / 100; g = b * 12 / 100; }        /* a narrow place: a room with its panel */
    if (!s_full) th = (w < h ? w : h) * 9 / 100, tw = th * 22 / 10;       /* MENU alone */
    if (b < 16) b = 16;
    if (!s_ready) { own_load(); s_ready = 1; }
    s_tall = strip != 0; s_at.x = x; s_at.y = y; s_at.w = w; s_at.h = h;
    if (port_ui_root()) s_bx = x, s_by = y, s_bw = w, s_bh = h; else s_bx = s_by = 0, s_bw = W, s_bh = H;     /* a room's panel stays free */
    s_ax = x; s_ay = y; s_aw = w; s_ah = h; s_room = room_hidden(); s_lay_full = s_full;
    place(STICK, x + m, strip ? y + (h - s) / 2 : y + h - m - s, s, s);
    bx = x + w - m - 3 * b - 2 * g; by = strip ? y + (h - 2 * b - g + b * 18 / 100) / 2 : y + h - m - 2 * b - g;
    for (i = 0; i < 6; i++) place(BX + i, bx + (i % 3) * (b + g), by + (i / 3) * (b + g) - (i % 3 == 0 ? 0 : b * 18 / 100), b, b);
    place(LB, bx, by - b - g - b * 18 / 100, b, b);                     /* there when the player adds them */
    place(RB, bx + b + g, by - b - g - b * 18 / 100, b, b);
    i = bx - (x + m + s);                               /* the room between the stick and the buttons */
    if (strip) {                                        /* a column there */
        int c = x + m + s + i / 2, d;
        tw = i - 2 * g; if (tw > b * 13 / 10) tw = b * 13 / 10;
        th = tw * 36 / 100; d = (h - 2 * m - 4 * th) / 3; if (d > th) d = th;
        for (i = 0; i < 4; i++) {
            static const int O[4] = { MENU, BACK, START, ROOM };
            int n = s_room ? 4 : 3;
            place(O[i], c - tw / 2, y + (h - n * th - (n - 1) * d) / 2 + i * (th + d), tw, th);
        }
    } else {
        int c = x + m + s + i / 2;
        if (2 * tw + 4 * g > i) { tw = (i - 4 * g) / 2; if (tw < th) tw = th; }
        place(BACK, c - tw - g, y + h - m - th, tw, th);
        place(START, c + g, y + h - m - th, tw, th);
        tw = th * 22 / 10;
        place(MENU, x + w - m - tw, y + m, tw, th);
        place(ROOM, x + w - m - 2 * tw - 2 * g, y + m, tw, th);
    }
    for (i = 0; i < N; i++) settle(i);
}

static void pad_out(void)
{
    XINPUT_GAMEPAD g;
    int i;
    memset(&g, 0, sizeof g);
    for (i = BX; i < N; i++) if (s_down[i]) g.wButtons |= K[i].bit;
    if (s_down[RT]) g.bRightTrigger = 255;
    if (s_down[LT]) g.bLeftTrigger = 255;
    if (s_down[STICK] && s_sx * s_sx + s_sy * s_sy > 0.05f) {           /* eight ways, each an eighth of the round */
        int d = (int)floorf(atan2f(-s_sy, s_sx) * 4.0f / 3.14159265f + 0.5f) & 7;
        static const WORD W8[8] = { XINPUT_GAMEPAD_DPAD_RIGHT, XINPUT_GAMEPAD_DPAD_RIGHT | XINPUT_GAMEPAD_DPAD_UP, XINPUT_GAMEPAD_DPAD_UP, XINPUT_GAMEPAD_DPAD_UP | XINPUT_GAMEPAD_DPAD_LEFT,
            XINPUT_GAMEPAD_DPAD_LEFT, XINPUT_GAMEPAD_DPAD_LEFT | XINPUT_GAMEPAD_DPAD_DOWN, XINPUT_GAMEPAD_DPAD_DOWN, XINPUT_GAMEPAD_DPAD_DOWN | XINPUT_GAMEPAD_DPAD_RIGHT };
        g.wButtons |= W8[d];
    }
    sdl3pad_set_touch(s_show, &g);
    s_changed = 1;
}

/* The control under a finger; a little beside it counts, the nearest first. */
static int at(int x, int y)
{
    int i, best = -1;
    float bd = 1.25f;
    for (i = 0; i < N; i++) {
        float dx = ((float)(x - s_c[i].x) - (float)s_c[i].w / 2) / ((float)s_c[i].w / 2), dy = ((float)(y - s_c[i].y) - (float)s_c[i].h / 2) / ((float)s_c[i].h / 2), d = sqrtf(dx * dx + dy * dy);
        if (!s_full && i != MENU && i != ROOM) continue;
        if (s_c[i].w && d < bd && (i != ROOM || room_hidden() || (s_edit && port_ui_root()))) { bd = d; best = i; }
    }
    return best;
}
int port_menu_open(void)
{
    extern int mvc2_overlay_shown(void);
    Share *s = port_share_room();
    return mvc2_overlay_shown() || (s && s->menu);
}
static int never(void) { static int v = -1; if (v < 0) { const char *e = getenv("MVC2_TOUCH"); v = !e || !*e ? 0 : *e == '0' ? 1 : 2; } return v; }

/* ---- the editor: every finger is its own ---- */
static int in(const Ctl *c, int x, int y) { return c->w && x >= c->x && x < c->x + c->w && y >= c->y && y < c->y + c->h; }
static void size(int pct)
{
    Own *o = &s_own[s_tall][s_sel];
    if (s_sel < 0) return;
    o->pct = pct < 50 ? 50 : pct > 250 ? 250 : pct;
    settle(s_sel); s_changed = 1;
}
static void tools(void)                                 /* their pictures and places, round s_px, s_py (the middle) */
{
    static const char *const T[TOOLS] = { "Smaller", "Bigger", "Remove", "Reset", "Done", "" };
    int i, k, u = (s_ew < s_eh ? s_ew : s_eh) * 9 / 100, w = u * 26 / 10, g = u / 5, sure = s_sure && SDL_GetTicks() - s_sure < 4000, mask = 0, n = 0, x, y, tw, each = 0;
    if (w * 5 + g * 6 > s_ew) { w = (s_ew - g * 6) / 5; }
    if (u > w * 42 / 100) u = w * 42 / 100;
    tw = 5 * w + 4 * g;
    if (!s_px) s_px = s_ew / 2, s_py = s_eh * 2 / 5;
    if (s_px < tw / 2) s_px = tw / 2;
    if (s_px > s_ew - tw / 2) s_px = s_ew - tw / 2;
    if (s_py < 2 * u) s_py = 2 * u;
    if (s_py > s_eh - 3 * u) s_py = s_eh - 3 * u;
    for (i = 0; i < N; i++) if (!s_own[s_tall][i].on) mask |= 1 << i, n++;
    for (i = 0; i < TOOLS; i++) {
        Ctl *c = &s_tool[i];
        int cw = i == T_HINT ? tw : w;
        if (c->w != cw || c->h != u || (i == T_HINT && s_tool_sel != s_sel) || (i == T_RESET && s_tool_sure != sure)) {
            char t[80];
            if (i != T_HINT) snprintf(t, sizeof t, "%s", i == T_RESET && sure ? "Sure?" : T[i]);
            else if (s_sel < 0) snprintf(t, sizeof t, "Drag a control to move it, tap it to change it");
            else snprintf(t, sizeof t, "%s: drag to move, two fingers to size", s_sel == STICK ? "Stick" : K[s_sel].name);
            unpaint(c); c->w = cw; c->h = u;
            c->px[0] = paint(cw, u, t, i == T_DONE ? RGB(70, 205, 90) : i == T_REMOVE || i == T_RESET ? RGB(240, 65, 65) : RGB(235, 238, 250), 0, 2);
            c->version = ++s_ver * 2;
        }
        c->x = i == T_HINT ? s_px - tw / 2 : s_px - tw / 2 + i * (w + g); c->y = i == T_HINT ? s_py - u - g : s_py;
    }
    s_tool_sel = s_sel; s_tool_sure = sure;
    if (n) { each = (tw - (n - 1) * g) / n; if (each > w) each = w; }
    x = s_px - (n * each + (n - 1) * g) / 2; y = s_py + u + g;
    for (i = k = 0; i < N; i++) {                       /* what was taken away, to bring back */
        Ctl *c = &s_chip[i];
        if (!(mask >> i & 1)) { unpaint(c); c->w = 0; continue; }
        if (c->w != each || c->h != u || !c->px[0]) {
            char t[24];
            snprintf(t, sizeof t, "+ %s", i == STICK ? "STICK" : K[i].name);
            unpaint(c); c->w = each; c->h = u; c->px[0] = paint(each, u, t, K[i].c, 0, 2); c->version = ++s_ver * 2;
        }
        c->x = x + k++ * (each + g); c->y = y;
    }
}
static void edit_over(void)
{
    Share *s = port_share_room();
    s_edit = 0; s_edit_want = 0; s_sel = s_drag = -1; s_sure = 0;
    memset(s_e, 0, sizeof s_e);
    if (s) { s->edit = 0; port_share_wake(s); }
    pad_out();
}
void port_touch_edit_done(void) { Share *g = port_share_game(); if (g) { g->edit = 0; port_share_wake(g); } else if (s_edit) edit_over(); }
static int edit_finger(uint64_t id, int x, int y, int what)
{
    int i, k = -1, slot = -1;
    for (i = 0; i < 2; i++) if (s_e[i].on && s_e[i].id == id) slot = i;
    s_changed = 1;
    if (what > 0) {
        for (i = 0; i < 2 && s_e[i].on; i++) {}
        if (i == 2) return 1;
        s_e[i].on = 1; s_e[i].id = id; s_e[i].x = x; s_e[i].y = y;
        if (i == 1 || s_e[1].on) {                      /* a second finger: the size */
            float dx = (float)(s_e[0].x - s_e[1].x), dy = (float)(s_e[0].y - s_e[1].y);
            s_pinch = s_sel >= 0 && s_drag != N ? sqrtf(dx * dx + dy * dy) : 0;
            if (s_sel >= 0) s_pinch_pct = s_own[s_tall][s_sel].pct;
            if (s_pinch < 8) s_pinch = 0;
            return 1;
        }
        s_moved = 0; s_drag = -1;
        for (i = 0; i < T_HINT; i++) if (in(&s_tool[i], x, y)) {
            Uint64 sure = s_sure;
            s_sure = 0;
            if (i == T_DONE) { edit_over(); return 1; }
            if (i == T_RESET) {
                if (!sure || SDL_GetTicks() - sure > 4000) { s_sure = SDL_GetTicks(); return 1; }
                own_usual(s_tall); s_sel = -1;
                for (k = 0; k < N; k++) { settle(k); own_save(k); }
            } else if (s_sel >= 0) {
                if (i == T_REMOVE) {
                    if (s_sel == MENU || s_sel == ROOM) return 1;        /* the way back here */
                    s_own[s_tall][s_sel].on = 0; settle(s_sel); own_save(s_sel); s_sel = -1;
                } else { size(s_own[s_tall][s_sel].pct + (i == T_BIG ? 10 : -10)); own_save(s_sel); }
            }
            return 1;
        }
        s_sure = 0;
        for (i = 0; i < N; i++) if (in(&s_chip[i], x, y)) { s_own[s_tall][i].on = 1; settle(i); own_save(i); s_sel = i; return 1; }
        if (in(&s_tool[T_HINT], x, y)) { s_drag = N; return 1; }
        if ((k = at(x, y)) >= 0) s_drag = k;
        s_sel = k;
        return 1;
    }
    if (slot < 0) return 1;
    if (what == 0) {
        int dx = x - s_e[slot].x, dy = y - s_e[slot].y;
        if (s_e[0].on && s_e[1].on) {
            float ax, ay;
            s_e[slot].x = x; s_e[slot].y = y;
            ax = (float)(s_e[0].x - s_e[1].x); ay = (float)(s_e[0].y - s_e[1].y);
            if (s_pinch > 0 && s_sel >= 0) { size((int)((float)s_pinch_pct * sqrtf(ax * ax + ay * ay) / s_pinch)); s_moved = 1; }
            return 1;
        }
        if (s_drag < 0 || (!s_moved && dx * dx + dy * dy < s_eh * s_eh / 6400)) return 1;     /* a tap is not a move */
        s_e[slot].x = x; s_e[slot].y = y; s_moved = 1;
        if (s_drag == N) { s_px += dx; s_py += dy; }
        else {
            Own *o = &s_own[s_tall][s_drag];
            Ctl *c = &s_c[s_drag];
            static float fx, fy; static int of = -1, lx, ly;     /* the finger's own way, so the edge does not eat it */
            if (of != s_drag || lx != c->x || ly != c->y) { fx = (float)c->x + (float)c->w / 2; fy = (float)c->y + (float)c->h / 2; }
            fx += (float)dx; fy += (float)dy;
            o->x = (int)((fx - (float)s_at.x) * 10000 / (float)s_at.w); o->y = (int)((fy - (float)s_at.y) * 10000 / (float)s_at.h);
            settle(s_drag); of = s_drag; lx = c->x; ly = c->y;
            o->x = (int)(((float)c->x + (float)c->w / 2 - (float)s_at.x) * 10000 / (float)s_at.w); o->y = (int)(((float)c->y + (float)c->h / 2 - (float)s_at.y) * 10000 / (float)s_at.h);
            fx = (float)c->x + (float)c->w / 2; fy = (float)c->y + (float)c->h / 2;
        }
        return 1;
    }
    s_e[slot].on = 0;
    if (s_moved && s_sel >= 0) own_save(s_sel);
    s_drag = -1; s_pinch = 0;                           /* the finger left of two moves nothing */
    if (!s_e[0].on && !s_e[1].on) s_moved = 0;
    return 1;
}
static void one(TouchPic *o, int id, const Ctl *c, int j) { memset(o, 0, sizeof *o); o->a = 1; o->id = id; o->x = c->x; o->y = c->y; o->w = c->w; o->h = c->h; o->px = c->px[j]; o->version = c->version + (uint32_t)j; }

int port_touch_finger(uint64_t id, int x, int y, int what)
{
    int i, k, slot = -1, menu = 0, seen = s_full || s_fade > 0.3f;
    if (never() == 1) return 0;
    s_touched = SDL_GetTicks();
    if (s_edit) return edit_finger(id, x, y, what);
    for (i = 0; i < 10; i++) if (s_f[i].on && s_f[i].id == id) slot = i;
    if (what > 0) {
        if (!s_show || !s_ready || !seen) return 0;             /* the first touch only brings them */
        k = at(x, y);
        if (port_menu_open() && k != MENU) return 0;       /* the F1 menu is over them */
        if (k < 0) return 0;
        for (i = 0; i < 10 && s_f[i].on; i++) {}
        if (i == 10) return 1;
        s_f[slot = i].on = 1; s_f[i].id = id; s_f[i].k = k;
        if (k == MENU) menu = 2; else if (k == ROOM) menu = 3;
    } else if (slot < 0) return 0;
    k = s_f[slot].k;
    if (what < 0) s_f[slot].on = 0;
    else if (k == STICK) { s_sx = ((float)(x - s_c[k].x) - (float)s_c[k].w / 2) / ((float)s_c[k].w / 2); s_sy = ((float)(y - s_c[k].y) - (float)s_c[k].h / 2) / ((float)s_c[k].h / 2); }
    else if (k < START && (i = at(x, y)) > STICK && i < START) s_f[slot].k = i;       /* a finger slides from button to button */
    memset(s_down, 0, sizeof s_down);
    for (i = 0; i < 10; i++) if (s_f[i].on) s_down[s_f[i].k] = 1;
    pad_out();
    return menu ? menu : 1;
}

int port_touch_tick(void)
{
    static int touch = -1;
    int n = 0, show, r;
    Uint64 pad = sdl3pad_last_used(&n);
    if (touch < 0) { int c = 0; SDL_TouchID *t = SDL_GetTouchDevices(&c); touch = c > 0; SDL_free(t); }
    show = never() == 1 ? 0 : never() == 2 ? 1 : s_touched > pad || (touch && !n && !pad);
    if (n && s_touched && s_touched > pad && SDL_GetTicks() - s_touched > 20000) show = 0;     /* a pad is there after all */
    { extern volatile int port_first_run_open; if (port_first_run_open) show = 0; }
    { Share *s = port_share_room(); uint32_t v = s ? s->controls : 0; if (v) s_want = (int)v - 1; }        /* set in the room's game */
    r = never() == 2 || port_touch_setting();
    {   /* the editor opens and closes */
        Share *s = port_share_room();
        if (s_edit && s_edit_room && (!s || !s->edit)) edit_over();
        if (!s_edit && (s_edit_want || (s && s->edit))) { s_edit = 1; s_edit_room = s != NULL; s_edit_want = 0; s_sel = s_drag = -1; s_px = 0; memset(s_e, 0, sizeof s_e); memset(s_f, 0, sizeof s_f); memset(s_down, 0, sizeof s_down); pad_out(); }
        if (s_edit) { show = r = 1; if (s_sure && SDL_GetTicks() - s_sure > 4000) { s_sure = 0; s_changed = 1; } }
    }
    if (r != s_full) { s_full = r; s_changed = 1; memset(s_f, 0, sizeof s_f); memset(s_down, 0, sizeof s_down); pad_out(); }
    {   /* MENU alone: there for a while after a touch, then it fades */
        Uint64 t = SDL_GetTicks() - s_touched;
        float a = s_full ? 1.0f : !s_show || !s_touched ? 0.0f : t < 2500 ? 1.0f : t < 3200 ? 1.0f - (float)(t - 2500) / 700.0f : 0.0f;
        int i;
        if (s_show) for (i = 0; i < 10; i++) if (s_f[i].on) a = 1.0f;
        static int after;                               /* drawn twice more once it is gone, should the last picture have been lost */
        i = s_full || t < 3500 ? 0 : t < 4500 ? 1 : 2;
        if (i != after) { if (i) s_changed = 1; after = i; }
        if (a != s_fade) { s_fade = a; s_changed = 1; }
    }
    if (show != s_show) { s_show = show; if (!show) { memset(s_f, 0, sizeof s_f); memset(s_down, 0, sizeof s_down); } pad_out(); }
    r = s_changed; s_changed = 0;
    return r;
}

int port_touch_pics(TouchPic *o, int x, int y, int w, int h, int strip, int W, int H)
{
    int i, n = 0;
    if (!s_show || w < 64 || h < 64) return 0;
    if (!s_full && s_fade <= 0) return 0;
    if (x != s_ax || y != s_ay || w != s_aw || h != s_ah || s_room != room_hidden() || s_lay_full != s_full || s_ew != W || s_eh != H) { s_ew = W; s_eh = H; s_px = 0; layout(x, y, w, h, strip, W, H); }
    if (s_edit) {
        static const uint32_t dim = 0x73000000u;
        static Ctl d;
        d.px[0] = (uint32_t *)(uintptr_t)&dim; d.w = d.h = 1;
        one(&o[n], ID_DIM, &d, 0); o[n].dw = W; o[n++].dh = H;
        for (i = 0; i < N; i++) {
            if (!s_c[i].w || (i == ROOM && !port_ui_root())) continue;
            one(&o[n++], i, &s_c[i], i == s_sel);
        }
        if (s_drag < 0 || s_drag == N || !s_moved) {    /* the tools, out of the way while a control moves */
            tools();
            for (i = 0; i < TOOLS; i++) { if ((i == T_REMOVE && (s_sel < 0 || s_sel == MENU || s_sel == ROOM)) || (i < T_REMOVE && s_sel < 0)) { one(&o[n], ID_TOOL + i, &s_tool[i], 0); o[n++].a = 0.35f; continue; } one(&o[n++], ID_TOOL + i, &s_tool[i], 0); }
            for (i = 0; i < N; i++) if (s_chip[i].w) one(&o[n++], ID_CHIP + i, &s_chip[i], 0);
        }
        return n;
    }
    for (i = 0; i < N; i++) {
        Ctl *c = &s_c[i];
        int on = i != STICK && s_down[i];
        if (!s_full && i != MENU && i != ROOM) continue;
        if ((port_menu_open() && i != MENU) || (i == ROOM && !room_hidden()) || !c->px[on]) continue;
        o[n].dw = o[n].dh = 0; o[n].a = s_fade; o[n].id = i; o[n].x = c->x; o[n].y = c->y; o[n].w = c->w; o[n].h = c->h; o[n].px = c->px[on]; o[n++].version = c->version + (uint32_t)on;
        if (i == STICK && s_knob.px[0]) {
            float l = sqrtf(s_sx * s_sx + s_sy * s_sy), f = s_down[STICK] ? (l > 0.62f ? 0.62f / l : 1) : 0;
            s_kx = c->x + c->w / 2 + (int)(s_sx * f * (float)c->w / 2) - s_knob.w / 2; s_ky = c->y + c->h / 2 + (int)(s_sy * f * (float)c->h / 2) - s_knob.h / 2;
            o[n].dw = o[n].dh = 0; o[n].a = s_fade; o[n].id = N; o[n].x = s_kx; o[n].y = s_ky; o[n].w = o[n].h = s_knob.w; o[n].px = s_knob.px[0]; o[n++].version = s_knob.version;
        }
    }
    return n;
}
