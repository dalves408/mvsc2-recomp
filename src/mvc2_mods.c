/* mvc2_mods.c - mods: other voices, pictures and menu words in place of the game's, from a folder in "mods" beside the game.
 *
 * mods\<any name>\ holds, in any subfolders:
 *   <entry>.WPX, <entry>TEX.BIN   a file of AFS01.AFS (voices, announcer) or afs02.afs (pictures), by its name there
 *   AFS01.AFS, afs02.afs          or a whole modded archive: the entries above are taken from it
 *   text.txt                      menu words, a line each: ORIGINAL = REPLACEMENT
 *   mod.ini                       [mod] name=, author= (optional)
 * One mod is used at a time: settings.ini [game] mod=<folder>, empty for none, not there: the first one found. It is
 * read once at start. The files on disk are never changed: the game is served a private copy of the archive
 * (xbox_FileReplace, as custom music is), of which only the changed pages take memory.
 *
 * Online, both players compute the same fight whatever mod either has, so a mod may change nothing a fight is made of:
 * only sound banks whose table (the samples' number, places and lengths) is the original's, and texture files of the
 * original's size. Everything else is left out, and the log says so. The menu words are for playing offline: the game
 * writes them into the memory that two games compare (mvc2_netplay.c), which would look like a match out of sync. */
#include <windows.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>
#ifndef _WIN32
#include <fcntl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

extern int xbox_FileReplace(const char *path, const void *data, unsigned long long size);
extern const char *mvc2_data_dir(void);
extern int mvc2_net_seat(void), mvc2_room_active(void);       /* in an online match, playing or watching; in a room */
extern ptrdiff_t g_xbox_mem_offset;

#define MAX_MODS    32
#define NAME        64
#define DEPTH       5                       /* an unpacked zip may have a few folders around the files */
#define TEXT_LO     0x2CDC00u               /* the menu's words in the game's constants */
#define TEXT_HI     0x2CFD00u

static struct { char dir[NAME], name[NAME]; } s_mod[MAX_MODS];
static int s_n;
static DWORD s_scanned;
static char s_active[NAME];                 /* the folder this run uses; "" none */
static struct { const char *file; uint8_t *d; size_t n; int changed; } s_afs[2] = { { "AFS01.AFS" }, { "afs02.afs" } };
static char s_game[MAX_PATH];
static int s_left_out, s_words;

static uint32_t rd32(const uint8_t *p) { return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24; }

/* wcscpy by hand: the C library's has 32-bit letters on Linux and Android, ours are 16-bit everywhere. */
static WCHAR *wput(WCHAR *d, const WCHAR *s) { while ((*d = *s++) != 0) d++; return d; }
static void mods_dir(WCHAR *out)
{
    WCHAR *sl;
    if (!GetModuleFileNameW(NULL, out, MAX_PATH - 8) || (sl = wcsrchr(out, L'\\')) == NULL) wput(out, L".\\mods");
    else wput(sl, L"\\mods");
}
static int narrow(const WCHAR *w, char *out, int n)
{
    int k = WideCharToMultiByte(CP_ACP, 0, w, -1, out, n, NULL, NULL);
    if (!k) out[0] = 0;
    return k != 0;
}
static int join(WCHAR *out, const WCHAR *dir, const WCHAR *name)
{
    if (wcslen(dir) + wcslen(name) + 2 > MAX_PATH) return 0;
    wput(wput(wput(out, dir), L"\\"), name);
    return 1;
}
static uint8_t *read_all(const WCHAR *path, size_t *n)
{
    HANDLE h = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE, NULL, OPEN_EXISTING, 0, NULL);
    LARGE_INTEGER sz;
    uint8_t *d = NULL;
    DWORD got = 0;
    if (h == INVALID_HANDLE_VALUE) return NULL;
    if (GetFileSizeEx(h, &sz) && sz.QuadPart > 0 && sz.QuadPart <= (256 << 20) && (d = (uint8_t *)malloc((size_t)sz.QuadPart + 1)) != NULL) {
        if (!ReadFile(h, d, (DWORD)sz.QuadPart, &got, NULL) || got != (DWORD)sz.QuadPart) { free(d); d = NULL; }
        else { d[got] = 0; *n = got; }
    }
    CloseHandle(h);
    return d;
}

/* ---- the mods there are, and the one chosen ------------------------------------------------------------------------ */
typedef int (*visit_fn)(const WCHAR *path, const WCHAR *name, void *ctx);      /* 0: stop */
static int walk(const WCHAR *dir, int depth, visit_fn fn, void *ctx)
{
    WCHAR p[MAX_PATH];
    WIN32_FIND_DATAW fd;
    HANDLE h;
    int go = 1;
    if (!join(p, dir, L"*") || (h = FindFirstFileW(p, &fd)) == INVALID_HANDLE_VALUE) return 1;
    do {
        if (fd.cFileName[0] == L'.' || !join(p, dir, fd.cFileName)) continue;
        if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) go = fn(p, fd.cFileName, ctx);
        else if (depth > 1) go = walk(p, depth - 1, fn, ctx);
    } while (go && FindNextFileW(h, &fd));
    FindClose(h);
    return go;
}
static int see_ini(const WCHAR *path, const WCHAR *name, void *ctx)
{
    size_t n, k;
    char *d, *l;
    if (_wcsicmp(name, L"mod.ini")) return 1;
    if ((d = (char *)read_all(path, &n)) != NULL) {
        for (l = strtok(d, "\r\n"); l; l = strtok(NULL, "\r\n"))
            if (!_strnicmp(l, "name", 4) && l[4 + strspn(l + 4, " \t")] == '=') {
                l = strchr(l, '=') + 1; l += strspn(l, " \t");
                for (k = strlen(l); k && (l[k - 1] == ' ' || l[k - 1] == '\t'); ) l[--k] = 0;
                if (*l) snprintf((char *)ctx, NAME, "%s", l);
                break;
            }
        free(d);
    }
    return 0;
}
static int by_dir(const void *a, const void *b) { return _stricmp((const char *)a, (const char *)b); }
static void scan(void)
{
    WCHAR dir[MAX_PATH], p[MAX_PATH];
    WIN32_FIND_DATAW fd;
    HANDLE h;
    if (s_scanned && GetTickCount() - s_scanned < 2000) return;        /* the menu asks at every picture it draws */
    s_scanned = GetTickCount() | 1;
    s_n = 0;
    mods_dir(dir);
    if (!join(p, dir, L"*") || (h = FindFirstFileW(p, &fd)) == INVALID_HANDLE_VALUE) return;
    do {
        char n[MAX_PATH];
        if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) || fd.cFileName[0] == L'.') continue;
        if (s_n >= MAX_MODS || !narrow(fd.cFileName, n, sizeof n) || strlen(n) >= NAME) continue;
        strcpy(s_mod[s_n].dir, n);
        strcpy(s_mod[s_n].name, n);
        if (join(p, dir, fd.cFileName)) walk(p, DEPTH, see_ini, s_mod[s_n].name);
        s_n++;
    } while (FindNextFileW(h, &fd));
    FindClose(h);
    qsort(s_mod, (size_t)s_n, sizeof s_mod[0], by_dir);
}
int mvc2_mods_count(void) { scan(); return s_n; }
static int index_of(const char *dir)
{
    int i;
    for (i = 0; i < s_n; i++) if (!_stricmp(s_mod[i].dir, dir)) return i + 1;
    return 0;
}
/* The saved choice, for the next start: 0 none, else a mod's number from 1. */
int mvc2_mods_setting(void)
{
    char ini[MAX_PATH], v[NAME];
    scan();
    snprintf(ini, sizeof ini, "%s\\settings.ini", mvc2_data_dir());
    GetPrivateProfileStringA("game", "mod", "*", v, sizeof v, ini);
    return !strcmp(v, "*") ? s_n > 0 : index_of(v);
}
void mvc2_mods_set(int i)
{
    char ini[MAX_PATH];
    snprintf(ini, sizeof ini, "%s\\settings.ini", mvc2_data_dir());
    WritePrivateProfileStringA("game", "mod", i > 0 && i <= s_n ? s_mod[i - 1].dir : "", ini);
}
const char *mvc2_mods_name(int i) { return i > 0 && i <= s_n ? s_mod[i - 1].name : "Off"; }
/* What this run uses, in the same numbers. */
int mvc2_mods_active(void) { scan(); return s_active[0] ? index_of(s_active) : 0; }

/* ---- the archives -------------------------------------------------------------------------------------------------- */
/* The file's contents, to be changed in memory only. */
static uint8_t *map_private(const char *path, size_t *n)
{
#ifdef _WIN32
    HANDLE h = CreateFileA(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL, OPEN_EXISTING, 0, NULL), m;
    LARGE_INTEGER sz;
    uint8_t *d = NULL;
    if (h == INVALID_HANDLE_VALUE) return NULL;
    if (GetFileSizeEx(h, &sz) && (m = CreateFileMappingA(h, NULL, PAGE_WRITECOPY, 0, 0, NULL)) != NULL) {
        d = (uint8_t *)MapViewOfFile(m, FILE_MAP_COPY, 0, 0, 0);
        *n = (size_t)sz.QuadPart;
        CloseHandle(m);
    }
    CloseHandle(h);
    return d;
#else
    char p[MAX_PATH];
    struct stat st;
    void *d = MAP_FAILED;
    int fd;
    if ((fd = open(port_path(path, p, sizeof p), O_RDONLY | O_CLOEXEC)) < 0) return NULL;
    if (fstat(fd, &st) == 0 && st.st_size > 0) { d = mmap(NULL, (size_t)st.st_size, PROT_READ | PROT_WRITE, MAP_PRIVATE, fd, 0); *n = (size_t)st.st_size; }
    close(fd);
    return d == MAP_FAILED ? NULL : (uint8_t *)d;
#endif
}
/* The number of an archive's entries, 0 if it is not one; its names are at *names. */
static uint32_t afs_ok(const uint8_t *d, size_t n, const uint8_t **names)
{
    uint32_t k, i, at;
    if (n < 16 || memcmp(d, "AFS", 4) || (k = rd32(d + 4)) == 0 || k > 4096 || 16 + (size_t)k * 8 > n) return 0;
    for (i = 0; i < k; i++) if ((size_t)rd32(d + 8 + i * 8) + rd32(d + 12 + i * 8) > n) return 0;
    at = rd32(d + 8 + k * 8);                       /* after the table, or (AFS01) just before the first entry */
    if (!at && rd32(d + 8) >= 24 + k * 8) at = rd32(d + rd32(d + 8) - 8);
    if (!at || (size_t)at + (size_t)k * 48 > n) return 0;
    *names = d + at;
    return k;
}
static int ends(const char *s, const char *e) { size_t a = strlen(s), b = strlen(e); return a >= b && !_stricmp(s + a - b, e); }
/* May this be used in place of it (same size)? */
static int allowed(const char *name, const uint8_t *was, const uint8_t *now, size_t n)
{
    if (ends(name, "TEX.BIN")) return 1;
    return ends(name, ".wpx") && n >= 8 && rd32(was + 4) >= 8 && rd32(was + 4) <= n && !memcmp(was, now, rd32(was + 4));
}
static uint8_t *archive(int a, size_t *n)
{
    if (!s_afs[a].d) {
        char p[MAX_PATH];
        const uint8_t *nm;
        snprintf(p, sizeof p, "%s\\xbox\\%s", s_game, s_afs[a].file);
        s_afs[a].d = map_private(p, &s_afs[a].n);
        if (!s_afs[a].d || !afs_ok(s_afs[a].d, s_afs[a].n, &nm)) {
            if (s_afs[a].d) fprintf(stderr, "[MODS] %s is not as expected\n", s_afs[a].file);
            s_afs[a].d = NULL; s_afs[a].n = 0;
        }
    }
    *n = s_afs[a].n;
    return s_afs[a].d;
}
/* The entry of that name becomes now[n]. 0: there is none. */
static int put(int a, const char *name, const uint8_t *now, size_t n)
{
    const uint8_t *names;
    size_t dn;
    uint8_t *d = archive(a, &dn);
    uint32_t i, k;
    if (!d) return 0;
    k = afs_ok(d, dn, &names);
    for (i = 0; i < k; i++) {
        char e[33];
        uint8_t *was = d + rd32(d + 8 + i * 8);
        memcpy(e, names + i * 48, 32); e[32] = 0;
        if (_stricmp(e, name)) continue;
        if (rd32(d + 12 + i * 8) != n || !allowed(name, was, now, n)) {
            fprintf(stderr, "[MODS] %s left out: %s\n", name, rd32(d + 12 + i * 8) != n ? "not the size of the game's own" : "its table is not the game's own");
            s_left_out++;
        } else if (memcmp(was, now, n)) { memcpy(was, now, n); s_afs[a].changed++; }
        return 1;
    }
    return 0;
}
/* A whole modded archive: its voices or pictures. */
static void put_archive(int a, const uint8_t *m, size_t n)
{
    const uint8_t *names;
    uint32_t i, k = afs_ok(m, n, &names);
    if (!k) { fprintf(stderr, "[MODS] the mod's %s is not an archive of this game\n", s_afs[a].file); s_left_out++; return; }
    for (i = 0; i < k; i++) {
        char e[33];
        memcpy(e, names + i * 48, 32); e[32] = 0;
        if (ends(e, a ? "TEX.BIN" : ".wpx")) put(a, e, m + rd32(m + 8 + i * 8), rd32(m + 12 + i * 8));
    }
}

/* ---- the menu's words ---------------------------------------------------------------------------------------------- */
/* Both print the same numbers: no % but the same ones in the same order. */
static int same_formats(const char *a, const char *b)
{
    for (;;) {
        size_t n;
        a = strchr(a, '%'); b = strchr(b, '%');
        if (!a || !b) return a == b;
        n = 1 + strspn(a + 1, "0123456789.-+ #");
        if (strncmp(a, b, n + 1)) return 0;
        if (!a[n]) return 1;
        a += n + 1; b += n + 1;
    }
}
static char *trim(char *s)
{
    size_t n;
    s += strspn(s, " \t");
    for (n = strlen(s); n && (s[n - 1] == ' ' || s[n - 1] == '\t' || s[n - 1] == '\r'); ) s[--n] = 0;
    return s;
}
static void words(char *t)
{
    char *l, *next, *eq, *from, *to;
    uint8_t *lo = (uint8_t *)g_xbox_mem_offset + TEXT_LO, *p, *room;
    static uint8_t orig[TEXT_HI - TEXT_LO];         /* looked up in the original, so one line's words are not another's */
    memcpy(orig, lo, sizeof orig);
    if (!strncmp(t, "\xEF\xBB\xBF", 3)) t += 3;
    for (l = t; l && *l; l = next) {
        size_t n;
        int hit = 0, fits = 1, tail;
        if ((next = strchr(l, '\n')) != NULL) *next++ = 0;
        l = trim(l);
        if (!*l || *l == '#' || *l == ';' || !(eq = strchr(l, '='))) continue;
        *eq = 0; from = trim(l); to = trim(eq + 1);
        if (!*from || !same_formats(from, to)) { fprintf(stderr, "[MODS] text.txt: \"%s\" left out: its %% codes differ\n", from); s_left_out++; continue; }
        n = strlen(from);
        /* The compiler starts each at a multiple of 4, as a rule after a zero; only if there is none, after another
         * constant ("ON" is also the end of "PRESS START BUTTON"). */
        for (tail = 0; tail < 2 && !hit; tail++) for (p = orig + 4; p + n + 1 < orig + sizeof orig; p += 4) {
            if ((p[-1] != 0) != tail || memcmp(p, from, n + 1)) continue;
            for (room = p + n; room < orig + sizeof orig && !*room; room++) { }      /* up to the next word, a zero kept */
            hit = 1;
            if (strlen(to) >= (size_t)(room - p)) { fits = 0; continue; }
            memset(lo + (p - orig), 0, (size_t)(room - p));
            memcpy(lo + (p - orig), to, strlen(to));
            s_words++;
        }
        if (!hit || !fits) { fprintf(stderr, "[MODS] text.txt: \"%s\" left out: %s\n", from, hit ? "the new words are too long" : "no such words in the menus"); s_left_out++; }
    }
}

/* ---- start --------------------------------------------------------------------------------------------------------- */
static int take(const WCHAR *path, const WCHAR *name, void *ctx)
{
    char e[MAX_PATH];
    uint8_t *d;
    size_t n = 0;
    int a, whole = -1, txt;
    (void)ctx;
    if (!narrow(name, e, sizeof e)) return 1;
    txt = !_stricmp(e, "text.txt");
    for (a = 0; a < 2; a++) if (!_stricmp(e, s_afs[a].file)) whole = a;
    if (!txt && whole < 0 && !ends(e, ".wpx") && !ends(e, "TEX.BIN")) return 1;
    if (!(d = read_all(path, &n))) { fprintf(stderr, "[MODS] %s could not be read\n", e); s_left_out++; return 1; }
    if (txt && (mvc2_net_seat() >= 0 || mvc2_room_active())) fprintf(stderr, "[MODS] online: the menus keep the game's own words\n");
    else if (txt) words((char *)d);
    else if (whole >= 0) put_archive(whole, d, n);
    else if (!put(ends(e, ".wpx") ? 0 : 1, e, d, n)) { fprintf(stderr, "[MODS] %s: the game has no file of that name\n", e); s_left_out++; }
    free(d);
    return 1;
}
#ifdef _WIN32
/* Read it all once in the background, as xbox_FilePreload does with the files it keeps: no waiting for a slow drive later. */
static DWORD WINAPI warm(LPVOID u)
{
    volatile uint8_t x = 0;
    size_t i;
    int a;
    (void)u;
    for (a = 0; a < 2; a++) if (s_afs[a].changed) for (i = 0; i < s_afs[a].n; i += 4096) x ^= s_afs[a].d[i];
    return x & 0;
}
#endif
/* After the game's memory is set up, before it opens its files and before xbox_FilePreload. */
void mvc2_mods_init(const char *game_dir)
{
    WCHAR dir[MAX_PATH], sub[MAX_PATH], w[NAME];
    DWORD t0 = GetTickCount();
    int i = mvc2_mods_setting(), a;
    if (!i) { if (s_n) fprintf(stderr, "[MODS] %d found, none switched on\n", s_n); return; }
    snprintf(s_game, sizeof s_game, "%s", game_dir);
    mods_dir(dir);
    if (!MultiByteToWideChar(CP_ACP, 0, s_mod[i - 1].dir, -1, w, NAME) || !join(sub, dir, w)) return;
    strcpy(s_active, s_mod[i - 1].dir);
    walk(sub, DEPTH, take, NULL);
    for (a = 0; a < 2; a++) {
        char p[MAX_PATH];
        if (!s_afs[a].changed) continue;
        snprintf(p, sizeof p, "%s\\xbox\\%s", s_game, s_afs[a].file);
        if (!xbox_FileReplace(p, s_afs[a].d, s_afs[a].n)) { fprintf(stderr, "[MODS] could not serve the changed %s\n", s_afs[a].file); s_afs[a].changed = 0; }
    }
#ifdef _WIN32
    if (s_afs[0].changed || s_afs[1].changed) {
        HANDLE t = CreateThread(NULL, 0, warm, NULL, 0, NULL);
        if (t) { SetThreadPriority(t, THREAD_PRIORITY_BELOW_NORMAL); CloseHandle(t); }
    }
#endif
    fprintf(stderr, "[MODS] %s: %d sound banks, %d picture files, %d menu words, %d left out (%lu ms)\n", s_mod[i - 1].name,
            s_afs[0].changed, s_afs[1].changed, s_words, s_left_out, (unsigned long)(GetTickCount() - t0));
}
