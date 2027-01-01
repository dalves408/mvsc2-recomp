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

#ifdef MVC2_RELEASE
/* The emulated disk's image files, Partition0.img to Partition5.img: up to 1.1.5 each start made them, 5 GB by their size
 * with nothing of the player's in them (issue #43). The disk is in memory now, and the toolkit removes the ones in the
 * folder in use (xbox_path_init). These are the folders the game used before: under the user profile up to 1.0.2, and
 * "data" beside a game that has RecompLauncher's folder since. */
#ifndef _WIN32
#include <unistd.h>
#endif
static void images_gone(const char *base, const char *rest)
{
    char p[1200];
    int i;
    if (!base || !*base) return;
    for (i = 0; i < 6; i++) {
        if (snprintf(p, sizeof p, "%s%s/Partition%d.img", base, rest, i) >= (int)sizeof p) return;
#ifdef _WIN32
        DeleteFileA(p);
#else
        unlink(p);
#endif
    }
}
void mvc2_old_disk_images(void)
{
    char dir[1024] = "", *s;
#ifdef _WIN32
    if (GetModuleFileNameA(NULL, dir, sizeof dir) && (s = strrchr(dir, '\\')) != NULL) { *s = 0; images_gone(dir, "/data/Partitions"); }
    images_gone(getenv("LOCALAPPDATA"), "/MvC2Recomp/Partitions");
#elif !defined(__ANDROID__)
    const char *ai = getenv("APPIMAGE");
    if (ai && *ai && snprintf(dir, sizeof dir, "%s", ai) < (int)sizeof dir && (s = strrchr(dir, '/')) != NULL) { *s = 0; images_gone(dir, "/MvC2Recomp/data/Partitions"); }
    images_gone(getenv("XDG_DATA_HOME"), "/MvC2Recomp/data/Partitions");
    images_gone(getenv("HOME"), "/.local/share/MvC2Recomp/data/Partitions");
#else
    (void)dir; (void)s;
#endif
}
#endif
