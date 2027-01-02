/*
 * The ESC "Do you want to quit?" prompt and the F1 settings menu, after NHL Hitz 2003's, drawn in the look of the
 * game's manual and strategy guide (mvc2_ui.c, shared with config.exe).
 *
 * A layered, non-activating popup owned by the game window and sized to its client area: the last frame stays
 * underneath, dimmed. While it is up the keyboard, the mouse and controller 1 go to the overlay and the game is paused:
 * its pushbuffer thread waits in the flip (mvc2_overlay_flip_wait), the sound holds its place, and every pad reads
 * neutral. The window takes clicks but never the focus, so the keys still arrive through the game window (key_hook).
 *
 * A tab's settings come first; actions are buttons under them, set apart (is_button_row), two to a line.
 *
 * Choices are saved at once in data\settings.ini beside the game (mvc2_paths.c), [display]. Render scale and hi-res textures
 * apply when the game resumes; the others at once.
 *
 * Five tabs (Tab, Page Up/Down, LB/RB, or a click), each grouped under headings (is_section_row):
 *  - GAME: Sound (music, effects) and Gameplay (strong rumble, unlock everything, fight rules).
 *  - VIDEO: Screen (fullscreen, stretch, border, VSync) and Picture (render scale, upscaling, sprite filters, hi-res).
 *  - CONTROLS: your Button Config, the game's OPTION > BUTTON CONFIG, the other way round: a line per move (Light Punch,
 *    ... Taunt) showing its button. A, Enter or a click waits for the button to give it: press it on controller 1, or
 *    its key on the keyboard (config.exe's keys); Start, Back or Esc cancels. Left/Right step through the buttons too.
 *    The button's old move goes to the move's old button (a swap), so nothing is lost. Then COMMAND, and Default settings
 *    (a button). Kept for you (mvc2_buttons.c): playing alone it is player 1's at once; in a room the server keeps it and
 *    it is yours from your next match, in whichever seat you play.
 *  - ONLINE, a lobby server's room (mvc2_room.c): your name, the server's address, the servers found (Left/Right: the
 *    others; one fills the address in) and the input delay; under them the buttons: Search for servers (mvc2_find.c:
 *    this PC's networks and VPNs, and the public server, listed first), Join, and Leave when in a room. An address
 *    never typed starts as the public server's. Joining starts the game again in the
 *    room's window (mvc2_room_switch). [lobby] name and server, saved as typed.
 *  - DIRECT, netplay straight to another PC (mvc2_netplay.c): host or join, the host's address, and Start, which starts
 *    the game again as host or joined ([netplay] role, address, port). During a session it shows the session's state and
 *    Start ends it.
 * ONLINE and DIRECT both have the input delay ([netplay] delay): Auto (the default: from the ping, adjusted during a
 * match) or 0-8 frames; during a session it applies at once (mvc2_net_set_delay, mvc2_net_set_delay_auto). In a netplay
 * session the menus do not pause the game, which the other PC could not follow; this PC's player stands still.
 *
 * Text lines take the keyboard; with a controller, A opens an on-screen keyboard (A types, B deletes, X space, Y shift,
 * Start done). The mouse: a click picks a tab, a line or a button, the arrows change a setting, a click on a value moves it
 * on; hovering lights what is under the pointer.
 *
 * Hi-res textures without the pack installed: Enter or A downloads and installs it in the background
 * (installer/texture_job.c) and the row shows how far it is; the game uses it from the next stage or menu.
 *
 * Keys: F1 settings, Esc quit prompt, F9 the fighter panel (mvc2_fighters.c), F10 the bot (mvc2_bot.c). In them: Up/Down
 * choose, Left/Right change, Enter confirms, Esc closes; Y and N in the prompt. Controller 1: Back + Start opens settings,
 * D-pad or left stick moves, A confirms, B or Start closes, LB/RB the tabs.
 */
#include <windows.h>
#include <windowsx.h>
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
#include "mod_payload.h"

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
extern int mvc2_pack_count(void), mvc2_pack_main(void);       /* hi-res pictures: all, and those not from a mod */
extern int mvc2_music_volume(void);
extern void mvc2_music_volume_set(int pct);
extern int mvc2_sfx_volume(void);
extern void mvc2_sfx_volume_set(int pct);
extern void mvc2_pack_rescan(void);

/* The pack is there: found by the renderer, or just installed from this menu (the renderer picks it up next). */
static int pack_ok(void) { return mvc2_pack_main() || tj_state(TJ_TEXTURES) == TJ_DONE; }
extern int mvc2_unlocks_setting(void), mvc2_unlocks_active(void);
extern void mvc2_unlocks_set(int on);
extern int mvc2_rules_setting(void), mvc2_fight_rules(void);
extern void mvc2_rules_set(int v);
extern const char *mvc2_rules_name(int v);
extern int mvc2_mods_count(void), mvc2_mods_setting(void), mvc2_mods_active(void);   /* mvc2_mods.c: 0 none, else a mod */
extern void mvc2_mods_set(int i), mvc2_mods_use(const char *dir);
extern const char *mvc2_mods_name(int i);
extern int mvc2_rumble_strong_setting(void);
extern void mvc2_rumble_strong_set(int on);
#ifdef __ANDROID__
extern int port_touch_setting(void);
extern void port_touch_set(int on);
extern void port_android_report(void), port_android_folder(const char *top);
extern const char *port_storage_big(void), *port_storage_card(void);
extern void port_storage_ask_move(void);
extern int port_turn_setting(void);
extern void port_turn_set(int any);
extern void port_touch_edit(void), port_touch_edit_done(void);
extern int port_touch_editing(void);
#endif
extern int mvc2_border_count(void), mvc2_border_current(void);
extern const char *mvc2_border_name(int i);
extern void mvc2_border_select(int i), mvc2_border_rescan(void);
/* Controller 1 as the game reads it (SDL3, toolkit patch 0024), before mapping: XINPUT_STATE layout, so any pad works. */
extern DWORD xbox_InputHostState(DWORD port, void *state);
extern int  mvc2_net_session(void), mvc2_net_delay(void), mvc2_net_delay_is_auto(void), mvc2_net_ping(void);
extern void mvc2_net_status(char *out, size_t n);
extern void mvc2_net_set_delay(int d);
extern void mvc2_net_set_delay_auto(void);
extern int  mvc2_room_active(void);
extern const char *mvc2_room_server(void);
extern void mvc2_room_switch(const char *addr);
extern void mvc2_find_start(int port);
extern int  mvc2_find_state(void), mvc2_find_count(void);
extern int  mvc2_find_get(int i, char *addr, size_t an, char *desc, size_t dn);

static volatile int s_active;
static volatile int s_paused;                       /* the open menu holds the game (not during a netplay session) */
static int s_settings, s_sel, s_armed, s_quit_yes;  /* s_sel: the chosen line (IT_...) */
static int s_tab;                                   /* TAB_... */
static int s_join_armed;                            /* the line Enter was pressed on once (join, leave, start) */
static int s_nmode;                                 /* DIRECT: 0 host, 1 join */
static char s_name_txt[25], s_addr_txt[64], s_naddr_txt[64];   /* the text lines: name, server, the host to join */
static int s_found_pick, s_search_user, s_find_seen; /* the server found that is in the address; a search asked for */
static int s_srv_top;                               /* the first server found in the list's lines (pages of SRV_ROWS) */
static int s_from_pad;                              /* the key being handled came from controller 1 */
static int s_osk, s_osk_r, s_osk_c, s_osk_shift;    /* the on-screen keyboard and its key */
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

static void ini_str(const char *sec, const char *key, const char *v)
{
    char path[MAX_PATH];
    cfg_path(path, sizeof path);
    WritePrivateProfileStringA(sec, key, v && v[0] ? v : NULL, path);
}

/* ---- 60 frames a second online ([display] online_auto, on by default) --------------------------------------------
 * In a session a PC that cannot keep up holds the other one back too. mvc2_netplay.c gives the time each frame of this
 * game took (mvc2_auto_frame), without the ones that waited for the other player, loaded files or ran frames again: this
 * PC's own speed. When too many miss their 60th of a second, the picture is turned down a step, the least visible
 * first, until they do not. Only in sessions: the player's settings are neither changed nor saved over. The step that
 * held is kept for the next match ([display] online_level) with the settings it was found for (online_sig: another
 * choice starts from the top) and the day: after a week one step better is tried again. When all of it turned down is
 * about as slow as before, the picture is not what holds this PC back: it goes back to the player's own, and is left
 * alone for those settings until the week is over (online_level -1). */
typedef struct { int scale, up, sprite, smooth, sharpen, vsync, hires; } Vid;
static int s_auto = 1, s_auto_level, s_auto_on;      /* the setting; the step; in a session, so it applies */
static int vid_at(int level, Vid *v)                 /* the player's settings less level steps; how many steps there are */
{
    int n = 0;
    v->scale = s_scale; v->up = s_upscaling; v->sprite = s_sprite; v->smooth = s_smooth; v->sharpen = s_sharpen;
    v->vsync = s_vsync; v->hires = s_hires;
#define STEP(has_, do_) if (has_) { if (n++ < level) { do_; } }
    STEP(s_vsync, v->vsync = 0)
    STEP(s_scale > 2, v->scale = 2)
    STEP(s_upscaling, v->up = 0)
    STEP(s_sprite, (v->sprite = 0, v->smooth = 0, v->sharpen = 0))
    STEP(s_scale > 1, v->scale = 1)
    STEP(s_hires && mvc2_pack_count(), v->hires = 0)
#undef STEP
    return n;
}
static void video_send(void)
{
    Vid v;
    vid_at(s_auto && s_auto_on ? s_auto_level : 0, &v);
    gpu_present_set_upscale(v.up);
    gpu_present_set_vsync(v.vsync);
    mvc2_video_request(v.scale, v.hires, v.sprite, v.smooth, v.sharpen);
}
static void auto_sig(char *t, size_t n)
{
    snprintf(t, n, "%d%d%d%d%d%d%d", s_scale, s_upscaling, s_sprite, s_smooth, s_sharpen, s_vsync, s_hires);
}
static int auto_day(void)
{
    FILETIME f;
    GetSystemTimeAsFileTime(&f);
    return (int)((((uint64_t)f.dwHighDateTime << 32 | f.dwLowDateTime) / 10000000u) / 86400u);
}
static void auto_save(void)
{
    char t[16];
    auto_sig(t, sizeof t);
    ini_str("display", "online_sig", t);
    cfg_put("online_level", s_auto_level);
    cfg_put("online_day", auto_day());
}
static void auto_log(const char *why)
{
    Vid v;
    int n = vid_at(s_auto_level, &v);
    fprintf(stderr, "[VIDEO] online 60 fps: %s, step %d of %d (render scale %dx, upscaling %d, sprite filter %d, vsync %d, hi-res %d)\n",
            why, s_auto_level, n, v.scale, v.up, v.sprite, v.vsync, v.hires);
}
#define AUTO_WINDOW 120                  /* frames judged together */
#define AUTO_LATE   8                    /* this many of them over 25 ms (a missed tick): under about 56 frames a second */
void mvc2_auto_frame(double ms)          /* once for each frame of a session that counts */
{
    static int n, late, slow, settle, done, first_late;
    if (!s_auto_on) {                    /* the session's first frame */
        char path[MAX_PATH], was[16], now[16];
        Vid v;
        int most;
        s_auto_on = 1;
        cfg_path(path, sizeof path);
        GetPrivateProfileStringA("display", "online_sig", "", was, sizeof was, path);
        auto_sig(now, sizeof now);
        s_auto_level = strcmp(was, now) ? 0 : cfg_get("online_level", 0);
        if (s_auto_level < 0) done = auto_day() - cfg_get("online_day", 0) < 7;      /* it did not help the last time */
        most = vid_at(0, &v);
        if (s_auto_level < 0) s_auto_level = 0;
        if (s_auto_level > most) s_auto_level = most;
        if (s_auto_level && auto_day() - cfg_get("online_day", 0) >= 7) { s_auto_level--; auto_save(); }
        if (s_auto && s_auto_level) { video_send(); auto_log("as in the last match"); settle = 60; }
    }
    if (s_active) { n = late = slow = 0; return; }
    if (settle > 0) { settle--; return; }
    n++;
    if (ms > 25.0) late++;
    if (n < AUTO_WINDOW) return;
    if (getenv("MVC2_AUTODBG")) fprintf(stderr, "[VIDEO] online 60 fps: step %d, %d of %d frames late\n", s_auto_level, late, n);
    slow = late >= AUTO_LATE ? slow + 1 : 0;
    {   /* the room's sign beside this player's name: after two slow windows (or a very slow one), gone after two good */
        extern void mvc2_room_perf(int slow);
        static int good, shown;
        good = late >= AUTO_LATE ? 0 : good + 1;
        if (slow >= 2 || late >= AUTO_WINDOW / 3) shown = 1;
        else if (good >= 2) shown = 0;
        mvc2_room_perf(shown);
    }
    if (!s_auto || done) { n = late = 0; return; }
    if (slow >= 2 || late >= AUTO_WINDOW / 3) {        /* twice in a row, or far too slow */
        Vid v;
        int most = vid_at(0, &v), by = late >= AUTO_WINDOW / 3 ? 2 : 1;
        if (s_auto_level < most) {
            if (!first_late) first_late = late;
            s_auto_level = s_auto_level + by > most ? most : s_auto_level + by;
            video_send();
            auto_save();
            auto_log("this PC is too slow");
            settle = 60;                               /* the new textures and targets being made */
        } else {
            done = 1;                                  /* nothing left to turn down */
            if (first_late && late * 4 > first_late * 3) {
                s_auto_level = -1;
                auto_save();
                s_auto_level = 0;
                video_send();
                auto_log("turning the picture down does not make this PC faster: back to its own settings");
            } else auto_log("all turned down, and still under 60");
        }
        slow = 0;
    }
    n = late = 0;
}

/* [netplay] delay: -1 auto (the default), else frames. */
static int ini_delay(void)
{
    char path[MAX_PATH], d[16];
    cfg_path(path, sizeof path);
    GetPrivateProfileStringA("netplay", "delay", "auto", d, sizeof d, path);
    if (d[0] < '0' || d[0] > '9') return -1;
    return atoi(d) > 8 ? 8 : atoi(d);
}

/* ---- the menu's lines ---------------------------------------------------- */

#define SRV_ROWS 4                       /* ONLINE: the servers found, a line each (Left/Right: the next ones) */

enum { IT_RES, IT_UP, IT_SPRITE, IT_SMOOTH, IT_SHARPEN, IT_FS, IT_STRETCH, IT_BORDER, IT_VSYNC, IT_HIRES, IT_AUTO, IT_RUMBLE, IT_UNLOCK, IT_RULES, IT_MUSIC, IT_SFX,
       IT_NAME, IT_ADDR, IT_SEARCH, IT_SRV0, IT_SRV_LAST = IT_SRV0 + SRV_ROWS - 1, IT_FIND, IT_JOIN, IT_LEAVE,
       /* ROOM (IT_SEARCH: the search's state, when there is no list; IT_SRV0..: the servers found; IT_FIND: the button) */
       IT_FW,                                                     /* ROOM and DIRECT: open Windows Firewall for the game */
       IT_NMODE, IT_NADDR, IT_NSTART,                             /* DIRECT */
       IT_ACT0, IT_ACT_LAST = IT_ACT0 + 11, IT_BCMD, IT_SWAP, IT_BDEF,   /* CONTROLS: the 12 moves, COMMAND, the face buttons'
                                                                         * swap (mvc2_prompt.c), the defaults */
       IT_DELAY,
       IT_TOUCH,                                                  /* GAME, Android: the controls on the touch screen */
       IT_LAYOUT, IT_TURN,                                        /* GAME, Android: arrange those; the screen's rotation */
       IT_REPORT,                                                 /* GAME, Android: the logs in one file, to send */
       IT_STORAGE,                                                /* GAME, Android: the big files to the SD card, or back */
       IT_MUSICDIR, IT_BORDERDIR,                                 /* GAME and VIDEO, Android: those folders in the Files app */
       IT_MOD, IT_MODDIR,                                         /* GAME: the mod used (mvc2_mods.c); Android: its folder */
       IT_MODGET,                                                 /* GAME: the Spanish mod's download, until it is installed */
       IT_SEC_SOUND, IT_SEC_GAME, IT_SEC_SCREEN, IT_SEC_PICTURE, IT_SEC_YOU, IT_SEC_SERVER,   /* headings, not settings */
       IT_CLOSE, IT_QUIT, SET_ITEMS };
enum { TAB_GAME, TAB_VIDEO, TAB_CONTROLS, TAB_ROOM, TAB_DIRECT, NTABS };
#ifdef __ANDROID__
static int s_folder;                     /* Android: a folder was opened from this menu (folder_tick) */
#endif
#define LAYOUT_ROWS 15                   /* the most lines a tab has; the buttons go under them */

static const char *const SET_LABEL[SET_ITEMS] = {
    "Render Scale", "Upscaling", "Sprite filter", "Smoothing", "Sharpen", "Fullscreen", "Stretch image", "Border", "VSync", "Hi-res textures", "Online 60 FPS", "Strong rumble", "Unlock everything", "Fight rules", "Music volume", "Effects volume",
    "Your name", "Server address", "Servers found", "", "", "", "", "Search for servers", "Join the server", "Leave the room",
    "Open the firewall",
    "Netplay", "Host's address", "Start",
    "Light Punch", "Heavy Punch", "Light Kick", "Heavy Kick", "Partner A", "Partner B", "LP + HP", "LK + HK", "LP + LK",
    "HP + HK", "Partner A + B", "Taunt", "Command", "Swap buttons", "DEFAULT SETTINGS",
    "Input delay",
    "On-screen controls",
    "Edit touch controls", "Screen rotation",
    "Report a problem",
    "Move to SD card",
    "Open music folder", "Open border folder",
    "Mod", "Open mods folder",
    "Spanish mod",
    "SOUND", "GAMEPLAY", "SCREEN", "PICTURE", "YOU", "SERVER",
    "Close menu", "Quit game" };
static const char *const TABS[NTABS] = { "GAME", "VIDEO", "CONTROLS", "ONLINE", "DIRECT" };
static int is_section_row(int i) { return i >= IT_SEC_SOUND && i <= IT_SEC_SERVER; }
static int is_srv_row(int i) { return i >= IT_SRV0 && i <= IT_SRV_LAST; }

/* CONTROLS: a config is what each pad button does (X, Y, A, B, White, Black, L, R: the game's menu order), the move's
 * number being its line here (IT_ACT0 + move); then COMMAND. */
static const char *const BTN_NAME[8] = { "X", "Y", "A", "B", "RB", "LB", "LT", "RT" };
static const char *const BTN_CMD[2] = { "Normal", "Long" };
extern int  mvc2_buttons_mine(uint8_t out[9]);
extern void mvc2_buttons_set_mine(const uint8_t c[9]);
extern int  mvc2_buttons_parse(const char *s, uint8_t out[9]);
static int is_act_row(int i) { return i >= IT_ACT0 && i <= IT_ACT_LAST; }
static int s_capture = -1;                          /* the move waiting for its button (a line), or -1 */
static DWORD s_capture_t;

/* The move gets button b; the button's old move goes to the move's old buttons. */
static void act_assign(int move, int b)
{
    uint8_t c[9];
    int old, k;
    mvc2_buttons_mine(c);
    old = c[b];
    if (old == move) return;
    for (k = 0; k < 8; k++) if (c[k] == move) c[k] = (uint8_t)old;
    c[b] = (uint8_t)move;
    mvc2_buttons_set_mine(c);
}

/* The first button of a move (8: none). */
static int act_button(int move)
{
    uint8_t c[9];
    int k;
    mvc2_buttons_mine(c);
    for (k = 0; k < 8; k++) if (c[k] == move) return k;
    return 8;
}

/* A key on the keyboard that stands for a pad button (config.exe's [keys], else the defaults): the button, or -1. */
static int key_button(unsigned vk)
{
    static const char *const id[8] = { "x", "y", "a", "b", "white", "black", "ltrigger", "rtrigger" };
    static const int def[8] = { 'C', 'V', 'Z', 'X', 'Q', 'E', '1', '3' };
    char path[MAX_PATH], k[24];
    int b;
    cfg_path(path, sizeof path);
    for (b = 0; b < 8; b++) {
        int k0, k1;
        snprintf(k, sizeof k, "%s", id[b]);
        k0 = (int)GetPrivateProfileIntA("keys", k, -1, path);
        snprintf(k, sizeof k, "%s_alt", id[b]);
        k1 = (int)GetPrivateProfileIntA("keys", k, -1, path);
        if (k0 < 0 && k1 < 0) k0 = def[b];
        if ((k0 > 0 && (unsigned)k0 == vk) || (k1 > 0 && (unsigned)k1 == vk)) return b;
    }
    return -1;
}

/* The Spanish mod's line: while it is not installed, or a newer one is out, and from its download to the game's next start. */
static int mod_offer(void) { return tj_state(TJ_MOD) != TJ_IDLE || !tj_there(TJ_MOD) || tj_update(TJ_MOD); }

/* The lines of the open tab, then Close and Quit. */
static int tab_rows(int *out)
{
    int n = 0, i;
    if (s_tab == TAB_GAME) {
        static const int r[] = { IT_SEC_SOUND, IT_MUSIC, IT_SFX, IT_SEC_GAME,
#ifdef __ANDROID__
                                 IT_TOUCH, IT_TURN,
#endif
                                 IT_RUMBLE, IT_UNLOCK, IT_RULES, IT_MOD,
#ifdef __ANDROID__
                                 IT_LAYOUT, IT_REPORT, IT_MUSICDIR, IT_MODDIR,
#endif
                               };
        for (i = 0; i < (int)(sizeof r / sizeof r[0]); i++) { out[n++] = r[i]; if (r[i] == IT_MOD && mod_offer()) out[n++] = IT_MODGET; }
#ifdef __ANDROID__
        if (port_storage_big()[0] || port_storage_card()[0]) out[n++] = IT_STORAGE;
#endif
    } else if (s_tab == TAB_VIDEO) {
        static const int r[] = { IT_SEC_SCREEN, IT_FS, IT_STRETCH, IT_BORDER, IT_VSYNC,
                                 IT_SEC_PICTURE, IT_RES, IT_UP, IT_SPRITE, IT_SMOOTH, IT_SHARPEN, IT_HIRES, IT_AUTO,
#ifdef __ANDROID__
                                 IT_BORDERDIR,
#endif
                               };
        for (i = 0; i < (int)(sizeof r / sizeof r[0]); i++) out[n++] = r[i];
    } else if (s_tab == TAB_CONTROLS) for (i = IT_ACT0; i <= IT_BDEF; i++) out[n++] = i;
    else if (s_tab == TAB_ROOM) {
        out[n++] = IT_SEC_YOU;
        out[n++] = IT_NAME;
        out[n++] = IT_DELAY;
        out[n++] = IT_SEC_SERVER;
        out[n++] = IT_ADDR;
        if (mvc2_find_state() == 2 && mvc2_find_count() && !s_osk) {   /* the servers found, a line each */
            int c = mvc2_find_count();
            if (s_srv_top >= c) s_srv_top = 0;
            for (i = 0; i < SRV_ROWS && s_srv_top + i < c; i++) out[n++] = IT_SRV0 + i;
        } else out[n++] = IT_SEARCH;                /* its state (or, with the keyboard open, how many) */
        out[n++] = IT_FIND;                         /* the buttons, under the settings */
        out[n++] = IT_JOIN;
        if (mvc2_room_active()) out[n++] = IT_LEAVE;
#ifdef _WIN32
        out[n++] = IT_FW;
#endif
    } else {
        out[n++] = IT_NMODE;
        out[n++] = IT_NADDR;
        out[n++] = IT_DELAY;
        out[n++] = IT_NSTART;                       /* buttons */
#ifdef _WIN32
        out[n++] = IT_FW;
#endif
    }
    out[n++] = IT_CLOSE;
    out[n++] = IT_QUIT;
    return n;
}

static int is_text_row(int i) { return i == IT_NAME || i == IT_ADDR || i == IT_NADDR; }
/* Lines drawn as buttons, apart from the settings above them (two to a line). */
/* Windows Firewall (mvc2_firewall.c) */
enum { FW_UNKNOWN, FW_OPEN, FW_CLOSED, FW_ASKING, FW_DECLINED, FW_FAILED };
extern int  mvc2_fw_state(void);
extern int  mvc2_fw_busy(void);
extern void mvc2_fw_check(void);
extern void mvc2_fw_open(void);
static int is_button_row(int i) { return i == IT_FW || i == IT_FIND || i == IT_NSTART || i == IT_JOIN || i == IT_LEAVE || i == IT_BDEF || i == IT_REPORT || i == IT_LAYOUT || i == IT_STORAGE || i == IT_MUSICDIR || i == IT_BORDERDIR || i == IT_MODDIR; }

/* A text line's text and its size. */
static char *text_of(int i, size_t *cap)
{
    if (i == IT_NAME) { *cap = sizeof s_name_txt; return s_name_txt; }
    if (i == IT_ADDR) { *cap = sizeof s_addr_txt; return s_addr_txt; }
    *cap = sizeof s_naddr_txt;
    return s_naddr_txt;
}

/* An address line as typed, without spaces around it. */
static void trimmed(const char *t, char *out, size_t n)
{
    size_t k;
    while (*t == ' ') t++;
    snprintf(out, n, "%s", t);
    for (k = strlen(out); k && out[k - 1] == ' '; k--) out[k - 1] = 0;
}

/* The room this game is in, as typed (NULL: none). */
static const char *room_now(void) { return mvc2_room_active() ? mvc2_room_server() : NULL; }
static int addr_is_here(void)
{
    char a[64];
    trimmed(s_addr_txt, a, sizeof a);
    return room_now() && !_stricmp(room_now(), a);
}
#ifdef __linux__                                    /* the port's renderer (port/src/render_gpu.c), Android too */
#define RES_N 4
#else
#define RES_N 3
#endif
static const char *const SET_RES[4] = { "Original", "Medium", "High", "Screen" };
static const char *const SET_OFFON[2] = { "Off", "On" };
static const char *const SET_SPRITE[4] = { "Off", "xBR", "OmniScale", "ScaleFX" };
static const char *const SET_LEVEL[3] = { "Off", "Low", "High" };
static const char *const SET_STRETCH[2] = { "Off (4:3)", "On (fills window)" };

static int set_count(int i)
{
    switch (i) {
    case IT_RES: return RES_N;
    case IT_SPRITE: return 4;
    case IT_RULES: return 3;
    case IT_MOD: return mvc2_mods_count() ? mvc2_mods_count() + 1 : 0;   /* Off, then each */
    case IT_SMOOTH: case IT_SHARPEN: return s_sprite ? 3 : 0;
    case IT_UP: case IT_FS: case IT_STRETCH: case IT_VSYNC: case IT_AUTO: case IT_RUMBLE: case IT_UNLOCK: case IT_TOUCH: case IT_TURN: return 2;
    case IT_HIRES: return pack_ok() ? 2 : 0;
    case IT_BORDER: return s_stretch ? 0 : mvc2_border_count() + 1;   /* None, then each picture */
    case IT_DELAY: return 10;                                           /* Auto, then 0-8 frames */
    case IT_BCMD: return 2;
    case IT_SWAP: return 4;
    case IT_MUSIC: case IT_SFX: return 21;                              /* 0-100 % in steps of 5 */
    case IT_NMODE: return mvc2_net_session() ? 0 : 2;                  /* Host, Join */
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
    case IT_AUTO: return s_auto;
    case IT_FS: return xbox_fb_is_fullscreen() ? 1 : 0;
    case IT_STRETCH: return s_stretch;
    case IT_VSYNC: return s_vsync;
    case IT_RUMBLE: return mvc2_rumble_strong_setting();
    case IT_SWAP: return mvc2_face_swap();
#ifdef __ANDROID__
    case IT_TOUCH: return port_touch_setting();
    case IT_TURN: return port_turn_setting();
#endif
    case IT_UNLOCK: return mvc2_unlocks_setting();
    case IT_RULES: return mvc2_rules_setting();
    case IT_MOD: return mvc2_mods_setting();
    case IT_BORDER: return mvc2_border_current() + 1;
    case IT_MUSIC: return (mvc2_music_volume() + 2) / 5;
    case IT_SFX: return (mvc2_sfx_volume() + 2) / 5;
    case IT_DELAY:
        if (mvc2_net_session()) return mvc2_net_delay_is_auto() ? 0 : mvc2_net_delay() + 1;
        return ini_delay() + 1;
    case IT_NMODE: return s_nmode;
    }
    if (i == IT_BCMD) {
        uint8_t c[9];
        mvc2_buttons_mine(c);
        return c[8];
    }
    if (is_act_row(i)) return act_button(i - IT_ACT0);
    return 0;
}

static const char *set_text(int i)
{
    int v = set_get(i);
#ifdef __ANDROID__
    if (i == IT_STORAGE) return s_join_armed == i ? "Press again to start" : port_storage_big()[0] ? "Move to built-in storage" : "Move to SD card";
#endif
    if (is_act_row(i)) {                            /* its buttons: "X", "X + RB", or none */
        static char t[48];
        uint8_t c[9];
        int k;
        if (s_capture == i) return "Press a button...";
        mvc2_buttons_mine(c);
        t[0] = 0;
        for (k = 0; k < 8; k++)
            if (c[k] == i - IT_ACT0) snprintf(t + strlen(t), sizeof t - strlen(t), "%s{%s}", t[0] ? " + " : "", BTN_NAME[k]);
        return t[0] ? t : "None";
    }
    switch (i) {
    case IT_RES: return SET_RES[v];
    case IT_SPRITE: return SET_SPRITE[v];
    case IT_SMOOTH: case IT_SHARPEN: return s_sprite ? SET_LEVEL[v] : "Needs a sprite filter";
    case IT_STRETCH: return SET_STRETCH[v];
    case IT_MUSIC: case IT_SFX: return "";      /* the bar shows it (draw_settings) */
    case IT_UP: case IT_FS: case IT_VSYNC: case IT_RUMBLE: case IT_TOUCH: return SET_OFFON[v];
    case IT_TURN: return v ? "Auto" : "Landscape";
    case IT_AUTO: return !v ? "Off" : s_auto_on && s_auto_level ? "On (turned down now)" : "On";
    case IT_HIRES:
        if (pack_ok() && tj_state(TJ_TEXTURES) != TJ_RUNNING) return tj_update(TJ_TEXTURES) ? (v ? "On (update ready)" : "Off (update ready)") : SET_OFFON[v];
        {   /* short enough for the row; the hint under the menu has the whole line */
            static char t[48];
            int st = tj_state(TJ_TEXTURES);
            if (st == TJ_RUNNING) {
                tj_short(TJ_TEXTURES, t, sizeof t);
                return t;
            }
            return st == TJ_FAILED ? "Retry download" : st == TJ_STOPPED ? "Resume download" : "Download";
        }
    case IT_BORDER: return s_stretch ? "Stretch image is on" : mvc2_border_name(v - 1);
    /* Applied when the game starts: say so until it has been restarted. */
    case IT_UNLOCK: return v == mvc2_unlocks_active() ? SET_OFFON[v] : (v ? "On: restart the game" : "Off: restart the game");
    case IT_RULES: {
        static char t[48];
        snprintf(t, sizeof t, "%s%s", mvc2_rules_name(v), v == mvc2_fight_rules() ? "" : ": restart the game");
        return t;
    }
    case IT_MOD: {
        static char t[100];
        if (!mvc2_mods_count()) return "None found";
        snprintf(t, sizeof t, "%s%s", mvc2_mods_name(v), v == mvc2_mods_active() ? "" : ": restart the game");
        return t;
    }
    case IT_MODGET: {
        static char t[48];
        switch (tj_state(TJ_MOD)) {
        case TJ_RUNNING: tj_short(TJ_MOD, t, sizeof t); return t;
        case TJ_DONE: return s_join_armed == i ? "Press again to restart" : "Installed: restart the game";
        case TJ_FAILED: return "Retry download";
        case TJ_STOPPED: return "Resume download";
        }
        return tj_update(TJ_MOD) ? "Update ready" : "Download";
    }
    case IT_DELAY: {
        static char t[48];
        int d = v - 1;
        if (v == 0) {
            if (!mvc2_net_session()) return "Auto (from the ping)";
            d = mvc2_net_delay();
            if (mvc2_net_ping()) snprintf(t, sizeof t, "Auto: %d (ping %d ms)", d, mvc2_net_ping());
            else snprintf(t, sizeof t, "Auto: %d frame%s", d, d == 1 ? "" : "s");
        } else if (d) snprintf(t, sizeof t, "%d frame%s (%d ms)", d, d == 1 ? "" : "s", (d * 1000 + 30) / 60);
        else snprintf(t, sizeof t, "None");
        return t;
    }
    case IT_NAME: case IT_ADDR: case IT_NADDR: {
        static char t[80];
        size_t cap;
        const char *v2 = text_of(i, &cap);
        if (s_sel == i) snprintf(t, sizeof t, "%s_", v2);                     /* the caret: type here */
        else snprintf(t, sizeof t, "%s", v2[0] ? v2 : i == IT_NAME ? "(type a name)"
                                                    : i == IT_ADDR ? "(type it, or search)" : "(type the host's IP)");
        return t;
    }
    case IT_SEARCH: {
        static char t[96];
        char desc[64];
        int st = mvc2_find_state(), n = mvc2_find_count();
        (void)desc;
        if (st == 1) return "Searching...";
        if (st == 0) return "Not searched yet";
        if (!n) return "None found";
        snprintf(t, sizeof t, "%d found", n);
        return t;
    }
    case IT_FIND: return mvc2_find_state() == 1 ? "Searching..." : "Search for servers";
    case IT_FW:
        switch (mvc2_fw_state()) {
        case FW_OPEN: return "Firewall is open";
        case FW_ASKING: return "Answer Windows...";
        case FW_UNKNOWN: return mvc2_fw_busy() ? "Checking firewall..." : "Open the firewall";
        default: return "Open the firewall";
        }
    case IT_JOIN: {
        char a[64];
        trimmed(s_addr_txt, a, sizeof a);
        if (!a[0]) return "Type or search first";
        if (addr_is_here()) return "You are in this room";
        if (s_join_armed == IT_JOIN) return "Press again to join";
        return "Join now";
    }
    case IT_LEAVE: {
        static char t[300];
        if (s_join_armed == IT_LEAVE) return "Press again to leave";
        (void)t;
        return "Leave the room";
    }
    case IT_NMODE: {
        static char t[96];
        if (mvc2_net_session()) {                   /* the title's note, short: "Player 2, ping 104 ms" */
            char *c;
            mvc2_net_status(t, sizeof t);
            if ((c = strstr(t, ", delay")) != NULL) *c = 0;
            if ((c = strstr(t, " (")) != NULL) *c = 0;
            if (t[0] >= 'a' && t[0] <= 'z') t[0] = (char)(t[0] - 32);
            return t;
        }
        if (v == 0) snprintf(t, sizeof t, "Host (port %d)", net_get("port", 7000));
        else snprintf(t, sizeof t, "Join a host");
        return t;
    }
    case IT_BCMD: return BTN_CMD[v & 1];
    case IT_SWAP: { static const char *const SW[4] = { "Off", "A and B", "X and Y", "A and B, X and Y" }; return SW[v & 3]; }
    case IT_NSTART: {
        static char t[96];
        char a[64];
        if (mvc2_room_active()) return "Leave the room first";
        if (mvc2_net_session()) return s_join_armed == IT_NSTART ? "Press again to end it" : "End the session";
        if (s_join_armed == IT_NSTART) return "Press again: restarts";
        if (s_nmode == 0) { snprintf(t, sizeof t, "Host on port %d", net_get("port", 7000)); return t; }
        trimmed(s_naddr_txt, a, sizeof a);
        if (!a[0]) return "Type the address first";
        snprintf(t, sizeof t, "Join %s", a);
        return t;
    }
    }
    return "";
}

static void set_put(int i, int v)
{
    switch (i) {
    case IT_RES: s_scale = v + 1; cfg_put("resolution_scale", s_scale); break;
    case IT_UP: s_upscaling = v; cfg_put("upscaling", v); break;
    case IT_SPRITE: s_sprite = v; cfg_put("sprite_filter", v); break;
    case IT_SMOOTH: s_smooth = v; cfg_put("sprite_smoothing", v); break;
    case IT_SHARPEN: s_sharpen = v; cfg_put("sprite_sharpen", v); break;
    case IT_FS: xbox_fb_toggle_fullscreen(); break;
    case IT_STRETCH: s_stretch = v; cfg_put("stretch", v); gpu_present_set_stretch(v); break;
    case IT_VSYNC: s_vsync = v; cfg_put("vsync", v); break;
    case IT_HIRES: s_hires = v; cfg_put("hires_textures", v); break;
    case IT_AUTO: s_auto = v; cfg_put("online_auto", v); break;
    case IT_RUMBLE: mvc2_rumble_strong_set(v); break;
    case IT_SWAP: mvc2_face_swap_set(v); break;
#ifdef __ANDROID__
    case IT_TOUCH: port_touch_set(v); break;
    case IT_TURN: port_turn_set(v); break;
#endif
    case IT_UNLOCK: mvc2_unlocks_set(v); break;
    case IT_RULES: mvc2_rules_set(v); break;
    case IT_MOD: mvc2_mods_set(v); break;
    case IT_BORDER: mvc2_border_select(v - 1); break;
    case IT_MUSIC: mvc2_music_volume_set(v * 5); break;
    case IT_SFX: mvc2_sfx_volume_set(v * 5); break;
    case IT_DELAY: {
        char val[16];
        if (v == 0) snprintf(val, sizeof val, "auto");
        else snprintf(val, sizeof val, "%d", v - 1);
        ini_str("netplay", "delay", val);
        if (mvc2_net_session()) { if (v == 0) mvc2_net_set_delay_auto(); else mvc2_net_set_delay(v - 1); }
        break;
    }
    case IT_NMODE: s_nmode = v; s_join_armed = 0; ini_str("netplay", "role", v ? "join" : "host"); break;
    }
    if (i == IT_BCMD) {
        uint8_t c[9];
        mvc2_buttons_mine(c);
        c[8] = (uint8_t)v;
        mvc2_buttons_set_mine(c);
    }
    if (i <= IT_SHARPEN || i == IT_VSYNC || i == IT_HIRES) s_auto_level = 0;   /* another picture: found again from it */
    video_send();
}

/* ---- the on-screen keyboard (a controller's way to type) ------------------- */

#define OSK_ROWS 5
#define OSK_COLS 10
static const char *const OSK_KEYS[4] = { "1234567890", "qwertyuiop", "asdfghjkl-", "zxcvbnm._:" };
enum { OSK_SHIFT = -1, OSK_SPACE = -2, OSK_DEL = -3, OSK_DONE = -4 };

/* The last row: Shift (columns 0-2), Space (3-5), Delete (6-7), Done (8-9). */
static int osk_group(int c) { return c < 3 ? 0 : c < 6 ? 3 : c < 8 ? 6 : 8; }
static int osk_group_end(int c) { return c < 3 ? 3 : c < 6 ? 6 : c < 8 ? 8 : 10; }
static int osk_key(int r, int c)
{
    if (r < 4) return OSK_KEYS[r][c];
    c = osk_group(c);
    return c == 0 ? OSK_SHIFT : c == 3 ? OSK_SPACE : c == 6 ? OSK_DEL : OSK_DONE;
}

static void osk_move(int dx, int dy)
{
    if (dy) {
        s_osk_r = (s_osk_r + dy + OSK_ROWS) % OSK_ROWS;
        if (s_osk_r == 4) s_osk_c = osk_group(s_osk_c);
    }
    if (dx) {
        if (s_osk_r == 4) s_osk_c = dx > 0 ? osk_group_end(s_osk_c) % OSK_COLS : osk_group((s_osk_c + OSK_COLS - 1) % OSK_COLS);
        else s_osk_c = (s_osk_c + dx + OSK_COLS) % OSK_COLS;
    }
}

/* ---- drawing --------------------------------------------------------------- */

typedef struct { HDC sdc, mdc; HBITMAP bm; HGDIOBJ oldbm; uint32_t *px; int cw, ch; POINT o; } Canvas;

/* Where things were drawn, in the overlay window's coordinates, for the mouse. */
typedef struct { RECT r, l, rr; int it; } Hit;
static Hit  s_hit[SET_ITEMS];
static int  s_nhit;
static RECT s_vol_bar[2];                           /* the music's and the effects' volume bars, for the mouse */
static RECT s_tab_r[NTABS], s_btn_r[2], s_quit_r[2], s_osk_rc[OSK_ROWS][OSK_COLS];
static int  s_hover = -1, s_hover_tab = -1, s_hover_btn = -1, s_hover_key = -1, s_mouse_in;

/* Where the overlay goes on the screen: over the game. In a room the game is a child of the room's window, which keeps
 * it just past its own right edge while the lobby's screen covers it (place_game, mvc2_room.c): then over the place
 * the game comes back to, the window's top left. */
static void game_origin(HWND game, POINT *o)
{
    HWND up = (GetWindowLongPtrA(game, GWL_STYLE) & WS_CHILD) ? GetParent(game) : NULL;
    RECT pr;
    POINT p = { 0, 0 };

    o->x = o->y = 0;
    ClientToScreen(game, o);
    if (up && GetClientRect(up, &pr) && ClientToScreen(up, &p) && o->x >= p.x + pr.right)
        *o = p;
}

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
    game_origin(game, &c->o);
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
#define SET_BASE_H 698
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
#if defined(__ANDROID__)
    static const char *const LINES[] = { "Recompiled for Android" };
#elif defined(__linux__)
    static const char *const LINES[] = { "Recompiled for Linux" };
#else
    static const char *const LINES[] = { "Recompiled for Windows" };
#endif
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
    char a[64];
    if (is_section_row(i)) return 1;                /* a heading: never chosen */
    if (i == IT_FW) return mvc2_fw_state() == FW_OPEN || mvc2_fw_busy();
    switch (i) {
    case IT_SMOOTH: case IT_SHARPEN: return !s_sprite;
    case IT_BORDER: return s_stretch;
    case IT_STORAGE: return mvc2_room_active() || mvc2_net_session();
    case IT_NMODE: return mvc2_net_session();       /* shows the session's state, nothing to change */
    case IT_NADDR: return mvc2_net_session() || s_nmode == 0;
    case IT_JOIN: trimmed(s_addr_txt, a, sizeof a); return !a[0] || addr_is_here();
    case IT_NSTART:
        if (mvc2_room_active()) return 1;
        if (mvc2_net_session() || s_nmode == 0) return 0;
        trimmed(s_naddr_txt, a, sizeof a);
        return !a[0];
    }
    return 0;
}

/* The chosen line is still on the tab and can be chosen: else the tab's first that can. */
static void fix_sel(void)
{
    int rows[SET_ITEMS], n = tab_rows(rows), k;
    for (k = 0; k < n; k++) if (rows[k] == s_sel && !row_disabled(s_sel)) return;
    for (k = 0; k < n && row_disabled(rows[k]); k++) {}
    s_sel = rows[k < n ? k : 0];
    s_join_armed = 0;
    if (!is_text_row(s_sel)) s_osk = 0;
}

static void draw_osk(Canvas *c, const UiFonts *f, int x0, int x1, int top, int bottom)
{
    int gap = ui_px(f, 4), kh = (bottom - top - 4 * gap) / OSK_ROWS, kw = (x1 - x0 - 9 * gap) / OSK_COLS, r, col;
    if (kh > ui_px(f, 34)) kh = ui_px(f, 34);
    top = bottom - (OSK_ROWS * kh + 4 * gap);
    for (r = 0; r < OSK_ROWS; r++)
        for (col = 0; col < OSK_COLS; col++) {
            RECT k;
            char lab[16];
            int key = osk_key(r, col), sel, hot, c0 = r == 4 ? osk_group(col) : col, c1 = r == 4 ? osk_group_end(col) : col + 1;
            SetRect(&k, x0 + c0 * (kw + gap), top + r * (kh + gap), x0 + c1 * (kw + gap) - gap, top + r * (kh + gap) + kh);
            s_osk_rc[r][col] = k;
            if (r == 4 && col != c0) continue;      /* one key for the group */
            sel = s_osk_r == r && (r == 4 ? osk_group(s_osk_c) == c0 : s_osk_c == col);
            hot = s_hover_key == r * OSK_COLS + c0;
            ui_round(c->mdc, &k, ui_px(f, 6), sel ? UI_PANEL_HOT : hot ? UI_BOX_HOT : UI_PANEL, sel ? UI_YELLOW : hot ? UI_WHITE : UI_EDGE,
                     sel ? ui_px(f, 2) : 1);
            if (key > 0) snprintf(lab, sizeof lab, "%c", s_osk_shift && key >= 'a' && key <= 'z' ? key - 32 : key);
            else snprintf(lab, sizeof lab, "%s", key == OSK_SHIFT ? (s_osk_shift ? "SHIFT ON" : "SHIFT")
                                               : key == OSK_SPACE ? "SPACE" : key == OSK_DEL ? "DELETE" : "DONE");
            ui_text(c->mdc, f->key, UI_WHITE, &k, lab, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
        }
}

static void settings_hint(char *msg, size_t n)
{
    char who[340];
    const char *here = room_now();
    int port = net_get("port", 7000), kb = mvc2_prompt_style() == PR_KEYS;
    const char *ok = kb ? "{k:Enter}" : "{A}", *tabs = kb ? "{k:Tab}" : "{LB} {RB}";
    if (here) snprintf(who, sizeof who, "You are in the room at %s. ", here); else who[0] = 0;
    if (s_osk) {
        snprintf(msg, n, kb ? "On-screen keyboard: click the keys, or type. {k:Enter} done."
                            : "On-screen keyboard: {A} types, {B} deletes, {X} space, {Y} shift, {START} done.");
        return;
    }
    switch (s_sel) {
    case IT_RULES:
        snprintf(msg, n, "The version fights play like. US Dreamcast is the one tournaments were played on. In a direct match both players need the same choice; in a room, "
                         "the server decides.");
        return;
    case IT_NAME:
        snprintf(msg, n, kb ? "%sThe name others see in a room. Type it ({k:Backspace} deletes); click it again for the on-screen "
                              "keyboard." : "%sThe name others see in a room. {A}: the on-screen keyboard.", who);
        return;
    case IT_ADDR:
        snprintf(msg, n, kb ? "%sThe server's address: an IP address or a name, with :port if it is not 7400. Type it, or let "
                              "Search fill it in." : "%sThe server's address: an IP address or a name, with :port if it is not "
                              "7400. {A}: the on-screen keyboard; or let Search fill it in.", who);
        return;
    case IT_SEARCH: case IT_FIND: case IT_SRV0: case IT_SRV0 + 1: case IT_SRV0 + 2: case IT_SRV_LAST:
        if (is_srv_row(s_sel))
            snprintf(msg, n, "%s%s or a click puts this server in the address line; then Join now.%s", who, ok,
                     mvc2_find_count() > SRV_ROWS ? " Left/Right: more servers." : "");
        else if (mvc2_find_state() == 2 && !mvc2_find_count())
            snprintf(msg, n, "%sNo server answered. One on the internet, or behind a firewall that blocks UDP port 7400, is not "
                     "found: type its address above.", who);
        else
            snprintf(msg, n, "%sLooks for servers on your home network and VPNs (Tailscale, ZeroTier, Hamachi, Radmin) and fills "
                     "in the address. Pick another server from the list under the address.", who);
        return;
    case IT_JOIN:
        snprintf(msg, n, "%s%s twice to join: the game starts again in the server's room. %s the other tabs.", who, ok, tabs);
        return;
    case IT_FW:
        switch (mvc2_fw_state()) {
        case FW_OPEN: snprintf(msg, n, "%sWindows Firewall lets other players reach this game on every network: home, "
                               "public and VPNs (Tailscale, ZeroTier, Hamachi, SoftEther, NetBird, Radmin).", who); break;
        case FW_ASKING: snprintf(msg, n, "Windows is asking whether the game may change the firewall: answer Yes (it may "
                                 "be behind this window, on the taskbar)."); break;
        case FW_DECLINED: snprintf(msg, n, "Windows was told no: the firewall is as it was. Press again to be asked again."); break;
        case FW_FAILED: snprintf(msg, n, "The firewall could not be changed (it may be run by another security program): "
                                 "let mvc2_recomp.exe in there, TCP and UDP."); break;
        default: snprintf(msg, n, "%sLets other players reach this game through Windows Firewall on every network, VPNs "
                          "included (they are often \"Public\" networks, which Windows keeps closed). Windows asks you "
                          "first (administrator).", who); break;
        }
        return;
    case IT_LEAVE:
        snprintf(msg, n, "%s%s twice to leave the room; the game starts again on its own.", who, ok);
        return;
    case IT_MUSIC:
        snprintf(msg, n, "How loud the game's music is, from off to full; sound effects and voices stay as they are. "
                 "Left/Right: steps of 5%%; click or drag the bar. %s", mvc2_net_session() ? "Heard at once."
                 : "The game is paused while this menu is open: you hear the change when it closes.");
        return;
    case IT_SFX:
        snprintf(msg, n, "How loud the sound effects and voices are, from off to full; the music stays as it is. "
                 "Left/Right: steps of 5%%; click or drag the bar. %s", mvc2_net_session() ? "Heard at once."
                 : "The game is paused while this menu is open: you hear the change when it closes.");
        return;
    case IT_AUTO:
        if (s_auto && s_auto_on && s_auto_level) {
            Vid v;
            vid_at(s_auto_level, &v);
            snprintf(msg, n, "This PC could not hold 60 frames a second in this match, so for online play the picture is turned "
                     "down: render scale %dx, upscaling %s, sprite filter %s, VSync %s, hi-res textures %s. Your own settings come "
                     "back offline.", v.scale, SET_OFFON[v.up], v.sprite ? "on" : "off", SET_OFFON[v.vsync], SET_OFFON[v.hires]);
        } else
            snprintf(msg, n, "Online, a PC that cannot hold 60 frames a second slows both players down. With this on, the game "
                     "turns the picture down a step at a time until it does, in online matches only. Your own settings are kept.");
        return;
    case IT_TOUCH:
        snprintf(msg, n, "The stick and buttons on the touch screen. Off: for playing with a controller. Touch the screen and the "
                 "MENU button comes up, then fades away.");
        return;
    case IT_LAYOUT:
        snprintf(msg, n, "%s%s to arrange the stick and buttons on the touch screen: move them anywhere, change their size, remove "
                 "or add any of them. Landscape and portrait each keep their own.", who, ok);
        return;
    case IT_MUSICDIR:
        snprintf(msg, n, "%s%s to open the music folder in Android's Files app: put your own songs there (ogg, mp3, wav), named as its "
                 "README says. They play from the game's next start.", who, ok);
        return;
    case IT_MOD:
        if (mvc2_mods_count())
            snprintf(msg, n, "Other voices, pictures or menu words, from the mods folder. It changes at the game's next start. Your game files "
                     "stay as they are, and you can play online with anyone, with or without the mod (menu words: offline only).");
        else
#ifdef __ANDROID__
            snprintf(msg, n, "Other voices, pictures or menu words. None yet: download the Spanish mod below, or unpack a mod made for this "
                     "game and put its folder in the mods folder (Open mods folder).");
#else
            snprintf(msg, n, "Other voices, pictures or menu words. None yet: download the Spanish mod below, or unpack a mod made for this "
                     "game into the mods folder beside the game, a folder for each mod.");
#endif
        return;
    case IT_MODGET: {
        char line[200];
        int st = tj_state(TJ_MOD);
        tj_text(TJ_MOD, line, sizeof line);
        if (st == TJ_RUNNING) snprintf(msg, n, "Spanish mod: %s. It carries on while you play; %s stops it (the download so far is kept).", line, ok);
        else if (st == TJ_DONE && (mvc2_room_active() || mvc2_net_session())) snprintf(msg, n, "The Spanish mod is installed and switched on. You hear and see it from the game's next start.");
        else if (st == TJ_DONE) snprintf(msg, n, "The Spanish mod is installed and switched on. %s twice to start the game again with it: a match you are in ends. Mod, above, switches it off.", ok);
        else if (st != TJ_IDLE) snprintf(msg, n, "Spanish mod: %s", line);
        else if (tj_update(TJ_MOD)) snprintf(msg, n, "%sA newer Spanish mod is ready. %s downloads it (%d MB) and replaces yours while you play.", who, ok, tj_mb(TJ_MOD));
        else snprintf(msg, n, "%sThe fighters, the announcer and the menus in Latin American Spanish. %s downloads it (%d MB) and installs it while "
                      "you play. You can play online with anyone; online the menus stay in English.", who, ok, tj_mb(TJ_MOD));
        return;
    }
    case IT_MODDIR:
        snprintf(msg, n, "%s%s to open the mods folder in Android's Files app: put an unpacked mod's folder there. The game uses it from "
                 "its next start.", who, ok);
        return;
    case IT_BORDERDIR:
        snprintf(msg, n, "%s%s to open the borders folder in Android's Files app: put your own pictures there (png, jpg), then pick one "
                 "at Border.", who, ok);
        return;
#ifdef __ANDROID__
    case IT_STORAGE:
        snprintf(msg, n, "%s%s twice to move the game files and the hi-res textures to %s. The game starts again and moves them; "
                 "about a minute, longer with the textures. Your saves and settings stay in built-in storage.", who, ok, port_storage_big()[0] ? "built-in storage" : "the SD card");
        return;
#endif
    case IT_TURN:
        snprintf(msg, n, "Auto: the game starts sideways, then turns with the device. Landscape: it always stays sideways.");
        return;
    case IT_REPORT:
        snprintf(msg, n, "%s%s to put the game's last logs in one file and pick where to send it. Player names, room addresses and "
                 "your settings' private parts are left out. Nothing is sent until you choose.", who, ok);
        return;
    case IT_SWAP:
        snprintf(msg, n, "For a controller whose buttons are the other way round: A and B (the bottom and right buttons) trade "
                 "places, and/or X and Y (left and top), everywhere: in the game, this menu and the room's chat. The button "
                 "icons follow. Left/Right changes it.");
        return;
    case IT_BCMD:
        snprintf(msg, n, "COMMAND, the game's own option: Long gives you more time to finish a special move's motion "
                 "(about 10 frames more). Left/Right changes it.");
        return;
    case IT_BDEF:
        snprintf(msg, n, "Puts the game's own buttons back: {X} Light Punch, {Y} Heavy Punch, {A} Light Kick, {B} Heavy Kick, "
                 "{RB} LP + HP, {LB} LK + HK, {LT} Partner A, {RT} Partner B; Command Normal.");
        return;
    default:
        if (!is_act_row(s_sel)) break;
        if (s_capture == s_sel)
            snprintf(msg, n, kb ? "Press the key for %s. {k:Esc} cancels. A button that already had a move swaps with it."
                              : "Press the button for %s. {START} or {BACK} cancels. A button that already had a move swaps "
                                "with it.", SET_LABEL[s_sel]);
        else if (mvc2_room_active())
            snprintf(msg, n, "%s%s, then press the button for this move. The room's server keeps yours: it is used from your next "
                     "match, as player 1 or player 2, on any PC you join from.", who, ok);
        else
            snprintf(msg, n, "%s, then press the button for this move (Left/Right also steps through them). As the game's Button "
                     "Config (player 1's: it changes there too); in a room it is yours as player 1 or player 2.", ok);
        return;
    case IT_DELAY:
        snprintf(msg, n, "Frames between pressing a button and the move, in a netplay match. Auto picks it from the ping (1 on "
                 "a LAN, 3 at 100 ms) and keeps adjusting during the match. More delay: fewer rollbacks.");
        return;
    case IT_NMODE: case IT_NADDR: case IT_NSTART:
        if (mvc2_room_active())
            snprintf(msg, n, "%sA room plays its matches through its server. Leave it (Online tab) to play a direct session.", who);
        else if (mvc2_net_session())
            snprintf(msg, n, "Netplay: the game keeps running while this menu is open, and your player stands still. Start "
                     "pressed twice ends the session: the game starts again.");
        else if (s_sel == IT_NADDR)
            snprintf(msg, n, "The host's IP address, with :port if it is not %d. Type it, or press A for the on-screen keyboard.",
                     port);
        else
            snprintf(msg, n, "Straight to another PC, without a server. Host: the other player joins you (let UDP port %d in on "
                     "your router). Join: type the host's address. Start, pressed twice, starts the game again for it.", port);
        return;
    }
    if (mvc2_net_session())
        snprintf(msg, n, "Netplay: the game keeps running while this menu is open, and your player stands still. %s closes.",
                 kb ? "{k:F1} or {k:Esc}" : "{B}");
    else
        snprintf(msg, n, "%s Saved at once. Render scale, sprite filters and hi-res textures apply when you close this. %s the "
                 "other tabs. %s closes.", kb ? "Up/Down choose, Left/Right change, {k:Enter} confirms; the mouse works too."
                 : "{DPAD} choose and change, {A} confirms.", tabs, kb ? "{k:F1} or {k:Esc}" : "{B}");
}

/* A volume line (music, effects): its level, set, bar. */
static int vol_get(int it) { return it == IT_SFX ? mvc2_sfx_volume() : mvc2_music_volume(); }
static void vol_set(int it, int v) { if (it == IT_SFX) mvc2_sfx_volume_set(v); else mvc2_music_volume_set(v); }
static RECT *vol_bar_r(int it) { return &s_vol_bar[it == IT_SFX]; }

/* A volume line: a bar between the arrows, filled to the level, the level on it. */
static void music_bar(Canvas *c, const UiFonts *f, const Hit *h, int hot)
{
    RECT t, fill_r;
    int v = vol_get(h->it), in = ui_px(f, 2);
    char pct[16];
    SetRect(&t, h->l.right + ui_px(f, 2), h->l.top + in, h->rr.left - ui_px(f, 2), h->l.bottom - in);
    *vol_bar_r(h->it) = t;
    ui_round(c->mdc, &t, ui_px(f, 5), UI_BOX, hot ? UI_YELLOW : UI_EDGE, 1);
    fill_r = t;
    InflateRect(&fill_r, -ui_px(f, 2), -ui_px(f, 2));
    fill_r.right = fill_r.left + (fill_r.right - fill_r.left) * v / 100;
    if (fill_r.right > fill_r.left + ui_px(f, 4)) ui_round(c->mdc, &fill_r, ui_px(f, 4), hot ? UI_RED_HOT : UI_RED, hot ? UI_RED_HOT : UI_RED, 0);
    if (v) snprintf(pct, sizeof pct, "%d%%", v); else snprintf(pct, sizeof pct, "Off");
    ui_text(c->mdc, f->key, UI_WHITE, &t, pct, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
}

/* A volume from a point on its bar. */
static int music_from_x(int it, int x)
{
    const RECT *b = vol_bar_r(it);
    int w = b->right - b->left, v;
    if (w <= 0) return vol_get(it);
    v = (x - b->left) * 100 / w;
    v = (v + 2) / 5 * 5;
    return v < 0 ? 0 : v > 100 ? 100 : v;
}

static void draw_settings(void)
{
    Canvas c;
    UiFonts f;
    RECT dr, band, row, hint, b0, b1;
    int dw, dh, dx, dy, x0, x1, ry0, rp, nrows = 0;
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
        ui_header(c.mdc, &f, &band, m ? strip : STRIP_TEXT, "SETTINGS", TABS, NTABS, s_tab, s_hover_tab, s_tab_r);
    }
    x0 = dx + ui_px(&f, 26); x1 = dx + ui_px(&f, SET_CONTENT_W) - ui_px(&f, 26);
    ry0 = dy + ui_px(&f, 98); rp = ui_px(&f, ROW_PITCH);
    s_nhit = 0;
    {
        int rows[SET_ITEMS], n = tab_rows(rows), k, y = ry0, nbtn = 0, lines = 0;
        for (k = 0; k < n - 2; k++) nbtn += is_button_row(rows[k]);
        for (k = 0; k < n - 2; k++) {              /* the last two are the buttons */
            Hit *h;
            int it = rows[k];
            if (is_section_row(it)) {               /* a heading over the settings under it */
                if (k > 0) y += rp / 4;
                SetRect(&row, x0, y, x1, y + ui_px(&f, ROW_PITCH - 4));
                ui_section(c.mdc, &f, &row, SET_LABEL[it]);
                y += rp; lines++;
                continue;
            }
            h = &s_hit[s_nhit++];
            if (is_button_row(it)) {                /* buttons, not settings: two to a line, the first set apart */
                int bi = 0, j, gap = ui_px(&f, 12), half = (x1 - x0 - gap) / 2, top = y + ui_px(&f, 2), bot;
                char lab[96];
                for (j = 0; j < k; j++) bi += is_button_row(rows[j]);
                if (bi == 0 && lines + (nbtn + 1) / 2 + 1 <= LAYOUT_ROWS) { y += rp / 2; top = y + ui_px(&f, 2); }
                bot = y + ui_px(&f, ROW_PITCH - 2);
                if (bi % 2 == 1) SetRect(&row, x1 - half, top, x1, bot);             /* the second of a pair */
                else if (bi + 1 < nbtn) SetRect(&row, x0, top, x0 + half, bot);       /* the first of a pair */
                else SetRect(&row, x0 + (x1 - x0 - half) / 2, top, x0 + (x1 - x0 - half) / 2 + half, bot);   /* alone */
                snprintf(lab, sizeof lab, "%s", it == IT_BDEF || it == IT_REPORT || it == IT_LAYOUT || it == IT_MUSICDIR || it == IT_BORDERDIR || it == IT_MODDIR ? SET_LABEL[it] : set_text(it));
                CharUpperA(lab);
                ui_button(c.mdc, &f, &row, lab, 0, it == s_sel, it == s_hover && it != s_sel && !row_disabled(it));
                if (row_disabled(it)) {             /* nothing to do yet: dimmed */
                    BLENDFUNCTION bf = { AC_SRC_OVER, 0, 150, 0 };
                    HDC dc2 = CreateCompatibleDC(c.mdc);
                    HBITMAP bm = CreateCompatibleBitmap(c.mdc, 1, 1);
                    HGDIOBJ ob = SelectObject(dc2, bm);
                    SetPixel(dc2, 0, 0, RGB(10, 14, 40));
                    GdiAlphaBlend(c.mdc, row.left, row.top, row.right - row.left, row.bottom - row.top, dc2, 0, 0, 1, 1, bf);
                    SelectObject(dc2, ob); DeleteObject(bm); DeleteDC(dc2);
                }
                h->r = row; h->it = it;
                SetRectEmpty(&h->l); SetRectEmpty(&h->rr);
                if (bi % 2 == 1 || bi + 1 == nbtn) { y += rp + (s_tab == TAB_GAME ? rp / 4 : 0); lines++; }
                continue;
            }
            if (is_srv_row(it)) {                   /* a server found: its whole name, players at the right */
                int idx = s_srv_top + it - IT_SRV0, sel = it == s_sel, hov = it == s_hover && !sel, pk = idx == s_found_pick;
                char a[64], d[112], name[112], pl[32];
                char *open;
                RECT nr, pr;
                SetRect(&row, x0 + ui_px(&f, 18), y, x1, y + ui_px(&f, ROW_PITCH - 4));
                y += rp; lines++;
                if (!mvc2_find_get(idx, a, sizeof a, d, sizeof d)) d[0] = 0;
                snprintf(name, sizeof name, "%s", d);    /* "Name (n/max)": the name, and the count apart */
                pl[0] = 0;
                if ((open = strrchr(name, '(')) != NULL && open > name) {
                    snprintf(pl, sizeof pl, "%s", open + 1);
                    if (pl[0] && pl[strlen(pl) - 1] == ')') pl[strlen(pl) - 1] = 0;
                    open[-1] = 0;
                    if (strchr(pl, '/')) strncat(pl, " players", sizeof pl - strlen(pl) - 1);
                }
                ui_round(c.mdc, &row, ui_px(&f, 9), sel ? UI_BOX_HOT : hov ? RGB(11, 15, 42) : UI_BOX,
                         sel ? UI_YELLOW : pk ? UI_EDGE : hov ? UI_EDGE : UI_BOX_EDGE, sel || pk ? ui_px(&f, 2) : 1);
                if (pk) {                           /* the one in the address line: a mark at its left */
                    RECT m;
                    int r0 = ui_px(&f, 5), cy = (row.top + row.bottom) / 2, cx = row.left + ui_px(&f, 14);
                    SetRect(&m, cx - r0, cy - r0, cx + r0, cy + r0);
                    ui_round(c.mdc, &m, r0, UI_YELLOW, UI_YELLOW, 1);
                }
                SetRect(&pr, row.right - ui_px(&f, 116), row.top, row.right - ui_px(&f, 12), row.bottom);
                SetRect(&nr, row.left + ui_px(&f, 28), row.top, pr.left - ui_px(&f, 6), row.bottom);
                {   /* a long name in the smaller letters, so all of it shows */
                    SIZE sz;
                    HGDIOBJ of = SelectObject(c.mdc, f.body);
                    ui_extent(c.mdc, name, (int)strlen(name), &sz);
                    SelectObject(c.mdc, of);
                    ui_text(c.mdc, sz.cx > nr.right - nr.left ? f.fine : f.body, sel ? UI_WHITE : UI_TEXT, &nr, name,
                            DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
                }
                ui_text(c.mdc, f.fine, UI_DIM, &pr, pl, DT_RIGHT | DT_VCENTER | DT_SINGLELINE);
                if (it == IT_SRV_LAST || idx + 1 >= mvc2_find_count()) {   /* more than fit: which page */
                    int cnt = mvc2_find_count();
                    if (cnt > SRV_ROWS) {
                        char pg[48];
                        RECT t2;
                        snprintf(pg, sizeof pg, "%d-%d of %d  (Left/Right: more)", s_srv_top + 1, idx + 1, cnt);
                        SetRect(&t2, x0, row.bottom, x1, row.bottom + ui_px(&f, 16));
                        ui_text(c.mdc, f.fine, UI_DIM, &t2, pg, DT_RIGHT | DT_TOP | DT_SINGLELINE);
                    }
                }
                h->r = row; h->it = it;
                SetRectEmpty(&h->l); SetRectEmpty(&h->rr);
                continue;
            }
            SetRect(&row, x0, y, x1, y + ui_px(&f, ROW_PITCH - 4));
            y += rp; lines++;
            ui_option_row(c.mdc, &f, &row, SET_LABEL[it], is_act_row(it) ? "" : set_text(it), it == s_sel,
                          it == s_hover && it != s_sel, row_disabled(it), &h->l, &h->rr);
            h->r = row; h->it = it;
            if (is_act_row(it)) {                   /* the pad's buttons for the move, as the pad shows them */
                RECT v;
                SetRect(&v, h->l.right, h->l.top, h->rr.left, h->l.bottom);
                ui_prompt_text(c.mdc, &f, f.key, UI_WHITE, &v, set_text(it), DT_CENTER | DT_VCENTER, mvc2_prompt_pad_style());
            }
            if (it == IT_MUSIC || it == IT_SFX) music_bar(&c, &f, h, it == s_sel || it == s_hover);
            if (is_text_row(it)) {                  /* typed, not stepped: no arrows */
                HBRUSH br = CreateSolidBrush(it == s_sel || it == s_hover ? UI_PANEL_HOT : UI_PANEL);
                int a = ui_px(&f, 7);
                RECT t;
                SetRect(&t, (h->l.left + h->l.right) / 2 - a, (h->l.top + h->l.bottom) / 2 - a, (h->l.left + h->l.right) / 2 + a,
                        (h->l.top + h->l.bottom) / 2 + a);
                FillRect(c.mdc, &t, br);
                SetRect(&t, (h->rr.left + h->rr.right) / 2 - a, (h->rr.top + h->rr.bottom) / 2 - a,
                        (h->rr.left + h->rr.right) / 2 + a, (h->rr.top + h->rr.bottom) / 2 + a);
                FillRect(c.mdc, &t, br);
                DeleteObject(br);
                SetRectEmpty(&h->l); SetRectEmpty(&h->rr);
            }
        }
        nrows = (y - ry0 + rp - 1) / rp;
    }
    if (s_osk) draw_osk(&c, &f, x0, x1, ry0 + nrows * rp + ui_px(&f, 6), ry0 + LAYOUT_ROWS * rp - ui_px(&f, 4));
    {
        int y = ry0 + LAYOUT_ROWS * rp + ui_px(&f, 8), bw = (x1 - x0 - ui_px(&f, 12)) / 2;
        SetRect(&b0, x0, y, x0 + bw, y + ui_px(&f, 38));
        SetRect(&b1, x1 - bw, y, x1, y + ui_px(&f, 38));
        ui_button(c.mdc, &f, &b0, "CLOSE MENU", 0, s_sel == IT_CLOSE, s_hover_btn == 0);
        ui_button(c.mdc, &f, &b1, s_armed ? "PRESS AGAIN TO QUIT" : "QUIT GAME", 1, s_sel == IT_QUIT, s_hover_btn == 1);
        s_btn_r[0] = b0; s_btn_r[1] = b1;
        SetRect(&hint, x0, b0.bottom + ui_px(&f, 6), x1, dy + dh - ui_px(&f, 4));
    }
    if (s_sel == IT_HIRES && (!pack_ok() || tj_update(TJ_TEXTURES))) {
        char line[200], msg[400];
        int st = tj_state(TJ_TEXTURES), ps = mvc2_prompt_style();
        const char *ok = ps == PR_KEYS ? "{k:Enter}" : "{A}";
        tj_text(TJ_TEXTURES, line, sizeof line);
        if (st == TJ_IDLE && pack_ok())
            snprintf(msg, sizeof msg, "A better hi-res texture pack is ready: truer colors, and drawings closer to the original art. %s downloads it "
                     "(%d MB) and replaces yours while you play. Left and right switch the textures on and off.", ok, tj_mb(TJ_TEXTURES));
        else if (st == TJ_IDLE)
            snprintf(msg, sizeof msg, "The hi-res texture pack is not installed. %s downloads it (%d MB) and installs it "
                     "while you play; the game uses it from the next stage or menu.", ok, tj_mb(TJ_TEXTURES));
        else if (st == TJ_RUNNING)
            snprintf(msg, sizeof msg, "Hi-res texture pack: %s. It carries on while you play; %s stops it (the download so "
                     "far is kept).", line, ok);
        else snprintf(msg, sizeof msg, "Hi-res texture pack: %s", line);
        ui_prompt_text(c.mdc, &f, f.fine, st == TJ_FAILED ? UI_YELLOW : UI_TEXT, &hint, msg, DT_LEFT | DT_WORDBREAK, ps);
    } else {
        char msg[640];
        settings_hint(msg, sizeof msg);
        ui_prompt_text(c.mdc, &f, f.fine, UI_TEXT, &hint, msg, DT_LEFT | DT_WORDBREAK, mvc2_prompt_style());
    }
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
    for (i = 0; i < 2; i++) {
        ui_button(c.mdc, &f, &btn[i], i ? "YES" : "NO", i == 1, s_quit_yes == i, s_hover_btn == i);
        s_quit_r[i] = btn[i];
    }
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

static void mouse_move(int x, int y);
static void mouse_click(int x, int y);

static LRESULT CALLBACK win_proc(HWND h, UINT m, WPARAM w, LPARAM l)
{
    switch (m) {
    case WM_NCHITTEST: return s_active ? HTCLIENT : HTTRANSPARENT;   /* clicks while a menu is up, never the focus */
    case WM_MOUSEACTIVATE: return MA_NOACTIVATE;
    case WM_SETCURSOR: SetCursor(LoadCursorA(NULL, IDC_ARROW)); return TRUE;   /* the game window hides the pointer */
    case WM_MOUSEMOVE:
        if (!s_mouse_in) {
            TRACKMOUSEEVENT t;
            t.cbSize = sizeof t; t.dwFlags = TME_LEAVE; t.hwndTrack = h; t.dwHoverTime = 0;
            TrackMouseEvent(&t);
            s_mouse_in = 1;
        }
        mouse_move(GET_X_LPARAM(l), GET_Y_LPARAM(l));
        return 0;
    case WM_MOUSELEAVE:
        s_mouse_in = 0;
        mouse_move(-1, -1);
        return 0;
    case WM_LBUTTONDOWN: case WM_LBUTTONDBLCLK:
        mvc2_prompt_click();
        mouse_click(GET_X_LPARAM(l), GET_Y_LPARAM(l));
        return 0;
    }
    return DefWindowProcA(h, m, w, l);
}

/* The overlay's window, over the game's: the F1 menu, the quit prompt, netplay's waiting card. */
static int overlay_window(void)
{
    if (!s_win) {
        WNDCLASSA wc;
        memset(&wc, 0, sizeof wc);
        wc.lpfnWndProc = win_proc;
        wc.hInstance = GetModuleHandleA(NULL);
        wc.hCursor = LoadCursorA(NULL, IDC_ARROW);
        wc.lpszClassName = "Mvc2Overlay";
        RegisterClassA(&wc);
        s_win = CreateWindowExA(WS_EX_LAYERED | WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW, wc.lpszClassName, "",
                                WS_POPUP, 0, 0, 1, 1, xbox_fb_window(), NULL, wc.hInstance, NULL);
    }
    return s_win != NULL;
}

static void open_overlay(int settings)
{
    if (!overlay_window())
        return;
    xbox_InputKeysClear();                          /* nothing the game saw as held stays held */
    xbox_input_block = 1;
    s_unblock_wait = 0; s_pad_valid = 0;
    s_settings = settings; s_sel = -1; s_armed = 0; s_quit_yes = 0; s_join_armed = 0; s_osk = 0;
    s_hover = s_hover_tab = s_hover_btn = s_hover_key = -1;
    if (settings && (s_tab == TAB_ROOM || s_tab == TAB_DIRECT)) mvc2_fw_check();
    if (settings) {                                 /* the text lines, as saved */
        char path[MAX_PATH], role[8];
        cfg_path(path, sizeof path);
        GetPrivateProfileStringA("lobby", "name", "", s_name_txt, sizeof s_name_txt, path);
        if (room_now()) snprintf(s_addr_txt, sizeof s_addr_txt, "%s", room_now());
        else GetPrivateProfileStringA("lobby", "server", "", s_addr_txt, sizeof s_addr_txt, path);
        if (!_stricmp(s_addr_txt, "public")) {           /* the public server: by its name once it has told it */
            extern const char *mvc2_public_server(void);
            snprintf(s_addr_txt, sizeof s_addr_txt, "%s", mvc2_public_server());
        }
        if (!s_addr_txt[0]) { extern const char *mvc2_public_server(void); snprintf(s_addr_txt, sizeof s_addr_txt, "%s", mvc2_public_server()); }
        GetPrivateProfileStringA("netplay", "address", "", s_naddr_txt, sizeof s_naddr_txt, path);
        GetPrivateProfileStringA("netplay", "role", "", role, sizeof role, path);
        s_nmode = role[0] ? !_stricmp(role, "join") : s_naddr_txt[0] != 0;
        s_find_seen = mvc2_find_state();
    }
#ifdef __ANDROID__
    s_folder = 0;
#endif
    if (settings) mvc2_border_rescan();           /* pictures added to the borders folder since */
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
    s_capture = -1;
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
    s_settings = 0; s_armed = 0; s_osk = 0;
    if (s_win) ShowWindow(s_win, SW_HIDE);
}

static void quit_game(void)
{
    extern void mvc2_diag_flush(void);
    mvc2_diag_flush();                              /* the log file gets the last lines first */
    TerminateProcess(GetCurrentProcess(), 0);
}

/* DIRECT's Start: start this program again as host (mode 1), joined to the typed address (2), or with no session (0,
 * which ends one), then end this one. The command line is kept but for its own netplay switches; the new game reads
 * the input delay from settings.ini. */
static void net_restart(int mode)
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
    trimmed(s_naddr_txt, a, sizeof a);
    extra[0] = 0;
    if (mode == 2) {
        if (strchr(a, ':')) _snwprintf(extra, 200, L" --join %hs", a);
        else _snwprintf(extra, 200, L" --join %hs:%d", a, net_get("port", 7000));
    } else if (mode == 1) _snwprintf(extra, 200, L" --host %d", net_get("port", 7000));
    wcsncat(cmd, extra, 2048 - wcslen(cmd) - 1);
    memset(&si, 0, sizeof si);
    si.cb = sizeof si;
    { extern void mvc2_net_env_reset(void); mvc2_net_env_reset(); }   /* not this game's --host/--join, nor its save */
    fprintf(stderr, "[NET] restarting %s: %ls\n", mode ? "for netplay" : "to end the netplay session", cmd);
    if (!CreateProcessW(exe, cmd, NULL, NULL, FALSE, 0, NULL, NULL, &si, &pi)) {
        fprintf(stderr, "[NET] could not start the game again (error %lu)\n", GetLastError());
        return;
    }
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    quit_game();
}

/* ---- keys -------------------------------------------------------------------- */

/* ROOM: join the server in the address line (IT_JOIN), or leave this room (IT_LEAVE). Press twice: the game starts
 * again (mvc2_room.c). */
static void net_join(int i)
{
    char a[64];
    a[0] = 0;
    if (i == IT_JOIN) {
        trimmed(s_addr_txt, a, sizeof a);
        if (!a[0] || addr_is_here()) return;        /* nothing typed, or here already */
    }
    if (s_join_armed != i) { s_join_armed = i; return; }
    if (a[0]) ini_str("lobby", "server", a);
    ini_str("lobby", "name", s_name_txt);
    fprintf(stderr, "[ROOM] %s from the F1 menu%s%s\n", a[0] ? "joining a room" : "leaving the room", a[0] ? ": " : "", a);
    close_overlay();
    mvc2_room_switch(a);                            /* ends this game (now, or once the room's window has left) */
}

/* A server the search found goes into the address line. */
static void found_fill(int k)
{
    char a[64];
    if (!mvc2_find_get(k, a, sizeof a, NULL, 0)) return;
    s_found_pick = k;
    snprintf(s_addr_txt, sizeof s_addr_txt, "%s", a);
    ini_str("lobby", "server", s_addr_txt);
    s_join_armed = 0;
}

static void search_start(int asked)
{
    s_search_user = asked;
    s_found_pick = 0;
    s_join_armed = 0;
    mvc2_find_start(7400);
}

static void set_tab(int t)
{
    s_capture = -1;
    s_tab = (t + NTABS) % NTABS;
    s_sel = -1;                                     /* fix_sel: the tab's first line */
    s_armed = 0; s_join_armed = 0; s_osk = 0;
    if (s_tab == TAB_ROOM && mvc2_find_state() == 0) search_start(0);   /* the first look: search at once */
    if (s_tab == TAB_ROOM || s_tab == TAB_DIRECT) mvc2_fw_check();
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

/* The text line s_sel changed: saved as it is typed. */
static void text_saved(void)
{
    s_join_armed = 0;
    if (s_sel == IT_NAME) ini_str("lobby", "name", s_name_txt);
    else if (s_sel == IT_ADDR) ini_str("lobby", "server", s_addr_txt);
    else ini_str("netplay", "address", s_naddr_txt);
}

static void text_insert(int ch)
{
    size_t cap, n;
    char *t;
    if (!is_text_row(s_sel)) return;
    t = text_of(s_sel, &cap);
    n = strlen(t);
    if (s_sel != IT_NAME && !(isalnum(ch) || ch == '.' || ch == ':' || ch == '-' || ch == '_' || ch == '[' || ch == ']')) return;
    if (n + 1 >= cap) return;
    t[n] = (char)ch; t[n + 1] = 0;
    text_saved();
}

static void text_backspace(void)
{
    size_t cap, n;
    char *t;
    if (!is_text_row(s_sel)) return;
    t = text_of(s_sel, &cap);
    n = strlen(t);
    if (!n) return;
    t[n - 1] = 0;
    text_saved();
}

static void text_key(unsigned w, long l)
{
    int ch;
    if (w == VK_BACK) text_backspace();
    else if ((ch = typed_char(w, l)) != 0) text_insert(ch);
    else return;
    draw();
}

static void osk_press(void)
{
    int k = osk_key(s_osk_r, s_osk_c);
    if (k == OSK_SHIFT) s_osk_shift = !s_osk_shift;
    else if (k == OSK_SPACE) text_insert(' ');
    else if (k == OSK_DEL) text_backspace();
    else if (k == OSK_DONE) s_osk = 0;
    else {
        text_insert(s_osk_shift && k >= 'a' && k <= 'z' ? k - 32 : k);
        s_osk_shift = 0;                            /* one capital, like a phone's */
    }
}

static void select_row(int it)
{
    if (it != s_capture) s_capture = -1;
    if (it == s_sel) return;
    s_sel = it;
    s_armed = 0; s_join_armed = 0;
    s_osk = 0;
}

/* Enter, A or a click on the value: a setting moves on, a button-like line acts. */
static int pack_offer(int i) { return i == IT_HIRES && (tj_update(TJ_TEXTURES) || tj_state(TJ_TEXTURES) == TJ_RUNNING); }      /* Enter gets the newer pack, or stops it */
static int enter_dir(int i) { return set_count(i) && !pack_offer(i) && !is_act_row(i) ? +1 : 0; }

static void settings_change(int i, int dir)
{
    int n = set_count(i);
    if (i == IT_SEARCH || i == IT_FIND) {
        if (dir == 0) search_start(1);
        draw();
        return;
    }
    if (is_srv_row(i)) {                            /* A / Enter / a click: this server into the address line */
        int c = mvc2_find_count();
        if (dir == 0) { if (s_srv_top + i - IT_SRV0 < c) found_fill(s_srv_top + i - IT_SRV0); }
        else if (c > SRV_ROWS) {                    /* Left/Right: the page before or after */
            int pages = (c + SRV_ROWS - 1) / SRV_ROWS;
            s_srv_top = (s_srv_top / SRV_ROWS + (dir > 0 ? 1 : pages - 1)) % pages * SRV_ROWS;
        }
        draw();
        return;
    }
    if (i == IT_FW) {                               /* Windows asks (UAC); tick redraws when it is done */
        if (dir == 0) mvc2_fw_open();
        draw();
        return;
    }
    if (i == IT_JOIN || i == IT_LEAVE) {
        if (dir == 0) net_join(i);
        draw();
        return;
    }
    if (is_act_row(i)) {                            /* A / Enter / a click: wait for the button; Left/Right: the next one */
        if (dir == 0) { s_capture = s_capture == i ? -1 : i; s_capture_t = GetTickCount(); }
        else { s_capture = -1; act_assign(i - IT_ACT0, (act_button(i - IT_ACT0) + (dir > 0 ? 1 : 7)) % 8); }
        draw();
        return;
    }
#ifdef __ANDROID__
    if (i == IT_MUSICDIR || i == IT_BORDERDIR || i == IT_MODDIR) {
        if (dir == 0) { port_android_folder(i == IT_MUSICDIR ? "music" : i == IT_MODDIR ? "mods" : "borders"); s_folder = 1; }
        return;
    }
    if (i == IT_LAYOUT) {
        if (dir == 0) port_touch_edit();
        return;
    }
    if (i == IT_STORAGE) {
        if (dir == 0 && !row_disabled(i)) {
            if (s_join_armed != i) s_join_armed = i;
            else { port_storage_ask_move(); net_restart(0); }
        }
        draw();
        return;
    }
    if (i == IT_REPORT) {
        if (dir == 0) port_android_report();
        return;
    }
#endif
    if (i == IT_BDEF) {                             /* the game's defaults */
        uint8_t d[9], c[9];
        mvc2_buttons_parse("012367450", d);
        mvc2_buttons_mine(c);
        if (dir == 0 && memcmp(c, d, 9)) mvc2_buttons_set_mine(d);
        draw();
        return;
    }
    if (i == IT_NSTART) {
        if (dir == 0 && !row_disabled(i)) {
            if (s_join_armed != IT_NSTART) s_join_armed = IT_NSTART;
            else { ini_str("netplay", "address", s_naddr_txt); net_restart(mvc2_net_session() ? 0 : s_nmode ? 2 : 1); }
        }
        draw();
        return;
    }
    if (is_text_row(i)) {                           /* typed: A opens the on-screen keyboard */
        if (dir == 0 && s_from_pad) { s_osk = 1; s_osk_r = 1; s_osk_c = 0; s_osk_shift = 0; }
        draw();
        return;
    }
    if (i == IT_HIRES && (!n || (dir == 0 && pack_offer(i)))) {     /* no pack, or an older one: Enter / A starts or stops the download */
        if (dir == 0) {
            if (tj_state(TJ_TEXTURES) == TJ_RUNNING) tj_stop(TJ_TEXTURES); else tj_start(TJ_TEXTURES);
            fprintf(stderr, "[TEXTURES] download %s from the F1 menu\n", tj_state(TJ_TEXTURES) == TJ_RUNNING ? "started" : "stopping");
        }
        draw();
        return;
    }
    if (i == IT_MODGET) {                           /* starts or stops the download; once it is in, twice restarts the game */
        if (dir == 0) {
            int st = tj_state(TJ_MOD);
            if (st == TJ_RUNNING) tj_stop(TJ_MOD);
            else if (st != TJ_DONE) tj_start(TJ_MOD);
            else if (mvc2_room_active() || mvc2_net_session()) { }
            else if (s_join_armed != i) s_join_armed = i;
            else net_restart(0);
        }
        draw();
        return;
    }
    if (i == IT_MUSIC || i == IT_SFX) {             /* a slider: it stops at the ends */
        int v = set_get(i) + dir;
        if (v >= 0 && v < n && dir) set_put(i, v);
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

/* ---- the mouse ------------------------------------------------------------------ */

static void mouse_move(int x, int y)
{
    POINT p = { x, y };
    int hov = -1, tab = -1, btn = -1, key = -1, k, r, c;
    if (!s_active) return;
    if (s_settings) {
        for (k = 0; k < NTABS; k++) if (PtInRect(&s_tab_r[k], p)) tab = k;
        for (k = 0; k < s_nhit; k++) if (PtInRect(&s_hit[k].r, p) && !row_disabled(s_hit[k].it)) hov = s_hit[k].it;
        for (k = 0; k < 2; k++) if (PtInRect(&s_btn_r[k], p)) btn = k;
        if (s_osk)
            for (r = 0; r < OSK_ROWS; r++)
                for (c = 0; c < OSK_COLS; c++)
                    if (PtInRect(&s_osk_rc[r][c], p)) key = r * OSK_COLS + (r == 4 ? osk_group(c) : c);
    } else
        for (k = 0; k < 2; k++) if (PtInRect(&s_quit_r[k], p)) btn = k;
    if (s_settings && (s_sel == IT_MUSIC || s_sel == IT_SFX) && (GetKeyState(VK_LBUTTON) & 0x8000)
        && PtInRect(vol_bar_r(s_sel), p) && music_from_x(s_sel, x) != vol_get(s_sel)) {   /* dragged along the bar */
        vol_set(s_sel, music_from_x(s_sel, x));
        draw();
    }
    if (hov != s_hover || tab != s_hover_tab || btn != s_hover_btn || key != s_hover_key) {
        s_hover = hov; s_hover_tab = tab; s_hover_btn = btn; s_hover_key = key;
        draw();
    }
}

static void mouse_click(int x, int y)
{
    POINT p = { x, y };
    int k, r, c;
    if (!s_active) return;
    if (!s_settings) {                              /* the quit prompt */
        if (PtInRect(&s_quit_r[0], p)) close_overlay();
        else if (PtInRect(&s_quit_r[1], p)) quit_game();
        return;
    }
    for (k = 0; k < NTABS; k++)
        if (PtInRect(&s_tab_r[k], p)) { if (k != s_tab) set_tab(k); return; }
    if (s_osk)
        for (r = 0; r < OSK_ROWS; r++)
            for (c = 0; c < OSK_COLS; c++)
                if (PtInRect(&s_osk_rc[r][c], p)) {
                    s_osk_r = r; s_osk_c = r == 4 ? osk_group(c) : c;
                    osk_press();
                    draw();
                    return;
                }
    for (k = 0; k < s_nhit; k++) {
        Hit *h = &s_hit[k];
        if (!PtInRect(&h->r, p)) continue;
        if (row_disabled(h->it)) return;
        if (h->it != s_sel) { select_row(h->it); if (is_text_row(h->it)) { draw(); return; } }
        else if (is_text_row(h->it)) {              /* clicked again: the on-screen keyboard, for a mouse alone */
            s_osk = !s_osk; s_osk_r = 1; s_osk_c = 0; s_osk_shift = 0;
            draw();
            return;
        }
        if ((h->it == IT_MUSIC || h->it == IT_SFX) && PtInRect(vol_bar_r(h->it), p)) { vol_set(h->it, music_from_x(h->it, x)); draw(); return; }
        if (PtInRect(&h->l, p)) settings_change(h->it, -1);
        else if (PtInRect(&h->rr, p)) settings_change(h->it, +1);
        else settings_change(h->it, enter_dir(h->it));
        return;
    }
    if (PtInRect(&s_btn_r[0], p)) { close_overlay(); return; }
    if (PtInRect(&s_btn_r[1], p)) { select_row(IT_QUIT); settings_change(IT_QUIT, 0); }
}

static int key_hook(unsigned w, long l, int down)
{
    int repeat = (l & (1L << 30)) != 0;

    if (down && !s_from_pad) mvc2_prompt_vk(w);     /* a key: the keyboard's prompts */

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
    if (s_active && s_settings && s_capture >= 0) {   /* CONTROLS: the key of the button for a move */
        int b;
        if (!down || repeat) return 1;
        if (w == VK_ESCAPE || w == VK_RETURN || w == VK_BACK) s_capture = -1;   /* Start, Back */
        else if ((b = key_button(w)) >= 0) { act_assign(s_capture - IT_ACT0, b); s_capture = -1; }
        else return 1;
        draw();
        return 1;
    }
    if (s_active && s_settings) {
        if (!down) return 1;
        if (s_osk) {                                /* the on-screen keyboard: arrows and Enter on its keys */
            if (w == VK_ESCAPE) { if (!repeat) s_osk = 0; }
            else if (w == VK_UP || w == VK_DOWN) osk_move(0, w == VK_UP ? -1 : 1);
            else if (w == VK_LEFT || w == VK_RIGHT) osk_move(w == VK_LEFT ? -1 : 1, 0);
            else if (w == VK_RETURN) osk_press();
            else { text_key(w, l); return 1; }
            draw();
            return 1;
        }
        if (w == VK_ESCAPE) { if (!repeat) close_overlay(); }
        else if (w == VK_TAB) { if (!repeat) set_tab(s_tab + ((GetKeyState(VK_SHIFT) & 0x8000) ? -1 : 1)); }
        else if (w == VK_PRIOR || w == VK_NEXT) { if (!repeat) set_tab(s_tab + (w == VK_PRIOR ? -1 : 1)); }
        else if (w == VK_UP || w == VK_DOWN) {
            int rows[SET_ITEMS], n = tab_rows(rows), k, pos = 0, tries = 0;
            for (k = 0; k < n; k++) if (rows[k] == s_sel) pos = k;
            do pos = (pos + (w == VK_UP ? n - 1 : 1)) % n;
            while (row_disabled(rows[pos]) && ++tries < n);   /* rows with nothing to change are skipped */
            select_row(rows[pos]);
            draw();
        } else if (is_text_row(s_sel) && w == VK_RETURN) {
            if (s_from_pad) settings_change(s_sel, 0);          /* A: the on-screen keyboard */
            else key_hook(VK_DOWN, 0, 1);                        /* Enter: on to the next line */
        } else if (is_text_row(s_sel) && w != VK_LEFT && w != VK_RIGHT) text_key(w, l);
        else if (w == VK_LEFT) settings_change(s_sel, -1);
        else if (w == VK_RIGHT) settings_change(s_sel, +1);
        else if ((w == VK_RETURN || w == VK_SPACE) && !repeat)
            settings_change(s_sel, enter_dir(s_sel));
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

static void pad_key(unsigned vk)
{
    s_from_pad = 1;
    key_hook(vk, 0, 1);
    s_from_pad = 0;
}

#ifdef __ANDROID__
/* Back from the Files app with the menu still open: the pictures put there, once a second. */
static void folder_tick(void)
{
    static DWORD at;
    if (!s_folder || GetTickCount() - at < 1000) return;
    at = GetTickCount();
    { int n = mvc2_border_count(); mvc2_border_rescan(); if (mvc2_border_count() != n) draw(); }
}
#endif

static void pad_overlay_poll(void)
{
    static WORD prev;
    static DWORD rep;
    XINPUT_STATE st;
    WORD b, press, dirs, fire = 0;
    DWORD now = GetTickCount();

    if (xbox_InputHostState(0, &st) != ERROR_SUCCESS) { prev = 0; s_pad_valid = 1; return; }
    b = st.Gamepad.wButtons;
#ifdef __ANDROID__
    if (port_touch_editing()) {                     /* the menu is hidden behind the controls' editor: B ends that */
        if (s_pad_valid && (b & XINPUT_GAMEPAD_B)) port_touch_edit_done();
        s_pad_valid = 0;
        return;
    }
#endif
    if (st.Gamepad.sThumbLX < -16000) b |= XINPUT_GAMEPAD_DPAD_LEFT;
    if (st.Gamepad.sThumbLX > 16000)  b |= XINPUT_GAMEPAD_DPAD_RIGHT;
    if (st.Gamepad.sThumbLY > 16000)  b |= XINPUT_GAMEPAD_DPAD_UP;
    if (st.Gamepad.sThumbLY < -16000) b |= XINPUT_GAMEPAD_DPAD_DOWN;
    if (!s_pad_valid) { prev = b; s_pad_valid = 1; return; }   /* what was held when it opened is not a press */
    {   /* CONTROLS: the button for a move (the triggers too); Start or Back cancels; 10 s without one, too */
        static int trig_prev;
        int trig = (st.Gamepad.bLeftTrigger > 128 ? 1 : 0) | (st.Gamepad.bRightTrigger > 128 ? 2 : 0), tp = trig & ~trig_prev;
        trig_prev = trig;
        if (s_active && s_settings && s_capture >= 0) {
            static const WORD bits[6] = { XINPUT_GAMEPAD_X, XINPUT_GAMEPAD_Y, XINPUT_GAMEPAD_A, XINPUT_GAMEPAD_B,
                                          XINPUT_GAMEPAD_RIGHT_SHOULDER, XINPUT_GAMEPAD_LEFT_SHOULDER };
            WORD pr = (WORD)(b & ~prev);
            int k, got = -1;
            prev = b;
            for (k = 0; k < 6; k++) if (pr & bits[k]) got = k;
            if (tp & 1) got = 6;
            if (tp & 2) got = 7;
            if (got >= 0) { act_assign(s_capture - IT_ACT0, got); s_capture = -1; draw(); }
            else if ((pr & (XINPUT_GAMEPAD_START | XINPUT_GAMEPAD_BACK)) || now - s_capture_t > 10000) { s_capture = -1; draw(); }
            return;
        }
    }
    press = (WORD)(b & ~prev);
    dirs = (WORD)(b & 0x000F);
    prev = b;
    if (press & 0x000F) { fire = (WORD)(press & 0x000F); rep = now + 350; }
    else if (dirs && now >= rep) { fire = dirs; rep = now + 110; }   /* held: repeat */
    if (s_active && s_settings && s_osk) {          /* the on-screen keyboard */
        if (fire & XINPUT_GAMEPAD_DPAD_UP) osk_move(0, -1);
        else if (fire & XINPUT_GAMEPAD_DPAD_DOWN) osk_move(0, 1);
        else if (fire & XINPUT_GAMEPAD_DPAD_LEFT) osk_move(-1, 0);
        else if (fire & XINPUT_GAMEPAD_DPAD_RIGHT) osk_move(1, 0);
        if (press & XINPUT_GAMEPAD_A) osk_press();
        if (press & XINPUT_GAMEPAD_B) text_backspace();
        if (press & XINPUT_GAMEPAD_X) text_insert(' ');
        if (press & XINPUT_GAMEPAD_Y) s_osk_shift = !s_osk_shift;
        if (press & (XINPUT_GAMEPAD_START | XINPUT_GAMEPAD_BACK)) s_osk = 0;
        if (fire || press) draw();
        return;
    }
    if (press & XINPUT_GAMEPAD_A) pad_key(VK_RETURN);
    if (press & (XINPUT_GAMEPAD_B | XINPUT_GAMEPAD_START)) pad_key(VK_ESCAPE);
    if (s_active && s_settings && (press & XINPUT_GAMEPAD_LEFT_SHOULDER)) pad_key(VK_PRIOR);
    if (s_active && s_settings && (press & XINPUT_GAMEPAD_RIGHT_SHOULDER)) pad_key(VK_NEXT);
    if (s_active) {
        if (fire & XINPUT_GAMEPAD_DPAD_UP) pad_key(VK_UP);
        else if (fire & XINPUT_GAMEPAD_DPAD_DOWN) pad_key(VK_DOWN);
        else if (fire & XINPUT_GAMEPAD_DPAD_LEFT) pad_key(VK_LEFT);
        else if (fire & XINPUT_GAMEPAD_DPAD_RIGHT) pad_key(VK_RIGHT);
    }
}

/* The downloads: the renderer reads the texture pack again once it is in, a mod is chosen for the next start; the open menu
 * shows how far they are. */
static void tex_job_watch(void)
{
    static int last[TJ_PACKS];                      /* TJ_IDLE */
    static DWORD drawn;
    int p, runs = 0;
    for (p = 0; p < TJ_PACKS; p++) {
        int st = tj_state(p);
        runs |= st == TJ_RUNNING;
        if (st != last[p]) {
            char line[220];
            tj_text(p, line, sizeof line);
            fprintf(stderr, "[%s] %s\n", p == TJ_MOD ? "MOD" : "TEXTURES", line);
            if (st == TJ_DONE) { if (p == TJ_MOD) mvc2_mods_use(MP_FOLDER); else mvc2_pack_rescan(); }
            last[p] = st;
            if (s_active && s_settings) draw();
        }
    }
    if (runs && s_active && s_settings && GetTickCount() - drawn >= 250) {
        drawn = GetTickCount();
        draw();
    }
}

/* Netplay's waiting card: a direct session waits for the other player before the game's first frame, so there is
 * nothing on screen but this (main.c opens the game's window early for it). The whole window is covered. */
#define WAIT_BASE_W 640
#define WAIT_CONTENT_W 470
#define WAIT_BASE_H 300
static int s_wait_on;

static void draw_wait(int mode, const char *status)
{
    Canvas c;
    UiFonts f;
    RECT dr, band, t;
    int dw, dh, dx, dy;
    float s;

    if (!canvas_begin(&c))
        return;
    s = fit_scale(&c, WAIT_BASE_W, WAIT_BASE_H) * 0.8f;
    if (s * WAIT_BASE_W < 300) s = fit_scale(&c, WAIT_BASE_W, WAIT_BASE_H);
    ui_fonts_make(&f, s);
    dw = ui_px(&f, WAIT_BASE_W); dh = ui_px(&f, WAIT_BASE_H);
    dx = (c.cw - dw) / 2; dy = (c.ch - dh) / 2;
    SetRect(&dr, dx, dy, dx + dw, dy + dh);
    IntersectClipRect(c.mdc, dr.left, dr.top, dr.right, dr.bottom);
    ui_background(c.mdc, &dr);
    SetRect(&band, dx + ui_px(&f, 26), dy + ui_px(&f, 12), dx + ui_px(&f, WAIT_CONTENT_W) - ui_px(&f, 18), dy + ui_px(&f, 86));
    ui_header(c.mdc, &f, &band, "DIRECT PLAY", mode == 1 ? "HOSTING" : "JOINING", NULL, 0, 0, -1, NULL);
    SetRect(&t, dx + ui_px(&f, 28), dy + ui_px(&f, 96), dx + ui_px(&f, WAIT_CONTENT_W) - ui_px(&f, 20), dy + ui_px(&f, 156));
    ui_text(c.mdc, f.body, UI_YELLOW, &t, status, DT_LEFT | DT_WORDBREAK | DT_NOPREFIX);
    SetRect(&t, dx + ui_px(&f, 28), dy + ui_px(&f, 160), dx + ui_px(&f, WAIT_CONTENT_W) - ui_px(&f, 20), dy + dh - ui_px(&f, 20));
    ui_note_box(c.mdc, &f, &t, mode == 1
        ? "The match starts when the other player joins this PC's address. To stop waiting: F1, then End the session "
          "on the DIRECT tab."
        : "The match starts when the host answers. To stop trying: F1, then End the session on the DIRECT tab.");
    art_column(&c, &f, dx + ui_px(&f, WAIT_CONTENT_W - 14), dy, dx + dw, dy + dh, 0);
    {
        HPEN pen = CreatePen(PS_SOLID, ui_px(&f, 4), UI_WHITE);
        HGDIOBJ op = SelectObject(c.mdc, pen), ob = SelectObject(c.mdc, GetStockObject(NULL_BRUSH));
        Rectangle(c.mdc, dr.left + 1, dr.top + 1, dr.right - 1, dr.bottom - 1);
        SelectObject(c.mdc, op); SelectObject(c.mdc, ob);
        DeleteObject(pen);
    }
    SelectClipRgn(c.mdc, NULL);
    ui_fonts_free(&f);
    canvas_end(&c, 0, 0, c.cw, c.ch);               /* all of it opaque: the game has drawn nothing yet */
}

/* A pause in a session (mvc2_netplay.c, pause_rule). The menu is the player's who paused, so a banner along the foot of
 * the picture says who and counts the seconds until play goes on by itself; then 3, 2, 1, large, in the middle over
 * the menu. Its own window, so F1 can open over it. */
static HWND s_pzw;
static void pause_draw(int x, int y, int w, int h, int phase, int by, int secs, int mine)
{
    HDC sdc = GetDC(NULL), dc = CreateCompatibleDC(sdc);
    BITMAPINFO bi;
    void *bits = NULL;
    HBITMAP bm;
    HGDIOBJ ob;
    UiFonts f, big;
    RECT r;
    char t[80], who[40];
    uint32_t *px;
    int i, hot = phase == 2 || secs <= 5;
    extern int mvc2_room_player_name(int side, char *out, size_t n);
    memset(&bi, 0, sizeof bi);
    bi.bmiHeader.biSize = sizeof bi.bmiHeader; bi.bmiHeader.biWidth = w; bi.bmiHeader.biHeight = -h;
    bi.bmiHeader.biPlanes = 1; bi.bmiHeader.biBitCount = 32; bi.bmiHeader.biCompression = BI_RGB;
    bm = CreateDIBSection(dc, &bi, DIB_RGB_COLORS, &bits, NULL, 0);
    if (!bm || !bits) { if (bm) DeleteObject(bm); DeleteDC(dc); ReleaseDC(NULL, sdc); return; }
    ob = SelectObject(dc, bm);
    px = (uint32_t *)bits;
    if (!mvc2_room_player_name(by, who, sizeof who)) snprintf(who, sizeof who, "Player %d", by + 1);
    ui_fonts_make(&f, phase == 1 ? (float)h / 52.0f : (float)h / 290.0f);
    ui_fonts_make(&big, phase == 1 ? (float)h / 62.0f : (float)h / 130.0f);
    SetRect(&r, 0, 0, w, h);
    ui_background(dc, &r);
    { int pw = phase == 1 ? h / 26 : h / 60;
      HPEN pen = CreatePen(PS_INSIDEFRAME, pw > 2 ? pw : 2, phase == 2 ? UI_RED_HOT : UI_YELLOW);
      HGDIOBJ op = SelectObject(dc, pen), on = SelectObject(dc, GetStockObject(NULL_BRUSH));
      Rectangle(dc, 0, 0, w, h); SelectObject(dc, op); SelectObject(dc, on); DeleteObject(pen); }
    if (phase == 2) {
        SetRect(&r, 0, h * 4 / 100, w, h * 22 / 100);
        ui_comic_text(dc, f.title, UI_YELLOW, &r, "GET READY", DT_CENTER, ui_px(&f, 3));
        SetRect(&r, w / 20, h * 22 / 100, w - w / 20, h * 32 / 100);
        ui_text(dc, f.head, UI_WHITE, &r, "Play goes on in", DT_CENTER | DT_VCENTER | DT_SINGLELINE);
        SetRect(&r, 0, h * 34 / 100, w, h * 92 / 100);
        snprintf(t, sizeof t, "%d", secs);
        ui_comic_text(dc, big.title, UI_RED_HOT, &r, t, DT_CENTER, ui_px(&big, 3));
    } else {
        SetRect(&r, h / 3, 0, w * 27 / 100, h);
        ui_comic_text(dc, big.title, UI_YELLOW, &r, "PAUSED", DT_LEFT, ui_px(&f, 3));
        SetRect(&r, w * 30 / 100, h * 8 / 100, w * 84 / 100, h * 52 / 100);
        snprintf(t, sizeof t, "by %s", mine ? "you" : who);
        ui_text(dc, f.head, UI_WHITE, &r, t, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX | DT_END_ELLIPSIS);
        SetRect(&r, w * 30 / 100, h * 50 / 100, w * 84 / 100, h * 94 / 100);
        if (mine) ui_prompt_text(dc, &f, f.key, UI_TEXT, &r, mvc2_prompt_style() == PR_KEYS ? "Continue or your Start key to resume"
                                 : "Continue or {START} to resume", DT_LEFT | DT_VCENTER, mvc2_prompt_style());
        else ui_text(dc, f.key, UI_TEXT, &r, "Play resumes at 0", DT_LEFT | DT_VCENTER | DT_SINGLELINE);
        SetRect(&r, w * 84 / 100, 0, w - h / 6, h);
        snprintf(t, sizeof t, secs >= 60 ? "%d:%02d" : "%d", secs >= 60 ? secs / 60 : secs, secs % 60);
        ui_comic_text(dc, big.title, hot ? UI_RED_HOT : UI_WHITE, &r, t, DT_CENTER, ui_px(&big, 3));
    }
    ui_fonts_free(&f); ui_fonts_free(&big);
    GdiFlush();
    for (i = 0; i < w * h; i++) px[i] |= 0xFF000000u;
    {
        POINT pt = { x, y }, src = { 0, 0 };
        SIZE sz = { w, h };
        BLENDFUNCTION bf = { AC_SRC_OVER, 0, 255, AC_SRC_ALPHA };
        UpdateLayeredWindow(s_pzw, sdc, &pt, &sz, dc, &src, 0, &bf, ULW_ALPHA);
    }
    SelectObject(dc, ob); DeleteObject(bm); DeleteDC(dc); ReleaseDC(NULL, sdc);
}
static void pause_tick(void)
{
    extern int mvc2_net_pause(int *by, int *secs);
    extern int mvc2_net_pause_mine(int by);
    static char last[80];
    char key[80];
    HWND game = xbox_fb_window();
    int by = 0, secs = 0, phase = mvc2_net_pause(&by, &secs), gw, gh, x, y, w, h;
    RECT cr;
    POINT o = { 0, 0 };
    if (!phase || !game || IsIconic(game)) {
        if (last[0]) { last[0] = 0; if (s_pzw) ShowWindow(s_pzw, SW_HIDE); }
        return;
    }
    GetClientRect(game, &cr);
    game_origin(game, &o);
    gh = cr.bottom; gw = gh * 4 / 3 > cr.right ? cr.right : gh * 4 / 3;       /* the 4:3 picture */
    if (gw < 100) return;
    w = phase == 1 ? gw : gw * 38 / 100; h = phase == 1 ? gh * 11 / 100 : gh * 50 / 100;
    x = o.x + (cr.right - w) / 2; y = o.y + (phase == 1 ? gh - h : gh * 25 / 100);
    snprintf(key, sizeof key, "%d|%d|%d|%d|%d|%d|%d|%d", phase, by, secs, x, y, w, h, mvc2_prompt_style());
    if (!strcmp(key, last)) return;
    if (!s_pzw) {
        WNDCLASSA wc;
        memset(&wc, 0, sizeof wc);
        wc.lpfnWndProc = DefWindowProcA; wc.hInstance = GetModuleHandleA(NULL); wc.lpszClassName = "Mvc2Pause";
        RegisterClassA(&wc);
        s_pzw = CreateWindowExA(WS_EX_LAYERED | WS_EX_TRANSPARENT | WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW, "Mvc2Pause", "", WS_POPUP,
                                x, y, w, h, game, NULL, wc.hInstance, NULL);
        if (!s_pzw) return;
    }
    pause_draw(x, y, w, h, phase, by, secs, mvc2_net_pause_mine(by));
    if (!last[0]) ShowWindow(s_pzw, SW_SHOWNOACTIVATE);
    snprintf(last, sizeof last, "%s", key);
}

/* The waiting card on while a direct session waits (not in a room: the room's window shows its own state), off once
 * the match runs. The F1 menu and the quit prompt draw over it in the same window. */
static void wait_tick(void)
{
    extern int mvc2_net_waiting(void);
    extern void mvc2_net_status(char *out, size_t n);
    static char last[200];
    static DWORD t;
    int mode = mvc2_room_active() ? 0 : mvc2_net_waiting();
    HWND game = xbox_fb_window();
    char st[128], key[200];
    RECT cr;
    POINT o = { 0, 0 };

    if (!mode || !game || IsIconic(game)) {
        if (s_wait_on) {
            s_wait_on = 0;
            last[0] = 0;
            if (s_win && !s_active) ShowWindow(s_win, SW_HIDE);
        }
        return;
    }
    if (GetTickCount() - t < 200) return;
    t = GetTickCount();
    if (!overlay_window()) return;
    mvc2_net_status(st, sizeof st);
    if (st[0] >= 'a' && st[0] <= 'z') st[0] = (char)(st[0] - 'a' + 'A');
    GetClientRect(game, &cr);
    game_origin(game, &o);
    snprintf(key, sizeof key, "%d|%s|%ld|%ld|%ld|%ld", mode, st, o.x, o.y, cr.right, cr.bottom);
    if (!s_wait_on || strcmp(key, last) || !IsWindowVisible(s_win)) {
        snprintf(last, sizeof last, "%s", key);
        s_wait_on = 1;
        draw_wait(mode, st);
        ShowWindow(s_win, SW_SHOWNOACTIVATE);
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
    mvc2_prompt_poll();                             /* the pad in use, for the prompts (mvc2_prompt.c) */
    if (s_active) {
        HWND game = xbox_fb_window();
        RECT cr;
        POINT o = { 0, 0 };
        static int drawn_style = -1;
        pad_overlay_poll();
#ifdef __ANDROID__
        folder_tick();
#endif
        if (s_active && mvc2_prompt_style() * 8 + mvc2_prompt_pad_style() != drawn_style) {   /* another device: redraw */
            drawn_style = mvc2_prompt_style() * 8 + mvc2_prompt_pad_style();
            draw();
        }
        if (!s_active || !game || IsIconic(game))
            return;
        if (s_win && !IsWindowVisible(s_win)) {     /* hidden behind our back: show it again, on top */
            ShowWindow(s_win, SW_SHOWNOACTIVATE);
            SetWindowPos(s_win, HWND_TOP, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
            s_cw = 0;
        }
        GetClientRect(game, &cr);
        game_origin(game, &o);
        if (s_settings) {                           /* the search's progress; a server found goes into the address */
            static int last_n = -1;
            int st = mvc2_find_state(), n = mvc2_find_count();
            if (st != s_find_seen || n != last_n) {
                if (s_find_seen == 1 && st == 2 && n && (s_search_user || !s_addr_txt[0] || !_stricmp(s_addr_txt, "public")))
                    found_fill(0);                      /* "public": the public server, by its name once it answers */
                if (st == 2) s_search_user = 0;
                s_find_seen = st; last_n = n;
                draw();
                return;
            }
        }
        if (s_settings && (s_tab == TAB_ROOM || s_tab == TAB_DIRECT)) {   /* the firewall's check or question ended */
            static int fw_seen = -1;
            int fw = mvc2_fw_state() * 2 + mvc2_fw_busy();
            if (fw != fw_seen) { fw_seen = fw; fix_sel(); draw(); return; }
        }
        if (s_settings && mvc2_net_session()) {    /* the session's ping, state and delay */
            static DWORD drawn;
            if (GetTickCount() - drawn >= 500) { drawn = GetTickCount(); draw(); return; }
        }
        if (cr.right != s_cw || cr.bottom != s_ch || o.x != s_ox || o.y != s_oy)
            draw();
        return;
    }
    wait_tick();
    pause_tick();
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
int mvc2_overlay_shown(void) { return s_active; }          /* also online, where the game goes on behind it */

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
             mvc2_pack_main() ? "" : " (no pack installed)", mode && *mode ? mode : "no");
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
    if (s_scale > RES_N) s_scale = RES_N;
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
    s_auto = cfg_get("online_auto", 1) != 0;
    video_send();
    xbox_input_back_start = 1;
    s_prev_fullscreen_changed = xbox_fb_fullscreen_changed;
    xbox_fb_fullscreen_changed = fullscreen_changed;
    xbox_fb_key_hook = key_hook;
    xbox_fb_tick_hook = tick;
}

/* The first [VIDEO] line, written by mvc2_diag.c once the game is up; through log_video so later lines are only
 * written when something differs from it. */
void mvc2_overlay_log_video(const char *why) { log_video(why); }
