/* config.exe -- the player's settings program, installed next to the game. Everything is kept in
 * data\settings.ini beside the game (the install is portable) and read when the game starts.
 *
 * Drawn in the look of the game's manual and Prima's strategy guide (src/mvc2_ui.c, shared with the F1 menu): one
 * owner-drawn window, after Halo 2 Recomp's settings program.
 *
 * Video tab: the same options as the game's F1 menu, plus the window size; saved in [display].
 * Controls tab: a keyboard remapper. Each Xbox control has a key and an alternate key, saved in [keys]
 * (see src/mvc2_keymap.h).
 * Add-ons tab: the hi-res texture pack's on/off switch ([display] hires_textures, the F1 menu's Hi-res textures),
 * greyed out when the pack is not installed; then a button downloads and installs it (texture_job.c, which runs
 * mvc2_texture_download.exe --install beside this program). Under it the mod used ([game] mod, the F1 menu's Mod) and the same
 * button for the Spanish mod.
 * Extras tab: Unlock everything ([game] unlock_all) and Fight rules ([game] arcade_rules: 0 Xbox, 1 arcade, 2 US Dreamcast), which the game applies when it starts
 * (src/mvc2_unlocks.c, src/mvc2_rules.c), and
 * Strong rumble ([input] rumble_strong, default on, src/mvc2_vibrate.c).
 * Netplay tab: the host's address, the UDP port and the input delay ([netplay] address, port, delay: auto or frames), and buttons that
 * start the game as host or joined (mvc2_recomp.exe --host <port> / --join <address>:<port>, src/mvc2_netplay.c). The
 * game's F1 menu can restart into a session with the same settings.
 * Room tab: a lobby room's address and the name to show there ([lobby] server, name), and a button that starts the
 * game in the room (mvc2_recomp.exe --lobby <address>, src/mvc2_room.c; the server is lobby/mvc2_lobby.c).
 * Report a problem: opens the logs folder (the game's own logs, data\logs) with the newest
 * selected, and a new GitHub issue filled in with the game version and the PC.
 *
 * Mouse: click the arrows to change a setting, a key box to set a key (right-click clears it). Keyboard: Up/Down choose,
 * Left/Right change, Enter sets a key, Delete clears one, Tab changes page, Ctrl+S saves, Esc closes. */
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <windowsx.h>
#include <shellapi.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>
#include "mvc2_keymap.h"
#include "mvc2_ui.h"
#include "texture_job.h"
#include "mod_payload.h"
#include "mvc2_datadir.h"

#define TITLE "Marvel vs. Capcom 2 - Settings"
#define STRIP "MARVEL VS. CAPCOM 2   RECOMP"

/* ---- keyboard actions (shared with the game through mvc2_keymap.h) ------------------------------ */
static const char *const IDS[MVC2_KEYMAP_COUNT] = {
#define X(id, label, k0, k1) #id,
    MVC2_KEYMAP(X)
#undef X
};
static const char *const LABELS[MVC2_KEYMAP_COUNT] = {
#define X(id, label, k0, k1) label,
    MVC2_KEYMAP(X)
#undef X
};
static const int DEFAULTS[MVC2_KEYMAP_COUNT][2] = {
#define X(id, label, k0, k1) { k0, k1 },
    MVC2_KEYMAP(X)
#undef X
};
/* The controls page's two columns, in the keymap's order numbers, and what each button does in a fight with the
 * game's default Button Config (the manual, page 5). */
static const int COL_ROWS[2][12] = {
    { 0, 1, 2, 3, 4, 5, 10, 11, 8, 9, 12, 13 },          /* D-pad, Start, Back, X Y A B, White, Black */
    { 14, 15, 6, 7, 16, 17, 18, 19, 20, 21, 22, 23 },    /* triggers, stick clicks, the sticks */
};
static const char *const COL_HEAD[2] = { "D-PAD & BUTTONS", "TRIGGERS & STICKS" };
static const char *meaning(int i)
{
    switch (i) {
    case 10: return "Light punch";
    case 11: return "Heavy punch";
    case 8: return "Light kick";
    case 9: return "Heavy kick";
    case 12: return "LP + HP";
    case 13: return "LK + HK";
    case 14: return "Partner A";
    case 15: return "Partner B";
    case 4: return "Pause";
    }
    return NULL;
}

/* ---- video options (the same as the game's F1 menu, and the window size) ------------------------ */
typedef struct {
    const char *label;       /* the line's name */
    const char *key;         /* settings.ini [display] key */
    int count;               /* number of choices */
    const char *const *text; /* their names */
    const int *value;        /* the number stored for each choice */
    int def;                 /* the choice shown when the key is missing, and by Reset */
} VideoOpt;

static const char *const T_RES[] = { "Original", "Medium", "High" };
static const int V_RES[] = { 1, 2, 3 };
static const char *const T_OFFON[] = { "Off", "On" };
static const int V_OFFON[] = { 0, 1 };
static const char *const T_STRETCH[] = { "Off (4:3)", "On (fills window)" };
static const char *const T_SPRITE[] = { "Off", "xBR", "OmniScale", "ScaleFX" };
static const int V_SPRITE[] = { 0, 1, 2, 3 };
static const char *const T_LEVEL[] = { "Off", "Low", "High" };
static const int V_LEVEL[] = { 0, 1, 2 };
static const char *const T_WIN[] = { "1x  640x480", "2x  1280x960", "3x  1920x1440", "4x  2560x1920" };
static const int V_WIN[] = { 1, 2, 3, 4 };

#define NVIDEO 9
enum { V_RENDER, V_UPSCALE, V_SPRITE_FILTER, V_SMOOTH, V_SHARPEN, V_FULLSCREEN, V_WINDOW, V_STRETCH, V_VSYNC };
static const VideoOpt VIDEO[NVIDEO] = {
    { "Render scale",   "resolution_scale", 3, T_RES,     V_RES,    0 },
    { "Upscaling",      "upscaling",        2, T_OFFON,   V_OFFON,  0 },
    { "Sprite filter",  "sprite_filter",    4, T_SPRITE,  V_SPRITE, 0 },
    { "Smoothing",      "sprite_smoothing", 3, T_LEVEL,   V_LEVEL,  0 },
    { "Sharpen",        "sprite_sharpen",   3, T_LEVEL,   V_LEVEL,  0 },
    { "Fullscreen",     "fullscreen",       2, T_OFFON,   V_OFFON,  1 },
    { "Window size",    "window_scale",     4, T_WIN,     V_WIN,    1 },
    { "Stretch image",  "stretch",          2, T_STRETCH, V_OFFON,  0 },
    { "VSync",          "vsync",            2, T_OFFON,   V_OFFON,  1 },
};

enum { PAGE_VIDEO, PAGE_CONTROLS, PAGE_TEXTURES, PAGE_EXTRAS, PAGE_NETPLAY, PAGE_ROOM, PAGE_COUNT };
static const char *const TABS[PAGE_COUNT] = { "VIDEO", "CONTROLS", "ADD-ONS", "EXTRAS", "NETPLAY", "ROOM" };
enum { B_RESET, B_REPORT, B_SAVE, B_CLOSE, B_COUNT };
static const char *const B_TXT[B_COUNT] = { "RESET DEFAULTS", "REPORT A PROBLEM", "SAVE", "CLOSE" };
static const int B_W[B_COUNT] = { 176, 204, 120, 120 };
#define BASE_W 1140
#define CONTENT_W 900                         /* the settings; the art column is to its right */
#define BASE_H 652

static int s_tex_on = 1, s_tex_installed;
static struct { char dir[64], name[64]; } s_mod[32];   /* the folders in "mods" beside this program, as src/mvc2_mods.c lists them */
static int s_nmod, s_msel, s_mod_new;                  /* chosen: 0 none, else a mod's number from 1; changed here */
static int s_unlock_on, s_rules_on;
static int s_rumble_on = 1;
static char s_net_addr[64], s_net_port[8] = "7000";
static int s_net_delay;                  /* 0 auto (from the ping), else frames + 1 */
static RECT s_net_r[3];                       /* Netplay page: Host, Join; Room page: Join the room */
static char s_room_addr[128], s_room_name[24];
static int s_hover_net = -1;
static int s_key[MVC2_KEYMAP_COUNT][2];
static int s_vsel[NVIDEO];                    /* chosen index of each video option */
static int s_dirty;
static int s_page = PAGE_VIDEO;
static HWND s_main;
static float s_scale = 1.0f;
static char s_status[320];
static HICON s_badge;                         /* the VS icon, large, for the art column */

static void key_name(int vk, char *out, size_t n)
{
    LONG sc;
    if (!vk) { snprintf(out, n, "(none)"); return; }
    switch (vk) {
    case VK_SHIFT:   snprintf(out, n, "Shift"); return;
    case VK_CONTROL: snprintf(out, n, "Ctrl"); return;
    case VK_BACK:    snprintf(out, n, "Backspace"); return;
    case VK_RETURN:  snprintf(out, n, "Enter"); return;
    case VK_SPACE:   snprintf(out, n, "Space"); return;
    }
    sc = (LONG)MapVirtualKeyA((UINT)vk, MAPVK_VK_TO_VSC) << 16;
    switch (vk) {                                    /* the extended keys */
    case VK_LEFT: case VK_RIGHT: case VK_UP: case VK_DOWN: case VK_PRIOR: case VK_NEXT:
    case VK_END: case VK_HOME: case VK_INSERT: case VK_DELETE: case VK_DIVIDE: case VK_NUMLOCK:
        sc |= 1L << 24;
    }
    if (!GetKeyNameTextA(sc, out, (int)n) || !out[0])
        snprintf(out, n, "Key %d", vk);
}

/* Is there a texture in this folder or below it (three levels)? */
static int has_textures(const char *dir, int depth)
{
    WIN32_FIND_DATAA fd;
    char pat[MAX_PATH + 8];
    HANDLE h;
    int found = 0;
    snprintf(pat, sizeof pat, "%s\\*", dir);
    h = FindFirstFileA(pat, &fd);
    if (h == INVALID_HANDLE_VALUE) return 0;
    do {
        size_t n = strlen(fd.cFileName);
        if (fd.cFileName[0] == '.') continue;
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
            char sub[MAX_PATH];
            snprintf(sub, sizeof sub, "%s\\%s", dir, fd.cFileName);
            if (depth < 3 && has_textures(sub, depth + 1)) found = 1;
        } else if (n > 20 && (!_stricmp(fd.cFileName + n - 4, ".dds") || !_stricmp(fd.cFileName + n - 4, ".png")))
            found = 1;
    } while (!found && FindNextFileA(h, &fd));
    FindClose(h);
    return found;
}

/* The game's data folder, as the game finds it (src/mvc2_datadir.h): "data" beside this program, or RecompLauncher's
 * recompdata there. */
static void data_dir(char *out, size_t n, int create_dir)
{
    (void)create_dir;
    datadir_find(out, n);
}

/* The pack the installer put next to this program, or one in the data folder (where the game also looks) */
static int pack_installed(void)
{
    char d[MAX_PATH], *sl;
    if (GetModuleFileNameA(NULL, d, sizeof d - 16) && (sl = strrchr(d, '\\'))) {
        strcpy(sl, "\\texture_pack");
        if (has_textures(d, 0)) return 1;
    }
    data_dir(d, sizeof d - 16, 0);
    strcat(d, "\\texture_pack");
    return has_textures(d, 0);
}

static void ini_path(char *out, size_t n, int create_dir)
{
    char dir[MAX_PATH];
    data_dir(dir, sizeof dir, create_dir);
    snprintf(out, n, "%s\\settings.ini", dir);
}

/* ---- load and save --------------------------------------------------------------------------- */
static void load_keys(void)
{
    char path[MAX_PATH], key[48];
    int i;
    ini_path(path, sizeof path, 0);
    for (i = 0; i < MVC2_KEYMAP_COUNT; i++) {
        int k0, k1;
        snprintf(key, sizeof key, "%s", IDS[i]);
        k0 = (int)GetPrivateProfileIntA("keys", key, -1, path);
        snprintf(key, sizeof key, "%s_alt", IDS[i]);
        k1 = (int)GetPrivateProfileIntA("keys", key, -1, path);
        s_key[i][0] = (k0 >= 0 && k0 < 256) ? k0 : DEFAULTS[i][0];
        s_key[i][1] = (k1 >= 0 && k1 < 256) ? k1 : DEFAULTS[i][1];
    }
}

static void load_video(void)
{
    char path[MAX_PATH];
    int i, j;
    ini_path(path, sizeof path, 0);
    for (i = 0; i < NVIDEO; i++) {
        int v = (int)GetPrivateProfileIntA("display", VIDEO[i].key, -1000, path);
        int pick = VIDEO[i].def;
        if (v != -1000) {                              /* the choice with the nearest stored number */
            int best = 1 << 30;
            for (j = 0; j < VIDEO[i].count; j++) {
                int d = abs(VIDEO[i].value[j] - v);
                if (d < best) { best = d; pick = j; }
            }
        }
        s_vsel[i] = pick;
    }
}

static void load_textures(void)
{
    char path[MAX_PATH];
    ini_path(path, sizeof path, 0);
    s_tex_on = GetPrivateProfileIntA("display", "hires_textures", 1, path) != 0;
    s_tex_installed = pack_installed();
}

/* The name a mod.ini in this folder or below it gives (src/mvc2_mods.c, see_ini). */
static int mod_name(const char *dir, int depth, char *out, size_t n)
{
    WIN32_FIND_DATAA fd;
    char p[MAX_PATH];
    HANDLE h;
    int found = 0;
    if (snprintf(p, sizeof p, "%s\\mod.ini", dir) < (int)sizeof p && GetFileAttributesA(p) != INVALID_FILE_ATTRIBUTES) {
        char v[64];
        GetPrivateProfileStringA("mod", "name", "", v, sizeof v, p);
        if (v[0]) snprintf(out, n, "%s", v);
        return 1;
    }
    if (depth <= 1 || snprintf(p, sizeof p, "%s\\*", dir) >= (int)sizeof p || (h = FindFirstFileA(p, &fd)) == INVALID_HANDLE_VALUE) return 0;
    do {
        if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) || fd.cFileName[0] == '.') continue;
        if (snprintf(p, sizeof p, "%s\\%s", dir, fd.cFileName) < (int)sizeof p) found = mod_name(p, depth - 1, out, n);
    } while (!found && FindNextFileA(h, &fd));
    FindClose(h);
    return found;
}
static int by_dir(const void *a, const void *b) { return _stricmp((const char *)a, (const char *)b); }
static void load_mods(void)
{
    WIN32_FIND_DATAA fd;
    char d[MAX_PATH], p[MAX_PATH], v[64], *sl;
    HANDLE h;
    int i;
    s_nmod = s_msel = s_mod_new = 0;
    if (!GetModuleFileNameA(NULL, d, sizeof d - 16) || !(sl = strrchr(d, '\\'))) return;
    strcpy(sl, "\\mods");
    snprintf(p, sizeof p, "%s\\*", d);
    if ((h = FindFirstFileA(p, &fd)) != INVALID_HANDLE_VALUE) {
        do {
            if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) || fd.cFileName[0] == '.' || s_nmod >= 32 || strlen(fd.cFileName) >= sizeof s_mod[0].dir) continue;
            strcpy(s_mod[s_nmod].dir, fd.cFileName); strcpy(s_mod[s_nmod].name, fd.cFileName);
            if (snprintf(p, sizeof p, "%s\\%s", d, fd.cFileName) < (int)sizeof p) mod_name(p, 5, s_mod[s_nmod].name, sizeof s_mod[0].name);
            s_nmod++;
        } while (FindNextFileA(h, &fd));
        FindClose(h);
        qsort(s_mod, (size_t)s_nmod, sizeof s_mod[0], by_dir);
    }
    ini_path(p, sizeof p, 0);
    GetPrivateProfileStringA("game", "mod", "*", v, sizeof v, p);
    for (i = 0; i < s_nmod; i++) if (!_stricmp(s_mod[i].dir, v)) s_msel = i + 1;
    if (!s_msel && v[0]) s_msel = s_nmod > 0;          /* never chosen, or one taken away since: the game uses the first */
}
static int save_mods(void)
{
    char path[MAX_PATH];
    if (!s_mod_new) return 1;                          /* left as the game's own menu set it */
    s_mod_new = 0;
    ini_path(path, sizeof path, 1);
    return WritePrivateProfileStringA("game", "mod", s_msel ? s_mod[s_msel - 1].dir : "", path);
}

static void load_extras(void)
{
    char path[MAX_PATH];
    ini_path(path, sizeof path, 0);
    s_unlock_on = GetPrivateProfileIntA("game", "unlock_all", 0, path) != 0;
    s_rules_on = GetPrivateProfileIntA("game", "arcade_rules", 2, path);
    if (s_rules_on < 0 || s_rules_on > 2) s_rules_on = 2;
    s_rumble_on = GetPrivateProfileIntA("input", "rumble_strong", 1, path) != 0;
}

static int save_extras(void)
{
    char path[MAX_PATH];
    ini_path(path, sizeof path, 1);
    return WritePrivateProfileStringA("game", "unlock_all", s_unlock_on ? "1" : "0", path)
        && WritePrivateProfileStringA("game", "arcade_rules", s_rules_on == 2 ? "2" : s_rules_on ? "1" : "0", path)
        && WritePrivateProfileStringA("input", "rumble_strong", s_rumble_on ? "1" : "0", path);
}

static void load_netplay(void)
{
    char path[MAX_PATH];
    int port;
    ini_path(path, sizeof path, 0);
    GetPrivateProfileStringA("netplay", "address", "", s_net_addr, sizeof s_net_addr, path);
    port = (int)GetPrivateProfileIntA("netplay", "port", 7000, path);
    snprintf(s_net_port, sizeof s_net_port, "%d", port > 0 && port < 65536 ? port : 7000);
    {   /* [netplay] delay: auto (the default) or 0-8 frames */
        char d[16];
        GetPrivateProfileStringA("netplay", "delay", "auto", d, sizeof d, path);
        s_net_delay = d[0] >= '0' && d[0] <= '9' && atoi(d) <= 8 ? atoi(d) + 1 : 0;
    }
}

static void load_room(void)
{
    char path[MAX_PATH];
    ini_path(path, sizeof path, 0);
    GetPrivateProfileStringA("lobby", "server", "", s_room_addr, sizeof s_room_addr, path);
    GetPrivateProfileStringA("lobby", "name", "", s_room_name, sizeof s_room_name, path);
}

static int save_room(void)
{
    char path[MAX_PATH];
    ini_path(path, sizeof path, 1);
    return WritePrivateProfileStringA("lobby", "server", s_room_addr, path)
        && WritePrivateProfileStringA("lobby", "name", s_room_name, path);
}

static int net_port(void) { int p = atoi(s_net_port); return p > 0 && p < 65536 ? p : 0; }

static int save_netplay(void)
{
    char path[MAX_PATH], val[16];
    int ok;
    ini_path(path, sizeof path, 1);
    ok = WritePrivateProfileStringA("netplay", "address", s_net_addr, path);
    snprintf(val, sizeof val, "%d", net_port() ? net_port() : 7000);
    ok &= WritePrivateProfileStringA("netplay", "port", val, path);
    if (s_net_delay) snprintf(val, sizeof val, "%d", s_net_delay - 1); else snprintf(val, sizeof val, "auto");
    ok &= WritePrivateProfileStringA("netplay", "delay", val, path);
    return ok;
}

static int save_textures(void)
{
    char path[MAX_PATH];
    ini_path(path, sizeof path, 1);
    return WritePrivateProfileStringA("display", "hires_textures", s_tex_on ? "1" : "0", path);
}

static int save_keys(void)
{
    char path[MAX_PATH], key[48], val[16];
    int i, ok = 1;
    ini_path(path, sizeof path, 1);
    for (i = 0; i < MVC2_KEYMAP_COUNT; i++) {
        snprintf(key, sizeof key, "%s", IDS[i]);
        snprintf(val, sizeof val, "%d", s_key[i][0]);
        ok &= WritePrivateProfileStringA("keys", key, val, path);
        snprintf(key, sizeof key, "%s_alt", IDS[i]);
        snprintf(val, sizeof val, "%d", s_key[i][1]);
        ok &= WritePrivateProfileStringA("keys", key, val, path);
    }
    return ok;
}

/* Borders ([display] border): the pictures in the borders folder beside this program, the same list as the game's F1
 * menu (src/mvc2_borders.c): the built-in ones first, then the player's own alphabetically. -1 is None. */
#define MAX_BORDERS 64
#define DEFAULT_BORDER "Cover Panels.png"
static char s_border[MAX_BORDERS][MAX_PATH];
static int s_nborder, s_bsel = -1;

static void borders_dir(char *out, size_t n)
{
    char *sl;
    if (!GetModuleFileNameA(NULL, out, (DWORD)n - 16) || (sl = strrchr(out, '\\')) == NULL)
        snprintf(out, n, ".\\borders");
    else
        strcpy(sl, "\\borders");
}

static int border_cmp(const void *a, const void *b) { return _stricmp((const char *)a, (const char *)b); }

static void load_borders(void)
{
    static const char *const BUILTIN[] = { "Cover Panels.png", "Back Cover Rings.png", "Strategy Guide.png",
                                           "Hyper Combo.png", "Arcade Night.png" };
    char dir[MAX_PATH], pat[MAX_PATH + 8], path[MAX_PATH], want[MAX_PATH], own[MAX_BORDERS][MAX_PATH];
    WIN32_FIND_DATAA fd;
    HANDLE h;
    int i, nown = 0;
    s_nborder = 0;
    borders_dir(dir, sizeof dir);
    snprintf(pat, sizeof pat, "%s\\*", dir);
    if ((h = FindFirstFileA(pat, &fd)) != INVALID_HANDLE_VALUE) {
        do {
            const char *e = strrchr(fd.cFileName, '.');
            int builtin = 0;
            if ((fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) || !e
                || (_stricmp(e, ".png") && _stricmp(e, ".jpg") && _stricmp(e, ".jpeg") && _stricmp(e, ".bmp")))
                continue;
            for (i = 0; i < 5; i++) if (!_stricmp(fd.cFileName, BUILTIN[i])) builtin = 1;
            if (!builtin && nown < MAX_BORDERS) snprintf(own[nown++], MAX_PATH, "%s", fd.cFileName);
        } while (FindNextFileA(h, &fd));
        FindClose(h);
    }
    for (i = 0; i < 5; i++) {
        char p2[MAX_PATH * 2];
        snprintf(p2, sizeof p2, "%s\\%s", dir, BUILTIN[i]);
        if (GetFileAttributesA(p2) != INVALID_FILE_ATTRIBUTES) snprintf(s_border[s_nborder++], MAX_PATH, "%s", BUILTIN[i]);
    }
    qsort(own, (size_t)nown, MAX_PATH, border_cmp);
    for (i = 0; i < nown && s_nborder < MAX_BORDERS; i++) snprintf(s_border[s_nborder++], MAX_PATH, "%s", own[i]);
    ini_path(path, sizeof path, 0);
    GetPrivateProfileStringA("display", "border", DEFAULT_BORDER, want, sizeof want, path);
    s_bsel = -1;
    for (i = 0; i < s_nborder; i++) if (!_stricmp(s_border[i], want)) s_bsel = i;
}

static const char *border_shown(void)
{
    static char t[MAX_PATH];
    char *dot;
    if (s_bsel < 0) return "None";
    snprintf(t, sizeof t, "%s", s_border[s_bsel]);
    if ((dot = strrchr(t, '.')) != NULL) *dot = 0;
    return t;
}

static int border_default(void)
{
    int i;
    for (i = 0; i < s_nborder; i++) if (!_stricmp(s_border[i], DEFAULT_BORDER)) return i;
    return -1;
}

static int save_video(void)
{
    char path[MAX_PATH], val[16];
    int i, ok = 1;
    ini_path(path, sizeof path, 1);
    for (i = 0; i < NVIDEO; i++) {
        snprintf(val, sizeof val, "%d", VIDEO[i].value[s_vsel[i]]);
        ok &= WritePrivateProfileStringA("display", VIDEO[i].key, val, path);
    }
    ok &= WritePrivateProfileStringA("display", "border", s_bsel < 0 ? "none" : s_border[s_bsel], path);
    return ok;
}


/* ---- the window's state ------------------------------------------------------------------------- */
static int s_sel = -1;                        /* the selected row on this page (-1: none) */
static int s_sel_col;                         /* controls page: 0 key, 1 alternate key */
static int s_listen;                          /* controls page: waiting for a key for s_sel / s_sel_col */
static int s_hover_row = -1, s_hover_col = -1, s_hover_btn = -1, s_hover_tab = -1, s_hover_dl, s_hover_dl2;

enum { H_PREV, H_NEXT, H_SLOT, H_ROW };
typedef struct { int kind, row, col; RECT r; } Hit;
static Hit s_hits[96];
static int s_nhits;
static RECT s_tab_r[PAGE_COUNT], s_btn_r[B_COUNT], s_dl_r, s_dl2_r;

static void status(const char *s) { snprintf(s_status, sizeof s_status, "%s", s); }
static void refresh(void) { if (s_main) InvalidateRect(s_main, NULL, FALSE); }
static int px(int v) { return (int)(v * s_scale + 0.5f); }

/* ---- the rows of the settings pages --------------------------------------------------------------- */
enum { X_UNLOCK, X_RULES, X_RUMBLE };
enum { N_ADDR, N_PORT, N_DELAY };
enum { R_ADDR, R_NAME };
static const char *const T_DELAY[] = { "Auto (from ping)", "None", "1 frame (17 ms)", "2 frames (33 ms)", "3 frames (50 ms)", "4 frames (67 ms)",
                                       "5 frames (83 ms)", "6 frames (100 ms)", "7 frames (117 ms)", "8 frames (133 ms)" };

static int row_count(int page)
{
    switch (page) {
    case PAGE_VIDEO: return NVIDEO + 1;           /* the options, then Border */
    case PAGE_CONTROLS: return MVC2_KEYMAP_COUNT;
    case PAGE_TEXTURES: return 2;                 /* the textures, the mod */
    case PAGE_EXTRAS: return 3;
    case PAGE_NETPLAY: return 3;
    case PAGE_ROOM: return 2;
    }
    return 0;
}

static int row_disabled(int page, int row)
{
    if (page == PAGE_TEXTURES) return row ? !s_nmod : !s_tex_installed;
    if (page == PAGE_VIDEO && (row == V_SMOOTH || row == V_SHARPEN)) return s_vsel[V_SPRITE_FILTER] == 0;
    if (page == PAGE_VIDEO && row == NVIDEO) return s_vsel[V_STRETCH] != 0;
    return 0;
}

static const char *const T_RULES[3] = { "Xbox", "Arcade", "US Dreamcast" };

static const char *row_value(int page, int row)
{
    switch (page) {
    case PAGE_VIDEO:
        if (row == NVIDEO) return s_vsel[V_STRETCH] ? "Stretch image is on" : border_shown();
        if ((row == V_SMOOTH || row == V_SHARPEN) && s_vsel[V_SPRITE_FILTER] == 0) return "Needs a sprite filter";
        return VIDEO[row].text[s_vsel[row]];
    case PAGE_TEXTURES:
        if (row) return !s_nmod ? "None found" : s_msel ? s_mod[s_msel - 1].name : "Off";
        return s_tex_installed ? T_OFFON[s_tex_on] : "Not installed";
    case PAGE_EXTRAS:
        if (row == X_RULES) return T_RULES[s_rules_on];
        return T_OFFON[row == X_UNLOCK ? s_unlock_on : s_rumble_on];
    case PAGE_NETPLAY: return row == N_ADDR ? s_net_addr : row == N_PORT ? s_net_port : T_DELAY[s_net_delay];
    case PAGE_ROOM: return row == R_ADDR ? s_room_addr : s_room_name;
    }
    return "";
}

static void row_step(int page, int row, int dir)
{
    if (row < 0 || row >= row_count(page) || row_disabled(page, row)) return;
    switch (page) {
    case PAGE_VIDEO:
        if (row == NVIDEO)                        /* None, then each picture */
            s_bsel = (s_bsel + 1 + dir + s_nborder + 1) % (s_nborder + 1) - 1;
        else
            s_vsel[row] = (s_vsel[row] + dir + VIDEO[row].count) % VIDEO[row].count;
        status("Changed. Click Save to keep it; it applies the next time the game starts.");
        break;
    case PAGE_TEXTURES:
        if (row) { s_msel = (s_msel + dir + s_nmod + 1) % (s_nmod + 1); s_mod_new = 1; } else s_tex_on = !s_tex_on;
        status("Changed. Click Save to keep it; it applies the next time the game starts.");
        break;
    case PAGE_EXTRAS:
        if (row == X_UNLOCK) s_unlock_on = !s_unlock_on; else if (row == X_RULES) s_rules_on = (s_rules_on + dir + 3) % 3; else s_rumble_on = !s_rumble_on;
        status(row != X_RUMBLE ? "Changed. Click Save to keep it; it applies the next time the game starts."
                               : "Changed. Click Save to keep it.");
        break;
    case PAGE_NETPLAY:
        if (row != N_DELAY) return;               /* the address and port are typed */
        s_net_delay = (s_net_delay + dir + 10) % 10;
        status("Changed. Click Save to keep it; Host and Join save it too.");
        break;
    default:
        return;
    }
    s_dirty = 1;
}

static void page_hint(void)
{
    switch (s_page) {
    case PAGE_VIDEO: status("These are also in the game's F1 menu. Changes apply the next time the game starts."); break;
    case PAGE_CONTROLS: status("Click a box, then press the key you want. Right-click a box (or Delete) clears it."); break;
    case PAGE_TEXTURES:
        status("These are also in the game's F1 menu. Changes apply the next time the game starts.");
        break;
    case PAGE_EXTRAS: status("Unlock everything and Fight rules apply the next time the game starts; Strong rumble at once in the F1 menu."); break;
    case PAGE_NETPLAY: status("Click the address or port and type. Host or Join saves and starts the game."); break;
    case PAGE_ROOM: status("Click the address or name and type. Join the room saves and starts the game."); break;
    }
}

static void set_page(int page)
{
    s_page = (page + PAGE_COUNT) % PAGE_COUNT;
    s_sel = -1; s_sel_col = 0; s_listen = 0;
    s_hover_row = s_hover_col = -1;
    page_hint();
    refresh();
}

/* ---- the controls page ------------------------------------------------------------------------------ */
static void begin_listen(int row, int col)
{
    char m[160];
    s_sel = row; s_sel_col = col; s_listen = 1;
    snprintf(m, sizeof m, "Press the new %s for \"%s\". Esc cancels, Delete clears it.", col ? "alternate key" : "key",
             LABELS[row]);
    status(m);
    SetFocus(s_main);
}

static void assign(int vk)
{
    char m[220], n[64];
    int i, s, moved = 0, row = s_sel, slot = s_sel_col;
    if (vk == VK_ESCAPE) { s_listen = 0; status("Cancelled."); return; }
    if (vk == VK_DELETE) {
        s_key[row][slot] = 0;
        s_listen = 0;
        s_dirty = 1;
        status("Cleared. That action has no key until you set one.");
        return;
    }
    if (vk == VK_F11 || vk == VK_F1 || vk == VK_MENU || vk == VK_LWIN || vk == VK_RWIN || vk == VK_APPS) {
        key_name(vk, n, sizeof n);
        snprintf(m, sizeof m, "%s is used by the game itself (F1 settings, F11 or Alt+Enter fullscreen, Esc quit) and can't be set. "
                              "Press another key.", vk == VK_F11 ? "F11" : vk == VK_F1 ? "F1" : n);
        status(m);
        return;
    }
    for (i = 0; i < MVC2_KEYMAP_COUNT; i++)          /* a key drives one action: take it from the old one */
        for (s = 0; s < 2; s++)
            if (s_key[i][s] == vk && !(i == row && s == slot)) {
                s_key[i][s] = 0;
                key_name(vk, n, sizeof n);
                snprintf(m, sizeof m, "%s was moved here from \"%s\".", n, LABELS[i]);
                status(m);
                moved = 1;
            }
    s_key[row][slot] = vk;
    if (!moved) {
        key_name(vk, n, sizeof n);
        snprintf(m, sizeof m, "\"%s\" is now %s.", LABELS[row], n);
        status(m);
    }
    s_listen = 0;
    s_dirty = 1;
}

/* Where a keymap row sits on the page: column and line. */
static void ctl_pos(int row, int *col, int *line)
{
    int c, l;
    for (c = 0; c < 2; c++)
        for (l = 0; l < 12; l++)
            if (COL_ROWS[c][l] == row) { *col = c; *line = l; return; }
    *col = 0; *line = 0;
}

/* ---- reset, save ------------------------------------------------------------------------------------- */
static void do_reset(void)
{
    int i;
    s_listen = 0;
    if (s_page == PAGE_VIDEO) {
        for (i = 0; i < NVIDEO; i++) s_vsel[i] = VIDEO[i].def;
        s_bsel = border_default();
        status("Default video settings restored. Click Save to keep them.");
    } else if (s_page == PAGE_EXTRAS) {
        s_unlock_on = 0;
        s_rules_on = 2;
        s_rumble_on = 1;
        status("Unlock everything off, Fight rules US Dreamcast, Strong rumble on. Click Save to keep it.");
    } else if (s_page == PAGE_NETPLAY) {
        snprintf(s_net_port, sizeof s_net_port, "7000");
        s_net_delay = 0;
        status("UDP port 7000, input delay auto. Click Save to keep it.");
    } else if (s_page == PAGE_ROOM) {
        status("The room's address and your name have no defaults: type them.");
        refresh();
        return;
    } else if (s_page == PAGE_TEXTURES) {
        s_tex_on = 1;
        status("Hi-res textures switched on. Click Save to keep it.");
    } else {
        for (i = 0; i < MVC2_KEYMAP_COUNT; i++) { s_key[i][0] = DEFAULTS[i][0]; s_key[i][1] = DEFAULTS[i][1]; }
        status("Default keys restored. Click Save to keep them.");
    }
    s_dirty = 1;
}

static int do_save(void)
{
    if (!save_video() || !save_keys() || !save_textures() || !save_mods() || !save_extras() || !save_netplay() || !save_room()) {
        MessageBoxA(s_main, "The settings could not be saved.", TITLE, MB_ICONERROR);
        return 0;
    }
    s_dirty = 0;
    status("Saved. The new settings apply the next time the game starts.");
    return 1;
}

/* ---- drawing ------------------------------------------------------------------------------------------ */
static void add_hit(int kind, int row, int col, const RECT *r)
{
    if (s_nhits < (int)(sizeof s_hits / sizeof s_hits[0]) && !IsRectEmpty(r)) {
        s_hits[s_nhits].kind = kind; s_hits[s_nhits].row = row; s_hits[s_nhits].col = col; s_hits[s_nhits].r = *r;
        s_nhits++;
    }
}

static void option_row(HDC dc, const UiFonts *f, int x0, int x1, int y, int h, int row, const char *label)
{
    RECT r, l, rr;
    SetRect(&r, x0, y, x1, y + h);
    ui_option_row(dc, f, &r, label, row_value(s_page, row), s_sel == row, s_hover_row == row,
                  row_disabled(s_page, row), &l, &rr);
    add_hit(H_ROW, row, 0, &r);
    add_hit(H_PREV, row, 0, &l);
    add_hit(H_NEXT, row, 0, &rr);
}

static void draw_video(HDC dc, const UiFonts *f, int w)
{
    RECT sec;
    int i, x0 = px(44), x1 = w - px(44);
    SetRect(&sec, x0, px(124), x1, px(154));
    ui_section(dc, f, &sec, "DISPLAY");
    SetRect(&s_dl_r, x1 - px(250), px(124), x1, px(154));
    ui_button(dc, f, &s_dl_r, "OPEN BORDERS FOLDER", 0, 0, s_hover_dl);
    for (i = 0; i < NVIDEO; i++)
        option_row(dc, f, x0, x1, px(162) + i * px(38), px(33), i, VIDEO[i].label);
    option_row(dc, f, x0, x1, px(162) + NVIDEO * px(38), px(33), NVIDEO, "Border (beside the 4:3 picture)");
}

static void draw_controls(HDC dc, const UiFonts *f, int w)
{
    int c, l, gap = px(28), x0 = px(44), cw = (w - px(88) - gap) / 2;
    for (c = 0; c < 2; c++) {
        int cx = x0 + c * (cw + gap), labw = cw * 46 / 100, sw = (cw - labw - px(8)) / 2;
        RECT sec, t;
        SetRect(&sec, cx, px(124), cx + cw, px(154));
        ui_section(dc, f, &sec, COL_HEAD[c]);
        SetRect(&t, cx + labw, px(158), cx + labw + sw, px(176));
        ui_text(dc, f->fine, UI_DIM, &t, "KEY", DT_CENTER | DT_VCENTER | DT_SINGLELINE);
        OffsetRect(&t, sw + px(8), 0);
        ui_text(dc, f->fine, UI_DIM, &t, "ALTERNATE", DT_CENTER | DT_VCENTER | DT_SINGLELINE);
        for (l = 0; l < 12; l++) {
            int row = COL_ROWS[c][l], y = px(180) + l * px(32), s, sel = s_sel == row;
            const char *mean = meaning(row);
            RECT rr, lab;
            SetRect(&rr, cx, y, cx + cw, y + px(28));
            if (sel || s_hover_row == row)
                ui_round(dc, &rr, px(8), sel ? UI_BOX_HOT : RGB(11, 15, 42), sel ? UI_EDGE : RGB(11, 15, 42), 1);
            SetRect(&lab, cx + px(12), y, cx + labw - px(6), y + px(28));
            ui_text(dc, f->body, sel ? UI_WHITE : UI_TEXT, &lab, LABELS[row], DT_LEFT | DT_VCENTER | DT_SINGLELINE);
            if (mean) {
                lab.left += ui_text_w(dc, f->body, LABELS[row]) + px(8);
                ui_text(dc, f->fine, UI_YELLOW, &lab, mean, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
            }
            for (s = 0; s < 2; s++) {
                RECT sr;
                char name[64] = "";
                int sx = cx + labw + s * (sw + px(8));
                SetRect(&sr, sx, y + px(2), sx + sw, y + px(26));
                if (s_key[row][s]) key_name(s_key[row][s], name, sizeof name);
                ui_key_slot(dc, f, &sr, name, sel && s_sel_col == s, sel && s_sel_col == s && s_listen,
                            s_hover_row == row && s_hover_col == s);
                add_hit(H_SLOT, row, s, &sr);
            }
        }
    }
}

/* The button: no pack yet, or an older one than this build brings. */
static int mod_button(void) { return !tj_there(TJ_MOD) || tj_update(TJ_MOD) || tj_state(TJ_MOD) == TJ_RUNNING; }
static int tex_button(void) { return !s_tex_installed || tj_update(TJ_TEXTURES) || tj_state(TJ_TEXTURES) == TJ_RUNNING; }

/* A pack's button and, once used, how far it is; the button's place goes to r. */
static void pack_button(HDC dc, const UiFonts *f, int pack, int there, RECT *r, int hover, int x0, int x1, int y)
{
    int st = tj_state(pack);
    char line[200];
    RECT bar;
    SetRect(r, x0, y, x0 + px(300), y + px(38));
    ui_button(dc, f, r, st == TJ_RUNNING ? "STOP" : there ? "DOWNLOAD THE UPDATE" : pack == TJ_MOD ? "DOWNLOAD SPANISH MOD" : "DOWNLOAD AND INSTALL", st != TJ_RUNNING, 0, hover);
    if (st != TJ_IDLE) {
        tj_text(pack, line, sizeof line);
        SetRect(&bar, r->right + px(16), y, x1, y + px(38));
        ui_progress(dc, f, &bar, tj_permille(pack), line);
    }
}

static void draw_textures(HDC dc, const UiFonts *f, int w)
{
    char t[400];
    RECT sec, box;
    int x0 = px(44), x1 = w - px(44), y;
    SetRect(&sec, x0, px(124), x1, px(154));
    ui_section(dc, f, &sec, "HI-RES TEXTURES");
    SetRect(&box, x0, px(160), x1, px(400));
    if (s_tex_installed && tj_update(TJ_TEXTURES))
        snprintf(t, sizeof t, "A better hi-res texture pack is ready: truer colors, and drawings closer to the original art. "
                 "The button below downloads it (%d MB) and replaces the installed one.", tj_mb(TJ_TEXTURES));
    else if (s_tex_installed)
        snprintf(t, sizeof t, "The hi-res texture pack is installed. It replaces the game's menus, backgrounds, stages and other art with "
                 "sharper versions.");
    else snprintf(t, sizeof t, "Sharper versions of the game's menus, backgrounds, stages and other art. Not installed: the button below "
                  "downloads the pack (%d MB) and installs it. If it stops, the next run resumes it.", tj_mb(TJ_TEXTURES));
    y = box.top + ui_note_box(dc, f, &box, t) + px(6);
    option_row(dc, f, x0, x1, y, px(36), 0, "Use the hi-res textures");
    y += px(42);
    if (tex_button()) { pack_button(dc, f, TJ_TEXTURES, s_tex_installed, &s_dl_r, s_hover_dl, x0, x1, y); y += px(46); }

    SetRect(&sec, x0, y, x1, y + px(30));
    ui_section(dc, f, &sec, "MODS");
    SetRect(&box, x0, y + px(36), x1, y + px(300));
    if (tj_update(TJ_MOD)) snprintf(t, sizeof t, "A newer Spanish mod is ready. The button below downloads it (%d MB) and replaces the installed one.", tj_mb(TJ_MOD));
    else if (tj_there(TJ_MOD))
        snprintf(t, sizeof t, "The Spanish mod is installed: the fighters, the announcer and the menus in Latin American Spanish. You can play online with anyone; "
                 "online the menus stay in English.");
    else snprintf(t, sizeof t, "The Spanish mod: the fighters, the announcer and the menus in Latin American Spanish. The button below downloads it (%d MB) and "
                  "installs it. You can play online with anyone; online the menus stay in English.", tj_mb(TJ_MOD));
    y = box.top + ui_note_box(dc, f, &box, t) + px(6);
    option_row(dc, f, x0, x1, y, px(36), 1, "Mod");
    y += px(42);
    if (mod_button()) pack_button(dc, f, TJ_MOD, tj_there(TJ_MOD), &s_dl2_r, s_hover_dl2, x0, x1, y);
}

/* The downloads run: repaint their progress, and pick each up when it is in. */
static int s_watch[TJ_PACKS];
static void tex_job_tick(HWND h)
{
    int p, runs = 0;
    for (p = 0; p < TJ_PACKS; p++) {
        int st = tj_state(p);
        if (st == TJ_RUNNING) { runs = 1; continue; }
        if (!s_watch[p]) continue;
        s_watch[p] = 0;
        if (st == TJ_DONE && p == TJ_MOD) {             /* chosen at once; the other changes here still wait for Save */
            char path[MAX_PATH];
            ini_path(path, sizeof path, 1);
            WritePrivateProfileStringA("game", "mod", MP_FOLDER, path);
            load_mods();
            status("The Spanish mod is installed and switched on. The game uses it the next time it starts.");
        } else if (st == TJ_DONE) {
            s_tex_installed = pack_installed();
            status(s_tex_installed ? "The hi-res texture pack is installed. The game uses it the next time it starts "
                                     "(or from the next stage if it is running)."
                                   : "The pack was installed, but no textures were found in the game folder.");
        } else if (st == TJ_FAILED || st == TJ_STOPPED) {
            char line[220];
            tj_text(p, line, sizeof line);
            status(line);
        }
        refresh();
    }
    if (!runs) KillTimer(h, 7);
    else if (s_page == PAGE_TEXTURES) refresh();
}

static void tex_job_toggle(HWND h, int pack)
{
    if (tj_state(pack) == TJ_RUNNING) {
        tj_stop(pack);
        status("Stopping. The download so far is kept.");
    } else {
        tj_start(pack);
        s_watch[pack] = 1;
        SetTimer(h, 7, 250, NULL);
        status(pack == TJ_MOD ? "Downloading the Spanish mod. You can keep changing settings meanwhile."
                              : "Downloading the hi-res texture pack. You can keep changing settings meanwhile.");
    }
    refresh();
}

static void draw_extras(HDC dc, const UiFonts *f, int w)
{
    RECT sec, box;
    int x0 = px(44), x1 = w - px(44), y;
    SetRect(&sec, x0, px(124), x1, px(154));
    ui_section(dc, f, &sec, "SECRET FACTOR");
    SetRect(&box, x0, px(160), x1, px(400));
    y = box.top + ui_note_box(dc, f, &box,
        "Everything the Secret Factor shop sells, without spending points: all 56 characters, every extra color, all "
        "stages and every gallery artwork. Your save is not changed: switching it off brings back your own progress.")
        + px(6);
    option_row(dc, f, x0, x1, y, px(36), X_UNLOCK, "Unlock everything");
    y += px(43);
    SetRect(&sec, x0, y, x1, y + px(30));
    ui_section(dc, f, &sec, "RULES");
    SetRect(&box, x0, y + px(36), x1, y + px(300));
    y = box.top + ui_note_box(dc, f, &box,
        "The version fights play like. US Dreamcast is the one tournaments were played on. Both players of a direct match "
        "need the same choice; in a room, the server decides.")
        + px(6);
    option_row(dc, f, x0, x1, y, px(36), X_RULES, "Fight rules");
    y += px(43);
    SetRect(&sec, x0, y, x1, y + px(30));
    ui_section(dc, f, &sec, "RUMBLE");
    SetRect(&box, x0, y + px(36), x1, y + px(300));
    y = box.top + ui_note_box(dc, f, &box,
        "The game was made for the original Xbox controller and runs mostly its big motor, which feels faint on "
        "today's controllers. Strong rumble runs both motors. Rumble itself is VIBRATE in the game's Button Config.")
        + px(6);
    option_row(dc, f, x0, x1, y, px(36), X_RUMBLE, "Strong rumble");
}

/* This PC's address on its own network, for the host to read out to a player on the same network: the one Windows
 * would send from to the internet (a UDP "connect" picks the route and sends nothing), not those of virtual adapters. */
static void local_addrs(char *out, size_t n)
{
    WSADATA w;
    SOCKET s;
    struct sockaddr_in to, me;
    int ml = sizeof me;
    out[0] = 0;
    if (WSAStartup(MAKEWORD(2, 2), &w)) return;
    s = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    memset(&to, 0, sizeof to);
    to.sin_family = AF_INET;
    to.sin_port = htons(53);
    inet_pton(AF_INET, "8.8.8.8", &to.sin_addr);
    if (s != INVALID_SOCKET && !connect(s, (struct sockaddr *)&to, sizeof to) && !getsockname(s, (struct sockaddr *)&me, &ml))
        inet_ntop(AF_INET, &me.sin_addr, out, n);
    if (s != INVALID_SOCKET) closesocket(s);
    WSACleanup();
}

/* A typed setting: label at the left, a box with the text (and a caret while it is selected) at the right. */
static void text_row(HDC dc, const UiFonts *f, int x0, int x1, int y, int h, int row, const char *label, const char *hint)
{
    RECT r, lab, box;
    char t[96];
    int sel = s_sel == row;
    SetRect(&r, x0, y, x1, y + h);
    if (sel || s_hover_row == row)
        ui_round(dc, &r, px(8), sel ? UI_BOX_HOT : RGB(11, 15, 42), sel ? UI_EDGE : RGB(11, 15, 42), 1);
    SetRect(&lab, x0 + px(14), y, x0 + (x1 - x0) / 2, y + h);
    ui_text(dc, f->body, sel ? UI_WHITE : UI_TEXT, &lab, label, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
    SetRect(&box, x0 + (x1 - x0) / 2, y + px(3), x1 - px(8), y + h - px(3));
    snprintf(t, sizeof t, "%s%s", row_value(s_page, row), sel ? "_" : "");
    ui_key_slot(dc, f, &box, t[0] ? t : hint, sel, 0, s_hover_row == row);
    add_hit(H_ROW, row, 0, &r);
}

static void draw_netplay(HDC dc, const UiFonts *f, int w)
{
    static char addrs[200];
    static int got;
    RECT sec, box;
    char msg[600];
    int x0 = px(44), x1 = w - px(44), y, bw, i;
    if (!got) { got = 1; local_addrs(addrs, sizeof addrs); }
    SetRect(&sec, x0, px(124), x1, px(154));
    ui_section(dc, f, &sec, "PLAY ONLINE");
    snprintf(msg, sizeof msg,
             "Two players, one PC each, with rollback netcode. Both need this same version of the game and the same "
             "Unlock everything and Fight rules settings. The host lets UDP port %s in (a port forward on the router) and tells the other "
             "player their internet address; on the same network, this PC's address is %s. The one who joins types it "
             "below. A session starts from a fresh save; yours is not changed.",
             net_port() ? s_net_port : "7000", addrs[0] ? addrs : "(not found)");
    SetRect(&box, x0, px(164), x1, px(400));
    y = box.top + ui_note_box(dc, f, &box, msg) + px(12);
    text_row(dc, f, x0, x1, y, px(36), N_ADDR, "Host's address (to join)", "type it here");
    y += px(42);
    text_row(dc, f, x0, x1, y, px(36), N_PORT, "UDP port", "7000");
    y += px(42);
    option_row(dc, f, x0, x1, y, px(36), N_DELAY, "Input delay");
    y += px(52);
    bw = (x1 - x0 - px(12)) / 2;
    SetRect(&s_net_r[0], x0, y, x0 + bw, y + px(42));
    SetRect(&s_net_r[1], x1 - bw, y, x1, y + px(42));
    for (i = 0; i < 2; i++)
        ui_button(dc, f, &s_net_r[i], i ? "JOIN GAME" : "HOST A GAME", 1, 0, s_hover_net == i);
}

static void draw_room(HDC dc, const UiFonts *f, int w)
{
    RECT sec, box;
    int x0 = px(44), x1 = w - px(44), y;
    SetRect(&sec, x0, px(124), x1, px(154));
    ui_section(dc, f, &sec, "PLAY IN A ROOM");
    SetRect(&box, x0, px(164), x1, px(400));
    y = box.top + ui_note_box(dc, f, &box,
        "A room is a server where several players take turns: get in line, and when your turn comes you play the "
        "winner of the last match. Everyone else watches, and chats beside the game (F2 hides the panel, T types). "
        "The one who runs the room gives you its address, like 192.168.1.20 or myroom.example.com:7400. Everyone needs "
        "this same version of the game. Matches start from a fresh save; yours is not changed.") + px(12);
    text_row(dc, f, x0, x1, y, px(36), R_ADDR, "Room's address", "type it here");
    y += px(42);
    text_row(dc, f, x0, x1, y, px(36), R_NAME, "Your name in the room", "your PC's name");
    y += px(52);
    SetRect(&s_net_r[2], x0 + (x1 - x0) / 4, y, x1 - (x1 - x0) / 4, y + px(42));
    ui_button(dc, f, &s_net_r[2], "JOIN THE ROOM", 1, 0, s_hover_net == 2);
}

/* Save, then start the game beside this program as host or joined (join 2: in the room). */
static void net_start(HWND h, int join)
{
    char exe[MAX_PATH], dir[MAX_PATH], cmd[MAX_PATH + 160], *slash;
    STARTUPINFOA si;
    PROCESS_INFORMATION pi;
    if (!net_port()) { status("The UDP port must be a number from 1 to 65535."); refresh(); return; }
    if (join == 2 && !s_room_addr[0]) { s_sel = R_ADDR; status("Type the room's address first."); refresh(); return; }
    if (join == 1 && !s_net_addr[0]) { s_sel = N_ADDR; status("Type the host's address first."); refresh(); return; }
    if (!do_save()) return;
    if (!GetModuleFileNameA(NULL, exe, sizeof exe) || (slash = strrchr(exe, '\\')) == NULL) return;
    *slash = 0;
    snprintf(dir, sizeof dir, "%s", exe);
    strcat(exe, "\\mvc2_recomp.exe");
    if (join == 2) snprintf(cmd, sizeof cmd, "\"%s\" --lobby %s", exe, s_room_addr);
    else if (join) snprintf(cmd, sizeof cmd, "\"%s\" --join %s:%d", exe, s_net_addr, net_port());
    else snprintf(cmd, sizeof cmd, "\"%s\" --host %d", exe, net_port());
    memset(&si, 0, sizeof si);
    si.cb = sizeof si;
    if (!CreateProcessA(exe, cmd, NULL, NULL, FALSE, 0, NULL, dir, &si, &pi)) {
        status("mvc2_recomp.exe could not be started from this folder.");
        refresh();
        return;
    }
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    status(join == 2 ? "The game started and is joining the room. The panel at the right shows it."
         : join ? "The game started and is joining. Its window title shows the connection."
                : "The game started as host and waits for the other player. Its window title shows the connection.");
    refresh();
    (void)h;
}

static void draw(HDC dc, int w, int h)
{
    UiFonts f;
    RECT r, band, st;
    int i, bx, by, full_w;
    ui_fonts_make(&f, s_scale);
    SetRect(&r, 0, 0, w, h);
    ui_background(dc, &r);
    full_w = w;
    w = px(CONTENT_W);
    SetRect(&band, px(44), px(18), w - px(44), px(106));
    ui_header(dc, &f, &band, STRIP, "SETTINGS", TABS, PAGE_COUNT, s_page, s_hover_tab, s_tab_r);
    s_nhits = 0;
    SetRectEmpty(&s_dl_r); SetRectEmpty(&s_dl2_r);  /* each page that has a button sets it */
    SetRectEmpty(&s_net_r[0]); SetRectEmpty(&s_net_r[1]); SetRectEmpty(&s_net_r[2]);
    switch (s_page) {
    case PAGE_VIDEO: draw_video(dc, &f, w); break;
    case PAGE_CONTROLS: draw_controls(dc, &f, w); break;
    case PAGE_TEXTURES: draw_textures(dc, &f, w); break;
    case PAGE_EXTRAS: draw_extras(dc, &f, w); break;
    case PAGE_NETPLAY: draw_netplay(dc, &f, w); break;
    case PAGE_ROOM: draw_room(dc, &f, w); break;
    }
    /* the status line and the buttons */
    SetRect(&st, px(44), h - px(92), w - px(44), h - px(64));
    ui_text(dc, f.fine, s_listen ? UI_YELLOW : UI_TEXT, &st, s_status, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
    bx = w - px(44); by = h - px(56);
    for (i = B_COUNT - 1; i >= 0; i--) {
        SetRect(&s_btn_r[i], bx - px(B_W[i]), by, bx, by + px(40));
        bx -= px(B_W[i]) + px(10);
    }
    /* Reset and Report at the left, Save and Close at the right */
    OffsetRect(&s_btn_r[B_REPORT], -(s_btn_r[B_REPORT].left - (px(44) + px(B_W[B_RESET]) + px(10))), 0);
    OffsetRect(&s_btn_r[B_RESET], -(s_btn_r[B_RESET].left - px(44)), 0);
    for (i = 0; i < B_COUNT; i++)
        ui_button(dc, &f, &s_btn_r[i], B_TXT[i], i == B_SAVE, 0, s_hover_btn == i);
    {   /* the art column, over the strip's right end */
        static const char *const ART_LINES[] = { "Recompiled for Windows", "from the original Xbox game" };
        RECT art;
        SetRect(&art, px(CONTENT_W - 30), 0, full_w, h);
        ui_art_panel(dc, &f, &art, s_badge, "MvC2 RECOMP", ART_LINES, 2);
    }
    ui_fonts_free(&f);
}

/* ---- Report a problem ------------------------------------------------------------------------------------------------
 * Opens the logs folder with the newest log selected, and a new GitHub issue filled in with the game version and the PC.
 * The player describes the problem and drags the log onto the page (GitHub needs a free account). RecompLauncher's own
 * report button sends the same log without either. */
static void url_append(char *out, size_t n, const char *s)
{
    static const char hex[] = "0123456789ABCDEF";
    size_t o = strlen(out);
    for (; *s && o + 4 < n; s++) {
        unsigned char c = (unsigned char)*s;
        if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || strchr("-_.~", c)) {
            out[o++] = (char)c;
        } else {
            out[o++] = '%'; out[o++] = hex[c >> 4]; out[o++] = hex[c & 15];
        }
    }
    out[o] = 0;
}

static void reg_str(HKEY root, const char *key, const char *name, char *out, DWORD n)
{
    HKEY k;
    if (!RegOpenKeyExA(root, key, 0, KEY_READ, &k)) {
        if (RegQueryValueExA(k, name, NULL, NULL, (BYTE *)out, &n)) out[0] = 0;
        RegCloseKey(k);
    }
}

static void do_report(HWND h)
{
    char base[MAX_PATH], logs[MAX_PATH], newest[MAX_PATH] = "", pat[MAX_PATH], exe[MAX_PATH], *slash;
    char ver[32] = "?", cpu[96] = "?", gpu[128] = "?", osname[64] = "Windows", disp[16] = "", build[16] = "";
    char body[2048], url[8192], arg[MAX_PATH + 16];
    WIN32_FIND_DATAA fd;
    HANDLE f;
    DISPLAY_DEVICEA dev;
    MEMORYSTATUSEX ms;
    DWORD i, sz, hnd;

    data_dir(base, sizeof base, 1);
    snprintf(logs, sizeof logs, "%s\\logs", base);
    CreateDirectoryA(logs, NULL);
    snprintf(pat, sizeof pat, "%s\\mvc2-*.log", logs);
    if ((f = FindFirstFileA(pat, &fd)) != INVALID_HANDLE_VALUE) {
        do { if (strcmp(fd.cFileName, newest) > 0) snprintf(newest, sizeof newest, "%s", fd.cFileName); }
        while (FindNextFileA(f, &fd));
        FindClose(f);
    }

    /* the game's version, from mvc2_recomp.exe beside this program */
    if (GetModuleFileNameA(NULL, exe, sizeof exe) && (slash = strrchr(exe, '\\')) != NULL) {
        strcpy(slash + 1, "mvc2_recomp.exe");
        if ((sz = GetFileVersionInfoSizeA(exe, &hnd)) != 0) {
            void *vi = malloc(sz);
            VS_FIXEDFILEINFO *ff;
            UINT len;
            if (vi && GetFileVersionInfoA(exe, 0, sz, vi) && VerQueryValueA(vi, "\\", (void **)&ff, &len) && ff)
                snprintf(ver, sizeof ver, "%u.%u.%u", HIWORD(ff->dwFileVersionMS), LOWORD(ff->dwFileVersionMS),
                         HIWORD(ff->dwFileVersionLS));
            free(vi);
        }
    }
    reg_str(HKEY_LOCAL_MACHINE, "HARDWARE\\DESCRIPTION\\System\\CentralProcessor\\0", "ProcessorNameString", cpu, sizeof cpu);
    reg_str(HKEY_LOCAL_MACHINE, "SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion", "ProductName", osname, sizeof osname);
    reg_str(HKEY_LOCAL_MACHINE, "SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion", "DisplayVersion", disp, sizeof disp);
    reg_str(HKEY_LOCAL_MACHINE, "SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion", "CurrentBuild", build, sizeof build);
    if (atoi(build) >= 22000 && !strncmp(osname, "Windows 10", 10)) osname[9] = '1';   /* 11 still says "10" there */
    memset(&dev, 0, sizeof dev);
    dev.cb = sizeof dev;
    for (i = 0; EnumDisplayDevicesA(NULL, i, &dev, 0); i++)
        if (dev.StateFlags & DISPLAY_DEVICE_PRIMARY_DEVICE) { snprintf(gpu, sizeof gpu, "%s", dev.DeviceString); break; }
    ms.dwLength = sizeof ms;
    GlobalMemoryStatusEx(&ms);

    snprintf(body, sizeof body,
             "**What happened?**\n\n\n"
             "**What were you doing just before?** (menus, a fight, after losing, changing settings...)\n\n\n"
             "**Log:** drag the selected file from the logs folder that just opened (%s) into this box.\n\n"
             "---\nGame %s | %s %s (build %s) | %s | %s | %llu GB\n",
             newest[0] ? newest : "mvc2-....log", ver, osname, disp, build, cpu, gpu,
             (unsigned long long)((ms.ullTotalPhys + (1ull << 29)) >> 30));
    strcpy(url, "https://github.com/dalves408/mvsc2-recomp/issues/new?title=");
    url_append(url, sizeof url, "Problem: ");
    strcat(url, "&body=");
    url_append(url, sizeof url, body);

    if (newest[0]) {
        snprintf(arg, sizeof arg, "/select,\"%s\\%s\"", logs, newest);
        ShellExecuteA(h, "open", "explorer.exe", arg, NULL, SW_SHOWNORMAL);
    } else {
        ShellExecuteA(h, "open", logs, NULL, NULL, SW_SHOWNORMAL);
    }
    ShellExecuteA(h, "open", url, NULL, NULL, SW_SHOWNORMAL);
    MessageBoxA(h, newest[0]
                ? "Two windows opened:\n\n"
                  "  - your logs folder, with the newest log selected\n"
                  "  - a new problem report on GitHub (it needs a free GitHub account)\n\n"
                  "Say what happened, then drag the selected log file onto the report and submit it.\n\n"
                  "The log is from the last time the game ran, so report right after the problem. It holds no personal "
                  "information: your Windows user name is blanked out.\n\n"
                  "Using RecompLauncher? Its own report button sends the log for you."
                : "Your logs folder and a new problem report on GitHub opened. There is no log yet: play until the problem "
                  "happens, then click Report a problem again.",
                TITLE, MB_ICONINFORMATION);
    status("The logs folder and the problem report page opened.");
}

/* ---- input -------------------------------------------------------------------------------------------- */
static const Hit *hit_at(int x, int y)
{
    POINT p;
    int i;
    p.x = x; p.y = y;
    for (i = s_nhits - 1; i >= 0; i--)          /* the arrows and slots were added after their rows */
        if (PtInRect(&s_hits[i].r, p)) return &s_hits[i];
    return NULL;
}

static void do_button(HWND h, int b)
{
    switch (b) {
    case B_RESET: do_reset(); break;
    case B_REPORT: do_report(h); break;
    case B_SAVE: do_save(); break;
    case B_CLOSE: PostMessageA(h, WM_CLOSE, 0, 0); break;
    }
}

static void key_nav(HWND h, int vk)
{
    int n = row_count(s_page);
    if (s_page == PAGE_CONTROLS) {
        int c, l;
        if (s_sel < 0) { s_sel = COL_ROWS[0][0]; s_sel_col = 0; return; }
        ctl_pos(s_sel, &c, &l);
        if (vk == VK_UP) l = (l + 11) % 12;
        else if (vk == VK_DOWN) l = (l + 1) % 12;
        else if (vk == VK_LEFT) { if (s_sel_col) s_sel_col = 0; else { c = !c; s_sel_col = 1; } }
        else if (vk == VK_RIGHT) { if (!s_sel_col) s_sel_col = 1; else { c = !c; s_sel_col = 0; } }
        else if (vk == VK_RETURN || vk == VK_SPACE) { begin_listen(s_sel, s_sel_col); return; }
        else if (vk == VK_DELETE || vk == VK_BACK) {
            s_key[s_sel][s_sel_col] = 0; s_dirty = 1;
            status("Cleared. That action has no key until you set one.");
            return;
        }
        s_sel = COL_ROWS[c][l];
        return;
    }
    (void)h;
    if (vk == VK_UP) s_sel = s_sel < 0 ? 0 : (s_sel + n - 1) % n;
    else if (vk == VK_DOWN) s_sel = s_sel < 0 ? 0 : (s_sel + 1) % n;
    else if (s_sel >= 0 && (vk == VK_LEFT || vk == VK_RIGHT || vk == VK_RETURN || vk == VK_SPACE))
        row_step(s_page, s_sel, vk == VK_LEFT ? -1 : 1);
    else if (s_page == PAGE_TEXTURES && (tex_button() || mod_button()) && vk == VK_RETURN)
        tex_job_toggle(s_main, tex_button() ? TJ_TEXTURES : TJ_MOD);
}

static LRESULT CALLBACK wndproc(HWND h, UINT m, WPARAM w, LPARAM l)
{
    switch (m) {
    case WM_CREATE:
        s_main = h;
        page_hint();
        return 0;
    case WM_ERASEBKGND:
        return 1;
    case WM_PAINT: {
        PAINTSTRUCT ps;
        RECT cr;
        HDC dc = BeginPaint(h, &ps), mem;
        HBITMAP bm;
        HGDIOBJ old;
        GetClientRect(h, &cr);
        mem = CreateCompatibleDC(dc);
        bm = CreateCompatibleBitmap(dc, cr.right, cr.bottom);
        old = SelectObject(mem, bm);
        draw(mem, cr.right, cr.bottom);
        BitBlt(dc, 0, 0, cr.right, cr.bottom, mem, 0, 0, SRCCOPY);
        SelectObject(mem, old);
        DeleteObject(bm);
        DeleteDC(mem);
        EndPaint(h, &ps);
        return 0;
    }
    case WM_MOUSEMOVE: {
        int x = GET_X_LPARAM(l), y = GET_Y_LPARAM(l), row = -1, col = -1, b = -1, t = -1, i, dl, dl2, nb;
        const Hit *ht = hit_at(x, y);
        POINT p;
        TRACKMOUSEEVENT tme;
        p.x = x; p.y = y;
        if (ht) { row = ht->row; col = ht->kind == H_SLOT ? ht->col : -1; }
        for (i = 0; i < B_COUNT; i++) if (PtInRect(&s_btn_r[i], p)) b = i;
        for (i = 0; i < PAGE_COUNT; i++) if (PtInRect(&s_tab_r[i], p)) t = i;
        dl = PtInRect(&s_dl_r, p); dl2 = PtInRect(&s_dl2_r, p);
        nb = PtInRect(&s_net_r[0], p) ? 0 : PtInRect(&s_net_r[1], p) ? 1 : PtInRect(&s_net_r[2], p) ? 2 : -1;
        if (row != s_hover_row || col != s_hover_col || b != s_hover_btn || t != s_hover_tab || dl != s_hover_dl || dl2 != s_hover_dl2
            || nb != s_hover_net) {
            s_hover_row = row; s_hover_col = col; s_hover_btn = b; s_hover_tab = t; s_hover_dl = dl; s_hover_dl2 = dl2; s_hover_net = nb;
            refresh();
        }
        memset(&tme, 0, sizeof tme);
        tme.cbSize = sizeof tme; tme.dwFlags = TME_LEAVE; tme.hwndTrack = h;
        TrackMouseEvent(&tme);
        return 0;
    }
    case WM_MOUSELEAVE:
        s_hover_row = s_hover_col = s_hover_btn = s_hover_tab = s_hover_net = -1;
        s_hover_dl = s_hover_dl2 = 0;
        refresh();
        return 0;
    case WM_LBUTTONDOWN: case WM_RBUTTONDOWN: {
        int x = GET_X_LPARAM(l), y = GET_Y_LPARAM(l), i;
        const Hit *ht;
        POINT p;
        p.x = x; p.y = y;
        SetFocus(h);
        if (s_listen) { s_listen = 0; status("Cancelled."); }
        if (m == WM_LBUTTONDOWN) {
            for (i = 0; i < PAGE_COUNT; i++)
                if (PtInRect(&s_tab_r[i], p)) { if (i != s_page) set_page(i); return 0; }
            for (i = 0; i < B_COUNT; i++)
                if (PtInRect(&s_btn_r[i], p)) { do_button(h, i); refresh(); return 0; }
            if (PtInRect(&s_dl_r, p) && s_page == PAGE_VIDEO) {
                char dir[MAX_PATH];
                borders_dir(dir, sizeof dir);
                CreateDirectoryA(dir, NULL);
                ShellExecuteA(h, "open", dir, NULL, NULL, SW_SHOWNORMAL);
                status("Put a PNG, JPG or BMP in the borders folder (1920x1080; the game covers the middle 1440). "
                       "Reopen this program to see it.");
                refresh();
                return 0;
            }
            if (PtInRect(&s_dl_r, p)) { tex_job_toggle(h, TJ_TEXTURES); return 0; }
            if (PtInRect(&s_dl2_r, p)) { tex_job_toggle(h, TJ_MOD); return 0; }
            for (i = 0; i < 3; i++)
                if (PtInRect(&s_net_r[i], p)) { net_start(h, i); return 0; }
        }
        ht = hit_at(x, y);
        if (ht) {
            if (ht->kind == H_SLOT) {
                if (m == WM_LBUTTONDOWN) begin_listen(ht->row, ht->col);
                else {
                    s_sel = ht->row; s_sel_col = ht->col;
                    s_key[ht->row][ht->col] = 0;
                    s_dirty = 1;
                    status("Cleared. That action has no key until you set one.");
                }
            } else if (m == WM_LBUTTONDOWN) {
                s_sel = ht->row;
                if (ht->kind == H_PREV || ht->kind == H_NEXT) row_step(s_page, ht->row, ht->kind == H_NEXT ? 1 : -1);
            }
        }
        refresh();
        return 0;
    }
    case WM_KEYDOWN: case WM_SYSKEYDOWN:
        if (s_listen) {
            if (!(l & (1L << 30)))
                assign((int)w);
            refresh();
            return 0;                       /* no beeps, no menu keys, nothing leaks through */
        }
        if (w == VK_ESCAPE) { PostMessageA(h, WM_CLOSE, 0, 0); return 0; }
        if (m == WM_SYSKEYDOWN) break;
        if (w == VK_TAB) { set_page(s_page + ((GetKeyState(VK_SHIFT) & 0x8000) ? -1 : 1)); return 0; }
        if (w == 'S' && (GetKeyState(VK_CONTROL) & 0x8000)) { do_save(); refresh(); return 0; }
        key_nav(h, (int)w);
        refresh();
        return 0;
    case WM_KEYUP: case WM_SYSKEYUP:
        if (s_listen) return 0;
        break;
    case WM_SYSCHAR:
        if (s_listen) return 0;
        break;
    case WM_CHAR:                                /* the Netplay page's address and port */
        if (((s_page == PAGE_NETPLAY && (s_sel == N_ADDR || s_sel == N_PORT)) || (s_page == PAGE_ROOM && s_sel >= 0))
            && !s_listen) {
            int room = s_page == PAGE_ROOM, name = room && s_sel == R_NAME;
            char *t = room ? (name ? s_room_name : s_room_addr) : s_sel == N_ADDR ? s_net_addr : s_net_port;
            size_t n = strlen(t), max = room ? (name ? sizeof s_room_name - 1 : sizeof s_room_addr - 1)
                                             : s_sel == N_ADDR ? sizeof s_net_addr - 1 : 5;
            if (w == '\b') { if (n) t[n - 1] = 0; }
            else if (n < max && (name ? (w >= 32 && w < 127 && w != '=' && w != ',')
                                 : !room && s_sel == N_PORT ? (w >= '0' && w <= '9')
                                 : ((w < 128 && isalnum((int)w)) || w == '.' || w == '-' || w == ':'))) {
                t[n] = (char)w; t[n + 1] = 0;
            } else return 0;
            s_dirty = 1;
            status("Changed. Click Save to keep it; Host and Join save it too.");
            refresh();
        }
        return 0;
    case WM_DPICHANGED: {
        const RECT *r = (const RECT *)l;
        s_scale = HIWORD(w) / 96.0f;
        SetWindowPos(h, NULL, r->left, r->top, r->right - r->left, r->bottom - r->top, SWP_NOZORDER | SWP_NOACTIVATE);
        refresh();
        return 0;
    }
    case WM_TIMER:
        if (w == 7) tex_job_tick(h);
        return 0;
    case WM_CLOSE:
        if ((tj_state(TJ_TEXTURES) == TJ_RUNNING || tj_state(TJ_MOD) == TJ_RUNNING)
            && MessageBoxA(h, "An add-on is still downloading or installing. Close anyway?\n\n"
                              "The download so far is kept; the next run resumes it.", TITLE,
                           MB_YESNO | MB_ICONQUESTION) != IDYES)
            return 0;
        if (s_dirty) {
            int r = MessageBoxA(h, "Save your changes before closing?", TITLE, MB_YESNOCANCEL | MB_ICONQUESTION);
            if (r == IDCANCEL) return 0;
            if (r == IDYES && !do_save()) return 0;
        }
        DestroyWindow(h);
        return 0;
    case WM_DESTROY:
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcA(h, m, w, l);
}

int WINAPI WinMain(HINSTANCE inst, HINSTANCE prev, LPSTR cmd, int show)
{
    WNDCLASSA wc;
    MSG msg;
    RECT r;
    HDC dc;
    DWORD style = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX;
    (void)prev; (void)cmd;

    SetProcessDPIAware();
    dc = GetDC(NULL);
    s_scale = GetDeviceCaps(dc, LOGPIXELSY) / 96.0f;
    ReleaseDC(NULL, dc);
    load_keys();
    load_video();
    load_textures();
    load_mods();
    load_extras();
    load_netplay();
    load_room();
    load_borders();
    s_badge = (HICON)LoadImageA(inst, MAKEINTRESOURCEA(1), IMAGE_ICON, 256, 256, 0);
    memset(&wc, 0, sizeof wc);
    wc.lpfnWndProc = wndproc;
    wc.hInstance = inst;
    wc.hCursor = LoadCursorA(NULL, IDC_ARROW);
    wc.hIcon = LoadIconA(inst, MAKEINTRESOURCEA(1));
    wc.hbrBackground = NULL;
    wc.lpszClassName = "MvC2Config";
    RegisterClassA(&wc);
    SetRect(&r, 0, 0, px(BASE_W), px(BASE_H));
    AdjustWindowRect(&r, style, FALSE);
    if (!CreateWindowExA(0, wc.lpszClassName, TITLE, style, CW_USEDEFAULT, CW_USEDEFAULT,
                         r.right - r.left, r.bottom - r.top, NULL, NULL, inst, NULL))
        return 1;
    ShowWindow(s_main, show);
    while (GetMessageA(&msg, NULL, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageA(&msg);
    }
    return (int)msg.wParam;
}
