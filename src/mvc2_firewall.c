/* mvc2_firewall.c -- Windows Firewall rules for the game, so other players reach it on every network (Hamachi, Radmin
 * and ZeroTier adapters are usually "Public" networks, which the first-run firewall question leaves closed).
 *
 * Two rules named FW_NAME, for this mvc2_recomp.exe, TCP and UDP in, on every network profile: what netplay (the host's
 * port, the room's matches) and spectating need. Adding them needs an administrator, so:
 *   - mvc2_recomp.exe --open-firewall   adds them and exits (0: done); --close-firewall removes them. Setup runs it
 *     (its "Open the firewall" task), elevated;
 *   - the F1 menu's button (mvc2_fw_open) starts that elevated: Windows asks the player (UAC), then the menu checks.
 * mvc2_fw_state() is what the menu shows; mvc2_fw_check() looks again, on its own thread (netsh takes a moment).
 */
#include <windows.h>
#include <shellapi.h>
#include <stdio.h>
#include <string.h>
#include <stdlib.h>

#pragma comment(lib, "shell32.lib")

#define FW_NAME "Marvel vs. Capcom 2 (MvC2 Recomp)"
#define FW_SERVER "MvC2 Recomp server"           /* mvc2_server.exe and mvc2_server_cli.exe beside the game (lobby/) */

enum { FW_UNKNOWN, FW_OPEN, FW_CLOSED, FW_ASKING, FW_DECLINED, FW_FAILED };
static volatile LONG s_state, s_busy;

/* Runs a command line hidden, its output into out (may be NULL): the exit code, or -1. */
static int run_hidden(const char *line, char *out, size_t n)
{
    SECURITY_ATTRIBUTES sa = { sizeof sa, NULL, TRUE };
    HANDLE rd = NULL, wr = NULL;
    STARTUPINFOA si;
    PROCESS_INFORMATION pi;
    char cmd[2048];
    DWORD code = (DWORD)-1, got;
    size_t k = 0;
    if (!CreatePipe(&rd, &wr, &sa, 0)) return -1;
    SetHandleInformation(rd, HANDLE_FLAG_INHERIT, 0);
    memset(&si, 0, sizeof si);
    si.cb = sizeof si;
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdOutput = wr; si.hStdError = wr;
    snprintf(cmd, sizeof cmd, "%s", line);
    if (!CreateProcessA(NULL, cmd, NULL, NULL, TRUE, CREATE_NO_WINDOW, NULL, NULL, &si, &pi)) { CloseHandle(rd); CloseHandle(wr); return -1; }
    CloseHandle(wr);
    for (;;) {                                         /* read it all (else netsh can wait on a full pipe) */
        char tmp[1024];
        if (!ReadFile(rd, tmp, sizeof tmp, &got, NULL) || !got) break;
        if (out && n) { size_t c = got < n - 1 - k ? got : n - 1 - k; memcpy(out + k, tmp, c); k += c; }
    }
    if (out && n) out[k] = 0;
    WaitForSingleObject(pi.hProcess, 20000);
    GetExitCodeProcess(pi.hProcess, &code);
    CloseHandle(pi.hProcess); CloseHandle(pi.hThread); CloseHandle(rd);
    return (int)code;
}

static void exe_path(char *p, size_t n)
{
    GetModuleFileNameA(NULL, p, (DWORD)n);
}

static void fw_remove(void)
{
    run_hidden("netsh advfirewall firewall delete rule name=\"" FW_NAME "\"", NULL, 0);
    run_hidden("netsh advfirewall firewall delete rule name=\"" FW_SERVER "\"", NULL, 0);
}

/* TCP and UDP in, every network, for one program: 1 if both were added. */
static int fw_add_program(const char *name, const char *exe)
{
    char c[1200];
    int bad = 0;
    snprintf(c, sizeof c, "netsh advfirewall firewall add rule name=\"%s\" dir=in action=allow program=\"%s\" "
             "protocol=TCP profile=any", name, exe);
    bad |= run_hidden(c, NULL, 0) != 0;
    snprintf(c, sizeof c, "netsh advfirewall firewall add rule name=\"%s\" dir=in action=allow program=\"%s\" "
             "protocol=UDP profile=any", name, exe);
    bad |= run_hidden(c, NULL, 0) != 0;
    return !bad;
}

static int fw_add(void)
{
    static const char *const servers[] = { "mvc2_server.exe", "mvc2_server_cli.exe" };
    char exe[MAX_PATH], srv[MAX_PATH + 32], *sl;
    int ok, i;
    exe_path(exe, sizeof exe);
    fw_remove();
    ok = fw_add_program(FW_NAME, exe);
    /* the room server, when it is installed beside the game: players reach it the same way (its web page keeps its
     * own limit, web_access) */
    for (i = 0; i < 2; i++) {
        snprintf(srv, sizeof srv, "%s", exe);
        if ((sl = strrchr(srv, '\\')) == NULL) continue;
        snprintf(sl + 1, sizeof srv - (size_t)(sl + 1 - srv), "%s", servers[i]);
        if (GetFileAttributesA(srv) != INVALID_FILE_ATTRIBUTES) ok &= fw_add_program(FW_SERVER, srv);
    }
    return ok;
}

/* --open-firewall / --close-firewall: the exit code; -1: neither was asked. */
int mvc2_firewall_cmd(void)
{
    const char *cl = GetCommandLineA();
    if (strstr(cl, "--open-firewall")) return fw_add() ? 0 : 1;
    if (strstr(cl, "--close-firewall")) { fw_remove(); return 0; }
    return -1;
}

/* Both rules there, for this exe. */
static int fw_present(void)
{
    static char out[64 * 1024];
    char exe[MAX_PATH], *p;
    int tcp = 0, udp = 0;
    exe_path(exe, sizeof exe);
    if (run_hidden("netsh advfirewall firewall show rule name=\"" FW_NAME "\" verbose", out, sizeof out) != 0) return 0;
    CharLowerA(out); CharLowerA(exe);
    if (!strstr(out, exe)) return 0;                   /* rules for another copy of the game */
    for (p = out; (p = strstr(p, "tcp")) != NULL; p++) tcp = 1;
    for (p = out; (p = strstr(p, "udp")) != NULL; p++) udp = 1;
    return tcp && udp;
}

static DWORD WINAPI check_thread(LPVOID u)
{
    (void)u;
    InterlockedExchange(&s_state, fw_present() ? FW_OPEN : FW_CLOSED);
    InterlockedExchange(&s_busy, 0);
    return 0;
}

static DWORD WINAPI open_thread(LPVOID u)
{
    char exe[MAX_PATH];
    SHELLEXECUTEINFOA se;
    (void)u;
    exe_path(exe, sizeof exe);
    memset(&se, 0, sizeof se);
    se.cbSize = sizeof se;
    se.fMask = SEE_MASK_NOCLOSEPROCESS | SEE_MASK_FLAG_NO_UI;
    se.lpVerb = "runas";                               /* Windows asks the player: an administrator adds the rules */
    se.lpFile = exe;
    se.lpParameters = "--open-firewall";
    se.nShow = SW_HIDE;
    if (!ShellExecuteExA(&se)) {
        InterlockedExchange(&s_state, GetLastError() == ERROR_CANCELLED ? FW_DECLINED : FW_FAILED);
        fprintf(stderr, "[FIREWALL] %s\n", s_state == FW_DECLINED ? "not allowed (Windows asked, the answer was no)" : "could not ask Windows");
        InterlockedExchange(&s_busy, 0);
        return 0;
    }
    if (se.hProcess) { WaitForSingleObject(se.hProcess, 60000); CloseHandle(se.hProcess); }
    InterlockedExchange(&s_state, fw_present() ? FW_OPEN : FW_FAILED);
    fprintf(stderr, "[FIREWALL] %s\n", s_state == FW_OPEN ? "open: TCP and UDP in, on every network" : "the rules did not take");
    InterlockedExchange(&s_busy, 0);
    return 0;
}

static void start(LPTHREAD_START_ROUTINE f)
{
    HANDLE h;
    if (InterlockedCompareExchange(&s_busy, 1, 0)) return;
    if ((h = CreateThread(NULL, 0, f, NULL, 0, NULL)) != NULL) CloseHandle(h);
    else InterlockedExchange(&s_busy, 0);
}

int  mvc2_fw_state(void) { return s_busy && s_state == FW_ASKING ? FW_ASKING : (int)s_state; }
int  mvc2_fw_busy(void) { return s_busy != 0; }
void mvc2_fw_check(void) { if (s_state != FW_OPEN) start(check_thread); }
void mvc2_fw_open(void)
{
    if (s_busy) return;
    InterlockedExchange(&s_state, FW_ASKING);
    start(open_thread);
}
