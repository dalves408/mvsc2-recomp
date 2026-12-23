/* mvc2_buttons.c - each player's Button Config (the game's OPTION > BUTTON CONFIG), kept per player and carried by a
 * room's server so it follows them to whichever seat they play in.
 *
 * The game keeps one config per player (found by changing each line in its menu and reading memory):
 *   0x5E96A0 + 16 * p   the live config: +3 COMMAND (0 NORMAL, 1 LONG), +4..+B the value of each pad button in the
 *                       menu's order X, Y, A, B, White, Black, L, R (one byte each)
 *   0x6538C0 + 16 * p   the options copy (part of the save): u16 per button, in the order X, Y, A, B, L, White, R, Black;
 *                       COMMAND at 0x6538A8 + p
 * sub_001DC490 copies the options into the live config (at start, after the save loads), sub_001DC3D0 the other way
 * (every change in the menu). Play reads the options copy (sub_00015290 turns it into the player's button masks every
 * frame); the menu shows the live one. Both are written here. A value is what the button does, 0-11: see BTN_NAMES (the menu's order). The defaults
 * (0x2E1A90) are X light punch, Y heavy punch, A light kick, B heavy kick, White both punches, Black both kicks, L and R
 * the partners.
 *
 * A config is written as 9 hex digits: the 8 buttons in the menu's order, then COMMAND ("012367450" is the default).
 *
 * Yours is settings.ini [controls] buttons (and buttons_t, when it changed: unix time), set in the F1 menu's CONTROLS tab
 * or by the game's own Button Config for player 1. Playing alone it is player 1's config. In a room the server keeps
 * everyone's (by name, the newest wins: it follows you to another PC) and gives each match the configs of the two
 * players in their seats: the match's games and its spectators get them as --buttons <p1>,<p2> and write them into the
 * live config every frame from the first, the same on every PC, so the match stays in step. A bot (MVC2_BOT,
 * MVC2_BOT_NET) always plays with the defaults: its moves are made for them. */
#include <windows.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

extern ptrdiff_t g_xbox_mem_offset;
extern const char *mvc2_data_dir(void);

#define G8(a)  (*(volatile uint8_t *)((uint8_t *)g_xbox_mem_offset + (uint32_t)(a)))
#define G16(a) (*(volatile uint16_t *)((uint8_t *)g_xbox_mem_offset + (uint32_t)(a)))

#define LIVE      0x5E96A0u     /* + 16 * player */
#define OPT_BTN   0x6538C0u     /* + 16 * player */
#define OPT_CMD   0x6538A8u     /* + player */

const char *const BTN_DEFAULT = "012367450";
/* The live config's byte for each button, in the menu's order, and the options copy's u16 (byte offsets). */
static const uint8_t LIVE_OFF[8] = { 4, 5, 6, 7, 8, 9, 10, 11 };
static const uint8_t OPT_OFF[8]  = { 0, 2, 4, 6, 10, 14, 8, 12 };

static int    s_seats;               /* --buttons given: a room's match (or watching one) */
static uint8_t s_seat[2][9];

static int is_bot(void)
{
    const char *a = getenv("MVC2_BOT"), *b = getenv("MVC2_BOT_NET");
    return (a && atoi(a)) || (b && atoi(b));
}

static void ini_path(char *out, size_t n) { snprintf(out, n, "%s\\settings.ini", mvc2_data_dir()); }

/* "012367450" -> 9 values; 0 if it is not a config. */
int mvc2_buttons_parse(const char *s, uint8_t out[9])
{
    int i;
    if (!s || strlen(s) < 9) return 0;
    for (i = 0; i < 9; i++) {
        char c = s[i];
        int v = c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
        if (v < 0 || v > (i < 8 ? 11 : 1)) return 0;
        out[i] = (uint8_t)v;
    }
    return s[9] == 0 || s[9] == ',';
}

void mvc2_buttons_format(const uint8_t c[9], char out[10])
{
    int i;
    for (i = 0; i < 9; i++) out[i] = "0123456789ab"[c[i] % 12];
    out[9] = 0;
}

/* Yours: the setting, or the defaults. 1 if there is a setting. */
int mvc2_buttons_mine(uint8_t out[9])
{
    char path[MAX_PATH], v[32];
    ini_path(path, sizeof path);
    GetPrivateProfileStringA("controls", "buttons", "", v, sizeof v, path);
    if (mvc2_buttons_parse(v, out)) return 1;
    mvc2_buttons_parse(BTN_DEFAULT, out);
    return 0;
}

long long mvc2_buttons_mine_time(void)
{
    char path[MAX_PATH], v[32];
    ini_path(path, sizeof path);
    GetPrivateProfileStringA("controls", "buttons_t", "0", v, sizeof v, path);
    return _atoi64(v);
}

/* For the room's hello: "buttons=<hex>\nbuttons_t=<t>", "buttons=-" for a bot (the defaults, always), or nothing. */
void mvc2_buttons_hello(char *out, size_t n)
{
    uint8_t c[9];
    char h[10];
    out[0] = 0;
    if (is_bot()) { snprintf(out, n, "\nbuttons=-"); return; }
    if (!mvc2_buttons_mine(c)) return;
    mvc2_buttons_format(c, h);
    snprintf(out, n, "\nbuttons=%s\nbuttons_t=%lld", h, mvc2_buttons_mine_time());
}

static void put_mine(const char *hex, long long t)
{
    char path[MAX_PATH], v[32];
    ini_path(path, sizeof path);
    WritePrivateProfileStringA("controls", "buttons", hex, path);
    snprintf(v, sizeof v, "%lld", t);
    WritePrivateProfileStringA("controls", "buttons_t", v, path);
}

/* The server has a newer one (set on another PC): it is yours from now on. */
void mvc2_buttons_from_server(const char *hex, long long t)
{
    uint8_t c[9];
    if (is_bot() || !mvc2_buttons_parse(hex, c)) return;
    put_mine(hex, t);
    fprintf(stderr, "[BUTTONS] your controls from the room's server: %s\n", hex);
}

static int play_alone(void)
{
    extern int mvc2_net_offline(void);
    return g_xbox_mem_offset && !s_seats && !is_bot() && mvc2_net_offline();
}

static void write_player(int p, const uint8_t c[9])
{
    int i;
    for (i = 0; i < 8; i++) {
        if (G8(LIVE + 16u * p + LIVE_OFF[i]) != c[i]) G8(LIVE + 16u * p + LIVE_OFF[i]) = c[i];
        if (G16(OPT_BTN + 16u * p + OPT_OFF[i]) != c[i]) G16(OPT_BTN + 16u * p + OPT_OFF[i]) = c[i];
    }
    if (G8(LIVE + 16u * p + 3) != c[8]) G8(LIVE + 16u * p + 3) = c[8];
    if (G8(OPT_CMD + p) != c[8]) G8(OPT_CMD + p) = c[8];
}

static void read_player(int p, uint8_t c[9])
{
    int i;
    for (i = 0; i < 8; i++) c[i] = (uint8_t)(G8(LIVE + 16u * p + LIVE_OFF[i]) % 12);
    c[8] = (uint8_t)(G8(LIVE + 16u * p + 3) & 1);
}

/* Yours changed (the CONTROLS tab): kept, sent to the room, and playing alone player 1's at once. */
void mvc2_buttons_set_mine(const uint8_t c[9])
{
    extern void mvc2_room_buttons_changed(const char *hex, long long t);
    char h[10];
    long long t = (long long)time(NULL);
    mvc2_buttons_format(c, h);
    put_mine(h, t);
    if (play_alone()) write_player(0, c);
    mvc2_room_buttons_changed(h, t);
    fprintf(stderr, "[BUTTONS] your controls: %s\n", h);
}

/* --buttons <p1>,<p2>: the match's two configs, by seat. */
void mvc2_buttons_set_seats(const char *arg)
{
    const char *c = arg ? strchr(arg, ',') : NULL;
    if (!c || !mvc2_buttons_parse(arg, s_seat[0]) || !mvc2_buttons_parse(c + 1, s_seat[1])) {
        fprintf(stderr, "[BUTTONS] --buttons %s: not two configs; the game's own\n", arg ? arg : "");
        return;
    }
    s_seats = 1;
    fprintf(stderr, "[BUTTONS] the match's controls: player 1 %.9s, player 2 %.9s\n", arg, c + 1);
}

/* Every frame up to the fight (the pad poll, mvc2_net_pad_hook), on every PC of the match the same: the seats' configs.
 * In the fight they are the game's: a player may change theirs in the pause menu's Button Config, by the inputs every
 * PC gets, so it changes the same everywhere. */
void mvc2_buttons_frame(void)
{
    extern int mvc2_match_on(void);
    if (!s_seats || !g_xbox_mem_offset || mvc2_match_on()) return;
    write_player(0, s_seat[0]);
    write_player(1, s_seat[1]);
}

/* A pause of this PC's player is over (mvc2_netplay.c): Button Config changed there is theirs from now on, in the next
 * matches too. */
void mvc2_buttons_keep(int side)
{
    extern void mvc2_room_buttons_changed(const char *hex, long long t);
    uint8_t c[9];
    char h[10];
    long long t = (long long)time(NULL);
    if (!s_seats || side < 0 || side > 1 || !g_xbox_mem_offset) return;
    read_player(side, c);
    if (!memcmp(c, s_seat[side], 9)) return;
    memcpy(s_seat[side], c, 9);
    mvc2_buttons_format(c, h);
    fprintf(stderr, "[BUTTONS] changed in the pause: %s\n", h);
    if (is_bot()) return;
    put_mine(h, t);
    mvc2_room_buttons_changed(h, t);
}

/* After the game set its defaults or loaded the save (mvc2_vibrate_after_load): playing alone, yours for player 1. */
void mvc2_buttons_after_load(void)
{
    uint8_t c[9];
    if (!play_alone() || !mvc2_buttons_mine(c)) return;
    write_player(0, c);
}

/* The game's own Button Config changed something (mvc2_vibrate_packed): playing alone, player 1's is yours. */
void mvc2_buttons_packed(void)
{
    extern void mvc2_room_buttons_changed(const char *hex, long long t);
    uint8_t c[9], m[9];
    char h[10];
    long long t;
    if (!play_alone()) return;
    read_player(0, c);
    mvc2_buttons_mine(m);
    if (!memcmp(c, m, 9)) return;
    mvc2_buttons_format(c, h);
    t = (long long)time(NULL);
    put_mine(h, t);
    mvc2_room_buttons_changed(h, t);
    fprintf(stderr, "[BUTTONS] your controls (the game's Button Config): %s\n", h);
}
