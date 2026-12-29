/* mvc2_rules.c - "Arcade rules": the Xbox version's own changes to the fight put back to the arcade game's, as the
 * tournament standard has them.
 *
 * The switch is settings.ini [game] arcade_rules (config.exe, the F1 menu, RecompLauncher's settings), off unless the
 * player turns it on. It is read once at start, so a fight never changes its rules half way. In a room the server's
 * arcade_rules setting decides (--rules, mvc2_room.c); in a direct match the two games must agree (mvc2_netplay.c).
 *
 * What it changes (the hooks are in the generated code, scripts/patch_gen.ps1, "Arcade rules"):
 *   sub_00138BC0  Juggernaut keeps the attack power of Cyttorak Power-Up when he leaves the screen. The console version
 *                 clears it there; the arcade has no such function.
 *   sub_0009E5D0  the super freeze's count is taken at the start of a frame, not after the fighters have moved: the hits,
 *                 the clock and the effects stay stopped for the freeze's last frame too.
 *   sub_00058C40  a fighter left off screen is held 35 units from the stage's ends, not 51.
 *   sub_000566B0  Servbot's buttons are read during hit stop while he has his armour (King Kobun); the console version
 *                 throws them away.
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
    char path[MAX_PATH];
    ini_path(path, sizeof path);
    return GetPrivateProfileIntA("game", "arcade_rules", 0, path) != 0;
}

void mvc2_rules_set(int on)
{
    char path[MAX_PATH];
    ini_path(path, sizeof path);
    WritePrivateProfileStringA("game", "arcade_rules", on ? "1" : "0", path);
}

/* A room's match: the room's rule for this run, whatever the setting (before anything reads it). */
void mvc2_rules_force(int on) { s_active = on != 0; }

/* What this run uses (the generated code asks too). */
int mvc2_arcade_rules(void)
{
    if (s_active < 0) {
        const char *v = getenv("MVC2_ARCADE_RULES");      /* tests */
        s_active = v ? atoi(v) != 0 : mvc2_rules_setting();
    }
    return s_active;
}

void mvc2_rules_init(void)
{
    fprintf(stderr, "[RULES] arcade rules: %s\n", mvc2_arcade_rules() ? "on" : "off");
}
