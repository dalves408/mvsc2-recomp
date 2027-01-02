/* mvc2_mods.c - mods: other voices, pictures and menu words in place of the game's, from a folder in "mods" beside the game.
 *
 * mods\<any name>\ holds, in any subfolders:
 *   <entry>.WPX, <entry>TEX.BIN   a file of AFS01.AFS (voices, announcer) or afs02.afs (pictures), by its name there
 *   <entry>_<number>.wav          one clip of a sound bank, as a recording of its own (16-bit, one voice, up to 48 kHz):
 *                                 heard in the clip's place at its full quality, and the bank itself stays as it is
 *   <entry>POL.BIN                the layout that goes with a picture file: where each word is cut out and put
 *   AFS01.AFS, afs02.afs          or a whole modded archive: the entries above are taken from it
 *   text.txt                      menu words, a line each: ORIGINAL = REPLACEMENT
 *   <hash>_<hash>*.dds, .png     hi-res pictures, named as the texture pack's (gpu_backend.c, port/src/pack.c): BC7 for
 *                                 PCs, ASTC for Android
 *   mod.ini                       [mod] name=, author=, same_layout= (optional)
 * One mod is used at a time: settings.ini [game] mod=<folder>, empty for none, not there: the first one found. It is
 * read once at start. The files on disk are never changed: the game is served a private copy of the archive
 * (xbox_FileReplace, as custom music is), of which only the changed pages take memory.
 *
 * Online, both players compute the same fight whatever mod either has (none, this one or another), so a mod may change
 * nothing a fight is made of: only the sounds and the pixels and colours. A sound bank must have the original's table
 * (the samples' number, places and lengths) and, online, every clip's own length and speed; a texture file the original's
 * size and, online, every picture's place, size and kind (same_heads). Whoever made the mod, and whatever is in it, what
 * does not pass stays the game's own, and the log says so; the match itself is never refused for a mod. The menu words are for playing offline: the game
 * writes them into the memory that two games compare (mvc2_netplay.c), which would look like a match out of sync. So are
 * layouts, and the pictures drawn for them. */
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
extern void apu_set_clip_hook(const int16_t *(*fn)(const int16_t *clip, uint32_t n, uint32_t *hq_n, double *hq_step));

#define MAX_MODS    32
#define NAME        64
#define DEPTH       5                       /* an unpacked zip may have a few folders around the files */
#define TEXT_LO     0x2CDC00u               /* the menu's words in the game's constants */
#define TEXT_HI     0x2CFD00u
#define TEXT2_LO    0x2D40C0u               /* and the pause's and the training's; between the two stand words that are no text (WINS of the rankings: names of pictures) */
#define TEXT2_HI    0x2D5860u
#define MSG_LO      0x3128C0u               /* and its messages about saved games */
#define MSG_HI      0x313800u

static struct { char dir[NAME], name[NAME]; } s_mod[MAX_MODS];
static int s_n;
static DWORD s_scanned;
static char s_active[NAME];                 /* the folder this run uses; "" none */
static struct { const char *file; uint8_t *d; size_t n; int changed; } s_afs[2] = { { "AFS01.AFS" }, { "afs02.afs" } };
static char s_game[MAX_PATH], s_folder[MAX_PATH];
static int s_left_out, s_words, s_online;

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
    return !strcmp(v, "*") || (v[0] && !index_of(v)) ? s_n > 0 : index_of(v);      /* a mod since taken away: as if none had been chosen */
}
void mvc2_mods_set(int i)
{
    char ini[MAX_PATH];
    snprintf(ini, sizeof ini, "%s\\settings.ini", mvc2_data_dir());
    WritePrivateProfileStringA("game", "mod", i > 0 && i <= s_n ? s_mod[i - 1].dir : "", ini);
}
void mvc2_mods_path(char *out, size_t n) { WCHAR d[MAX_PATH]; mods_dir(d); if (!WideCharToMultiByte(CP_ACP, 0, d, -1, out, (int)n, NULL, NULL)) snprintf(out, n, ".\\mods"); }
/* One just installed (the menu's download): found at once, and chosen for the next start. */
void mvc2_mods_use(const char *dir) { s_scanned = 0; scan(); if (index_of(dir)) mvc2_mods_set(index_of(dir)); }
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
/* Is all but the sounds themselves, or but the pixels and colours, as it was (same size)? Packed pictures (the stages, the
 * ending) cannot be told: no. */
static int same_heads(const char *name, const uint8_t *was, const uint8_t *now, size_t n)
{
    size_t i, k;
    if (ends(name, ".wpx")) {
        if (n < 8 || (k = rd32(was)) > 4096 || 4 + k * 4 > n || memcmp(was, now, 4 + k * 4)) return 0;
        for (i = 0; i < k; i++) {                       /* up to the samples: kind, speed, loops, length */
            size_t o = rd32(was + 4 + i * 4), p;
            if (o + 0x28 > n) return 0;
            for (p = o + 0x14 + rd32(was + o + 16); p + 8 <= n && memcmp(was + p, "data", 4) && memcmp(was + p, "\0\0\0\0", 4); p += 8 + (size_t)rd32(was + p + 4)) { }
            if (p + 8 > n || memcmp(was + o, now + o, p + 8 - o)) return 0;
        }
        return 1;
    }
    for (i = 0; i + 16 <= n; i += 16) {                 /* a table: width, height, .., place; then the pictures (TIM2) */
        size_t o = rd32(was + i + 8), h;
        if (memcmp(was + i, now + i, 16)) return 0;
        if (was[i] == 0xFF && was[i + 1] == 0xFF) return i != 0;
        if (o + 64 > n || memcmp(was + o, "TIM2", 4)) return 0;
        h = 16 + (size_t)(was[o + 28] | was[o + 29] << 8);
        if (o + h > n || memcmp(was + o, now + o, h)) return 0;
    }
    return 0;
}
/* May this be used in place of it (same size)? */
static int allowed(const char *name, const uint8_t *was, const uint8_t *now, size_t n)
{
    if (ends(name, "TEX.BIN")) return 1;
    if (ends(name, "POL.BIN")) return n >= 16 && !memcmp(was, now, 16);        /* its places and its number of parts */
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
        } else if (s_online && memcmp(was, now, n) && !same_heads(name, was, now, n)) {
            fprintf(stderr, "[MODS] online: %s not used, more than its %s differ from the game's own\n", name, a ? "pixels" : "sounds");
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
/* A message about saved games: a head of 17 bytes, then lines of 01, x and y (two bytes each, the high one first), 80 and the
 * letters, in an alphabet of their own; 04 and a byte go on to the next line, 00 ends it. In text.txt its lines have a | between
 * them, ~ is the wide gap and ^ the number the game puts in. 1: there, and replaced; 0: there, but the new one is too long or
 * not of as many lines; -1: no such message. */
static uint8_t letter(char c)
{
    static const char from[] = " .?:'~^"; static const uint8_t to[] = { 0x0D, 0x8E, 0x8F, 0x91, 0x97, 0x05, 0x90 };
    const char *k;
    if (c >= 'A' && c <= 'Z') return (uint8_t)(c - 0x27);
    if (c >= 'a' && c <= 'z') return (uint8_t)(c - 0x2D);
    return c && (k = strchr(from, c)) != NULL ? to[k - from] : 0;
}
static int coded(const char *s, size_t n, uint8_t *out)          /* how many bytes; 0: a letter it has not */
{
    size_t i; int k = 0;
    for (i = 0; i < n; i++) {
        if (n - i >= 3 && !strncmp(s + i, "...", 3)) { out[k++] = 0x96; i += 2; }
        else if ((out[k++] = letter(s[i])) == 0) return 0;
    }
    return k;
}
static int message(const char *from, const char *to)
{
    static const uint8_t head[] = { 1, 0, 0x0B, 0, 0x0C, 0, 0, 5 };
    static uint8_t orig[MSG_HI - MSG_LO]; static int have;
    uint8_t *mem = (uint8_t *)g_xbox_mem_offset + MSG_LO;
    size_t i;
    int found = -1;
    if (!have) { memcpy(orig, mem, sizeof orig); have = 1; }
    for (i = 0; i + 200 < sizeof orig; i++) {
        uint8_t now[320], a[128], b[128];
        const char *f = from, *t = to;
        size_t p = i + 17, room;
        int n = 17, ok = 1;
        if (memcmp(orig + i, head, sizeof head) || orig[i + 15] != 9) continue;
        memcpy(now, orig + i, 17);
        for (;;) {                                  /* a line */
            size_t fn = strcspn(f, "|"), tn = strcspn(t, "|");
            int an, bn, x;
            if (fn >= sizeof a || tn >= sizeof b || p + 6 >= sizeof orig || orig[p] != 1 || !(an = coded(f, fn, a)) || p + 6 + an + 2 > sizeof orig || memcmp(orig + p + 6, a, (size_t)an)) { ok = -1; break; }
            bn = coded(t, tn, b);
            if (!bn || n + bn + 10 > (int)sizeof now) { ok = 0; bn = 0; }
            memcpy(now + n, orig + p, 6);
            if (!memchr(a, 5, (size_t)an) && bn) {     /* in the middle of 640, a letter is some 14.5 wide; a line with a gap stays where it is: the choice's mark is there */
                x = 320 - bn * 29 / 4; if (x < 8) x = 8;
                now[n + 1] = (uint8_t)(x >> 8); now[n + 2] = (uint8_t)x;
            }
            n += 6; memcpy(now + n, b, (size_t)bn); n += bn;
            p += 6 + (size_t)an; f += fn; t += tn;
            if (orig[p] == 4 && *f == '|') {
                if (*t != '|') { ok = 0; t = "|"; }
                now[n++] = 4; now[n++] = orig[p + 1]; p += 2; f++; t++;
            } else { if (orig[p] || *f) ok = -1; else if (*t) ok = 0; break; }
        }
        if (ok < 0) continue;
        for (room = p; room < sizeof orig && !orig[room]; room++) { }
        room -= i;
        if (!ok || (size_t)n >= room) { found = 0; continue; }
        memset(mem + i, 0, room); memcpy(mem + i, now, (size_t)n);
        if (found) found = 1;
    }
    return found;
}
/* The words in a fight and after it (FIRST ATTACK, PERFECT, VITAL...) are lists of letter shapes: 8 bytes a letter - its colour
 * (FF ends the word), FF, 0, the shape (0-9, then A = 10) and, as a float, how far its middle is from the one before. Each list is
 * found by a pointer, so words of other lengths fit as long as all of them do; longer words take the room the shorter ones leave.
 * Digits the game fills in (colour 2 or 4, behind VITAL and so on) stay as far from the word's start as they were. */
#define SHAPE_LO    0x2E26D8u
#define SHAPE_HI    0x2E3780u
static const struct { uint32_t at, ptrs, n, width; float scale; } s_block[] = {  /* a block of words, its pointers behind it, the words' widths and their scale */
    { 0x2E26D8u, 0x2E2A88u, 16, 0x2E2AC8u, 1 }, { 0x2E30F8u, 0x2E32F8u, 16, 0x2E3338u, 2.5f }, { 0x2E2B70u, 0x2E2E80u, 16, 0, 0 }, { 0x2E3400u, 0x2E3710u, 7, 0, 0 } };
#define BLOCKS      4
#define MAX_SHAPES  64
static struct shape_word { uint32_t at; int block, n, tail, count; char name[24], to[24]; } s_shape[MAX_SHAPES];     /* n letters, tail digits behind them */
static int s_shapes, s_reshaped;
static uint8_t s_shape_orig[SHAPE_HI - SHAPE_LO];
static uint32_t shape32(uint32_t va) { uint32_t v; memcpy(&v, s_shape_orig + (va - SHAPE_LO), 4); return v; }
static int shape_of(char c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'A' && c <= 'Z') return c - 'A' + 10;
    return c == '!' ? 42 : c == '.' ? 46 : c == '-' ? 41 : -1;
}
static float shape_half(int shape)                          /* half as wide as the letter */
{
    static const uint8_t w[36] = { 30, 20, 30, 30, 33, 30, 30, 30, 30, 30, 30, 30, 30, 30, 23, 22, 30, 30, 12, 21, 33, 23, 40, 30, 30, 29, 30, 30, 30, 30, 30, 30, 54, 30, 30, 30 };
    return shape < 36 ? w[shape] / 20.0f : shape == 41 ? 2.0f : 0.5f;
}
static float shape_mid(int shape) { return shape == 46 ? -1.08f : 0; }        /* the dot is drawn left of its place */
static void shapes_read(void)
{
    uint32_t b, i, k;
    memcpy(s_shape_orig, (uint8_t *)g_xbox_mem_offset + SHAPE_LO, sizeof s_shape_orig);
    s_shapes = s_reshaped = 0;
    for (b = 0; b < BLOCKS; b++) for (i = 0; i < s_block[b].n; i++) {
        uint32_t at = shape32(s_block[b].ptrs + 4 * i);
        struct shape_word *w = &s_shape[s_shapes];
        const uint8_t *r;
        int j, n = 0;
        for (j = 0; j < s_shapes && s_shape[j].at != at; j++) { }
        if (j < s_shapes) continue;
        if (at < s_block[b].at || at >= s_block[b].ptrs || (at & 7) || s_shapes == MAX_SHAPES) { s_shapes = 0; return; }   /* not the program this was made for */
        memset(w, 0, sizeof *w); w->at = at; w->block = (int)b;
        for (k = at; r = s_shape_orig + (k - SHAPE_LO), r[0] != 0xFF; k += 8) {
            char c = r[3] < 10 ? (char)('0' + r[3]) : r[3] < 36 ? (char)('A' + r[3] - 10) : r[3] == 46 ? '.' : 0;
            if (k + 8 >= s_block[b].ptrs) { s_shapes = 0; return; }
            if (!s_block[b].width && (r[0] == 2 || r[0] == 4)) { w->tail++; continue; }
            if (w->tail || !c || n + 1 >= (int)sizeof w->name) { s_shapes = 0; return; }
            w->name[n++] = c;
        }
        w->n = n; w->count = n + w->tail + 1; s_shapes++;
    }
}
static int shape_word(const char *from, const char *to)     /* 1: one of them, 0: it is, but the new one can't be written, -1: not one */
{
    char a[24]; int i, n = 0, found = -1, letters = 0;
    const char *c;
    for (c = from; *c; c++) if (*c != ' ') { if (n + 1 >= (int)sizeof a) return -1; a[n++] = *c; }
    a[n] = 0;
    if (!n) return -1;
    for (i = 0; i < s_shapes; i++) if (!strcmp(a, s_shape[i].name)) found = 1;
    if (found < 0) return -1;
    for (c = to; *c; c++) if (*c != ' ') { if (shape_of(*c) < 0) return 0; letters++; }
    if (!letters || strlen(to) >= sizeof s_shape[0].to) return 0;
    for (i = 0; i < s_shapes; i++) if (!strcmp(a, s_shape[i].name)) { snprintf(s_shape[i].to, sizeof s_shape[i].to, "%s", to); s_shape[i].count = letters + s_shape[i].tail + 1; s_reshaped++; }
    return 1;
}
static void shapes_write(void)
{
    static uint8_t now[SHAPE_HI - SHAPE_LO];
    uint32_t next[BLOCKS], to[MAX_SHAPES] = { 0 }, end = 0, b, i;
    int k, j, pass;
    if (!s_reshaped) return;
    memcpy(now, s_shape_orig, sizeof now);
    for (b = 0; b < BLOCKS; b++) { next[b] = s_block[b].at; memset(now + (next[b] - SHAPE_LO), 0, s_block[b].ptrs - next[b]); }
    /* the longest first, in its own block, then what is left over wherever there is room; an empty word is any word's end */
    for (pass = 0; pass < 2; pass++) for (k = 24 + 16; k > 1; k--) for (j = 0; j < s_shapes; j++) {
        if (to[j] || s_shape[j].count != k) continue;
        for (b = 0; b < BLOCKS; b++) if ((pass || (int)b == s_shape[j].block) && next[b] + 8 * (uint32_t)k <= s_block[b].ptrs) { to[j] = next[b]; next[b] += 8 * (uint32_t)k; break; }
    }
    for (j = 0; j < s_shapes; j++) {
        const struct shape_word *w = &s_shape[j];
        const uint8_t *o = s_shape_orig + (w->at - SHAPE_LO);
        uint8_t *r;
        float was = 0, is = 0, x;
        int n = 0;
        if (w->count == 1) continue;
        if (!to[j]) { fprintf(stderr, "[MODS] text.txt: the words in a fight are left out: together they are too long\n"); s_left_out++; return; }
        r = now + (to[j] - SHAPE_LO);
        for (k = 1; k < w->n; k++) { memcpy(&x, o + 8 * k + 4, 4); was += x; }
        if (!w->to[0]) { memcpy(r, o, 8u * (size_t)w->count); n = w->count - 1; }
        else {
            const char *c; float half = shape_half(o[3]), edge = half; int gap = 0, last = 0;
            for (c = w->to; *c; c++) {
                int s = shape_of(*c);
                if (s < 0) { gap = 1; continue; }
                memcpy(r + 8 * n, o + (n && w->n > 1 ? 8 : 0), 8); r[8 * n + 3] = (uint8_t)s;
                if (!n) edge = shape_half(s) - half;        /* the left edge stays where it was */
                else { x = half + shape_half(s) + shape_mid(last) - shape_mid(s) + (w->tail ? 0.35f : 0.5f) + (gap ? 1.9f : 0); is += x; memcpy(r + 8 * n + 4, &x, 4); }
                half = shape_half(s); gap = 0; last = s; n++;
            }
            memcpy(r + 8 * n, o + 8 * w->n, 8u * (size_t)(w->tail + 1));
            is += edge + half - shape_half(o[8 * (w->n - 1) + 3]);         /* from edge to edge */
            memcpy(&x, o + 4, 4);
            if (w->tail && x != -24.5f) edge += was - is;                   /* WINS, MAX COMBO and the last time end below each other */
            x += edge; memcpy(r + 4, &x, 4);
            if (w->tail) { memcpy(&x, r + 8 * n + 4, 4); x += was - edge; for (k = 1; k < n; k++) { float y; memcpy(&y, r + 8 * k + 4, 4); x -= y; } memcpy(r + 8 * n + 4, &x, 4); n += w->tail; }
            else for (i = 0; i < s_block[w->block].n; i++) if (shape32(s_block[w->block].ptrs + 4 * i) == w->at && s_block[w->block].width) {
                uint8_t *p = now + (s_block[w->block].width + 4 * i - SHAPE_LO);      /* how wide the game takes the word to be */
                memcpy(&x, p, 4); if (x != 0) { x += (is - was) * s_block[w->block].scale; memcpy(p, &x, 4); }
            }
        }
        end = to[j] + 8 * (uint32_t)n;
    }
    for (b = 0; b < BLOCKS; b++) for (i = 0; i < s_block[b].n; i++) for (j = 0; j < s_shapes; j++) if (s_shape[j].at == shape32(s_block[b].ptrs + 4 * i)) {
        uint32_t v = s_shape[j].count == 1 ? end : to[j];
        memcpy(now + (s_block[b].ptrs + 4 * i - SHAPE_LO), &v, 4);
    }
    memcpy((uint8_t *)g_xbox_mem_offset + SHAPE_LO, now, sizeof now);
    s_words += s_reshaped;
}
static void words(char *t)
{
    char *l, *next, *eq, *from, *to;
    static uint8_t o1[TEXT_HI - TEXT_LO], o2[TEXT2_HI - TEXT2_LO];      /* looked up in the original, so one line's words are not another's */
    const struct { uint8_t *now, *orig, *end; } part[2] = {
        { (uint8_t *)g_xbox_mem_offset + TEXT_LO, o1, o1 + sizeof o1 }, { (uint8_t *)g_xbox_mem_offset + TEXT2_LO, o2, o2 + sizeof o2 } };
    uint8_t *p, *room;
    int a;
    for (a = 0; a < 2; a++) memcpy(part[a].orig, part[a].now, (size_t)(part[a].end - part[a].orig));
    shapes_read();
    if (!strncmp(t, "\xEF\xBB\xBF", 3)) t += 3;
    for (l = t; l && *l; l = next) {
        size_t n;
        int hit = 0, fits = 1, tail, msg, shape = 0;
        if ((next = strchr(l, '\n')) != NULL) *next++ = 0;
        l = trim(l);
        if (!*l || *l == '#' || *l == ';' || !(eq = strchr(l, '='))) continue;
        *eq = 0; from = trim(l); to = trim(eq + 1);
        if (!*from || !same_formats(from, to)) { fprintf(stderr, "[MODS] text.txt: \"%s\" left out: its %% codes differ\n", from); s_left_out++; continue; }
        if ((msg = shape_word(from, to)) >= 0) {
            if (!msg) { fprintf(stderr, "[MODS] text.txt: \"%s\" left out: the new word is too long, or has a letter the fights have not\n", from); s_left_out++; continue; }
            shape = 1;                              /* and on: YES is in the menus too */
        }
        if ((msg = message(from, to)) >= 0) {
            if (msg) s_words++;
            else { fprintf(stderr, "[MODS] text.txt: \"%s\" left out: the new message is too long, or has other lines or letters\n", from); s_left_out++; }
            continue;
        }
        n = strlen(from);
        /* The compiler starts each at a multiple of 4, as a rule after a zero; only if there is none, after another
         * constant ("ON" is also the end of "PRESS START BUTTON"). */
        for (tail = 0; tail < 2 && !hit; tail++) for (a = 0; a < 2; a++) for (p = part[a].orig + 4; p + n + 1 < part[a].end; p += 4) {
            uint8_t *now = part[a].now + (p - part[a].orig);
            if ((p[-1] != 0) != tail || memcmp(p, from, n + 1)) continue;
            for (room = p + n; room < part[a].end && !*room; room++) { }      /* up to the next word, a zero kept */
            hit = 1;
            if (strlen(to) >= (size_t)(room - p)) { fits = 0; continue; }
            memset(now, 0, (size_t)(room - p));
            memcpy(now, to, strlen(to));
            s_words++;
        }
        if ((!hit && !shape) || !fits) { fprintf(stderr, "[MODS] text.txt: \"%s\" left out: %s\n", from, hit ? "the new words are too long" : "no such words in the menus"); s_left_out++; }
    }
    shapes_write();
}

/* ---- recordings in place of single clips --------------------------------------------------------------------------- */
#define MAX_CLIPS 2048
static struct clip { uint64_t key; int16_t *s; uint32_t n; double step; char bank[28]; int i, rate; } *s_clip;
static int s_clips;

static uint64_t clip_key(const int16_t *s, uint32_t n)
{
    uint64_t h = 0xCBF29CE484222325ull ^ n;
    uint32_t i;
    for (i = 0; i < n; i++) h = (h ^ (uint16_t)s[i]) * 0x100000001B3ull;
    return h;
}
static int by_key(const void *a, const void *b) { uint64_t x = ((const struct clip *)a)->key, y = ((const struct clip *)b)->key; return (x > y) - (x < y); }
/* On the sound thread, when a clip starts (apu_vp.c). */
static const int16_t *clip_hook(const int16_t *clip, uint32_t n, uint32_t *hq_n, double *hq_step)
{
    static int log = -1;
    struct clip k, *c;
    if (log < 0) log = getenv("MVC2_CLIP_LOG") != NULL;
    k.key = clip_key(clip, n);
    c = (struct clip *)bsearch(&k, s_clip, (size_t)s_clips, sizeof k, by_key);
    if (log) fprintf(stderr, "[MODS] clip of %u samples: %s %d\n", n, c ? c->bank : "the game's own", c ? c->i : 0);
    if (!c) return NULL;
    *hq_n = c->n; *hq_step = c->step;
    return c->s;
}
/* "<bank>_<number>.wav" */
static int clip_name(const char *e, char *bank, size_t bn, int *i)
{
    const char *u = strrchr(e, '_');
    char *end;
    if (!u || u == e || (size_t)(u - e) >= bn || u[1] < '0' || u[1] > '9') return 0;
    *i = (int)strtol(u + 1, &end, 10);
    if (_stricmp(end, ".wav")) return 0;
    memcpy(bank, e, (size_t)(u - e)); bank[u - e] = 0;
    return 1;
}
/* The samples of a 16-bit mono WAV, moved to the start of its own memory. */
static int wav(uint8_t *d, size_t n, int *rate, uint32_t *count)
{
    size_t p = 12, len;
    int ok = 0;
    if (n < 44 || memcmp(d, "RIFF", 4) || memcmp(d + 8, "WAVE", 4)) return 0;
    for (; p + 8 <= n; p += 8 + len + (len & 1)) {
        len = rd32(d + p + 4);
        if (!memcmp(d + p, "fmt ", 4) && len >= 16 && p + 24 <= n) {
            const uint8_t *f = d + p + 8;
            *rate = (int)rd32(f + 4);
            ok = f[0] == 1 && !f[1] && f[2] == 1 && !f[3] && f[14] == 16 && *rate >= 8000 && *rate <= 48000;
        } else if (!memcmp(d + p, "data", 4)) {
            if (len > n - p - 8) len = n - p - 8;
            if (!ok || len < 2) return 0;
            memmove(d, d + p + 8, len);
            *count = (uint32_t)(len / 2);
            return 1;
        }
    }
    return 0;
}
static int take_clip(const WCHAR *path, const char *e)
{
    char bank[28];
    struct clip *c;
    uint8_t *d;
    size_t n = 0;
    int i;
    if (!clip_name(e, bank, sizeof bank, &i)) return 0;
    if (!s_clip && !(s_clip = (struct clip *)calloc(MAX_CLIPS, sizeof *s_clip))) return 1;
    if (s_clips == MAX_CLIPS) { s_left_out++; return 1; }
    c = &s_clip[s_clips];
    if (!(d = read_all(path, &n)) || !wav(d, n, &c->rate, &c->n)) { fprintf(stderr, "[MODS] %s left out: not a 16-bit WAV of one voice\n", e); s_left_out++; free(d); return 1; }
    c->s = (int16_t *)d; c->i = i; strcpy(c->bank, bank);
    s_clips++;
    return 1;
}
/* Where clip i of a bank is, in the bank as the game will read it. */
static const uint8_t *bank_clip(const uint8_t *b, size_t n, int i, uint32_t *count, int *rate)
{
    size_t o, p, len, end = n;
    uint32_t k = rd32(b), j;
    if (n < 8 || k > 4096 || (size_t)i >= k || 4 + (size_t)k * 4 > n || (o = rd32(b + 4 + i * 4)) + 0x28 > n) return NULL;
    for (j = 0; j < k; j++) { size_t x = rd32(b + 4 + j * 4); if (x > o && x < end) end = x; }
    if (b[o + 0x14] != 1 || b[o + 0x16] != 1 || b[o + 0x22] != 16) return NULL;
    *rate = (int)rd32(b + o + 0x18);
    for (p = o + 0x14 + rd32(b + o + 16); p + 8 <= end; p += 8 + len) {
        len = rd32(b + p + 4);
        if (memcmp(b + p, "data", 4) && memcmp(b + p, "\0\0\0\0", 4)) continue;
        if (len > end - p - 8) len = end - p - 8;
        *count = (uint32_t)(len / 2);
        return *count && *rate > 0 ? b + p + 8 : NULL;
    }
    return NULL;
}
static void clips_ready(void)
{
    const uint8_t *names;
    size_t dn;
    uint8_t *d = s_clips ? archive(0, &dn) : NULL;
    uint32_t k = d ? afs_ok(d, dn, &names) : 0, j;
    int i, to = 0;
    for (i = 0; i < s_clips; i++) {
        struct clip c = s_clip[i];
        const uint8_t *p = NULL;
        uint32_t n = 0;
        int rate = 0;
        for (j = 0; j < k && !p; j++) {
            char e[33];
            memcpy(e, names + j * 48, 32); e[32] = 0;
            if (_strnicmp(e, c.bank, strlen(c.bank)) || _stricmp(e + strlen(c.bank), ".wpx")) continue;
            p = bank_clip(d + rd32(d + 8 + j * 8), rd32(d + 12 + j * 8), c.i, &n, &rate);
        }
        if (!p) { fprintf(stderr, "[MODS] %s_%02d.wav left out: the game has no such clip\n", c.bank, c.i); s_left_out++; free(c.s); continue; }
        {   /* the clip may lie at an odd place */
            int16_t *s = (int16_t *)malloc((size_t)n * 2);
            if (!s) { free(c.s); continue; }
            memcpy(s, p, (size_t)n * 2); c.key = clip_key(s, n); free(s);
        }
        c.step = (double)c.rate / rate;
        s_clip[to++] = c;
    }
    s_clips = to;
    if (!to) return;
    qsort(s_clip, (size_t)to, sizeof *s_clip, by_key);
    apu_set_clip_hook(clip_hook);
}

static char s_same[256];                            /* mod.ini, same_layout = ...: pictures that fit the game's own layout too */
static int see_same(const WCHAR *path, const WCHAR *name, void *ctx)
{
    size_t n; char *d, *l;
    (void)ctx;
    if (_wcsicmp(name, L"mod.ini")) return 1;
    if ((d = (char *)read_all(path, &n)) != NULL) {
        for (l = strtok(d, "\r\n"); l; l = strtok(NULL, "\r\n")) if (!_strnicmp(l, "same_layout", 11) && strchr(l, '=')) snprintf(s_same, sizeof s_same, "%s", strchr(l, '=') + 1);
        free(d);
    }
    return 0;
}
/* A picture that has a layout of its own in the mod, beside it: one without the other would show cut up words, unless mod.ini says
 * that the picture's words are where the game's were (its layout file changes only letters that are shapes). */
static int has_layout(const WCHAR *path, const char *name)
{
    const char *at;
    size_t k = strlen(name);
    WCHAR p[MAX_PATH];
    size_t n = wcslen(path);
    if (!ends(name, "TEX.BIN") || n < 7 || n >= MAX_PATH) return 0;
    for (at = s_same; *at; at += strcspn(at, " ,\t"), at += strspn(at, " ,\t")) if (!_strnicmp(at, name, k) && strchr(" ,\t", at[k])) return 0;
    wput(p, path);
    p[n - 7] = L'P'; p[n - 6] = L'O'; p[n - 5] = L'L';
    return GetFileAttributesW(p) != INVALID_FILE_ATTRIBUTES;
}

/* ---- start --------------------------------------------------------------------------------------------------------- */
static int take(const WCHAR *path, const WCHAR *name, void *ctx)
{
    char e[MAX_PATH];
    uint8_t *d;
    size_t n = 0;
    int a, whole = -1, txt, online = s_online;
    (void)ctx;
    if (!narrow(name, e, sizeof e)) return 1;
    txt = !_stricmp(e, "text.txt");
    for (a = 0; a < 2; a++) if (!_stricmp(e, s_afs[a].file)) whole = a;
    if (ends(e, ".wav") && take_clip(path, e)) return 1;
    if (!txt && whole < 0 && !ends(e, ".wpx") && !ends(e, "TEX.BIN") && !ends(e, "POL.BIN")) return 1;
    if (online && (ends(e, "POL.BIN") || has_layout(path, e))) { fprintf(stderr, "[MODS] online: %s not used, the menus keep the game's own\n", e); return 1; }
    if (!(d = read_all(path, &n))) { fprintf(stderr, "[MODS] %s could not be read\n", e); s_left_out++; return 1; }
    if (txt && online) fprintf(stderr, "[MODS] online: the menus keep the game's own words\n");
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
/* The folder of the mod this run uses, "" for none: its hi-res pictures go before the texture pack's. */
const char *mvc2_mods_folder(void)
{
    static int looked;                       /* once: the texture pack is read before mvc2_mods_init, and a mod chosen later is for the next start */
    WCHAR dir[MAX_PATH], sub[MAX_PATH], w[NAME];
    int i;
    if (looked) return s_folder;
    looked = 1;
    if (!(i = mvc2_mods_setting())) return s_folder;
    mods_dir(dir);
    if (!MultiByteToWideChar(CP_ACP, 0, s_mod[i - 1].dir, -1, w, NAME) || !join(sub, dir, w)
        || !WideCharToMultiByte(CP_ACP, 0, sub, -1, s_folder, MAX_PATH, NULL, NULL)) s_folder[0] = 0;
    return s_folder;
}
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
    mvc2_mods_folder();
    s_online = mvc2_net_seat() >= 0 || mvc2_room_active();
    s_same[0] = 0;
    walk(sub, DEPTH, see_same, NULL);
    walk(sub, DEPTH, take, NULL);
    clips_ready();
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
    fprintf(stderr, "[MODS] %s: %d sound banks, %d recordings, %d picture files, %d menu words, %d left out (%lu ms)\n", s_mod[i - 1].name,
            s_afs[0].changed, s_clips, s_afs[1].changed, s_words, s_left_out, (unsigned long)(GetTickCount() - t0));
}
