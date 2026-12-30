/* mvc2_rules.c - "Fight rules": which version of the game a fight plays like: 0 Xbox, 1 arcade, 2 US Dreamcast (the disc
 * tournaments were played on).
 *
 * The setting is settings.ini [game] arcade_rules (config.exe, the F1 menu, RecompLauncher's settings), 0 unless the
 * player changes it. It is read once at start, so a fight never changes its rules half way. In a room the server's
 * arcade_rules setting decides (--rules, mvc2_room.c); in a direct match the two games must agree (mvc2_netplay.c).
 *
 * The hooks are in the generated code (scripts/patch_gen.ps1, "Arcade rules"). What arcade and US Dreamcast both change, the
 * Xbox version's own changes put back:
 *   sub_00138BC0  Juggernaut keeps the attack power of Cyttorak Power-Up when he leaves the screen. The console version
 *                 clears it there; the arcade has no such function.
 *   sub_0009E5D0  the super freeze's count is taken at the start of a frame, not after the fighters have moved: the hits,
 *                 the clock and the effects stay stopped for the freeze's last frame too.
 *   sub_00058C40  a fighter left off screen is held 35 units from the stage's ends, not 51.
 *   sub_000566B0  Servbot's buttons are read during hit stop while he has his armour (King Kobun); the console version
 *                 throws them away.
 * US Dreamcast only:
 *   sub_00163ED0  Captain Commando's kick throw counts button presses for 120 frames, not 60.
 * Arcade only, the changes Capcom made for the later Dreamcast discs, which the console version has too:
 *   sub_0009D5B0  a projectile or other object that is hit is not given the hit's pause.
 *   sub_000FA580, sub_000FA710, sub_000FA7E0, sub_000FA930, sub_000F9500  Cable's Hyper Viper Beam, Psimitar, Viper Beam and
 *                 Crackdown start with the attack number and hit record of what he did before; Crackdown sets its own as
 *                 the rush starts.
 *   sub_0014A9B0  Omega Red's Omega Destroyer on the ground: the same.
 *   sub_0011BA80, sub_0011FAC0  Sakura's delayed and team hypers keep the strength of her last attack.
 *   sub_000A7A20, sub_000A7B90, sub_000A9930  Guile's Somersault Strike keeps the strength it was called with (the blades'
 *                 speed), but never a snapback's 2, which leaves the blades on the screen for good.
 * Not here, on purpose: Captain Commando's kick throw without its time limit (the arcade drains a whole life bar; the
 * tournament version limits it too), Captain America's Final Justice a frame later (a delayed hyper on that frame hangs the
 * opponent in the air until time runs out), and the strength in Captain Commando's delayed hypers (nothing reads it).
 * Not here: Gambit's Cajun Strike leaving the stage after a snapback with the second partner. The arcade has that fault;
 * the console version already sets the strike's strength again at its start (sub_00134060), as tournaments want it. */
#include <windows.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

static int s_active = -1;           /* the rules this run plays by */

static void ini_path(char *out, size_t n)
{
    extern const char *mvc2_data_dir(void);
    snprintf(out, n, "%s\\settings.ini", mvc2_data_dir());
}

/* The saved choice (what the next start will use). */
int mvc2_rules_setting(void)
{
    int v;
    char path[MAX_PATH];
    ini_path(path, sizeof path);
    v = GetPrivateProfileIntA("game", "arcade_rules", 0, path);
    return v >= 0 && v <= 2 ? v : 0;
}

void mvc2_rules_set(int v)
{
    char path[MAX_PATH];
    ini_path(path, sizeof path);
    WritePrivateProfileStringA("game", "arcade_rules", v == 2 ? "2" : v == 1 ? "1" : "0", path);
}

/* A room's match: the room's rule for this run, whatever the setting (before anything reads it). */
void mvc2_rules_force(int v) { s_active = v >= 0 && v <= 2 ? v : 0; }

/* What this run uses (the generated code asks too). */
int mvc2_fight_rules(void)
{
    if (s_active < 0) {
        const char *v = getenv("MVC2_ARCADE_RULES");      /* tests */
        if (v) mvc2_rules_force(atoi(v)); else s_active = mvc2_rules_setting();
    }
    return s_active;
}

int mvc2_arcade_rules(void) { return mvc2_fight_rules() == 1; }

const char *mvc2_rules_name(int v) { return v == 1 ? "Arcade" : v == 2 ? "US Dreamcast" : "Xbox"; }

void mvc2_rules_init(void)
{
    fprintf(stderr, "[RULES] fight rules: %s\n", mvc2_rules_name(mvc2_fight_rules()));
}
