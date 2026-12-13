/* mvc2_room.c -- the game's side of a lobby room (docs/LOBBY.md; the server is lobby/mvc2_lobby.c).
 *
 * The game joins a room with --lobby <address>[:port] (or MVC2_LOBBY=<address>): a thread keeps a TCP connection to the
 * server, answers its pings and reconnects after a drop. Everything else happens on the game's main thread, once a frame
 * (mvc2_room_frame, from mvc2_net_run_frame): the room's messages, and for the two players the match's start and result.
 *
 * Two processes (as CounterStrikeXB keeps one window over its relaunches, src/cs_frame.c there): the program started
 * with --lobby is the room's window (the lobby process): it holds the server's connection, the panel and its chat, and
 * the window; it never boots the game. In its window's left part runs the game, a second copy of this program started
 * with --lobby-child <pipe in>,<pipe out>,<window> (its window a child of the lobby's: RECOMP_FB_PARENT, toolkit patch
 * 0041). The game talks to the server through the lobby: what it sends on the pipe (the same framing as the server's)
 * the lobby passes on, apart from the lobby's own types ('z' start this next, 'k' a key for the panel, 'p' the pads for
 * the letter dial, 'L' join another room or leave: the F1 menu's Network tab); to the game the lobby passes 'G', 'V'
 * and 'I', and 'y' (the pads are the panel's).
 *
 * Every match starts a fresh game: when the server says a match starts ('G' to its two players, 'V' to everyone else),
 * the lobby passes it to the game, which first shows its finish (a spectator plays what it has, a player the KO and
 * the win pose), then says it is done ('z') and ends; the lobby starts the next one once the old one is gone (it
 * holds the game's partition files until then). A game that does not answer within 12 s is ended and the lobby starts
 * the next one itself. The connection to the server stays: the room never sees the player leave. The command line the
 * game is started with adds:
 *   --lobby <address> --lobby-token <token> [--lobby-match <id> | --lobby-watch <id>] --unlock 0|1 [--lobby-auto 0|1]
 *   (a match: the menus walked to Versus' character select), --lobby-after <pid of the game before>, and --host <port>
 *   or --join <address:port> for the players.
 *
 * Players: the game says when the Versus match is on ('S', state=running) and who won ('M'): the side whose three
 * fighters are all down loses; at time up, the side with more health left wins. A result counts once it held for
 * 30 frames, so a frame that a rollback corrects can never decide it. The report carries this side's fight stats
 * (chars, dmg, left, perfect). The host also sends every frame's final inputs, in batches 4 times a second, for the
 * spectators; the server passes them on, and a spectator's game plays them from the session's first frame.
 *
 * Settings (settings.ini [lobby]): server, name, id (made once: this install's identity; stats follow it).
 * Tests: MVC2_LOBBY_ID, MVC2_LOBBY_NAME, MVC2_LOBBY_PORT (the UDP port this game hosts on) override them, and
 * MVC2_LOBBY_AUTOREADY=1 gets in line by itself whenever it can.
 */
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <shellapi.h>
#include <wincrypt.h>
#include <stdint.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "mvc2_fighters.h"
#include "mvc2_room.h"

#pragma comment(lib, "ws2_32.lib")
#pragma comment(lib, "advapi32.lib")

extern ptrdiff_t g_xbox_mem_offset;
#define GP(a)  ((uint8_t *)g_xbox_mem_offset + (uint32_t)(a))
#define G32(a) (*(volatile uint32_t *)GP(a))

extern const char *mvc2_data_dir(void);
extern int  mvc2_net_session(void);
extern int  mvc2_net_watching(void);
extern uint32_t mvc2_net_frame_now(void);
extern uint32_t mvc2_net_confirmed(void);
extern void mvc2_net_watch_feed(uint32_t first, uint32_t count, const uint8_t *d);
extern void mvc2_net_title(const char *s);
extern void mvc2_unlocks_force(int on);

#define PROTO     1
#define MAX_MSG   (4u << 20)

static int  s_on;                          /* in a room (the command line asked for one) */
static char s_server[256];
static char s_token[40];                   /* from the welcome; carried across restarts */
static uint32_t s_match_arg, s_watch_arg;  /* the match this game was started for, as a player or a spectator */
static int  s_side_arg;                    /* 1 or 2: this game's side in s_match_arg */
static int  s_unlock = -1;
static int  s_auto_arg;                    /* --lobby-auto 1: walk the menus to the character select (mvc2_netplay.c) */
static volatile DWORD s_main_tick;         /* when the game's thread last ran a frame (the watchdog) */
static char s_id[40], s_name[40];
static int  s_port = 7000;
static int  s_autoready;
static char s_save_dir_env[MAX_PATH];      /* RECOMP_SAVE_DIR as this game started (a session points it elsewhere) */
static char s_room_unlock = 1;

#define ROLE_LOBBY 1                       /* the room's window: the server's connection, the panel, the game started in it */
#define ROLE_GAME  2                       /* a game in the lobby's window, talking to it on a pipe */
static int  s_role;
static HANDLE s_pipe_in, s_pipe_out;       /* a game's, from and to the lobby */
static volatile LONG s_remote_typing;      /* a game's: the lobby's panel has the pads ('y') */
static CRITICAL_SECTION s_wlock;           /* writes to a pipe */

static CRITICAL_SECTION s_lock;
typedef struct Msg { struct Msg *next; char type, from_game; uint32_t n; uint8_t d[1]; } Msg;
static Msg *s_q_head, *s_q_tail;           /* from the server, for the main thread */
static uint8_t *s_out; static size_t s_out_n, s_out_cap;   /* to the server */
static volatile int s_connected, s_stop;

static RoomView s_view;                    /* what the panel shows (mvc2_room_view_copy, under s_view_cs) */
static CRITICAL_SECTION s_view_cs;

static void logf_(const char *fmt, ...)
{
    char b[600];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(b, sizeof b, fmt, ap);
    va_end(ap);
    fprintf(stderr, "[ROOM] %s\n", b);
}

/* ---- key=value text ---------------------------------------------------------------------------------------------- */
static int kv_get(const char *text, const char *key, char *out, size_t n)
{
    size_t kl = strlen(key);
    const char *p = text;
    while (p && *p) {
        if (!strncmp(p, key, kl) && p[kl] == '=') {
            const char *v = p + kl + 1, *e = strchr(v, '\n');
            size_t l = e ? (size_t)(e - v) : strlen(v);
            if (l >= n) l = n - 1;
            memcpy(out, v, l);
            out[l] = 0;
            return 1;
        }
        p = strchr(p, '\n');
        if (p) p++;
    }
    if (n) out[0] = 0;
    return 0;
}

/* ---- the pipes between the lobby and its game -------------------------------------------------------------------- */
static int pipe_send(HANDLE h, char type, const void *d, size_t n)
{
    uint8_t *b = (uint8_t *)malloc(n + 5);
    uint32_t len = (uint32_t)n + 1;
    DWORD w, at = 0;
    int ok = 1;
    if (!b || !h) { free(b); return 0; }
    memcpy(b, &len, 4); b[4] = (uint8_t)type; memcpy(b + 5, d, n);
    while (at < n + 5) { if (!WriteFile(h, b + at, (DWORD)(n + 5 - at), &w, NULL) || !w) { ok = 0; break; } at += w; }
    free(b);
    return ok;
}
static int pipe_read_full(HANDLE h, void *d, uint32_t n)
{
    DWORD got, at = 0;
    while (at < n) { if (!ReadFile(h, (uint8_t *)d + at, n - at, &got, NULL) || !got) return 0; at += got; }
    return 1;
}
static void queue_msg(char type, int from_game, const uint8_t *d, uint32_t n);
/* Reads one pipe's messages into the queue until it breaks. */
static int pipe_pump(HANDLE h, int from_game)
{
    for (;;) {
        uint32_t len;
        uint8_t t, *d;
        if (!pipe_read_full(h, &len, 4) || len < 1 || len > MAX_MSG || !pipe_read_full(h, &t, 1)) return 0;
        if ((d = (uint8_t *)malloc(len)) == NULL) return 0;
        if (len > 1 && !pipe_read_full(h, d, len - 1)) { free(d); return 0; }
        queue_msg((char)t, from_game, d, len - 1);
        free(d);
    }
}

/* ---- sending (any thread) ---------------------------------------------------------------------------------------- */
static void send_msg(char type, const void *d, size_t n)
{
    uint32_t len = (uint32_t)n + 1;
    if (s_role == ROLE_GAME) {                                     /* through the lobby */
        EnterCriticalSection(&s_wlock);
        pipe_send(s_pipe_out, type, d, n);
        LeaveCriticalSection(&s_wlock);
        return;
    }
    EnterCriticalSection(&s_lock);
    if (s_connected) {
        if (s_out_n + n + 5 > s_out_cap) {
            size_t cap = s_out_cap ? s_out_cap : 65536;
            uint8_t *p;
            while (cap < s_out_n + n + 5) cap *= 2;
            if ((p = (uint8_t *)realloc(s_out, cap)) != NULL) { s_out = p; s_out_cap = cap; }
        }
        if (s_out_n + n + 5 <= s_out_cap) {
            memcpy(s_out + s_out_n, &len, 4);
            s_out[s_out_n + 4] = (uint8_t)type;
            memcpy(s_out + s_out_n + 5, d, n);
            s_out_n += n + 5;
        }
    }
    LeaveCriticalSection(&s_lock);
}
static void send_text(char type, const char *s) { send_msg(type, s, strlen(s)); }

/* ---- the connection thread ---------------------------------------------------------------------------------------- */
static SOCKET connect_to(const char *addr)
{
    char host[256], port[16] = "7400";
    const char *c = strrchr(addr, ':');
    struct addrinfo hints, *res = NULL, *ai;
    SOCKET s = INVALID_SOCKET;
    if (c && !strchr(c + 1, ']') && strchr(addr, ':') == c) {      /* host:port (an IPv6 address needs [..]:port) */
        snprintf(host, sizeof host, "%.*s", (int)(c - addr), addr);
        snprintf(port, sizeof port, "%s", c + 1);
    } else if (addr[0] == '[' && (c = strstr(addr, "]:")) != NULL) {
        snprintf(host, sizeof host, "%.*s", (int)(c - addr - 1), addr + 1);
        snprintf(port, sizeof port, "%s", c + 2);
    } else snprintf(host, sizeof host, "%s", addr);
    memset(&hints, 0, sizeof hints);
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    if (getaddrinfo(host, port, &hints, &res)) return INVALID_SOCKET;
    for (ai = res; ai; ai = ai->ai_next) {
        s = socket(ai->ai_family, SOCK_STREAM, IPPROTO_TCP);
        if (s == INVALID_SOCKET) continue;
        if (!connect(s, ai->ai_addr, (int)ai->ai_addrlen)) break;
        closesocket(s);
        s = INVALID_SOCKET;
    }
    freeaddrinfo(res);
    if (s != INVALID_SOCKET) { BOOL one = TRUE; setsockopt(s, IPPROTO_TCP, TCP_NODELAY, (const char *)&one, sizeof one); }
    return s;
}

static void queue_msg(char type, int from_game, const uint8_t *d, uint32_t n)
{
    Msg *m = (Msg *)malloc(sizeof(Msg) + n);
    if (!m) return;
    m->next = NULL; m->type = type; m->from_game = (char)from_game; m->n = n;
    memcpy(m->d, d, n);
    m->d[n] = 0;
    EnterCriticalSection(&s_lock);
    if (s_q_tail) s_q_tail->next = m; else s_q_head = m;
    s_q_tail = m;
    LeaveCriticalSection(&s_lock);
}
static void queue_in(char type, const uint8_t *d, uint32_t n) { queue_msg(type, 0, d, n); }

static void restart(const char *extra);
static void ini_path(char *out, size_t n);
static DWORD WINAPI game_pipe_thread(LPVOID unused);
static DWORD WINAPI game_watch_thread(LPVOID unused);
/* The watchdog, on the room thread: a game that has run no frame for 20 s is frozen; it starts again, back in the room
 * (the server keeps its place meanwhile). A frozen match is lost either way, but the player is not stuck. */
static void watchdog(void)
{
    static int fired;
    char extra[600];
    DWORD t = s_main_tick;
    if (fired || !t || GetTickCount() - t < 20000) return;
    fired = 1;
    logf_("the game has run no frame for %lu s: starting it again", (GetTickCount() - t) / 1000);
    snprintf(extra, sizeof extra, "--lobby \"%s\" --lobby-token %s%s%s", s_server, s_token, s_unlock >= 0 ? " --unlock " : "",
             s_unlock > 0 ? "1" : s_unlock == 0 ? "0" : "");
    restart(extra);
}

static DWORD WINAPI room_thread(LPVOID unused)
{
    int backoff = 500;
    (void)unused;
    while (!s_stop) {
        SOCKET s = connect_to(s_server);
        uint8_t *in = NULL;
        size_t in_n = 0, in_cap = 0;
        char hello[512];
        if (s == INVALID_SOCKET) {
            static int said;
            if (!said++) logf_("cannot reach the room at %s; trying again", s_server);
            mvc2_net_title("Room: cannot reach the server, trying again");
            Sleep((DWORD)backoff);
            if (backoff < 5000) backoff *= 2;
            continue;
        }
        backoff = 500;
        {
            u_long nb = 1;
            ioctlsocket(s, FIONBIO, &nb);
        }
        EnterCriticalSection(&s_lock);
        s_out_n = 0;
        s_connected = 1;
        LeaveCriticalSection(&s_lock);
        snprintf(hello, sizeof hello, "proto=%d\nbuild=%08x\nid=%s\nname=%s\nport=%d%s%s", PROTO, mvc2_room_build(), s_id, s_name, s_port,
                 s_token[0] ? "\nresume=" : "", s_token);
        send_text('H', hello);
        logf_("connected to %s", s_server);
        while (!s_stop) {
            fd_set rf, wf;
            struct timeval tv = { 0, 20000 };
            int r;
            FD_ZERO(&rf); FD_ZERO(&wf);
            FD_SET(s, &rf);
            EnterCriticalSection(&s_lock);
            if (s_out_n) FD_SET(s, &wf);
            LeaveCriticalSection(&s_lock);
            r = select(0, &rf, &wf, NULL, &tv);
            if (r < 0) break;
            watchdog();
            if (FD_ISSET(s, &rf)) {
                int got;
                if (in_n + 65536 > in_cap) {
                    uint8_t *p = (uint8_t *)realloc(in, in_cap = in_n + 131072);
                    if (!p) break;
                    in = p;
                }
                got = recv(s, (char *)in + in_n, 65536, 0);
                if (got == 0 || (got < 0 && WSAGetLastError() != WSAEWOULDBLOCK)) break;
                if (got > 0) in_n += (size_t)got;
                while (in_n >= 5) {
                    uint32_t len;
                    memcpy(&len, in, 4);
                    if (len < 1 || len > MAX_MSG) { in_n = 0; goto drop; }
                    if (in_n < 4 + (size_t)len) break;
                    if (in[4] == 'P') send_msg('P', in + 5, len - 1);           /* the ping, answered here: no frame delay */
                    else queue_in((char)in[4], in + 5, len - 1);
                    if (in[4] == 'E' || in[4] == 'K') s_stop = 1;              /* refused or kicked: no reconnecting */
                    memmove(in, in + 4 + len, in_n - 4 - len);
                    in_n -= 4 + len;
                }
            }
            EnterCriticalSection(&s_lock);
            while (s_out_n) {
                int w = send(s, (const char *)s_out, (int)(s_out_n > 65536 ? 65536 : s_out_n), 0);
                if (w <= 0) break;
                memmove(s_out, s_out + w, s_out_n - (size_t)w);
                s_out_n -= (size_t)w;
            }
            LeaveCriticalSection(&s_lock);
        }
    drop:
        EnterCriticalSection(&s_lock);
        if (s_stop && s_out_n) { u_long nb = 0; ioctlsocket(s, FIONBIO, &nb); send(s, (const char *)s_out, (int)s_out_n, 0); }
        s_connected = 0;
        s_out_n = 0;
        LeaveCriticalSection(&s_lock);
        closesocket(s);
        free(in);
        if (!s_stop) { logf_("lost the room's connection; reconnecting"); queue_in('#', (const uint8_t *)"", 0); Sleep(500); }
    }
    return 0;
}

/* ---- starting the game again -------------------------------------------------------------------------------------- */
/* This program's command line without its netplay and room switches, then extra. */
static void build_cmd(const char *extra, wchar_t *exe, wchar_t *cmd)
{
    wchar_t w[1024];
    int argc = 0, i;
    LPWSTR *argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    static const wchar_t *with_value[] = { L"--join", L"--delay", L"--lobby", L"--lobby-token", L"--lobby-match", L"--lobby-watch",
                                           L"--lobby-side", L"--unlock", L"--lobby-after", L"--lobby-auto", L"--lobby-child" };
    GetModuleFileNameW(NULL, exe, MAX_PATH);
    _snwprintf(cmd, 4096, L"\"%ls\"", exe);
    for (i = 1; argv && i < argc; i++) {                  /* the command line, without the netplay and room switches */
        size_t n = wcslen(cmd), k;
        int skip = 0;
        if (!_wcsicmp(argv[i], L"--host")) { if (i + 1 < argc && iswdigit(argv[i + 1][0])) i++; continue; }
        for (k = 0; k < sizeof with_value / sizeof with_value[0]; k++) if (!_wcsicmp(argv[i], with_value[k])) skip = 1;
        if (skip) { i++; continue; }
        _snwprintf(cmd + n, 4096 - n, L" \"%ls\"", argv[i]);
    }
    if (argv) LocalFree(argv);
    MultiByteToWideChar(CP_UTF8, 0, extra, -1, w, 1024);
    wcsncat(cmd, L" ", 4096 - wcslen(cmd) - 1);
    wcsncat(cmd, w, 4096 - wcslen(cmd) - 1);
}

/* This program again, with extra instead of its netplay and room switches; it waits for this one to be gone. */
static int spawn_again(const char *extra)
{
    wchar_t exe[MAX_PATH], cmd[4096];
    int i;
    PROCESS_INFORMATION pi;
    build_cmd(extra, exe, cmd);
    {   /* the new game waits for this one to be gone: it holds the game's partition files until then */
        wchar_t after[40];
        _snwprintf(after, 40, L" --lobby-after %lu", GetCurrentProcessId());
        wcsncat(cmd, after, 4096 - wcslen(cmd) - 1);
    }
    /* What this game set for itself from its own switches must not reach the next one: --host or --join became
     * MVC2_NET (which wins over the new game's switches), --lobby-watch MVC2_NET_WATCH. */
    SetEnvironmentVariableA("MVC2_NET", NULL);
    SetEnvironmentVariableA("MVC2_NET_WATCH", NULL);
    SetEnvironmentVariableA("RECOMP_SAVE_DIR", s_save_dir_env[0] ? s_save_dir_env : NULL);
    fprintf(stderr, "[ROOM] starting the game again: %ls\n", cmd);
    fflush(stderr);
    {   /* the new game writes to the same log as this one (when there is one), and inherits nothing else: not the
         * netplay socket, whose port the new host needs */
        STARTUPINFOEXW sx;
        HANDLE hs[2] = { GetStdHandle(STD_OUTPUT_HANDLE), GetStdHandle(STD_ERROR_HANDLE) };
        SIZE_T sz = 0;
        int nh = 0, ok;
        LPPROC_THREAD_ATTRIBUTE_LIST al = NULL;
        HANDLE use[2];
        DWORD fl;
        for (i = 0; i < 2; i++)
            if (hs[i] && hs[i] != INVALID_HANDLE_VALUE && GetFileType(hs[i]) == FILE_TYPE_DISK && SetHandleInformation(hs[i], HANDLE_FLAG_INHERIT, HANDLE_FLAG_INHERIT) &&
                GetHandleInformation(hs[i], &fl) && (nh == 0 || use[0] != hs[i]))
                use[nh++] = hs[i];
        memset(&sx, 0, sizeof sx);
        sx.StartupInfo.cb = sizeof sx;
        if (nh) {
            InitializeProcThreadAttributeList(NULL, 1, 0, &sz);
            al = (LPPROC_THREAD_ATTRIBUTE_LIST)malloc(sz);
            if (al && InitializeProcThreadAttributeList(al, 1, 0, &sz) &&
                UpdateProcThreadAttribute(al, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST, use, (SIZE_T)nh * sizeof(HANDLE), NULL, NULL)) {
                sx.lpAttributeList = al;
                sx.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
                sx.StartupInfo.hStdOutput = hs[0];
                sx.StartupInfo.hStdError = hs[1];
                sx.StartupInfo.hStdInput = NULL;
            }
        }
        ok = CreateProcessW(exe, cmd, NULL, NULL, sx.lpAttributeList != NULL, sx.lpAttributeList ? EXTENDED_STARTUPINFO_PRESENT : 0, NULL, NULL,
                            &sx.StartupInfo, &pi);
        if (al) { if (sx.lpAttributeList) DeleteProcThreadAttributeList(al); free(al); }
        if (!ok) {
            logf_("could not start the game again (error %lu)", GetLastError());
            return 0;
        }
    }
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return 1;
}

static void restart(const char *extra)
{
    extern void mvc2_diag_flush(void);
    if (s_role == ROLE_GAME) {                           /* the lobby starts the next game once this one is gone */
        logf_("next: %s", extra);
        send_msg('z', extra, strlen(extra));
        fflush(stderr);
        mvc2_diag_flush();
        TerminateProcess(GetCurrentProcess(), 0);
    }
    if (!spawn_again(extra)) return;
    mvc2_diag_flush();
    s_stop = 1;                                          /* no 'Q': the server keeps this place for the new game */
    TerminateProcess(GetCurrentProcess(), 0);
}

/* Joining a room from the F1 menu's Network tab, or leaving one (addr empty): this program again, with --lobby addr
 * or without it. A game in a room's window asks the lobby, which leaves the room, closes, and then starts it. */
static char s_switch[300];
static int  s_switch_set;
static void lobby_close(void);
static void switch_launch(const char *addr)
{
    char extra[400], ini[MAX_PATH], nm[64];
    if (addr[0]) snprintf(extra, sizeof extra, "--lobby \"%s\"", addr); else extra[0] = 0;
    SetEnvironmentVariableA("MVC2_LOBBY", NULL);                   /* the menu's choice, not how this one was started */
    ini_path(ini, sizeof ini);
    GetPrivateProfileStringA("lobby", "name", "", nm, sizeof nm, ini);
    if (nm[0]) SetEnvironmentVariableA("MVC2_LOBBY_NAME", NULL);   /* the name typed in the menu */
    logf_(addr[0] ? "joining the room at %s" : "leaving the room%s", addr);
    fflush(stderr);
    spawn_again(extra);
}
void mvc2_room_switch(const char *addr)
{
    extern void mvc2_diag_flush(void);
    if (s_role == ROLE_GAME) { send_msg('L', addr, strlen(addr)); return; }
    if (s_role == ROLE_LOBBY) { snprintf(s_switch, sizeof s_switch, "%s", addr); s_switch_set = 1; lobby_close(); return; }
    switch_launch(addr);
    mvc2_diag_flush();
    TerminateProcess(GetCurrentProcess(), 0);
}
const char *mvc2_room_server(void) { return s_on ? s_server : NULL; }

/* ---- the room as the panel shows it ----------------------------------------------------------------------------- */
static void chat_add(uint32_t id, int from, const char *name, const char *text)
{
    RoomChat *c;
    if (id) {
        int i;
        for (i = 0; i < s_view.nchat; i++) if (s_view.chat[(s_view.chat_pos - 1 - i + ROOM_CHAT) % ROOM_CHAT].id == id) return;   /* again after a resume */
    }
    c = &s_view.chat[s_view.chat_pos];
    s_view.chat_pos = (s_view.chat_pos + 1) % ROOM_CHAT;
    if (s_view.nchat < ROOM_CHAT) s_view.nchat++;
    memset(c, 0, sizeof *c);
    c->id = id;
    c->from = from;
    snprintf(c->name, sizeof c->name, "%s", name);
    snprintf(c->text, sizeof c->text, "%s", text);
    s_view.chat_seq++;
}

static void on_room(const char *t)
{
    char v[600];
    const char *p;
    kv_get(t, "room", s_view.room, sizeof s_view.room);
    s_view.max = kv_get(t, "max", v, sizeof v) ? atoi(v) : 0;
    s_view.paused = kv_get(t, "paused", v, sizeof v) && atoi(v);
    s_view.people_total = kv_get(t, "people", v, sizeof v) ? atoi(v) : 0;
    s_view.match_id = 0; s_view.match_p[0] = s_view.match_p[1] = 0; s_view.match_running = 0;
    if (kv_get(t, "match", v, sizeof v)) {
        char st[16] = "";
        sscanf(v, "%u %d %d %15s", &s_view.match_id, &s_view.match_p[0], &s_view.match_p[1], st);
        s_view.match_running = !strcmp(st, "running");
    }
    s_view.nline = 0;
    if (kv_get(t, "line", v, sizeof v)) {
        char *q = v, *e;
        while (*q && s_view.nline < ROOM_PEOPLE) { long n = strtol(q, &e, 10); if (e == q) break; s_view.line[s_view.nline++] = (int)n; q = e; }
    }
    s_view.npeople = 0;
    for (p = t; p && *p; p = strchr(p, '\n') ? strchr(p, '\n') + 1 : NULL) {
        RoomPerson *rp;
        char line[200], *f[5];
        int k = 0;
        const char *e;
        if (strncmp(p, "p=", 2) || s_view.npeople >= ROOM_PEOPLE) continue;
        e = strchr(p, '\n');
        snprintf(line, sizeof line, "%.*s", (int)(e ? (size_t)(e - p - 2) : strlen(p + 2)), p + 2);
        f[k++] = line;
        for (char *q = line; *q && k < 5; q++) if (*q == '\t') { *q = 0; f[k++] = q + 1; }
        if (k < 4) continue;
        rp = &s_view.people[s_view.npeople++];
        rp->num = atoi(f[0]);
        snprintf(rp->name, sizeof rp->name, "%s", f[1]);
        rp->ping = atoi(f[2]);
        rp->streak = atoi(f[3]);
        snprintf(rp->flags, sizeof rp->flags, "%s", k > 4 ? f[4] : "");
    }
    s_view.seq++;
}

const RoomView *mvc2_room_view(void) { return s_on ? &s_view : NULL; }
int mvc2_room_view_copy(RoomView *out)          /* any thread (the panel's) */
{
    if (!s_on) return 0;
    EnterCriticalSection(&s_view_cs);
    *out = s_view;
    LeaveCriticalSection(&s_view_cs);
    return 1;
}
const char *mvc2_room_name_of(int num)
{
    int i;
    for (i = 0; i < s_view.npeople; i++) if (s_view.people[i].num == num) return s_view.people[i].name;
    return "?";
}
int mvc2_room_line_pos(void)
{
    int i;
    for (i = 0; i < s_view.nline; i++) if (s_view.line[i] == s_view.you) return i + 1;
    return 0;
}

void mvc2_room_ready(int on) { if (s_on) send_text(on ? 'R' : 'U', ""); }
void mvc2_room_chat(const char *text) { if (s_on && text[0]) send_text('C', text); }

/* ---- a player's match ------------------------------------------------------------------------------------------- */
static int      s_running_sent, s_result_sent, s_res_winner, s_res_hold;
static uint32_t s_res_frame;            /* the frame the result had held 30 frames at */
static uint32_t s_vs_start;             /* the frame the Versus match began on (the same on both players' games) */
static DWORD    s_res_t;
static void upload_flush(void);
static uint32_t s_vs_frames;
static int      s_max_hp[2];

static void match_frame(void)
{
    Mvc2Fighter f;
    int p, m, hp[2] = { 0, 0 }, alive[2] = { 0, 0 }, chars[2][3], w = 0;
    uint8_t timer;
    int watching = s_watch_arg && mvc2_net_watching();
    static uint32_t seen;
    uint32_t fn, adv;
    if (s_result_sent || !((s_match_arg && mvc2_net_session()) || watching)) return;
    /* Counted in frames run, not calls: a stalled call runs none, a spectator catching up runs several. So the
     * players' games (and the spectators') see the result at the same frame. */
    fn = mvc2_net_frame_now();
    adv = fn - seen;
    seen = fn;
    if (G32(MVC2_GAME_MODE) != MVC2_MODE_VERSUS) { s_res_hold = 0; return; }
    if (!adv && s_res_hold < 30) return;
    if (!s_running_sent && !watching) {
        char t[64];
        snprintf(t, sizeof t, "match=%u\nstate=running", s_match_arg);
        send_text('S', t);
        s_running_sent = 1;
        logf_("match %u is on", s_match_arg);
    }
    if (!s_vs_frames) s_vs_start = fn;
    s_vs_frames += adv;
    for (p = 0; p < 2; p++)
        for (m = 0; m < 3; m++) {
            chars[p][m] = 0xFF;
            if (!mvc2_fighter_read(MVC2_FIGHTER_SLOT(p, m), &f)) return;
            chars[p][m] = f.character;
            hp[p] += f.health;
            if (f.health > 0) alive[p] = 1;
        }
    for (p = 0; p < 2; p++) if (hp[p] > s_max_hp[p]) s_max_hp[p] = hp[p];
    {   /* every 600 frames, the same line on the players' and the spectators' games (a replay that differs shows) */
        uint32_t fn = mvc2_net_frame_now();
        static uint32_t last_fn;
        if (fn % 600 == 0 && fn != last_fn) {
            last_fn = fn;
            logf_("match %u, frame %u: health %d to %d, characters %02x %02x %02x / %02x %02x %02x", watching ? s_watch_arg : s_match_arg,
                  fn, hp[0], hp[1], chars[0][0] & 0xFF, chars[0][1] & 0xFF, chars[0][2] & 0xFF, chars[1][0] & 0xFF, chars[1][1] & 0xFF,
                  chars[1][2] & 0xFF);
        }
    }
    if (s_vs_frames < 120 || !s_max_hp[0] || !s_max_hp[1]) return;   /* the match's start: health still filling in */
    timer = GP(MVC2_TIMER)[0];
    if (alive[0] && !alive[1]) w = 1;
    else if (alive[1] && !alive[0]) w = 2;
    else if (alive[0] && alive[1] && timer == 0) w = hp[0] > hp[1] ? 1 : hp[1] > hp[0] ? 2 : 0;
    if (!w || w != s_res_winner) { s_res_winner = w; s_res_hold = 0; return; }
    if (s_res_hold < 30) {                                           /* held for 30 frames: no rollback can undo it */
        s_res_hold += (int)adv;
        if (s_res_hold < 30) return;
        s_res_frame = fn; s_res_t = GetTickCount();
    }
    /* A player reports once both players' inputs up to there are final, and the host first sends spectators those
     * frames: they see the same finish before the match-end message (a peer gone: report after 3 s anyway). */
    if (!watching && mvc2_net_confirmed() < s_res_frame + 2 && GetTickCount() - s_res_t < 3000) return;
    if (!watching && mvc2_room_streaming()) {
        extern void mvc2_net_upload_now(void);
        mvc2_net_upload_now();
        upload_flush();
    }
    if (watching) {                                                  /* a spectator: the same result, for the log */
        logf_("watched match %u: player %d wins (health %d to %d) at frame %u", s_watch_arg, w, hp[0], hp[1], s_res_frame);
        s_result_sent = 1;
        return;
    }
    {
        char t[300];
        int me = s_side_arg - 1, opp = 1 - me, left = 0;
        for (m = 0; m < 3; m++) if (mvc2_fighter_read(MVC2_FIGHTER_SLOT(me, m), &f) && f.health > 0) left++;
        snprintf(t, sizeof t, "match=%u\nwinner=%d\nchars=%02x,%02x,%02x\ndmg=%d\nleft=%d\nperfect=%d\nfight=%u", s_match_arg, w,
                 chars[me][0] & 0xFF, chars[me][1] & 0xFF, chars[me][2] & 0xFF, 3 * MVC2_HEALTH_MAX - hp[opp], left,
                 w == s_side_arg && hp[me] == 3 * MVC2_HEALTH_MAX, s_res_frame - s_vs_start);
        send_text('M', t);
        s_result_sent = 1;
        logf_("match %u: player %d wins (health %d to %d) at frame %u", s_match_arg, w, hp[0], hp[1], s_res_frame);
    }
}

/* The host's inputs for spectators (mvc2_netplay.c upload_inputs): batched, sent 4 times a second. */
static uint8_t  s_up[12 + 900 * 8];
static uint32_t s_up_first, s_up_count;
static DWORD    s_up_t;
/* For mvc2_netplay.c: a match game's server, token and match (the UDP help to connect). */
int mvc2_room_match_info(char *server, size_t n, char *token, size_t tn, uint32_t *match)
{
    if (!s_server[0] || !s_token[0] || !s_match_arg) return 0;
    snprintf(server, n, "%s", s_server);
    snprintf(token, tn, "%s", s_token);
    *match = s_match_arg;
    return 1;
}
int mvc2_room_streaming(void) { return s_on && s_match_arg && s_side_arg == 1; }
static void upload_flush(void)
{
    if (!s_up_count) return;
    memcpy(s_up, &s_match_arg, 4);
    memcpy(s_up + 4, &s_up_first, 4);
    s_up[8] = (uint8_t)s_up_count; s_up[9] = (uint8_t)(s_up_count >> 8);
    s_up[10] = 8; s_up[11] = 0;
    send_msg('I', s_up, 12 + (size_t)s_up_count * 8);
    s_up_first += s_up_count;
    s_up_count = 0;
    s_up_t = GetTickCount();
}
void mvc2_room_upload(uint32_t first, const uint32_t *in01, uint32_t count)
{
    if (!s_up_count) s_up_first = first;
    if (first != s_up_first + s_up_count) { upload_flush(); s_up_first = first; }
    while (count) {
        uint32_t n = count, room = 900 - s_up_count;
        if (n > room) n = room;
        memcpy(s_up + 12 + (size_t)s_up_count * 8, in01, (size_t)n * 8);
        s_up_count += n; in01 += 2 * n; count -= n;
        if (s_up_count == 900) upload_flush();
    }
}

/* ---- the main thread, once a frame ------------------------------------------------------------------------------- */
/* A spectator plays a few seconds behind: when the next match starts, it first plays what it has (the finish), for at
 * most 8 s, then starts again for the next match. */
static char  s_pending[700];
static DWORD s_pending_t;
/* A player's game shows its finish too: the KO and the win pose play for 6 s after the result before it starts again
 * (it used to quit half a second after the KO, so a winner never saw the win). */
static int finish_shown(void) { return !(s_match_arg && s_result_sent) || GetTickCount() - s_res_t >= 6000; }
static void restart_soon(const char *extra, int is_play)
{
    uint32_t f = 0, have = 0;
    extern void mvc2_net_watch_info(uint32_t *frame, uint32_t *have);
    if (s_watch_arg && mvc2_net_watching()) mvc2_net_watch_info(&f, &have);
    if (f >= have && finish_shown()) { restart(extra); return; }
    if (s_pending[0] && !is_play) return;                    /* a match to play wins over one to watch */
    snprintf(s_pending, sizeof s_pending, "%s", extra);
    if (!s_pending_t) s_pending_t = GetTickCount();
}
static void pending_check(void)
{
    uint32_t f = 0, have = 0;
    extern void mvc2_net_watch_info(uint32_t *frame, uint32_t *have);
    if (!s_pending[0]) return;
    if (s_watch_arg && mvc2_net_watching()) mvc2_net_watch_info(&f, &have);
    if ((f >= have && finish_shown()) || GetTickCount() - s_pending_t > 8000) restart(s_pending);
}

static void lobby_next(const Msg *m, const char *extra, int is_play);
static void lobby_to_game(char type, const void *d, size_t n);
static void on_message(Msg *m)
{
    const char *t = (const char *)m->d;
    char v[300];
    switch (m->type) {
    case 'W':
        kv_get(t, "token", s_token, sizeof s_token);
        s_view.you = kv_get(t, "you", v, sizeof v) ? atoi(v) : 0;
        kv_get(t, "name", s_view.you_name, sizeof s_view.you_name);
        kv_get(t, "room", s_view.room, sizeof s_view.room);
        s_view.connected = 1;
        logf_("in the room \"%s\" as %s (%d)", s_view.room, s_view.you_name, s_view.you);
        break;
    case 'L': on_room(t); break;
    case 'C': {
        char name[40], text[400];
        uint32_t id = kv_get(t, "id", v, sizeof v) ? (uint32_t)strtoul(v, NULL, 10) : 0;
        int from = kv_get(t, "from", v, sizeof v) ? atoi(v) : 0;
        kv_get(t, "name", name, sizeof name);
        kv_get(t, "text", text, sizeof text);
        chat_add(id, from, name, text);
        break;
    }
    case 'D': {
        uint32_t id = kv_get(t, "id", v, sizeof v) ? (uint32_t)strtoul(v, NULL, 10) : 0;
        int i;
        for (i = 0; i < ROOM_CHAT; i++) if (s_view.chat[i].id == id) { s_view.chat[i].text[0] = 0; s_view.chat[i].deleted = 1; }
        s_view.chat_seq++;
        break;
    }
    case 'G': {                                             /* this game plays the next match */
        char role[8], peer[128], extra[600], unlock[8], autovs[8];
        uint32_t id = kv_get(t, "match", v, sizeof v) ? (uint32_t)strtoul(v, NULL, 10) : 0;
        int side = kv_get(t, "side", v, sizeof v) ? atoi(v) : 0;
        if (!id || id == s_match_arg) break;               /* the match this game was started for */
        kv_get(t, "role", role, sizeof role);
        kv_get(t, "peer", peer, sizeof peer);
        if (!kv_get(t, "unlock", unlock, sizeof unlock)) snprintf(unlock, sizeof unlock, "1");
        if (!kv_get(t, "auto", autovs, sizeof autovs)) snprintf(autovs, sizeof autovs, "0");
        if (!strcmp(role, "host"))
            snprintf(extra, sizeof extra, "--host %d --lobby \"%s\" --lobby-token %s --lobby-match %u --lobby-side %d --unlock %s --lobby-auto %s",
                     s_port, s_server, s_token, id, side, unlock, autovs);
        else
            snprintf(extra, sizeof extra, "--join %s --lobby \"%s\" --lobby-token %s --lobby-match %u --lobby-side %d --unlock %s --lobby-auto %s",
                     peer, s_server, s_token, id, side, unlock, autovs);
        logf_("match %u: playing as player %d", id, side);
        if (s_role == ROLE_LOBBY) { lobby_next(m, extra, 1); break; }
        upload_flush();
        restart_soon(extra, 1);
        break;
    }
    case 'V': {                                             /* a match starts (or is on): watch it from its first frame */
        char extra[600], unlock[8];
        uint32_t id = kv_get(t, "match", v, sizeof v) ? (uint32_t)strtoul(v, NULL, 10) : 0;
        if (!id || id == s_watch_arg || id == s_match_arg) break;
        if (!kv_get(t, "unlock", unlock, sizeof unlock)) snprintf(unlock, sizeof unlock, "1");
        snprintf(extra, sizeof extra, "--lobby \"%s\" --lobby-token %s --lobby-watch %u --unlock %s", s_server, s_token, id, unlock);
        logf_("match %u starts: watching", id);
        if (s_role == ROLE_LOBBY) { lobby_next(m, extra, 0); break; }
        restart_soon(extra, 0);
        break;
    }
    case 'I':
        if (s_role == ROLE_LOBBY) { lobby_to_game('I', m->d, m->n); break; }
        if (m->n >= 12 && s_watch_arg && mvc2_net_watching()) {
            uint32_t id, first;
            uint16_t cnt, fb;
            memcpy(&id, m->d, 4); memcpy(&first, m->d + 4, 4); memcpy(&cnt, m->d + 8, 2); memcpy(&fb, m->d + 10, 2);
            if (id == s_watch_arg && fb == 8 && m->n == 12 + (uint32_t)cnt * 8) mvc2_net_watch_feed(first, cnt, m->d + 12);
        }
        break;
    case 'X': {
        char r[32];
        uint32_t id = kv_get(t, "match", v, sizeof v) ? (uint32_t)strtoul(v, NULL, 10) : 0;
        kv_get(t, "result", r, sizeof r);
        logf_("match %u is over: %s, winner %s", id, r, kv_get(t, "winner", v, sizeof v) ? v : "?");
        s_view.last_match = id;
        snprintf(s_view.last_result, sizeof s_view.last_result, "%s", t);
        s_view.seq++;
        break;
    }
    case 'y':                                               /* a game: the lobby's panel has the pads, or not */
        if (m->n >= 1) InterlockedExchange(&s_remote_typing, m->d[0] != 0);
        break;
    case 'E': case 'K':
        snprintf(s_view.refused, sizeof s_view.refused, "%s%.*s", m->type == 'K' ? "Removed from the room: " : "The room refused: ",
                 (int)(sizeof s_view.refused - 40), t);
        logf_("%s", s_view.refused);
        mvc2_net_title(s_view.refused);
        s_view.connected = 0;
        s_view.seq++;
        break;
    case '#':
        s_view.connected = 0;
        s_view.seq++;
        break;
    }
}

void mvc2_room_frame(void)
{
    Msg *m;
    static DWORD t_title;
    if (!s_on) return;
    s_main_tick = GetTickCount();
    for (;;) {
        EnterCriticalSection(&s_lock);
        m = s_q_head;
        if (m) { s_q_head = m->next; if (!s_q_head) s_q_tail = NULL; }
        LeaveCriticalSection(&s_lock);
        if (!m) break;
        EnterCriticalSection(&s_view_cs);
        on_message(m);
        LeaveCriticalSection(&s_view_cs);
        free(m);
    }
    match_frame();
    pending_check();
    if (s_up_count && GetTickCount() - s_up_t >= 100) upload_flush();
    if (s_autoready && s_view.connected && !mvc2_room_line_pos() && s_view.you &&
        GetTickCount() - t_title > 1000) {
        int i, playing = 0;
        for (i = 0; i < s_view.npeople; i++) if (s_view.people[i].num == s_view.you && strpbrk(s_view.people[i].flags, "PW")) playing = 1;
        if (!playing) mvc2_room_ready(1);
    }
    if (GetTickCount() - t_title > 1000 && s_view.connected && !mvc2_net_session()) {   /* a session shows its own state */
        char b[160];
        int pos = mvc2_room_line_pos();
        t_title = GetTickCount();
        if (mvc2_net_watching() && s_view.match_id)
            snprintf(b, sizeof b, "Room: watching %s vs %s", mvc2_room_name_of(s_view.match_p[0]), mvc2_room_name_of(s_view.match_p[1]));
        else if (pos)
            snprintf(b, sizeof b, "Room: %d here, you are %d%s in line", s_view.people_total, pos, pos == 1 ? "st" : pos == 2 ? "nd" : pos == 3 ? "rd" : "th");
        else
            snprintf(b, sizeof b, "Room: %d here", s_view.people_total);
        mvc2_net_title(b);
    }
}

/* ---- setup ------------------------------------------------------------------------------------------------------ */
uint32_t mvc2_room_build(void)                               /* the same as the netplay handshake's */
{
    extern uint32_t mvc2_net_build_id(void);
    return mvc2_net_build_id();
}

static void ini_path(char *out, size_t n) { snprintf(out, n, "%s\\settings.ini", mvc2_data_dir()); }

/* Before the netplay code starts (main.c): reads the room switches and sets up what the netplay code reads. */
void mvc2_room_init(void)
{
    char ini[MAX_PATH];
    const char *v;
    int i;
    if ((v = getenv("RECOMP_SAVE_DIR")) != NULL) snprintf(s_save_dir_env, sizeof s_save_dir_env, "%s", v);
    for (i = 1; i < __argc; i++) {
        const char *a = __argv[i], *n = i + 1 < __argc ? __argv[i + 1] : NULL;
        if (!n) break;
        if (!_stricmp(a, "--lobby")) { snprintf(s_server, sizeof s_server, "%s", n); i++; }
        else if (!_stricmp(a, "--lobby-token")) { snprintf(s_token, sizeof s_token, "%s", n); i++; }
        else if (!_stricmp(a, "--lobby-match")) { s_match_arg = (uint32_t)strtoul(n, NULL, 10); i++; }
        else if (!_stricmp(a, "--lobby-watch")) { s_watch_arg = (uint32_t)strtoul(n, NULL, 10); i++; }
        else if (!_stricmp(a, "--lobby-side")) { s_side_arg = atoi(n); i++; }
        else if (!_stricmp(a, "--unlock")) { s_unlock = atoi(n) != 0; i++; }
        else if (!_stricmp(a, "--lobby-auto")) { s_auto_arg = atoi(n) != 0; i++; }
        else if (!_stricmp(a, "--lobby-child")) {          /* a game in the lobby's window: its pipes and the window */
            unsigned long long pin = 0, pout = 0, wnd = 0;
            if (sscanf(n, "%llu,%llu,%llu", &pin, &pout, &wnd) == 3) {
                char hv[32];
                s_role = ROLE_GAME;
                s_pipe_in = (HANDLE)(ULONG_PTR)pin;
                s_pipe_out = (HANDLE)(ULONG_PTR)pout;
                snprintf(hv, sizeof hv, "%llu", wnd);
                _putenv_s("RECOMP_FB_PARENT", hv);       /* the toolkit's window is a child of the lobby's (patch 0041) */
            }
            i++;
        }
        else if (!_stricmp(a, "--lobby-after")) {          /* the game that started this one: wait until it is gone */
            HANDLE h = OpenProcess(SYNCHRONIZE, FALSE, (DWORD)strtoul(n, NULL, 10));
            if (h) {
                if (WaitForSingleObject(h, 15000) != WAIT_OBJECT_0) logf_("the previous game is still running after 15 s");
                CloseHandle(h);
            }
            i++;
        }
    }
    if (!s_server[0] && (v = getenv("MVC2_LOBBY")) != NULL) snprintf(s_server, sizeof s_server, "%s", v);
    if (!s_server[0]) return;
    s_on = 1;
    if (s_role != ROLE_GAME) s_role = ROLE_LOBBY;           /* the program started with --lobby: the room's window */
    ini_path(ini, sizeof ini);
    if ((v = getenv("MVC2_LOBBY_ID")) != NULL) snprintf(s_id, sizeof s_id, "%s", v);
    else {
        GetPrivateProfileStringA("lobby", "id", "", s_id, sizeof s_id, ini);
        if (strlen(s_id) < 16) {                         /* made once: this install's identity in every room */
            HCRYPTPROV prov;
            uint8_t r[16];
            if (CryptAcquireContextA(&prov, NULL, NULL, PROV_RSA_FULL, CRYPT_VERIFYCONTEXT)) { CryptGenRandom(prov, sizeof r, r); CryptReleaseContext(prov, 0); }
            else for (i = 0; i < 16; i++) r[i] = (uint8_t)(rand() ^ GetTickCount() >> (i % 8));
            for (i = 0; i < 16; i++) sprintf(s_id + i * 2, "%02x", r[i]);
            WritePrivateProfileStringA("lobby", "id", s_id, ini);
        }
    }
    if ((v = getenv("MVC2_LOBBY_NAME")) != NULL) snprintf(s_name, sizeof s_name, "%s", v);
    else GetPrivateProfileStringA("lobby", "name", "", s_name, sizeof s_name, ini);
    if (!s_name[0]) snprintf(s_name, sizeof s_name, "Player %.4s", s_id);
    s_port = (v = getenv("MVC2_LOBBY_PORT")) != NULL ? atoi(v) : (int)GetPrivateProfileIntA("netplay", "port", 7000, ini);
    s_autoready = getenv("MVC2_LOBBY_AUTOREADY") && atoi(getenv("MVC2_LOBBY_AUTOREADY"));
    if (s_watch_arg) _putenv_s("MVC2_NET_WATCH", "1");
    if (s_unlock >= 0) mvc2_unlocks_force(s_unlock);    /* the room's rule, the same for everyone in the match */
    if (s_match_arg && s_auto_arg) {                     /* the room's rule: straight to the character select */
        extern void mvc2_net_auto_versus(int on);
        mvc2_net_auto_versus(1);
    }
    (void)s_room_unlock;
    {
        WSADATA w;
        HANDLE th;
        WSAStartup(MAKEWORD(2, 2), &w);
        InitializeCriticalSection(&s_lock);
        InitializeCriticalSection(&s_view_cs);
        InitializeCriticalSection(&s_wlock);
        if (s_role == ROLE_GAME) {                          /* the server through the lobby; the watchdog on its own */
            s_connected = 1;
            th = CreateThread(NULL, 0, game_pipe_thread, NULL, 0, NULL);
            if (th) CloseHandle(th);
            th = CreateThread(NULL, 0, game_watch_thread, NULL, 0, NULL);
        } else th = CreateThread(NULL, 0, room_thread, NULL, 0, NULL);
        if (th) CloseHandle(th);
    }
    if (s_role == ROLE_GAME) logf_("a game in the room's window%s", s_match_arg ? " (for a match)" : s_watch_arg ? " (to watch a match)" : "");
    else logf_("joining the room at %s as %s", s_server, s_name);
}

int mvc2_room_active(void) { return s_on; }

/* ---- a game in the lobby's window ------------------------------------------------------------------------------- */
static DWORD WINAPI game_pipe_thread(LPVOID unused)      /* the lobby's messages; when the pipe breaks the lobby is gone */
{
    extern void mvc2_diag_flush(void);
    (void)unused;
    pipe_pump(s_pipe_in, 0);
    logf_("the room's window is gone: the game ends");
    fflush(stderr);
    mvc2_diag_flush();
    TerminateProcess(GetCurrentProcess(), 0);
    return 0;
}
static DWORD WINAPI game_watch_thread(LPVOID unused)
{
    (void)unused;
    for (;;) { Sleep(1000); watchdog(); }
}
/* For the panel's calls in a game (mvc2_panel.c): the pads go to the lobby's letter dial, F2 and T to its panel. */
int mvc2_room_game_pad(uint32_t b, int playing)
{
    static uint32_t lb = ~0u;
    static int lp = -1;
    if (b != lb || playing != lp) {
        uint8_t d[5];
        memcpy(d, &b, 4); d[4] = (uint8_t)(playing != 0);
        send_msg('p', d, 5);
        lb = b; lp = playing;
    }
    return s_remote_typing != 0;
}
int  mvc2_room_game_typing(void) { return s_remote_typing != 0; }
void mvc2_room_game_key(char k) { send_msg('k', &k, 1); }
int  mvc2_room_role(void) { return s_role; }

/* ---- the lobby process: the room's window ----------------------------------------------------------------------- */
#define WM_FB_TOGGLE_FULLSCREEN (WM_APP + 0x46)               /* the toolkit's: F11 and Alt+Enter in the game */
#define TIMER_TICK  1
#define TIMER_CLOSE 2
static HWND   s_frame, s_game_wnd;
static HANDLE s_job, s_game, s_game_in, s_game_reader;      /* the game's process, the pipe to it, the thread reading it */
static DWORD  s_game_t;                                      /* when the game was started */
static char   s_next[700];  static int s_next_set;          /* the game is done ('z', with what it would start next) */
static char   s_fallback[700]; static int s_fallback_play;  /* the server's next match, if the game does not say */
static DWORD  s_fallback_t;
static uint32_t s_gpad; static int s_gplay, s_typing_sent = -1;
static int    s_closing, s_full;
static RECT   s_saved; static LONG_PTR s_saved_style;

HWND mvc2_room_frame_hwnd(void) { return s_frame; }

static void lobby_to_game(char type, const void *d, size_t n)
{
    EnterCriticalSection(&s_wlock);
    if (s_game_in && !pipe_send(s_game_in, type, d, n)) { CloseHandle(s_game_in); s_game_in = NULL; }
    LeaveCriticalSection(&s_wlock);
}

/* 'G' or 'V' from the server: the game shows its finish and says what to start ('z'); this is the answer if it
 * does not (a match to play wins over one to watch, as in the game). */
static void lobby_next(const Msg *m, const char *extra, int is_play)
{
    if (s_fallback[0] && s_fallback_play && !is_play) return;
    snprintf(s_fallback, sizeof s_fallback, "%s", extra);
    s_fallback_play = is_play;
    if (!s_fallback_t) s_fallback_t = GetTickCount();
    if (s_game) lobby_to_game(m->type, m->d, m->n);
}

static void idle_extra(char *out, size_t n)                 /* a game in the room, in no match */
{
    snprintf(out, n, "--lobby \"%s\"%s%s", s_server, s_token[0] ? " --lobby-token " : "", s_token);
}

static DWORD WINAPI game_reader(LPVOID h)
{
    pipe_pump((HANDLE)h, 1);
    CloseHandle((HANDLE)h);
    return 0;
}

static uint32_t arg_u32(const char *extra, const char *sw)
{
    const char *p = strstr(extra, sw);
    return p ? (uint32_t)strtoul(p + strlen(sw), NULL, 10) : 0;
}

static void start_game(const char *extra)
{
    wchar_t exe[MAX_PATH], cmd[4096], tail[128];
    SECURITY_ATTRIBUTES sa = { sizeof sa, NULL, TRUE };
    HANDLE to_rd = NULL, to_wr = NULL, from_rd = NULL, from_wr = NULL, use[4];
    HANDLE hs[2] = { GetStdHandle(STD_OUTPUT_HANDLE), GetStdHandle(STD_ERROR_HANDLE) };
    STARTUPINFOEXW sx;
    PROCESS_INFORMATION pi;
    LPPROC_THREAD_ATTRIBUTE_LIST al = NULL;
    SIZE_T sz = 0;
    int nh = 0, i, ok = 0;
    s_game_t = GetTickCount();
    if (!CreatePipe(&to_rd, &to_wr, &sa, 1 << 16) || !CreatePipe(&from_rd, &from_wr, &sa, 1 << 16)) {
        logf_("could not make the game's pipes (error %lu)", GetLastError());
        goto fail;
    }
    SetHandleInformation(to_wr, HANDLE_FLAG_INHERIT, 0);
    SetHandleInformation(from_rd, HANDLE_FLAG_INHERIT, 0);
    build_cmd(extra, exe, cmd);
    _snwprintf(tail, 128, L" --lobby-child %llu,%llu,%llu", (unsigned long long)(ULONG_PTR)to_rd,
               (unsigned long long)(ULONG_PTR)from_wr, (unsigned long long)(ULONG_PTR)s_frame);
    wcsncat(cmd, tail, 4096 - wcslen(cmd) - 1);
    use[nh++] = to_rd;
    use[nh++] = from_wr;
    for (i = 0; i < 2; i++)                                   /* the game writes to the same log as the lobby, if a file */
        if (hs[i] && hs[i] != INVALID_HANDLE_VALUE && GetFileType(hs[i]) == FILE_TYPE_DISK &&
            SetHandleInformation(hs[i], HANDLE_FLAG_INHERIT, HANDLE_FLAG_INHERIT) && (i == 0 || hs[1] != hs[0]))
            use[nh++] = hs[i];
    memset(&sx, 0, sizeof sx);
    sx.StartupInfo.cb = sizeof sx;
    InitializeProcThreadAttributeList(NULL, 1, 0, &sz);
    al = (LPPROC_THREAD_ATTRIBUTE_LIST)malloc(sz);
    if (!al || !InitializeProcThreadAttributeList(al, 1, 0, &sz) ||
        !UpdateProcThreadAttribute(al, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST, use, (SIZE_T)nh * sizeof(HANDLE), NULL, NULL)) {
        logf_("could not list the game's handles (error %lu)", GetLastError());
        goto fail;
    }
    sx.lpAttributeList = al;
    sx.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
    sx.StartupInfo.hStdOutput = nh > 2 ? hs[0] : NULL;
    sx.StartupInfo.hStdError = nh > 2 ? hs[1] : NULL;
    fprintf(stderr, "[ROOM] starting the game: %ls\n", cmd);
    fflush(stderr);
    ok = CreateProcessW(exe, cmd, NULL, NULL, TRUE, EXTENDED_STARTUPINFO_PRESENT | CREATE_SUSPENDED, NULL, NULL,
                        &sx.StartupInfo, &pi);
    if (!ok) { logf_("could not start the game (error %lu)", GetLastError()); goto fail; }
    if (s_job && !AssignProcessToJobObject(s_job, pi.hProcess)) logf_("the game is not in the window's job (error %lu)", GetLastError());
    ResumeThread(pi.hThread);
    CloseHandle(pi.hThread);
    s_game = pi.hProcess;
    EnterCriticalSection(&s_wlock);
    s_game_in = to_wr; to_wr = NULL;
    LeaveCriticalSection(&s_wlock);
    s_game_reader = CreateThread(NULL, 0, game_reader, from_rd, 0, NULL);
    if (!s_game_reader) CloseHandle(from_rd);
    from_rd = NULL;
    s_match_arg = arg_u32(extra, "--lobby-match ");
    s_watch_arg = arg_u32(extra, "--lobby-watch ");
    s_side_arg = (int)arg_u32(extra, "--lobby-side ");
    s_next_set = 0; s_fallback[0] = 0; s_fallback_t = 0; s_fallback_play = 0;
    s_gpad = 0; s_gplay = 0; s_typing_sent = -1; s_game_wnd = NULL;
fail:
    if (al) { DeleteProcThreadAttributeList(al); free(al); }
    if (to_rd) CloseHandle(to_rd);
    if (from_wr) CloseHandle(from_wr);
    if (to_wr) CloseHandle(to_wr);
    if (from_rd) CloseHandle(from_rd);
}

static void lobby_close(void)
{
    if (s_closing++) return;
    logf_("leaving the room");
    send_text('Q', "");
    s_stop = 1;                                               /* the connection thread sends what is left, then ends */
    if (s_game && s_game_wnd && IsWindow(s_game_wnd)) {
        PostMessageA(s_game_wnd, WM_CLOSE, 0, 0);             /* the game's own exit: the end of its log is written */
        SetTimer(s_frame, TIMER_CLOSE, 3000, NULL);
    } else if (s_game) {
        TerminateJobObject(s_job, 0);
    } else DestroyWindow(s_frame);
}

static void lobby_from_game(Msg *m)
{
    switch (m->type) {
    case 'z': snprintf(s_next, sizeof s_next, "%s", (const char *)m->d); s_next_set = 1; break;
    case 'k':
        if (m->n && m->d[0] == '2') { extern void mvc2_panel_toggle(void); mvc2_panel_toggle(); }
        else if (m->n && m->d[0] == 'T') { extern int mvc2_panel_chat_key(void); mvc2_panel_chat_key(); }
        break;
    case 'p': if (m->n >= 5) { memcpy(&s_gpad, m->d, 4); s_gplay = m->d[4]; } break;
    case 'L':                                               /* the F1 menu: another room, or none */
        snprintf(s_switch, sizeof s_switch, "%.*s", (int)m->n, (const char *)m->d);
        s_switch_set = 1;
        lobby_close();
        break;
    default: send_msg(m->type, m->d, m->n); break;          /* for the server */
    }
}

static void lobby_drain(void)
{
    Msg *m;
    for (;;) {
        EnterCriticalSection(&s_lock);
        m = s_q_head;
        if (m) { s_q_head = m->next; if (!s_q_head) s_q_tail = NULL; }
        LeaveCriticalSection(&s_lock);
        if (!m) break;
        if (m->from_game) lobby_from_game(m);
        else {
            EnterCriticalSection(&s_view_cs);
            on_message(m);
            LeaveCriticalSection(&s_view_cs);
        }
        free(m);
    }
}

static BOOL CALLBACK find_game(HWND h, LPARAM l)
{
    char c[64];
    if (GetParent(h) == s_frame && GetClassNameA(h, c, sizeof c) && !strcmp(c, "XboxRecompFramebuffer")) { *(HWND *)l = h; return FALSE; }
    return TRUE;
}

/* The game's window: the frame's left part, beside the panel. */
static void place_game(void)
{
    extern int mvc2_panel_width_now(void);
    HWND g = NULL;
    RECT c, r;
    EnumChildWindows(s_frame, find_game, (LPARAM)&g);
    if (g != s_game_wnd) {
        s_game_wnd = g;
        if (g && GetForegroundWindow() == s_frame) SetFocus(g);
        InvalidateRect(s_frame, NULL, TRUE);
    }
    if (!g) return;
    GetClientRect(s_frame, &c);
    c.right -= mvc2_panel_width_now();
    if (c.right < 1) c.right = 1;
    GetWindowRect(g, &r);
    MapWindowPoints(NULL, s_frame, (POINT *)&r, 2);
    if (r.left || r.top || r.right != c.right || r.bottom != c.bottom)
        SetWindowPos(g, NULL, 0, 0, c.right, c.bottom, SWP_NOZORDER | SWP_NOACTIVATE | SWP_ASYNCWINDOWPOS);
}

/* Getting in line by itself (tests), and the window's title: the game's (its netplay state) and the room's. */
static void room_status(void)
{
    static DWORD t;
    char b[400], gt[200] = "", st[160];
    int pos;
    if (GetTickCount() - t < 500) return;
    t = GetTickCount();
    EnterCriticalSection(&s_view_cs);
    pos = mvc2_room_line_pos();
    if (s_autoready && s_view.connected && !pos && s_view.you) {
        int i, playing = 0;
        for (i = 0; i < s_view.npeople; i++) if (s_view.people[i].num == s_view.you && strpbrk(s_view.people[i].flags, "PW")) playing = 1;
        if (!playing) mvc2_room_ready(1);
    }
    if (s_view.refused[0]) snprintf(st, sizeof st, "%s", s_view.refused);
    else if (!s_view.connected) snprintf(st, sizeof st, "Room: connecting to %s", s_server);
    else if (s_match_arg) snprintf(st, sizeof st, "Room: playing %s vs %s", mvc2_room_name_of(s_view.match_p[0]), mvc2_room_name_of(s_view.match_p[1]));
    else if (s_watch_arg && s_view.match_id) snprintf(st, sizeof st, "Room: watching %s vs %s", mvc2_room_name_of(s_view.match_p[0]), mvc2_room_name_of(s_view.match_p[1]));
    else if (pos) snprintf(st, sizeof st, "Room: %d here, you are %d%s in line", s_view.people_total, pos, pos == 1 ? "st" : pos == 2 ? "nd" : pos == 3 ? "rd" : "th");
    else snprintf(st, sizeof st, "Room: %d here", s_view.people_total);
    LeaveCriticalSection(&s_view_cs);
    if (s_game_wnd) GetWindowTextA(s_game_wnd, gt, sizeof gt);
    if (gt[0] && strncmp(gt, "Xbox Recomp", 11)) snprintf(b, sizeof b, "%s  |  %s", gt, st);
    else snprintf(b, sizeof b, "Marvel vs. Capcom 2  |  %s", st);
    {
        char cur[400];
        GetWindowTextA(s_frame, cur, sizeof cur);
        if (strcmp(cur, b)) SetWindowTextA(s_frame, b);
    }
}

static void lobby_tick(void)
{
    extern int mvc2_panel_pad(uint32_t b, int playing);
    extern int mvc2_panel_typing(void);
    char idle[700];
    int t;
    lobby_drain();
    if (s_game && WaitForSingleObject(s_game, 0) == WAIT_OBJECT_0) {     /* the game ended */
        DWORD code = 1;
        GetExitCodeProcess(s_game, &code);
        if (s_game_reader) { WaitForSingleObject(s_game_reader, 2000); CloseHandle(s_game_reader); s_game_reader = NULL; }
        lobby_drain();                                        /* its last messages: 'z' among them */
        CloseHandle(s_game);
        s_game = NULL;
        EnterCriticalSection(&s_wlock);
        if (s_game_in) { CloseHandle(s_game_in); s_game_in = NULL; }
        LeaveCriticalSection(&s_wlock);
        s_game_wnd = NULL;
        InvalidateRect(s_frame, NULL, TRUE);
        if (s_closing) { DestroyWindow(s_frame); return; }
        /* What comes next is the lobby's (it has the token from the welcome, which an early game may not): the game's
         * 'z' only says it has shown its finish. */
        if (s_fallback[0]) { char f[700]; snprintf(f, sizeof f, "%s", s_fallback); start_game(f); }
        else if (s_next_set) { idle_extra(idle, sizeof idle); start_game(idle); }   /* its watchdog: a frozen game */
        else if (code == 0) { logf_("the game was closed: leaving the room"); lobby_close(); return; }
        else { logf_("the game ended (code 0x%08lX): starting it again", code); idle_extra(idle, sizeof idle); start_game(idle); }
    }
    if (s_game && s_fallback[0] && !s_next_set && GetTickCount() - s_fallback_t > 12000) {
        logf_("the game did not end for the next match: ending it");
        TerminateProcess(s_game, 1);
        s_fallback_t = GetTickCount();
    }
    if (!s_game && !s_closing && GetTickCount() - s_game_t > 3000) {   /* it could not be started: again */
        if (s_fallback[0]) { char f[700]; snprintf(f, sizeof f, "%s", s_fallback); start_game(f); }
        else { idle_extra(idle, sizeof idle); start_game(idle); }
    }
    mvc2_panel_pad(s_gpad, s_gplay);                          /* the game's pads, for the letter dial */
    t = mvc2_panel_typing() != 0;
    if (t != s_typing_sent && s_game_in) { uint8_t b = (uint8_t)t; lobby_to_game('y', &b, 1); s_typing_sent = t; }
    place_game();
    room_status();
}

static void toggle_fullscreen(void)
{
    char ini[MAX_PATH];
    if (!s_full) {
        MONITORINFO mi;
        mi.cbSize = sizeof mi;
        if (!GetMonitorInfoA(MonitorFromWindow(s_frame, MONITOR_DEFAULTTONEAREST), &mi)) return;
        GetWindowRect(s_frame, &s_saved);
        s_saved_style = GetWindowLongPtrA(s_frame, GWL_STYLE);
        SetWindowLongPtrA(s_frame, GWL_STYLE, (s_saved_style & ~WS_OVERLAPPEDWINDOW) | WS_POPUP);
        SetWindowPos(s_frame, HWND_TOP, mi.rcMonitor.left, mi.rcMonitor.top, mi.rcMonitor.right - mi.rcMonitor.left,
                     mi.rcMonitor.bottom - mi.rcMonitor.top, SWP_FRAMECHANGED | SWP_SHOWWINDOW);
        s_full = 1;
    } else {
        SetWindowLongPtrA(s_frame, GWL_STYLE, s_saved_style);
        SetWindowPos(s_frame, NULL, s_saved.left, s_saved.top, s_saved.right - s_saved.left, s_saved.bottom - s_saved.top,
                     SWP_FRAMECHANGED | SWP_NOZORDER | SWP_SHOWWINDOW);
        s_full = 0;
    }
#ifdef MVC2_RELEASE
    ini_path(ini, sizeof ini);
    WritePrivateProfileStringA("display", "fullscreen", s_full ? "1" : "0", ini);
#else
    (void)ini;
#endif
    place_game();
}

static LRESULT CALLBACK frame_proc(HWND h, UINT m, WPARAM w, LPARAM l)
{
    switch (m) {
    case WM_TIMER:
        if (w == TIMER_TICK) lobby_tick();
        else if (w == TIMER_CLOSE) { KillTimer(h, TIMER_CLOSE); TerminateJobObject(s_job, 0); }
        return 0;
    case WM_FB_TOGGLE_FULLSCREEN:
        toggle_fullscreen();
        return 0;
    case WM_KEYDOWN:                                          /* only while the game's window does not have the keyboard */
        if (w == VK_F11 && !(l & (1 << 30))) toggle_fullscreen();
        else if (w == VK_F2 && !(l & (1 << 30))) { extern void mvc2_panel_toggle(void); mvc2_panel_toggle(); }
        return 0;
    case WM_SYSKEYDOWN:
        if (w == VK_RETURN) { if ((l & (1 << 29)) && !(l & (1 << 30))) toggle_fullscreen(); return 0; }
        break;
    case WM_SIZE:
        place_game();
        InvalidateRect(h, NULL, FALSE);
        return 0;
    case WM_ACTIVATE:
        if (LOWORD(w) != WA_INACTIVE && s_game_wnd) { SetFocus(s_game_wnd); return 0; }
        break;
    case WM_SETFOCUS:
        if (s_game_wnd) SetFocus(s_game_wnd);
        return 0;
    case WM_ERASEBKGND:
        return 1;
    case WM_PAINT: {
        PAINTSTRUCT ps;
        RECT c;
        HDC dc = BeginPaint(h, &ps);
        extern int mvc2_panel_width_now(void);
        GetClientRect(h, &c);
        c.right -= mvc2_panel_width_now();
        FillRect(dc, &c, (HBRUSH)GetStockObject(BLACK_BRUSH));
        if (!s_game_wnd) {                                    /* between two games */
            int px = c.bottom / 24 < 14 ? 14 : c.bottom / 24;
            HFONT f = CreateFontA(-px, 0, 0, 0, FW_SEMIBOLD, 0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, "Segoe UI");
            HGDIOBJ old = SelectObject(dc, f);
            SetBkMode(dc, TRANSPARENT);
            SetTextColor(dc, RGB(200, 200, 190));
            DrawTextA(dc, s_closing ? "Leaving the room..." : "Loading...", -1, &c, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
            SelectObject(dc, old);
            DeleteObject(f);
        }
        EndPaint(h, &ps);
        return 0;
    }
    case WM_CLOSE:
        lobby_close();
        return 0;
    case WM_DESTROY:
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcA(h, m, w, l);
}

/* The lobby process's life (main.c, instead of the game): the window, the panel, and a game in it at all times. */
int mvc2_room_lobby_main(void)
{
    extern void mvc2_panel_init(void);
    WNDCLASSA wc;
    RECT r, work;
    MSG msg;
    HINSTANCE inst = GetModuleHandleA(NULL);
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION lim;
    const char *e = getenv("RECOMP_WINDOW_SCALE");
    int scale = e ? atoi(e) : 2, h, pw;
    char idle[700];
    if (scale < 1 || scale > 8) scale = 2;
    s_job = CreateJobObjectA(NULL, NULL);                    /* the game ends with this process, whatever ends it */
    memset(&lim, 0, sizeof lim);
    lim.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
    if (s_job) SetInformationJobObject(s_job, JobObjectExtendedLimitInformation, &lim, sizeof lim);
    memset(&wc, 0, sizeof wc);
    wc.lpfnWndProc = frame_proc;
    wc.hInstance = inst;
    wc.hCursor = LoadCursorA(NULL, IDC_ARROW);
    wc.hIcon = LoadIconA(inst, MAKEINTRESOURCEA(1));
    wc.lpszClassName = "MvC2RoomWindow";
    RegisterClassA(&wc);
    if (!SystemParametersInfoA(SPI_GETWORKAREA, 0, &work, 0)) { work.left = work.top = 0; work.right = 1920; work.bottom = 1080; }
    for (;; scale--) {                                        /* the game 4:3 at 480 x scale, the panel beside it */
        h = 480 * scale;
        pw = h * 5 / 12; if (pw < 300) pw = 300; if (pw > 560) pw = 560;
        r.left = r.top = 0; r.right = h * 4 / 3 + pw; r.bottom = h;
        AdjustWindowRect(&r, WS_OVERLAPPEDWINDOW, FALSE);
        if (scale <= 1 || (r.right - r.left <= work.right - work.left && r.bottom - r.top <= work.bottom - work.top)) break;
    }
    s_frame = CreateWindowExA(0, wc.lpszClassName, "Marvel vs. Capcom 2", WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN,
                              work.left + ((work.right - work.left) - (r.right - r.left)) / 2,
                              work.top + ((work.bottom - work.top) - (r.bottom - r.top)) / 2,
                              r.right - r.left, r.bottom - r.top, NULL, NULL, inst, NULL);
    if (!s_frame) { logf_("could not make the room's window (error %lu)", GetLastError()); return 1; }
    ShowWindow(s_frame, SW_SHOWNORMAL);
    if ((e = getenv("RECOMP_FULLSCREEN")) != NULL && *e && *e != '0') toggle_fullscreen();
    UpdateWindow(s_frame);
    mvc2_panel_init();
    logf_("the room's window is up; the game runs in it");
    idle_extra(idle, sizeof idle);
    start_game(idle);
    SetTimer(s_frame, TIMER_TICK, 10, NULL);
    while (GetMessageA(&msg, NULL, 0, 0) > 0) { TranslateMessage(&msg); DispatchMessageA(&msg); }
    Sleep(300);                                               /* the connection thread sends the 'Q' */
    if (s_switch_set) switch_launch(s_switch);
    fflush(stderr);
    return 0;
}
