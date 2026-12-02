/*
 * The ESC "Do you want to quit?" prompt and the F1 settings menu, after NHL Hitz 2003's, drawn in the look of the
 * game's manual and strategy guide (mvc2_ui.c, shared with config.exe).
 *
 * A layered, non-activating popup owned by the game window and sized to its client area: the last frame stays
 * underneath, dimmed. While it is up the keyboard and controller 1 go to the overlay and the game is paused: its
 * pushbuffer thread waits in the flip (mvc2_overlay_flip_wait), the sound holds its place, and every pad reads neutral.
 *
 * Choices are saved at once in data\settings.ini beside the game (mvc2_paths.c), [display]. Render scale and hi-res textures
 * apply when the game resumes; the others at once.
 *
 * Hi-res textures without the pack installed: Enter or A downloads and installs it in the background
 * (installer/texture_job.c) and the row shows how far it is; the game uses it from the next stage or menu.
 *
 * Keys: F1 settings, Esc quit prompt. In them: Up/Down choose, Left/Right change, Enter confirms, Esc closes; Y and N in
 * the prompt. Controller 1: Back + Start opens settings, D-pad or left stick moves, A confirms, B or Start closes.
 */
#include <windows.h>
#include <xinput.h>   /* XINPUT_STATE and its button bits only: the pad is read through the toolkit */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "video/gpu_present.h"
#include "mvc2_ui.h"
#include "texture_job.h"

extern HWND xbox_fb_window(void);
extern int  xbox_fb_is_fullscreen(void);
extern void xbox_fb_toggle_fullscreen(void);
extern void (*xbox_fb_fullscreen_changed)(int);
extern int  (*xbox_fb_key_hook)(unsigned vk, long lparam, int down);
extern void (*xbox_fb_tick_hook)(void);
extern void xbox_InputKeysClear(void);
extern void xa2_set_muted(int muted);
extern volatile int xbox_input_block, xbox_input_back_start, xbox_apu_hold;
extern void mvc2_video_request(int scale, int hires, int sprite_filter, int smooth, int sharpen);
extern int mvc2_pack_count(void);
extern void mvc2_pack_rescan(void);

/* The pack is there: found by the renderer, or just installed from this menu (the renderer picks it up next). */
static int pack_ok(void) { return mvc2_pack_count() || tj_state() == TJ_DONE; }
extern int mvc2_unlocks_setting(void), mvc2_unlocks_active(void);
extern void mvc2_unlocks_set(int on);
extern int mvc2_rumble_strong_setting(void);
extern void mvc2_rumble_strong_set(int on);
extern int mvc2_border_count(void), mvc2_border_current(void);
extern const char *mvc2_border_name(int i);
extern void mvc2_border_select(int i), mvc2_border_rescan(void);
/* Controller 1 as the game reads it (SDL3, toolkit patch 0024), before mapping: XINPUT_STATE layout, so any pad works. */
extern DWORD xbox_InputHostState(DWORD port, void *state);

static volatile int s_active;
static int s_settings, s_sel, s_armed, s_quit_yes;
static HWND s_win;
static int s_cw, s_ch, s_ox, s_oy;
static int s_pad_valid, s_unblock_wait, s_chord_held;
static DWORD s_unblock_t;

static int s_scale = 1, s_stretch, s_vsync = 1, s_upscaling, s_hires = 1, s_sprite, s_smooth, s_sharpen;
static void log_video(const char *why);

/* ---- settings.ini ------------------------------------------------------- */

static int cfg_path(char *out, size_t n)
{
    extern const char *mvc2_data_dir(void);
    snprintf(out, n, "%s\\settings.ini", mvc2_data_dir());
    return 1;
}

static int cfg_get(const char *key, int def)
{
    char path[MAX_PATH];
    return cfg_path(path, sizeof path) ? (int)GetPrivateProfileIntA("display", key, def, path) : def;
}

static void cfg_put(const char *key, int v)
{
    char path[MAX_PATH], val[16];
    if (!cfg_path(path, sizeof path))
        return;
    snprintf(val, sizeof val, "%d", v);
    WritePrivateProfileStringA("display", key, val, path);
}

/* ---- the menu's lines ---------------------------------------------------- */

enum { IT_RES, IT_UP, IT_SPRITE, IT_SMOOTH, IT_SHARPEN, IT_FS, IT_STRETCH, IT_BORDER, IT_VSYNC, IT_HIRES, IT_RUMBLE, IT_UNLOCK, IT_CLOSE, IT_QUIT, SET_ITEMS };

static const char *const SET_LABEL[SET_ITEMS] = {
    "Render Scale", "Upscaling", "Sprite filter", "Smoothing", "Sharpen", "Fullscreen", "Stretch image", "Border", "VSync", "Hi-res textures", "Strong rumble", "Unlock everything", "Close menu", "Quit game" };
static const char *const SET_RES[3] = { "Original", "Medium", "High" };
static const char *const SET_OFFON[2] = { "Off", "On" };
static const char *const SET_SPRITE[4] = { "Off", "xBR", "OmniScale", "ScaleFX" };
static const char *const SET_LEVEL[3] = { "Off", "Low", "High" };
static const char *const SET_STRETCH[2] = { "Off (4:3)", "On (fills window)" };

static int set_count(int i)
{
    switch (i) {
    case IT_RES: return 3;
    case IT_SPRITE: return 4;
    case IT_SMOOTH: case IT_SHARPEN: return s_sprite ? 3 : 0;
    case IT_UP: case IT_FS: case IT_STRETCH: case IT_VSYNC: case IT_RUMBLE: case IT_UNLOCK: return 2;
    case IT_HIRES: return pack_ok() ? 2 : 0;
    case IT_BORDER: return s_stretch ? 0 : mvc2_border_count() + 1;   /* None, then each picture */
    }
    return 0;
}

static int set_get(int i)
{
    switch (i) {
    case IT_RES: return s_scale - 1;
    case IT_UP: return s_upscaling;
    case IT_SPRITE: return s_sprite;
    case IT_SMOOTH: return s_smooth;
    case IT_SHARPEN: return s_sharpen;
    case IT_HIRES: return s_hires;
    case IT_FS: return xbox_fb_is_fullscreen() ? 1 : 0;
    case IT_STRETCH: return s_stretch;
    case IT_VSYNC: return s_vsync;
    case IT_RUMBLE: return mvc2_rumble_strong_setting();
    case IT_UNLOCK: return mvc2_unlocks_setting();
    case IT_BORDER: return mvc2_border_current() + 1;
    }
    return 0;
}

static const char *set_text(int i)
{
    int v = set_get(i);
    switch (i) {
    case IT_RES: return SET_RES[v];
    case IT_SPRITE: return SET_SPRITE[v];
    case IT_SMOOTH: case IT_SHARPEN: return s_sprite ? SET_LEVEL[v] : "Needs a sprite filter";
    case IT_STRETCH: return SET_STRETCH[v];
    case IT_UP: case IT_FS: case IT_VSYNC: case IT_RUMBLE: return SET_OFFON[v];
    case IT_HIRES:
        if (pack_ok()) return SET_OFFON[v];
        {   /* short enough for the row; the hint under the menu has the whole line */
            static char t[48];
            int st = tj_state();
            if (st == TJ_RUNNING) {
                tj_short(t, sizeof t);
                return t;
            }
            return st == TJ_FAILED ? "Retry download" : st == TJ_STOPPED ? "Resume download" : "Download";
        }
    case IT_BORDER: return s_stretch ? "Stretch image is on" : mvc2_border_name(v - 1);
    /* Applied when the game starts: say so until it has been restarted. */
    case IT_UNLOCK: return v == mvc2_unlocks_active() ? SET_OFFON[v] : (v ? "On: restart the game" : "Off: restart the game");
    }
    return "";
}

static void set_put(int i, int v)
{
    switch (i) {
    case IT_RES: s_scale = v + 1; cfg_put("resolution_scale", s_scale); break;
    case IT_UP: s_upscaling = v; cfg_put("upscaling", v); gpu_present_set_upscale(v); break;
    case IT_SPRITE: s_sprite = v; cfg_put("sprite_filter", v); break;
    case IT_SMOOTH: s_smooth = v; cfg_put("sprite_smoothing", v); break;
    case IT_SHARPEN: s_sharpen = v; cfg_put("sprite_sharpen", v); break;
    case IT_FS: xbox_fb_toggle_fullscreen(); break;
    case IT_STRETCH: s_stretch = v; cfg_put("stretch", v); gpu_present_set_stretch(v); break;
    case IT_VSYNC: s_vsync = v; cfg_put("vsync", v); gpu_present_set_vsync(v); break;
    case IT_HIRES: s_hires = v; cfg_put("hires_textures", v); break;
    case IT_RUMBLE: mvc2_rumble_strong_set(v); break;
    case IT_UNLOCK: mvc2_unlocks_set(v); break;
    case IT_BORDER: mvc2_border_select(v - 1); break;
    }
    mvc2_video_request(s_scale, s_hires, s_sprite, s_smooth, s_sharpen);
}

/* ---- drawing --------------------------------------------------------------- */

typedef struct { HDC sdc, mdc; HBITMAP bm; HGDIOBJ oldbm; uint32_t *px; int cw, ch; POINT o; } Canvas;

static int canvas_begin(Canvas *c)
{
    RECT cr;
    BITMAPINFO bi;
    void *bits = NULL;
    HWND game = xbox_fb_window();
    int i;

    c->o.x = c->o.y = 0;
    if (!s_win || !game || IsIconic(game))
        return 0;
    GetClientRect(game, &cr);
    ClientToScreen(game, &c->o);
    c->cw = cr.right; c->ch = cr.bottom;
    if (c->cw <= 0 || c->ch <= 0)
        return 0;
    memset(&bi, 0, sizeof bi);
    bi.bmiHeader.biSize = sizeof bi.bmiHeader;
    bi.bmiHeader.biWidth = c->cw; bi.bmiHeader.biHeight = -c->ch;
    bi.bmiHeader.biPlanes = 1; bi.bmiHeader.biBitCount = 32; bi.bmiHeader.biCompression = BI_RGB;
    c->sdc = GetDC(NULL);
    c->mdc = CreateCompatibleDC(c->sdc);
    c->bm = CreateDIBSection(c->sdc, &bi, DIB_RGB_COLORS, &bits, NULL, 0);
    if (!c->bm || !bits) {
        if (c->bm) DeleteObject(c->bm);
        DeleteDC(c->mdc);
        ReleaseDC(NULL, c->sdc);
        return 0;
    }
    c->oldbm = SelectObject(c->mdc, c->bm);
    c->px = (uint32_t *)bits;
    for (i = 0; i < c->cw * c->ch; i++)
        c->px[i] = 0x96000000u;                     /* dim: black, alpha 150 */
    SetBkMode(c->mdc, TRANSPARENT);
    return 1;
}

static void canvas_end(Canvas *c, int dx, int dy, int dw, int dh)
{
    BLENDFUNCTION bf;
    POINT p0 = { 0, 0 };
    SIZE sz;
    int x, y;

    GdiFlush();
    for (y = dy; y < dy + dh; y++)                  /* the dialog itself is opaque */
        for (x = dx; x < dx + dw; x++)
            c->px[(size_t)y * c->cw + x] |= 0xFF000000u;
    bf.BlendOp = AC_SRC_OVER; bf.BlendFlags = 0; bf.SourceConstantAlpha = 255; bf.AlphaFormat = AC_SRC_ALPHA;
    sz.cx = c->cw; sz.cy = c->ch;
    UpdateLayeredWindow(s_win, c->sdc, &c->o, &sz, c->mdc, &p0, 0, &bf, ULW_ALPHA);
    s_cw = c->cw; s_ch = c->ch; s_ox = c->o.x; s_oy = c->o.y;
    SelectObject(c->mdc, c->oldbm);
    DeleteObject(c->bm);
    DeleteDC(c->mdc);
    ReleaseDC(NULL, c->sdc);
}

/* The menus in the look of the manual and strategy guide (mvc2_ui.c, shared with config.exe). Laid out at a base
 * size and scaled to the game window, so every line fits a 640x480 window too. */
#define SET_BASE_W 790                   /* 600 of settings, the art column to their right */
#define SET_CONTENT_W 600
#define SET_BASE_H 636
#define QUIT_BASE_W 640
#define QUIT_CONTENT_W 470
#define QUIT_BASE_H 236
#define STRIP_TEXT "MARVEL VS. CAPCOM 2   RECOMP"

static HICON badge(void)
{
    static HICON icon;
    if (!icon) icon = (HICON)LoadImageA(GetModuleHandleA(NULL), MAKEINTRESOURCEA(1), IMAGE_ICON, 256, 256, 0);
    return icon;
}

static void art_column(Canvas *c, const UiFonts *f, int x, int top, int right, int bottom, int with_plate)
{
    static const char *const LINES[] = { "Recompiled for Windows" };
    RECT art;
    SetRect(&art, x, top, right, bottom);
    ui_art_panel(c->mdc, f, &art, badge(), with_plate ? "MvC2 RECOMP" : NULL, LINES, with_plate ? 1 : 0);
}

static float fit_scale(const Canvas *c, int bw, int bh)
{
    float sx = c->cw * 0.95f / bw, sy = c->ch * 0.95f / bh;
    return sx < sy ? sx : sy;
}

static int row_disabled(int i)
{
    return ((i == IT_SMOOTH || i == IT_SHARPEN) && !s_sprite)
        || (i == IT_BORDER && s_stretch);
}

static void draw_settings(void)
{
    Canvas c;
    UiFonts f;
    RECT dr, band, row, hint, b0, b1;
    int dw, dh, dx, dy, i, x0, x1;
    float s;

    if (!canvas_begin(&c))
        return;
    s = fit_scale(&c, SET_BASE_W, SET_BASE_H);
    ui_fonts_make(&f, s);
    dw = ui_px(&f, SET_BASE_W); dh = ui_px(&f, SET_BASE_H);
    dx = (c.cw - dw) / 2; dy = (c.ch - dh) / 2;
    SetRect(&dr, dx, dy, dx + dw, dy + dh);
    IntersectClipRect(c.mdc, dr.left, dr.top, dr.right, dr.bottom);
    ui_background(c.mdc, &dr);
    SetRect(&band, dx + ui_px(&f, 26), dy + ui_px(&f, 12), dx + ui_px(&f, SET_CONTENT_W) - ui_px(&f, 18), dy + ui_px(&f, 86));
    {   /* the strip names the music track playing, the name a custom song takes (music\README.txt) */
        extern const char *mvc2_music_now(char *buf, size_t n);
        char now[48], strip[80];
        const char *m = mvc2_music_now(now, sizeof now);
        if (m) { snprintf(strip, sizeof strip, "MUSIC: %s", m); CharUpperA(strip); }
        ui_header(c.mdc, &f, &band, m ? strip : STRIP_TEXT, "SETTINGS", NULL, 0, 0, -1, NULL);
    }
    x0 = dx + ui_px(&f, 26); x1 = dx + ui_px(&f, SET_CONTENT_W) - ui_px(&f, 26);
    for (i = 0; i < IT_CLOSE; i++) {
        char val[64];
        int y = dy + ui_px(&f, 98) + i * ui_px(&f, 35);
        SetRect(&row, x0, y, x1, y + ui_px(&f, 30));
        snprintf(val, sizeof val, "%s", set_count(i) || row_disabled(i) || i == IT_HIRES ? set_text(i) : "");
        ui_option_row(c.mdc, &f, &row, SET_LABEL[i], val, i == s_sel, 0, row_disabled(i), NULL, NULL);
    }
    {
        int y = dy + ui_px(&f, 98) + IT_CLOSE * ui_px(&f, 35) + ui_px(&f, 8), bw = (x1 - x0 - ui_px(&f, 12)) / 2;
        SetRect(&b0, x0, y, x0 + bw, y + ui_px(&f, 38));
        SetRect(&b1, x1 - bw, y, x1, y + ui_px(&f, 38));
        ui_button(c.mdc, &f, &b0, "CLOSE MENU", 0, s_sel == IT_CLOSE, 0);
        ui_button(c.mdc, &f, &b1, s_armed ? "PRESS AGAIN TO QUIT" : "QUIT GAME", 1, s_sel == IT_QUIT, 0);
        SetRect(&hint, x0, b0.bottom + ui_px(&f, 6), x1, dy + dh - ui_px(&f, 4));
    }
    if (s_sel == IT_HIRES && !pack_ok()) {
        char line[200], msg[400];
        int st = tj_state();
        tj_text(line, sizeof line);
        snprintf(msg, sizeof msg, st == TJ_IDLE
                 ? "The hi-res texture pack is not installed. Enter or A downloads it (635 MB) and installs it while you "
                   "play; the game uses it from the next stage or menu."
                 : st == TJ_RUNNING ? "Hi-res texture pack: %s. It carries on while you play; Enter or A stops it (the "
                                      "download so far is kept)."
                                    : "Hi-res texture pack: %s", line);
        ui_text(c.mdc, f.fine, st == TJ_FAILED ? UI_YELLOW : UI_TEXT, &hint, msg, DT_LEFT | DT_WORDBREAK);
    } else
        ui_text(c.mdc, f.fine, UI_TEXT, &hint,
                "Up/Down choose, Left/Right change, Enter or A confirms. Saved at once. Render scale, sprite filters and hi-res "
                "textures apply when you close this; Unlock everything when the game next starts. F1, Esc or B closes.",
                DT_LEFT | DT_WORDBREAK);
    art_column(&c, &f, dx + ui_px(&f, SET_CONTENT_W - 14), dy, dx + dw, dy + dh, 1);
    {   /* the box's frame */
        HPEN pen = CreatePen(PS_SOLID, ui_px(&f, 4), UI_WHITE);
        HGDIOBJ op = SelectObject(c.mdc, pen), ob = SelectObject(c.mdc, GetStockObject(NULL_BRUSH));
        Rectangle(c.mdc, dr.left + 1, dr.top + 1, dr.right - 1, dr.bottom - 1);
        SelectObject(c.mdc, op); SelectObject(c.mdc, ob);
        DeleteObject(pen);
    }
    SelectClipRgn(c.mdc, NULL);
    ui_fonts_free(&f);
    canvas_end(&c, dx, dy, dw, dh);
}

static void draw_quit(void)
{
    Canvas c;
    UiFonts f;
    RECT dr, band, t, btn[2];
    int dw, dh, dx, dy, bw, bh, by, i;
    float s;

    if (!canvas_begin(&c))
        return;
    s = fit_scale(&c, QUIT_BASE_W, QUIT_BASE_H) * 0.8f;   /* a smaller box than the settings */
    if (s * QUIT_BASE_W < 300) s = fit_scale(&c, QUIT_BASE_W, QUIT_BASE_H);
    ui_fonts_make(&f, s);
    dw = ui_px(&f, QUIT_BASE_W); dh = ui_px(&f, QUIT_BASE_H);
    dx = (c.cw - dw) / 2; dy = (c.ch - dh) / 2;
    SetRect(&dr, dx, dy, dx + dw, dy + dh);
    IntersectClipRect(c.mdc, dr.left, dr.top, dr.right, dr.bottom);
    ui_background(c.mdc, &dr);
    SetRect(&band, dx + ui_px(&f, 26), dy + ui_px(&f, 12), dx + ui_px(&f, QUIT_CONTENT_W) - ui_px(&f, 18), dy + ui_px(&f, 86));
    ui_header(c.mdc, &f, &band, "MvC2 RECOMP", "QUIT GAME?", NULL, 0, 0, -1, NULL);
    SetRect(&t, dx + ui_px(&f, 28), dy + ui_px(&f, 92), dx + ui_px(&f, QUIT_CONTENT_W) - ui_px(&f, 28), dy + ui_px(&f, 128));
    ui_text(c.mdc, f.body, UI_WHITE, &t, "Do you want to quit the game?", DT_LEFT | DT_VCENTER | DT_SINGLELINE);
    bw = ui_px(&f, 190); bh = ui_px(&f, 46);   /* in the left 470 */ by = dy + dh - bh - ui_px(&f, 26);
    SetRect(&btn[0], dx + ui_px(&f, 28), by, dx + ui_px(&f, 28) + bw, by + bh);
    SetRect(&btn[1], dx + ui_px(&f, QUIT_CONTENT_W) - ui_px(&f, 28) - bw, by, dx + ui_px(&f, QUIT_CONTENT_W) - ui_px(&f, 28), by + bh);
    for (i = 0; i < 2; i++)
        ui_button(c.mdc, &f, &btn[i], i ? "YES" : "NO", i == 1, s_quit_yes == i, 0);
    art_column(&c, &f, dx + ui_px(&f, QUIT_CONTENT_W - 14), dy, dx + dw, dy + dh, 0);
    {
        HPEN pen = CreatePen(PS_SOLID, ui_px(&f, 4), UI_WHITE);
        HGDIOBJ op = SelectObject(c.mdc, pen), ob = SelectObject(c.mdc, GetStockObject(NULL_BRUSH));
        Rectangle(c.mdc, dr.left + 1, dr.top + 1, dr.right - 1, dr.bottom - 1);
        SelectObject(c.mdc, op); SelectObject(c.mdc, ob);
        DeleteObject(pen);
    }
    SelectClipRgn(c.mdc, NULL);
    ui_fonts_free(&f);
    canvas_end(&c, dx, dy, dw, dh);
}

static void draw(void)
{
    if (s_settings) draw_settings();
    else draw_quit();
}

/* ---- open and close ---------------------------------------------------------- */

static LRESULT CALLBACK win_proc(HWND h, UINT m, WPARAM w, LPARAM l)
{
    if (m == WM_NCHITTEST) return HTTRANSPARENT;    /* keyboard and controller only: the window takes no mouse */
    if (m == WM_MOUSEACTIVATE) return MA_NOACTIVATE;
    return DefWindowProcA(h, m, w, l);
}

static void open_overlay(int settings)
{
    if (!s_win) {
        WNDCLASSA wc;
        memset(&wc, 0, sizeof wc);
        wc.lpfnWndProc = win_proc;
        wc.hInstance = GetModuleHandleA(NULL);
        wc.hCursor = LoadCursorA(NULL, IDC_ARROW);
        wc.lpszClassName = "Mvc2Overlay";
        RegisterClassA(&wc);
        s_win = CreateWindowExA(WS_EX_LAYERED | WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW | WS_EX_TRANSPARENT, wc.lpszClassName, "",
                                WS_POPUP, 0, 0, 1, 1, xbox_fb_window(), NULL, wc.hInstance, NULL);
        if (!s_win)
            return;
    }
    xbox_InputKeysClear();                          /* nothing the game saw as held stays held */
    xbox_input_block = 1;
    s_unblock_wait = 0; s_pad_valid = 0;
    s_settings = settings; s_sel = 0; s_armed = 0; s_quit_yes = 0;
    if (settings) mvc2_border_rescan();           /* pictures added to the borders folder since */
    xbox_apu_hold = 1;
    xa2_set_muted(1);
    s_active = 1;                                   /* the next flip waits */
    draw();
    ShowWindow(s_win, SW_SHOWNOACTIVATE);
}

static void close_overlay(void)
{
    if (s_active) {
        s_active = 0;
        xbox_apu_hold = 0;
        xa2_set_muted(0);
        s_unblock_wait = 1;                         /* pads stay neutral until the buttons are let go */
        s_unblock_t = GetTickCount();
    }
    if (s_settings) log_video("settings changed");
    s_settings = 0; s_armed = 0;
    if (s_win) ShowWindow(s_win, SW_HIDE);
}

static void quit_game(void)
{
    extern void mvc2_diag_flush(void);
    mvc2_diag_flush();                              /* the log file gets the last lines first */
    TerminateProcess(GetCurrentProcess(), 0);
}

/* ---- keys -------------------------------------------------------------------- */

static void settings_change(int i, int dir)
{
    int n = set_count(i);
    if (i == IT_HIRES && !n) {                      /* no pack: Enter / A starts or stops its download */
        if (dir == 0) {
            if (tj_state() == TJ_RUNNING) tj_stop(); else tj_start();
            fprintf(stderr, "[TEXTURES] download %s from the F1 menu\n", tj_state() == TJ_RUNNING ? "started" : "stopping");
        }
        draw();
        return;
    }
    if (n) {
        int v = (set_get(i) + dir + n) % n;
        set_put(i, v);
        s_armed = 0;
    } else if (dir == 0) {
        if (i == IT_CLOSE) { close_overlay(); return; }
        if (i == IT_QUIT) {
            if (s_armed) quit_game();
            s_armed = 1;
        }
    }
    draw();
}

static int key_hook(unsigned w, long l, int down)
{
    int repeat = (l & (1L << 30)) != 0;

    if (w == VK_F1) {
        if (down && !repeat) {
            if (!s_active) open_overlay(1);
            else if (s_settings) close_overlay();
        }
        return 1;
    }
    if (w == VK_F11 || (w == VK_RETURN && (l & (1L << 29))))
        return 0;                                   /* the window's own fullscreen keys; tick redraws */
    if (s_active && s_settings) {
        if (!down) return 1;
        if (w == VK_ESCAPE) { if (!repeat) close_overlay(); }
        else if (w == VK_UP || w == VK_DOWN) {
            do s_sel = (s_sel + (w == VK_UP ? SET_ITEMS - 1 : 1)) % SET_ITEMS;
            while (row_disabled(s_sel));               /* rows with nothing to change are skipped */
            s_armed = 0;
            draw();
        } else if (w == VK_LEFT) settings_change(s_sel, -1);
        else if (w == VK_RIGHT) settings_change(s_sel, +1);
        else if ((w == VK_RETURN || w == VK_SPACE) && !repeat)
            settings_change(s_sel, set_count(s_sel) ? +1 : 0);
        return 1;
    }
    if (w == VK_ESCAPE) {
        if (down && !repeat) {
            if (s_active) close_overlay();
            else open_overlay(0);
        }
        return 1;
    }
    if (!s_active)
        return 0;
    if (down && (w == VK_LEFT || w == VK_RIGHT || w == VK_TAB || w == 'A' || w == 'D')) {
        s_quit_yes = (w == VK_LEFT || w == 'A') ? 0 : (w == VK_RIGHT || w == 'D') ? 1 : !s_quit_yes;
        draw();
    } else if (down && !repeat && (w == VK_RETURN || w == VK_SPACE)) {
        if (s_quit_yes) quit_game();
        close_overlay();
    } else if (down && !repeat && w == 'Y') {
        quit_game();
    } else if (down && !repeat && w == 'N') {
        close_overlay();
    }
    return 1;
}

/* ---- controller 1 and the per-pass work ------------------------------------- */

static void pad_overlay_poll(void)
{
    static WORD prev;
    static DWORD rep;
    XINPUT_STATE st;
    WORD b, press, dirs;
    DWORD now = GetTickCount();

    if (xbox_InputHostState(0, &st) != ERROR_SUCCESS) { prev = 0; s_pad_valid = 1; return; }
    b = st.Gamepad.wButtons;
    if (st.Gamepad.sThumbLX < -16000) b |= XINPUT_GAMEPAD_DPAD_LEFT;
    if (st.Gamepad.sThumbLX > 16000)  b |= XINPUT_GAMEPAD_DPAD_RIGHT;
    if (st.Gamepad.sThumbLY > 16000)  b |= XINPUT_GAMEPAD_DPAD_UP;
    if (st.Gamepad.sThumbLY < -16000) b |= XINPUT_GAMEPAD_DPAD_DOWN;
    if (!s_pad_valid) { prev = b; s_pad_valid = 1; return; }   /* what was held when it opened is not a press */
    press = (WORD)(b & ~prev);
    dirs = (WORD)(b & 0x000F);
    if (press & XINPUT_GAMEPAD_A) key_hook(VK_RETURN, 0, 1);
    if (press & (XINPUT_GAMEPAD_B | XINPUT_GAMEPAD_START)) key_hook(VK_ESCAPE, 0, 1);
    if (s_active) {
        WORD fire = 0;
        if (press & 0x000F) { fire = (WORD)(press & 0x000F); rep = now + 350; }
        else if (dirs && now >= rep) { fire = dirs; rep = now + 110; }   /* held: repeat */
        if (fire & XINPUT_GAMEPAD_DPAD_UP) key_hook(VK_UP, 0, 1);
        else if (fire & XINPUT_GAMEPAD_DPAD_DOWN) key_hook(VK_DOWN, 0, 1);
        else if (fire & XINPUT_GAMEPAD_DPAD_LEFT) key_hook(VK_LEFT, 0, 1);
        else if (fire & XINPUT_GAMEPAD_DPAD_RIGHT) key_hook(VK_RIGHT, 0, 1);
    }
    prev = b;
}

/* The texture download: the renderer reads the pack again once it is in; the open menu shows its progress. */
static void tex_job_watch(void)
{
    static int last = TJ_IDLE;
    static DWORD drawn;
    int st = tj_state();
    if (st != last) {
        char line[220];
        tj_text(line, sizeof line);
        fprintf(stderr, "[TEXTURES] %s\n", line);
        if (st == TJ_DONE) mvc2_pack_rescan();
        last = st;
        if (s_active && s_settings) draw();
    } else if (st == TJ_RUNNING && s_active && s_settings && GetTickCount() - drawn >= 250) {
        drawn = GetTickCount();
        draw();
    }
}

static void tick(void)
{
    tex_job_watch();
    if (s_active) {
        HWND game = xbox_fb_window();
        RECT cr;
        POINT o = { 0, 0 };
        pad_overlay_poll();
        if (!s_active || !game || IsIconic(game))
            return;
        if (s_win && !IsWindowVisible(s_win)) {     /* hidden behind our back: show it again, on top */
            ShowWindow(s_win, SW_SHOWNOACTIVATE);
            SetWindowPos(s_win, HWND_TOP, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
            s_cw = 0;
        }
        GetClientRect(game, &cr);
        ClientToScreen(game, &o);
        if (cr.right != s_cw || cr.bottom != s_ch || o.x != s_ox || o.y != s_oy)
            draw();
        return;
    }
    if (s_unblock_wait) {                           /* the press that closed it is not also a press in the game */
        XINPUT_STATE st;
        if (xbox_InputHostState(0, &st) != ERROR_SUCCESS
            || (st.Gamepad.wButtons == 0 && st.Gamepad.sThumbLX > -16000 && st.Gamepad.sThumbLX < 16000
                && st.Gamepad.sThumbLY > -16000 && st.Gamepad.sThumbLY < 16000)
            || GetTickCount() - s_unblock_t > 2000) {
            xbox_input_block = 0;
            s_unblock_wait = 0;
            s_chord_held = 1;                       /* buttons still down from closing it do not open it again */
        }
    } else {                                        /* Back + Start, either one first: settings */
        XINPUT_STATE st;
        int chord = xbox_InputHostState(0, &st) == ERROR_SUCCESS
                    && (st.Gamepad.wButtons & XINPUT_GAMEPAD_BACK) && (st.Gamepad.wButtons & XINPUT_GAMEPAD_START);
        if (chord && !s_chord_held)
            open_overlay(1);
        s_chord_held = chord;
    }
}

/* The game is paused while a menu is up, so no new frame then is not a freeze (mvc2_diag.c). */
int mvc2_overlay_active(void) { return s_active; }

/* Every video setting in effect and the window it is shown in, for the log's [VIDEO] lines (mvc2_diag.c): at the first
 * frame, when the settings menu closes, when the window changes, and in every freeze or crash report. */
void mvc2_overlay_video_line(char *out, size_t n)
{
    HWND game = xbox_fb_window();
    RECT r = {0, 0, 0, 0};
    HMONITOR mon = game ? MonitorFromWindow(game, MONITOR_DEFAULTTONEAREST) : NULL;
    MONITORINFOEXA mi;
    DEVMODEA dm;
    const char *mode = getenv("RECOMPLAUNCHER_MODE");
    int hz = 0;

    if (game) GetClientRect(game, &r);
    memset(&mi, 0, sizeof mi);
    mi.cbSize = sizeof mi;
    memset(&dm, 0, sizeof dm);
    dm.dmSize = sizeof dm;
    if (mon && GetMonitorInfoA(mon, (MONITORINFO *)&mi) && EnumDisplaySettingsA(mi.szDevice, ENUM_CURRENT_SETTINGS, &dm))
        hz = (int)dm.dmDisplayFrequency;
    snprintf(out, n, "render scale %s, upscaling %s, sprite filter %s (smoothing %s, sharpen %s), %s %ldx%ld at %d Hz "
             "(window size setting %dx), stretch %s, vsync %s, hi-res textures %s%s, RecompLauncher %s",
             SET_RES[s_scale - 1], SET_OFFON[s_upscaling], SET_SPRITE[s_sprite], SET_LEVEL[s_smooth], SET_LEVEL[s_sharpen],
             xbox_fb_is_fullscreen() ? "fullscreen" : "window", (long)r.right, (long)r.bottom, hz,
             cfg_get("window_scale", 2), SET_OFFON[s_stretch], SET_OFFON[s_vsync], SET_OFFON[s_hires],
             mvc2_pack_count() ? "" : " (no pack installed)", mode && *mode ? mode : "no");
}

/* Written only when something differs from the last [VIDEO] line, so opening and closing the menu without changing
 * anything adds nothing. */
static void log_video(const char *why)
{
    static char last[512];
    char line[512];
    SYSTEMTIME st;
    mvc2_overlay_video_line(line, sizeof line);
    if (!strcmp(line, last))
        return;
    strcpy(last, line);
    GetLocalTime(&st);
    fprintf(stderr, "[VIDEO] %02d:%02d:%02d %s: %s\n", st.wHour, st.wMinute, st.wSecond, why, line);
}

/* F11, Alt+Enter and the menu's Fullscreen line all end here; the player build saves the choice first. */
static void (*s_prev_fullscreen_changed)(int);
static void fullscreen_changed(int fullscreen)
{
    if (s_prev_fullscreen_changed)
        s_prev_fullscreen_changed(fullscreen);
    log_video(fullscreen ? "fullscreen on" : "fullscreen off");
}

/* The pushbuffer thread, at the end of every flip. */

void mvc2_overlay_flip_wait(void)
{
    while (s_active)
        Sleep(5);
}

void mvc2_overlay_init(void)
{
    s_scale = cfg_get("resolution_scale", 1);
    if (s_scale < 1) s_scale = 1;
    if (s_scale > 3) s_scale = 3;
    s_stretch = cfg_get("stretch", 0) != 0;
    s_vsync = cfg_get("vsync", 1) != 0;
    if (getenv("RECOMP_PRESENT_VSYNC"))             /* a developer's explicit choice */
        s_vsync = getenv("RECOMP_PRESENT_VSYNC")[0] != '0';
    s_upscaling = cfg_get("upscaling", 0) != 0;
    gpu_present_set_upscale(s_upscaling);
    gpu_present_set_stretch(s_stretch);
    gpu_present_set_vsync(s_vsync);
    s_hires = cfg_get("hires_textures", 1) != 0;
    s_sprite = cfg_get("sprite_filter", 0);
    if (s_sprite < 0 || s_sprite > 3) s_sprite = 0;
    s_smooth = cfg_get("sprite_smoothing", 0);
    if (s_smooth < 0 || s_smooth > 2) s_smooth = 0;
    s_sharpen = cfg_get("sprite_sharpen", 0);
    if (s_sharpen < 0 || s_sharpen > 2) s_sharpen = 0;
    mvc2_video_request(s_scale, s_hires, s_sprite, s_smooth, s_sharpen);
    xbox_input_back_start = 1;
    s_prev_fullscreen_changed = xbox_fb_fullscreen_changed;
    xbox_fb_fullscreen_changed = fullscreen_changed;
    xbox_fb_key_hook = key_hook;
    xbox_fb_tick_hook = tick;
}

/* The first [VIDEO] line, written by mvc2_diag.c once the game is up; through log_video so later lines are only
 * written when something differs from it. */
void mvc2_overlay_log_video(const char *why) { log_video(why); }
