/* diag_posix.c - what a player's problem report needs, on Linux and Android (src/mvc2_diag.c is Windows'): the player
 * build's log file (data/logs/mvc2-<date>-<time>.log, the last 20 runs, 60 MB at most, the home folder and user name left
 * out), the [BUILD] line, and the freeze report: every thread's frames when no frame came for 10 s. [CRASH]: main_posix.c. */
#include <windows.h>
#include <dirent.h>
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <sys/utsname.h>
#include <time.h>
#include <unistd.h>
#include "mvc2_diag.h"
#include "render_gpu.h"

#ifndef MVC2_VERSION
#define MVC2_VERSION "dev"
#endif
#define LOG_KEEP 20
#define LOG_ALL  (60u << 20)
#define LOG_CAP  (20u << 20)

static int s_file = -1, s_orig = -1, s_rd = -1;
static volatile int s_busy;
static size_t s_bytes;
static char s_home[512], s_user[128];

static void out(const char *p, size_t n)
{
    static int capped;
    if (s_orig >= 0 && write(s_orig, p, n) < 0) s_orig = -1;
    if (s_file < 0) return;
    if (s_bytes > LOG_CAP && !strstr(p, "[CRASH]") && !strstr(p, "[FREEZE]") && !strstr(p, "[WHERE]") && !strstr(p, "ERROR")) {
        static const char note[] = "[LOG] this log reached 20 MB: from here on only reports and errors are kept\n";
        if (!capped) { capped = 1; if (write(s_file, note, sizeof note - 1) < 0) return; }
        return;
    }
    if (write(s_file, p, n) > 0) s_bytes += n;
}

static void emit(const char *l)             /* one line, without who the player is */
{
    char b[8600];
    size_t o = 0, hn = strlen(s_home), un = strlen(s_user);
    while (*l && o + 24 < sizeof b) {
        if (hn > 3 && !strncmp(l, s_home, hn)) { b[o++] = '~'; l += hn; continue; }
        if (un > 1 && *l == '/' && !strncmp(l + 1, s_user, un) && l[1 + un] == '/') { memcpy(b + o, "/<user>", 7); o += 7; l += 1 + un; continue; }
        b[o++] = *l++;
    }
    b[o] = 0;
    out(b, o);
}

static void *copy_out(void *u)
{
    static char buf[65536], line[8192];
    size_t n = 0;
    (void)u;
    for (;;) {
        struct pollfd p = { s_rd, POLLIN, 0 };
        ssize_t got, i;
        if (poll(&p, 1, 200) <= 0) { if (n) { line[n] = 0; emit(line); n = 0; } s_busy = 0; continue; }
        s_busy = 1;
        if ((got = read(s_rd, buf, sizeof buf)) <= 0) return NULL;
        for (i = 0; i < got; i++) { if (buf[i]) line[n++] = buf[i]; if (buf[i] == '\n' || n == sizeof line - 1) { line[n] = 0; emit(line); n = 0; } }
    }
}

static int by_name(const void *a, const void *b) { return strcmp((const char *)a, (const char *)b); }
static void prune(const char *dir)
{
    static char names[256][64];
    char p[1200];
    struct stat st;
    struct dirent *e;
    uint64_t all = 0;
    int n = 0, i;
    DIR *d = opendir(dir);
    if (!d) return;
    while ((e = readdir(d)) != NULL) if (n < 256 && !strncmp(e->d_name, "mvc2-", 5) && strlen(e->d_name) < 64) strcpy(names[n++], e->d_name);
    closedir(d);
    qsort(names, (size_t)n, 64, by_name);           /* the names are dates */
    for (i = n - 1; i >= 0; i--) {
        snprintf(p, sizeof p, "%s/%s", dir, names[i]);
        if (stat(p, &st)) continue;
        all += (uint64_t)st.st_size;
        if (n - i > LOG_KEEP - 1 || all > LOG_ALL) if (time(NULL) - st.st_mtime > 120) unlink(p);       /* not one still being written */
    }
}

void mvc2_diag_log_start(const char *data_dir)
{
    char dir[1100], p[1200];
    const char *h = getenv("HOME"), *u = getenv("USER");
    time_t now = time(NULL);
    struct tm t;
    pthread_t th;
    int fd[2], k;
    snprintf(s_home, sizeof s_home, "%s", h ? h : ""); snprintf(s_user, sizeof s_user, "%s", u ? u : "");
    port_path(data_dir, dir, sizeof dir - 8); strcat(dir, "/logs");
    mkdir(dir, 0755);
    prune(dir);
    localtime_r(&now, &t);
    for (k = 1; k < 10 && s_file < 0; k++) {        /* a room's window and its game can start in the same second */
        size_t n = (size_t)snprintf(p, sizeof p, "%s/mvc2-%04d%02d%02d-%02d%02d%02d", dir, t.tm_year + 1900, t.tm_mon + 1, t.tm_mday, t.tm_hour, t.tm_min, t.tm_sec);
        snprintf(p + n, sizeof p - n, k > 1 ? "-%d.log" : ".log", k);
        s_file = open(p, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0644);
    }
    s_orig = fcntl(2, F_DUPFD_CLOEXEC, 3);
    if (pipe2(fd, O_CLOEXEC)) return;
    s_rd = fd[0];
    if (pthread_create(&th, NULL, copy_out, NULL)) { close(fd[0]); close(fd[1]); return; }
    pthread_detach(th);
    fflush(stdout); fflush(stderr);
    dup2(fd[1], 1); dup2(fd[1], 2);
    close(fd[1]);
}

void mvc2_diag_flush(void)
{
    int i, n;
    fflush(stderr);
    for (i = 0; s_rd >= 0 && i < 50; i++) {         /* half a second at most */
        if (!ioctl(s_rd, FIONREAD, &n) && !n && !s_busy) break;
        usleep(10000);
    }
    if (s_file >= 0) fdatasync(s_file);
}

static void first_line(const char *file, const char *key, char *o, size_t n)       /* "key: value" or key=value */
{
    char l[400], *v;
    FILE *f = fopen(file, "r");
    if (!f) return;
    while (fgets(l, sizeof l, f)) if (!strncmp(l, key, strlen(key)) && (v = strpbrk(l, ":=")) != NULL) {
        v += strspn(v, ":= \t\""); v[strcspn(v, "\"\n")] = 0;
        snprintf(o, n, "%s", v);
        break;
    }
    fclose(f);
}

void mvc2_diag_build_line(void)
{
    extern unsigned mvc2_net_build_id(void);
    char os[160] = "", cpu[160] = "", mem[64] = "0";
    struct utsname u;
    memset(&u, 0, sizeof u);
    uname(&u);
    first_line("/etc/os-release", "PRETTY_NAME", os, sizeof os);
    first_line("/proc/cpuinfo", "model name", cpu, sizeof cpu);
    if (!cpu[0]) first_line("/proc/cpuinfo", "Hardware", cpu, sizeof cpu);
    first_line("/proc/meminfo", "MemTotal", mem, sizeof mem);
    fprintf(stderr, "[BUILD] mvc2_recomp %s, build %08x | %s, %s %s %s | %s, %ld CPUs | %ld GB%s%s\n", MVC2_VERSION, mvc2_net_build_id(), os[0] ? os : "Linux", u.sysname, u.release, u.machine,
            cpu[0] ? cpu : "?", sysconf(_SC_NPROCESSORS_ONLN), (atol(mem) + (1 << 19)) >> 20, getenv("APPIMAGE") ? " | AppImage" : "", getenv("SteamDeck") ? " | Steam Deck" : "");
}

void mvc2_diag_install_crash_filter(void) { extern void port_crash_reports(void); port_crash_reports(); }

/* ---- the freeze report --------------------------------------------------------------------------- */
static unsigned s_secs;
static void *watch(void *u)
{
    extern int mvc2_overlay_active(void), port_window_background(void);
    extern void port_dump_threads(void);
    extern void mvc2_overlay_log_video(const char *why);
    uint32_t last = 0;
    unsigned still = 0, said = 0;
    (void)u;
    for (;;) {
        uint32_t f = port_gpu_flips();
        sleep(1);
        if (f != last || !f || mvc2_overlay_active() || port_window_background()) {
            if (said) fprintf(stderr, "[FREEZE] frames move again after %u s\n", still);
            if (!last && f) mvc2_overlay_log_video("the game is up");
            last = f; still = said = 0;
            continue;
        }
        still++;
        if (still == s_secs || still == s_secs + 20) {
            fprintf(stderr, "[FREEZE] no frame for %u s (frame %u)\n", still, f);
            port_dump_threads();
            mvc2_diag_flush();
            said = 1;
        }
    }
    return NULL;
}
void mvc2_diag_start(unsigned secs, int verbose)
{
    pthread_t t;
    (void)verbose;
    s_secs = secs;
    if (!pthread_create(&t, NULL, watch, NULL)) pthread_detach(t);
}
