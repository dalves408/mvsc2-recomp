/*
 * lobby_update.c -- a newer version of the server: looked for on the project's GitHub page, and put in from the web UI.
 * Included by mvc2_lobby.c.
 *
 * Looking: GitHub's "latest release", a minute after the start and once a day (update_check=0: only when the operator
 * asks). Nothing about this server is sent but the request itself.
 * Updating (the operator's button; never by itself): the release's file is downloaded, must have the SHA-256 GitHub gives
 * for it, must start and say its version (--version), and then takes this program's place; the old one is kept beside it
 * (.old). The server starts again: players' games connect again by themselves. What can be updated so:
 *   an AppImage          the file itself (MvC2-Server-<arch>.AppImage), and the bots' game when that is an AppImage too
 *   Windows              mvc2_server.exe and mvc2_server_cli.exe, from the release's ZIP
 * A container can't replace its own image, and a build of one's own is not touched: the page says what to do.
 * The transfer is done by curl or wget on Linux and by WinHTTP on Windows, on a thread of its own.
 * MVC2_LOBBY_UPDATE_URL=<http://127.0.0.1:port> (tests): instead of GitHub.
 */
#include "lobby_version.h"
#ifdef _WIN32
#include <winhttp.h>
#else
#include <sys/wait.h>
#include <sys/stat.h>
#include <sys/utsname.h>
#endif
#define UPD_REPO "dalves408/mvsc2-recomp"

enum { UPD_IDLE, UPD_CHECKING, UPD_NEWEST, UPD_NEWER, UPD_LOADING, UPD_READY, UPD_FAILED };
static volatile int g_upd, g_upd_restart;     /* the state; the server starts again as the new version */
static char g_upd_latest[24], g_upd_err[200], g_upd_part[300];     /* written by the thread before it sets the state */
static char g_upd_by[33];
static long long g_upd_size;
static time_t g_upd_when;
static uint64_t g_upd_next;

static const char *upd_test(void) { const char *u = getenv("MVC2_LOBBY_UPDATE_URL"); return u && !strncmp(u, "http://127.0.0.1:", 17) ? u : NULL; }
static int ver_num(const char *v, int n[3]) { char c; if (*v == 'v') v++; return sscanf(v, "%4d.%4d.%4d%c", &n[0], &n[1], &n[2], &c) == 3 && n[0] >= 0 && n[1] >= 0 && n[2] >= 0; }
static int ver_newer(const char *a, const char *b)
{
    int x[3], y[3], i;
    if (!ver_num(a, x) || !ver_num(b, y)) return 0;
    for (i = 0; i < 3; i++) if (x[i] != y[i]) return x[i] > y[i];
    return 0;
}

/* How this server can be updated: 'A' an AppImage, 'W' Windows, 'D' a container, 0 not from here. */
static int upd_kind(void)
{
#ifdef _WIN32
    return 'W';
#else
    const char *a = getenv("APPIMAGE");
    if (a && *a) return 'A';
    if (getenv("MVC2_LOBBY_DOCKER") || !access("/.dockerenv", F_OK)) return 'D';
    return 0;
#endif
}

#ifndef _WIN32
/* Runs a program (no shell) and waits: its exit code, -1 when it can't be run or takes too long. out: its first line. */
static int upd_run(char *const argv[], int secs, char *out, size_t on)
{
    int fd[2] = { -1, -1 }, st = 0, k;
    size_t n = 0;
    pid_t p;
    if (pipe(fd)) return -1;
    p = fork();
    if (p < 0) { close(fd[0]); close(fd[1]); return -1; }
    if (!p) {
        int nul = open("/dev/null", O_RDWR), i;
        dup2(nul, 0); dup2(fd[1], 1); dup2(nul, 2);
        for (i = 3; i < 1024; i++) close(i);
        signal(SIGPIPE, SIG_DFL);
        execvp(argv[0], argv);
        _exit(127);
    }
    close(fd[1]);
    fcntl(fd[0], F_SETFL, O_NONBLOCK);
    for (k = 0; k < secs * 10; k++) {
        char b[256];
        ssize_t r;
        while ((r = read(fd[0], b, sizeof b)) > 0) { size_t c = out && n + (size_t)r < on ? (size_t)r : 0; if (c) { memcpy(out + n, b, c); n += c; } }
        if (waitpid(p, &st, WNOHANG) == p) break;
        usleep(100000);
    }
    if (k == secs * 10) { kill(p, SIGKILL); waitpid(p, &st, 0); st = -1; }
    else { ssize_t r; while (out && n + 1 < on && (r = read(fd[0], out + n, on - 1 - n)) > 0) n += (size_t)r; }
    close(fd[0]);
    if (out && on) { out[n < on ? n : on - 1] = 0; out[strcspn(out, "\r\n")] = 0; }
    return st == -1 ? -1 : WIFEXITED(st) ? WEXITSTATUS(st) : -1;
}
#endif

/* An address into a file; 0, or why not in g_upd_err. */
static int upd_get(const char *url, const char *file)
{
#ifndef _WIN32
    char *curl[] = { "curl", "-fsSL", "--proto", upd_test() ? "=http" : "=https", "--connect-timeout", "20", "--speed-time", "60", "--speed-limit", "100",
                     "-A", "mvc2-server", "-o", (char *)file, (char *)url, NULL };
    char *wget[] = { "wget", "-q", "-T", "30", "-t", "2", "-U", "mvc2-server", "-O", (char *)file, (char *)url, NULL };
    int r = upd_run(curl, 1800, NULL, 0);
    if (r == 127) r = upd_run(wget, 1800, NULL, 0);
    if (r == 127) { snprintf(g_upd_err, sizeof g_upd_err, "This computer has neither curl nor wget: install one of them."); return 1; }
    if (r) { snprintf(g_upd_err, sizeof g_upd_err, "GitHub could not be reached, or the download broke off."); return 1; }
    return 0;
#else
    HINTERNET s = NULL, c = NULL, q = NULL;
    URL_COMPONENTS u;
    wchar_t w[600], host[200], path[500];
    char buf[16384];
    DWORD got, code = 0, cl = sizeof code, wr;
    int ok = 0;
    HANDLE f = CreateFileA(file, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, 0, NULL);
    if (f == INVALID_HANDLE_VALUE) { snprintf(g_upd_err, sizeof g_upd_err, "%s can't be written.", file); return 1; }
    MultiByteToWideChar(CP_UTF8, 0, url, -1, w, 600);
    memset(&u, 0, sizeof u);
    u.dwStructSize = sizeof u; u.lpszHostName = host; u.dwHostNameLength = 200; u.lpszUrlPath = path; u.dwUrlPathLength = 500;
    if (WinHttpCrackUrl(w, 0, 0, &u) &&
        (s = WinHttpOpen(L"mvc2-server", WINHTTP_ACCESS_TYPE_DEFAULT_PROXY, WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0)) != NULL &&
        WinHttpSetTimeouts(s, 20000, 20000, 60000, 60000) &&
        (c = WinHttpConnect(s, host, u.nPort, 0)) != NULL &&
        (q = WinHttpOpenRequest(c, L"GET", path, NULL, WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, u.nScheme == INTERNET_SCHEME_HTTPS ? WINHTTP_FLAG_SECURE : 0)) != NULL &&
        WinHttpSendRequest(q, WINHTTP_NO_ADDITIONAL_HEADERS, 0, NULL, 0, 0, 0) && WinHttpReceiveResponse(q, NULL) &&
        WinHttpQueryHeaders(q, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, NULL, &code, &cl, NULL) && code == 200)
        for (;;) {
            if (!WinHttpReadData(q, buf, sizeof buf, &got)) break;
            if (!got) { ok = 1; break; }
            if (!WriteFile(f, buf, got, &wr, NULL) || wr != got) break;
        }
    if (q) WinHttpCloseHandle(q);
    if (c) WinHttpCloseHandle(c);
    if (s) WinHttpCloseHandle(s);
    CloseHandle(f);
    if (!ok) snprintf(g_upd_err, sizeof g_upd_err, "GitHub could not be reached, or the download broke off.");
    return !ok;
#endif
}

/* The release's description (GitHub's JSON): the version, and a file's size and SHA-256 in hex. */
static char *upd_text(const char *file)
{
    char *t = NULL;
    long n;
    FILE *f = fopen(file, "rb");
    if (!f) return NULL;
    fseek(f, 0, SEEK_END); n = ftell(f); fseek(f, 0, SEEK_SET);
    if (n > 0 && n < (4 << 20) && (t = (char *)malloc((size_t)n + 1)) != NULL) t[fread(t, 1, (size_t)n, f)] = 0;
    fclose(f);
    return t;
}
static const char *json_after(const char *p, const char *key)      /* past "key": and blanks */
{
    char k[64];
    snprintf(k, sizeof k, "\"%s\"", key);
    if (!p || !(p = strstr(p, k))) return NULL;
    p += strlen(k);
    while (*p == ' ' || *p == ':' || *p == '\n' || *p == '\r' || *p == '\t') p++;
    return p;
}
static int upd_asset(const char *json, const char *name, char sha[65], long long *size)
{
    const char *p = json, *end, *d;
    size_t n = strlen(name);
    while ((p = json_after(p, "name")) != NULL) {
        if (*p != '"' || strncmp(p + 1, name, n) || p[n + 1] != '"') continue;
        end = json_after(p, "browser_download_url");
        if ((d = json_after(p, "size")) != NULL && (!end || d < end)) *size = atoll(d);
        d = json_after(p, "digest");
        if (!d || (end && d > end) || strncmp(d, "\"sha256:", 8)) return 0;
        snprintf(sha, 65, "%.64s", d + 8);
        return strspn(sha, "0123456789abcdef") == 64;
    }
    return 0;
}
static int upd_look(char **json)              /* the thread: 0 and the text, or an error */
{
    char p[600], url[300], tag[24];
    const char *t;
    int n[3];
    path_of(p, sizeof p, "update.json");
    snprintf(url, sizeof url, "%s/repos/" UPD_REPO "/releases/latest", upd_test() ? upd_test() : "https://api.github.com");
    if (upd_get(url, p)) { remove(p); return 1; }
    *json = upd_text(p);
    remove(p);
    t = json_after(*json, "tag_name");
    tag[0] = 0;
    if (t && *t == '"') snprintf(tag, sizeof tag, "%.*s", (int)strcspn(t + 1, "\""), t + 1);
    if (!ver_num(tag, n)) { free(*json); *json = NULL; snprintf(g_upd_err, sizeof g_upd_err, "GitHub's answer was not understood."); return 1; }
    snprintf(g_upd_latest, sizeof g_upd_latest, "%d.%d.%d", n[0], n[1], n[2]);
    g_upd_when = time(NULL);
    return 0;
}

static int upd_fetch(const char *json, const char *name, const char *to)   /* a file of the release, checked */
{
    char url[400], want[65], have[65];
    uint8_t h[32], buf[16384];
    long long size = 0;
    size_t r;
    Sha256 s;
    FILE *f;
    if (!upd_asset(json, name, want, &size)) { snprintf(g_upd_err, sizeof g_upd_err, "The release has no %s to update from.", name); return 1; }
    snprintf(g_upd_part, sizeof g_upd_part, "%s", to);
    g_upd_size = size;
    snprintf(url, sizeof url, "%s/" UPD_REPO "/releases/download/v%s/%s", upd_test() ? upd_test() : "https://github.com", g_upd_latest, name);
    if (upd_get(url, to)) { remove(to); return 1; }
    if (!(f = fopen(to, "rb"))) { snprintf(g_upd_err, sizeof g_upd_err, "%s can't be read.", to); return 1; }
    sha_init(&s);
    while ((r = fread(buf, 1, sizeof buf, f)) > 0) sha_add(&s, buf, r);
    fclose(f);
    sha_end(&s, h);
    to_hex(h, 32, have);
    if (strcmp(have, want)) { remove(to); snprintf(g_upd_err, sizeof g_upd_err, "The downloaded file is not the one GitHub lists (its SHA-256 is different). Nothing was changed."); return 1; }
    return 0;
}

#ifdef _WIN32
static int upd_put(const char *neu, const char *file)      /* neu in file's place; the old one, maybe running, as .old */
{
    char old[MAX_PATH + 8];
    snprintf(old, sizeof old, "%s.old", file);
    DeleteFileA(old);
    if (!MoveFileExA(file, old, MOVEFILE_REPLACE_EXISTING)) return 1;
    if (CopyFileA(neu, file, FALSE)) return 0;
    DeleteFileA(file);
    MoveFileExA(old, file, 0);
    return 1;
}
static int upd_install(const char *json)
{
    char zip[600], dir[600], name[80], cmd[2600], exe[MAX_PATH], here[MAX_PATH], sys[MAX_PATH], neu[700], tgt[MAX_PATH + 40], *b;
    static const char *const files[] = { "mvc2_server_cli.exe", "mvc2_server.exe" };
    int i, put = 0, bad = 0;
    DWORD code = 1;
    STARTUPINFOA si;
    PROCESS_INFORMATION pi;
    GetModuleFileNameA(NULL, exe, sizeof exe);
    snprintf(here, sizeof here, "%s", exe);
    if ((b = strrchr(here, '\\')) != NULL) *b = 0;
    path_of(zip, sizeof zip, "update.zip");
    path_of(dir, sizeof dir, "update");
    snprintf(name, sizeof name, "MvC2-v%s-Windows-x64.zip", g_upd_latest);
    if (upd_fetch(json, name, zip)) return 1;
    make_dir(dir);
    GetSystemDirectoryA(sys, sizeof sys);
    snprintf(cmd, sizeof cmd, "\"%s\\tar.exe\" -xf \"%s\" -C \"%s\" mvc2_server.exe mvc2_server_cli.exe", sys, zip, dir);
    i = run_hidden(cmd);
    DeleteFileA(zip);
    if (i) { snprintf(g_upd_err, sizeof g_upd_err, "The release's ZIP could not be opened."); return 1; }
    snprintf(cmd, sizeof cmd, "\"%s\\mvc2_server_cli.exe\" --version", dir);       /* it starts here */
    memset(&si, 0, sizeof si); si.cb = sizeof si;
    if (CreateProcessA(NULL, cmd, NULL, NULL, FALSE, CREATE_NO_WINDOW, NULL, NULL, &si, &pi)) {
        if (WaitForSingleObject(pi.hProcess, 20000)) TerminateProcess(pi.hProcess, 1);
        GetExitCodeProcess(pi.hProcess, &code);
        CloseHandle(pi.hThread); CloseHandle(pi.hProcess);
    }
    if (code) { snprintf(g_upd_err, sizeof g_upd_err, "The new version does not start on this PC. Nothing was changed."); bad = 1; }
    for (i = 0; i < 2 && !bad; i++) {
        snprintf(neu, sizeof neu, "%s\\%s", dir, files[i]);
        snprintf(tgt, sizeof tgt, "%s\\%s", here, files[i]);
        if (GetFileAttributesA(tgt) == INVALID_FILE_ATTRIBUTES) continue;
        if (upd_put(neu, tgt)) { snprintf(g_upd_err, sizeof g_upd_err, "%s can't be replaced: this account may not write there. Update with the release's Setup.", files[i]); bad = 1; } else put++;
    }
    if (bad && put) {                                    /* only one of the two: back */
        char old[MAX_PATH + 48];
        snprintf(tgt, sizeof tgt, "%s\\%s", here, files[0]);
        snprintf(old, sizeof old, "%s.old", tgt);
        MoveFileExA(old, tgt, MOVEFILE_REPLACE_EXISTING);
    }
    for (i = 0; i < 2; i++) { snprintf(neu, sizeof neu, "%s\\%s", dir, files[i]); DeleteFileA(neu); }
    RemoveDirectoryA(dir);
    if (!bad && !put) { snprintf(g_upd_err, sizeof g_upd_err, "This is not the released mvc2_server.exe: update it by hand."); bad = 1; }
    return bad;
}
#else
static int upd_appimage(const char *json, const char *name, const char *file, int try_it)
{
    char neu[700], old[700], says[64] = "";
    struct stat st;
    snprintf(neu, sizeof neu, "%s.new", file);
    snprintf(old, sizeof old, "%s.old", file);
    if (stat(file, &st)) { snprintf(g_upd_err, sizeof g_upd_err, "%s is not there.", file); return 1; }
    {
        FILE *f = fopen(neu, "wb");
        if (!f) { snprintf(g_upd_err, sizeof g_upd_err, "The folder of %s can't be written by the account the server runs as.", file); return 1; }
        fclose(f);
    }
    if (upd_fetch(json, name, neu)) { remove(neu); return 1; }
    if (chown(neu, st.st_uid, st.st_gid)) { /* it stays this account's */ }
    chmod(neu, (st.st_mode & 0777) | 0100);
    if (try_it) {
        char *argv[] = { neu, "--version", NULL };
        if (upd_run(argv, 30, says, sizeof says) || !strstr(says, g_upd_latest)) {
            remove(neu);
            snprintf(g_upd_err, sizeof g_upd_err, "The new version does not start on this computer. Nothing was changed.");
            return 1;
        }
    }
    remove(old);
    if (link(file, old)) { /* a file system without links: no copy of the old one */ }
    if (rename(neu, file)) { remove(neu); snprintf(g_upd_err, sizeof g_upd_err, "%s can't be replaced.", file); return 1; }
    return 0;
}
static int upd_install(const char *json)
{
    struct utsname u;
    char name[80];
    size_t n = strlen(S.bot_program);
    uname(&u);
    if (n > 9 && !strcmp(S.bot_program + n - 9, ".AppImage")) {      /* the bots' game first: the same version as the players' */
        snprintf(name, sizeof name, "MvC2-Recomp-%s-%s.AppImage", g_upd_latest, u.machine);
        if (upd_appimage(json, name, S.bot_program, 0)) return 1;
    }
    snprintf(name, sizeof name, "MvC2-Server-%s.AppImage", u.machine);
    return upd_appimage(json, name, getenv("APPIMAGE"), 1);
}
#endif

/* The thread: a look (a = NULL), or the update. */
static
#ifdef _WIN32
DWORD WINAPI
#else
void *
#endif
upd_thread(void *a)
{
    char *json = NULL;
    int st;
    g_upd_err[0] = 0;
    if (upd_look(&json)) st = UPD_FAILED;
    else if (!ver_newer(g_upd_latest, LOBBY_VERSION)) st = UPD_NEWEST;
    else if (!a) st = UPD_NEWER;
    else { g_upd = UPD_LOADING; st = upd_install(json) ? UPD_FAILED : UPD_READY; }
    free(json);
    g_upd = st;
    return 0;
}
static void upd_start(int install)
{
    if (g_upd == UPD_CHECKING || g_upd == UPD_LOADING || g_upd == UPD_READY) return;
    g_upd = install ? UPD_LOADING : UPD_CHECKING;
    g_upd_size = 0; g_upd_part[0] = 0;
    g_upd_next = now_ms() + 24 * 3600 * 1000ull;
#ifdef _WIN32
    { HANDLE th = CreateThread(NULL, 0, upd_thread, install ? (void *)1 : NULL, 0, NULL); if (th) CloseHandle(th); else g_upd = UPD_FAILED; }
#else
    { pthread_t th; if (pthread_create(&th, NULL, upd_thread, install ? (void *)1 : NULL)) g_upd = UPD_FAILED; else pthread_detach(th); }
#endif
}

static void upd_tick(void)
{
    static int last;
    int st = g_upd;
    if (!g_upd_next) g_upd_next = now_ms() + 60000;
    if (S.update_check && now_ms() >= g_upd_next && !S.test_unlimited) upd_start(0);
    if (st == last) return;
    last = st;
    if (st == UPD_NEWER) logf_("version %s is out (this is %s): the web UI's Settings can put it in", g_upd_latest, LOBBY_VERSION);
    else if (st == UPD_FAILED) logf_("update: %s", g_upd_err);
    else if (st == UPD_READY) {
        action_log(g_upd_by, "updated the server from %s to %s", LOBBY_VERSION, g_upd_latest);
        g_upd_restart = 1;
        g_quit = 1;
    }
}

/* After the server has ended: the new version, started as this one was. Returns when that is somebody else's work. */
static void upd_again(char **argv)
{
#ifdef _WIN32
    STARTUPINFOA si;
    PROCESS_INFORMATION pi;
    (void)argv;
    if (g_service) ExitProcess(1);                       /* the service manager starts it again (--install-service) */
    memset(&si, 0, sizeof si); si.cb = sizeof si;
    if (CreateProcessA(NULL, GetCommandLineA(), NULL, NULL, FALSE, 0, NULL, NULL, &si, &pi)) { CloseHandle(pi.hThread); CloseHandle(pi.hProcess); }
#else
    const char *a = getenv("APPIMAGE");
    int i;
    if (!a) return;
    fflush(stdout); fflush(stderr);
    for (i = 3; i < 1024; i++) close(i);                 /* the old AppImage's mount goes with them */
    { sigset_t none; sigemptyset(&none); sigprocmask(SIG_SETMASK, &none, NULL); }
    execv(a, argv);
    perror("restart");
#endif
}

static void upd_state_json(Buf *b)
{
    static const char *const name[] = { "idle", "checking", "newest", "newer", "loading", "ready", "failed" };
    char t[200];
    int st = g_upd, k = upd_kind();
    long long got = 0;
    if (st == UPD_LOADING && g_upd_part[0] && g_upd_size > 0) { FILE *f = fopen(g_upd_part, "rb"); if (f) { fseek(f, 0, SEEK_END); got = ftell(f); fclose(f); } }
    buf_add(b, ",\"update\":{", 11);
    jkv_str(b, "version", LOBBY_VERSION, 0);
    jkv_str(b, "state", name[st], 1);
    jkv_str(b, "latest", st == UPD_CHECKING ? "" : g_upd_latest, 1);
    jkv_str(b, "error", st == UPD_FAILED ? g_upd_err : "", 1);
    snprintf(t, sizeof t, ",\"newer\":%d,\"auto\":%d,\"when\":%lld,\"pct\":%d,\"kind\":\"%s\"}", ver_newer(g_upd_latest, LOBBY_VERSION), S.update_check, (long long)g_upd_when,
             g_upd_size > 0 ? (int)(got * 100 / g_upd_size) : 0, k == 'A' ? "appimage" : k == 'W' ? "windows" : k == 'D' ? "docker" : "other");
    buf_add(b, t, strlen(t));
}
static const char *upd_action(const Account *a, const char *act)
{
    if (!strcmp(act, "upd_check")) { upd_start(0); return NULL; }
    if (!strcmp(act, "upd_go")) {
        if (upd_kind() != 'A' && upd_kind() != 'W') return "this server can't update itself";
        if (!ver_newer(g_upd_latest, LOBBY_VERSION)) return "there is no newer version";
        if (g_upd == UPD_LOADING || g_upd == UPD_READY) return "it is updating already";
        snprintf(g_upd_by, sizeof g_upd_by, "%s", a->name);
        action_log(a->name, "started the update to %s", g_upd_latest);
        upd_start(1);
        return NULL;
    }
    return "unknown action";
}
