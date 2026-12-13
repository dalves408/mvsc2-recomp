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
 * Netplay (mvc2_netplay.c): during a session the menus do not pause the game, which the other PC could not follow; the
 * game runs on under them and this PC's player stands still (its pad and keys read neutral). The Netplay line shows the
 * session's state; outside one it restarts the game as host, or joined to the address saved in config.exe ([netplay]
 * address, port). Input delay ([netplay] delay) applies at once during a session, else when one starts.
 *
 * Hi-res textures without the pack installed: Enter or A downloads and installs it in the background
 * (installer/texture_job.c) and the row shows how far it is; the game uses it from the next stage or menu.
 *
 * The Network tab (Tab, Page Up/Down, or LB/RB): the name to show in a lobby room, a search for rooms on this PC's
 * networks and VPNs (mvc2_find.c), a line to type a room's address, and leaving the room this game is in. Enter twice
 * on a room joins it: the game starts again in the room's window (mvc2_room.c, mvc2_room_switch). Also there: the
 * direct netplay line and the input delay.
 *
 * Keys: F1 settings, Esc quit prompt, F9 the fighter panel (mvc2_fighters.c), F10 the bot (mvc2_bot.c). In them: Up/Down choose, Left/Right change, Enter confirms, Esc closes; Y and N in
 * the prompt. Controller 1: Back + Start opens settings, D-pad or left stick moves, A confirms, B or Start closes.
 */
#include <windows.h>
#include <xinput.h>   /* XINPUT_STATE and its button bits only: the pad is read through the toolkit */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wctype.h>
#include <ctype.h>
#include <shellapi.h>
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
extern int  mvc2_net_session(void), mvc2_net_delay(void);
extern void mvc2_net_status(char *out, size_t n);
extern void mvc2_net_set_delay(int d);
extern int  mvc2_room_active(void);
extern const char *mvc2_room_server(void);
extern void mvc2_room_switch(const char *addr);
extern void mvc2_find_start(int port);
extern int  mvc2_find_state(void), mvc2_find_count(void);
extern int  mvc2_find_get(int i, char *addr, size_t an, char *desc, size_t dn);

static volatile int s_active;
static volatile int s_paused;                       /* the open menu holds the game (not during a netplay session) */
static int s_net_pick, s_net_armed;                 /* Netplay line outside a session: 0 off, 1 host, 2 join */
static int s_settings, s_sel, s_armed, s_quit_yes;  /* s_sel: the chosen line (IT_...) */
static int s_tab;                                   /* 0 the display and game, 1 the network */
static int s_join_armed;                            /* the line Enter was pressed on once (join, leave) */
static char s_name_txt[25], s_addr_txt[64];         /* the Network tab's two text lines ([lobby] name, server) */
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

static int net_get(const char *key, int def)
{
    char path[MAX_PATH];
    cfg_path(path, sizeof path);
    return (int)GetPrivateProfileIntA("netplay", key, def, path);
}

static void net_addr(char *out, size_t n)
{
    char path[MAX_PATH];
    cfg_path(path, sizeof path);
    GetPrivateProfileStringA("netplay", "address", "", out, (DWORD)n, path);
}

/* ---- the menu's lines ---------------------------------------------------- */

enum { IT_RES, IT_UP, IT_SPRITE, IT_SMOOTH, IT_SHARPEN, IT_FS, IT_STRETCH, IT_BORDER, IT_VSYNC, IT_HIRES, IT_RUMBLE, IT_UNLOCK,
       IT_NAME, IT_SEARCH, IT_R0, IT_R1, IT_R2, IT_R3, IT_ADDR, IT_LEAVE, IT_NETPLAY, IT_DELAY, IT_CLOSE, IT_QUIT, SET_ITEMS };
#define FOUND_ROWS 4                     /* IT_R0..IT_R3: the rooms the search found */
#define LAYOUT_ROWS 12                   /* the most lines a tab has; the buttons go under them */

static const char *const SET_LABEL[SET_ITEMS] = {
    "Render Scale", "Upscaling", "Sprite filter", "Smoothing", "Sharpen", "Fullscreen", "Stretch image", "Border", "VSync", "Hi-res textures", "Strong rumble", "Unlock everything",
    "Your name", "Find rooms (LAN, VPN)", "", "", "", "", "Room address", "Room", "Netplay (direct)", "Input delay (netplay)", "Close menu", "Quit game" };
static const char *const TABS[2] = { "GAME", "NETWORK" };

/* The lines of the open tab, then Close and Quit. */
static int tab_rows(int *out)
{
    int n = 0, i;
    if (s_tab == 0) for (i = IT_RES; i <= IT_UNLOCK; i++) out[n++] = i;
    else {
        int found = mvc2_find_count();
        out[n++] = IT_NAME;
        out[n++] = IT_SEARCH;
        for (i = 0; i < found && i < FOUND_ROWS; i++) out[n++] = IT_R0 + i;
        out[n++] = IT_ADDR;
        if (mvc2_room_active()) out[n++] = IT_LEAVE;
        else out[n++] = IT_NETPLAY;                 /* a room has its own matches */
        out[n++] = IT_DELAY;
    }
    out[n++] = IT_CLOSE;
    out[n++] = IT_QUIT;
    return n;
}

static int is_text_row(int i) { return i == IT_NAME || i == IT_ADDR; }

/* The room this game is in, as typed (NULL: none). */
static const char *room_now(void) { return mvc2_room_active() ? mvc2_room_server() : NULL; }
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
    case IT_DELAY: return 9;                                            /* 0-8 frames */
    case IT_NETPLAY: {
        char a[2];
        if (mvc2_net_session()) return 0;                               /* shows the session's state */
        net_addr(a, sizeof a);
        return a[0] ? 3 : 2;                                            /* Join needs an address from config.exe */
    }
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
    case IT_DELAY: return mvc2_net_session() ? mvc2_net_delay() : net_get("delay", 2);
    case IT_NETPLAY: return s_net_pick;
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
    case IT_DELAY: {
        static char t[32];
        if (v) snprintf(t, sizeof t, "%d frame%s (%d ms)", v, v == 1 ? "" : "s", (v * 1000 + 30) / 60);
        else snprintf(t, sizeof t, "None");
        return t;
    }
    case IT_NAME: case IT_ADDR: {
        static char t[80];
        const char *v2 = i == IT_NAME ? s_name_txt : s_addr_txt;
        if (i == IT_ADDR && s_join_armed == IT_ADDR) return "Enter again to join";
        if (s_sel == i) snprintf(t, sizeof t, "%s_", v2);                     /* the caret: type here */
        else snprintf(t, sizeof t, "%s", v2[0] ? v2 : (i == IT_NAME ? "(type a name)" : "(type an address)"));
        return t;
    }
    case IT_SEARCH: {
        static char t[48];
        int st = mvc2_find_state(), n = mvc2_find_count();
        if (st == 1) return "Searching...";
        if (st == 0) return "Enter to search";
        if (!n) return "None found";
        snprintf(t, sizeof t, "%d found%s", n, n > FOUND_ROWS ? " (first 4)" : "");
        return t;
    }
    case IT_R0: case IT_R1: case IT_R2: case IT_R3: {
        static char t[64];
        const char *here = room_now();
        if (!mvc2_find_get(i - IT_R0, t, sizeof t, NULL, 0)) return "";
        if (here && !_stricmp(here, t)) return "You are here";
        if (s_join_armed == i) return "Enter again to join";
        return t;
    }
    case IT_LEAVE: {
        static char t[300];
        if (s_join_armed == IT_LEAVE) return "Enter again to leave";
        snprintf(t, sizeof t, "Leave %s", room_now() ? room_now() : "");
        return t;
    }
    case IT_NETPLAY: {
        static char t[96];
        if (mvc2_net_session()) {                   /* the title's note, short: "Player 2, ping 104 ms" */
            char *c;
            mvc2_net_status(t, sizeof t);
            if ((c = strstr(t, ", delay")) != NULL) *c = 0;
            if ((c = strstr(t, " (")) != NULL) *c = 0;
            if (t[0] >= 'a' && t[0] <= 'z') t[0] = (char)(t[0] - 32);
            return t;
        }
        if (v == 0) return "Off";
        if (s_net_armed) return v == 1 ? "Enter again to host" : "Enter again to join";
        if (v == 1) snprintf(t, sizeof t, "Host (port %d)", net_get("port", 7000));
        else {
            char a[64];
            net_addr(a, sizeof a);
            snprintf(t, sizeof t, "Join %s", a);
        }
        return t;
    }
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
    case IT_DELAY: {
        char path[MAX_PATH], val[16];
        cfg_path(path, sizeof path);
        snprintf(val, sizeof val, "%d", v);
        WritePrivateProfileStringA("netplay", "delay", val, path);
        if (mvc2_net_session()) mvc2_net_set_delay(v);
        break;
    }
    case IT_NETPLAY: s_net_pick = v; s_net_armed = 0; break;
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
#define ROW_PITCH 31                     /* a settings line and the gap under it */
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
        || (i == IT_BORDER && s_stretch)
        || (i == IT_NETPLAY && mvc2_net_session());     /* shows the session's state, nothing to change */
}

/* The chosen line is still on the tab (the rooms found change under it): else the tab's first. */
static void fix_sel(void)
{
    int rows[SET_ITEMS], n = tab_rows(rows), k;
    for (k = 0; k < n; k++) if (rows[k] == s_sel) return;
    s_sel = s_tab ? IT_SEARCH : IT_RES;
    s_join_armed = 0;
}

static void draw_settings(void)
{
    Canvas c;
    UiFonts f;
    RECT dr, band, row, hint, b0, b1;
    int dw, dh, dx, dy, x0, x1;
    float s;

    fix_sel();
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
        ui_header(c.mdc, &f, &band, m ? strip : STRIP_TEXT, "SETTINGS", TABS, 2, s_tab, -1, NULL);
    }
    x0 = dx + ui_px(&f, 26); x1 = dx + ui_px(&f, SET_CONTENT_W) - ui_px(&f, 26);
    {
        int rows[SET_ITEMS], n = tab_rows(rows), k;
        for (k = 0; k < n - 2; k++) {              /* the last two are the buttons */
            char val[80], lab[64];
            int it = rows[k], y = dy + ui_px(&f, 98) + k * ui_px(&f, ROW_PITCH);
            SetRect(&row, x0, y, x1, y + ui_px(&f, ROW_PITCH - 4));
            snprintf(val, sizeof val, "%s", set_text(it));
            if (it >= IT_R0 && it <= IT_R3) {
                if (!mvc2_find_get(it - IT_R0, NULL, 0, lab, sizeof lab)) lab[0] = 0;
            } else snprintf(lab, sizeof lab, "%s", SET_LABEL[it]);
            ui_option_row(c.mdc, &f, &row, lab, val, it == s_sel, 0, row_disabled(it), NULL, NULL);
        }
    }
    {
        int y = dy + ui_px(&f, 98) + LAYOUT_ROWS * ui_px(&f, ROW_PITCH) + ui_px(&f, 8), bw = (x1 - x0 - ui_px(&f, 12)) / 2;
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
    } else if (s_tab == 1 && s_sel != IT_NETPLAY && s_sel != IT_DELAY) {
        char msg[600], who[340];
        const char *here = room_now();
        if (here) snprintf(who, sizeof who, "You are in the room at %s. ", here); else who[0] = 0;
        if (s_sel == IT_NAME)
            snprintf(msg, sizeof msg, "%sThe name others see in a room: type it (Backspace deletes). It is used the next "
                     "time you join one.", who);
        else if (s_sel == IT_ADDR)
            snprintf(msg, sizeof msg, "%sType the address the room's host gave you: an IP address or a name, with :port if it "
                     "is not 7400. Enter twice joins it; the game starts again in the room's window.", who);
        else if (s_sel == IT_LEAVE)
            snprintf(msg, sizeof msg, "%sEnter twice leaves the room; the game starts again on its own.", who);
        else if (mvc2_find_state() == 2 && !mvc2_find_count())
            snprintf(msg, sizeof msg, "%sNo room answered. A room on the internet, or one whose PC's firewall does not let UDP "
                     "port 7400 in, is not found: type its address under Room address.", who);
        else
            snprintf(msg, sizeof msg, "%sLooks for rooms on your home network and on VPNs (Tailscale, ZeroTier, Hamachi, "
                     "Radmin). Enter twice on a room joins it; the game starts again in the room's window. LB/RB or Tab: "
                     "the other tab.", who);
        ui_text(c.mdc, f.fine, UI_TEXT, &hint, msg, DT_LEFT | DT_WORDBREAK);
    } else if (s_sel == IT_NETPLAY || s_sel == IT_DELAY || mvc2_net_session()) {
        char a[64], msg[400];
        net_addr(a, sizeof a);
        if (mvc2_net_session())
            snprintf(msg, sizeof msg, "Netplay: the game keeps running while this menu is open, and your player stands "
                     "still. Input delay applies at once: more delay, fewer rollbacks. F1, Esc or B closes.");
        else if (s_sel == IT_DELAY)
            snprintf(msg, sizeof msg, "Frames between pressing a button and the move, in a netplay match. More delay "
                     "means fewer corrections (rollbacks) on a slow connection. The host's delay is used at the start.");
        else
            snprintf(msg, sizeof msg, "Left/Right choose, Enter twice restarts the game for netplay. The host lets UDP "
                     "port %d in (router port forward); %s", net_get("port", 7000),
                     a[0] ? "Join uses the address saved in config.exe (Netplay page)."
                          : "to join, first save the host's address in config.exe (Netplay page).");
        ui_text(c.mdc, f.fine, UI_TEXT, &hint, msg, DT_LEFT | DT_WORDBREAK);
    } else
        ui_text(c.mdc, f.fine, UI_TEXT, &hint,
                "Up/Down choose, Left/Right change, Enter or A confirms. Saved at once. Render scale, sprite filters and hi-res "
                "textures apply when you close this; Unlock everything when the game next starts. Tab or LB/RB: Network. "
                "F1, Esc or B closes.",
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
    s_settings = settings; s_sel = s_tab == 1 ? IT_NAME : IT_RES; s_armed = 0; s_quit_yes = 0; s_join_armed = 0;
    if (settings) {                                 /* the Network tab's text lines, as saved */
        char path[MAX_PATH];
        cfg_path(path, sizeof path);
        GetPrivateProfileStringA("lobby", "name", "", s_name_txt, sizeof s_name_txt, path);
        if (room_now()) snprintf(s_addr_txt, sizeof s_addr_txt, "%s", room_now());
        else GetPrivateProfileStringA("lobby", "server", "", s_addr_txt, sizeof s_addr_txt, path);
    }
    if (settings) mvc2_border_rescan();           /* pictures added to the borders folder since */
    s_net_armed = 0;
    s_paused = !mvc2_net_session();                 /* netplay: the other PC goes on, so this one does too */
    if (s_paused) {
        xbox_apu_hold = 1;
        xa2_set_muted(1);
    }
    s_active = 1;                                   /* the next flip waits (unless netplay) */
    draw();
    ShowWindow(s_win, SW_SHOWNOACTIVATE);
}

static void close_overlay(void)
{
    if (s_active) {
        s_active = 0;
        if (s_paused) {
            xbox_apu_hold = 0;
            xa2_set_muted(0);
        }
        s_paused = 0;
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

/* The Netplay line: start this program again as host or joined to the saved address, then end this one. The
 * command line is kept but for its own netplay switches; the new game reads the input delay from settings.ini. */
static void net_restart(int join)
{
    wchar_t exe[MAX_PATH], cmd[2048], extra[200];
    char a[64];
    int argc = 0, i;
    LPWSTR *argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    STARTUPINFOW si;
    PROCESS_INFORMATION pi;

    GetModuleFileNameW(NULL, exe, MAX_PATH);
    _snwprintf(cmd, 2048, L"\"%ls\"", exe);
    for (i = 1; argv && i < argc; i++) {
        size_t n = wcslen(cmd);
        if (!_wcsicmp(argv[i], L"--host")) { if (i + 1 < argc && iswdigit(argv[i + 1][0])) i++; continue; }
        if (!_wcsicmp(argv[i], L"--join") || !_wcsicmp(argv[i], L"--delay")) { i++; continue; }
        _snwprintf(cmd + n, 2048 - n, L" \"%ls\"", argv[i]);
    }
    if (argv) LocalFree(argv);
    net_addr(a, sizeof a);
    if (join) _snwprintf(extra, 200, L" --join %hs:%d", a, net_get("port", 7000));
    else _snwprintf(extra, 200, L" --host %d", net_get("port", 7000));
    wcsncat(cmd, extra, 2048 - wcslen(cmd) - 1);
    memset(&si, 0, sizeof si);
    si.cb = sizeof si;
    fprintf(stderr, "[NET] restarting for netplay: %ls\n", cmd);
    if (!CreateProcessW(exe, cmd, NULL, NULL, FALSE, 0, NULL, NULL, &si, &pi)) {
        fprintf(stderr, "[NET] could not start the game again (error %lu)\n", GetLastError());
        return;
    }
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    quit_game();
}

/* ---- keys -------------------------------------------------------------------- */

/* The Network tab: join the room on line i (a room found, or the address typed), or leave this one (IT_LEAVE). Enter
 * twice: the game starts again (mvc2_room.c). */
static void net_join(int i)
{
    char a[64], path[MAX_PATH];
    const char *here = room_now();
    a[0] = 0;
    if (i == IT_ADDR) {
        const char *p = s_addr_txt;
        size_t n;
        while (*p == ' ') p++;
        snprintf(a, sizeof a, "%s", p);
        for (n = strlen(a); n && a[n - 1] == ' '; n--) a[n - 1] = 0;
    } else if (i != IT_LEAVE && !mvc2_find_get(i - IT_R0, a, sizeof a, NULL, 0)) return;
    if (i != IT_LEAVE && (!a[0] || (here && !_stricmp(here, a)))) return;   /* nothing typed, or here already */
    if (s_join_armed != i) { s_join_armed = i; return; }
    cfg_path(path, sizeof path);
    if (a[0]) WritePrivateProfileStringA("lobby", "server", a, path);
    WritePrivateProfileStringA("lobby", "name", s_name_txt[0] ? s_name_txt : NULL, path);
    fprintf(stderr, "[ROOM] %s from the F1 menu%s%s\n", a[0] ? "joining a room" : "leaving the room", a[0] ? ": " : "", a);
    close_overlay();
    mvc2_room_switch(a);                            /* ends this game (now, or once the room's window has left) */
}

static void switch_tab(int dir)
{
    (void)dir;                                      /* two tabs: either way is the other one */
    s_tab = !s_tab;
    s_sel = s_tab ? IT_NAME : IT_RES;
    s_armed = 0; s_join_armed = 0; s_net_armed = 0;
    if (s_tab && mvc2_find_state() == 0) mvc2_find_start(7400);   /* the first look: search at once */
    draw();
}

/* The character a key types, for the text lines (printable ASCII only), else 0. */
static int typed_char(unsigned vk, long l)
{
    BYTE ks[256];
    WCHAR b[4];
    if (!GetKeyboardState(ks)) return 0;
    if (ks[VK_CONTROL] & 0x80 || ks[VK_MENU] & 0x80) return 0;
    if (ToUnicode(vk, (UINT)(l >> 16) & 0xFF, ks, b, 4, 0) != 1) return 0;
    return b[0] >= 0x20 && b[0] < 0x7F ? b[0] : 0;
}

static void text_key(unsigned w, long l)
{
    char *t = s_sel == IT_NAME ? s_name_txt : s_addr_txt;
    size_t cap = s_sel == IT_NAME ? sizeof s_name_txt : sizeof s_addr_txt, n = strlen(t);
    int ch;
    if (w == VK_BACK) { if (n) t[n - 1] = 0; }
    else if ((ch = typed_char(w, l)) != 0) {
        if (s_sel == IT_ADDR && !(isalnum(ch) || ch == '.' || ch == ':' || ch == '-' || ch == '_' || ch == '[' || ch == ']')) return;
        if (n + 1 < cap) { t[n] = (char)ch; t[n + 1] = 0; }
    } else return;
    s_join_armed = 0;
    if (s_sel == IT_NAME) {                         /* saved as it is typed */
        char path[MAX_PATH];
        cfg_path(path, sizeof path);
        WritePrivateProfileStringA("lobby", "name", s_name_txt[0] ? s_name_txt : NULL, path);
    }
    draw();
}

static void settings_change(int i, int dir)
{
    int n = set_count(i);
    if (i == IT_SEARCH || i == IT_NAME || (i >= IT_R0 && i <= IT_R3) || i == IT_ADDR || i == IT_LEAVE) {
        if (dir == 0) {
            if (i == IT_SEARCH) { s_join_armed = 0; mvc2_find_start(7400); }
            else if (i != IT_NAME) net_join(i);
        }
        draw();
        return;
    }
    if (i == IT_NETPLAY && n) {                     /* outside a session: choose, then Enter twice */
        if (dir) { s_net_pick = (s_net_pick + dir + n) % n; s_net_armed = 0; }
        else if (!s_net_pick) s_net_pick = 1;
        else if (s_net_armed) net_restart(s_net_pick == 2);
        else s_net_armed = 1;
        draw();
        return;
    }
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

    if (w == VK_F10) {                              /* the bot (mvc2_bot.c) */
        extern void mvc2_bot_toggle(void);
        if (down && !repeat) mvc2_bot_toggle();
        return 1;
    }
    if (w == VK_F9) {                               /* the fighter panel (mvc2_fighters.c) */
        extern void mvc2_fighters_toggle(void);
        if (down && !repeat) mvc2_fighters_toggle();
        return 1;
    }
    {   /* the room panel (mvc2_panel.c), in a lobby room only: F2 hides or shows it, T types into its chat */
        extern int mvc2_room_active(void);
        extern void mvc2_panel_toggle(void);
        extern int mvc2_panel_chat_key(void);
        if (mvc2_room_active() && !s_active) {
            if (w == VK_F2) { if (down && !repeat) mvc2_panel_toggle(); return 1; }
            if (w == 'T') { if (down && !repeat) mvc2_panel_chat_key(); return 1; }
        }
    }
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
        else if (w == VK_TAB || w == VK_PRIOR || w == VK_NEXT) { if (!repeat) switch_tab(w == VK_PRIOR ? -1 : 1); }
        else if (w == VK_UP || w == VK_DOWN) {
            int rows[SET_ITEMS], n = tab_rows(rows), k, pos = 0, tries = 0;
            for (k = 0; k < n; k++) if (rows[k] == s_sel) pos = k;
            do pos = (pos + (w == VK_UP ? n - 1 : 1)) % n;
            while (row_disabled(rows[pos]) && ++tries < n);   /* rows with nothing to change are skipped */
            s_sel = rows[pos];
            s_armed = 0; s_net_armed = 0; s_join_armed = 0;
            draw();
        } else if (is_text_row(s_sel) && w != VK_LEFT && w != VK_RIGHT && w != VK_RETURN) text_key(w, l);
        else if (w == VK_LEFT) settings_change(s_sel, -1);
        else if (w == VK_RIGHT) settings_change(s_sel, +1);
        else if ((w == VK_RETURN || w == VK_SPACE) && !repeat)
            settings_change(s_sel, set_count(s_sel) && s_sel != IT_NETPLAY ? +1 : 0);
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
    if (s_active && s_settings && (press & XINPUT_GAMEPAD_LEFT_SHOULDER)) key_hook(VK_PRIOR, 0, 1);
    if (s_active && s_settings && (press & XINPUT_GAMEPAD_RIGHT_SHOULDER)) key_hook(VK_NEXT, 0, 1);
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
    extern void mvc2_fighters_tick(void);
    static int panel_asked;
    if (!panel_asked && getenv("MVC2_FIGHTERS")) {   /* MVC2_FIGHTERS=1: the F9 panel from the start */
        extern void mvc2_fighters_toggle(void);
        panel_asked = 1;
        mvc2_fighters_toggle();
    }
    mvc2_fighters_tick();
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
        if (s_settings && s_tab == 1) {             /* the search's progress and what it found */
            static int last_st = -1, last_n = -1;
            int st = mvc2_find_state(), n = mvc2_find_count();
            if (st != last_st || n != last_n) { last_st = st; last_n = n; draw(); return; }
        }
        if (s_settings && mvc2_net_session()) {    /* the Netplay line's ping and state */
            static DWORD drawn;
            if (GetTickCount() - drawn >= 500) { drawn = GetTickCount(); draw(); return; }
        }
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
int mvc2_overlay_active(void) { return s_active && s_paused; }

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
    while (s_active && s_paused)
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
