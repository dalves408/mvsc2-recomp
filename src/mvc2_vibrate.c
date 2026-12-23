/* mvc2_vibrate.c - the game's VIBRATE switch kept between runs, and strong rumble.
 *
 * VIBRATE (Button Config, per player) lives in two places (found by toggling it and comparing memory):
 *   0x5E96A2 + 16 * player   the live flag, one byte per player (P1, P2)
 *   0x6538A6                 the options copy, bit n = player n; part of the game's save
 * sub_001DC3D0 packs the live flags into the options byte; the game calls it on every toggle and when the menu closes,
 * never at start. The game only writes its save at certain points, and Button Config from the pause menu is not one,
 * so a switch made there was gone the next time. Here every pack is remembered in settings.ini [input] vibrate (the
 * mask), and the after-load hooks (the same ones as Unlock everything) put it back over the game's defaults or save.
 * With no setting yet the game's own value stands (off).
 *
 * In an online match the game's own switch is on for both players on every PC, whatever they have set: it is part of the
 * match's state, and two players who had it differently were called out of sync (the switch itself, the requests for
 * rumble at each hit, the ON or OFF drawn in Button Config). This PC's setting (player 1's) decides where the rumble goes
 * out instead (mvc2_vibrate_out, from the game's one place for it, sub_001F61A0): its own player's, to its first pad. A
 * change in the pause's Button Config is this player's setting from then on.
 *
 * Strong rumble (settings.ini [input] rumble_strong, default on): the game drives mostly the Duke's big motor (65535 /
 * 257 on a heavy hit), which feels faint on a modern pad; with it on both motors run at the stronger level
 * (xbox_InputSetRumbleStrong in the toolkit, patch 0028). It applies at once.
 *
 * Shortest rumble (settings.ini [input] rumble_min_ms, default 250, no menu): every hit's rumble is one report long
 * (one frame on, then off), over before a modern pad's motor spins up, so light hits were not felt at all. A stop that
 * comes sooner than this is held to it at the hit's level (toolkit patch 0029; NHL Hitz Pro needed the same). */
#include <windows.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

extern ptrdiff_t g_xbox_mem_offset;
extern const char *mvc2_data_dir(void);
extern int mvc2_net_seat(void);          /* -1 not an online match, 0 or 1 this PC's player, 2 a spectator */
extern void xbox_InputSetRumbleStrong(int on);
extern void xbox_InputSetRumbleMinMs(int ms);

#define G8(a) (*(volatile uint8_t *)((uint8_t *)g_xbox_mem_offset + (uint32_t)(a)))

#define VIB_LIVE  0x5E96A2u     /* + 16 * player */
#define VIB_MASK  0x6538A6u
#define PLAYERS   2

static int s_saved = -2;        /* the mask in settings.ini; -1 none, -2 not read yet */

static void ini_path(char *out, size_t n)
{
    snprintf(out, n, "%s\\settings.ini", mvc2_data_dir());
}

static int saved_mask(void)
{
    if (s_saved == -2) {
        char path[MAX_PATH];
        ini_path(path, sizeof path);
        s_saved = GetPrivateProfileIntA("input", "vibrate", -1, path);
        if (s_saved < -1 || s_saved > 3)
            s_saved = -1;
    }
    return s_saved;
}

/* After the game has set its defaults, and again after it loaded the save. */
void mvc2_vibrate_after_load(void)
{
    static int s_logged = -1;
    int m = saved_mask(), p, live;
    if (!g_xbox_mem_offset)
        return;
    if (mvc2_net_seat() >= 0) m = 3;
    if (m >= 0) {
        G8(VIB_MASK) = (uint8_t)((G8(VIB_MASK) & ~3u) | (unsigned)m);
        for (p = 0; p < PLAYERS; p++)
            G8(VIB_LIVE + 16u * p) = (uint8_t)((m >> p) & 1);
    }
    /* What the game will actually use (its default or save, or the setting above): a report of no rumble starts here. */
    { extern void mvc2_buttons_after_load(void); mvc2_buttons_after_load(); }   /* your Button Config (mvc2_buttons.c) */
    live = (G8(VIB_LIVE) ? 1 : 0) | (G8(VIB_LIVE + 16u) ? 2 : 0);
    if (live != s_logged) {
        s_logged = live;
        fprintf(stderr, "[VIBRATE] in the game: P1 %s, P2 %s\n", (live & 1) ? "on" : "off", (live & 2) ? "on" : "off");
    }
}

/* The game just packed the live flags (a toggle in Button Config, or leaving it). */
void mvc2_vibrate_packed(void)
{
    int m;
    char path[MAX_PATH], v[4];
    if (!g_xbox_mem_offset)
        return;
    { extern void mvc2_buttons_packed(void); mvc2_buttons_packed(); }           /* your Button Config (mvc2_buttons.c) */
    m = G8(VIB_MASK) & 3;
    if (mvc2_net_seat() >= 0) {              /* only what this player changed there */
        static int was = 1;
        int seat = mvc2_net_seat(), on = seat < 2 ? (m >> seat) & 1 : was;
        if (on == was) return;
        was = on;
        m = ((saved_mask() < 0 ? 0 : saved_mask()) & ~1) | on;
    }
    if (m == saved_mask())
        return;
    ini_path(path, sizeof path);
    snprintf(v, sizeof v, "%d", m);
    WritePrivateProfileStringA("input", "vibrate", v, path);
    s_saved = m;
    fprintf(stderr, "[VIBRATE] P1 %s, P2 %s (kept for the next start)\n", (m & 1) ? "on" : "off", (m & 2) ? "on" : "off");
}

/* The game sends rumble to a pad: the pad it goes to, or -1 for none. */
int mvc2_vibrate_out(uint32_t pad)
{
    static uint32_t in[2], out;                 /* MVC2_VIB_LOG=1 (tests): how many came and went out */
    int seat = mvc2_net_seat(), to;
    if (seat < 0) return (int)pad;
    to = seat == (int)pad && saved_mask() > 0 && (saved_mask() & 1) ? 0 : -1;
    in[pad & 1]++; out += to >= 0;
    if ((in[0] + in[1]) % 20 == 0 && getenv("MVC2_VIB_LOG")) fprintf(stderr, "[VIBRATE] seat %d: asked P1 %u P2 %u, sent %u\n", seat, in[0], in[1], out);
    return to;
}

int mvc2_rumble_strong_setting(void)
{
    char path[MAX_PATH];
    ini_path(path, sizeof path);
    return GetPrivateProfileIntA("input", "rumble_strong", 1, path) != 0;
}

void mvc2_rumble_strong_set(int on)
{
    char path[MAX_PATH];
    ini_path(path, sizeof path);
    WritePrivateProfileStringA("input", "rumble_strong", on ? "1" : "0", path);
    xbox_InputSetRumbleStrong(on);
}

void mvc2_vibrate_init(void)
{
    int m = saved_mask(), strong = mvc2_rumble_strong_setting(), min_ms;
    char path[MAX_PATH];
    ini_path(path, sizeof path);
    min_ms = (int)GetPrivateProfileIntA("input", "rumble_min_ms", 250, path);
    if (min_ms < 0 || min_ms > 2000)
        min_ms = 250;
    xbox_InputSetRumbleStrong(strong);
    xbox_InputSetRumbleMinMs(min_ms);
    if (m < 0)
        fprintf(stderr, "[VIBRATE] vibrate: game default, strong rumble %s, shortest rumble %d ms\n",
                strong ? "on" : "off", min_ms);
    else
        fprintf(stderr, "[VIBRATE] vibrate: P1 %s, P2 %s, strong rumble %s, shortest rumble %d ms\n",
                (m & 1) ? "on" : "off", (m & 2) ? "on" : "off", strong ? "on" : "off", min_ms);
}
