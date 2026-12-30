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
 * the letter dial, 'L' join another room or leave: the F1 menu's Network tab, 'r' ready to be seen, 'c' a spectator's
 * game catching up: its frame and the frames it has); to the game the lobby passes 'G', 'V'
 * and 'I', 'y' (the pads are the panel's) and 'u' (the room's window covers the game: it is silent then).
 *
 * Every match starts a fresh game: when the server says a match starts ('G' to its two players, 'V' to everyone else),
 * the lobby passes it to the game, which first shows the game's own finish (the K.O. or the time over, 3 s; a spectator the same, a few seconds behind: the server passes on the
 * host's inputs of the match just over), then says it is done ('z') and ends; then the room covers it with the
 * winner's screen and the board. The lobby starts the next one once the old one is gone (it holds the game's
 * partition files until then). A game that does not answer within 25 s is ended and the lobby starts the next one
 * itself. While the game shows, a banner over its top names player 1 and player 2 (banner_tick). The connection to the server stays: the room never sees the player leave. The command line the
 * game is started with adds:
 *   --lobby <address> --lobby-token <token> [--lobby-match <id> | --lobby-watch <id>] --unlock 0|1 --rules 0|1|2 [--lobby-auto 0|1]
 *   [--stage 0-16: the match's stage, the server's stages setting] [--buttons <p1>,<p2>: the two seats' Button Configs,
 *   mvc2_buttons.c]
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
 * MVC2_LOBBY_AUTOREADY=1 gets in line by itself whenever it can. MVC2_BOT_KEY=<key> (the server's web UI, Bots): this game
 * is one of the server's bots, and gets its name, its level and its brain from there (bot_from_server).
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
#include <math.h>
#include "mvc2_fighters.h"
#include "mvc2_netquality.h"
#include "mvc2_room.h"
#include "mvc2_ui.h"
#include "../lobby/lobby_version.h"         /* the version, told to the room's server */
#ifdef __ANDROID__
#define SYSTEM "Android"
#elif defined(__linux__)
#define SYSTEM "Linux"
#else
#define SYSTEM "Windows"
#endif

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
extern void mvc2_rules_force(int v);

#define PROTO     1
#define MAX_MSG   (4u << 20)

static int  s_on;                          /* in a room (the command line asked for one) */
static char s_server[256];
static char s_token[40];                   /* from the welcome; carried across restarts */
static uint32_t s_match_arg, s_watch_arg;  /* the match this game was started for, as a player or a spectator */
static int  s_side_arg;                    /* 1 or 2: this game's side in s_match_arg */
static int  s_unlock = -1;
static int  s_rules = -1;                    /* the match's fight rules (mvc2_rules.c), from the server (--rules) */
static const char *rules_arg(int v) { return v == 1 ? " --rules 1" : v == 2 ? " --rules 2" : " --rules 0"; }
static int  s_stage_arg = -1;                /* the match's stage from the server (--stage), -1: the game's own pick */
static int  s_auto_arg;                    /* --lobby-auto 1: walk the menus to the character select (mvc2_netplay.c) */
static volatile DWORD s_main_tick;         /* when the game's thread last ran a frame (the watchdog) */
static char s_id[40], s_name[40];
static int  s_port = 7000;
static int  s_autoready;
static char s_bot_key[40];                 /* one of the server's bots (MVC2_BOT_KEY) */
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
static SOCKET connect_to(const char *typed)
{
    extern void mvc2_public_resolve(const char *addr, char *out, size_t n);
    char addr[256], host[256], port[16] = "7400";
    const char *c;
    struct addrinfo hints, *res = NULL, *ai;
    SOCKET s = INVALID_SOCKET;
    mvc2_public_resolve(typed, addr, sizeof addr);   /* "public": the public server, whose address is never shown */
    c = strrchr(addr, ':');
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
    if (s_rules >= 0) strncat(extra, rules_arg(s_rules), sizeof extra - strlen(extra) - 1);
    restart(extra);
}

/* How this game is getting on with the other player's ('S', net=), for the server's log: said when the two are connected,
 * and while they are not, from 5 s on, whenever something changes. What netplay (mvc2_netplay.c) knows is in the log it
 * writes; only these facts go out, no addresses. Called every so often on the room's or the game's watch thread. */
static int s_result_sent;                /* below */
static void quality_report(void)
{
    extern int mvc2_net_lost(void);
    static int n, pad = -1;
    MvC2NetQuality q;
    char t[400];
    int off = mvc2_net_pad_off();
    static int lost_said;
    if (s_match_arg && !s_result_sent && !lost_said && mvc2_net_lost()) {   /* the other game went silent: this one goes on alone */
        lost_said = 1;
        snprintf(t, sizeof t, "match=%u\nnet=lost", s_match_arg);
        send_text('S', t);
    }
    if (!s_match_arg || !mvc2_net_session() || s_result_sent) return;
    if (off != pad) {                                 /* the player's buttons do nothing in the game, and why; or they do again */
        if (pad >= 0 || off) { snprintf(t, sizeof t, "match=%u\npad=%s", s_match_arg, off == 1 ? "chat" : off == 2 ? "window" : "game"); send_text('S', t); }
        pad = off;
    }
    if (mvc2_net_quality(&q) == n) return;
    n = q.n;
    snprintf(t, sizeof t, "match=%u\nping=%d\nptop=%d\nloss=%d\ndelay=%d\nauto=%d\nlate=%d\nltop=%d\nrb=%d\nredone=%d\nheld=%d\nframes=%d\nfps=%d\nslow=%d\nslowrb=%d\nredo=%d",
             s_match_arg, q.ping, q.ping_top, q.loss, q.delay10, q.is_auto, q.late10, q.late_top, q.rollbacks, q.redone, q.held, q.frames, q.fps10, q.slow, q.slow_redo, q.can_redo);
    send_text('S', t);
}

static void net_report(void)
{
    extern const char *mvc2_data_dir(void);
    extern int mvc2_net_waiting(void);
    static DWORD t0, last;
    static char said[96];
    char path[MAX_PATH], line[512], now[96];
    const char *refused = "", *via = NULL;
    int addr = 0;
    FILE *f;
    quality_report();
    if (!s_match_arg || !mvc2_net_session() || !strncmp(said, "net=connected", 13)) return;
    if (!t0) { t0 = last = GetTickCount(); return; }
    if (GetTickCount() - last < 1000) return;
    last = GetTickCount();
    snprintf(path, sizeof path, "%s\\netplay.log", mvc2_data_dir());
    if ((f = fopen(path, "rb")) == NULL) return;
    while (fgets(line, sizeof line, f)) {
        if (!strncmp(line, "lobby: the other player is at", 29)) addr = 1;
        else if (!strncmp(line, "peer has a different build", 26)) refused = "\nrefused=version";
        else if (!strncmp(line, "peer has other game settings", 28)) refused = "\nrefused=settings";
        else if (!strncmp(line, "a game for match", 16) || !strncmp(line, "a host for match", 16)) refused = "\nrefused=match";
        else if (!strncmp(line, "connected through the lobby server", 34)) via = "relay";
        else if (!strncmp(line, "connected to host", 17)) { if (!via) via = "direct"; break; }
        else if (!strncmp(line, "peer ", 5) && strstr(line, " joined")) { via = strstr(line, "relay") ? "relay" : "direct"; break; }
    }
    fclose(f);
    if (via && !mvc2_net_waiting()) snprintf(now, sizeof now, "net=connected\nvia=%s", via);
    else if (GetTickCount() - t0 < 5000) return;
    else snprintf(now, sizeof now, "net=waiting\naddr=%d%s", addr, refused);
    if (!strcmp(now, said)) return;
    snprintf(said, sizeof said, "%s", now);
    snprintf(line, sizeof line, "match=%u\n%s", s_match_arg, now);
    send_text('S', line);
}

static volatile SOCKET s_live = INVALID_SOCKET;   /* the connection, for mvc2_room_crashed */
/* This program crashed and its report is written: hang up at once. Windows' own report keeps the process for seconds,
 * and the room would take it for connected. No lock: the crashed thread may hold it. */
void mvc2_room_crashed(void)
{
    SOCKET s = s_live;
    s_stop = 1;                                /* no reconnecting */
    if (s != INVALID_SOCKET) shutdown(s, SD_BOTH);
}

static DWORD WINAPI room_thread(LPVOID unused)
{
    int backoff = 500;
    DWORD again = 0;                       /* a server's bot was refused: try again after this long */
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
        s_live = s;
        s_connected = 1;
        LeaveCriticalSection(&s_lock);
        {
            extern void mvc2_buttons_hello(char *out, size_t n);   /* your Button Config (mvc2_buttons.c) */
            char btn[64];
            mvc2_buttons_hello(btn, sizeof btn);
            snprintf(hello, sizeof hello, "proto=%d\nbuild=%08x\nver=" LOBBY_VERSION "\nsys=" SYSTEM "\nid=%s\nname=%s\nport=%d%s%s%s%s%s", PROTO, mvc2_room_build(), s_id, s_name, s_port,
                     s_token[0] ? "\nresume=" : "", s_token, btn, s_bot_key[0] ? "\nbot=" : "", s_bot_key);
        }
        send_text('H', hello);
        logf_("connected to %s", s_server);
        again = 0;
        while (!s_stop && !again) {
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
            net_report();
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
                    if (in[4] == 'P') {                    /* MVC2_ROOM_LAG=<ms> (tests): every other answer that late */
                        static int lag = -1, odd;
                        if (lag < 0) lag = getenv("MVC2_ROOM_LAG") ? atoi(getenv("MVC2_ROOM_LAG")) : 0;
                        if (lag && (odd ^= 1)) Sleep((DWORD)lag);
                        send_msg('P', in + 5, len - 1);
                    }           /* the ping, answered here: no frame delay */
                    else queue_in((char)in[4], in + 5, len - 1);
                    if (in[4] == 'E' || in[4] == 'K') {                        /* refused or kicked: no reconnecting */
                        if (s_bot_key[0]) again = 60000;                       /* the server's bot: later (a full room, another version) */
                        else s_stop = 1;
                    }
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
        s_live = INVALID_SOCKET;
        LeaveCriticalSection(&s_lock);
        closesocket(s);
        free(in);
        if (!s_stop) { logf_("lost the room's connection; reconnecting"); queue_in('#', (const uint8_t *)"", 0); Sleep(again ? again : 500); }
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
                                           L"--lobby-side", L"--unlock", L"--rules", L"--stage", L"--pause", L"--lobby-after", L"--lobby-auto", L"--lobby-child",
                                           L"--buttons" };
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

static DWORD    s_res_t;                 /* when the result had held (GetTickCount): match_frame */
static int      s_over;                  /* the finish has been shown and the room covers this game ('w', over_frame) */
static void finish_send(void)            /* 'f': the frame the result was decided on, for the winner's screen */
{
    static uint32_t px[4 + 400 * 300];
    int gw, gh;
    extern int mvc2_frame_grab_get(uint32_t *out, int *w, int *h);
    if (s_res_t && mvc2_frame_grab_get(px + 2, &gw, &gh) && gw * gh <= 400 * 300) {
        px[0] = s_match_arg ? s_match_arg : s_watch_arg;
        px[1] = (uint32_t)gw | (uint32_t)gh << 16;
        send_msg('f', px, (size_t)(2 + gw * gh) * 4);
    }
}
static void restart(const char *extra)
{
    extern void mvc2_diag_flush(void);
    if (s_role == ROLE_GAME) {                           /* the lobby starts the next game once this one is gone */
        if (!s_over) finish_send();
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
#ifdef MVC2_BOT_ONLY
static void bot_game_end(uint32_t match);
#endif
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
static void chat_add(uint32_t id, int from, const char *name, const char *text, int admin)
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
    c->admin = admin;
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
    memset(&s_view.net, 0, sizeof s_view.net);
    if (kv_get(t, "mnet", v, sizeof v))                  /* how the match's connection is: ping, lost in 1000, both delays in tenths */
        sscanf(v, "%d %d %d %d", &s_view.net.ping, &s_view.net.loss, &s_view.net.delay[0], &s_view.net.delay[1]);
    s_view.choosing = kv_get(t, "choose", v, sizeof v) && atoi(v) > 0;
    s_view.choose_t = s_view.choosing ? GetTickCount() + (DWORD)atoi(v) * 1000u : 0;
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
int mvc2_room_trouble(const RoomPerson *p)      /* the signs for a person's name: ui_trouble_icons */
{
    return !p ? 0 : (strchr(p->flags, 'N') ? UI_WEAK_NET : 0) | (strchr(p->flags, 'S') ? UI_SLOW_PC : 0);
}
/* The match's two names ('G' or 'V'); the lobby hands them to its game ('N'), for the pause box. */
static char s_pl_name[2][40];
int mvc2_room_player_name(int side, char *out, size_t n)      /* side 0, 1; 0: not known */
{
    if (!s_on || side < 0 || side > 1 || !s_pl_name[side][0]) return 0;
    snprintf(out, n, "%s", s_pl_name[side]);
    return 1;
}
static void pl_names(const char *t)
{
    kv_get(t, "p1", s_pl_name[0], sizeof s_pl_name[0]);
    kv_get(t, "p2", s_pl_name[1], sizeof s_pl_name[1]);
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
static void upload_flush(void);
static uint32_t s_vs_frames;
static int      s_max_hp[2];

static void match_frame(void)
{
    Mvc2Fighter f;
    int p, m, hp[2] = { 0, 0 }, alive[2] = { 0, 0 }, chars[2][3], w = 0;     /* w: 1 or 2 has won, DRAW, 0 not over */
    enum { DRAW = 3 };
    static int clock_ran;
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
    if (!mvc2_match_on()) { s_res_hold = 0; clock_ran = 0; return; }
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
    if (timer) clock_ran = 1;
    if (alive[0] && !alive[1]) w = 1;
    else if (alive[1] && !alive[0]) w = 2;
    else if (!alive[0]) w = clock_ran ? DRAW : 0;                    /* a double K.O. */
    else if (timer == 0) w = hp[0] > hp[1] ? 1 : hp[1] > hp[0] ? 2 : clock_ran ? DRAW : 0;
    if (!w || w != s_res_winner) { s_res_winner = w; s_res_hold = 0; return; }
    if (s_res_hold < 30) {                                           /* held for 30 frames: no rollback can undo it */
        s_res_hold += (int)adv;
        if (s_res_hold < 30) return;
        s_res_frame = fn; s_res_t = GetTickCount();
        {   /* the picture for the winner's screen: now, half a second after the K.O. or the time over (the bars
             * settled), in case this game ends early; again GRAB_MS later, the end of the finish (over_frame) */
            extern void mvc2_frame_grab_request(void);
            mvc2_frame_grab_request();
        }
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
        if (w == DRAW) logf_("watched match %u: a draw (health %d to %d) at frame %u", s_watch_arg, hp[0], hp[1], s_res_frame);
        else logf_("watched match %u: player %d wins (health %d to %d) at frame %u", s_watch_arg, w, hp[0], hp[1], s_res_frame);
        s_result_sent = 1;
        return;
    }
    {
        char t[300];
        int me = s_side_arg - 1, opp = 1 - me, left = 0, life[2];
        for (m = 0; m < 3; m++) if (mvc2_fighter_read(MVC2_FIGHTER_SLOT(me, m), &f) && f.health > 0) left++;
        for (p = 0; p < 2; p++) {   /* the team's life left, of a full team: a sliver is 1%, not 0 */
            life[p] = (hp[p] * 100 + 3 * MVC2_HEALTH_MAX / 2) / (3 * MVC2_HEALTH_MAX);
            if (hp[p] > 0 && !life[p]) life[p] = 1;
        }
        snprintf(t, sizeof t, "match=%u\nwinner=%d\nchars=%02x,%02x,%02x\ndmg=%d\nleft=%d\nperfect=%d\nfight=%u\nhow=%s\nlife1=%d\nlife2=%d",
                 s_match_arg, w == DRAW ? 0 : w, chars[me][0] & 0xFF, chars[me][1] & 0xFF, chars[me][2] & 0xFF, 3 * MVC2_HEALTH_MAX - hp[opp], left,
                 w == s_side_arg && hp[me] == 3 * MVC2_HEALTH_MAX, s_res_frame - s_vs_start, alive[w == DRAW ? 0 : 2 - w] ? "time" : "ko",
                 life[0], life[1]);
        send_text('M', t);
        s_result_sent = 1;
        if (w == DRAW) logf_("match %u: a draw (health %d to %d) at frame %u", s_match_arg, hp[0], hp[1], s_res_frame);
        else logf_("match %u: player %d wins (health %d to %d) at frame %u", s_match_arg, w, hp[0], hp[1], s_res_frame);
    }
}

/* The state before a frame, as a number, once a second from every game of a match, the spectators' too: the server
 * compares them and its log says whose differs, and from which frame. */
void mvc2_room_hash(uint32_t f, uint64_t h)
{
    uint32_t id = s_match_arg ? s_match_arg : s_watch_arg;
    uint8_t b[16];
    if (!s_on || !id) return;
    memcpy(b, &id, 4); memcpy(b + 4, &f, 4); memcpy(b + 8, &h, 8);
    send_msg('h', b, sizeof b);
}
uint32_t mvc2_room_match_now(void) { return s_match_arg ? s_match_arg : s_watch_arg; }

/* This PC's speed in the match (mvc2_overlay.c, mvc2_auto_frame): the room shows a sign beside a slow player's name. */
void mvc2_room_perf(int slow)
{
    static int said;
    char t[48];
    if (!s_on || !s_match_arg || s_result_sent || slow == said) return;
    said = slow;
    snprintf(t, sizeof t, "match=%u\nperf=%d", s_match_arg, slow);
    send_text('S', t);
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
 * most 20 s, then starts again for the next match. */
static char  s_pending[700];
static DWORD s_pending_t;
/* A game shows the game's own finish before it starts again: the K.O. or the time over, 5 s after the result (which
 * held half a second); then the room's winner screen says who won and how. */
#define FINISH_MS 5000
static DWORD s_off_t;                    /* when the server ended this game's match without a result: the other one left, or was lost */
static int finish_shown(void)
{
    if (s_off_t) return 1;                                   /* no finish will come */
    if (!s_result_sent) return !s_match_arg;   /* a spectator's game that missed the result: when it has played what it has */
    return !mvc2_match_on() || GetTickCount() - s_res_t >= FINISH_MS;
}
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
    if ((f >= have && finish_shown()) || GetTickCount() - s_pending_t > 20000) restart(s_pending);
}

int mvc2_room_match_done(void) { return s_role != ROLE_GAME || !s_match_arg ? 0 : s_over ? 2 : s_result_sent ? 1 : 0; }

/* The match is over and nothing starts next yet (the server lets the winner decide: 'choose'): the game's finish is
 * shown, then the room's winner screen comes up over it all the same ('w'), where X leaves the queue and Y gets in line;
 * the pads are the room's from here. Still nothing after OVER_MS: a game in the room again, in no match. */
#define GRAB_MS 2000                      /* the picture for the winner's screen: this long after the result held */
#define OVER_MS 10500
static void idle_extra(char *out, size_t n);
static void over_frame(void)
{
    static DWORD t;
    static int grabbed;
    if (s_role == ROLE_GAME && s_res_t && !grabbed && GetTickCount() - s_res_t >= GRAB_MS) {   /* how the fight ended */
        extern void mvc2_frame_grab_request(void);
        grabbed = 1;
        mvc2_frame_grab_request();
    }
    if (s_role == ROLE_GAME && s_off_t && !s_pending[0] && GetTickCount() - s_off_t > 3000) {   /* and nobody is next: back to the room */
        char idle[700];
        idle_extra(idle, sizeof idle);
        restart(idle);
        return;
    }
    if (s_role != ROLE_GAME || !s_result_sent || s_pending[0]) return;
    if (!s_over) {
        if (GetTickCount() - s_res_t < FINISH_MS) return;
        finish_send();
        send_msg('w', "", 0);
        s_over = 1;
        t = GetTickCount();
    } else if (GetTickCount() - t > OVER_MS) {
        char idle[700];
        idle_extra(idle, sizeof idle);
        restart(idle);
    }
}

/* The server's board ('B', lobby/lobby_stats.c): the standings, the latest results and the match about to start, shown
 * in the room's window while a game loads (draw_board). Under s_view_cs. */
typedef struct { int rank, rating, w, l, streak, best, prov; char name[40], chars[16]; } BoardP;
typedef struct { long long time; int winner, length; char name[2][40], result[32], chars[2][16]; } BoardR;
typedef struct { char kind, featured; char title[48], sub[48], sub2[80], hdr[4][24]; int nrow; char row[8][4][64]; } BoardPanel;
typedef struct {
    int have, matches, players, ntop, nrec, ncard, have_h2h, h2h[2];
    long long now;                 /* the server's clock when it was sent */
    DWORD got_t;                   /* GetTickCount then */
    uint32_t match;
    BoardP top[30], card[2];
    BoardR rec[12];
    int npan;                      /* the stat panels (lobby_stats.c, board_panels), shown one at a time */
    BoardPanel pan[20];
} Board;
static Board s_board;
/* The match just over ('X'): the winner's screen, then the board, until the next game is ready ('r'). */
static struct { int have, winner, forfeit, ko, life[2]; uint32_t match; char name[2][40]; DWORD t; } s_win;   /* ko: 1 K.O., 0 time over, -1 not known */
static struct { uint32_t match, *px; int w, h; } s_last;   /* the frame the fight was decided on, from the game ('f'); under s_view_cs */
static int   s_ready;                 /* the game is ready to be seen ('r') */
static int   s_cover;                     /* the room's window covers the game's (a restart, a boot) */
static DWORD s_cover_from, s_cover_t;     /* from when, and since when (a game that never says it is ready) */
static uint32_t s_catch_f, s_catch_have;  /* a spectator's game catching up ('c'): its frame, the frames it has */
static DWORD s_catch_t;                   /* when it last said so */
static uint32_t s_game_match;             /* the match the room's game plays or watches (0: none) */
static int   s_win_pending;               /* a result whose finish the game is still showing */
/* The game has shown its finish (it says so with 'z', or it ended): the room covers it with the winner's screen. A
 * result more than 30 s old (a game that went on, nothing next) is not shown any more. */
static void win_cover(void)
{
    DWORD now = GetTickCount();
    if (!s_win_pending) return;
    s_win_pending = 0;
    if (now - s_win.t > 30000) { s_win.have = 0; return; }
    s_win.t = now;
    s_ready = 0;                          /* not this game any more: the next one says when */
    s_cover = 1;
    s_cover_from = s_cover_t = now;
}
/* The room's game is silent while the room's window covers it (its boot, the walk to the character select): */
static int   s_mute_sent = -1;            /* the room: what it last told the game ('u') */
static int   s_mute_want = -1, s_mute_done = -1;   /* the game: what the room wants, what it has set */
extern void  xa2_set_muted(int muted);
extern int   xa2_is_active(void);
#define WIN_DELAY 0                       /* (the game shows its own finish first; then win_cover) */
#define WIN_SHOW  10000                   /* the winner's screen; then the board */
#define WIN_LEAST 4000                    /* of it, for those who have nothing to decide */
static volatile LONG s_board_seq;
static DWORD s_board_drawn_t;
static int board_up(void);            /* the loading screen's last frame */
static int deciding(const RoomView *v)   /* this player won and the server waits to hear whether they stay */
{
    int i;
    if (!v->choosing || v->match_id || (int32_t)(v->choose_t - GetTickCount()) <= 0) return 0;
    for (i = 0; i < v->npeople; i++) if (v->people[i].num == v->you) return strchr(v->people[i].flags, 'W') != NULL;
    return 0;
}

static int split_tabs_(char *s, char **f, int max)
{
    int n = 0;
    while (n < max) { f[n++] = s; if ((s = strchr(s, '\t')) == NULL) break; *s++ = 0; }
    return n;
}

static void board_player(BoardP *p, char **f, int n, int at)   /* name rating wins losses streak <x> prov chars */
{
    memset(p, 0, sizeof *p);
    if (n < at + 8) return;
    snprintf(p->name, sizeof p->name, "%s", f[at]);
    p->rating = atoi(f[at + 1]); p->w = atoi(f[at + 2]); p->l = atoi(f[at + 3]); p->streak = atoi(f[at + 4]);
    p->prov = atoi(f[at + 6]);
    snprintf(p->chars, sizeof p->chars, "%s", f[at + 7]);
}

static void on_board(const char *d, uint32_t n)
{
    char *t = (char *)malloc((size_t)n + 1), *line, *nx;
    Board b;
    if (!t) return;
    memcpy(t, d, n); t[n] = 0;
    memset(&b, 0, sizeof b);
    for (line = t; line && *line; line = nx) {
        char *f[10];
        int k;
        if ((nx = strchr(line, '\n')) != NULL) *nx++ = 0;
        if (!strncmp(line, "now=", 4)) b.now = _atoi64(line + 4);
        else if (!strncmp(line, "matches=", 8)) b.matches = atoi(line + 8);
        else if (!strncmp(line, "players=", 8)) b.players = atoi(line + 8);
        else if (!strncmp(line, "L=", 2) && b.ntop < 30) {
            k = split_tabs_(line + 2, f, 9);
            if (k < 9) continue;
            board_player(&b.top[b.ntop], f, k, 1);
            b.top[b.ntop].rank = atoi(f[0]);
            b.top[b.ntop].best = atoi(f[6]);
            b.ntop++;
        } else if (!strncmp(line, "R=", 2) && b.nrec < 12) {
            BoardR *r = &b.rec[b.nrec];
            k = split_tabs_(line + 2, f, 8);
            if (k < 8) continue;
            r->time = _atoi64(f[0]);
            snprintf(r->name[0], sizeof r->name[0], "%s", f[1]);
            snprintf(r->name[1], sizeof r->name[1], "%s", f[2]);
            r->winner = atoi(f[3]);
            snprintf(r->result, sizeof r->result, "%s", f[4]);
            r->length = atoi(f[5]);
            snprintf(r->chars[0], sizeof r->chars[0], "%s", f[6]);
            snprintf(r->chars[1], sizeof r->chars[1], "%s", f[7]);
            b.nrec++;
        } else if (!strncmp(line, "Q=", 2) && b.npan < 20) {
            int x;
            k = split_tabs_(line + 2, f, 6);
            if (k < 2) continue;
            memset(&b.pan[b.npan], 0, sizeof b.pan[0]);
            b.pan[b.npan].kind = !strcmp(f[0], "art") ? 'a' : !strcmp(f[0], "teams") ? 't' : !strcmp(f[0], "main") ? 'm' :
                                 !strcmp(f[0], "table") || !strcmp(f[0], "tablef") ? 'T' : 0;
            b.pan[b.npan].featured = !strcmp(f[0], "tablef");
            if (!b.pan[b.npan].kind) continue;
            snprintf(b.pan[b.npan].title, sizeof b.pan[0].title, "%s", f[1]);
            if (b.pan[b.npan].kind == 'm') {
                if (k > 2) snprintf(b.pan[b.npan].sub, sizeof b.pan[0].sub, "%s", f[2]);
                if (k > 3) snprintf(b.pan[b.npan].sub2, sizeof b.pan[0].sub2, "%s", f[3]);
            } else for (x = 2; x < k && x < 6; x++) snprintf(b.pan[b.npan].hdr[x - 2], sizeof b.pan[0].hdr[0], "%s", f[x]);
            b.npan++;
        } else if (!strncmp(line, "q=", 2) && b.npan) {
            int x, pi = b.npan - 1;
            if (b.pan[pi].nrow >= 8) continue;
            k = split_tabs_(line + 2, f, 4);
            for (x = 0; x < k && x < 4; x++) snprintf(b.pan[pi].row[b.pan[pi].nrow][x], 64, "%s", f[x]);
            b.pan[pi].nrow++;
        } else if (!strncmp(line, "M=", 2)) b.match = (uint32_t)strtoul(line + 2, NULL, 10);
        else if (!strncmp(line, "P=", 2)) {
            int side;
            k = split_tabs_(line + 2, f, 9);
            side = atoi(f[0]);
            if (k < 9 || side < 1 || side > 2) continue;
            board_player(&b.card[side - 1], f, k, 1);
            b.card[side - 1].rank = atoi(f[6]);
            if (side > b.ncard) b.ncard = side;
        } else if (!strncmp(line, "H=", 2)) {
            k = split_tabs_(line + 2, f, 2);
            if (k == 2) { b.h2h[0] = atoi(f[0]); b.h2h[1] = atoi(f[1]); b.have_h2h = 1; }
        }
    }
    free(t);
    b.have = 1;
    b.got_t = GetTickCount();
    s_board = b;
    InterlockedIncrement(&s_board_seq);
}

static void lobby_next(const Msg *m, const char *extra, int is_play);
/* The room keeps the inputs of the match on ('I', as the server sends them) and gives them again to a game it starts
 * for that match: the ones that came while the game was not up yet (a spectator who joins late gets the match so far
 * at once, while the room's old game still runs) would be lost, and a watching game cannot fill a gap. */
static uint8_t *s_ib;
static size_t   s_ib_n, s_ib_cap;
static uint32_t s_ib_match;
static void inputs_keep(const uint8_t *d, size_t n)
{
    uint32_t id, len = (uint32_t)n;
#ifdef MVC2_BOT_ONLY
    return;                                                   /* it never watches */
#endif
    if (n < 12) return;
    memcpy(&id, d, 4);
    if (id != s_ib_match) { s_ib_match = id; s_ib_n = 0; }
    if (s_ib_n + 4 + n > ((size_t)16 << 20)) return;
    if (s_ib_n + 4 + n > s_ib_cap) {
        size_t cap = s_ib_cap ? s_ib_cap : 65536;
        uint8_t *b;
        while (cap < s_ib_n + 4 + n) cap *= 2;
        if (!(b = (uint8_t *)realloc(s_ib, cap))) return;
        s_ib = b; s_ib_cap = cap;
    }
    memcpy(s_ib + s_ib_n, &len, 4);
    memcpy(s_ib + s_ib_n + 4, d, n);
    s_ib_n += 4 + n;
}
static void lobby_to_game(char type, const void *d, size_t n);
/* A match's 'G' or 'V': the two seats' Button Configs (b1, b2) as the game's --buttons, or nothing (an older server). */
/* What a server says ends up on the next game's command line: a value may hold only what an address or a token is made
 * of, or it is dropped, and a number is one, within its limits. Else a server could add switches of its own. */
static int plain(const char *s)
{
    if (!*s) return 0;
    for (; *s; s++) if (!isalnum((unsigned char)*s) && !strchr(".:-_[]%", *s)) return 0;
    return 1;
}
static int kv_num(const char *t, const char *key, int none, int lo, int hi)
{
    char v[24];
    int n;
    if (!kv_get(t, key, v, sizeof v)) return none;
    n = atoi(v);
    return n < lo ? lo : n > hi ? hi : n;
}
static void buttons_arg(const char *t, char *out, size_t n);
static void match_args(const char *t, char *out, size_t n)   /* what 'G' and 'V' have in common */
{
    char btn[40], pause[24] = "";
    if (kv_get(t, "pause", btn, sizeof btn)) snprintf(pause, sizeof pause, " --pause %d", kv_num(t, "pause", 30, 5, 300));   /* the longest pause (pause_secs) */
    buttons_arg(t, btn, sizeof btn);
    snprintf(out, n, " --unlock %d --stage %d%s%s%s", kv_num(t, "unlock", 1, 0, 1), kv_num(t, "stage", -1, -1, 16),
             rules_arg(kv_num(t, "rules", 0, 0, 2)), pause, btn);
}
static void buttons_arg(const char *t, char *out, size_t n)
{
    char b1[16], b2[16];
    uint8_t c[9];
    extern int mvc2_buttons_parse(const char *s, uint8_t out[9]);
    out[0] = 0;
    if (kv_get(t, "b1", b1, sizeof b1) && kv_get(t, "b2", b2, sizeof b2) && mvc2_buttons_parse(b1, c) && mvc2_buttons_parse(b2, c))
        snprintf(out, n, " --buttons %s,%s", b1, b2);
}

/* Yours changed (mvc2_buttons.c): the server keeps it for your next match. */
void mvc2_room_buttons_changed(const char *hex, long long t)
{
    char m[64];
    if (!s_on) return;
    snprintf(m, sizeof m, "buttons=%s\nbuttons_t=%lld", hex, t);
    send_text('T', m);
}

/* A server's bot: "level=<1-10>\n\n<brain>", when it joins, after each of its matches and when the operator changes something.
 * Each match is a newly started game, which reads them (mvc2_bot.c), so they count from the next match on. */
static void bot_file(char *out, size_t n, const char *name)     /* MVC2_BOT_DIR: several bots of one copy of the game */
{
    extern const char *mvc2_data_dir(void);
    const char *d = getenv("MVC2_BOT_DIR");
    snprintf(out, n, "%s\\%s", d && *d ? d : mvc2_data_dir(), name);
}
static void bot_from_server(const char *d, size_t n)
{
    char path[MAX_PATH], tmp[MAX_PATH + 8], v[16];
    const char *b = strstr(d, "\n\n");
    FILE *f;
    if (!s_bot_key[0] || !b) return;
    b += 2;
    if (kv_get(d, "level", v, sizeof v)) _putenv_s("MVC2_BOT_LEVEL", v);
    {
        char ch[200];                                     /* the characters it picks from; none sent: any */
        _putenv_s("MVC2_BOT_CHARS", kv_get(d, "chars", ch, sizeof ch) ? ch : "");
    }
    bot_file(path, sizeof path, "bot_brain.txt");
    snprintf(tmp, sizeof tmp, "%s.new", path);
    if ((f = fopen(tmp, "wb")) == NULL) return;
    fwrite(b, 1, n - (size_t)(b - d), f);
    fclose(f);
    MoveFileExA(tmp, path, MOVEFILE_REPLACE_EXISTING);
    logf_("the server's brain for its bots: %u KB, level %s", (unsigned)((n - (size_t)(b - d)) / 1024), v);
}
/* What the last fight taught (bot_learned.txt, from the game): to the server. */
static void bot_to_server(void)
{
    char path[MAX_PATH], tmp[MAX_PATH + 8], *b;
    size_t n;
    FILE *f;
    if (!s_bot_key[0] || !s_connected || s_view.you <= 0) return;
    bot_file(path, sizeof path, "bot_learned.txt");
    snprintf(tmp, sizeof tmp, "%s.out", path);
    if (!MoveFileExA(path, tmp, MOVEFILE_REPLACE_EXISTING)) return;
    if ((f = fopen(tmp, "rb")) != NULL) {
        if ((b = (char *)malloc(250000)) != NULL) {
            n = fread(b, 1, 250000, f);
            while (n && b[n - 1] != '\n') n--;                 /* whole lines */
            if (n) send_msg('A', b, n);
            free(b);
        }
        fclose(f);
    }
    DeleteFileA(tmp);
}

static void on_message(Msg *m)
{
    const char *t = (const char *)m->d;
    char v[300];
    switch (m->type) {
    case 'W':
        kv_get(t, "token", s_token, sizeof s_token);
        if (!plain(s_token)) s_token[0] = 0;
        s_view.you = kv_get(t, "you", v, sizeof v) ? atoi(v) : 0;
        kv_get(t, "name", s_view.you_name, sizeof s_view.you_name);
        kv_get(t, "room", s_view.room, sizeof s_view.room);
        s_view.connected = 1;
        logf_("in the room \"%s\" as %s (%d)", s_view.room, s_view.you_name, s_view.you);
        break;
    case 'L': on_room(t); break;
    case 'A': bot_from_server(t, m->n); break;
    case 'B': on_board((const char *)m->d, m->n); break;
    case 'T': {                                             /* your Button Config, newer on the server (another PC) */
        extern void mvc2_buttons_from_server(const char *hex, long long t);
        char b[16];
        if (kv_get(t, "buttons", b, sizeof b)) mvc2_buttons_from_server(b, kv_get(t, "buttons_t", v, sizeof v) ? _atoi64(v) : 0);
        break;
    }
    case 'C': {
        char name[40], text[400];
        uint32_t id = kv_get(t, "id", v, sizeof v) ? (uint32_t)strtoul(v, NULL, 10) : 0;
        int from = kv_get(t, "from", v, sizeof v) ? atoi(v) : 0;
        kv_get(t, "name", name, sizeof name);
        kv_get(t, "text", text, sizeof text);
        chat_add(id, from, name, text, kv_get(t, "admin", v, sizeof v) && atoi(v));
        break;
    }
    case 'D': {
        uint32_t id = kv_get(t, "id", v, sizeof v) ? (uint32_t)strtoul(v, NULL, 10) : 0;
        int i;
        for (i = 0; i < ROOM_CHAT; i++) if (s_view.chat[i].id == id) { s_view.chat[i].text[0] = 0; s_view.chat[i].deleted = 1; }
        s_view.chat_seq++;
        break;
    }
    case 'N': pl_names(t); break;                           /* a game: its match's names, from the lobby */
    case 'G': {                                             /* this game plays the next match */
        pl_names(t);
        char role[8], peer[128], extra[700], common[160];
        uint32_t id = kv_get(t, "match", v, sizeof v) ? (uint32_t)strtoul(v, NULL, 10) : 0;
        int side = kv_num(t, "side", 0, 0, 2);
        if (!id || id == s_match_arg) break;               /* the match this game was started for */
        kv_get(t, "role", role, sizeof role);
        kv_get(t, "peer", peer, sizeof peer);
        match_args(t, common, sizeof common);
        if (!strcmp(role, "host")) snprintf(extra, sizeof extra, "--host %d", s_port);
        else if (plain(peer)) snprintf(extra, sizeof extra, "--join %s", peer);
        else { logf_("match %u: the server's address for the other player is no address", id); break; }
        snprintf(extra + strlen(extra), sizeof extra - strlen(extra), " --lobby \"%s\" --lobby-token %s --lobby-match %u --lobby-side %d --lobby-auto %d%s",
                 s_server, s_token, id, side, kv_num(t, "auto", 0, 0, 1), common);
        logf_("match %u: playing as player %d", id, side);
        if (s_role == ROLE_LOBBY) { lobby_next(m, extra, 1); break; }
        upload_flush();
        restart_soon(extra, 1);
        break;
    }
    case 'V': {                                             /* a match starts (or is on): watch it from its first frame */
        pl_names(t);
        char extra[700], common[160];
        uint32_t id = kv_get(t, "match", v, sizeof v) ? (uint32_t)strtoul(v, NULL, 10) : 0;
        if (!id || id == s_watch_arg || id == s_match_arg) break;
        match_args(t, common, sizeof common);
        snprintf(extra, sizeof extra, "--lobby \"%s\" --lobby-token %s --lobby-watch %u%s", s_server, s_token, id, common);
        logf_("match %u starts: watching", id);
        if (s_role == ROLE_LOBBY) { lobby_next(m, extra, 0); break; }
        restart_soon(extra, 0);
        break;
    }
    case 'I':
        if (s_role == ROLE_LOBBY) { inputs_keep(m->d, m->n); lobby_to_game('I', m->d, m->n); break; }
        if (m->n >= 12 && s_watch_arg && mvc2_net_watching()) {
            uint32_t id, first;
            uint16_t cnt, fb;
            memcpy(&id, m->d, 4); memcpy(&first, m->d + 4, 4); memcpy(&cnt, m->d + 8, 2); memcpy(&fb, m->d + 10, 2);
            if (id == s_watch_arg && fb == 8 && m->n == 12 + (uint32_t)cnt * 8) mvc2_net_watch_feed(first, cnt, m->d + 12);
        }
        break;
    case 'X': {
        char r[32] = "";
        uint32_t id = kv_get(t, "match", v, sizeof v) ? (uint32_t)strtoul(v, NULL, 10) : 0;
        kv_get(t, "result", r, sizeof r);
        logf_("match %u is over: %s, winner %s", id, r, kv_get(t, "winner", v, sizeof v) ? v : "?");
        s_view.last_match = id;
        snprintf(s_view.last_result, sizeof s_view.last_result, "%s", t);
        if (s_role == ROLE_LOBBY && id && id == s_match_arg) lobby_to_game('X', m->d, m->n);   /* its game too */
        if (s_role == ROLE_GAME && id && id == s_match_arg && !s_result_sent && strcmp(r, "ok") && strcmp(r, "draw")) {
            s_off_t = GetTickCount();
            if (!s_off_t) s_off_t = 1;
        }
        if (s_role == ROLE_LOBBY && kv_get(t, "winner", v, sizeof v) && (atoi(v) == 1 || atoi(v) == 2)) {
            s_win.winner = atoi(v);
            s_win.match = id;
            s_win.forfeit = strcmp(r, "ok") != 0;
            kv_get(t, "p1", s_win.name[0], sizeof s_win.name[0]);
            kv_get(t, "p2", s_win.name[1], sizeof s_win.name[1]);
            s_win.ko = kv_get(t, "how", v, sizeof v) ? !strcmp(v, "ko") : -1;
            s_win.life[0] = kv_get(t, "life1", v, sizeof v) ? atoi(v) : -1;
            s_win.life[1] = kv_get(t, "life2", v, sizeof v) ? atoi(v) : -1;
            s_win.t = GetTickCount();
            s_win.have = 1;
            s_win_pending = 1;   /* the game calls the winner first; the room's screen when it is done (win_cover) */
        }
#ifdef MVC2_BOT_ONLY
        /* Cancelled, or the other one left: the bot's game has no result of its own to end on, and would play on alone. */
        if (s_role == ROLE_LOBBY && strcmp(r, "ok") && strcmp(r, "draw")) bot_game_end(id);
#endif
        s_view.seq++;
        break;
    }
    case 'u':                                               /* a game: the room's window covers it (mute) or not */
        if (m->n >= 1) s_mute_want = m->d[0] != 0;
        break;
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
    case 'O':                                               /* the server is closing (a restart): connect again, not a kick */
        logf_("the room's server is closing; connecting again until it is back");
        mvc2_net_title("Room: the server is restarting, connecting again");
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
    over_frame();
    if (s_role == ROLE_GAME && s_mute_want >= 0 && s_mute_want != s_mute_done && xa2_is_active()) {
        xa2_set_muted(s_mute_want);   /* once the sound is up: the master voice is made with it */
        s_mute_done = s_mute_want;
    }
    if (s_role == ROLE_GAME) {   /* ready to be seen ('r'): at the character select (the walk there done), or booted */
        static int sent;
        static uint32_t frames;
        frames++;
        if (!sent) {
            int ready;
            if (s_watch_arg && mvc2_net_watching()) {
                uint32_t f = 0, have = 0;
                extern void mvc2_net_watch_info(uint32_t *frame, uint32_t *have);
                mvc2_net_watch_info(&f, &have);
                ready = f >= 3360 && have >= f && have - f <= 400;      /* caught up, past the walk (AUTO_VS_END) */
                if (!ready) {   /* still catching up: says how far, once a second (the room keeps its screen up) */
                    static DWORD t_said;
                    if (GetTickCount() - t_said >= 1000) {
                        char c[40];
                        snprintf(c, sizeof c, "%u %u", f, have);
                        send_text('c', c);
                        t_said = GetTickCount();
                    }
                }
            } else if (s_match_arg) {
                extern int mvc2_net_auto_versus_busy(void);
                ready = mvc2_net_session() && mvc2_net_confirmed() > 30 && !mvc2_net_auto_versus_busy();
            }
            else ready = frames > 90;
            if (ready) { send_text('r', ""); sent = 1; }
        }
    }
    if (s_up_count && GetTickCount() - s_up_t >= 100) upload_flush();
    if (s_autoready && s_view.connected && !mvc2_room_line_pos() && s_view.you &&
        GetTickCount() - t_title > 1000) {
        int i, playing = 0;
        for (i = 0; i < s_view.npeople; i++) if (s_view.people[i].num == s_view.you && strpbrk(s_view.people[i].flags, "PW")) playing = 1;
        if (!playing || (s_view.choosing && !s_view.match_id)) mvc2_room_ready(1);   /* the winner too: a bot plays on */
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
        else if (!_stricmp(a, "--rules")) { s_rules = atoi(n) == 1 || atoi(n) == 2 ? atoi(n) : 0; i++; }
        else if (!_stricmp(a, "--stage")) { s_stage_arg = atoi(n); i++; }
        else if (!_stricmp(a, "--pause")) { extern void mvc2_net_pause_limit(int secs); mvc2_net_pause_limit(atoi(n)); i++; }
        else if (!_stricmp(a, "--lobby-auto")) { s_auto_arg = atoi(n) != 0; i++; }
        else if (!_stricmp(a, "--buttons")) { extern void mvc2_buttons_set_seats(const char *); mvc2_buttons_set_seats(n); i++; }
        else if (!_stricmp(a, "--lobby-child")) {          /* a game in the lobby's window: its pipes and the window */
            unsigned long long pin = 0, pout = 0, wnd = 0;
            if (sscanf(n, "%llu,%llu,%llu", &pin, &pout, &wnd) == 3) {
                char hv[32];
                s_role = ROLE_GAME;
                s_mute_want = 1;                         /* silent until the room shows it ('u') */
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
    ui_utf8(s_name, sizeof s_name);                          /* from a file or the environment: maybe in this PC's code page */
    if (!s_name[0]) snprintf(s_name, sizeof s_name, "Player %.4s", s_id);
    s_port = (v = getenv("MVC2_LOBBY_PORT")) != NULL ? atoi(v) : (int)GetPrivateProfileIntA("netplay", "port", 7000, ini);
    s_autoready = getenv("MVC2_LOBBY_AUTOREADY") && atoi(getenv("MVC2_LOBBY_AUTOREADY"));
    if ((v = getenv("MVC2_BOT_KEY")) != NULL && v[0]) {
        char p[MAX_PATH];
        snprintf(s_bot_key, sizeof s_bot_key, "%s", v);
        s_autoready = 1;
        _putenv_s("MVC2_BOT", "1");
        _putenv_s("MVC2_BOT_NET", "1");
        bot_file(p, sizeof p, "bot_brain.txt"); _putenv_s("MVC2_BOT_BRAIN", p);
        bot_file(p, sizeof p, "bot_learned.txt"); _putenv_s("MVC2_BOT_LEARNED", p);
    }
    if (s_watch_arg) _putenv_s("MVC2_NET_WATCH", "1");
    if (s_unlock >= 0) mvc2_unlocks_force(s_unlock);    /* the room's rule, the same for everyone in the match */
    if (s_rules >= 0) mvc2_rules_force(s_rules);
    { extern void mvc2_stage_set(int st); if (s_stage_arg >= 0) mvc2_stage_set(s_stage_arg); }   /* the match's stage, the same */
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
    for (;;) { Sleep(1000); watchdog(); net_report(); }
}
/* For the panel's calls in a game (mvc2_panel.c): the pads go to the lobby's letter dial, F2 and T to its panel. */
int mvc2_room_game_pad(uint32_t b, int playing)
{
    extern int mvc2_match_on(void);
    static uint32_t lb = ~0u;
    static int lp = -1;
    /* A match just decided still counts as played until the room covers it: the last presses of the fight are not for
     * the room (X there would leave the queue). */
    playing = s_over ? 0 : (playing || (s_match_arg && s_result_sent)) | (mvc2_match_on() ? 2 : 0);    /* bit 1: a fight is on (solo too): X and Y are the game's */
    playing |= (mvc2_prompt_style() + 1) << 2 | (mvc2_prompt_pad_style() + 1) << 5;   /* bits 2-4, 5-7: the devices (prompts) */
    if (b != lb || playing != lp) {
        uint8_t d[5];
        memcpy(d, &b, 4); d[4] = (uint8_t)playing;
        send_msg('p', d, 5);
        lb = b; lp = playing;
    }
    return s_remote_typing != 0 || s_over;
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
static uint32_t s_gpad; static int s_gplay, s_gfight, s_typing_sent = -1;   /* the game's pads, netplay, a fight on */
int mvc2_room_game_fight(void) { return s_gfight; }
int mvc2_room_game_playing(void) { return s_gplay; }       /* the game has the pads: a match, up to its finish */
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

#ifdef MVC2_BOT_ONLY
/* The match its game plays ended without a result: the game is closed, as if it had asked for the next one. */
static void bot_game_end(uint32_t match)
{
    if (!s_game || s_game_match != match || s_fallback[0]) return;
    logf_("match %u ended without a result: closing its game", match);
    s_next_set = 1;
    TerminateProcess(s_game, 1);
}
#endif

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
#ifdef MVC2_BOT_ONLY                                          /* a game runs only for the bot's own matches */
    if (!strstr(extra, "--lobby-match ")) {
        s_match_arg = s_watch_arg = 0; s_side_arg = 0;
        s_next_set = 0; s_fallback[0] = 0; s_fallback_t = 0; s_fallback_play = 0;
        return;
    }
#endif
    s_game_t = GetTickCount();
    win_cover();
    if (!s_cover) { s_cover = 1; s_cover_from = s_cover_t = s_game_t; }
    s_mute_sent = -1;
    {   /* the match this game plays or watches (the banner over it) */
        const char *a = strstr(extra, "--lobby-match "), *b = strstr(extra, "--lobby-watch ");
        s_game_match = a ? (uint32_t)strtoul(a + 14, NULL, 10) : b ? (uint32_t)strtoul(b + 14, NULL, 10) : 0;
    }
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
    if (s_game_match && s_pl_name[0][0]) {
        char nm[100];
        snprintf(nm, sizeof nm, "p1=%s\np2=%s", s_pl_name[0], s_pl_name[1]);
        lobby_to_game('N', nm, strlen(nm));
    }
    if (s_game_match && s_game_match == s_ib_match && s_ib_n) {   /* the match's inputs so far (inputs_keep) */
        size_t o = 0;
        uint32_t len;
        while (o + 4 <= s_ib_n) { memcpy(&len, s_ib + o, 4); lobby_to_game('I', s_ib + o + 4, len); o += 4 + len; }
    }
    from_rd = NULL;
    s_match_arg = arg_u32(extra, "--lobby-match ");
    s_watch_arg = arg_u32(extra, "--lobby-watch ");
    s_side_arg = (int)arg_u32(extra, "--lobby-side ");
    s_ready = 0;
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
    case 'z': snprintf(s_next, sizeof s_next, "%s", (const char *)m->d); s_next_set = 1; win_cover(); break;
    case 'w': win_cover(); break;                          /* its match's finish is shown, nothing next yet */
    case 'r': s_ready = 1; break;                          /* the game is ready to be seen */
    case 'f': {                                             /* the frame the fight was decided on: match, w | h << 16, pixels */
        uint32_t hd[2], w, h;
        if (m->n < 8) break;
        memcpy(hd, m->d, 8);
        w = hd[1] & 0xFFFF; h = hd[1] >> 16;
        if (!w || !h || w > 800 || h > 600 || m->n != 8 + w * h * 4) break;
        EnterCriticalSection(&s_view_cs);
        free(s_last.px);
        if ((s_last.px = (uint32_t *)malloc(w * h * 4)) != NULL) {
            memcpy(s_last.px, m->d + 8, w * h * 4);
            s_last.match = hd[0]; s_last.w = (int)w; s_last.h = (int)h;
        }
        LeaveCriticalSection(&s_view_cs);
        logf_("the deciding frame of match %u: %ux%u", hd[0], w, h);
        break;
    }
    case 'c': {                                             /* a spectator's game catching up: "<frame> <have>" */
        unsigned f = 0, have = 0;
        if (sscanf((const char *)m->d, "%u %u", &f, &have) == 2) {
            if (f > s_catch_f || GetTickCount() - s_catch_t > 5000) s_cover_t = GetTickCount();   /* moving: not stuck */
            s_catch_f = f; s_catch_have = have; s_catch_t = GetTickCount();
        }
        break;
    }
    case 'k':
        if (m->n && m->d[0] == '2') { extern void mvc2_panel_toggle(void); mvc2_panel_toggle(); }
        else if (m->n && m->d[0] == 'T') { extern int mvc2_panel_chat_key(void); mvc2_panel_chat_key(); }
        break;
    case 'p':
        if (m->n >= 5) {
            uint32_t old = s_gpad;
            memcpy(&s_gpad, m->d, 4); s_gplay = m->d[4] & 1; s_gfight = m->d[4] >> 1 & 1;
            if (s_gplay && s_gfight && (s_gpad & ~old & 0xFFFFFFu)) { extern void mvc2_panel_play(void); mvc2_panel_play(); }   /* in your own fight a press is for the game, not for a chat box left open */
            {   /* the game's device in use, for the prompts: when it changes, or at a press in the game (this window's
                 * own keys count too, in between) */
                static int last = -1;
                int st = m->d[4] >> 2 & 7, pst = m->d[4] >> 5 & 7;
                if (st * 8 + pst != last || (s_gpad & ~old)) {
                    if (pst) mvc2_prompt_set(pst - 1);      /* the pad (and its kind)... */
                    if (st) mvc2_prompt_set(st - 1);        /* ...then what is in use, maybe the keyboard */
                    last = st * 8 + pst;
                }
            }
        }
        break;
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
    extern void mvc2_panel_game_rect(RECT *c);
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
    mvc2_panel_game_rect(&c);
    if (c.right < 1) c.right = 1;
    GetWindowRect(g, &r);
    MapWindowPoints(NULL, s_frame, (POINT *)&r, 2);
    {   /* covered: the game keeps running (and the keyboard) just past the window's right edge, out of sight */
        int x = 0, cov = s_cover && GetTickCount() - s_cover_from < 0x80000000u;
        if (s_cover && GetTickCount() - s_cover_t > 90000) s_cover = cov = 0;   /* never said it was ready */
        if (cov) { RECT f; GetClientRect(s_frame, &f); x = f.right + 16; }
        if (r.left != x || r.top || r.right - r.left != c.right || r.bottom != c.bottom) {
            SetWindowPos(g, NULL, x, 0, c.right, c.bottom, SWP_NOZORDER | SWP_NOACTIVATE | SWP_ASYNCWINDOWPOS);
            InvalidateRect(s_frame, NULL, FALSE);
        }
    }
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
        if (!playing || (s_view.choosing && !s_view.match_id)) mvc2_room_ready(1);   /* the winner too: a bot plays on */
    }
    if (s_view.refused[0]) snprintf(st, sizeof st, "%s", s_view.refused);
    else if (!s_view.connected) snprintf(st, sizeof st, "Room: connecting to %s", s_server);
    else if (s_match_arg) snprintf(st, sizeof st, "Room: playing %s vs %s", mvc2_room_name_of(s_view.match_p[0]), mvc2_room_name_of(s_view.match_p[1]));
    else if (s_watch_arg && s_view.match_id) snprintf(st, sizeof st, "Room: watching %s vs %s", mvc2_room_name_of(s_view.match_p[0]), mvc2_room_name_of(s_view.match_p[1]));
    else if (pos) snprintf(st, sizeof st, "Room: %d here, you are %d%s in line", s_view.people_total, pos, pos == 1 ? "st" : pos == 2 ? "nd" : pos == 3 ? "rd" : "th");
    else snprintf(st, sizeof st, "Room: %d here", s_view.people_total);
    LeaveCriticalSection(&s_view_cs);
    if (s_game_wnd) ui_window_text(s_game_wnd, gt, sizeof gt);
    if (gt[0] && strncmp(gt, "Xbox Recomp", 11)) snprintf(b, sizeof b, "%s  |  %s", gt, st);
    else snprintf(b, sizeof b, "Marvel vs. Capcom 2  |  %s", st);
    {
        static char cur[400];
        if (strcmp(cur, b)) { snprintf(cur, sizeof cur, "%s", b); ui_set_window_text(s_frame, b); }
    }
}

/* The banner over the top of the game: player 1's name at the left, player 2's at the right, so whoever watches sees
 * who plays which side. A click-through layered popup owned by the room's window, laid on the game's top strip (above
 * the health bars), from when the game shows (the character select) until the match's result. */
static HWND s_ban;
static char s_ban_key[200];

/* A name cut short, with a dot, until it is at most w wide: between two letters, not inside one. */
static void name_fit(HDC dc, char *s, size_t cap, int w)
{
    SIZE sz;
    size_t n = strlen(s), cut = 0;
    while (n > 2 && (ui_extent(dc, s, (int)n, &sz), sz.cx > w)) {
        n -= cut;                                           /* the dot */
        do n--; while (n && ((unsigned char)s[n] & 0xC0) == 0x80);
        if (n + 2 > cap) return;
        s[n++] = '.'; s[n] = 0; cut = 1;
    }
}

static LRESULT CALLBACK ban_proc(HWND h, UINT m, WPARAM w, LPARAM l)
{
    if (m == WM_NCHITTEST) return HTTRANSPARENT;
    return DefWindowProcW(h, m, w, l);
}

/* A name plate in the game's own look (its health bar plates): a slanted bar, red for player 1 and blue for player 2
 * fading to the game's purple, with diagonal stripes and a gold edge. lean: +1 leans right (/), -1 left (\). */
static void plate(uint32_t *px, int w, int h, int x0, int x1, int y0, int y1, int lean, uint32_t c0, uint32_t c1)
{
    int j, i, ph = y1 - y0, st = ph / 3 > 2 ? ph / 3 : 2;
    for (j = y0; j < y1; j++) {
        int k = lean > 0 ? (y1 - 1 - j) / 2 : (j - y0) / 2, a = x0 + k, b = x1 - (ph / 2 - k);
        if (j < 0 || j >= h) continue;
        if (lean < 0) { a = x0 + (ph / 2 - k); b = x1 - k; }
        for (i = a; i < b; i++) {
            uint32_t r, g, bl, f;
            int edge = j - y0 < 2 || y1 - 1 - j < 2 || i - a < 2 || b - 1 - i < 2;
            if (i < 0 || i >= w) continue;
            if (edge) { px[(size_t)j * w + i] = 0xFFD200; continue; }
            f = (uint32_t)(255 * (lean > 0 ? i - a : b - 1 - i) / (b - a > 1 ? b - a : 1));
            r = (((c0 >> 16) & 255) * (255 - f) + ((c1 >> 16) & 255) * f) / 255;
            g = (((c0 >> 8) & 255) * (255 - f) + ((c1 >> 8) & 255) * f) / 255;
            bl = ((c0 & 255) * (255 - f) + (c1 & 255) * f) / 255;
            if (((i + lean * j) / st) % 3 == 0) { r = r * 5 / 4 > 255 ? 255 : r * 5 / 4; g = g * 5 / 4 > 255 ? 255 : g * 5 / 4; bl = bl * 5 / 4 > 255 ? 255 : bl * 5 / 4; }
            if (j - y0 < ph / 2) { r = r + (255 - r) / 8; g = g + (255 - g) / 8; bl = bl + (255 - bl) / 8; }   /* a sheen on the top half */
            px[(size_t)j * w + i] = r << 16 | g << 8 | bl;
        }
    }
}

static void banner_draw(int x, int y, int w, int h, const char *n1, const char *n2, int tr1, int tr2)
{
    const uint32_t KEY = 0x010203;   /* not drawn on: see-through */
    HDC sdc = GetDC(NULL), dc = CreateCompatibleDC(sdc);
    BITMAPINFO bi;
    void *bits = NULL;
    uint32_t *px;
    HBITMAP bm;
    HGDIOBJ ob;
    UiFonts f;
    int i, ol = h / 16 > 1 ? h / 16 : 1, tag = h * 3 / 2, pw1, pw2, minw = w * 22 / 100, maxw = w * 40 / 100, top = h / 10, bot = h - h / 10;
    SIZE sz;
    RECT r;
    char t[48];
    int ih = h * 6 / 10, iw1 = ui_trouble_icons(NULL, 0, 0, ih, tr1, 0), iw2 = ui_trouble_icons(NULL, 0, 0, ih, tr2, 0);   /* the signs */
    if (iw1) iw1 += h / 3;
    if (iw2) iw2 += h / 3;
    memset(&bi, 0, sizeof bi);
    bi.bmiHeader.biSize = sizeof bi.bmiHeader;
    bi.bmiHeader.biWidth = w;
    bi.bmiHeader.biHeight = -h;
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    bm = CreateDIBSection(dc, &bi, DIB_RGB_COLORS, &bits, NULL, 0);
    if (!bm || !bits) { if (bm) DeleteObject(bm); DeleteDC(dc); ReleaseDC(NULL, sdc); return; }
    ob = SelectObject(dc, bm);
    px = (uint32_t *)bits;
    for (i = 0; i < w * h; i++) px[i] = KEY;
    ui_fonts_make(&f, (float)h * 0.80f / 30.0f);
    SelectObject(dc, f.art);
    ui_extent(dc, n1, (int)strlen(n1), &sz);
    pw1 = sz.cx + iw1 + tag + h * 2; if (pw1 < minw) pw1 = minw; if (pw1 > maxw) pw1 = maxw;
    ui_extent(dc, n2, (int)strlen(n2), &sz);
    pw2 = sz.cx + iw2 + tag + h * 2; if (pw2 < minw) pw2 = minw; if (pw2 > maxw) pw2 = maxw;
    /* the plates, then the 1P / 2P tags on them */
    plate(px, w, h, h / 3, h / 3 + pw1, top, bot, 1, 0xC8202E, 0x5A1E96);
    plate(px, w, h, w - h / 3 - pw2, w - h / 3, top, bot, -1, 0x2A5AE6, 0x5A1E96);
    plate(px, w, h, h / 3 + h / 4, h / 3 + h / 4 + tag, top + h / 8, bot - h / 8, 1, 0xE8303A, 0xB01020);
    plate(px, w, h, w - h / 3 - h / 4 - tag, w - h / 3 - h / 4, top + h / 8, bot - h / 8, -1, 0x3C78FF, 0x1E46C8);
    GdiFlush();
    SetRect(&r, h / 3 + h / 4, 0, h / 3 + h / 4 + tag, h);
    ui_comic_text(dc, f.key, RGB(255, 255, 255), &r, "1P", DT_CENTER, ol);
    SetRect(&r, w - h / 3 - h / 4 - tag, 0, w - h / 3 - h / 4, h);
    ui_comic_text(dc, f.key, RGB(255, 255, 255), &r, "2P", DT_CENTER, ol);
    SetRect(&r, h / 3 + h / 4 + tag + h / 3, 0, h / 3 + pw1 - h / 2 - iw1, h);
    {   /* the names: the game's white letters, a dark edge (cut short if too long) */
        char a[40], b[40];
        snprintf(a, sizeof a, "%s", n1);
        snprintf(b, sizeof b, "%s", n2);
        SelectObject(dc, f.art);
        name_fit(dc, a, sizeof a, r.right - r.left);
        ui_extent(dc, a, (int)strlen(a), &sz);
        ui_comic_text(dc, f.art, RGB(255, 255, 255), &r, a, DT_LEFT, ol);
        if (tr1) ui_trouble_icons(dc, r.left + sz.cx + h / 3, h / 2, ih, tr1, 1);
        SetRect(&r, w - h / 3 - pw2 + h / 2 + iw2, 0, w - h / 3 - h / 4 - tag - h / 3, h);
        SelectObject(dc, f.art);
        name_fit(dc, b, sizeof b, r.right - r.left);
        ui_extent(dc, b, (int)strlen(b), &sz);
        ui_comic_text(dc, f.art, RGB(255, 255, 255), &r, b, DT_RIGHT, ol);
        if (tr2) ui_trouble_icons(dc, r.right - sz.cx - iw2, h / 2, ih, tr2, 1);
    }
    snprintf(t, sizeof t, "VS");   /* the game's VERSUS: gold, a red shadow */
    SetRect(&r, w / 2 - h * 2, 0, w / 2 + h * 2, h);
    ui_comic_text(dc, f.art, RGB(255, 214, 0), &r, t, DT_CENTER, ol);
    ui_fonts_free(&f);
    GdiFlush();
    for (i = 0; i < w * h; i++) {   /* opaque where drawn, see-through elsewhere */
        uint32_t c = px[i] & 0xFFFFFF;
        px[i] = c == KEY ? 0 : 0xFF000000u | c;
    }
    {
        POINT pt = { x, y }, src = { 0, 0 };
        SIZE wsz = { w, h };
        BLENDFUNCTION bf = { AC_SRC_OVER, 0, 255, AC_SRC_ALPHA };
        UpdateLayeredWindow(s_ban, sdc, &pt, &wsz, dc, &src, 0, &bf, ULW_ALPHA);
    }
    SelectObject(dc, ob);
    DeleteObject(bm);
    DeleteDC(dc);
    ReleaseDC(NULL, sdc);
}

/* SOLO PLAY: the game in the window is this player's own, between matches, and what the room is waiting for. Across the
 * top, twice as high as the names' bar, so nobody takes it for a match being watched. */
#ifdef __ANDROID__
extern int port_touch_shown(void), mvc2_panel_hidden(void);
#endif
static int solo_text(char *out, size_t n)              /* under s_view_cs; 0: no banner (a match, or not in the room) */
{
    const RoomPerson *me = NULL;
    int i, pos = mvc2_room_line_pos();
    if (!s_view.connected || s_view.refused[0] || s_game_match || s_view.match_id) return 0;
    for (i = 0; i < s_view.npeople; i++) if (s_view.people[i].num == s_view.you) me = &s_view.people[i];
    if (s_view.paused) snprintf(out, n, "The line is paused by the host");
    else if (s_view.people_total <= 1) snprintf(out, n, "Waiting for another player to join the room");
    else if (me && strchr(me->flags, 'W')) snprintf(out, n, s_view.nline ? "Waiting for the fight to begin" : "You won: waiting for a challenger");
    else if (pos && s_view.nline < 2) snprintf(out, n, "You're in line: waiting for another player");
    else if (pos) snprintf(out, n, "You're in line: waiting for the fight to begin");
#ifdef __ANDROID__
    else if (port_touch_shown()) snprintf(out, n, mvc2_panel_hidden() ? "Tap ROOM, then \"Ready\", to get in line for a fight" : "Tap \"Ready\" to get in line for a fight");
#endif
    else snprintf(out, n, mvc2_prompt_style() == PR_KEYS ? "Click \"Ready\" on the right to get in line for a fight" : "Hold {BACK} and press {Y} to get in line for a fight");
    return 1;
}
static void solo_draw(int x, int y, int w, int h, const char *msg)
{
    HDC sdc = GetDC(NULL), dc = CreateCompatibleDC(sdc);
    BITMAPINFO bi;
    void *bits = NULL;
    uint32_t *px;
    HBITMAP bm;
    HGDIOBJ ob;
    UiFonts f;
    RECT r;
    int i, ol = h / 28 > 1 ? h / 28 : 1, edge = h / 24 > 2 ? h / 24 : 2;
    memset(&bi, 0, sizeof bi);
    bi.bmiHeader.biSize = sizeof bi.bmiHeader;
    bi.bmiHeader.biWidth = w;
    bi.bmiHeader.biHeight = -h;
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    bm = CreateDIBSection(dc, &bi, DIB_RGB_COLORS, &bits, NULL, 0);
    if (!bm || !bits) { if (bm) DeleteObject(bm); DeleteDC(dc); ReleaseDC(NULL, sdc); return; }
    ob = SelectObject(dc, bm);
    px = (uint32_t *)bits;
    for (i = 0; i < w * h; i++) {                        /* red to purple, as the 1P plate; a gold line under it */
        int cx = i % w, cy = i / w, m = cx * 255 / w, a = 0xC8 + (0x5A - 0xC8) * m / 255, g = 0x20 + (0x1E - 0x20) * m / 255, b = 0x2E + (0x96 - 0x2E) * m / 255;
        if (((cx + cy) / (h / 3 > 1 ? h / 3 : 1)) % 3 == 0) { a = a * 6 / 5 > 255 ? 255 : a * 6 / 5; g = g * 6 / 5; b = b * 6 / 5 > 255 ? 255 : b * 6 / 5; }
        px[i] = cy >= h - edge ? 0xFFD600u : (uint32_t)(a << 16 | g << 8 | b);
    }
    ui_fonts_make(&f, (float)h / 62.0f);
    GdiFlush();
    SetRect(&r, 0, 0, w, h * 52 / 100);
    ui_comic_text(dc, f.art, RGB(255, 214, 0), &r, "SOLO PLAY", DT_CENTER, ol);
    SetRect(&r, 0, h * 50 / 100, w, h - edge - h / 24);
    ui_prompt_text(dc, &f, f.head, RGB(255, 255, 255), &r, msg, DT_CENTER | DT_VCENTER, mvc2_prompt_style());
    ui_fonts_free(&f);
    GdiFlush();
    for (i = 0; i < w * h; i++) px[i] |= 0xFF000000u;
    {
        POINT pt = { x, y }, src = { 0, 0 };
        SIZE wsz = { w, h };
        BLENDFUNCTION bf = { AC_SRC_OVER, 0, 255, AC_SRC_ALPHA };
        UpdateLayeredWindow(s_ban, sdc, &pt, &wsz, dc, &src, 0, &bf, ULW_ALPHA);
    }
    SelectObject(dc, ob);
    DeleteObject(bm);
    DeleteDC(dc);
    ReleaseDC(NULL, sdc);
}

static void banner_tick(void)
{
    static DWORD t;
    char solo[100] = "";
    char n1[40] = "", n2[40] = "", key[200];
    uint32_t match = 0;
    int show = 0, x, y, w, h, tr1 = 0, tr2 = 0;
    RECT gr;
    if (GetTickCount() - t < 100) return;
    t = GetTickCount();
    if (s_game_wnd && IsWindowVisible(s_frame) && !IsIconic(s_frame) && !(s_cover && GetTickCount() - s_cover_from < 0x80000000u)) {
        EnterCriticalSection(&s_view_cs);
        if (s_view.match_id && s_view.match_id == s_game_match && s_view.last_match != s_view.match_id && s_view.match_p[0] && s_view.match_p[1]) {
            snprintf(n1, sizeof n1, "%s", mvc2_room_name_of(s_view.match_p[0]));
            snprintf(n2, sizeof n2, "%s", mvc2_room_name_of(s_view.match_p[1]));
            match = s_view.match_id;
            for (x = 0; x < s_view.npeople; x++) {
                if (s_view.people[x].num == s_view.match_p[0]) tr1 = mvc2_room_trouble(&s_view.people[x]);
                if (s_view.people[x].num == s_view.match_p[1]) tr2 = mvc2_room_trouble(&s_view.people[x]);
            }
            show = 1;
        } else if (solo_text(solo, sizeof solo)) show = 1;
        LeaveCriticalSection(&s_view_cs);
    }
    if (show && !GetWindowRect(s_game_wnd, &gr)) show = 0;
    {
        static int was = -1;
        if (show != was) {
            logf_("banner %s (game %u, match %u, last %u, covered %d)", show ? "on" : "off", s_game_match, s_view.match_id, s_view.last_match,
                  s_cover && GetTickCount() - s_cover_from < 0x80000000u);
            was = show;
        }
    }
    if (!show) {
        if (s_ban && IsWindowVisible(s_ban)) ShowWindow(s_ban, SW_HIDE);
        s_ban_key[0] = 0;
        return;
    }
    x = gr.left; y = gr.top; w = gr.right - gr.left;
    h = (gr.bottom - gr.top) * (solo[0] ? 100 : 48) / 1000;
    if (h < (solo[0] ? 44 : 22)) h = solo[0] ? 44 : 22;
    if (w < 200) return;
    if (!s_ban) {
        WNDCLASSW wc;
        memset(&wc, 0, sizeof wc);
        wc.lpfnWndProc = ban_proc;
        wc.hInstance = GetModuleHandleW(NULL);
        wc.lpszClassName = L"Mvc2RoomBanner";
        RegisterClassW(&wc);
        s_ban = CreateWindowExW(WS_EX_LAYERED | WS_EX_TRANSPARENT | WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW, L"Mvc2RoomBanner", L"",
                                WS_POPUP, x, y, w, h, s_frame, NULL, wc.hInstance, NULL);
        if (!s_ban) return;
    }
    if (solo[0]) snprintf(key, sizeof key, "solo|%s|%d|%d|%d|%d|%d", solo, x, y, w, h, mvc2_prompt_style());
    else snprintf(key, sizeof key, "%s|%s|%u|%d|%d|%d|%d|%d|%d", n1, n2, match, x, y, w, h, tr1, tr2);
    if (strcmp(key, s_ban_key)) {
        snprintf(s_ban_key, sizeof s_ban_key, "%s", key);
        if (solo[0]) solo_draw(x, y, w, h, solo);
        else banner_draw(x, y, w, h, n1, n2, tr1, tr2);
    }
    if (!IsWindowVisible(s_ban)) ShowWindow(s_ban, SW_SHOWNOACTIVATE);
}

/* Crashes and freezes, for the server's log ('B'): the lines a game left in problem.txt (mvc2_diag.c), now or before
 * this room. ended: the game's exit code when it went by itself without one. */
static void problem_send(DWORD ended)
{
    extern const char *mvc2_data_dir(void);
    char path[MAX_PATH], b[2600], *q, *e;
    size_t n = 0;
    FILE *f;
    if (!s_connected || s_view.you <= 0) return;
    snprintf(path, sizeof path, "%s\\problem.txt", mvc2_data_dir());
    if ((f = fopen(path, "rb")) != NULL) { n = fread(b, 1, sizeof b - 1, f); fclose(f); DeleteFileA(path); }
    b[n] = 0;
    if (!n && ended) snprintf(b, sizeof b, "the game ended by itself, code 0x%08lX\n", ended);
    for (q = b; *q; q = e) {
        e = q + strcspn(q, "\r\n");
        if (*e) *e++ = 0;
        if (*q) { send_text('B', q); logf_("told the server: %s", q); }
    }
}

static void lobby_tick(void)
{
    extern int mvc2_panel_pad(uint32_t b, int playing);
    extern int mvc2_panel_typing(void);
    char idle[700];
    int t;
    static DWORD looked;
    lobby_drain();
    if (GetTickCount() - looked > 2000) { looked = GetTickCount(); problem_send(0); bot_to_server(); }
    if (s_ready && s_cover && !deciding(&s_view)) s_cover = 0;    /* the game comes up, but not over the winner's choice */
    {   /* The winner's screen gives way to the board, with its stats, as soon as it has done its work: the winner has
         * answered, or their time is up; the others go with them, once they have seen it WIN_LEAST. */
        static int was;
        int now = s_win.have && s_cover && deciding(&s_view);
        int open = s_view.choosing && !s_view.match_id && (int32_t)(s_view.choose_t - GetTickCount()) > 0;
        if (s_win.have && !s_win_pending && ((was && !now) || (!open && GetTickCount() - s_win.t > WIN_LEAST)))
            s_win.have = 0;
        was = now;
    }
    banner_tick();
    if (s_game_in) {   /* the game: silent while covered */
        int cov = s_cover && GetTickCount() - s_cover_from < 0x80000000u;
        if (cov != s_mute_sent) { uint8_t b = (uint8_t)cov; lobby_to_game('u', &b, 1); s_mute_sent = cov; }
    }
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
        else { logf_("the game ended (code 0x%08lX): starting it again", code); problem_send(code); idle_extra(idle, sizeof idle); start_game(idle); }
    }
    if (s_game && s_fallback[0] && !s_next_set && GetTickCount() - s_fallback_t > 25000) {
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
    if (s_frame && board_up() && GetTickCount() - s_board_drawn_t >= 40) {   /* the loading screen moves */
        extern void mvc2_panel_game_rect(RECT *c);
        RECT c;
        GetClientRect(s_frame, &c);
        mvc2_panel_game_rect(&c);
        s_board_drawn_t = GetTickCount();
        InvalidateRect(s_frame, &c, FALSE);
    }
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

/* ---- the loading screen: the room's window between two games ----------------------------------------------------- */
/* While the next game starts (a few seconds; longer when it catches up with a match to watch), the room's window shows
 * the server's board in the look of the F1 menu: the match about to start with both players' records, the standings,
 * the latest results, and a moving bar. Drawn at 900x640 and scaled to fit the game's part of the window. */
#define BOARD_W 900
#define BOARD_H 640
static UiFonts s_bf, s_bf2;               /* the board's type, and twice its size (the winner's name) */
static float   s_bf_scale = -1.0f;

static int board_up(void)                 /* the room's window shows its own screen, not the game's */
{
    return !s_game_wnd || (s_cover && GetTickCount() - s_cover_from < 0x80000000u);
}
int mvc2_room_solo(void) { return !s_game_match && !board_up(); }   /* the player's own game is on screen, in no match */

static void board_char_list(const char *hex, char *out, size_t n)
{
    char tmp[16], *t, *e;
    size_t o = 0;
    out[0] = 0;
    snprintf(tmp, sizeof tmp, "%s", hex);
    for (t = tmp; *t && o + 1 < n; t = *e ? e + 1 : e) {
        long id = strtol(t, &e, 16);
        if (e == t) break;
        o += (size_t)snprintf(out + o, n - o, "%s%s", o ? " / " : "", mvc2_char_name((int)id));
    }
}

extern int mvc2_art_portrait(HDC dc, int id, const RECT *r, int dim);   /* mvc2_art.c */
extern int mvc2_art_ready(void);

/* The characters in hex ("2c,17,2a") as IDs; returns how many (up to 3). */
static int board_ids(const char *hex, int *ids)
{
    char tmp[16], *t, *e;
    int n = 0;
    snprintf(tmp, sizeof tmp, "%s", hex);
    for (t = tmp; *t && n < 3; t = *e ? e + 1 : e) {
        long id = strtol(t, &e, 16);
        if (e == t) break;
        ids[n++] = (int)id;
    }
    return n;
}

/* Portraits side by side in r (w each, gap between), framed; dim darkens them. Returns how many were drawn. */
static int board_lineup(HDC dc, const UiFonts *f, const char *hex, int x, int y, int w, int h, int gap, int dim, COLORREF edge)
{
    int ids[3], n = board_ids(hex, ids), i, drawn = 0;
    for (i = 0; i < n; i++) {
        RECT r, fr;
        SetRect(&r, x + i * (w + gap), y, x + i * (w + gap) + w, y + h);
        if (!mvc2_art_portrait(dc, ids[i], &r, dim)) continue;
        SetRect(&fr, r.left - 1, r.top - 1, r.right + 1, r.bottom + 1);
        {
            HPEN pen = CreatePen(PS_SOLID, ui_px(f, 2) ? ui_px(f, 2) : 1, edge);
            HGDIOBJ op = SelectObject(dc, pen), ob = SelectObject(dc, GetStockObject(NULL_BRUSH));
            Rectangle(dc, fr.left, fr.top, fr.right, fr.bottom);
            SelectObject(dc, op); SelectObject(dc, ob); DeleteObject(pen);
        }
        drawn++;
    }
    return drawn;
}

static void board_ago(long long secs, char *out, size_t n)
{
    if (secs < 60) snprintf(out, n, "just now");
    else if (secs < 3600) snprintf(out, n, "%lld min ago", secs / 60);
    else if (secs < 86400) snprintf(out, n, "%lld h ago", secs / 3600);
    else snprintf(out, n, "%lld d ago", secs / 86400);
}

static void board_text(HDC dc, HFONT f, COLORREF c, int l, int t, int r, int b, const char *s, UINT fmt)
{
    RECT rc;
    SetRect(&rc, l, t, r, b);
    ui_text(dc, f, c, &rc, s, fmt | DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS | DT_NOPREFIX);
}

static void board_fighter(HDC dc, const UiFonts *f, const BoardP *p, int x0, int x1, int y, int you)
{
    /* base units (the card is 146 high: the name, rank and rating, the record, a streak, the team; 125 in all) */
    char t[160];
    RECT r;
    int y0 = y;
#define FY(v_) (y0 + ui_px(f, (v_)))
    SetRect(&r, x0, FY(0), x1, FY(40));
    ui_comic_text(dc, f->art, you ? UI_YELLOW : UI_WHITE, &r, p->name[0] ? p->name : "?", DT_CENTER, ui_px(f, 2));
    y = 44;
    if (!p->w && !p->l) snprintf(t, sizeof t, "New challenger");
    else if (p->prov) snprintf(t, sizeof t, "Unranked  -  rating %d?", p->rating);
    else snprintf(t, sizeof t, "Rank #%d  -  rating %d", p->rank, p->rating);
    board_text(dc, f->head, UI_TEXT, x0, FY(y), x1, FY(y + 21), t, DT_CENTER);
    y += 22;
    if (p->w || p->l) {
        snprintf(t, sizeof t, "%d W  -  %d L  (%d%%)", p->w, p->l, (100 * p->w + (p->w + p->l) / 2) / (p->w + p->l));
        board_text(dc, f->body, UI_TEXT, x0, FY(y), x1, FY(y + 20), t, DT_CENTER);
        y += 21;
        if (p->streak > 1) {
            snprintf(t, sizeof t, "%d wins in a row", p->streak);
            board_text(dc, f->key, UI_RED_HOT, x0, FY(y), x1, FY(y + 19), t, DT_CENTER);
            y += 20;
        }
    }
    if (p->chars[0]) {
        board_char_list(p->chars, t, sizeof t);
        board_text(dc, f->fine, UI_DIM, x0, FY(y), x1, FY(y + 18), t, DT_CENTER);
    }
#undef FY
}

/* The winner's screen: rays turning behind the winner's name, the winner's three characters (the select screen's
 * portraits) beside the loser's (smaller, darker), and the winner's record after this match. */
/* How the fight was won, under the names: "K.O." and the winner's life left, or "TIME OVER" and both teams' life. */
static void win_how(HDC dc, const UiFonts *f, int x0, int y0, int x1, int w)
{
    RECT r;
    char t[80];
    if (s_win.ko < 0) return;                                  /* a server or game from before this */
    SetRect(&r, x0, y0, x1, y0 + ui_px(f, 40));
    ui_comic_text(dc, f->art, UI_RED_HOT, &r, s_win.ko ? "K.O." : "TIME OVER", DT_CENTER, ui_px(f, 2));
    if (s_win.life[0] < 0 || s_win.life[1] < 0) return;
    if (s_win.ko) snprintf(t, sizeof t, "with %d%% life left", s_win.life[w]);
    else snprintf(t, sizeof t, "life %d%% to %d%%", s_win.life[w], s_win.life[!w]);
    SetRect(&r, x0, y0 + ui_px(f, 40), x1, y0 + ui_px(f, 64));
    ui_text(dc, f->key, UI_WHITE, &r, t, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
}

/* The winner's choice, over the foot of their screen while the server waits for it: a box that flashes, the seconds left
 * large, a bar running out, and the two buttons, for the pad and the mouse. */
static RECT s_dec_leave, s_dec_stay;     /* the buttons (frame_proc); empty when the box is not up */
#define DECIDE_MS 10000
static void draw_decide(HDC dc, const UiFonts *f, int dx, int dy, DWORD left, int challenger)
{
    RECT b, r;
    char t[80];
    int hot = left < 4000, on = (left / (hot ? 250 : 500)) & 1, st = mvc2_prompt_style(), x1;
#define DX(v_) (dx + ui_px(f, (v_)))
#define DY(v_) (dy + ui_px(f, (v_)))
    SetRect(&b, DX(50), DY(513), DX(850), DY(638));
    ui_round(dc, &b, ui_px(f, 14), on ? RGB(120, 16, 24) : UI_BOX, on ? UI_YELLOW : UI_RED_HOT, ui_px(f, 5) ? ui_px(f, 5) : 2);
    SetRect(&r, DX(70), DY(515), DX(720), DY(566));
    ui_comic_text(dc, f->title, UI_YELLOW, &r, "STAY OR LEAVE?", DT_LEFT, ui_px(f, 3));
    SetRect(&r, DX(710), DY(515), DX(838), DY(566));
    snprintf(t, sizeof t, "%lu", (left + 999) / 1000);
    ui_comic_text(dc, f->title, hot ? UI_RED_HOT : UI_WHITE, &r, t, DT_CENTER, ui_px(f, 3));
    SetRect(&s_dec_leave, DX(70), DY(570), DX(440), DY(611));
    SetRect(&s_dec_stay, DX(460), DY(570), DX(830), DY(611));
    ui_button_glyph(dc, f, &s_dec_leave, "Leave the queue", "X", st, 0, 0, 0);
    ui_button_glyph(dc, f, &s_dec_stay, challenger ? "Play the next one" : "Stay on", "Y", st, 1, 0, 0);
    SetRect(&r, DX(70), DY(619), DX(830), DY(628));
    { HBRUSH q = CreateSolidBrush(UI_BOX_EDGE); FillRect(dc, &r, q); DeleteObject(q); }
    x1 = r.left + (int)((double)(r.right - r.left) * (left > DECIDE_MS ? 1.0 : (double)left / DECIDE_MS));
    r.right = x1;
    { HBRUSH q = CreateSolidBrush(hot ? UI_RED_HOT : UI_YELLOW); FillRect(dc, &r, q); DeleteObject(q); }
#undef DX
#undef DY
}

static void draw_winner(HDC dc, const UiFonts *f, const Board *b, const RoomView *v, int dx, int dy, DWORD now)
{
    int w = s_win.winner - 1, i, cx = dx + ui_px(f, 450), cy = dy + ui_px(f, 300), you, art = 0;
    const BoardP *p = NULL;
    const BoardR *rec = NULL;
    char t[240];
    RECT r;
    DWORD age = now - s_win.t - WIN_DELAY;
    int shot = s_last.px && s_last.match == s_win.match && s_last.w > 0 && s_last.h > 0;
    int decide = deciding(v);
#define WX(v_) (dx + ui_px(f, (v_)))
#define WY(v_) (dy + ui_px(f, (v_)))
    if (w < 0 || w > 1) w = 0;
    you = v->you_name[0] && !strcmp(s_win.name[w], v->you_name);
    for (i = 0; i < b->ntop; i++) if (!strcmp(b->top[i].name, s_win.name[w])) { p = &b->top[i]; break; }
    if (b->nrec && !strcmp(b->rec[0].name[0], s_win.name[0]) && !strcmp(b->rec[0].name[1], s_win.name[1])) rec = &b->rec[0];
    {   /* the rays */
        HBRUSH br = CreateSolidBrush(RGB(26, 40, 128));
        HPEN pen = CreatePen(PS_NULL, 0, 0);
        HGDIOBJ ob = SelectObject(dc, br), op = SelectObject(dc, pen);
        double a0 = (double)(now % 24000) / 24000.0 * 6.2831853, R = ui_px(f, 900);
        for (i = 0; i < 16; i++) {
            POINT pt[3];
            double a = a0 + i * 6.2831853 / 16;
            pt[0].x = cx; pt[0].y = cy;
            pt[1].x = cx + (int)(R * cos(a)); pt[1].y = cy + (int)(R * sin(a));
            pt[2].x = cx + (int)(R * cos(a + 0.18)); pt[2].y = cy + (int)(R * sin(a + 0.18));
            Polygon(dc, pt, 3);
        }
        SelectObject(dc, ob); SelectObject(dc, op);
        DeleteObject(br); DeleteObject(pen);
    }
    SetRect(&r, WX(0), WY(22), WX(900), WY(54));
    snprintf(t, sizeof t, "MATCH %u  -  %s", s_win.match, you ? "YOU WIN!" : "WINNER");
    ui_heading(dc, f->head, UI_YELLOW, &r, t, DT_CENTER | DT_VCENTER | DT_SINGLELINE, ui_px(f, 2));
    {   /* the name: comes in large and settles */
        int grow = age < 300 ? (int)(300 - age) / 3 : 0;
        SetRect(&r, WX(-grow), WY(52), WX(900 + grow), WY(162));
        ui_comic_text(dc, s_bf2.title, UI_YELLOW, &r, s_win.name[w], DT_CENTER, ui_px(f, 5));
    }
    if (rec) {   /* the lineups: the winner's slide in from the left, the loser's from the right */
        const char *wc = rec->chars[rec->winner == 2 ? 1 : 0], *lc = rec->chars[rec->winner == 2 ? 0 : 1];
        int slide = age < 400 ? (int)(400 - age) / 2 : 0;
        if (shot) {   /* the frame in the middle (300-600): the teams 24 from it, the winner's left, the loser's right */
            art = board_lineup(dc, f, wc, WX(32 - slide), WY(176), ui_px(f, 76), ui_px(f, 226), ui_px(f, 8), 0, UI_YELLOW);
            board_lineup(dc, f, lc, WX(624 + slide), WY(200), ui_px(f, 60), ui_px(f, 180), ui_px(f, 8), 150, UI_BOX_EDGE);
        } else {
            art = board_lineup(dc, f, wc, WX(62 - slide), WY(176), ui_px(f, 80), ui_px(f, 256), ui_px(f, 10), 0, UI_YELLOW);
            board_lineup(dc, f, lc, WX(600 + slide), WY(214), ui_px(f, 60), ui_px(f, 190), ui_px(f, 8), 150, UI_BOX_EDGE);
        }
        if (art && shot) {   /* under them: "BEATS <name>", then how */
            SetRect(&r, WX(0), WY(424), WX(900), WY(462));
            snprintf(t, sizeof t, "BEATS  %s", s_win.name[!w]);
            ui_comic_text(dc, f->art, UI_WHITE, &r, t, DT_CENTER, ui_px(f, 2));
            SetRect(&r, WX(0), WY(462), WX(900), WY(486));
            if (s_win.forfeit) ui_text(dc, f->fine, UI_DIM, &r, "(the other player left)", DT_CENTER | DT_VCENTER | DT_SINGLELINE);
            else if (s_win.ko >= 0) {
                if (s_win.life[0] < 0 || s_win.life[1] < 0) snprintf(t, sizeof t, "%s", s_win.ko ? "K.O." : "TIME OVER");
                else if (s_win.ko) snprintf(t, sizeof t, "K.O.   -   with %d%% life left", s_win.life[w]);
                else snprintf(t, sizeof t, "TIME OVER   -   life %d%% to %d%%", s_win.life[w], s_win.life[!w]);
                ui_text(dc, f->head, UI_RED_HOT, &r, t, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
            }
        } else if (art) {
            SetRect(&r, WX(340), WY(250), WX(594), WY(310));
            ui_comic_text(dc, f->title, UI_WHITE, &r, "BEATS", DT_CENTER, ui_px(f, 3));
            SetRect(&r, WX(340), WY(312), WX(594), WY(350));
            ui_comic_text(dc, f->art, UI_TEXT, &r, s_win.name[!w], DT_CENTER, ui_px(f, 2));
            if (s_win.forfeit) {
                SetRect(&r, WX(340), WY(352), WX(594), WY(372));
                ui_text(dc, f->fine, UI_DIM, &r, "(the other player left)", DT_CENTER | DT_VCENTER | DT_SINGLELINE);
            } else win_how(dc, f, WX(340), WY(366), WX(594), w);
        }
    }
    if (!art) {   /* no portraits (no game files, or no teams): the words */
        SetRect(&r, WX(0), WY(200), WX(900), WY(240));
        snprintf(t, sizeof t, s_win.forfeit ? "beats %s  (the other player left)" : "beats %s", s_win.name[!w]);
        ui_text(dc, f->head, UI_TEXT, &r, t, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
        if (!s_win.forfeit) win_how(dc, f, WX(300), WY(250), WX(600), w);
    }
    if (shot) {   /* the frame the fight was decided on, as the game showed it: the proof */
        int fx0 = WX(300), fy0 = WY(178), fw = ui_px(f, 300), fh = fw * s_last.h / s_last.w, bw = ui_px(f, 2) ? ui_px(f, 2) : 1;
        BITMAPINFO bi;
        RECT fr;
        memset(&bi, 0, sizeof bi);
        bi.bmiHeader.biSize = sizeof bi.bmiHeader; bi.bmiHeader.biWidth = s_last.w; bi.bmiHeader.biHeight = -s_last.h;
        bi.bmiHeader.biPlanes = 1; bi.bmiHeader.biBitCount = 32; bi.bmiHeader.biCompression = BI_RGB;
        SetRect(&fr, fx0 - bw * 2, fy0 - bw * 2, fx0 + fw + bw * 2, fy0 + fh + bw * 2);
        ui_round(dc, &fr, ui_px(f, 4), UI_BOX, UI_YELLOW, bw);
        SetStretchBltMode(dc, HALFTONE);
        SetBrushOrgEx(dc, 0, 0, NULL);
        EnterCriticalSection(&s_view_cs);
        if (s_last.px) StretchDIBits(dc, fx0, fy0, fw, fh, 0, 0, s_last.w, s_last.h, s_last.px, &bi, DIB_RGB_COLORS, SRCCOPY);
        LeaveCriticalSection(&s_view_cs);
        SetRect(&r, fx0, fy0 + fh + bw * 2, fx0 + fw, fy0 + fh + bw * 2 + ui_px(f, 18));
        ui_text(dc, f->fine, UI_DIM, &r, "HOW THE FIGHT ENDED", DT_CENTER | DT_VCENTER | DT_SINGLELINE);
    }
    if (rec) {   /* the winner's team by name, and the fight's length (with the frame shown: the loser's team too) */
        char cl[120];
        board_char_list(rec->chars[rec->winner == 2 ? 1 : 0], cl, sizeof cl);
        if (rec->length > 0) snprintf(t, sizeof t, "%s   -   %d:%02d", cl, rec->length / 60, rec->length % 60);
        else snprintf(t, sizeof t, "%s", cl);
        if (shot) SetRect(&r, WX(0), WY(486), WX(900), WY(508)); else SetRect(&r, WX(0), WY(440), WX(900), WY(466));
        ui_text(dc, shot ? f->key : f->head, UI_WHITE, &r, t, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX | DT_END_ELLIPSIS);
    }
    if (p && !decide) {   /* the record: four tiles, one after another */
        char val[4][32];
        const char *lab[4] = { "RANK", "RATING", "RECORD", "WIN STREAK" };
        int x, tw = 170, gap = 14;
        if (p->prov) snprintf(val[0], 32, "Unranked"); else snprintf(val[0], 32, "#%d", p->rank);
        snprintf(val[1], 32, p->prov ? "%d?" : "%d", p->rating);
        snprintf(val[2], 32, "%d - %d", p->w, p->l);
        snprintf(val[3], 32, "%d", p->streak);
        x = 450 - (4 * tw + 3 * gap) / 2;
        for (i = 0; i < 4; i++, x += tw + gap) {
            RECT tr;
            if (age < 600u + (DWORD)i * 250u) break;
            if (shot) SetRect(&tr, WX(x), WY(512), WX(x + tw), WY(572)); else SetRect(&tr, WX(x), WY(478), WX(x + tw), WY(552));
            ui_round(dc, &tr, ui_px(f, 10), UI_BOX, i == 0 ? UI_YELLOW : UI_BOX_EDGE, ui_px(f, 2) ? ui_px(f, 2) : 1);
            SetRect(&r, tr.left, tr.top + ui_px(f, shot ? 2 : 6), tr.right, tr.top + ui_px(f, shot ? 40 : 46));
            ui_comic_text(dc, f->art, i == 3 && p->streak > 1 ? UI_RED_HOT : UI_WHITE, &r, val[i], DT_CENTER, ui_px(f, 2));
            SetRect(&r, tr.left, tr.bottom - ui_px(f, shot ? 20 : 24), tr.right, tr.bottom - ui_px(f, shot ? 3 : 6));
            ui_text(dc, f->fine, UI_DIM, &r, lab[i], DT_CENTER | DT_VCENTER | DT_SINGLELINE);
        }
    }
    if (b->ntop && !decide) {   /* the top three, in a line */
        int o = 0;
        o += snprintf(t + o, sizeof t - (size_t)o, "TOP OF THE ROOM:  ");
        for (i = 0; i < b->ntop && i < 3 && o < (int)sizeof t - 60; i++)
            o += snprintf(t + o, sizeof t - (size_t)o, "%s%d. %s  %d", i ? "     " : "", b->top[i].rank, b->top[i].name, b->top[i].rating);
        if (shot) SetRect(&r, WX(0), WY(576), WX(900), WY(598)); else SetRect(&r, WX(0), WY(566), WX(900), WY(592));
        ui_text(dc, f->key, UI_TEXT, &r, t, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX | DT_END_ELLIPSIS);
    }
    SetRect(&r, WX(0), WY(602), WX(900), WY(630));
    if (decide) draw_decide(dc, f, dx, dy, v->choose_t - now, v->nline > 0);
    else {   /* what comes next, and what this player can do about it */
        const RoomPerson *champ = NULL;
        int keys = mvc2_prompt_style() == PR_KEYS, in_line = 0, secs = 0;
        for (i = 0; i < v->npeople; i++) if (strchr(v->people[i].flags, 'W')) champ = &v->people[i];
        for (i = 0; i < v->nline; i++) if (v->line[i] == v->you) in_line = 1;
        if (v->choosing && (int32_t)(v->choose_t - now) > 0) secs = (int)((v->choose_t - now + 999) / 1000);
        if (v->match_id) snprintf(t, sizeof t, "The next match is loading");
        else if (champ && champ->num == v->you) {
            int o = snprintf(t, sizeof t, keys ? "Leave the queue with the button on the right" : "{X} leave the queue");
            if (v->nline && secs) snprintf(t + o, sizeof t - (size_t)o, keys ? "   -   next match in %d s" : "      {Y} play on      next match in %d s", secs);
            else if (!v->nline) snprintf(t + o, sizeof t - (size_t)o, keys ? "   -   waiting for a challenger" : "      waiting for a challenger");
        } else if (!in_line) snprintf(t, sizeof t, keys ? "Get in line with the button on the right" : "{Y} get in line");
        else if (champ && secs) snprintf(t, sizeof t, "%s may leave the queue: next match in %d s", champ->name, secs);
        else snprintf(t, sizeof t, "Next match coming up");
        ui_prompt_text(dc, f, f->key, UI_WHITE, &r, t, DT_CENTER | DT_VCENTER, mvc2_prompt_style());
    }
#undef WX
#undef WY
}

/* One stat panel in the board's right column (x0..x1, from y 310 down to 592, base units). */
static void draw_panel(HDC dc, const UiFonts *f, const Board *b, int pi, int dx, int dy, int x0, int x1, const char *you)
{
    const BoardPanel *p = &b->pan[pi];
    RECT r;
    char t[160];
    int i, px = ui_px(f, 1) ? ui_px(f, 1) : 1;
#define PX(v_) (dx + ui_px(f, (v_)))
#define PY(v_) (dy + ui_px(f, (v_)))
    SetRect(&r, PX(x0), PY(310), PX(x1), PY(338));
    ui_section(dc, f, &r, p->title);
    if (p->kind == 'a') {   /* up to five portraits, ranked */
        int n = p->nrow > 5 ? 5 : p->nrow, pw = 70, pg = (x1 - x0 - 5 * pw) / 4, start = x0 + (5 - n) * (pw + pg) / 2;
        for (i = 0; i < n; i++) {
            RECT pr;
            int px0 = start + i * (pw + pg), id = (int)strtol(p->row[i][0], NULL, 16);
            SetRect(&pr, PX(px0), PY(346), PX(px0 + pw), PY(346 + 186));
            if (mvc2_art_portrait(dc, id, &pr, 0)) {
                HPEN pen = CreatePen(PS_SOLID, px, i == 0 ? UI_YELLOW : UI_BOX_EDGE);
                HGDIOBJ op = SelectObject(dc, pen), ob = SelectObject(dc, GetStockObject(NULL_BRUSH));
                Rectangle(dc, pr.left - 1, pr.top - 1, pr.right + 1, pr.bottom + 1);
                SelectObject(dc, op); SelectObject(dc, ob); DeleteObject(pen);
            }
            snprintf(t, sizeof t, "%d", i + 1);
            SetRect(&pr, PX(px0 + 2), PY(346), PX(px0 + 26), PY(372));
            ui_comic_text(dc, f->art, UI_YELLOW, &pr, t, DT_LEFT, ui_px(f, 2));
            board_text(dc, f->key, UI_WHITE, PX(px0 - 8), PY(536), PX(px0 + pw + 8), PY(554), p->row[i][1][0] ? p->row[i][1] : mvc2_char_name(id), DT_CENTER);
            board_text(dc, f->fine, UI_TEXT, PX(px0 - 8), PY(554), PX(px0 + pw + 8), PY(570), p->row[i][2], DT_CENTER);
            board_text(dc, f->fine, UI_DIM, PX(px0 - 8), PY(570), PX(px0 + pw + 8), PY(586), p->row[i][3], DT_CENTER);
        }
    } else if (p->kind == 't') {   /* up to three lineups */
        for (i = 0; i < p->nrow && i < 3; i++) {
            int y = 346 + i * 82;
            char names[120];
            snprintf(t, sizeof t, "%d", i + 1);
            SetRect(&r, PX(x0), PY(y), PX(x0 + 26), PY(y + 76));
            ui_comic_text(dc, f->art, i == 0 ? UI_YELLOW : UI_WHITE, &r, t, DT_LEFT, ui_px(f, 2));
            board_lineup(dc, f, p->row[i][0], PX(x0 + 30), PY(y), ui_px(f, 40), ui_px(f, 76), ui_px(f, 4), 0, i == 0 ? UI_YELLOW : UI_BOX_EDGE);
            board_char_list(p->row[i][0], names, sizeof names);
            board_text(dc, f->head, UI_WHITE, PX(x0 + 172), PY(y + 8), PX(x1), PY(y + 30), names, DT_LEFT);
            board_text(dc, f->body, UI_TEXT, PX(x0 + 172), PY(y + 32), PX(x1), PY(y + 52), p->row[i][1], DT_LEFT);
            board_text(dc, f->body, UI_DIM, PX(x0 + 172), PY(y + 52), PX(x1), PY(y + 72), p->row[i][2], DT_LEFT);
        }
    } else if (p->kind == 'm') {   /* one player and their three */
        int you_ = you && !strcmp(p->sub, you);
        SetRect(&r, PX(x0), PY(342), PX(x1), PY(380));
        ui_comic_text(dc, f->art, you_ ? UI_YELLOW : UI_WHITE, &r, p->sub, DT_CENTER, ui_px(f, 2));
        board_text(dc, f->key, UI_TEXT, PX(x0), PY(380), PX(x1), PY(398), p->sub2, DT_CENTER);
        for (i = 0; i < p->nrow && i < 3; i++) {
            int pw = 96, pg = 26, sx = x0 + (x1 - x0 - (3 * pw + 2 * pg)) / 2 + i * (pw + pg), id = (int)strtol(p->row[i][0], NULL, 16);
            RECT pr;
            SetRect(&pr, PX(sx), PY(404), PX(sx + pw), PY(404 + 132));
            if (mvc2_art_portrait(dc, id, &pr, 0)) {
                HPEN pen = CreatePen(PS_SOLID, px, i == 0 ? UI_YELLOW : UI_BOX_EDGE);
                HGDIOBJ op = SelectObject(dc, pen), ob = SelectObject(dc, GetStockObject(NULL_BRUSH));
                Rectangle(dc, pr.left - 1, pr.top - 1, pr.right + 1, pr.bottom + 1);
                SelectObject(dc, op); SelectObject(dc, ob); DeleteObject(pen);
            }
            board_text(dc, f->key, UI_WHITE, PX(sx - 10), PY(540), PX(sx + pw + 10), PY(558), mvc2_char_name(id), DT_CENTER);
            board_text(dc, f->fine, UI_TEXT, PX(sx - 10), PY(558), PX(sx + pw + 10), PY(574), p->row[i][1], DT_CENTER);
            board_text(dc, f->fine, UI_DIM, PX(sx - 10), PY(574), PX(sx + pw + 10), PY(590), p->row[i][2], DT_CENTER);
        }
    } else {   /* a table: the first column wide, three narrow ones */
        int cx[5] = { x0 + 8, x0 + 176, x0 + 240, x0 + 310, x1 - 4 }, y = 344, c, ncol = 4;
        if (!p->hdr[2][0] && !p->hdr[3][0]) { ncol = 2; cx[1] = x0 + 176; cx[2] = x1 - 4; }   /* a label and a wide value */
        if (p->hdr[0][0])
            for (c = 0; c < ncol; c++)
                board_text(dc, f->fine, UI_DIM, PX(cx[c]), PY(y), PX(cx[c + 1] - 6), PY(y + 18), p->hdr[c], c ? DT_RIGHT : DT_LEFT);
        y += 22;
        for (i = 0; i < p->nrow && i < 8; i++, y += 27) {
            int mine = you && you[0] && strstr(p->row[i][0], you) != NULL;
            if (i % 2 == 0 || mine) {
                SetRect(&r, PX(x0), PY(y), PX(x1), PY(y + 25));
                ui_round(dc, &r, ui_px(f, 5), mine ? UI_BOX_HOT : RGB(10, 14, 40), mine ? UI_YELLOW : RGB(10, 14, 40), mine ? px : 0);
            }
            for (c = 0; c < ncol; c++) {
                const char *cell = p->row[i][c];
                char nm[120];
                if (cell[0] == '#') { board_char_list(cell + 1, nm, sizeof nm); cell = nm; }
                board_text(dc, c == 0 ? (i == 0 ? f->head : f->body) : f->body, c == 0 ? (mine ? UI_YELLOW : UI_WHITE) : UI_TEXT,
                           PX(cx[c]), PY(y), PX(cx[c + 1] - 6), PY(y + 25), cell, c ? DT_RIGHT : DT_LEFT);
            }
        }
    }
#undef PX
#undef PY
}

/* The right column's panel: the latest results (-1) or one of the server's, a different one at random every 10 s. */
#define PANEL_MS 10000
static int board_panel_pick(const Board *b, DWORD now)
{
    /* the featured panel (the room's wins and losses) every other time; between, a shuffled deck of the rest (and
     * the results, -1): each shows once before any comes again; a panel with nothing in it, or portraits without the
     * game's files, is passed over */
    static int deck[24], nd, pos, cur = -2;
    static DWORD t;
    int n = b->npan + 1, i, tries, feat = -2;
    if (cur != -2 && cur < b->npan && t && now - t < PANEL_MS) return cur;
    t = now;
    for (i = 0; i < b->npan; i++) if (b->pan[i].featured && b->pan[i].nrow) { feat = i; break; }
    if (feat >= 0 && cur != feat) return cur = feat;
    for (tries = 0; tries < 2 * n + 2; tries++) {
        int pick;
        if (pos >= nd || nd != n) {
            int last = nd ? deck[nd - 1] : -2;
            static int seeded;
            if (!seeded) { srand((unsigned)GetTickCount()); seeded = 1; }
            for (i = 0; i < n; i++) deck[i] = i - 1;
            for (i = n - 1; i > 0; i--) { int j = rand() % (i + 1), x = deck[i]; deck[i] = deck[j]; deck[j] = x; }
            if (n > 1 && deck[0] == last) { int x = deck[0]; deck[0] = deck[n - 1]; deck[n - 1] = x; }
            nd = n; pos = 0;
        }
        pick = deck[pos++];
        if ((pick == cur && n > 1) || pick == feat) continue;
        if (pick >= 0 && (b->pan[pick].nrow == 0 || (b->pan[pick].kind != 'T' && !mvc2_art_ready()))) continue;
        return cur = pick;
    }
    return cur = -1;
}

static void draw_board(HDC dc, const RECT *area)
{
    Board b;
    RoomView *v = (RoomView *)malloc(sizeof(RoomView));
    UiFonts *f = &s_bf;
    RECT band, r;
    float sc;
    int dw, dh, dx, dy, px, i, x0, x1, y, mid, you_play = 0;
    char t[200], caption[120];
    DWORD now = GetTickCount();
    if (!v) return;
    EnterCriticalSection(&s_view_cs);
    b = s_board;
    *v = s_view;
    LeaveCriticalSection(&s_view_cs);

    sc = (float)(area->right - area->left) / BOARD_W;
    if ((float)(area->bottom - area->top) / BOARD_H < sc) sc = (float)(area->bottom - area->top) / BOARD_H;
    if (sc != s_bf_scale) {
        if (s_bf_scale > 0) { ui_fonts_free(&s_bf); ui_fonts_free(&s_bf2); }
        ui_fonts_make(&s_bf, sc); ui_fonts_make(&s_bf2, sc * 2.0f);
        s_bf_scale = sc;
    }
    px = ui_px(f, 1) ? ui_px(f, 1) : 1;
    ui_background(dc, area);
    dw = ui_px(f, BOARD_W); dh = ui_px(f, BOARD_H);
    dx = area->left + (area->right - area->left - dw) / 2; dy = area->top + (area->bottom - area->top - dh) / 2;
#define X(v_) (dx + ui_px(f, (v_)))
#define Y(v_) (dy + ui_px(f, (v_)))

    SetRectEmpty(&s_dec_leave); SetRectEmpty(&s_dec_stay);
    if (s_win.have && (now - s_win.t < WIN_DELAY + WIN_SHOW || deciding(v))) {
        draw_winner(dc, f, &b, v, dx, dy, now);
        free(v);
        s_board_drawn_t = now;
        return;
    }

    /* the header: the room's name */
    SetRect(&band, X(26), Y(12), X(874), Y(86));
    ui_header(dc, f, &band, "MvC2 RECOMP  -  LOBBY", v->room[0] ? v->room : "THE ROOM", NULL, 0, 0, -1, NULL);

    /* what is loading */
    if (s_closing) snprintf(caption, sizeof caption, "LEAVING THE ROOM");
    else if ((s_fallback[0] && s_fallback_play) || (v->match_id && v->you && (v->match_p[0] == v->you || v->match_p[1] == v->you))) { snprintf(caption, sizeof caption, "GET READY: YOUR MATCH IS LOADING"); you_play = 1; }
    else if (s_fallback[0] || v->match_id) snprintf(caption, sizeof caption, "LOADING THE MATCH TO WATCH");
    else snprintf(caption, sizeof caption, "LOADING");
    board_text(dc, f->head, you_play ? UI_YELLOW : UI_WHITE, X(28), Y(92), X(600), Y(114), caption, DT_LEFT);
    if (b.have) {
        snprintf(t, sizeof t, "%d matches played  -  %d players ranked  -  %d here", b.matches, b.players, v->people_total ? v->people_total : v->npeople);
        board_text(dc, f->fine, UI_DIM, X(400), Y(92), X(872), Y(114), t, DT_RIGHT);
    }

    /* the match: both players' records, head to head between them */
    SetRect(&r, X(26), Y(120), X(874), Y(148));
    ui_section(dc, f, &r, b.have && b.ncard == 2 ? "UP NEXT" : "THE ROOM");
    SetRect(&r, X(26), Y(154), X(874), Y(300));
    ui_round(dc, &r, ui_px(f, 10), UI_BOX, UI_BOX_EDGE, px);
    if (b.have && b.ncard == 2) {
        {   /* each player's most played three, at the card's outer edges */
            int l0 = board_lineup(dc, f, b.card[0].chars, X(36), Y(160), ui_px(f, 34), ui_px(f, 134), ui_px(f, 4), 0, UI_BOX_EDGE);
            int l1 = board_lineup(dc, f, b.card[1].chars, X(864) - 3 * ui_px(f, 38) + ui_px(f, 4), Y(160), ui_px(f, 34), ui_px(f, 134),
                                  ui_px(f, 4), 0, UI_BOX_EDGE);
            board_fighter(dc, f, &b.card[0], l0 ? X(156) : X(40), X(370), Y(162), !strcmp(b.card[0].name, v->you_name));
            board_fighter(dc, f, &b.card[1], X(530), l1 ? X(744) : X(860), Y(162), !strcmp(b.card[1].name, v->you_name));
        }
        SetRect(&r, X(370), Y(170), X(530), Y(232));
        ui_comic_text(dc, f->title, UI_YELLOW, &r, "VS", DT_CENTER, ui_px(f, 3));
        if (b.match) { snprintf(t, sizeof t, "MATCH %u", b.match); board_text(dc, f->fine, UI_DIM, X(370), Y(236), X(530), Y(254), t, DT_CENTER); }
        if (b.have_h2h && (b.h2h[0] || b.h2h[1])) {
            board_text(dc, f->fine, UI_DIM, X(370), Y(256), X(530), Y(272), "HEAD TO HEAD", DT_CENTER);
            snprintf(t, sizeof t, "%d  -  %d", b.h2h[0], b.h2h[1]);
            board_text(dc, f->head, UI_WHITE, X(370), Y(272), X(530), Y(294), t, DT_CENTER);
        } else board_text(dc, f->fine, UI_DIM, X(370), Y(262), X(530), Y(282), "First meeting", DT_CENTER);
    } else {
        const char *p1 = v->match_id ? mvc2_room_name_of(v->match_p[0]) : NULL, *p2 = v->match_id ? mvc2_room_name_of(v->match_p[1]) : NULL;
        if (p1 && p2) {
            SetRect(&r, X(40), Y(190), X(370), Y(250)); ui_comic_text(dc, f->art, UI_WHITE, &r, p1, DT_CENTER, ui_px(f, 2));
            SetRect(&r, X(370), Y(185), X(530), Y(255)); ui_comic_text(dc, f->title, UI_YELLOW, &r, "VS", DT_CENTER, ui_px(f, 3));
            SetRect(&r, X(530), Y(190), X(860), Y(250)); ui_comic_text(dc, f->art, UI_WHITE, &r, p2, DT_CENTER, ui_px(f, 2));
        } else {
            snprintf(t, sizeof t, "%d here  -  %d in line", v->people_total ? v->people_total : v->npeople, v->nline);
            board_text(dc, f->body, UI_TEXT, X(40), Y(190), X(860), Y(220), v->connected ? t : "Connecting to the room", DT_CENTER);
            board_text(dc, f->fine, UI_DIM, X(40), Y(226), X(860), Y(250),
                       v->connected ? "Press Ready on the panel to get in line for a match" : "", DT_CENTER);
        }
    }

    /* the standings */
    mid = 446;
    SetRect(&r, X(26), Y(310), X(mid - 12), Y(338));
    ui_section(dc, f, &r, "LEADERBOARD");
    y = 344;
    board_text(dc, f->fine, UI_DIM, X(34), Y(y), X(64), Y(y + 18), "#", DT_LEFT);
    board_text(dc, f->fine, UI_DIM, X(64), Y(y), X(260), Y(y + 18), "PLAYER", DT_LEFT);
    board_text(dc, f->fine, UI_DIM, X(260), Y(y), X(318), Y(y + 18), "RATING", DT_RIGHT);
    board_text(dc, f->fine, UI_DIM, X(318), Y(y), X(380), Y(y + 18), "W - L", DT_RIGHT);
    board_text(dc, f->fine, UI_DIM, X(380), Y(y), X(mid - 18), Y(y + 18), "WIN", DT_RIGHT);
    y += 20;
    if (!b.have || !b.ntop)
        board_text(dc, f->body, UI_DIM, X(34), Y(y), X(mid - 18), Y(y + 24), b.have ? "No matches yet: be the first" : "No stats from this server", DT_LEFT);
    {   /* more than fit: they scroll up, round and round */
        int span = b.ntop * 22 + 22, off = b.ntop > 10 ? (int)((now / 45) % (DWORD)span) : 0, pass;
        RECT clip;
        SetRect(&clip, X(26), Y(y), X(mid - 10), Y(y + 10 * 22));
        IntersectClipRect(dc, clip.left, clip.top, clip.right, clip.bottom);
        for (pass = 0; pass < (b.ntop > 10 ? 2 : 1); pass++)
    for (i = 0, y = 364 - off + pass * span; i < b.ntop; i++, y += 22) {
        const BoardP *p = &b.top[i];
        if (y + 22 < 364 || y > 364 + 220) continue;
        int you = !strcmp(p->name, v->you_name);
        COLORREF c = you ? UI_YELLOW : i == 0 ? UI_WHITE : UI_TEXT;
        if (you || i % 2 == 0) {
            SetRect(&r, X(28), Y(y), X(mid - 14), Y(y + 21));
            ui_round(dc, &r, ui_px(f, 5), you ? UI_BOX_HOT : RGB(10, 14, 40), you ? UI_YELLOW : RGB(10, 14, 40), you ? px : 0);
        }
        snprintf(t, sizeof t, "%d", p->rank);
        board_text(dc, f->key, i < 3 ? UI_YELLOW : UI_DIM, X(34), Y(y), X(64), Y(y + 21), t, DT_LEFT);
        board_text(dc, i == 0 ? f->head : f->body, c, X(64), Y(y), X(258), Y(y + 21), p->name, DT_LEFT);
        snprintf(t, sizeof t, p->prov ? "%d?" : "%d", p->rating);
        board_text(dc, f->body, p->prov ? UI_DIM : c, X(260), Y(y), X(318), Y(y + 21), t, DT_RIGHT);
        snprintf(t, sizeof t, "%d-%d", p->w, p->l);
        board_text(dc, f->body, c, X(318), Y(y), X(380), Y(y + 21), t, DT_RIGHT);
        snprintf(t, sizeof t, "%d%%", p->w + p->l ? (100 * p->w + (p->w + p->l) / 2) / (p->w + p->l) : 0);
        board_text(dc, f->body, c, X(380), Y(y), X(mid - 18), Y(y + 21), t, DT_RIGHT);
    }
        SelectClipRgn(dc, NULL);
    }

    /* the latest results, or one of the stat panels: a different one at random every 10 s */
    x0 = mid + 12; x1 = 874;
    {
        int pi = board_panel_pick(&b, now);
        if (pi >= 0) draw_panel(dc, f, &b, pi, dx, dy, x0, x1, v->you_name);
        else {
    SetRect(&r, X(x0), Y(310), X(x1), Y(338));
    ui_section(dc, f, &r, "LATEST RESULTS");
    y = 344;
    if (!b.have || !b.nrec) board_text(dc, f->body, UI_DIM, X(x0 + 8), Y(y), X(x1), Y(y + 24), "No results yet", DT_LEFT);
    {
        int span = b.nrec * 35 + 20, off = b.nrec > 7 ? (int)((now / 60) % (DWORD)span) : 0, pass;
        IntersectClipRect(dc, X(x0), Y(344), X(x1 + 2), Y(344 + 7 * 35));
        for (pass = 0; pass < (b.nrec > 7 ? 2 : 1); pass++)
    for (i = 0, y = 344 - off + pass * span; i < b.nrec; i++, y += 35) {
        const BoardR *rr = &b.rec[i];
        if (y + 35 < 344 || y > 344 + 245) continue;
        int w = rr->winner == 2 ? 1 : 0, wx;
        char ago[32], cl[2][120];
        HFONT ob;
        SIZE sz;
        long long secs = b.now + (long long)((now - b.got_t) / 1000) - rr->time;
        board_ago(secs < 0 ? 0 : secs, ago, sizeof ago);
        /* "Winner beat Loser": the winner in white, a red slash before it */
        SetRect(&r, X(x0), Y(y + 3), X(x0 + 4), Y(y + 17));
        ui_round(dc, &r, 0, UI_RED, UI_RED, 0);
        ob = (HFONT)SelectObject(dc, f->head);
        ui_extent(dc, rr->name[w], (int)strlen(rr->name[w]), &sz);
        SelectObject(dc, ob);
        wx = X(x0 + 12) + sz.cx;
        if (wx > X(x0 + 200)) wx = X(x0 + 200);
        board_text(dc, f->head, UI_WHITE, X(x0 + 12), Y(y), wx, Y(y + 20), rr->name[w], DT_LEFT);
        board_text(dc, f->body, UI_DIM, wx + ui_px(f, 6), Y(y), wx + ui_px(f, 44), Y(y + 20), "beat", DT_LEFT);
        board_text(dc, f->body, UI_TEXT, wx + ui_px(f, 44), Y(y), X(x1 - 80), Y(y + 20), rr->name[!w], DT_LEFT);
        board_text(dc, f->fine, UI_DIM, X(x1 - 80), Y(y), X(x1 - 4), Y(y + 20), ago, DT_RIGHT);
        board_char_list(rr->chars[w], cl[0], sizeof cl[0]);
        board_char_list(rr->chars[!w], cl[1], sizeof cl[1]);
        if (strcmp(rr->result, "ok")) snprintf(t, sizeof t, "%s left the match", rr->name[!w]);
        else if (cl[0][0] && cl[1][0]) snprintf(t, sizeof t, "%s  vs  %s  -  %d:%02d", cl[0], cl[1], rr->length / 60, rr->length % 60);
        else snprintf(t, sizeof t, "%d:%02d", rr->length / 60, rr->length % 60);
        board_text(dc, f->fine, UI_DIM, X(x0 + 12), Y(y + 18), X(x1 - 4), Y(y + 33), t, DT_LEFT);
    }
        SelectClipRgn(dc, NULL);
    }
        }
    }

    /* the bar: a red piece sweeping along a dark track */
    SetRect(&r, X(26), Y(606), X(874), Y(628));
    ui_round(dc, &r, ui_px(f, 11), UI_BOX, UI_BOX_EDGE, px);
    {
        int tw = r.right - r.left, seg = tw / 5, pos = (int)((now / 3) % (DWORD)(tw + seg)) - seg;
        RECT s2;
        HRGN clip = CreateRoundRectRgn(r.left + 1, r.top + 1, r.right, r.bottom, ui_px(f, 11), ui_px(f, 11));
        SelectClipRgn(dc, clip);
        SetRect(&s2, r.left + pos, r.top, r.left + pos + seg, r.bottom);
        ui_round(dc, &s2, ui_px(f, 11), UI_RED, UI_RED_HOT, px);
        SelectClipRgn(dc, NULL);
        DeleteObject(clip);
    }
    {
        static const char *const dots[] = { "", ".", "..", "..." };
        /* catching up: a spectator that joined mid-match, more frames behind than a game that is current (the 400 of
         * the ready check); a game that is current (a player's, or a spectator's from the match's start) loads */
        if (!s_closing && s_catch_have && now - s_catch_t < 3000 && s_catch_have > s_catch_f + 400)
            snprintf(t, sizeof t, "Catching up with the match: %u%%%s", (unsigned)((uint64_t)s_catch_f * 100 / s_catch_have),
                     dots[(now / 400) % 4]);
        else snprintf(t, sizeof t, "%s%s", s_closing ? "Leaving the room" : "Loading Next Match-Up", dots[(now / 400) % 4]);
        board_text(dc, f->key, UI_WHITE, r.left, r.top, r.right, r.bottom, t, DT_CENTER);
    }
#undef X
#undef Y
    free(v);
    s_board_drawn_t = now;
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
        mvc2_prompt_vk((unsigned)w);
        if (w == VK_F11 && !(l & (1 << 30))) toggle_fullscreen();
        else if (w == VK_F2 && !(l & (1 << 30))) { extern void mvc2_panel_toggle(void); mvc2_panel_toggle(); }
        return 0;
    case WM_LBUTTONDOWN: {                                    /* the winner's choice (draw_decide) */
        POINT p = { (short)LOWORD(l), (short)HIWORD(l) };
        mvc2_prompt_click();
        if (board_up() && PtInRect(&s_dec_leave, p)) mvc2_room_ready(0);
        else if (board_up() && PtInRect(&s_dec_stay, p)) mvc2_room_ready(1);
        return 0;
    }
    case WM_SYSKEYDOWN:
        if (w == VK_RETURN) { if ((l & (1 << 29)) && !(l & (1 << 30))) toggle_fullscreen(); return 0; }
        break;
    case WM_SIZE:
#ifdef __ANDROID__
        { extern void mvc2_panel_relayout(void); mvc2_panel_relayout(); }
#endif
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
        extern void mvc2_panel_game_rect(RECT *c);
        GetClientRect(h, &c);
        mvc2_panel_game_rect(&c);
        if (board_up() && c.right > 0 && c.bottom > 0) {   /* between two games: the board, drawn off screen */
            HDC mdc = CreateCompatibleDC(dc);
            HBITMAP bm = CreateCompatibleBitmap(dc, c.right, c.bottom);
            HGDIOBJ ob = SelectObject(mdc, bm);
            draw_board(mdc, &c);
            BitBlt(dc, 0, 0, c.right, c.bottom, mdc, 0, 0, SRCCOPY);
            SelectObject(mdc, ob);
            DeleteObject(bm);
            DeleteDC(mdc);
        } else FillRect(dc, &c, (HBRUSH)GetStockObject(BLACK_BRUSH));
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
    return DefWindowProcW(h, m, w, l);                        /* a title in any letters */
}

/* The lobby process's life (main.c, instead of the game): the window, the panel, and a game in it at all times. */
int mvc2_room_lobby_main(void)
{
    extern void mvc2_diag_install_crash_filter(void), mvc2_diag_build_line(void);
    extern void mvc2_panel_init(void);
    WNDCLASSW wc;
    RECT r, work;
    MSG msg;
    HINSTANCE inst = GetModuleHandleA(NULL);
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION lim;
    const char *e = getenv("RECOMP_WINDOW_SCALE");
    int scale = e ? atoi(e) : 2, h, pw;
    char idle[700];
    if (scale < 1 || scale > 8) scale = 2;
    mvc2_diag_install_crash_filter();                        /* this process never gets to main's */
    mvc2_diag_build_line();
    s_job = CreateJobObjectA(NULL, NULL);                    /* the game ends with this process, whatever ends it */
    memset(&lim, 0, sizeof lim);
    lim.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
    if (s_job) SetInformationJobObject(s_job, JobObjectExtendedLimitInformation, &lim, sizeof lim);
    memset(&wc, 0, sizeof wc);
    wc.lpfnWndProc = frame_proc;
    wc.hInstance = inst;
    wc.hCursor = LoadCursorA(NULL, IDC_ARROW);
    wc.hIcon = LoadIconA(inst, MAKEINTRESOURCEA(1));
    wc.lpszClassName = L"MvC2RoomWindow";
    RegisterClassW(&wc);
    if (!SystemParametersInfoA(SPI_GETWORKAREA, 0, &work, 0)) { work.left = work.top = 0; work.right = 1920; work.bottom = 1080; }
    for (;; scale--) {                                        /* the game 4:3 at 480 x scale, the panel beside it */
        h = 480 * scale;
        pw = h * 5 / 12; if (pw < 300) pw = 300; if (pw > 560) pw = 560;
        r.left = r.top = 0; r.right = h * 4 / 3 + pw; r.bottom = h;
        AdjustWindowRect(&r, WS_OVERLAPPEDWINDOW, FALSE);
        if (scale <= 1 || (r.right - r.left <= work.right - work.left && r.bottom - r.top <= work.bottom - work.top)) break;
    }
    s_frame = CreateWindowExW(0, wc.lpszClassName, L"Marvel vs. Capcom 2", WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN,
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
