/* mvc2_datadir.h - which folder the player build keeps its settings, saves and logs in (the game and config.exe).
 *
 * RecompLauncher gives a folder of its own, <game>\recompdata (RECOMPLAUNCHER_DATA); started another way, a game that has
 * one uses it too, so there is one set of saves. Without it: "data" beside the program.
 *
 * Up to 1.1.2 the launcher's players had everything in "data". The first start with recompdata brings the saves (unless
 * some are there already, put back by the launcher) and the settings over. "data" is left as it was. */
#ifndef MVC2_DATADIR_H
#define MVC2_DATADIR_H
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define DATADIR_MOVED "moved_from_data.txt"

/* Files copied from a folder and the folders in it; -1: one could not be. */
static int datadir_copy(const char *from, const char *to)
{
    WIN32_FIND_DATAA fd;
    char a[MAX_PATH], b[MAX_PATH];
    HANDLE h;
    int n = 0;
    if (!CreateDirectoryA(to, NULL) && GetLastError() != ERROR_ALREADY_EXISTS) return -1;
    if (snprintf(a, sizeof a, "%s\\*", from) >= (int)sizeof a || (h = FindFirstFileA(a, &fd)) == INVALID_HANDLE_VALUE) return -1;
    do {
        if (!strcmp(fd.cFileName, ".") || !strcmp(fd.cFileName, "..")) continue;
        if (snprintf(a, sizeof a, "%s\\%s", from, fd.cFileName) >= (int)sizeof a || snprintf(b, sizeof b, "%s\\%s", to, fd.cFileName) >= (int)sizeof b) { n = -1; break; }
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
            int k = datadir_copy(a, b);
            if (k < 0) { n = -1; break; }
            n += k;
        } else if (CopyFileA(a, b, FALSE)) n++;
        else { n = -1; break; }
    } while (FindNextFileA(h, &fd));
    FindClose(h);
    return n;
}

/* 1: there is a file in it, at any depth */
static int datadir_has_files(const char *dir)
{
    WIN32_FIND_DATAA fd;
    char a[MAX_PATH];
    HANDLE h;
    int found = 0;
    if (snprintf(a, sizeof a, "%s\\*", dir) >= (int)sizeof a || (h = FindFirstFileA(a, &fd)) == INVALID_HANDLE_VALUE) return 0;
    do {
        if (!strcmp(fd.cFileName, ".") || !strcmp(fd.cFileName, "..")) continue;
        if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) found = 1;
        else if (snprintf(a, sizeof a, "%s\\%s", dir, fd.cFileName) < (int)sizeof a) found = datadir_has_files(a);
    } while (!found && FindNextFileA(h, &fd));
    FindClose(h);
    return found;
}

static void datadir_bring_over(const char *old, const char *dir)
{
    char a[MAX_PATH], b[MAX_PATH], mark[MAX_PATH];
    int ok = 1;
    FILE *f;
    if (GetFileAttributesA(old) == INVALID_FILE_ATTRIBUTES) return;
    if (snprintf(mark, sizeof mark, "%s\\" DATADIR_MOVED, dir) >= (int)sizeof mark || GetFileAttributesA(mark) != INVALID_FILE_ATTRIBUTES) return;
    snprintf(a, sizeof a, "%s\\SaveData", old);
    snprintf(b, sizeof b, "%s\\SaveData", dir);
    /* a copy cut short is done again: until the mark is written, what is there came from here */
    snprintf(mark, sizeof mark, "%s\\" DATADIR_MOVED ".part", dir);
    if (datadir_has_files(a) && (!datadir_has_files(b) || GetFileAttributesA(mark) != INVALID_FILE_ATTRIBUTES)) {
        if ((f = fopen(mark, "w")) != NULL) fclose(f);
        ok = datadir_copy(a, b) >= 0;
    }
    snprintf(a, sizeof a, "%s\\settings.ini", old);
    snprintf(b, sizeof b, "%s\\settings.ini", dir);     /* over the launcher's new one, which holds only the defaults */
    if (ok && GetFileAttributesA(a) != INVALID_FILE_ATTRIBUTES && !CopyFileA(a, b, FALSE)) ok = 0;
    if (!ok) return;                                    /* tried again at the next start */
    DeleteFileA(mark);
    snprintf(mark, sizeof mark, "%s\\" DATADIR_MOVED, dir);
    if ((f = fopen(mark, "w")) != NULL) {
        fputs("Your saves and settings were copied here from the \"data\" folder beside the game, where they were up to version 1.1.2.\n"
              "The game no longer uses the ones in \"data\". Keep this file: without it they would be copied again.\n", f);
        fclose(f);
    }
}

/* The folder, made when it is not there. */
static void datadir_find(char *dir, size_t n)
{
    char base[MAX_PATH], old[MAX_PATH], *s;
    const char *e = getenv("RECOMPLAUNCHER_DATA");
    if (!GetModuleFileNameA(NULL, base, MAX_PATH - 32) || (s = strrchr(base, '\\')) == NULL) strcpy(base, ".");
    else *s = 0;
    snprintf(old, sizeof old, "%s\\data", base);
    if (e && *e && strlen(e) < MAX_PATH - 40) {
        snprintf(dir, n, "%s", e);
        for (s = dir; *s; s++) if (*s == '/') *s = '\\';
        while (s > dir + 3 && s[-1] == '\\') *--s = 0;
    } else {
        snprintf(dir, n, "%s\\recompdata", base);
        if (GetFileAttributesA(dir) == INVALID_FILE_ATTRIBUTES) { snprintf(dir, n, "%s", old); CreateDirectoryA(dir, NULL); return; }
    }
    CreateDirectoryA(dir, NULL);
    datadir_bring_over(old, dir);
}
#endif
