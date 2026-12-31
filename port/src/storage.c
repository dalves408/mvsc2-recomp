/* storage.c - the big files (game_files, the texture pack) on an SD card, when the player wants that (Android; elsewhere
 * MVC2_CARD is not set). Saves, settings, logs, music and borders stay in the app's own folder: a card that is taken out
 * costs no save. The card's folder comes from GameActivity.card; the player's choice is in settings.ini, [storage]:
 *   card  the folder on the card the files are in; empty: they are with the rest
 *   move  where they are to go (that folder, or "home"), done at the next start (firstrun_posix.c shows it)
 * A move copies, compares each copy with its original, then switches over, and only then deletes the originals: it can end
 * at any point and is made good by the next start. */
#include <windows.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <unistd.h>
#include "storage.h"

extern const char *mvc2_data_dir(void);
static char s_card[900], s_home[900], s_data[900];
static int s_read;
volatile unsigned long long port_storage_done, port_storage_total;
volatile int port_storage_stop;

static const char *ini(void) { static char p[1100]; if (!p[0]) snprintf(p, sizeof p, "%s\\settings.ini", mvc2_data_dir()); return p; }
static void put(const char *key, const char *v) { WritePrivateProfileStringA("storage", key, v && *v ? v : NULL, ini()); }
static void get(const char *key, char *out, size_t n) { GetPrivateProfileStringA("storage", key, "", out, (DWORD)n, ini()); }

static void init(void)
{
    char b[900], *s;
    if (s_read) return;
    s_read = 1;
    GetModuleFileNameA(NULL, b, sizeof b);
    if ((s = strrchr(b, '\\')) != NULL) *s = 0;
    port_path(b, s_home, sizeof s_home);
    port_path(mvc2_data_dir(), s_data, sizeof s_data);
    get("card", s_card, sizeof s_card);
    if (s_card[0]) fprintf(stderr, "[STORAGE] the game files are on the SD card%s\n", port_storage_missing() ? ", which is not there" : "");
}

const char *port_storage_big(void) { init(); return s_card; }
const char *port_storage_card(void) { const char *e = getenv("MVC2_CARD"); return e ? e : ""; }
const char *port_storage_home(void) { init(); return s_home; }

int port_storage_has_game(const char *dir)
{
    char p[1000];
    struct stat st;
    snprintf(p, sizeof p, "%s/game_files/default.xbe", dir);
    return !stat(p, &st) && st.st_size > 0;
}
int port_storage_missing(void) { init(); return s_card[0] && !port_storage_has_game(s_card); }

void port_storage_use(const char *card)
{
    init();
    snprintf(s_card, sizeof s_card, "%s", card);
    put("card", s_card);
}

void port_storage_ask_move(void) { init(); put("move", s_card[0] ? "home" : port_storage_card()); }
void port_storage_no_move(void) { put("move", NULL); }
int port_storage_moving(void) { char t[900]; get("move", t, sizeof t); return t[0] != 0; }
int port_storage_to_card(void) { char t[900]; get("move", t, sizeof t); return t[0] && strcmp(t, "home"); }

unsigned long long port_storage_free(const char *dir)
{
    struct statvfs v;
    return statvfs(dir, &v) ? 0 : (unsigned long long)v.f_bavail * v.f_frsize;
}

/* ---- the move ------------------------------------------------------------------------------------ */

static const char *const ITEM[] = { "game_files", "texture_pack", "Downloads" };
#define ITEMS 3
/* card: "": at home, where the last two are in the data folder */
static void item(const char *card, int i, char *out, size_t n) { snprintf(out, n, "%s/%s", card[0] ? card : i ? s_data : s_home, ITEM[i]); }

static int count(const char *dir, unsigned long long *bytes, unsigned *files)
{
    struct dirent *e;
    struct stat st;
    char p[1300];
    DIR *d = opendir(dir);
    int ok = 1;
    if (!d) return errno == ENOENT;
    while (ok && (e = readdir(d)) != NULL) {
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
        if (snprintf(p, sizeof p, "%s/%s", dir, e->d_name) >= (int)sizeof p || stat(p, &st)) { ok = 0; break; }
        if (S_ISDIR(st.st_mode)) ok = count(p, bytes, files);
        else { *bytes += (unsigned long long)st.st_size; ++*files; }
    }
    closedir(d);
    return ok;
}

static ssize_t fill(int f, char *b, size_t n)
{
    size_t k = 0;
    ssize_t r;
    while (k < n && (r = read(f, b + k, n - k)) != 0) { if (r < 0) { if (errno == EINTR) continue; return -1; } k += (size_t)r; }
    return (ssize_t)k;
}

/* One file, then both read again: what a worn card made of it shows here, while the original is still there. */
static int copy_file(const char *from, const char *to)
{
    static char a[1 << 18], b[1 << 18];
    int in = open(from, O_RDONLY | O_CLOEXEC), out, r = 0;
    ssize_t n = 0, w, k;
    if (in < 0) return PORT_MOVE_READ;
    if ((out = open(to, O_RDWR | O_CREAT | O_TRUNC | O_CLOEXEC, 0644)) < 0) { close(in); return PORT_MOVE_WRITE; }
    while (!r && (n = fill(in, a, sizeof a)) > 0) {
        for (k = 0; k < n && !r; k += w) if ((w = write(out, a + k, (size_t)(n - k))) <= 0) { if (w < 0 && errno == EINTR) w = 0; else r = errno == ENOSPC ? PORT_MOVE_FULL : PORT_MOVE_WRITE; }
        port_storage_done += (unsigned long long)n;
        if (port_storage_stop) r = PORT_MOVE_STOPPED;
    }
    if (!r && n < 0) r = PORT_MOVE_READ;
    if (!r && fsync(out)) r = PORT_MOVE_WRITE;
    if (!r) {
        posix_fadvise(out, 0, 0, POSIX_FADV_DONTNEED);
        if (lseek(in, 0, SEEK_SET) || lseek(out, 0, SEEK_SET)) r = PORT_MOVE_READ;
        while (!r) {
            n = fill(in, a, sizeof a); k = fill(out, b, sizeof b);
            if (n < 0) r = PORT_MOVE_READ;
            else if (n != k || memcmp(a, b, (size_t)n)) r = PORT_MOVE_DIFFERS;
            else if (!n) break;
            else port_storage_done += (unsigned long long)n;
            if (port_storage_stop) r = PORT_MOVE_STOPPED;
        }
    }
    if (close(out) && !r) r = PORT_MOVE_WRITE;
    close(in);
    return r;
}

static int copy_tree(const char *from, const char *to)
{
    struct dirent *e;
    struct stat st;
    char a[1300], b[1300];
    DIR *d = opendir(from);
    int r = 0;
    if (!d) return PORT_MOVE_READ;
    if (mkdir(to, 0755) && errno != EEXIST) { closedir(d); return PORT_MOVE_WRITE; }
    while (!r && (e = readdir(d)) != NULL) {
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
        if (snprintf(a, sizeof a, "%s/%s", from, e->d_name) >= (int)sizeof a || snprintf(b, sizeof b, "%s/%s", to, e->d_name) >= (int)sizeof b || stat(a, &st)) r = PORT_MOVE_READ;
        else r = S_ISDIR(st.st_mode) ? copy_tree(a, b) : copy_file(a, b);
    }
    closedir(d);
    return r;
}

int port_storage_move(void)
{
    char goal[900], from[1000], to[1000], stage[1010];
    const char *was;
    struct stat st;
    unsigned long long bytes = 0;
    unsigned files = 0;
    int i, r = 0;
    init();
    get("move", goal, sizeof goal);
    if (!goal[0]) return 0;
    if (!strcmp(goal, "home")) goal[0] = 0;
    port_storage_done = port_storage_total = 0; port_storage_stop = 0;
    if (strcmp(goal, s_card)) {
        was = s_card;
        if (!port_storage_has_game(was[0] ? was : s_home)) return PORT_MOVE_READ;
        if (goal[0] && stat(goal, &st)) return PORT_MOVE_NO_CARD;
        for (i = 0; i < ITEMS; i++) {                   /* what an earlier try left */
            item(goal, i, to, sizeof to); snprintf(stage, sizeof stage, "%s.stage", to); port_rmtree(stage);
            item(was, i, from, sizeof from);
            if (!count(from, &bytes, &files)) return PORT_MOVE_READ;
        }
        port_storage_total = bytes * 2;                 /* copied, then compared */
        if (port_storage_free(goal[0] ? goal : s_data) < bytes + files * (128ull << 10) + (64ull << 20)) return PORT_MOVE_FULL;     /* cards give space out in big pieces */
        fprintf(stderr, "[STORAGE] moving %u files, %llu MB, to %s\n", files, bytes >> 20, goal[0] ? "the SD card" : "built-in storage");
        for (i = 0; i < ITEMS && !r; i++) {
            item(was, i, from, sizeof from);
            if (stat(from, &st)) continue;
            item(goal, i, to, sizeof to); snprintf(stage, sizeof stage, "%s.stage", to);
            r = copy_tree(from, stage);
        }
        for (i = 0; i < ITEMS && !r; i++) {
            item(goal, i, to, sizeof to); snprintf(stage, sizeof stage, "%s.stage", to);
            if (stat(stage, &st)) continue;
            port_rmtree(to);
            if (rename(stage, to)) r = PORT_MOVE_WRITE;
        }
        if (r) {
            for (i = 0; i < ITEMS; i++) { item(goal, i, to, sizeof to); snprintf(stage, sizeof stage, "%s.stage", to); port_rmtree(stage); }
            fprintf(stderr, "[STORAGE] not moved: %d (errno %d)\n", r, errno);
            return r;
        }
        sync();
        put("left", s_card[0] ? s_card : "home");
        port_storage_use(goal);
    }
    get("left", from, sizeof from);                     /* the originals; again here when the last start ended in between */
    if (from[0]) {
        char old[900];
        snprintf(old, sizeof old, "%s", strcmp(from, "home") ? from : "");
        if (strcmp(old, s_card) && port_storage_has_game(s_card[0] ? s_card : s_home))
            for (i = 0; i < ITEMS; i++) { item(old, i, to, sizeof to); port_rmtree(to); }
        put("left", NULL);
    }
    port_storage_no_move();
    fprintf(stderr, "[STORAGE] moved\n");
    return 0;
}
