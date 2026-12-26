/* touch.c - the controls on a touch screen: a stick for eight directions, the six buttons the game plays with in the
 * arcade's two rows, START, BACK and MENU (F1), and ROOM while a room's panel is hidden (F2). They come when the screen is touched, or when there is no controller, and
 * go when a controller is used. What they press is part of the first pad (input/sdl3_pad.h).
 * The menu can turn them off (Android): then a touch only brings MENU (and ROOM), which fade away again.
 * MVC2_TOUCH=1 shows them always, 0 never. */
#include <windows.h>
#include <SDL3/SDL.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include "input/sdl3_pad.h"
#include "mvc2_ui.h"
#include "touch.h"
#include "share.h"

enum { STICK, BX, BY, RT, BA, BB, LT, START, BACK, MENU, ROOM, N };
static const struct { const char *name; WORD bit; COLORREF c; } K[N] = {
    { "", 0, RGB(235, 238, 250) },
    { "X", XINPUT_GAMEPAD_X, RGB(70, 130, 255) }, { "Y", XINPUT_GAMEPAD_Y, RGB(255, 205, 40) }, { "RT", 0, RGB(235, 238, 250) },
    { "A", XINPUT_GAMEPAD_A, RGB(70, 205, 90) }, { "B", XINPUT_GAMEPAD_B, RGB(240, 65, 65) }, { "LT", 0, RGB(235, 238, 250) },
    { "START", XINPUT_GAMEPAD_START, RGB(235, 238, 250) }, { "BACK", XINPUT_GAMEPAD_BACK, RGB(235, 238, 250) }, { "MENU", 0, RGB(255, 225, 40) }, { "ROOM", 0, RGB(120, 160, 255) },
};
typedef struct { int x, y, w, h; uint32_t version; uint32_t *px[2]; } Ctl;     /* its picture let go and pressed */
static Ctl s_c[N], s_knob;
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

static float cover(float d) { return d <= -0.5f ? 1.0f : d >= 0.5f ? 0.0f : 0.5f - d; }

/* A rounded shape with a ring in the control's colour and its name, premultiplied. */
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
        float txt = (float)(t[y * w + x] >> 8 & 255) / 255, base = on ? 0.62f : 0.30f, a, cr, cg, cb;
        if (cross) { float u = fabsf(px) / R, v = fabsf(py) / R, m = u > v ? u : v, l = u > v ? v : u; if (m > 0.62f && m < 0.86f && l < (0.86f - m)) txt = 0.8f; }
        cr = on ? GetRValue(c) * 0.75f : 14; cg = on ? GetGValue(c) * 0.75f : 18; cb = on ? GetBValue(c) * 0.75f : 48;
        a = in * base; cr *= a; cg *= a; cb *= a;
        cr = cr * (1 - edge) + GetRValue(c) * edge * 0.9f; cg = cg * (1 - edge) + GetGValue(c) * edge * 0.9f; cb = cb * (1 - edge) + GetBValue(c) * edge * 0.9f; a = a * (1 - edge) + edge * 0.9f;
        cr = cr * (1 - txt) + 255 * txt * 0.95f; cg = cg * (1 - txt) + 255 * txt * 0.95f; cb = cb * (1 - txt) + 255 * txt * 0.95f; a = a * (1 - txt) + txt * 0.95f;
        o[y * w + x] = (uint32_t)(a * 255 + 0.5f) << 24 | (uint32_t)(cr + 0.5f) << 16 | (uint32_t)(cg + 0.5f) << 8 | (uint32_t)(cb + 0.5f);
    }
    DeleteDC(dc); DeleteObject(bm);
    return o;
}
static void place(int k, int x, int y, int w, int h) { s_c[k].x = x; s_c[k].y = y; s_c[k].w = w; s_c[k].h = h; }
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
static void layout(int x, int y, int w, int h, int strip)
{
    int i, b = h * 17 / 100, g = b * 12 / 100, m = h * 4 / 100, bx, by, s = h * 42 / 100, th = h * 7 / 100, tw = th * 22 / 10;
    if (strip) { int u = h * 5 / 2; b = u * 13 / 100; s = u * 34 / 100; g = b * 11 / 100; m = u * 3 / 100; }
    else if (w < h * 3 / 2) { b = b * 85 / 100; s = s * 80 / 100; g = b * 12 / 100; }        /* a narrow place: a room with its panel */
    if (!s_full) th = (w < h ? w : h) * 9 / 100, tw = th * 22 / 10;       /* MENU alone */
    if (b < 16) b = 16;
    s_ax = x; s_ay = y; s_aw = w; s_ah = h; s_room = room_hidden(); s_lay_full = s_full;
    place(STICK, x + m, strip ? y + (h - s) / 2 : y + h - m - s, s, s);
    bx = x + w - m - 3 * b - 2 * g; by = strip ? y + (h - 2 * b - g + b * 18 / 100) / 2 : y + h - m - 2 * b - g;
    for (i = 0; i < 6; i++) place(BX + i, bx + (i % 3) * (b + g), by + (i / 3) * (b + g) - (i % 3 == 0 ? 0 : b * 18 / 100), b, b);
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
    s_ver++;
    for (i = 0; i < N; i++) {
        int j;
        for (j = 0; j < 2; j++) { free(s_c[i].px[j]); s_c[i].px[j] = i == STICK && j ? NULL : paint(s_c[i].w, s_c[i].h, K[i].name, K[i].c, j, i == STICK); }
        s_c[i].version = s_ver * 2;
    }
    s_knob.w = s_knob.h = s * 36 / 100;
    free(s_knob.px[0]); s_knob.px[0] = paint(s_knob.w, s_knob.h, "", RGB(235, 238, 250), 1, 0); s_knob.version = s_ver;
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
        if (s_c[i].w && d < bd && (i != ROOM || room_hidden())) { bd = d; best = i; }
    }
    return best;
}
int port_menu_open(void)
{
    extern int mvc2_overlay_active(void);
    Share *s = port_share_room();
    return mvc2_overlay_active() || (s && s->menu);
}
static int never(void) { static int v = -1; if (v < 0) { const char *e = getenv("MVC2_TOUCH"); v = !e || !*e ? 0 : *e == '0' ? 1 : 2; } return v; }

int port_touch_finger(uint64_t id, int x, int y, int what)
{
    int i, k, slot = -1, menu = 0, seen = s_full || s_fade > 0.3f;
    if (never() == 1) return 0;
    s_touched = SDL_GetTicks();
    for (i = 0; i < 10; i++) if (s_f[i].on && s_f[i].id == id) slot = i;
    if (what > 0) {
        if (!s_show || !s_c[0].w || !seen) return 0;             /* the first touch only brings them */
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

int port_touch_pics(TouchPic *o, int x, int y, int w, int h, int strip)
{
    int i, n = 0;
    if (!s_show || w < 64 || h < 64) return 0;
    if (!s_full && s_fade <= 0) return 0;
    if (x != s_ax || y != s_ay || w != s_aw || h != s_ah || s_room != room_hidden() || s_lay_full != s_full) layout(x, y, w, h, strip);
    for (i = 0; i < N; i++) {
        Ctl *c = &s_c[i];
        int on = i != STICK && s_down[i];
        if (!s_full && i != MENU && i != ROOM) continue;
        if ((port_menu_open() && i != MENU) || (i == ROOM && !room_hidden()) || !c->px[on]) continue;
        o[n].a = s_fade; o[n].id = i; o[n].x = c->x; o[n].y = c->y; o[n].w = c->w; o[n].h = c->h; o[n].px = c->px[on]; o[n++].version = c->version + (uint32_t)on;
        if (i == STICK && s_knob.px[0]) {
            float l = sqrtf(s_sx * s_sx + s_sy * s_sy), f = s_down[STICK] ? (l > 0.62f ? 0.62f / l : 1) : 0;
            s_kx = c->x + c->w / 2 + (int)(s_sx * f * (float)c->w / 2) - s_knob.w / 2; s_ky = c->y + c->h / 2 + (int)(s_sy * f * (float)c->h / 2) - s_knob.h / 2;
            o[n].a = s_fade; o[n].id = N; o[n].x = s_kx; o[n].y = s_ky; o[n].w = o[n].h = s_knob.w; o[n].px = s_knob.px[0]; o[n++].version = s_knob.version;
        }
    }
    return n;
}
