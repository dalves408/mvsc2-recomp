/* win_extra.c - for Linux and Android: the part of Windows this game's own files use that the toolkit's
 * platform/win32_compat.c does not have. Same meaning, no more than is used. */
#include <windows.h>
#include <dirent.h>
#include <fcntl.h>
#include <fnmatch.h>
#include <pthread.h>
#include <stdarg.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#undef fopen

int    __argc;
char **__argv;
static char s_base[1024];                      /* the program's folder */

/* ---- paths ------------------------------------------------------------------------------------------------------ */
/* Windows does not mind the case of a name; here a part that is not there as written is looked for without it. */
const char *port_path(const char *path, char *out, size_t n)
{
    size_t i;
    struct stat st;
    char *p;
    for (i = 0; path[i] && i + 1 < n; i++) out[i] = path[i] == '\\' ? '/' : path[i];
    out[i] = 0;
    if (!out[0] || !lstat(out, &st)) return out;
    for (p = out + (out[0] == '/'); p && *p; ) {
        char *e = strchr(p, '/'), keep = 0, dir[1024];
        if (e) { keep = *e; *e = 0; }
        if (*p && lstat(out, &st)) {
            size_t dl = (size_t)(p - out);
            DIR *d;
            struct dirent *de;
            int found = 0;
            snprintf(dir, sizeof dir, "%.*s", (int)(dl ? dl : 1), dl ? out : ".");
            if ((d = opendir(dir)) != NULL) {
                while (!found && (de = readdir(d)) != NULL) if (!strcasecmp(de->d_name, p)) { memcpy(p, de->d_name, strlen(p)); found = 1; }
                closedir(d);
            }
            if (!found) { if (e) *e = keep; return out; }     /* new from here on: as written */
        }
        if (!e) break;
        *e = keep;
        p = e + 1;
    }
    return out;
}
FILE *port_fopen(const char *path, const char *mode)
{
    char b[1024], m[8];
    size_t i, o = 0;
    for (i = 0; mode[i] && o < sizeof m - 1; i++) if (mode[i] != 't') m[o++] = mode[i];
    m[o] = 0;
    return fopen(port_path(path, b, sizeof b), m);
}
DWORD GetFileAttributesA(LPCSTR p)
{
    char b[1024];
    struct stat st;
    if (stat(port_path(p, b, sizeof b), &st)) return INVALID_FILE_ATTRIBUTES;
    return S_ISDIR(st.st_mode) ? FILE_ATTRIBUTE_DIRECTORY : 0x80u;
}
BOOL CreateDirectoryA(LPCSTR p, void *sa) { char b[1024]; (void)sa; return mkdir(port_path(p, b, sizeof b), 0755) == 0; }
BOOL DeleteFileA(LPCSTR p) { char b[1024]; return unlink(port_path(p, b, sizeof b)) == 0; }
BOOL MoveFileExA(LPCSTR a, LPCSTR c, DWORD f)
{
    char b[1024], d[1024];
    (void)f;
    return rename(port_path(a, b, sizeof b), port_path(c, d, sizeof d)) == 0;
}
BOOL port_rmtree(LPCSTR p)
{
    char b[1024], s[1400];
    DIR *d;
    struct dirent *de;
    struct stat st;
    port_path(p, b, sizeof b);
    if (!(d = opendir(b))) return FALSE;
    while ((de = readdir(d)) != NULL) {
        if (!strcmp(de->d_name, ".") || !strcmp(de->d_name, "..")) continue;
        snprintf(s, sizeof s, "%s/%s", b, de->d_name);
        if (!lstat(s, &st) && S_ISDIR(st.st_mode)) port_rmtree(s); else unlink(s);
    }
    closedir(d);
    return rmdir(b) == 0;
}

typedef struct { DIR *d; char dir[1024], pat[300]; } Find;
static BOOL find_next(Find *f, WIN32_FIND_DATAA *fd)
{
    struct dirent *de;
    struct stat st;
    char s[1400];
    while ((de = readdir(f->d)) != NULL) {
        if (fnmatch(f->pat, de->d_name, FNM_CASEFOLD)) continue;
        snprintf(s, sizeof s, "%s/%s", f->dir, de->d_name);
        if (stat(s, &st)) continue;
        memset(fd, 0, sizeof *fd);
        snprintf(fd->cFileName, sizeof fd->cFileName, "%s", de->d_name);
        fd->dwFileAttributes = S_ISDIR(st.st_mode) ? FILE_ATTRIBUTE_DIRECTORY : 0x80u;
        fd->nFileSizeLow = (DWORD)st.st_size;
        fd->nFileSizeHigh = (DWORD)((uint64_t)st.st_size >> 32);
        {
            uint64_t t = ((uint64_t)st.st_mtime + 11644473600ull) * 10000000ull;
            fd->ftLastWriteTime.dwLowDateTime = (DWORD)t;
            fd->ftLastWriteTime.dwHighDateTime = (DWORD)(t >> 32);
        }
        return TRUE;
    }
    return FALSE;
}
HANDLE FindFirstFileA(LPCSTR pattern, WIN32_FIND_DATAA *fd)
{
    Find *f = (Find *)calloc(1, sizeof *f);
    char b[1024], *s;
    size_t i;
    if (!f) return INVALID_HANDLE_VALUE;
    for (i = 0; pattern[i] && i + 1 < sizeof b; i++) b[i] = pattern[i] == '\\' ? '/' : pattern[i];
    b[i] = 0;
    s = strrchr(b, '/');
    snprintf(f->pat, sizeof f->pat, "%s", s ? s + 1 : b);
    if (!strcmp(f->pat, "*.*")) strcpy(f->pat, "*");
    if (s) *s = 0;
    port_path(s ? (b[0] ? b : "/") : ".", f->dir, sizeof f->dir);
    if (!(f->d = opendir(f->dir))) { free(f); return INVALID_HANDLE_VALUE; }
    if (find_next(f, fd)) return (HANDLE)f;
    closedir(f->d); free(f);
    return INVALID_HANDLE_VALUE;
}
BOOL FindNextFileA(HANDLE h, WIN32_FIND_DATAA *fd) { return find_next((Find *)h, fd); }
BOOL FindClose(HANDLE h) { Find *f = (Find *)h; if (!f || h == INVALID_HANDLE_VALUE) return FALSE; closedir(f->d); free(f); return TRUE; }

/* ---- 16-bit text ------------------------------------------------------------------------------------------------ */
size_t port_w2a(const WCHAR *w, char *out, size_t n)       /* to UTF-8 */
{
    size_t o = 0;
    if (!n) return 0;
    for (; w && *w; w++) {
        uint32_t c = *w;
        if (c >= 0xD800 && c < 0xDC00 && w[1] >= 0xDC00 && w[1] < 0xE000) c = 0x10000 + ((c - 0xD800) << 10) + (*++w - 0xDC00);
        if (c < 0x80) { if (o + 1 >= n) break; out[o++] = (char)c; }
        else if (c < 0x800) { if (o + 2 >= n) break; out[o++] = (char)(0xC0 | c >> 6); out[o++] = (char)(0x80 | (c & 63)); }
        else if (c < 0x10000) { if (o + 3 >= n) break; out[o++] = (char)(0xE0 | c >> 12); out[o++] = (char)(0x80 | (c >> 6 & 63)); out[o++] = (char)(0x80 | (c & 63)); }
        else { if (o + 4 >= n) break; out[o++] = (char)(0xF0 | c >> 18); out[o++] = (char)(0x80 | (c >> 12 & 63)); out[o++] = (char)(0x80 | (c >> 6 & 63)); out[o++] = (char)(0x80 | (c & 63)); }
    }
    out[o] = 0;
    return o;
}
size_t port_a2w(const char *a, WCHAR *out, size_t n)
{
    size_t o = 0;
    const uint8_t *s = (const uint8_t *)a;
    if (!n) return 0;
    while (s && *s && o + 1 < n) {
        uint32_t c = *s++;
        int k = c >= 0xF0 ? 3 : c >= 0xE0 ? 2 : c >= 0xC0 ? 1 : 0;
        if (k) { c &= 0x3Fu >> k; while (k-- && (*s & 0xC0) == 0x80) c = c << 6 | (*s++ & 63); }
        if (c >= 0x10000) { if (o + 2 >= n) break; c -= 0x10000; out[o++] = (WCHAR)(0xD800 + (c >> 10)); c = 0xDC00 + (c & 0x3FF); }
        out[o++] = (WCHAR)c;
    }
    out[o] = 0;
    return o;
}
int port_wcsicmp(const WCHAR *a, const WCHAR *b)
{
    for (;; a++, b++) {
        int x = *a >= 'A' && *a <= 'Z' ? *a + 32 : *a, y = *b >= 'A' && *b <= 'Z' ? *b + 32 : *b;
        if (x != y || !x) return x - y;
    }
}
double port_wtof(const WCHAR *s) { char b[128]; port_w2a(s, b, sizeof b); return atof(b); }
int port_snwprintf(WCHAR *out, size_t n, const WCHAR *fmt, ...)
{
    char f[2048], piece[2048], *res = (char *)malloc(8192);
    size_t o = 0, i, wn;
    va_list ap;
    if (!res) return -1;
    port_w2a(fmt, f, sizeof f);
    va_start(ap, fmt);
    for (i = 0; f[i] && o < 8000; ) {
        char spec[32];
        size_t k = 0;
        int l = 0, h = 0;
        if (f[i] != '%') { res[o++] = f[i++]; continue; }
        if (f[i + 1] == '%') { res[o++] = '%'; i += 2; continue; }
        spec[k++] = f[i++];
        while (f[i] && strchr("-+ #0123456789.*", f[i]) && k < 24) spec[k++] = f[i++];
        while (f[i] == 'l' || f[i] == 'h' || f[i] == 'z') { if (f[i] == 'l') l++; else if (f[i] == 'h') h = 1; else l = 2; i++; }
        {
            char c = f[i] ? f[i++] : 0;
            if (c == 's' || c == 'S') {
                const void *a;
                int prec = -1;
                char t[2048];
                if (strstr(spec, ".*")) { prec = va_arg(ap, int); spec[strstr(spec, ".*") - spec] = 0; }
                a = va_arg(ap, const void *);
                if ((c == 's' && !h) || (c == 'S' && l)) port_w2a((const WCHAR *)a, t, sizeof t); else snprintf(t, sizeof t, "%s", a ? (const char *)a : "");
                if (prec >= 0 && (size_t)prec < strlen(t)) t[prec] = 0;
                snprintf(piece, sizeof piece, "%s", t);
            } else if (c == 'c') { piece[0] = (char)va_arg(ap, int); piece[1] = 0; }
            else if (strchr("eEfgG", c) && c) { spec[k++] = c; spec[k] = 0; snprintf(piece, sizeof piece, spec, va_arg(ap, double)); }
            else if (c) {
                if (l >= 2) { spec[k++] = 'l'; spec[k++] = 'l'; }
                spec[k++] = c; spec[k] = 0;
                if (c == 'p') snprintf(piece, sizeof piece, "%p", va_arg(ap, void *));
                else if (l >= 2) snprintf(piece, sizeof piece, spec, va_arg(ap, long long));
                else snprintf(piece, sizeof piece, spec, va_arg(ap, int));       /* a Windows long is 32 bits */
            } else break;
        }
        o += (size_t)snprintf(res + o, 8192 - o, "%s", piece);
    }
    va_end(ap);
    res[o < 8191 ? o : 8191] = 0;
    wn = port_a2w(res, out, n);
    free(res);
    return (int)wn;
}
DWORD GetFileAttributesW(LPCWSTR p) { char b[1024]; port_w2a(p, b, sizeof b); return GetFileAttributesA(b); }
BOOL  CreateDirectoryW(LPCWSTR p, void *sa) { char b[1024]; port_w2a(p, b, sizeof b); return CreateDirectoryA(b, sa); }
BOOL  DeleteFileW(LPCWSTR p) { char b[1024]; port_w2a(p, b, sizeof b); return DeleteFileA(b); }
BOOL  MoveFileExW(LPCWSTR a, LPCWSTR c, DWORD f) { char b[1024], d[1024]; port_w2a(a, b, sizeof b); port_w2a(c, d, sizeof d); return MoveFileExA(b, d, f); }
static void fd_wide(const WIN32_FIND_DATAA *a, WIN32_FIND_DATAW *w)
{
    w->dwFileAttributes = a->dwFileAttributes; w->ftLastWriteTime = a->ftLastWriteTime;
    w->nFileSizeHigh = a->nFileSizeHigh; w->nFileSizeLow = a->nFileSizeLow;
    port_a2w(a->cFileName, w->cFileName, MAX_PATH);
}
HANDLE FindFirstFileW(LPCWSTR p, WIN32_FIND_DATAW *fd)
{
    char b[1024];
    WIN32_FIND_DATAA a;
    HANDLE h;
    port_w2a(p, b, sizeof b);
    if ((h = FindFirstFileA(b, &a)) != INVALID_HANDLE_VALUE) fd_wide(&a, fd);
    return h;
}
BOOL FindNextFileW(HANDLE h, WIN32_FIND_DATAW *fd) { WIN32_FIND_DATAA a; if (!FindNextFileA(h, &a)) return FALSE; fd_wide(&a, fd); return TRUE; }

/* ---- the process ------------------------------------------------------------------------------------------------- */
int _putenv_s(const char *name, const char *value)
{
    char b[1024];
    if (!value || !*value) return unsetenv(name);
    return setenv(name, !strncmp(name, "RECOMP_", 7) && strchr(value, '\\') ? port_path(value, b, sizeof b) : value, 1);     /* folders the toolkit reads */
}
BOOL SetEnvironmentVariableA(LPCSTR name, LPCSTR value) { return (value ? setenv(name, value, 1) : unsetenv(name)) == 0; }
DWORD GetEnvironmentVariableA(LPCSTR name, LPSTR out, DWORD n)
{
    const char *v = getenv(name);
    size_t l = v ? strlen(v) : 0;
    if (!v) { if (n) out[0] = 0; return 0; }
    if (l >= n) return (DWORD)l + 1;
    memcpy(out, v, l + 1);
    return (DWORD)l;
}
void port_set_base(const char *dir) { snprintf(s_base, sizeof s_base, "%s", dir); }
/* With a backslash before the name, which callers look for; port_path turns it back. */
DWORD GetModuleFileNameA(HMODULE m, LPSTR out, DWORD n)
{
    (void)m;
#ifndef __ANDROID__
    if (!s_base[0]) {                                    /* RecompLauncher's folder: beside the program is replaced by updates */
        const char *own = getenv("RECOMPLAUNCHER_DATA");
        if (own && *own) { mkdir(own, 0755); if (!access(own, W_OK)) port_set_base(own); }
    }
#endif
    if (!s_base[0]) {
        char b[1024];
        ssize_t k = readlink("/proc/self/exe", b, sizeof b - 1);
        char *s;
        const char *ai = getenv("APPIMAGE");             /* packed: what it keeps goes in a folder beside the AppImage */
        if (ai && *ai) snprintf(b, sizeof b, "%s", ai); else b[k > 0 ? k : 0] = 0;
        if ((s = strrchr(b, '/')) != NULL) *s = 0;
        if (!b[0]) strcpy(b, ".");
        if (access(b, W_OK)) {                           /* installed where it cannot write: the player's own folder */
            const char *x = getenv("XDG_DATA_HOME"), *h = getenv("HOME");
            char d[1024];
            if (x && *x) snprintf(d, sizeof d, "%s", x); else snprintf(d, sizeof d, "%s/.local/share", h ? h : "");
            mkdir(d, 0755);
            strncat(d, "/MvC2Recomp", sizeof d - strlen(d) - 1);
            mkdir(d, 0755);
            if (!access(d, W_OK)) snprintf(b, sizeof b, "%s", d);
        }
        else if (ai && *ai) {
            size_t n0 = strlen(b);
            snprintf(b + n0, sizeof b - n0, "/MvC2Recomp");
            mkdir(b, 0755);
            if (access(b, W_OK)) b[n0] = 0;
        }
        port_set_base(b);
    }
    return (DWORD)snprintf(out, n, "%s\\mvc2_recomp", s_base);
}
DWORD GetModuleFileNameW(HMODULE m, LPWSTR out, DWORD n) { char b[1024]; GetModuleFileNameA(m, b, sizeof b); return (DWORD)port_a2w(b, out, n); }

/* What comes with the game and belongs in the player's folder (borders, music): put there at the first start of each
 * version, as the Windows installer does. Only packages have it ($APPDIR/usr/share/mvc2-recomp; Android: GameActivity). */
static void ship(const char *from, const char *name)
{
    char src[1200], dst[1200], a[1500], b[1500], was[64] = "";
    static char buf[1 << 16];
    struct dirent *e;
    FILE *f, *g;
    DIR *d;
    size_t k;
    int ok = 1;
    snprintf(src, sizeof src, "%s/%s", from, name);
    snprintf(dst, sizeof dst, "%s/%s", s_base, name);
    snprintf(b, sizeof b, "%s/.shipped", dst);
    if ((f = fopen(b, "r")) != NULL) { if (!fgets(was, sizeof was, f)) was[0] = 0; fclose(f); }
    if (!strcmp(was, MVC2_VERSION) || !(d = opendir(src))) return;
    mkdir(dst, 0755);
    while ((e = readdir(d)) != NULL) {
        if (e->d_name[0] == '.') continue;
        snprintf(a, sizeof a, "%s/%s", src, e->d_name);
        snprintf(b, sizeof b, "%s/%s", dst, e->d_name);
        if (!(f = fopen(a, "rb"))) { ok = 0; continue; }
        if ((g = fopen(b, "wb")) != NULL) {
            while ((k = fread(buf, 1, sizeof buf, f)) > 0) if (fwrite(buf, 1, k, g) != k) ok = 0;
            if (fclose(g)) ok = 0;
        } else ok = 0;
        fclose(f);
    }
    closedir(d);
    snprintf(b, sizeof b, "%s/.shipped", dst);
    if (ok && (g = fopen(b, "w")) != NULL) { fputs(MVC2_VERSION, g); fclose(g); }
}
void port_ship_files(void)
{
    const char *a = getenv("APPDIR");
    char p[1100], from[1100];
    GetModuleFileNameA(NULL, p, sizeof p);               /* sets s_base */
    if (!a || !*a) return;                               /* APPIMAGE is not set in one that was unpacked */
    snprintf(from, sizeof from, "%s/usr/share/mvc2-recomp", a);
    ship(from, "borders");
    ship(from, "music");
    ship(from, "mods");
}

/* ---- settings files ---------------------------------------------------------------------------------------------- */
static pthread_mutex_t s_ini = PTHREAD_MUTEX_INITIALIZER;
static char *ini_read(const char *file)
{
    FILE *f = port_fopen(file, "rb");
    char *t;
    long n;
    if (!f) return NULL;
    fseek(f, 0, SEEK_END); n = ftell(f); fseek(f, 0, SEEK_SET);
    if ((t = (char *)malloc((size_t)n + 1)) != NULL) t[fread(t, 1, (size_t)n, f)] = 0;
    fclose(f);
    return t;
}
static char *trim(char *s) { char *e; while (*s == ' ' || *s == '\t') s++; e = s + strlen(s); while (e > s && strchr(" \t\r\n", e[-1])) *--e = 0; return s; }
DWORD GetPrivateProfileStringA(LPCSTR sec, LPCSTR key, LPCSTR def, LPSTR out, DWORD n, LPCSTR file)
{
    char *t, *l, *next, *found = NULL;
    int in = 0;
    if (!n) return 0;
    pthread_mutex_lock(&s_ini);
    t = ini_read(file);
    if (t && !strncmp(t, "\xEF\xBB\xBF", 3)) memmove(t, t + 3, strlen(t + 3) + 1);
    for (l = t; l && *l && !found; l = next) {
        char *s, *q;
        next = strchr(l, '\n');
        if (next) *next++ = 0;
        s = trim(l);
        if (*s == '[') { q = strchr(s, ']'); if (q) *q = 0; in = !strcasecmp(trim(s + 1), sec); }
        else if (in && *s != ';' && (q = strchr(s, '=')) != NULL) { *q = 0; if (!strcasecmp(trim(s), key)) found = trim(q + 1); }
    }
    if (found && strlen(found) >= 2 && (*found == '"' || *found == '\'') && found[strlen(found) - 1] == *found) { found[strlen(found) - 1] = 0; found++; }
    snprintf(out, n, "%s", found ? found : def ? def : "");
    free(t);
    pthread_mutex_unlock(&s_ini);
    return (DWORD)strlen(out);
}
DWORD GetPrivateProfileStringW(LPCWSTR sec, LPCWSTR key, LPCWSTR def, LPWSTR out, DWORD n, LPCWSTR file)
{
    char s[128], k[128], d[512], f[1024], r[1024];
    port_w2a(sec, s, sizeof s); port_w2a(key, k, sizeof k); port_w2a(def, d, sizeof d); port_w2a(file, f, sizeof f);
    GetPrivateProfileStringA(s, k, d, r, sizeof r, f);
    return (DWORD)port_a2w(r, out, n);
}
UINT GetPrivateProfileIntA(LPCSTR sec, LPCSTR key, int def, LPCSTR file)
{
    char b[64];
    GetPrivateProfileStringA(sec, key, "", b, sizeof b, file);
    return b[0] ? (UINT)strtol(b, NULL, 10) : (UINT)def;
}
BOOL WritePrivateProfileStringA(LPCSTR sec, LPCSTR key, LPCSTR val, LPCSTR file)
{
    char *t, *l, *next, p[1024], tmp[1100];
    int in = 0, done = 0;
    FILE *o;
    pthread_mutex_lock(&s_ini);
    t = ini_read(file);
    port_path(file, p, sizeof p);
    snprintf(tmp, sizeof tmp, "%s.tmp%d", p, (int)getpid());
    if (!(o = fopen(tmp, "wb"))) { free(t); pthread_mutex_unlock(&s_ini); return FALSE; }
    for (l = t; l && *l; l = next) {
        char c[1024], *s, *q;
        next = strchr(l, '\n');
        if (next) *next++ = 0;
        snprintf(c, sizeof c, "%s", l);
        s = trim(c);
        if (*s == '[') {
            if (in && !done && key && val) { fprintf(o, "%s=%s\r\n", key, val); done = 1; }
            q = strchr(s, ']'); if (q) *q = 0;
            in = !strcasecmp(trim(s + 1), sec);
            if (in && !key) continue;
        } else if (in) {
            if (!key) continue;                                   /* the whole section goes */
            if (*s != ';' && (q = strchr(s, '=')) != NULL) {
                *q = 0;
                if (!strcasecmp(trim(s), key)) { if (val && !done) fprintf(o, "%s=%s\r\n", key, val); done = 1; continue; }
            }
        }
        { size_t n = strlen(l); if (n && l[n - 1] == '\r') l[n - 1] = 0; }
        fprintf(o, "%s\r\n", l);
    }
    if (!done && key && val) { if (!in) fprintf(o, "[%s]\r\n", sec); fprintf(o, "%s=%s\r\n", key, val); }
    fclose(o);
    free(t);
    done = rename(tmp, p) == 0;
    pthread_mutex_unlock(&s_ini);
    return done;
}

int port_ioctlsocket(int s, long cmd, u_long *v)
{
    int fl = fcntl(s, F_GETFL, 0), x = (int)*v;
    if (cmd == (long)FIONBIO) return fcntl(s, F_SETFL, x ? fl | O_NONBLOCK : fl & ~O_NONBLOCK);
    if (ioctl(s, (unsigned long)cmd, &x) < 0) return -1;
    *v = (u_long)x;
    return 0;
}

/* ---- a picture file as B8G8R8A8, straight alpha (mvc2_borders.c): PNG and BMP ---- */
#include <SDL3/SDL.h>
