/* texture_job.h - download and install an add-on from config.exe or the game's F1 menu: the hi-res texture pack or the
 * Spanish mod. On Windows mvc2_texture_download.exe --install does it, run in the background beside the program
 * (texture_job.c); on Linux and Android the game itself (port/src/texture_job_posix.c). */
#pragma once
#include <stddef.h>

enum { TJ_IDLE, TJ_RUNNING, TJ_DONE, TJ_FAILED, TJ_STOPPED };
enum { TJ_TEXTURES, TJ_MOD, TJ_PACKS };      /* texture_pack; mods\Latino */

/* Start it (no-op while it runs). The helper stops by itself if this program exits; it resumes next time. */
void tj_start(int pack);
/* Ask it to stop; the download made so far is kept. */
void tj_stop(int pack);
int tj_state(int pack);
/* 1: an earlier revision of the pack is installed; tj_start brings this one. */
int tj_update(int pack);
/* 1: some revision of it is installed, by this program or by hand (for the mod; the renderer knows about the textures). */
int tj_there(int pack);
/* For them: the revision the pack's README.txt names, 0 without one. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
static __inline int tj_revision(const char *readme)
{
    char t[200] = "", *q;
    FILE *f = fopen(readme, "rb");
    if (!f) return 0;
    t[fread(t, 1, sizeof t - 1, f)] = 0; fclose(f);
    return (q = strstr(t, "revision ")) != NULL && atoi(q + 9) > 0 ? atoi(q + 9) : 0;
}
/* How big the download is, in MB. */
int tj_mb(int pack);
/* What it is doing, for a line of text: "Downloading 42% (270 / 640 MB, 11.8 MB/s)", "Unpacking 61%",
 * "Installed", "Stopped: run it again to resume", "Failed: <why>". */
void tj_text(int pack, char *out, size_t n);
/* The same while it runs, short: "Downloading 42%", "Checking 80%", "Unpacking 61%", "Installing". */
void tj_short(int pack, char *out, size_t n);
/* 0..1000, or -1 while there is no measure. */
int tj_permille(int pack);
