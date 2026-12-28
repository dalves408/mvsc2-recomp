/* mvc2_paths.c - where the game keeps its settings, saves and logs.
 *
 * The player build is portable: everything lives in the "data" folder beside mvc2_recomp.exe (settings.ini,
 * SaveData, Partitions, logs, and the texture pack downloads Setup keeps when asked), so the whole game is one folder
 * that can be moved or deleted, with nothing in the registry or under the user profile. config.exe, installed beside
 * the game, uses the same folder. Under RecompLauncher it is the launcher's folder instead, recompdata beside the game
 * (mvc2_datadir.h); the packages for Linux keep everything there, the game files too (port/src/win_extra.c).
 *
 * Developer builds keep %LOCALAPPDATA%\MvC2Recomp, so test scripts can give each run its own folder through
 * LOCALAPPDATA. */
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#if defined(_WIN32) && defined(MVC2_RELEASE)
#include "mvc2_datadir.h"
#endif

const char *mvc2_data_dir(void)
{
    static char dir[MAX_PATH];
    if (!dir[0]) {
        char *slash;
        /* A server's bots all run from one copy of the game: each has its own folder, above all for netplay_save, which every
         * match empties first. Sharing it, two games starting together met different saves and went out of step. */
        const char *bot = getenv("MVC2_BOT_DIR");
        if (bot && *bot && strlen(bot) < MAX_PATH - 8) {
            snprintf(dir, sizeof dir, "%s\\data", bot);
            CreateDirectoryA(dir, NULL);
            return dir;
        }
#ifdef MVC2_RELEASE
#ifdef _WIN32
        datadir_find(dir, sizeof dir);
#else
        const char *own = getenv("RECOMPLAUNCHER_DATA");
        if (own && *own && strlen(own) < MAX_PATH - 40)
            strcpy(dir, own);
        else if (!GetModuleFileNameA(NULL, dir, MAX_PATH - 8) || (slash = strrchr(dir, '\\')) == NULL)
            strcpy(dir, ".\\data");
        else
            strcpy(slash, "\\data");
#endif
        (void)slash;
#else
        if (GetEnvironmentVariableA("LOCALAPPDATA", dir, MAX_PATH - 20) && dir[0])
            strcat(dir, "\\MvC2Recomp");
        else
            strcpy(dir, ".\\data");
        (void)slash;
#endif
        CreateDirectoryA(dir, NULL);
    }
    return dir;
}
