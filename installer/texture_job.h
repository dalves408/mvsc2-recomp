/* texture_job.h - download and install the hi-res texture pack from config.exe or the game's F1 menu
 * (texture_job.c): mvc2_texture_download.exe --install, run in the background beside the program. */
#pragma once
#include <stddef.h>

enum { TJ_IDLE, TJ_RUNNING, TJ_DONE, TJ_FAILED, TJ_STOPPED };

/* Start it (no-op while one runs). The helper stops by itself if this program exits; it resumes next time. */
void tj_start(void);
/* Ask it to stop; the download made so far is kept. */
void tj_stop(void);
int tj_state(void);
/* 1: an earlier revision of the pack is installed; tj_start brings this one. */
int tj_update(void);
/* For it: the pack's README.txt names a revision before this build's. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
static __inline int tj_older_than(const char *readme, const char *rev)
{
    char t[200] = "", *q;
    FILE *f = fopen(readme, "rb");
    if (!f) return 0;
    t[fread(t, 1, sizeof t - 1, f)] = 0; fclose(f);
    return (q = strstr(t, "revision ")) != NULL && atoi(q + 9) > 0 && atoi(q + 9) < atoi(rev);
}
#define tj_older(readme) tj_older_than(readme, TP_REVISION)
/* How big the download is, in MB. */
int tj_mb(void);
/* What it is doing, for a line of text: "Downloading 42% (270 / 640 MB, 11.8 MB/s)", "Unpacking 61%",
 * "Installed", "Stopped: run it again to resume", "Failed: <why>". */
void tj_text(char *out, size_t n);
/* The same while it runs, short: "Downloading 42%", "Checking 80%", "Unpacking 61%", "Installing". */
void tj_short(char *out, size_t n);
/* 0..1000, or -1 while there is no measure. */
int tj_permille(void);
