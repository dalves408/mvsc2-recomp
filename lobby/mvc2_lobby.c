/*
 * mvc2_lobby.c -- the lobby server: one server is one room ("quarters": the winner stays, the next in line replaces
 * the loser). Headless, plain C, no game files; builds for Windows and Linux. Design: docs/LOBBY.md.
 *
 * It keeps the room (up to 16 people), the line, the current match, the chat, and passes the match's inputs from the
 * host to the spectators. The two players play each other directly (the game's rollback netplay); nothing for the
 * spectators or the chat travels between them.
 *
 *   mvc2_lobby [--data <folder>] [--port <n>]
 *   mvc2_lobby --install-service [--data <folder>] [--port <n>]     (Windows, as administrator; --uninstall-service)
 *   mvc2_lobby -cli | console [command]                              (Linux: no tray icon | the running server's console)
 *
 * Windows also builds mvc2_server.exe (an icon in the notification area: lobby_tray.c) and mvc2_server_cli.exe (this,
 * for a terminal or the service), shipped beside the game. On a Linux desktop the server has a tray icon, and every
 * Linux server takes console commands through console.sock in its data folder (lobby_tray_linux.c);
 * packaging/appimage builds the AppImage.
 *
 * As a Windows service ("MvC2Lobby", runs as Local Service, starts with Windows) the data folder is by default
 * %ProgramData%\MvC2 Lobby and the log goes to lobby.log in it. On Linux, packaging/mvc2-lobby.service runs it under
 * systemd; packaging/Dockerfile builds the container (packaging/unraid/mvc2-lobby.xml is the Unraid template).
 *
 * The data folder holds lobby.ini (settings), bans.txt, actions.log, accounts.txt and sessions.txt (the web UI) and
 * history/<name>.jsonl (accepted matches). The web UI (lobby_web.c) is on its own port, default 7401.
 * First-run settings can come from the environment (for Docker): MVC2_LOBBY_DATA, MVC2_LOBBY_NAME, MVC2_LOBBY_PORT,
 * MVC2_LOBBY_MAX, MVC2_LOBBY_STREAKCAP, MVC2_LOBBY_SELECT, MVC2_LOBBY_MOTD. Console commands on stdin: "help".
 *
 * The same port number on UDP helps the two players of a match connect (registration, hole punching, a relay when
 * nothing else works): see "UDP" below. It also answers games looking for rooms on their networks: "MVQ1" and a
 * 4-byte nonce get "MVQR", the nonce, and proto=, name=, players=, max=, port= lines (the F1 menu's Network tab).
 *
 * Protocol (TCP, one port): each message is a u32 little-endian length (of what follows), a type byte, a payload.
 * Control payloads are "key=value" lines (UTF-8); 'I' (inputs) is binary. Client to server:
 *   'H' hello      proto=1, build=<exe hash, hex>, id=<install ID, hex>, name=<name>, port=<netplay UDP port>,
 *                  buttons=<Button Config> and buttons_t=<when it changed, unix time> (or buttons=- for a bot: the game's
 *                  defaults always). A Button Config is 9 hex digits: what X, Y, A, B, White, Black, L and R do (0-11, the
 *                  game's menu order) and COMMAND (0-1); see the game's mvc2_buttons.c
 *                  ver=<the game's version>, sys=<Windows, Linux or Android> (after 1.1.2; for the log and the web UI)
 *   'T' buttons    buttons=, buttons_t=: the player changed theirs
 *   'R' ready      (get in line)           'U' unready (leave the line; a waiting winner gives up the spot)
 *   'C' chat       the text                'P' pong (echoes the server's ping payload)
 *   'S' status     match=<id>, state=running (the player's game is in the match), ping=<ms to the other player>;
 *                  net=waiting|connected: how it is getting on with the other game (after 1.1.2; lobby_net.c);
 *                  ping=, ptop=, loss=, delay=, ... every 5 s of a fight: how the connection is (NetQ, lobby_net.c);
 *                  pad=chat|window|game: why the player's buttons do nothing in the game, or that they do again
 *   'M' result     match=<id>, winner=1|2, then the match's stats as key=value lines
 *   'I' inputs     (the host only) u32 match, u32 first frame, u16 frame count, u16 bytes a frame, the frames
 *   'h' state      (every game of a match, once a second) u32 match, u32 frame, u64 hash of its state before that frame
 *   'B' problem    one line about a crash or a freeze of this player's game, for the log
 * Server to client:
 *   'W' welcome    proto, you=<your number>, room, max, build     'E' refused: the reason (then closed)
 *   'T' buttons    buttons=, buttons_t=: the server has a newer Button Config for this name (set on another PC); it is
 *                  the player's from now on. The server keeps the newest per name in buttons.txt
 *   'K' kicked     the reason (then closed)                       'P' ping: 8 bytes, to echo
 *   'L' room       room, max, paused, streakcap, select, match=<id> <p1> <p2> <state> (or 0), mnet=<ms between
 *                  the two> <packets lost in 1000> <each one's input delay, tenths of a frame> (once known), people=<count>, line=<numbers>,
 *                  p=<number>\t<name>\t<ping>\t<streak>\t<flags> per person (flags: P playing, W waiting winner, M muted)
 *   'C' chat       id=<message id>, from=<number, 0 = server>, name, text
 *   'G' go         (to the two players) match, side=1|2, role=host|join, peer=<host address:port> (join),
 *                  port=<UDP port to host on>, select=<character select seconds>, unlock=0|1, auto=0|1 (walk the
 *                  menus to Versus' character select), p1, p2 (names), stage=<0-16> (the stages setting), b1, b2 (the Button Configs of the
 *                  players in seats 1 and 2, fixed when the match starts; the defaults for one without)
 *   'V' view       (to everyone else) match, p1, p2, side1, side2 (numbers), unlock, stage, b1, b2: a match starts; its inputs
 *                  follow
 *   'I' inputs     as sent by the host
 *   'X' match end  match, winner=0|1|2, result=ok|draw|forfeit|void-..., p1, p2, then for ok and draw how=ko|time, life1, life2
 *                  (each team's life left, % of a full team)
 *   'D' delete     id=<chat message id>: a moderator removed that message
 *   'O' closing    the server is stopping (a restart, an update): the game connects again until it is back
 */
#define _CRT_SECURE_NO_WARNINGS
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>
#include <time.h>
#include <errno.h>
#include <ctype.h>
#include <sys/stat.h>
#include <math.h>

#ifdef _WIN32
#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0600          /* WSAPoll, inet_ntop */
#endif
#ifndef WIN32_LEAN_AND_MEAN                 /* the game's build sets it when it builds this beside the game */
#define WIN32_LEAN_AND_MEAN
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <iphlpapi.h>
#include <direct.h>
typedef SOCKET sock_t;
#define SOCK_BAD INVALID_SOCKET
#define sock_close closesocket
#define sock_err() WSAGetLastError()
#define ERR_AGAIN(e) ((e) == WSAEWOULDBLOCK)
#define poll_fn WSAPoll
#define make_dir(p) _mkdir(p)
#else
#include <sys/types.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <arpa/inet.h>
#include <poll.h>
#include <unistd.h>
#include <fcntl.h>
#include <signal.h>
#include <pthread.h>
#include <sys/resource.h>
#include <ifaddrs.h>
#include <net/if.h>
typedef int sock_t;
#define SOCK_BAD (-1)
#define sock_close close
#define sock_err() errno
#define ERR_AGAIN(e) ((e) == EAGAIN || (e) == EWOULDBLOCK)
#define poll_fn poll
#define make_dir(p) mkdir(p, 0755)
#endif

#define PROTO          1
#define MAX_CONN       1024          /* connections: the room (at most 16), ones being refused, and the load test */
#define ROOM_LIMIT     16            /* the most the room size setting allows */
#define MAX_MSG        (256 * 1024)  /* the largest message a client may send */
#define OUT_LIMIT      (8u << 20)    /* a client this far behind in reading is dropped (a stalled spectator) */
#define MATCH_INPUT_LIMIT (32u << 20)
#define IDLE_MS        20000         /* nothing from a client for this long: gone */
#define PING_MS        2000
#define HELLO_MS       10000         /* time to send the hello after connecting */
#define PER_IP_CONN    8             /* connections from one address at once (a household behind one router; this PC
                                      * and the load test are not counted) */
#define FIND_PER_SEC   4             /* "MVQ1" answers to one address a second: the answer is bigger than the
                                      * question, so a forged sender could otherwise aim it at someone */
#define RELAY_BPS      (96u << 10)   /* relayed bytes a second from one player (a match needs about 20 KB/s) */
#define REPORT_WAIT_MS 30000         /* after one player's result, time for the other's */
#define CHAT_KEEP      100           /* chat lines sent to someone joining */
#define CHAT_LEN       300
#define CHAT_BURST_MAX 20            /* the most the chat_burst setting allows */
#define NAME_LEN       24
#define BUTTONS_DEFAULT "012367450"  /* the game's Button Config defaults (the hello's buttons=) */

/* ---------------------------------------------------------------------------------------------------------------- */
/* small helpers */

static uint64_t now_ms(void)
{
#ifdef _WIN32
    return GetTickCount64();
#else
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000u + (uint64_t)ts.tv_nsec / 1000000u;
#endif
}

static void logf_(const char *fmt, ...)
{
    char t[32];
    time_t tt = time(NULL);
    struct tm *tm = localtime(&tt);
    va_list ap;
    strftime(t, sizeof t, "%Y-%m-%d %H:%M:%S", tm);
    printf("%s ", t);
    va_start(ap, fmt);
    vprintf(fmt, ap);
    va_end(ap);
    printf("\n");
    fflush(stdout);
}

typedef struct { uint8_t *p; size_t n, cap; } Buf;

static void buf_add(Buf *b, const void *d, size_t n)
{
    if (b->n + n > b->cap) {
        size_t c = b->cap ? b->cap : 1024;
        while (c < b->n + n) c *= 2;
        b->p = (uint8_t *)realloc(b->p, c);
        if (!b->p) { fprintf(stderr, "out of memory\n"); exit(1); }
        b->cap = c;
    }
    memcpy(b->p + b->n, d, n);
    b->n += n;
}
static void buf_drop(Buf *b, size_t n) { memmove(b->p, b->p + n, b->n - n); b->n -= n; }
static void buf_free(Buf *b) { free(b->p); b->p = NULL; b->n = b->cap = 0; }

static uint32_t rd32(const uint8_t *p) { return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }
static uint16_t rd16(const uint8_t *p) { return (uint16_t)(p[0] | p[1] << 8); }

/* The value of key in "key=value" lines, or NULL. Writes at most n-1 bytes. */
static const char *kv_get(const char *text, const char *key, char *out, size_t n)
{
    size_t kl = strlen(key);
    const char *p = text;
    while (p && *p) {
        const char *e = strchr(p, '\n');
        size_t ll = e ? (size_t)(e - p) : strlen(p);
        if (ll > kl && !strncmp(p, key, kl) && p[kl] == '=') {
            size_t vl = ll - kl - 1;
            if (vl >= n) vl = n - 1;
            memcpy(out, p + kl + 1, vl);
            out[vl] = 0;
            if (vl && out[vl - 1] == '\r') out[vl - 1] = 0;
            return out;
        }
        p = e ? e + 1 : NULL;
    }
    return NULL;
}

/* Keeps printable text (UTF-8 bytes allowed), drops control characters and the separators used in messages. */
static void clean_text(char *s, size_t max)
{
    size_t i, o = 0;
    for (i = 0; s[i] && o + 1 < max; i++) {
        unsigned char ch = (unsigned char)s[i];
        size_t n = ch < 0x80 ? 1 : ch >= 0xC2 && ch < 0xE0 ? 2 : (ch & 0xF0) == 0xE0 ? 3 : ch >= 0xF0 && ch < 0xF5 ? 4 : 0, k;
        if (ch < 0x20 || ch == 0x7F) continue;
        for (k = 1; k < n && ((unsigned char)s[i + k] & 0xC0) == 0x80; k++) {}
        if (!n || k < n) continue;                           /* not UTF-8: the web page and the games could not read it */
        if (o + n >= max) break;                             /* no half letters at the end */
        memmove(s + o, s + i, n);
        o += n; i += n - 1;
    }
    s[o] = 0;
    while (o && s[o - 1] == ' ') s[--o] = 0;
    for (i = 0; s[i] == ' '; i++) ;
    if (i) memmove(s, s + i, strlen(s + i) + 1);
}

static void json_str(Buf *b, const char *s)
{
    buf_add(b, "\"", 1);
    for (; *s; s++) {
        unsigned char c = (unsigned char)*s;
        char e[8];
        if (c == '"' || c == '\\') { e[0] = '\\'; e[1] = (char)c; buf_add(b, e, 2); }
        else if (c == '\n') buf_add(b, "\\n", 2);
        else if (c < 0x20) { snprintf(e, sizeof e, "\\u%04x", c); buf_add(b, e, 6); }
        else buf_add(b, s, 1);
    }
    buf_add(b, "\"", 1);
}

#include "lobby_crypto.c"
static void web_log_add(const char *when, const char *by, const char *msg);
/* the games' traffic, for the web UI's load figures: to and from the games (what is relayed counts in both), and the
 * part of it relayed between two players */
static uint64_t g_bytes_out, g_bytes_in, g_bytes_relay;

/* ---------------------------------------------------------------------------------------------------------------- */
/* settings, bans, the action log */

static char g_data[512];

typedef struct {
    char name[64];
    int port;
    int max_players;      /* 2..16 */
    int streak_cap;       /* 0 = off */
    /* chat, against spam (the game's lines and its phone's alike; the operator's web UI changes them):
     * at most chat_burst lines in chat_window seconds; the same line again within chat_repeat_secs refused (0 off);
     * lines cut at chat_max_len characters; chat_strikes refusals within a minute mute the player for chat_mute_mins
     * (either 0: never) */
    int chat_burst, chat_window, chat_repeat_secs, chat_max_len, chat_strikes, chat_mute_mins;
    int chat_filter;      /* 1: bad words hidden (chat_words.txt): d*** */
    int chat_no_links;    /* 1: lines with a website link refused (http://, www., example.com) */
    int select_secs;      /* character select time limit */
    int start_secs;       /* time for both players' games to reach the match */
    int match_mins;       /* a match longer than this is void */
    char motd[256];
    char build[80];       /* empty: the room takes the build of the first person in an empty room */
    char history[64];     /* the history file new matches go into */
    int paused;
    uint32_t match_seq;
    int test_unlimited;   /* test only: no room size limit (the load test) */
    int web_port;         /* the web UI */
    char web_access[32];  /* where the web UI may be reached from: local, lan, vpn, lan+vpn ("tailscale" is "vpn") */
    int mod_ban_mins;     /* the longest ban a moderator can give */
    int unlock_all;       /* matches run with everything unlocked (characters, stages) */
    int arcade_rules;     /* the version matches play like: 0 Xbox, 1 arcade, 2 US Dreamcast (the game's mvc2_rules.c) */
    int auto_versus;      /* the players' games walk the menus to Versus' character select by themselves */
    int winner_secs;      /* after a match the winner may leave the queue: the next match waits this long, or for their word */
    int pause_secs;       /* the longest a player may pause a match; then play goes on by itself */
    int early_leave_secs; /* leaving a match before the fight, or this long into it, does not count for either player */
    int resume_secs;      /* a dropped game (restarting for a match, or a network hiccup) keeps its place this long */
    char stages[64];      /* the stages matches are played on: empty, any stage at random; one stage number (0-16),
                           * always that one; several ("1,4,7"), one of them at random each match */
    /* the room's own bots (lobby_bots.c) */
    int bots, bot_level, bots_ranked;
    int bots_upto;        /* a bot lines up only while 1 to this many people wait (1: for one with nobody to play); 0: always */
    int bots_below;       /* a bot lines up only while fewer people than this are here; 0: no limit */
    int bots_wait;        /* seconds people have to line up first, after a match of theirs, before a bot does */
    int bots_from, bots_to;       /* they play from this hour to that one, the server's clock; the same: all day */
    int bots_row, bots_rest;      /* after this many matches in a row with people (0: no limit) they rest this many minutes */
    int bots_ask;         /* 1: a bot plays only who asked for it in the chat with !bot */
    int bots_any;         /* 1: !bot works at any time, whatever the other rules say */
    int bots_idle;        /* 1: the bots play each other while people are here but nobody is ready */
    int bots_adapt;       /* 1: a bot's level follows who it plays (kept for each person, bots_people.txt): */
    int bots_start, bots_down, bots_up;   /* the first level; down one after so many wins in a row; when it loses: 0 stays, 1 up one, 2 back to the first */
    char bots_chars[180]; /* the characters they pick from, "0,4,7"; empty: any */
    char bots_when[16], bot_program[400];
    int update_check;     /* 1: looks on GitHub once a day for a newer version (lobby_update.c) */
} Settings;
static Settings S;
/* The game's stage numbers (mvc2_bot.c, mvc2_stage_set): 0-16. Its own stage menu has 0-7 and 11 without unlocks;
 * unlocking adds 9, 10 and 12-16, and 8 comes with a game option. Each one plays (the web UI names them). */
#define NSTAGES 17
#define NCHARS  59               /* the characters, numbered as in the web UI's list */
#define STAGES_ALL  ((1 << NSTAGES) - 1)
#define STAGES_BASE 0x08FF

static void path_of(char *out, size_t n, const char *name) { snprintf(out, n, "%s/%s", g_data, name); }

static void settings_defaults(void)
{
    memset(&S, 0, sizeof S);
    snprintf(S.name, sizeof S.name, "MvC2 room");
    S.port = 7400;
    S.max_players = 8;
    S.select_secs = 30;
    S.start_secs = 180;
    S.match_mins = 20;
    snprintf(S.history, sizeof S.history, "main");
    S.web_port = 7401;
    snprintf(S.web_access, sizeof S.web_access, "local");
    S.mod_ban_mins = 1440;
    S.unlock_all = 1;
    S.arcade_rules = 2;
    S.auto_versus = 1;
    S.resume_secs = 60;
    S.early_leave_secs = 30;
    S.pause_secs = 30;
    S.winner_secs = 15;               /* 5 s of the finish, then 10 on the winner's screen */
    S.chat_burst = 8;
    S.chat_window = 10;
    S.chat_repeat_secs = 10;
    S.chat_max_len = CHAT_LEN;
    S.chat_strikes = 6;
    S.chat_mute_mins = 2;
    S.chat_no_links = 1;
    S.chat_filter = 1;
    S.bot_level = 6;
    S.bots_wait = 15;
    S.bots_start = 10; S.bots_down = 3; S.bots_up = 1;
    S.bots_rest = 5;
    S.update_check = 1;
    snprintf(S.bots_when, sizeof S.bots_when, "people");
}

static void settings_save(void)
{
    char p[600], tmp[620];
    FILE *f;
    path_of(p, sizeof p, "lobby.ini");
    snprintf(tmp, sizeof tmp, "%s.new", p);
    f = fopen(tmp, "w");
    if (!f) { logf_("can't write %s: %s", tmp, strerror(errno)); return; }
    fprintf(f, "# MvC2 lobby settings; the operator's web UI changes these while the server runs\n");
    fprintf(f, "name=%s\nport=%d\nmax_players=%d\nstreak_cap=%d\nselect_secs=%d\nstart_secs=%d\nmatch_mins=%d\n",
            S.name, S.port, S.max_players, S.streak_cap, S.select_secs, S.start_secs, S.match_mins);
    fprintf(f, "motd=%s\nbuild=%s\nhistory=%s\npaused=%d\nmatch_seq=%u\n", S.motd, S.build, S.history, S.paused, S.match_seq);
    fprintf(f, "# the web UI: its port (a change applies at the next start), where it may be reached from (local, lan,\n"
               "# vpn or lan+vpn; this PC always; vpn: Tailscale, NetBird, Hamachi, Radmin; ZeroTier and SoftEther are lan),\n"
               "# the longest ban a moderator can give (minutes)\n");
    fprintf(f, "# a player who leaves before the fight starts, or within this many seconds of it, does not lose: the match does not count\nearly_leave_secs=%d\n"
               "# how long the next match waits for the winner to stay or leave the queue (0: not)\nwinner_secs=%d\n"
               "# the longest pause in a match (5-300): then play goes on by itself\npause_secs=%d\n", S.early_leave_secs, S.winner_secs, S.pause_secs);
    fprintf(f, "web_port=%d\nweb_access=%s\nmod_ban_mins=%d\nunlock_all=%d\nresume_secs=%d\nauto_versus=%d\n", S.web_port, S.web_access, S.mod_ban_mins, S.unlock_all, S.resume_secs, S.auto_versus);
    fprintf(f, "# the version matches play like (0: Xbox, 1: arcade, 2: US Dreamcast)\narcade_rules=%d\n", S.arcade_rules);
    fprintf(f, "# the stages (0-16): empty for any stage at random, one number for always that stage, several for one of them at random\n");
    fprintf(f, "stages=%s\n", S.stages);
    fprintf(f, "# chat against spam: at most chat_burst lines in chat_window seconds; the same line again within chat_repeat_secs\n"
               "# refused (0 = allowed); lines cut at chat_max_len characters; chat_strikes refused lines within a minute mute\n"
               "# the player for chat_mute_mins minutes (0 = never); chat_no_links=1 refuses lines with website links;\n"
               "# chat_filter=1 hides the words of chat_words.txt (beside this file)\n");
    fprintf(f, "chat_burst=%d\nchat_window=%d\nchat_repeat_secs=%d\nchat_max_len=%d\nchat_strikes=%d\nchat_mute_mins=%d\nchat_no_links=%d\nchat_filter=%d\n",
            S.chat_burst, S.chat_window, S.chat_repeat_secs, S.chat_max_len, S.chat_strikes, S.chat_mute_mins, S.chat_no_links, S.chat_filter);
    fprintf(f, "# the room's own bots: how many, when (people: while someone is here, always, alone: while fewer than two people are),\n"
               "# a new one's level (1-10), whether their matches count in the rankings, and the game that plays them (a Linux build\n"
               "# with its game files; empty: mvc2_recomp beside this server)\n"
               "# bots_upto: a bot lines up only while at least one and at most this many people wait to play, and steps out when more do\n"
               "# (1: only for one person with nobody to play; 0: whenever it can);\n"
               "# bots_below: a bot lines up only while fewer people than this are here (0: however many);\n"
               "# bots_wait: seconds a bot waits after a match with a person in it before it lines up, so that people can first;\n"
               "# bots_from, bots_to: the hours they play, by this server's clock (0-23; the same: all day); bots_row: after this many\n"
               "# matches in a row with people (0: no limit) they rest bots_rest minutes; bots_ask=1: only for who writes !bot in the chat;\n"
               "# bots_any=1: !bot works at any time, outside the hours, limits and rests too; !bot !bot: the bots play each other;\n"
               "# bots_idle=1: the bots play each other while people are here but nobody is ready;\n"
               "# bots_adapt=1: the level follows each person: from bots_start, one down when the bot has won bots_down in a row,\n"
               "# and when it loses, bots_up: 0 stays, 1 one up, 2 back to bots_start. bots_chars: characters they pick from (0-58; empty: any)\n");
    fprintf(f, "# update_check=1 looks on GitHub once a day for a newer version of the server; it is only put in from the web UI\nupdate_check=%d\n", S.update_check);
    fprintf(f, "bots=%d\nbots_when=%s\nbot_level=%d\nbots_ranked=%d\nbots_upto=%d\nbots_below=%d\nbots_wait=%d\nbots_from=%d\nbots_to=%d\nbots_row=%d\nbots_rest=%d\nbots_ask=%d\nbots_any=%d\nbots_idle=%d\nbots_adapt=%d\nbots_start=%d\nbots_down=%d\nbots_up=%d\nbots_chars=%s\nbot_program=%s\n", S.bots, S.bots_when, S.bot_level, S.bots_ranked, S.bots_upto, S.bots_below, S.bots_wait,
            S.bots_from, S.bots_to, S.bots_row, S.bots_rest, S.bots_ask, S.bots_any, S.bots_idle, S.bots_adapt, S.bots_start, S.bots_down, S.bots_up, S.bots_chars, S.bot_program);
    fclose(f);
    remove(p);
    rename(tmp, p);
}

static int clampi(int v, int lo, int hi) { return v < lo ? lo : v > hi ? hi : v; }

/* One setting by name; returns 0 if the name or value is not valid. */
static int setting_set(const char *k, const char *v)
{
    if (!strcmp(k, "name")) { snprintf(S.name, sizeof S.name, "%s", v); clean_text(S.name, sizeof S.name); }
    else if (!strcmp(k, "port")) S.port = clampi(atoi(v), 1, 65535);
    else if (!strcmp(k, "max_players")) S.max_players = clampi(atoi(v), 2, ROOM_LIMIT);
    else if (!strcmp(k, "streak_cap")) S.streak_cap = clampi(atoi(v), 0, 20);
    else if (!strcmp(k, "chat_burst")) S.chat_burst = clampi(atoi(v), 1, CHAT_BURST_MAX);
    else if (!strcmp(k, "chat_window")) S.chat_window = clampi(atoi(v), 1, 120);
    else if (!strcmp(k, "chat_repeat_secs")) S.chat_repeat_secs = clampi(atoi(v), 0, 600);
    else if (!strcmp(k, "chat_max_len")) S.chat_max_len = clampi(atoi(v), 10, CHAT_LEN);
    else if (!strcmp(k, "chat_strikes")) S.chat_strikes = clampi(atoi(v), 0, 20);
    else if (!strcmp(k, "chat_mute_mins")) S.chat_mute_mins = clampi(atoi(v), 0, 1440);
    else if (!strcmp(k, "chat_filter")) S.chat_filter = atoi(v) ? 1 : 0;
    else if (!strcmp(k, "chat_no_links")) S.chat_no_links = atoi(v) ? 1 : 0;
    else if (!strcmp(k, "update_check")) S.update_check = atoi(v) != 0;
    else if (!strcmp(k, "bots")) S.bots = clampi(atoi(v), 0, ROOM_LIMIT - 1);
    else if (!strcmp(k, "bot_level")) S.bot_level = clampi(atoi(v), 1, 10);
    else if (!strcmp(k, "bots_ranked")) S.bots_ranked = atoi(v) != 0;
    else if (!strcmp(k, "bots_upto")) S.bots_upto = clampi(atoi(v), 0, ROOM_LIMIT);
    else if (!strcmp(k, "bots_from")) S.bots_from = clampi(atoi(v), 0, 23);
    else if (!strcmp(k, "bots_to")) S.bots_to = clampi(atoi(v), 0, 23);
    else if (!strcmp(k, "bots_row")) S.bots_row = clampi(atoi(v), 0, 100);
    else if (!strcmp(k, "bots_rest")) S.bots_rest = clampi(atoi(v), 1, 240);
    else if (!strcmp(k, "bots_ask")) S.bots_ask = atoi(v) != 0;
    else if (!strcmp(k, "bots_any")) S.bots_any = atoi(v) != 0;
    else if (!strcmp(k, "bots_idle")) S.bots_idle = atoi(v) != 0;
    else if (!strcmp(k, "bots_adapt")) S.bots_adapt = atoi(v) != 0;
    else if (!strcmp(k, "bots_start")) S.bots_start = clampi(atoi(v), 1, 10);
    else if (!strcmp(k, "bots_down")) S.bots_down = clampi(atoi(v), 1, 20);
    else if (!strcmp(k, "bots_up")) S.bots_up = clampi(atoi(v), 0, 2);
    else if (!strcmp(k, "bots_chars")) {         /* character numbers, each once, in order */
        uint8_t on[NCHARS] = { 0 };
        const char *q = v;
        char out[sizeof S.bots_chars] = "";
        int i, n = 0;
        while (*q) {
            char *e;
            long ch;
            if (*q == ',' || *q == ' ') { q++; continue; }
            ch = strtol(q, &e, 10);
            if (e == q || ch < 0 || ch >= NCHARS) return 0;
            on[ch] = 1;
            q = e;
        }
        for (i = 0; i < NCHARS; i++) if (on[i]) n += snprintf(out + n, sizeof out - (size_t)n, "%s%d", n ? "," : "", i);
        snprintf(S.bots_chars, sizeof S.bots_chars, "%s", out);
    }
    else if (!strcmp(k, "bots_below")) S.bots_below = clampi(atoi(v), 0, ROOM_LIMIT);
    else if (!strcmp(k, "bots_wait")) S.bots_wait = clampi(atoi(v), 0, 300);
    else if (!strcmp(k, "bots_when")) {
        if (strcmp(v, "people") && strcmp(v, "always") && strcmp(v, "alone")) return 0;
        snprintf(S.bots_when, sizeof S.bots_when, "%s", v);
    }
    else if (!strcmp(k, "bot_program")) snprintf(S.bot_program, sizeof S.bot_program, "%s", v);
    else if (!strcmp(k, "select_secs")) S.select_secs = clampi(atoi(v), 10, 120);
    else if (!strcmp(k, "start_secs")) S.start_secs = clampi(atoi(v), 30, 600);
    else if (!strcmp(k, "match_mins")) S.match_mins = clampi(atoi(v), 5, 120);
    else if (!strcmp(k, "motd")) { snprintf(S.motd, sizeof S.motd, "%s", v); clean_text(S.motd, sizeof S.motd); }
    else if (!strcmp(k, "build")) snprintf(S.build, sizeof S.build, "%s", v);
    else if (!strcmp(k, "history")) {
        char h[64];
        size_t i, o = 0;
        for (i = 0; v[i] && o + 1 < sizeof h; i++)   /* a file name: letters, digits, - and _ */
            if (isalnum((unsigned char)v[i]) || v[i] == '-' || v[i] == '_') h[o++] = v[i];
        h[o] = 0;
        if (!o) return 0;
        memcpy(S.history, h, o + 1);
    }
    else if (!strcmp(k, "paused")) S.paused = atoi(v) != 0;
    else if (!strcmp(k, "match_seq")) S.match_seq = (uint32_t)strtoul(v, NULL, 10);
    else if (!strcmp(k, "test_unlimited")) S.test_unlimited = atoi(v) != 0;
    else if (!strcmp(k, "web_port")) S.web_port = clampi(atoi(v), 1, 65535);
    else if (!strcmp(k, "web_access")) {
        if (strcmp(v, "local") && strcmp(v, "lan") && strcmp(v, "tailscale") && strcmp(v, "lan+tailscale") && strcmp(v, "vpn")
            && strcmp(v, "lan+vpn")) return 0;
        snprintf(S.web_access, sizeof S.web_access, "%s", v);
    }
    else if (!strcmp(k, "mod_ban_mins")) S.mod_ban_mins = clampi(atoi(v), 10, 10080);
    else if (!strcmp(k, "unlock_all")) S.unlock_all = atoi(v) != 0;
    else if (!strcmp(k, "arcade_rules")) S.arcade_rules = atoi(v) == 1 || atoi(v) == 2 ? atoi(v) : 0;
    else if (!strcmp(k, "auto_versus")) S.auto_versus = atoi(v) != 0;
    else if (!strcmp(k, "resume_secs")) S.resume_secs = clampi(atoi(v), 2, 300);
    else if (!strcmp(k, "winner_secs")) S.winner_secs = clampi(atoi(v), 0, 60);
    else if (!strcmp(k, "pause_secs")) S.pause_secs = clampi(atoi(v), 5, 300);
    else if (!strcmp(k, "early_leave_secs")) S.early_leave_secs = clampi(atoi(v), 0, 600);
    else if (!strcmp(k, "stages")) {             /* stage numbers, each once, in order; every stage or none: the default */
        int mask = 0, i, n = 0;
        const char *q = v;
        char out[64] = "";
        while (*q) {
            char *e;
            long st;
            if (*q == ',' || *q == ' ') { q++; continue; }
            st = strtol(q, &e, 10);
            if (e == q || st < 0 || st >= NSTAGES || !(STAGES_ALL >> st & 1)) return 0;
            mask |= 1 << st;
            q = e;
        }
        if (mask != STAGES_ALL)
            for (i = 0; i < NSTAGES; i++)
                if (mask >> i & 1) n += snprintf(out + n, sizeof out - (size_t)n, "%s%d", n ? "," : "", i);
        snprintf(S.stages, sizeof S.stages, "%s", out);
    }
    else return 0;
    return 1;
}

static void settings_load(void)
{
    char p[600], line[600];
    FILE *f;
    static const struct { const char *env, *key; } envs[] = {
        { "MVC2_LOBBY_NAME", "name" }, { "MVC2_LOBBY_PORT", "port" }, { "MVC2_LOBBY_MAX", "max_players" },
        { "MVC2_LOBBY_STREAKCAP", "streak_cap" }, { "MVC2_LOBBY_SELECT", "select_secs" }, { "MVC2_LOBBY_MOTD", "motd" },
        { "MVC2_LOBBY_WEB_PORT", "web_port" }, { "MVC2_LOBBY_WEB_ACCESS", "web_access" },
    };
    settings_defaults();
    path_of(p, sizeof p, "lobby.ini");
    f = fopen(p, "r");
    if (!f) {                               /* first run: the environment's settings, then saved */
        size_t i;
        for (i = 0; i < sizeof envs / sizeof envs[0]; i++)
            if (getenv(envs[i].env)) setting_set(envs[i].key, getenv(envs[i].env));
        settings_save();
        logf_("first run: settings written to %s", p);
        return;
    }
    while (fgets(line, sizeof line, f)) {
        char *eq = strchr(line, '='), *nl;
        if (line[0] == '#' || !eq) continue;
        if ((nl = strpbrk(line, "\r\n")) != NULL) *nl = 0;
        *eq = 0;
        setting_set(line, eq + 1);
    }
    fclose(f);
}

typedef struct { char install[40], ip[64]; long long until; char reason[128]; char name[32], by[33]; } Ban;   /* until: unix time, 0 = for good */
static Ban g_bans[256];
static int g_nbans;

static void bans_save(void)
{
    char p[600];
    FILE *f;
    int i;
    path_of(p, sizeof p, "bans.txt");
    f = fopen(p, "w");
    if (!f) return;
    fprintf(f, "# install ID, IP address, until (unix time, 0 = for good), reason, name, banned by; tab separated\n");
    for (i = 0; i < g_nbans; i++)
        fprintf(f, "%s\t%s\t%lld\t%s\t%s\t%s\n", g_bans[i].install, g_bans[i].ip, g_bans[i].until, g_bans[i].reason, g_bans[i].name, g_bans[i].by);
    fclose(f);
}

static void bans_load(void)
{
    char p[600], line[512];
    FILE *f;
    path_of(p, sizeof p, "bans.txt");
    g_nbans = 0;
    if (!(f = fopen(p, "r"))) return;
    while (fgets(line, sizeof line, f) && g_nbans < (int)(sizeof g_bans / sizeof g_bans[0])) {
        char *fld[6], *q = line, *nl;
        int n = 0;
        if (line[0] == '#') continue;
        if ((nl = strpbrk(line, "\r\n")) != NULL) *nl = 0;
        while (n < 6) { fld[n++] = q; q = strchr(q, '\t'); if (!q) break; *q++ = 0; }
        if (n < 3) continue;
        snprintf(g_bans[g_nbans].install, sizeof g_bans[0].install, "%s", fld[0]);
        snprintf(g_bans[g_nbans].ip, sizeof g_bans[0].ip, "%s", fld[1]);
        g_bans[g_nbans].until = atoll(fld[2]);
        snprintf(g_bans[g_nbans].reason, sizeof g_bans[0].reason, "%s", n > 3 ? fld[3] : "");
        snprintf(g_bans[g_nbans].name, sizeof g_bans[0].name, "%s", n > 4 ? fld[4] : "");
        snprintf(g_bans[g_nbans].by, sizeof g_bans[0].by, "%s", n > 5 ? fld[5] : "");
        g_nbans++;
    }
    fclose(f);
}

static const Ban *ban_find(const char *install, const char *ip)
{
    int i;
    long long t = (long long)time(NULL);
    for (i = 0; i < g_nbans; i++) {
        if (g_bans[i].until && g_bans[i].until < t) continue;
        if ((install && *install && !strcmp(g_bans[i].install, install)) || (ip && *ip && !strcmp(g_bans[i].ip, ip))) return &g_bans[i];
    }
    return NULL;
}

/* The action log: who did what, for the operator. */
static void action_log(const char *by, const char *fmt, ...)
{
    char p[600], msg[512], t[32];
    FILE *f;
    va_list ap;
    time_t tt = time(NULL);
    va_start(ap, fmt);
    vsnprintf(msg, sizeof msg, fmt, ap);
    va_end(ap);
    strftime(t, sizeof t, "%Y-%m-%d %H:%M:%S", localtime(&tt));
    logf_("[%s] %s", by, msg);
    web_log_add(t, by, msg);
    path_of(p, sizeof p, "actions.log");
    if ((f = fopen(p, "a")) != NULL) { fprintf(f, "%s\t%s\t%s\n", t, by, msg); fclose(f); }
}

/* ---------------------------------------------------------------------------------------------------------------- */
/* clients, the room, the line, the match */

typedef struct {
    int used;
    sock_t s;
    int num;                 /* this person's number in the room, shown to others; 0 until the hello is accepted */
    char ip[64];
    char install[40];
    char name[NAME_LEN + 1];
    int netport;             /* the UDP port its game hosts on */
    Buf in, out;
    uint64_t t_conn, t_rx, t_ping;  /* t_ping: when the last ping went */
    int ping_wait;                   /* that ping is not answered yet */
    uint8_t ping_tok[8];
    int ping_ms;
    int pings[8], npings;            /* the last ones (a lost or very late one counts as 2000) */
    int weak;                        /* its connection is slow or unsteady (ping_note): shown beside its name */
    int slow_pc;                     /* its game cannot hold 60 frames a second (it says so, 'S' perf=1): the same */
    int streak;
    int muted;
    uint64_t chat_t[CHAT_BURST_MAX];   /* when its last lines came, the newest last (the chat_burst setting) */
    char chat_last[CHAT_LEN + 1];      /* its last line and when (chat_repeat_secs) */
    uint64_t chat_last_t;
    int strikes;                       /* lines refused since strike_t (chat_strikes within a minute: a mute) */
    uint64_t strike_t, mute_until;     /* mute_until: muted for spamming until then (the operator's mute is muted) */
    uint32_t h_match;                  /* its game's state against player 1's (on_hash): the match, */
    int h_bad, h_said;                 /* differs now; lines said about it */
    int problems;                      /* lines it sent about crashes (on_problem) */
    int closing;             /* send what is queued, then close */
    char token[33];          /* lets its game come back after a restart (the hello's resume=) */
    int away;                /* its connection dropped: kept for RESUME_MS (no socket) */
    uint64_t t_away;
    char buttons[10];        /* its Button Config (9 hex digits); empty: the game's defaults */
    int bot;                 /* one of the room's bots (lobby_bots.c) */
    char ver[16], sys[16];   /* its game's version and system, as it says (none up to 1.1.2) */
    int bot_told;            /* it was told how to ask for a bot (bots_ask) */
    char bname[NAME_LEN + 1];  /* the name it is kept under: the one asked for (without a clash number) */
} Client;

static Client g_c[MAX_CONN];
static int g_next_num = 1;
static char g_room_build[80];    /* the build in use: the setting, or the first person's */

static int g_line[MAX_CONN];     /* numbers, first in line first */
static int g_nline;
static int g_champ;              /* the winner waiting to play the next in line, 0 if none */
static uint64_t g_champ_until;   /* until then they may still leave the queue: the next match waits (winner_secs) */
static int g_champ_side;         /* 0: player 1 (host), 1: player 2 */
static int g_dirty;              /* the room changed: send everyone the room again */

enum { MS_NONE, MS_STARTING, MS_RUNNING };
/* How one game of a match finds the connection, from its reports every 5 s of a fight (after 1.1.2; lobby_net.c). */
typedef struct {
    int n;                                   /* reports */
    int ping, loss, delay, fps, slow;        /* the last one's: ms; in 1000; tenths of a frame; tenths; % of its frames late */
    int ptop;                                /* the highest ping of the match */
    long long s_ping, s_loss, s_delay, s_late, s_fps, s_slow, frames, held, rb, redone;
    int pad_off, pad_secs;                   /* its player's buttons do nothing: 1 the chat has them, 2 another window; for how long in all */
    uint64_t pad_t;
} NetQ;
#define NQ_N 9                               /* the numbers kept of a match's, for each side (net_sums) */

typedef struct {
    uint32_t id;
    int state;
    int num[2];               /* side 0 = player 1 (hosts), side 1 = player 2 */
    char name[2][NAME_LEN + 1], install[2][40];
    int bot[2];               /* one of the room's bots */
    int running[2];           /* the player's game reported it is in the match */
    int reported[2], winner[2];
    char *report[2];
    int p2p_ping;
    uint64_t t_start, t_report, t_fight;   /* t_fight: both games said the fight is on */
    uint64_t t_lost;          /* a game said it hears no more from the other one (net=lost) */
    Buf inputs;               /* the match's frames so far, for spectators who join late */
    uint32_t frames;
    uint16_t frame_bytes;
    struct sockaddr_in6 udp[2];   /* each player's netplay socket as this server sees it (registered over UDP) */
    int udp_known[2];
    uint64_t relayed[2];      /* bytes relayed from each side */
    int relay_capped[2];      /* a side sent more than RELAY_BPS (said once in the log) */
    /* how the two games get connected (lobby_net.c) */
    uint32_t regs[2], relayed_n[2];   /* registrations over UDP, and packets relayed, from each side */
    uint64_t t_known[2], t_reg[2];    /* the first and the last registration */
    int link, why, net_said;  /* NL_*; NW_* * 2 + side while they are not connected; the players were told */
    int rp[2], rp_addr[2], rp_refused[2];   /* what each game says: 1 waiting, 2 connected; it hears the server; NW_* */
    char ver[2][64];
    NetQ q[2];
    int stage;                /* the stage, 0-16 */
    int rules;                /* arcade_rules as the match started: a late spectator gets the same */
    char buttons[2][10];      /* each seat's Button Config, fixed at the start (spectators who join later get the same) */
} Match;
static Match g_m;

/* how the server is used (lobby_usage.c) */
static void usage_join(const Client *c);
static void usage_leave(const Client *c);
static void usage_ping(const Client *c, int ms);
static void usage_match_ping(int ms);
static void usage_match_start(void);
static void net_far(void);                                             /* lobby_net.c, as the next three */
static void net_quality(int side, const char *text);
static void net_sums(const NetQ *q, int v[NQ_N]);
static void net_cause(const int *a, const int *b, const char *p1, const char *p2, char *out, size_t n);
static void usage_match_end(int winner_side, const char *result);
static const char *net_version(const Client *c);     /* lobby_net.c */
static void net_report(int side, const char *text);
static void net_look(void);
static void net_end(void);
static void net_text(int why, const char *p1, const char *p2, char *out, size_t n);

/* from: the sender's number, 0 for the room itself; admin: an operator's message (the web UI's Chat, the console's say),
 * shown as "Admin" in its own colour. */
typedef struct { uint32_t id; int from; char name[NAME_LEN + 1]; char text[CHAT_LEN + 1]; long long when; int deleted, admin; } ChatLine;
static ChatLine g_chat[CHAT_KEEP];
static int g_nchat, g_chat_pos;
static uint32_t g_chat_seq;

static Client *by_num(int num)
{
    int i;
    if (num <= 0) return NULL;
    for (i = 0; i < MAX_CONN; i++) if (g_c[i].used && g_c[i].num == num) return &g_c[i];
    return NULL;
}

static int room_count(void)
{
    int i, n = 0;
    for (i = 0; i < MAX_CONN; i++) if (g_c[i].used && g_c[i].num && !g_c[i].closing) n++;
    return n;
}

static void send_msg(Client *c, char type, const void *d, size_t n)
{
    if (c->away) return;
    uint8_t h[5];
    uint32_t len = (uint32_t)n + 1;
    if (!c->used) return;
    h[0] = (uint8_t)len; h[1] = (uint8_t)(len >> 8); h[2] = (uint8_t)(len >> 16); h[3] = (uint8_t)(len >> 24); h[4] = (uint8_t)type;
    buf_add(&c->out, h, 5);
    if (n) buf_add(&c->out, d, n);
}
static void send_text(Client *c, char type, const char *s) { send_msg(c, type, s, strlen(s)); }

static void send_all(char type, const void *d, size_t n, int except_num)
{
    int i;
    for (i = 0; i < MAX_CONN; i++)
        if (g_c[i].used && g_c[i].num && !g_c[i].closing && g_c[i].num != except_num) send_msg(&g_c[i], type, d, n);
}

static void chat_line_text(Buf *b, const ChatLine *l)
{
    char h[96];
    snprintf(h, sizeof h, "id=%u\nfrom=%d\n%sname=", l->id, l->from, l->admin ? "admin=1\n" : "");
    buf_add(b, h, strlen(h));
    buf_add(b, l->name, strlen(l->name));
    buf_add(b, "\ntext=", 6);
    buf_add(b, l->text, strlen(l->text));
}

/* A chat line from someone (from = their number), the server (from = 0) or an operator (admin), to everyone. */
static void chat_post_as(int from, const char *name, const char *text, int admin)
{
    ChatLine *l = &g_chat[g_chat_pos];
    Buf b = { 0 };
    l->id = ++g_chat_seq;
    l->from = from;
    l->when = (long long)time(NULL);
    l->deleted = 0;
    l->admin = admin;
    snprintf(l->name, sizeof l->name, "%s", name);
    snprintf(l->text, sizeof l->text, "%s", text);
    g_chat_pos = (g_chat_pos + 1) % CHAT_KEEP;
    if (g_nchat < CHAT_KEEP) g_nchat++;
    chat_line_text(&b, l);
    send_all('C', b.p, b.n, -1);
    buf_free(&b);
    logf_("chat %s: %s", from ? name : admin ? "[admin]" : "[server]", text);
}
static void chat_post(int from, const char *name, const char *text) { chat_post_as(from, name, text, 0); }
static void chat_admin(const char *text) { chat_post_as(0, "Admin", text, 1); }

/* Names kept for the room's own lines, so nobody can pass for them: Admin, Server (any case, spaces and brackets around). */
static int name_reserved(const char *name)
{
    static const char *const kept[] = { "admin", "server", "administrator", "moderator", "operator" };
    char t[NAME_LEN + 1];
    size_t i, n = 0;
    for (i = 0; name[i] && n < NAME_LEN; i++)
        if (isalnum((unsigned char)name[i])) t[n++] = (char)tolower((unsigned char)name[i]);
    t[n] = 0;
    for (i = 0; i < sizeof kept / sizeof kept[0]; i++) if (!strcmp(t, kept[i])) return 1;
    return 0;
}

static void server_say(const char *fmt, ...)
{
    char t[CHAT_LEN + 1];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(t, sizeof t, fmt, ap);
    va_end(ap);
    chat_post(0, "Server", t);
}

/* lobby_bots.c */
static int is_bot(int num);
static int bots_may_start(void);
static int bots_may_line(void);
static void bots_line(void);
static void bots_match_starts(void);
static int bots_asked(Client *c, const char *t);
static void bots_brain_send_all(void);
static void bots_match_over(int winner_side, const char *result);
static int bots_make_room(void);
static const char *bot_check(Client *c, const char *key, char *name, size_t n);
static void bot_brain_send(Client *c);
static void bots_other_build(void);
static void bot_wrong_build(const Client *c);
static void on_learned(Client *c, char *text);

static int line_pos(int num)
{
    int i;
    for (i = 0; i < g_nline; i++) if (g_line[i] == num) return i;
    return -1;
}
static void line_remove(int num)
{
    int i = line_pos(num);
    if (i < 0) return;
    memmove(&g_line[i], &g_line[i + 1], (size_t)(g_nline - i - 1) * sizeof g_line[0]);
    g_nline--;
    g_dirty = 1;
}
static void line_add(int num)
{
    if (line_pos(num) >= 0 || g_nline >= MAX_CONN) return;
    {   /* people stand before the bots */
        int i = g_nline;
        if (!is_bot(num)) while (i > 0 && is_bot(g_line[i - 1])) { g_line[i] = g_line[i - 1]; i--; }
        g_line[i] = num;
        g_nline++;
    }
    g_dirty = 1;
}
static int is_away(int num) { Client *c = by_num(num); return !c || c->away; }
static void line_front(int num)
{
    if (is_bot(num)) { line_add(num); return; }           /* people stand before the bots */
    if (line_pos(num) >= 0 || g_nline >= MAX_CONN) return;
    memmove(&g_line[1], &g_line[0], (size_t)g_nline * sizeof g_line[0]);
    g_line[0] = num;
    g_nline++;
    g_dirty = 1;
}
/* Those in line who are here. Someone whose connection dropped keeps their place, and is passed over until they are back. */
static int line_here(void)
{
    int i, n = 0;
    for (i = 0; i < g_nline; i++) n += !is_away(g_line[i]);
    return n;
}
static int line_pop(void)
{
    int i = 0, n;
    while (i + 1 < g_nline && is_away(g_line[i])) i++;
    n = g_line[i];
    memmove(&g_line[i], &g_line[i + 1], (size_t)(g_nline - i - 1) * sizeof g_line[0]);
    g_nline--;
    g_dirty = 1;
    return n;
}

static int in_match(int num) { return g_m.state != MS_NONE && (g_m.num[0] == num || g_m.num[1] == num); }

static void send_room(void)
{
    Buf b = { 0 };
    char t[256];
    int i, k;
    snprintf(t, sizeof t, "room=%s\nmax=%d\npaused=%d\nstreakcap=%d\nselect=%d\n", S.name, S.max_players, S.paused, S.streak_cap, S.select_secs);
    buf_add(&b, t, strlen(t));
    if (g_m.state != MS_NONE) snprintf(t, sizeof t, "match=%u %d %d %s\n", g_m.id, g_m.num[0], g_m.num[1], g_m.state == MS_RUNNING ? "running" : "starting");
    else snprintf(t, sizeof t, "match=0\n");
    buf_add(&b, t, strlen(t));
    if (g_m.state != MS_NONE && (g_m.q[0].n || g_m.q[1].n)) {
        const NetQ *a = &g_m.q[0], *c = &g_m.q[1];
        snprintf(t, sizeof t, "mnet=%d %d %d %d\n", a->ping > c->ping ? a->ping : c->ping, a->loss > c->loss ? a->loss : c->loss, a->delay, c->delay);
        buf_add(&b, t, strlen(t));
    }
    if (g_champ && g_champ_until > now_ms()) {        /* the winner is deciding: the seconds left */
        snprintf(t, sizeof t, "choose=%d\n", (int)((g_champ_until - now_ms() + 999) / 1000));
        buf_add(&b, t, strlen(t));
    }
    snprintf(t, sizeof t, "people=%d\n", room_count());
    buf_add(&b, t, strlen(t));
    buf_add(&b, "line=", 5);
    for (i = 0; i < g_nline; i++) { snprintf(t, sizeof t, i ? " %d" : "%d", g_line[i]); buf_add(&b, t, strlen(t)); }
    buf_add(&b, "\n", 1);
    for (i = 0, k = 0; i < MAX_CONN; i++) {
        Client *c = &g_c[i];
        char fl[8];
        int f = 0;
        if (!c->used || !c->num || c->closing) continue;
        if (++k > 32) continue;                    /* only the load test has more (test_unlimited) */
        if (in_match(c->num)) fl[f++] = 'P';
        if (g_champ == c->num) fl[f++] = 'W';
        if (c->muted || c->mute_until) fl[f++] = 'M';
        if (c->away) fl[f++] = 'A';
        if (c->slow_pc) fl[f++] = 'S';
        if (c->weak) fl[f++] = 'N';
        if (c->bot) fl[f++] = 'B';
        fl[f] = 0;
        snprintf(t, sizeof t, "p=%d\t%s\t%d\t%d\t%s\n", c->num, c->name, c->ping_ms, c->streak, fl);
        buf_add(&b, t, strlen(t));
    }
    send_all('L', b.p, b.n, -1);
    buf_free(&b);
    g_dirty = 0;
}

/* Closes a client now (its queued output is lost) or after its output is sent (graceful). */
static void client_close(Client *c, int graceful);

static void stats_record_match(int winner_side, const char *result);   /* lobby_stats.c */
static void board_send(Client *c);                                     /* lobby_stats.c: c NULL = everyone */
static int g_board_dirty = 1;

/* The match is over: winner_side 0 or 1, or -1 when it does not count. */
/* The match just over: its host's game still plays the finish (the KO, the win pose, the tally) and sends its inputs;
 * they go on to the spectators for a while, so they see the finish too (the next match may be on already). */
static uint32_t g_fin_id;
static int      g_fin_host;
static uint64_t g_fin_until;
static struct sockaddr_in6 g_fin_udp[2];   /* and, relayed, the two games go on being relayed to each other for it */
static int      g_fin_known;

/* A match without a winner that is played again: a draw, or two games that lost each other. The same two play again at
 * once; the second time in a row both go to the back of the line; the third time (nobody at the pads?) they have to get
 * in line themselves. */
static int g_again[2], g_nagain;
static void match_again(int draw)
{
    int k, n, bot = g_m.bot[0] || g_m.bot[1];
    const char *what = draw ? "%s and %s draw%s" : "The games of %s and %s lost each other%s";
    if (g_again[0] + g_again[1] != g_m.num[0] + g_m.num[1] || (g_again[0] != g_m.num[0] && g_again[0] != g_m.num[1])) g_nagain = 0;
    for (k = 0; k < 2; k++) g_again[k] = g_m.num[k];
    n = ++g_nagain;
    for (k = 1; k >= 0 && n == 1; k--) if (by_num(g_m.num[k])) line_front(g_m.num[k]);
    for (k = 0; k < 2 && n == 2; k++) if (by_num(g_m.num[k])) line_add(g_m.num[k]);
    server_say(what, g_m.name[0], g_m.name[1], n >= 3 ? " again: get ready again to play on" : n == 2 ? " again: both go to the back of the line"
                                               : bot ? "" : ": they play again");
    if (n >= 3) g_nagain = 0;
}

static void match_end(int winner_side, const char *result)
{
    int again = !strcmp(result, "draw") || !strcmp(result, "void-connection");
    char t[256];
    int k;
    net_end();
    usage_match_end(winner_side, result);
    bots_match_over(winner_side, result);
    g_fin_id = g_m.id;
    g_fin_host = g_m.num[0];
    g_fin_until = now_ms() + 30000;
    g_fin_known = g_m.udp_known[0] && g_m.udp_known[1] && (g_m.relayed[0] || g_m.relayed[1]);
    memcpy(g_fin_udp, g_m.udp, sizeof g_fin_udp);
    snprintf(t, sizeof t, "match=%u\nwinner=%d\nresult=%s\np1=%s\np2=%s", g_m.id, winner_side + 1, result, g_m.name[0], g_m.name[1]);
    if (!strcmp(result, "ok") || !strcmp(result, "draw")) {   /* how it was won (the players' games say the same): ko or time, each team's life % */
        const char *rp = g_m.report[0] ? g_m.report[0] : g_m.report[1];
        char how[8], l1[8], l2[8];
        if (rp && kv_get(rp, "how", how, sizeof how) && kv_get(rp, "life1", l1, sizeof l1) && kv_get(rp, "life2", l2, sizeof l2))
            snprintf(t + strlen(t), sizeof t - strlen(t), "\nhow=%s\nlife1=%d\nlife2=%d", how, atoi(l1), atoi(l2));
    }
    send_all('X', t, strlen(t), -1);
    logf_("match %u ends: %s, winner %s", g_m.id, result, winner_side >= 0 ? g_m.name[winner_side] : "none");
    if (g_m.relayed[0] || g_m.relayed[1])
        logf_("match %u: relayed %llu and %llu KB", g_m.id, (unsigned long long)(g_m.relayed[0] / 1024), (unsigned long long)(g_m.relayed[1] / 1024));
    g_champ = 0;
    if (!again) g_nagain = 0;
    if (winner_side >= 0) {
        Client *w = by_num(g_m.num[winner_side]), *l = by_num(g_m.num[!winner_side]);
        if (S.bots_ranked || (!g_m.bot[0] && !g_m.bot[1])) stats_record_match(winner_side, result);
        server_say("%s beats %s%s", g_m.name[winner_side], g_m.name[!winner_side], strcmp(result, "ok") ? " (the other player left)" : "");
        if (l) l->streak = 0;
        if (w) {
            w->streak++;
            if (S.streak_cap && w->streak >= S.streak_cap) {     /* the cap: to the back of the line, no Ready needed */
                server_say("%s reached the win-streak cap (%d) and goes to the back of the line", w->name, S.streak_cap);
                w->streak = 0;
                line_add(w->num);
            } else {
                g_champ = w->num;
                g_champ_until = w->bot ? 0 : now_ms() + (uint64_t)S.winner_secs * 1000u;
                g_champ_side = winner_side;
            }
        }
    } else {
        if (again) match_again(!strcmp(result, "draw"));
        else if (!strcmp(result, "void-no-start")) server_say("Match %u does not count: %s", g_m.id, g_m.why ? "the two games could not connect" : "the fight did not start in time");
        else if (strcmp(result, "void-left-early") && strcmp(result, "void-bots")) server_say("Match %u does not count (%s)", g_m.id, result);
    }
    for (k = 0; k < 2; k++) { free(g_m.report[k]); g_m.report[k] = NULL; }
    for (k = 0; k < 2; k++) { Client *c = by_num(g_m.num[k]); if (c) c->slow_pc = 0; }   /* measured in a match only */
    buf_free(&g_m.inputs);
    memset(&g_m, 0, sizeof g_m);
    g_dirty = 1;
    g_board_dirty = 1;
    board_send(NULL);
}

/* This match's stage from the stages setting; with none set, any stage the room's games have (every one with unlocks
 * on, else the game's first nine). The game's own pick is no good here: each match is a newly started game, so it came
 * out the same every time. */
static int stage_draw(void)
{
    int list[NSTAGES], n = 0, i;
    const char *q = S.stages;
    while (*q && n < NSTAGES) {
        char *e;
        long st = strtol(q, &e, 10);
        if (e == q) { q++; continue; }
        if (st >= 0 && st < NSTAGES) list[n++] = (int)st;
        q = e;
    }
    if (!n)
        for (i = 0; i < NSTAGES; i++)
            if ((S.unlock_all ? STAGES_ALL : STAGES_BASE) >> i & 1) list[n++] = i;
    {
        static uint64_t r;
        if (!r) r = now_ms() * 6364136223846793005ull + 1442695040888963407ull;
        r = r * 6364136223846793005ull + 1442695040888963407ull;
        return list[(int)((r >> 33) % (uint64_t)n)];
    }
}

/* Tells a spectator about the match on ('V'); with catchup, also the match's inputs so far, in chunks of a minute. */
static void send_view(Client *c, int catchup)
{
    char t[512];
    uint32_t f = 0;
    snprintf(t, sizeof t, "match=%u\np1=%s\np2=%s\nside1=%d\nside2=%d\nunlock=%d\nrules=%d\nstage=%d\npause=%d\nb1=%s\nb2=%s", g_m.id, g_m.name[0], g_m.name[1], g_m.num[0],
             g_m.num[1], S.unlock_all, g_m.rules, g_m.stage, S.pause_secs, g_m.buttons[0], g_m.buttons[1]);
    send_text(c, 'V', t);
    while (catchup && f < g_m.frames) {
        uint32_t cnt = g_m.frames - f > 3600 ? 3600 : g_m.frames - f;
        uint8_t h[12];
        Buf m = { 0 };
        h[0] = (uint8_t)g_m.id; h[1] = (uint8_t)(g_m.id >> 8); h[2] = (uint8_t)(g_m.id >> 16); h[3] = (uint8_t)(g_m.id >> 24);
        h[4] = (uint8_t)f; h[5] = (uint8_t)(f >> 8); h[6] = (uint8_t)(f >> 16); h[7] = (uint8_t)(f >> 24);
        h[8] = (uint8_t)cnt; h[9] = (uint8_t)(cnt >> 8); h[10] = (uint8_t)g_m.frame_bytes; h[11] = (uint8_t)(g_m.frame_bytes >> 8);
        buf_add(&m, h, 12);
        buf_add(&m, g_m.inputs.p + (size_t)f * g_m.frame_bytes, (size_t)cnt * g_m.frame_bytes);
        send_msg(c, 'I', m.p, m.n);
        buf_free(&m);
        f += cnt;
    }
}

static void match_try_start(void)
{
    Client *pc[2];
    int side_of_new, k;
    char t[512];
    if (g_m.state != MS_NONE || S.paused) return;
    if (g_champ && !by_num(g_champ)) g_champ = 0;
    if (g_champ && is_away(g_champ)) {                 /* the winner's connection dropped: two others can play meanwhile */
        if (now_ms() - by_num(g_champ)->t_away < 5000 || line_here() < 2) return;
        k = g_champ;
        g_champ = 0;
        line_front(k);
    }
    if (line_here() < (g_champ ? 1 : 2) || !bots_may_start() || line_here() < (g_champ ? 1 : 2)) return;
    if (g_champ && now_ms() < g_champ_until) return;   /* the winner is deciding: leave ('U') or play on now ('R') */
    memset(&g_m, 0, sizeof g_m);
    if (g_champ) {                                   /* the winner keeps its side; the next in line takes the other */
        g_m.num[g_champ_side] = g_champ;
        side_of_new = !g_champ_side;
        g_m.num[side_of_new] = line_pop();
    } else {
        g_m.num[0] = line_pop();
        g_m.num[1] = line_pop();
    }
    g_champ = 0;
    for (k = 0; k < 2; k++) {
        pc[k] = by_num(g_m.num[k]);
        if (!pc[k]) { memset(&g_m, 0, sizeof g_m); return; }   /* left the room; can't happen: leaving takes them out of the line */
        snprintf(g_m.name[k], sizeof g_m.name[k], "%s", pc[k]->name);
        snprintf(g_m.install[k], sizeof g_m.install[k], "%s", pc[k]->install);
        g_m.bot[k] = pc[k]->bot;
        snprintf(g_m.ver[k], sizeof g_m.ver[k], "%s", net_version(pc[k]));
        snprintf(g_m.buttons[k], sizeof g_m.buttons[k], "%s", pc[k]->buttons[0] ? pc[k]->buttons : BUTTONS_DEFAULT);
    }
    g_m.id = ++S.match_seq;
    bots_match_starts();
    g_m.stage = stage_draw();
    settings_save();
    g_m.state = MS_STARTING;
    g_m.t_start = now_ms();
    g_m.rules = S.arcade_rules;
    usage_match_start();
    net_far();
    for (k = 0; k < 2; k++) {
        if (k == 0)
            snprintf(t, sizeof t, "match=%u\nside=1\nrole=host\nport=%d\nselect=%d\nunlock=%d\nrules=%d\nauto=%d\np1=%s\np2=%s\nstage=%d\npause=%d\nb1=%s\nb2=%s", g_m.id, pc[0]->netport, S.select_secs, S.unlock_all, g_m.rules, S.auto_versus, g_m.name[0], g_m.name[1], g_m.stage, S.pause_secs, g_m.buttons[0], g_m.buttons[1]);
        else
            snprintf(t, sizeof t, "match=%u\nside=2\nrole=join\npeer=%s:%d\nselect=%d\nunlock=%d\nrules=%d\nauto=%d\np1=%s\np2=%s\nstage=%d\npause=%d\nb1=%s\nb2=%s", g_m.id, pc[0]->ip, pc[0]->netport, S.select_secs, S.unlock_all, g_m.rules, S.auto_versus, g_m.name[0], g_m.name[1], g_m.stage, S.pause_secs, g_m.buttons[0], g_m.buttons[1]);
        send_text(pc[k], 'G', t);
    }
    for (k = 0; k < MAX_CONN; k++)
        if (g_c[k].used && g_c[k].num && !g_c[k].closing && !in_match(g_c[k].num)) send_view(&g_c[k], 0);
    server_say("Match %u: %s vs %s", g_m.id, g_m.name[0], g_m.name[1]);
    g_dirty = 1;
    board_send(NULL);
}

/* A player left before the fight, or early in it (early_leave_secs): nobody wins or loses. The other player keeps their
 * place, side and streak, and plays the next in line. */
static void match_left_early(int side)
{
    int stay = g_m.num[!side], stay_side = !side;
    server_say("%s left early: match %u does not count", g_m.name[side], g_m.id);
    match_end(-1, "void-left-early");
    if (by_num(stay)) { g_champ = stay; g_champ_side = stay_side; g_champ_until = 0; }
}

/* Players who are gone, without waiting for their connection's resume_secs or the match's own limits. Before the fight:
 * someone away for AWAY_START_MS. In it: a game that heard nothing from the other one for 15 s goes on alone and says so
 * (net=lost), so the match cannot be finished; whose connection here is gone too has left. The server notices a dead
 * connection later than the games do, so it waits LOST_MS for that; with both still here it is nobody's fault. */
#define AWAY_START_MS 15000
#define LOST_MS 8000
static void match_lost_tick(void)
{
    int k;
    for (k = 0; k < 2 && g_m.state == MS_STARTING; k++) {
        Client *c = by_num(g_m.num[k]);
        if (c && c->away && now_ms() - c->t_away > AWAY_START_MS) { match_left_early(k); return; }
    }
    if (g_m.state == MS_NONE || !g_m.t_lost) return;
    for (k = 0; k < 2; k++) {
        Client *c = by_num(g_m.num[k]);
        if (c && !c->away) continue;
        logf_("match %u: %s's game and connection are gone", g_m.id, g_m.name[k]);
        if (g_m.state != MS_RUNNING || (c ? c->t_away : now_ms()) < g_m.t_fight + (uint64_t)S.early_leave_secs * 1000u) match_left_early(k);
        else match_end(!k, "forfeit");
        return;
    }
    if (now_ms() - g_m.t_lost > LOST_MS) match_end(-1, "void-connection");
}

/* Someone leaves the room (disconnect, kick, ban): out of the line, and a match they are in is lost, unless it had
 * hardly begun. For a dropped connection what counts is when it dropped, not when the server stopped waiting for it. */
static void room_leave(Client *c, const char *why)
{
    if (!c->num) return;
    line_remove(c->num);
    if (g_champ == c->num) g_champ = 0;
    if (in_match(c->num)) {
        int side = g_m.num[0] == c->num ? 0 : 1;
        uint64_t t = c->away ? c->t_away : now_ms();
        if (g_m.state != MS_RUNNING || t < g_m.t_fight + (uint64_t)S.early_leave_secs * 1000u) match_left_early(side);
        else match_end(!side, "forfeit");
    }
    if (why && !c->bot) server_say("%s left (%s)", c->name, why);
    usage_leave(c);
    c->num = 0;
    g_dirty = 1;
}

static void client_close(Client *c, int graceful)
{
    if (!c->used) return;
    if (graceful && c->out.n && !c->away) { c->closing = 1; return; }
    if (!c->away) sock_close(c->s);
    buf_free(&c->in);
    buf_free(&c->out);
    memset(c, 0, sizeof *c);
}

/* The connection dropped (or went quiet): someone in the room is kept as away for RESUME_MS, in line and in a match,
 * so their game can restart (each match starts fresh games) or reconnect. Anyone else is closed. */
static void client_drop(Client *c, const char *why)
{
    if (!c->num || c->closing || c->away) { room_leave(c, why); client_close(c, 0); return; }
    sock_close(c->s);
    buf_free(&c->in);
    buf_free(&c->out);
    c->away = 1;
    c->t_away = now_ms();
    c->ping_wait = 0;
    c->npings = c->weak = c->slow_pc = 0;
    logf_("%s's connection dropped (%s): keeping their place for %d s", c->name, why, S.resume_secs);
    g_dirty = 1;
}

static void refuse(Client *c, const char *why)
{
    send_text(c, 'E', why);
    logf_("refused %s (%s): %s", c->ip, c->name[0] ? c->name : "?", why);
    client_close(c, 1);
}

/* ---------------------------------------------------------------------------------------------------------------- */
/* actions: the console now, the web UI later (by = who, for the action log) */

static int act_kick(int num, const char *reason, const char *by)
{
    Client *c = by_num(num);
    if (!c) return 0;
    action_log(by, "kicked %s (%s)%s%s", c->name, c->install, reason && *reason ? ": " : "", reason ? reason : "");
    send_text(c, 'K', reason && *reason ? reason : "kicked");
    room_leave(c, "kicked");
    client_close(c, 1);
    return 1;
}

static int act_ban(int num, long minutes, const char *reason, const char *by)
{
    Client *c = by_num(num);
    Ban *b;
    if (!c || g_nbans >= (int)(sizeof g_bans / sizeof g_bans[0])) return 0;
    b = &g_bans[g_nbans++];
    snprintf(b->install, sizeof b->install, "%s", c->install);
    snprintf(b->ip, sizeof b->ip, "%s", c->ip);
    b->until = minutes > 0 ? (long long)time(NULL) + (long long)minutes * 60 : 0;
    snprintf(b->reason, sizeof b->reason, "%s", reason ? reason : "");
    clean_text(b->reason, sizeof b->reason);
    snprintf(b->name, sizeof b->name, "%s", c->name);
    snprintf(b->by, sizeof b->by, "%s", by);
    bans_save();
    action_log(by, "banned %s (%s, %s) %s%s%s", c->name, c->install, c->ip, minutes > 0 ? "for a while" : "for good",
               reason && *reason ? ": " : "", reason ? reason : "");
    send_text(c, 'K', reason && *reason ? reason : "banned");
    room_leave(c, "banned");
    client_close(c, 1);
    return 1;
}

static int act_unban(const char *key, const char *by)
{
    int i, n = 0;
    for (i = 0; i < g_nbans; ) {
        if (!strcmp(g_bans[i].install, key) || !strcmp(g_bans[i].ip, key)) {
            action_log(by, "unbanned %s (%s)", g_bans[i].install, g_bans[i].ip);
            g_bans[i] = g_bans[--g_nbans];
            n++;
        } else i++;
    }
    if (n) bans_save();
    return n;
}

static int act_mute(int num, int on, const char *by)
{
    Client *c = by_num(num);
    if (!c) return 0;
    c->muted = on;
    if (!on) c->mute_until = 0;                         /* an unmute ends a spam mute too */
    action_log(by, "%s %s (%s)", on ? "muted" : "unmuted", c->name, c->install);
    g_dirty = 1;
    return 1;
}

/* Moves someone in the line to a position (0 = first), or puts them in it there. */
static int act_line_move(int num, int pos, const char *by)
{
    Client *c = by_num(num);
    int i;
    if (!c || in_match(num) || g_champ == num) return 0;
    line_remove(num);
    pos = clampi(pos, 0, g_nline);
    for (i = g_nline; i > pos; i--) g_line[i] = g_line[i - 1];
    g_line[pos] = num;
    g_nline++;
    action_log(by, "moved %s to place %d in the line", c->name, pos + 1);
    server_say("%s moved %s to place %d in the line", by, c->name, pos + 1);
    g_dirty = 1;
    return 1;
}

static int act_line_out(int num, const char *by)
{
    Client *c = by_num(num);
    if (!c || line_pos(num) < 0) return 0;
    line_remove(num);
    action_log(by, "took %s out of the line", c->name);
    server_say("%s took %s out of the line", by, c->name);
    return 1;
}

static void act_pause(int on, const char *by)
{
    S.paused = on;
    settings_save();
    action_log(by, on ? "paused the line" : "resumed the line");
    server_say(on ? "The line is paused: no new match starts until it resumes" : "The line resumed");
    g_dirty = 1;
}

static int act_set(const char *k, const char *v, const char *by)
{
    if (!strcmp(k, "match_seq") || !strcmp(k, "paused") || !setting_set(k, v)) return 0;
    settings_save();
    action_log(by, "set %s to %s", k, v);
    if (!strcmp(k, "bots_chars")) bots_brain_send_all();
    g_dirty = 1;
    return 1;
}

static int act_delmsg(uint32_t id, const char *by)
{
    int k;
    for (k = 0; k < g_nchat; k++) {
        ChatLine *l = &g_chat[(g_chat_pos - g_nchat + k + CHAT_KEEP) % CHAT_KEEP];
        char t[32];
        if (l->id != id || l->deleted) continue;
        action_log(by, "removed a chat message from %s: %s", l->name, l->text);
        l->deleted = 1;
        snprintf(t, sizeof t, "id=%u", id);
        send_all('D', t, strlen(t), -1);
        return 1;
    }
    return 0;
}

static void act_void(const char *by)
{
    if (g_m.state == MS_NONE) return;
    action_log(by, "voided match %u (%s vs %s)", g_m.id, g_m.name[0], g_m.name[1]);
    match_end(-1, "void-by-moderator");
}

/* ---------------------------------------------------------------------------------------------------------------- */
/* messages from clients */

/* The welcome, the recent chat, and the match on (to watch from its start). */
static void send_welcome(Client *c, int motd)
{
    char t[600];
    Buf b = { 0 };
    int k;
    snprintf(t, sizeof t, "proto=%d\nyou=%d\nroom=%s\nmax=%d\nbuild=%s\nname=%s\ntoken=%s\nunlock=%d", PROTO, c->num, S.name,
             S.max_players, g_room_build, c->name, c->token, S.unlock_all);
    send_text(c, 'W', t);
    for (k = 0; k < g_nchat; k++) {
        const ChatLine *l = &g_chat[(g_chat_pos - g_nchat + k + CHAT_KEEP) % CHAT_KEEP];
        if (l->deleted) continue;
        b.n = 0;
        chat_line_text(&b, l);
        send_msg(c, 'C', b.p, b.n);
    }
    if (motd && S.motd[0]) {
        ChatLine l;
        memset(&l, 0, sizeof l);
        snprintf(l.name, sizeof l.name, "Server");
        snprintf(l.text, sizeof l.text, "%s", S.motd);
        b.n = 0;
        chat_line_text(&b, &l);
        send_msg(c, 'C', b.p, b.n);
    }
    buf_free(&b);
    board_send(c);
    if (g_m.state != MS_NONE && !in_match(c->num)) send_view(c, 1);
}

/* ---- Button Configs: the newest per name, in buttons.txt ("name<TAB>config<TAB>unix time" per line) ------------------- */
typedef struct { char name[NAME_LEN + 1]; char b[10]; long long t; } BtnRow;
static BtnRow *g_btn;
static int g_nbtn = -1, g_btn_cap;

static int buttons_ok(const char *s)
{
    int i;
    if (!s || strlen(s) != 9) return 0;
    for (i = 0; i < 9; i++) {
        int c = tolower((unsigned char)s[i]), v = c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1;
        if (v < 0 || v > (i < 8 ? 11 : 1)) return 0;
    }
    return 1;
}

static void buttons_load(void)
{
    char path[600], line[200];
    FILE *f;
    if (g_nbtn >= 0) return;
    g_nbtn = 0;
    path_of(path, sizeof path, "buttons.txt");
    if (!(f = fopen(path, "r"))) return;
    while (fgets(line, sizeof line, f)) {
        char *a = strchr(line, '\t'), *b = a ? strchr(a + 1, '\t') : NULL;
        BtnRow r;
        if (!b) continue;
        *a = 0; *b = 0;
        memset(&r, 0, sizeof r);
        snprintf(r.name, sizeof r.name, "%s", line);
        snprintf(r.b, sizeof r.b, "%s", a + 1);
        r.t = atoll(b + 1);
        if (!r.name[0] || !buttons_ok(r.b)) continue;
        if (g_nbtn == g_btn_cap) {
            BtnRow *n = (BtnRow *)realloc(g_btn, sizeof *g_btn * (size_t)(g_btn_cap ? g_btn_cap * 2 : 64));
            if (!n) break;
            g_btn = n; g_btn_cap = g_btn_cap ? g_btn_cap * 2 : 64;
        }
        g_btn[g_nbtn++] = r;
    }
    fclose(f);
}

static int strcasecmp_(const char *a, const char *b)
{
    for (; *a && tolower((unsigned char)*a) == tolower((unsigned char)*b); a++, b++) {}
    return tolower((unsigned char)*a) - tolower((unsigned char)*b);
}

static BtnRow *buttons_find(const char *name)
{
    int i;
    buttons_load();
    for (i = 0; i < g_nbtn; i++) if (!strcasecmp_(g_btn[i].name, name)) return &g_btn[i];
    return NULL;
}

static void buttons_store(const char *name, const char *b, long long t)
{
    BtnRow *r = buttons_find(name);
    char path[600], tmp[620];
    FILE *f;
    int i;
    if (!r) {
        if (g_nbtn == g_btn_cap) {
            BtnRow *n = (BtnRow *)realloc(g_btn, sizeof *g_btn * (size_t)(g_btn_cap ? g_btn_cap * 2 : 64));
            if (!n) return;
            g_btn = n; g_btn_cap = g_btn_cap ? g_btn_cap * 2 : 64;
        }
        r = &g_btn[g_nbtn++];
        memset(r, 0, sizeof *r);
        snprintf(r->name, sizeof r->name, "%s", name);
    }
    snprintf(r->b, sizeof r->b, "%s", b);
    r->t = t;
    path_of(path, sizeof path, "buttons.txt");
    snprintf(tmp, sizeof tmp, "%s.tmp", path);
    if (!(f = fopen(tmp, "w"))) return;
    for (i = 0; i < g_nbtn; i++) fprintf(f, "%s\t%s\t%lld\n", g_btn[i].name, g_btn[i].b, g_btn[i].t);
    fclose(f);
    remove(path);
    rename(tmp, path);
}

/* The hello's Button Config (name: the name the player asked for, before a clash number). The newer of the player's and
 * the server's is the one: a newer one here goes back to the player's game ('T'). */
static void buttons_hello(Client *c, const char *text, const char *name)
{
    char b[16], v[32];
    long long t = kv_get(text, "buttons_t", v, sizeof v) ? atoll(v) : 0;
    BtnRow *r;
    int have = kv_get(text, "buttons", b, sizeof b) != NULL;
    c->buttons[0] = 0;
    c->bname[0] = 0;
    if (have && !strcmp(b, "-")) return;                       /* a bot: the defaults */
    snprintf(c->bname, sizeof c->bname, "%s", name);
    have = have && buttons_ok(b);
    r = buttons_find(name);
    if (r && (!have || r->t > t)) {
        char m[64];
        snprintf(c->buttons, sizeof c->buttons, "%s", r->b);
        if (!have || strcmp(r->b, b)) {
            snprintf(m, sizeof m, "buttons=%s\nbuttons_t=%lld", r->b, r->t);
            send_text(c, 'T', m);
        }
    } else if (have) {
        snprintf(c->buttons, sizeof c->buttons, "%s", b);
        if (!r || strcmp(r->b, b) || r->t != t) buttons_store(name, b, t);
    }
}

/* 'T': the player changed theirs; it is used from their next match. */
static void on_buttons(Client *c, const char *text)
{
    char b[16], v[32];
    if (!c->bname[0] || !kv_get(text, "buttons", b, sizeof b) || !buttons_ok(b)) return;
    snprintf(c->buttons, sizeof c->buttons, "%s", b);
    buttons_store(c->bname, b, kv_get(text, "buttons_t", v, sizeof v) ? atoll(v) : (long long)time(NULL));
    logf_("%s changed their controls: %s", c->name, b);
}

static void on_hello(Client *c, const char *text)
{
    char v[256], tok[64], name[NAME_LEN + 1];
    const Ban *ban;
    int i, n, maxp;
    if (c->num) return;
    if (!kv_get(text, "proto", v, sizeof v) || atoi(v) != PROTO) { refuse(c, "this game's lobby version is different from the server's"); return; }
    if (!kv_get(text, "id", c->install, sizeof c->install) || strlen(c->install) < 8) { refuse(c, "no install ID"); return; }
    for (i = 0; c->install[i]; i++) if (!isxdigit((unsigned char)c->install[i])) { refuse(c, "bad install ID"); return; }
    if (!kv_get(text, "name", name, sizeof name)) name[0] = 0;
    clean_text(name, sizeof name);
    if (!name[0]) { refuse(c, "no name"); return; }
    if (name_reserved(name)) { refuse(c, "that name is kept for the room's own messages: pick another (F1, ONLINE, Your name)"); return; }
    {
        const char *no;
        if (!kv_get(text, "bot", tok, sizeof tok)) tok[0] = 0;
        if ((no = bot_check(c, tok, name, sizeof name)) != NULL) { refuse(c, no); return; }
    }
    if (kv_get(text, "port", v, sizeof v)) c->netport = clampi(atoi(v), 1, 65535); else c->netport = 7000;
    if (kv_get(text, "ver", v, sizeof v)) { clean_text(v, sizeof v); snprintf(c->ver, sizeof c->ver, "%.15s", v); }
    if (kv_get(text, "sys", v, sizeof v)) { clean_text(v, sizeof v); snprintf(c->sys, sizeof c->sys, "%.15s", v); }
    if (!kv_get(text, "build", v, sizeof v) || !v[0]) { refuse(c, "no game build"); return; }
    if ((ban = ban_find(c->install, c->ip)) != NULL) {
        char t[200];
        snprintf(t, sizeof t, "banned%s%s", ban->reason[0] ? ": " : "", ban->reason);
        refuse(c, t);
        return;
    }
    /* A room with nobody connected takes the first build: places held for players whose game is restarting do not count,
       so everyone updating at once gets back in (their old build's places then lapse). */
    for (n = 0, i = 0; i < MAX_CONN; i++) if (g_c[i].used && g_c[i].num && !g_c[i].closing && !g_c[i].away && (c->bot || !g_c[i].bot)) n++;
    if (!S.build[0] && n == 0 && strcmp(g_room_build, v)) {
        snprintf(g_room_build, sizeof g_room_build, "%.79s", v);
        bots_other_build();                        /* people decide, not the bots that were here */
    }
    if (S.build[0]) snprintf(g_room_build, sizeof g_room_build, "%s", S.build);
    if (strcmp(v, g_room_build)) { if (c->bot) bot_wrong_build(c); refuse(c, "your game is a different build from the room's (everyone needs the same version)"); return; }
    if (kv_get(text, "resume", tok, sizeof tok) && tok[0]) {   /* its game restarted (a match) or reconnected: its place back */
        for (i = 0; i < MAX_CONN; i++) {
            Client *o = &g_c[i];
            if (o == c || !o->used || !o->num || strcmp(o->token, tok) || strcmp(o->install, c->install)) continue;
            if (!o->away) { sock_close(o->s); buf_free(&o->in); buf_free(&o->out); }
            c->num = o->num;
            memcpy(c->name, o->name, sizeof c->name);          /* two slots of g_c: never the same one */
            memcpy(c->token, o->token, sizeof c->token);
            c->streak = o->streak;
            c->bot = o->bot;
            c->muted = o->muted;
            memcpy(c->chat_t, o->chat_t, sizeof c->chat_t);
            memcpy(c->chat_last, o->chat_last, sizeof c->chat_last);
            c->chat_last_t = o->chat_last_t;
            c->strikes = o->strikes; c->strike_t = o->strike_t; c->mute_until = o->mute_until;
            memset(o, 0, sizeof *o);
            send_welcome(c, 0);
            if (c->bot) bot_brain_send(c);
            buttons_hello(c, text, name);
            logf_("%s is back (%s)", c->name, c->ip);
            g_dirty = 1;
            return;
        }
    }
    for (i = 0; i < MAX_CONN; i++)                 /* the same install connected again: the old connection goes */
        if (&g_c[i] != c && g_c[i].used && g_c[i].num && !strcmp(g_c[i].install, c->install)) {
            send_text(&g_c[i], 'K', "connected again from another window");
            room_leave(&g_c[i], NULL);
            client_close(&g_c[i], 1);
        }
    n = room_count();
    maxp = S.test_unlimited ? MAX_CONN : S.max_players;
    if (n >= maxp && (c->bot || !bots_make_room())) { refuse(c, "the room is full"); return; }
    /* a name already in use gets a number */
    snprintf(c->name, sizeof c->name, "%s", name);
    for (n = 2; ; n++) {
        int clash = 0;
        for (i = 0; i < MAX_CONN; i++) if (&g_c[i] != c && g_c[i].used && g_c[i].num && !strcmp(g_c[i].name, c->name)) clash = 1;
        if (!clash) break;
        snprintf(c->name, sizeof c->name, "%.*s (%d)", NAME_LEN - 5, name, n);
    }
    c->num = g_next_num++;
    {
        uint8_t r[16];
        random_bytes(r, sizeof r);
        to_hex(r, sizeof r, c->token);
    }
    send_welcome(c, 1);
    buttons_hello(c, text, name);
    logf_("%s joined as %d from %s (install %s), %s", c->name, c->num, c->ip, c->install, net_version(c));
    if (!c->bot) server_say("%s joined", c->name);
    else bot_brain_send(c);
    usage_join(c);
    g_dirty = 1;
}

/* A line only this player sees, from the room. */
static void chat_tell(Client *c, const char *fmt, ...)
{
    char t[CHAT_LEN + 1], m[CHAT_LEN + 64];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(t, sizeof t, fmt, ap);
    va_end(ap);
    snprintf(m, sizeof m, "id=0\nfrom=0\nname=Server\ntext=%s", t);
    send_text(c, 'C', m);
}

/* A refused line counts against the player: chat_strikes of them within a minute, a mute for chat_mute_mins. */
static void chat_strike(Client *c, const char *why)
{
    uint64_t now = now_ms();
    if (now - c->strike_t > 60000) { c->strikes = 0; c->strike_t = now; }
    if (S.chat_strikes && S.chat_mute_mins && ++c->strikes >= S.chat_strikes) {
        c->mute_until = now + (uint64_t)S.chat_mute_mins * 60000u;
        c->strikes = 0;
        server_say("%s is muted for %d minute%s for spamming the chat", c->name, S.chat_mute_mins, S.chat_mute_mins == 1 ? "" : "s");
        action_log("server", "muted %s (%s) for %d min for spamming the chat", c->name, c->install, S.chat_mute_mins);
        g_dirty = 1;
        return;
    }
    chat_tell(c, "%s", why);
}

static int same_text(const char *a, const char *b)       /* the same line, whatever the case and the spaces */
{
    for (;;) {
        while (*a == ' ') a++;
        while (*b == ' ') b++;
        if (!*a || !*b) return !*a && !*b;
        if (tolower((unsigned char)*a) != tolower((unsigned char)*b)) return 0;
        a++; b++;
    }
}

/* A website link in a line: http:// or https:// or www., or a name ending in a known top-level domain
 * (example.com, discord.gg/x); "1.5", "lol...ok" and "e.g." are not. */
static int has_link(const char *t)
{
    static const char *tld[] = { "com", "net", "org", "io", "gg", "tv", "me", "co", "us", "uk", "de", "ru", "cn", "jp", "br",
        "fr", "it", "nl", "eu", "ca", "au", "in", "es", "pl", "info", "biz", "xyz", "app", "dev", "ly", "be", "to", "link",
        "site", "online", "live", "club", "shop", "store", "top", "gl", "cc", "ws", "su", "pw", "tk", "ml", "ga", "cf",
        "gq", "zip", "mov", "click", "win", "vip", "bet", "fun", "games", "chat", "lol", "pro", "mobi", "tech", "page", "ai", "sh" };
    char l[CHAT_LEN + 1];
    size_t i, n;
    for (n = 0; t[n] && n < CHAT_LEN; n++) l[n] = (char)tolower((unsigned char)t[n]);
    l[n] = 0;
    if (strstr(l, "http://") || strstr(l, "https://") || strstr(l, "www.") || strstr(l, "://")) return 1;
    for (i = 1; i + 1 < n; i++) {
        size_t k, j, e;
        if (l[i] != '.' || !isalnum((unsigned char)l[i - 1])) continue;
        for (e = i + 1; e < n && isalpha((unsigned char)l[e]); e++) {}
        if (e < n && (isalnum((unsigned char)l[e]) || l[e] == '-')) continue;   /* the part after the dot goes on: not a name */
        for (j = 0; j < sizeof tld / sizeof tld[0]; j++) {
            k = strlen(tld[j]);
            if (e - (i + 1) == k && !memcmp(l + i + 1, tld[j], k)) return 1;
        }
    }
    return 0;
}

/* ---- the word filter: chat_words.txt in the data folder (the built-in list the first time), read again when it
 * changes. A bad word keeps its first letter, a * for each one after it. */
#include "chat_words.h"
#define WORDS_MAX 1000
static struct { char w[32]; int more, allow; } g_words[WORDS_MAX];   /* more: longer words that start so too; allow: never hidden */
static int g_nwords;
static void words_parse(const char *t)
{
    g_nwords = 0;
    while (*t && g_nwords < WORDS_MAX) {
        char w[34];
        size_t n = strcspn(t, "\r\n"), i, k = 0;
        int allow = 0, more = 0;
        const char *p = t;
        size_t left = n;
        while (left && (*p == ' ' || *p == '\t')) { p++; left--; }
        if (left && *p == '-') { allow = 1; p++; left--; }
        if (left && *p != '#')
            for (i = 0; i < left && k < 31; i++) {
                if (p[i] == '*') { more = 1; break; }
                if (!isalpha((unsigned char)p[i])) break;
                w[k++] = (char)tolower((unsigned char)p[i]);
            }
        w[k] = 0;
        if (k >= 2) { memcpy(g_words[g_nwords].w, w, k + 1); g_words[g_nwords].more = more; g_words[g_nwords++].allow = allow; }
        t += n;
        while (*t == '\r' || *t == '\n') t++;
    }
}
static void words_load(void)
{
    static time_t seen;
    static int loaded;
    char path[600];
    struct stat st;
    FILE *f;
    path_of(path, sizeof path, "chat_words.txt");
    if (stat(path, &st)) {                                 /* the first time: the built-in list, for the operator to edit */
        if (!loaded) words_parse((const char *)CHAT_WORDS);
        if (!loaded && (f = fopen(path, "wb")) != NULL) {
            fwrite(CHAT_WORDS, 1, CHAT_WORDS_LEN, f);
            fclose(f);
            if (!stat(path, &st)) seen = st.st_mtime;
        }
        loaded = 1;
        return;
    }
    if (loaded && st.st_mtime == seen) return;
    seen = st.st_mtime;
    if ((f = fopen(path, "rb")) != NULL) {
        char *t = (char *)malloc(65536);
        if (t) { size_t n = fread(t, 1, 65535, f); t[n] = 0; words_parse(t); free(t); logf_("chat: %d words in chat_words.txt", g_nwords); }
        fclose(f);
    }
    loaded = 1;
}
static char *words_text(void)                             /* the file, for the web UI's editor; free it */
{
    char path[600];
    FILE *f;
    char *t = (char *)calloc(1, 65536);
    words_load();
    path_of(path, sizeof path, "chat_words.txt");
    if (t && (f = fopen(path, "rb")) != NULL) { t[fread(t, 1, 65535, f)] = 0; fclose(f); }
    else if (t) memcpy(t, CHAT_WORDS, CHAT_WORDS_LEN < 65535 ? CHAT_WORDS_LEN : 65535);
    return t;
}
static int words_save(const char *t)                      /* and in use at once; an empty text: the built-in list again */
{
    char path[600], tmp[620];
    FILE *f;
    size_t i;
    int ok;
    path_of(path, sizeof path, "chat_words.txt");
    snprintf(tmp, sizeof tmp, "%s.new", path);
    if (!t[strspn(t, " \t\r\n")]) t = (const char *)CHAT_WORDS;
    if (!(f = fopen(tmp, "wb"))) return 0;
    for (i = 0; t[i]; i++) if (t[i] != '\r') fputc(t[i], f);
    ok = !ferror(f);
    if (fclose(f)) ok = 0;
#ifdef _WIN32
    if (ok) ok = MoveFileExA(tmp, path, MOVEFILE_REPLACE_EXISTING) != 0;
#else
    if (ok) ok = !rename(tmp, path);
#endif
    if (ok) words_parse(t);
    else remove(tmp);
    return ok;
}
static int looks_like(char p, char c)                     /* the letter p, as people write it to get past a filter */
{
    if (tolower((unsigned char)c) == p) return 1;
    switch (c) {
    case '0': return p == 'o';
    case '1': case '!': return p == 'i' || p == 'l';
    case '3': return p == 'e';
    case '4': case '@': return p == 'a';
    case '5': case '$': return p == 's';
    case '7': return p == 't';
    }
    return 0;
}
static int word_is(const char *w, int more, const char *t, size_t n)    /* t[0..n): w, its letters as often or more often */
{
    size_t i = 0;
    while (*w) {
        char p = *w;
        int want = 0, got = 0;
        while (*w == p) { want++; w++; }
        while (i < n && looks_like(p, t[i])) { got++; i++; }
        if (got < want) return 0;
    }
    return more || i == n;
}
static int word_bad(const char *t, size_t n)
{
    int k, bad = 0;
    for (k = 0; k < g_nwords; k++) {
        if (g_words[k].allow ? 0 : bad) continue;
        if (word_is(g_words[k].w, g_words[k].more, t, n)) { if (g_words[k].allow) return 0; bad = 1; }
    }
    return bad;
}
static int word_char(char c) { return isalnum((unsigned char)c) || c == '@' || c == '$' || c == '!' || (unsigned char)c >= 0x80; }
static void words_hide(char *t)
{
    size_t i = 0, k;
    words_load();
    while (t[i]) {
        size_t a = i, b;
        if (!word_char(t[i])) { i++; continue; }
        while (word_char(t[i])) i++;
        b = i;
        if (b - a == 1) {                                  /* spelled out: f u c k, f.u.c.k */
            char w[40];
            size_t at[40], n = 0, j = a;
            while (n < 39 && t[j] && isalnum((unsigned char)t[j]) && !word_char(t[j + 1])) {
                at[n] = j; w[n++] = t[j];
                if (!t[j + 1] || !t[j + 2]) break;
                j += 2;
            }
            if (n >= 3 && word_bad(w, n)) {
                for (k = 1; k < n; k++) t[at[k]] = '*';
                i = at[n - 1] + 1;
            }
            continue;
        }
        {                                                  /* "word!" and "@word": without the marks first, then as it is */
            size_t a1 = a, b1 = b;
            while (b1 > a1 && t[b1 - 1] == '!') b1--;
            while (a1 < b1 && (t[a1] == '@' || t[a1] == '!')) a1++;
            if (b1 - a1 >= 2 && word_bad(t + a1, b1 - a1)) { a = a1; b = b1; }
            else if (!word_bad(t + a, b - a)) continue;
        }
        for (k = a + 1; k < b; k++) t[k] = '*';
    }
}

static void on_chat(Client *c, const char *text)
{
    char t[CHAT_LEN + 1], why[120];
    uint64_t now = now_ms();
    int first = CHAT_BURST_MAX - S.chat_burst;           /* the oldest of the last chat_burst lines */
    if (c->muted) { chat_tell(c, "You are muted"); return; }
    if (c->mute_until > now) {
        unsigned left = (unsigned)((c->mute_until - now + 59999) / 60000);
        chat_tell(c, "You are muted for spamming: %u more minute%s", left, left == 1 ? "" : "s");
        return;
    }
    snprintf(t, sizeof t, "%s", text);
    clean_text(t, sizeof t);
    if ((int)strlen(t) > S.chat_max_len) t[S.chat_max_len] = 0;   /* cut (a UTF-8 letter cut in two shows as one mark) */
    if (!t[0]) return;
    if (c->chat_t[first] && now - c->chat_t[first] < (uint64_t)S.chat_window * 1000u) {
        snprintf(why, sizeof why, "Slow down: at most %d message%s in %d second%s", S.chat_burst, S.chat_burst == 1 ? "" : "s",
                 S.chat_window, S.chat_window == 1 ? "" : "s");
        chat_strike(c, why);
        return;
    }
    if (bots_asked(c, t)) {                              /* !bot: not shown, but it counts as a message */
        memmove(&c->chat_t[0], &c->chat_t[1], (CHAT_BURST_MAX - 1) * sizeof c->chat_t[0]);
        c->chat_t[CHAT_BURST_MAX - 1] = now;
        return;
    }
    if (S.chat_no_links && has_link(t)) {
        chat_strike(c, "Links aren't allowed in chat");
        return;
    }
    if (S.chat_repeat_secs && c->chat_last_t && now - c->chat_last_t < (uint64_t)S.chat_repeat_secs * 1000u && same_text(t, c->chat_last)) {
        chat_strike(c, "You just said that");
        return;
    }
    memmove(&c->chat_t[0], &c->chat_t[1], (CHAT_BURST_MAX - 1) * sizeof c->chat_t[0]);
    c->chat_t[CHAT_BURST_MAX - 1] = now;
    snprintf(c->chat_last, sizeof c->chat_last, "%s", t);
    c->chat_last_t = now;
    if (S.chat_filter) words_hide(t);
    chat_post(c->num, c->name, t);
}

static void on_status(Client *c, const char *text)
{
    char v[32];
    int side;
    if (!in_match(c->num) || !kv_get(text, "match", v, sizeof v) || (uint32_t)strtoul(v, NULL, 10) != g_m.id) return;
    side = g_m.num[0] == c->num ? 0 : 1;
    if (kv_get(text, "state", v, sizeof v) && !strcmp(v, "running") && !g_m.running[side]) {
        g_m.running[side] = 1;
        if (g_m.running[0] && g_m.running[1]) { g_m.state = MS_RUNNING; g_m.t_fight = now_ms(); g_dirty = 1; }
    }
    net_report(side, text);
    net_quality(side, text);
    if (kv_get(text, "perf", v, sizeof v) && c->slow_pc != (atoi(v) != 0)) {   /* perf=1: this game cannot hold 60 */
        c->slow_pc = atoi(v) != 0;
        g_dirty = 1;
        logf_("%s's PC is %s", c->name, c->slow_pc ? "too slow for 60 frames a second" : "fast enough again");
    }
    if (kv_get(text, "ping", v, sizeof v)) { g_m.p2p_ping = atoi(v); usage_match_ping(g_m.p2p_ping); g_dirty = 1; }
}

static void on_result(Client *c, const char *text)
{
    char v[32];
    int side, w;
    if (!in_match(c->num) || !kv_get(text, "match", v, sizeof v) || (uint32_t)strtoul(v, NULL, 10) != g_m.id) return;
    if (!kv_get(text, "winner", v, sizeof v) || (w = atoi(v)) < 0 || w > 2 || (!w && strcmp(v, "0"))) return;   /* 0: a draw */
    side = g_m.num[0] == c->num ? 0 : 1;
    if (g_m.reported[side]) return;
    g_m.reported[side] = 1;
    g_m.winner[side] = w - 1;
    g_m.report[side] = (char *)malloc(strlen(text) + 1);
    if (g_m.report[side]) strcpy(g_m.report[side], text);
    if (!g_m.t_report) g_m.t_report = now_ms();
    if (g_m.reported[0] && g_m.reported[1]) {
        if (g_m.winner[0] == g_m.winner[1]) match_end(g_m.winner[0], g_m.winner[0] < 0 ? "draw" : "ok");
        else {
            action_log("server", "match %u: the players' results disagree (%s says %d, %s says %d)", g_m.id,
                       g_m.name[0], g_m.winner[0] + 1, g_m.name[1], g_m.winner[1] + 1);
            match_end(-1, "void-disagree");
        }
    }
}

static void on_inputs(Client *c, const uint8_t *d, size_t n)
{
    uint32_t id, first, cnt;
    uint16_t fb;
    int k;
    if (n >= 12 && g_fin_id && rd32(d) == g_fin_id && c->num == g_fin_host && now_ms() < g_fin_until) {   /* a finish */
        fb = rd16(d + 10);
        if (fb && fb <= 64 && n == 12 + (size_t)rd16(d + 8) * fb)
            for (k = 0; k < MAX_CONN; k++)
                if (g_c[k].used && g_c[k].num && !g_c[k].closing && !in_match(g_c[k].num)) send_msg(&g_c[k], 'I', d, n);
        return;
    }
    if (g_m.state == MS_NONE || c->num != g_m.num[0] || n < 12) return;     /* the host's, for the match on */
    id = rd32(d); first = rd32(d + 4); cnt = rd16(d + 8); fb = rd16(d + 10);
    if (id != g_m.id || !fb || fb > 64 || n != 12 + (size_t)cnt * fb) return;
    if (!g_m.frame_bytes) g_m.frame_bytes = fb;
    if (fb != g_m.frame_bytes) return;
    if (first + cnt <= g_m.frames) return;                                  /* frames it has already */
    if (first > g_m.frames) { logf_("match %u: inputs skip from frame %u to %u", g_m.id, g_m.frames, first); return; }
    if (g_m.inputs.n + (size_t)cnt * fb > MATCH_INPUT_LIMIT) return;
    {
        uint32_t skip = g_m.frames - first;                                   /* overlap with what it has */
        buf_add(&g_m.inputs, d + 12 + (size_t)skip * fb, (size_t)(cnt - skip) * fb);
        g_m.frames += cnt - skip;
    }
    for (k = 0; k < MAX_CONN; k++)
        if (g_c[k].used && g_c[k].num && !g_c[k].closing && !in_match(g_c[k].num)) send_msg(&g_c[k], 'I', d, n);
}

/* A connection that holds a match back: over 150 ms at best, or unsteady (three of the last eight pings 80 ms or more
 * over its usual). Taken back only when it is clearly better, so the sign does not flicker. */
static void ping_note(Client *c, int ms)
{
    int s[8], n, i, j, usual, late = 0, weak;
    memmove(c->pings + 1, c->pings, sizeof c->pings[0] * 7);
    c->pings[0] = ms;
    if (c->npings < 8) c->npings++;
    n = c->npings;
    if (n < 4) return;
    memcpy(s, c->pings, sizeof s);
    for (i = 1; i < n; i++) { int v = s[i]; for (j = i; j > 0 && s[j - 1] > v; j--) s[j] = s[j - 1]; s[j] = v; }
    usual = s[n / 4];                                     /* the lower quarter: what it is when all is well */
    for (i = 0; i < n; i++) late += c->pings[i] >= usual + 80;
    weak = c->weak ? usual > 130 || late >= 1 : usual > 150 || late >= 3;
    if (weak != c->weak) {
        c->weak = weak;
        g_dirty = 1;
        logf_("%s's connection is %s (ping %d ms, %d of the last %d late)", c->name, weak ? "weak" : "good again", usual, late, n);
    }
}

/* The games of a match against each other: each sends a hash of its state once a second, and everyone's must be player
 * 1's. What differs is said in the log, with the frame it began at (within a second), and when it is the same again.
 * The match on and the one before it are kept: spectators are some seconds behind. */
#define HASH_KEEP 1024                                   /* a frame in 60: 17 minutes */
typedef struct { uint32_t id; int host, guest; char hname[NAME_LEN + 1]; int relayed; uint32_t f[2][HASH_KEEP]; uint64_t h[2][HASH_KEEP]; } HashLog;
static HashLog g_hl[2];
static void hash_compare(const HashLog *l, Client *c, uint32_t f, int same)
{
    if (c->h_match != l->id) { c->h_match = l->id; c->h_bad = 0; c->h_said = 0; }
    if (same == !c->h_bad) return;
    c->h_bad = !same;
    if (c->h_said++ >= 6) return;
    if (!same)
        logf_("match %u: OUT OF SYNC: %s's game (%s) differs from %s's at frame %u (%s, build %s)", l->id, c->name,
              c->num == l->guest ? "player 2" : "watching", l->hname, f, l->relayed ? "relayed" : "direct", g_room_build);
    else logf_("match %u: %s's game is the same as %s's again at frame %u", l->id, c->name, l->hname, f);
}
static void on_hash(Client *c, const uint8_t *d, size_t n)
{
    uint32_t id, f, k;
    uint64_t h;
    HashLog *l;
    int side = -1;
    if (n != 16) return;
    id = rd32(d); f = rd32(d + 4);
    h = rd32(d + 8) | (uint64_t)rd32(d + 12) << 32;
    if (!id || !f || f % 60) return;
    if (g_m.state != MS_NONE && id == g_m.id) side = c->num == g_m.num[0] ? 0 : c->num == g_m.num[1] ? 1 : -1;
    l = g_hl[0].id == id ? &g_hl[0] : g_hl[1].id == id ? &g_hl[1] : NULL;
    if (!l) {
        if (side < 0) return;
        l = g_hl[0].id < g_hl[1].id ? &g_hl[0] : &g_hl[1];
        memset(l, 0, sizeof *l);
        l->id = id; l->host = g_m.num[0]; l->guest = g_m.num[1];
        snprintf(l->hname, sizeof l->hname, "%s", g_m.name[0]);
    }
    if (id == g_m.id && (g_m.relayed[0] || g_m.relayed[1])) l->relayed = 1;
    k = f / 60 % HASH_KEEP;
    if (side >= 0) {
        l->f[side][k] = f; l->h[side][k] = h;
        if (l->f[!side][k] == f) {                       /* the two players: either may be first */
            Client *p2 = side ? c : by_num(g_m.num[1]);
            if (p2) hash_compare(l, p2, f, l->h[0][k] == l->h[1][k]);
        }
    } else if (c->num != l->host && l->f[0][k] == f) hash_compare(l, c, f, l->h[0][k] == h);
}

/* A line about a crash or a freeze, from the player's game: into the log as it is, without control characters. */
static void on_problem(Client *c, char *text)
{
    if (c->problems++ >= 20) return;
    text[strcspn(text, "\r\n")] = 0;
    clean_text(text, 400);
    if (text[0]) logf_("PROBLEM on %s's PC: %s", c->name, text);
}

static void on_message(Client *c, uint8_t type, const uint8_t *d, size_t n)
{
    char *text;
    if (type == 'I') { if (c->num) on_inputs(c, d, n); return; }
    if (type == 'h') { if (c->num) on_hash(c, d, n); return; }
    if (type == 'P') {
        if (n == 8 && c->ping_wait && !memcmp(d, c->ping_tok, 8)) {
            c->ping_ms = (int)(now_ms() - c->t_ping); c->ping_wait = 0;
            ping_note(c, c->ping_ms);
            usage_ping(c, c->ping_ms);
        }
        return;
    }
    text = (char *)malloc(n + 1);
    if (!text) return;
    memcpy(text, d, n);
    text[n] = 0;
    if (type == 'H') on_hello(c, text);
    else if (!c->num) ;                                  /* nothing else before the hello */
    else if (type == 'R') {
        if (g_champ == c->num) { if (g_champ_until) { g_champ_until = 0; g_dirty = 1; } }   /* the winner plays on, now */
        else if (!in_match(c->num) && (!c->bot || bots_may_line())) line_add(c->num);   /* a bot asks again and again */
    } else if (type == 'U') {
        if (g_champ == c->num) { g_champ = 0; server_say("%s leaves the queue as the winner", c->name); g_dirty = 1; }
        line_remove(c->num);
    } else if (type == 'Q') { room_leave(c, "left"); client_close(c, 1); }
    else if (type == 'C') on_chat(c, text);
    else if (type == 'S') on_status(c, text);
    else if (type == 'T') { if (c->num) on_buttons(c, text); }
    else if (type == 'M') on_result(c, text);
    else if (type == 'B') on_problem(c, text);
    else if (type == 'A') on_learned(c, text);
    free(text);
}

/* ---------------------------------------------------------------------------------------------------------------- */
/* the console */

static char g_cmd[16][512];
static volatile int g_cmd_head, g_cmd_tail;
static volatile int g_quit;
#ifdef _WIN32
static CRITICAL_SECTION g_cmd_lock;
#define CMD_LOCK() EnterCriticalSection(&g_cmd_lock)
#define CMD_UNLOCK() LeaveCriticalSection(&g_cmd_lock)
#else
static pthread_mutex_t g_cmd_lock = PTHREAD_MUTEX_INITIALIZER;
#define CMD_LOCK() pthread_mutex_lock(&g_cmd_lock)
#define CMD_UNLOCK() pthread_mutex_unlock(&g_cmd_lock)
#endif

#ifdef _WIN32
static DWORD WINAPI stdin_thread(LPVOID a)
#else
static void lx_poke(void);                  /* lobby_tray_linux.c: wakes the loop */
static void *stdin_thread(void *a)
#endif
{
    char line[512];
    (void)a;
    while (fgets(line, sizeof line, stdin)) {
        CMD_LOCK();
        if ((g_cmd_head + 1) % 16 != g_cmd_tail) { snprintf(g_cmd[g_cmd_head], sizeof g_cmd[0], "%s", line); g_cmd_head = (g_cmd_head + 1) % 16; }
        CMD_UNLOCK();
#ifndef _WIN32
        lx_poke();
#endif
    }
    return 0;
}

static void console_status(void)
{
    int i;
    printf("room \"%s\": %d of %d people, line paused %s, streak cap %d, history %s\n", S.name, room_count(), S.max_players,
           S.paused ? "yes" : "no", S.streak_cap, S.history);
    if (g_m.state != MS_NONE) printf("match %u: %s vs %s (%s), %u frames to spectators\n", g_m.id, g_m.name[0], g_m.name[1],
                                     g_m.state == MS_RUNNING ? "running" : "starting", g_m.frames);
    printf("line:");
    for (i = 0; i < g_nline; i++) { Client *c = by_num(g_line[i]); printf(" %d:%s", g_line[i], c ? c->name : "?"); }
    printf("%s\n", g_nline ? "" : " (empty)");
    for (i = 0; i < MAX_CONN; i++) {
        Client *c = &g_c[i];
        if (!c->used || !c->num) continue;
        printf("  %3d  %-24s %-40s %5d ms  streak %d%s%s%s\n", c->num, c->name, c->ip, c->ping_ms, c->streak,
               in_match(c->num) ? "  playing" : "", g_champ == c->num ? "  waiting winner" : "", c->muted ? "  muted" : "");
    }
    fflush(stdout);
}

static void console_accounts(void);
static void console_passwd(char *arg);

static void console_cmd(char *line)
{
    char *nl = strpbrk(line, "\r\n"), *arg, *rest;
    int num;
    if (nl) *nl = 0;
    while (*line == ' ') line++;
    if (!*line) return;
    arg = strchr(line, ' ');
    if (arg) { *arg++ = 0; while (*arg == ' ') arg++; } else arg = line + strlen(line);
    num = atoi(arg);
    rest = strchr(arg, ' ');
    rest = rest ? rest + 1 : arg + strlen(arg);
    if (!strcmp(line, "help")) {
        printf("status | say <text> | kick <n> [reason] | ban <n> <minutes, 0 = for good> [reason] | unban <install ID or IP>\n"
               "bans | mute <n> | unmute <n> | move <n> <place> | out <n> | pause | resume | void | set <setting> <value>\n"
               "accounts | passwd <account> <new password> (the web UI's accounts) | quit\n"
               "(<n> is the person's number in status)\n");
    } else if (!strcmp(line, "status")) console_status();
    else if (!strcmp(line, "say")) { if (*arg) chat_admin(arg); }
    else if (!strcmp(line, "kick")) printf("%s\n", act_kick(num, rest, "console") ? "kicked" : "no such person");
    else if (!strcmp(line, "ban")) {
        char *why = strchr(rest, ' ');
        printf("%s\n", act_ban(num, atol(rest), why ? why + 1 : "", "console") ? "banned" : "no such person");
    } else if (!strcmp(line, "unban")) printf("%d bans removed\n", act_unban(arg, "console"));
    else if (!strcmp(line, "bans")) {
        int i;
        for (i = 0; i < g_nbans; i++) printf("  %s  %s  until %lld  %s\n", g_bans[i].install, g_bans[i].ip, g_bans[i].until, g_bans[i].reason);
        if (!g_nbans) printf("no bans\n");
    } else if (!strcmp(line, "mute")) printf("%s\n", act_mute(num, 1, "console") ? "muted" : "no such person");
    else if (!strcmp(line, "unmute")) printf("%s\n", act_mute(num, 0, "console") ? "unmuted" : "no such person");
    else if (!strcmp(line, "move")) printf("%s\n", act_line_move(num, atoi(rest) - 1, "console") ? "moved" : "can't move that person");
    else if (!strcmp(line, "out")) printf("%s\n", act_line_out(num, "console") ? "out of the line" : "not in the line");
    else if (!strcmp(line, "pause")) act_pause(1, "console");
    else if (!strcmp(line, "resume")) act_pause(0, "console");
    else if (!strcmp(line, "void")) act_void("console");
    else if (!strcmp(line, "set")) {
        char k[64];
        size_t kl = strcspn(arg, " ");
        snprintf(k, sizeof k, "%.*s", (int)(kl < sizeof k ? kl : sizeof k - 1), arg);
        printf("%s\n", act_set(k, arg[kl] ? arg + kl + 1 : "", "console") ? "set" : "unknown setting or value");
    } else if (!strcmp(line, "accounts")) console_accounts();
    else if (!strcmp(line, "passwd")) console_passwd(arg);
    else if (!strcmp(line, "quit")) g_quit = 1;
    else printf("unknown command (help lists them)\n");
    fflush(stdout);
}

/* ---------------------------------------------------------------------------------------------------------------- */
/* the network loop */

static void set_nonblock(sock_t s)
{
#ifdef _WIN32
    u_long one = 1;
    ioctlsocket(s, FIONBIO, &one);
#else
    fcntl(s, F_SETFL, fcntl(s, F_GETFL, 0) | O_NONBLOCK);
#endif
}

/* MVC2_LOBBY_BIND=<an address of this computer>: the room, its UDP and the web UI answer there only (127.0.0.1: this
 * computer alone, for tests, so no firewall asks). Without it, on every address. */
static struct in6_addr bind_addr(void)
{
    const char *v = getenv("MVC2_LOBBY_BIND");
    struct in6_addr a;
    char t[80];
    if (!v || !*v) return in6addr_any;
    snprintf(t, sizeof t, strchr(v, ':') ? "%s" : "::ffff:%s", v);
    if (inet_pton(AF_INET6, t, &a) == 1) return a;
    logf_("MVC2_LOBBY_BIND=%s is not an address: this computer only", v);
    return in6addr_loopback;
}

static sock_t listen_on(int port)
{
    struct sockaddr_in6 a;
    sock_t s = socket(AF_INET6, SOCK_STREAM, 0);
    int one = 1, zero = 0;
    if (s == SOCK_BAD) return SOCK_BAD;
    setsockopt(s, IPPROTO_IPV6, IPV6_V6ONLY, (const char *)&zero, sizeof zero);   /* IPv4 and IPv6 */
#ifndef _WIN32
    setsockopt(s, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
#else
    (void)one;
#endif
    memset(&a, 0, sizeof a);
    a.sin6_family = AF_INET6;
    a.sin6_addr = bind_addr();
    a.sin6_port = htons((uint16_t)port);
    if (bind(s, (struct sockaddr *)&a, sizeof a) || listen(s, 16)) { sock_close(s); return SOCK_BAD; }
    set_nonblock(s);
    return s;
}

static void addr_text(const struct sockaddr_storage *ss, char *out, size_t n)
{
    if (ss->ss_family == AF_INET6) {
        const struct sockaddr_in6 *a6 = (const struct sockaddr_in6 *)ss;
        static const uint8_t v4map[12] = { 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0xFF, 0xFF };
        if (!memcmp(a6->sin6_addr.s6_addr, v4map, 12)) inet_ntop(AF_INET, &a6->sin6_addr.s6_addr[12], out, (socklen_t)n);   /* IPv4 */
        else inet_ntop(AF_INET6, &a6->sin6_addr, out, (socklen_t)n);
    } else inet_ntop(AF_INET, &((const struct sockaddr_in *)ss)->sin_addr, out, (socklen_t)n);
}

/* This machine: 127/8 or ::1, as IPv4 or IPv4-mapped. */
static int addr_is_loopback(const struct sockaddr_storage *ss)
{
    static const uint8_t v4map[12] = { 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0xFF, 0xFF };
    if (ss->ss_family == AF_INET) return (ntohl(((const struct sockaddr_in *)ss)->sin_addr.s_addr) >> 24) == 127;
    if (ss->ss_family == AF_INET6) {
        const struct sockaddr_in6 *a6 = (const struct sockaddr_in6 *)ss;
        if (!memcmp(a6->sin6_addr.s6_addr, v4map, 12)) return a6->sin6_addr.s6_addr[12] == 127;
        return IN6_IS_ADDR_LOOPBACK(&a6->sin6_addr);
    }
    return 0;
}

/* ---- VPNs --------------------------------------------------------------------------------------------------------
 * The game port answers on every network this machine has (IPv4 and IPv6), so a player reaches the room through any
 * VPN the machine is on. Some VPNs have address ranges of their own, which the web UI's "vpn" access trusts, but
 * only for a connection that came in on this machine's own address there (25/8 and 26/8 are also internet
 * addresses): Tailscale and NetBird 100.64.0.0/10 (Tailscale's IPv6 fd7a:115c:a1e0::/48), Hamachi 25.0.0.0/8
 * (IPv6 2620:9b::/96), Radmin VPN 26.0.0.0/8. ZeroTier and SoftEther use private ranges: the "lan" access. At the start
 * the log names the VPNs found and the address players there use. */
#ifdef _WIN32
static int g_service;                /* run by the service manager */
#endif
enum { VPN_NONE, VPN_TS_NB, VPN_HAMACHI, VPN_RADMIN };
static int vpn_range(const char *ip)
{
    uint8_t a[16];
    static const uint8_t ts6[6] = { 0xfd, 0x7a, 0x11, 0x5c, 0xa1, 0xe0 }, ham6[12] = { 0x26, 0x20, 0, 0x9b };
    if (inet_pton(AF_INET, ip, a) == 1) {
        if (a[0] == 100 && (a[1] & 0xC0) == 64) return VPN_TS_NB;
        if (a[0] == 25) return VPN_HAMACHI;
        if (a[0] == 26) return VPN_RADMIN;
    } else if (inet_pton(AF_INET6, ip, a) == 1) {
        if (!memcmp(a, ts6, 6)) return VPN_TS_NB;
        if (!memcmp(a, ham6, 12)) return VPN_HAMACHI;
    }
    return VPN_NONE;
}

/* Which VPN an adapter is, from its name (and on Windows its description) and address; NULL: none. */
static const char *vpn_name(const char *name, const char *desc, const char *ip)
{
    char t[300];
    size_t i;
    int r = vpn_range(ip);
    snprintf(t, sizeof t, "%s|%s", name ? name : "", desc ? desc : "");
    for (i = 0; t[i]; i++) t[i] = (char)tolower((unsigned char)t[i]);
    if (strstr(t, "tailscale")) return "Tailscale";
    if (strstr(t, "netbird") || !strncmp(t, "wt0", 3)) return "NetBird";
    if (strstr(t, "zerotier") || !strncmp(t, "zt", 2)) return "ZeroTier";
    if (strstr(t, "hamachi") || !strncmp(t, "ham", 3) || r == VPN_HAMACHI) return "Hamachi";
    if (strstr(t, "radmin") || r == VPN_RADMIN) return "Radmin VPN";
    if (strstr(t, "softether") || strstr(t, "vpn client adapter") || !strncmp(t, "vpn_", 4) || !strncmp(t, "vpn - ", 6))
        return "SoftEther VPN";
    if (r == VPN_TS_NB) return "Tailscale or NetBird";
    return NULL;
}

static void vpn_report(int port)
{
    int found = 0;
#ifdef _WIN32
    ULONG sz = 32 * 1024;
    IP_ADAPTER_ADDRESSES *aa = NULL, *a;
    int k;
    for (k = 0; k < 3; k++) {
        ULONG r;
        if (!(aa = (IP_ADAPTER_ADDRESSES *)malloc(sz))) return;
        r = GetAdaptersAddresses(AF_UNSPEC, GAA_FLAG_SKIP_ANYCAST | GAA_FLAG_SKIP_MULTICAST | GAA_FLAG_SKIP_DNS_SERVER, NULL, aa, &sz);
        if (r == NO_ERROR) break;
        free(aa); aa = NULL;
        if (r != ERROR_BUFFER_OVERFLOW) return;
    }
    if (!aa) return;
    for (a = aa; a; a = a->Next) {
        IP_ADAPTER_UNICAST_ADDRESS *u;
        char name[128], desc[160];
        if (a->OperStatus != IfOperStatusUp) continue;
        WideCharToMultiByte(CP_UTF8, 0, a->FriendlyName, -1, name, sizeof name, NULL, NULL);
        WideCharToMultiByte(CP_UTF8, 0, a->Description, -1, desc, sizeof desc, NULL, NULL);
        for (u = a->FirstUnicastAddress; u; u = u->Next) {
            struct sockaddr_storage ss;
            char ip[64];
            const char *v;
            memset(&ss, 0, sizeof ss);
            memcpy(&ss, u->Address.lpSockaddr, (size_t)u->Address.iSockaddrLength);
            addr_text(&ss, ip, sizeof ip);
            if (!strncmp(ip, "fe80", 4) || !strncmp(ip, "169.254.", 8)) continue;
            if (!(v = vpn_name(name, desc, ip))) continue;
            logf_("%s: players there join at %s%s%s:%d (%s)", v, strchr(ip, ':') ? "[" : "", ip, strchr(ip, ':') ? "]" : "", port, name);
            found++;
        }
    }
    free(aa);
    if (found && !g_service)
        logf_("Windows Firewall: VPN networks are often \"Public\" ones. Let TCP and UDP %d in on public networks too (when "
              "Windows asks, tick both boxes), or install the service (--install-service), which does it", port);
#else
    struct ifaddrs *ifs, *f;
    if (getifaddrs(&ifs)) return;
    for (f = ifs; f; f = f->ifa_next) {
        struct sockaddr_storage ss;
        char ip[64];
        const char *v;
        if (!f->ifa_addr || !(f->ifa_flags & IFF_UP)) continue;
        if (f->ifa_addr->sa_family != AF_INET && f->ifa_addr->sa_family != AF_INET6) continue;
        memset(&ss, 0, sizeof ss);
        memcpy(&ss, f->ifa_addr, f->ifa_addr->sa_family == AF_INET ? sizeof(struct sockaddr_in) : sizeof(struct sockaddr_in6));
        addr_text(&ss, ip, sizeof ip);
        if (!strncmp(ip, "fe80", 4) || !strncmp(ip, "169.254.", 8)) continue;
        if (!(v = vpn_name(f->ifa_name, NULL, ip))) continue;
        logf_("%s: players there join at %s%s%s:%d (%s)", v, strchr(ip, ':') ? "[" : "", ip, strchr(ip, ':') ? "]" : "", port, f->ifa_name);
        found++;
    }
    freeifaddrs(ifs);
#endif
    if (!found) logf_("no VPN on this machine (Tailscale, ZeroTier, Hamachi, SoftEther, NetBird, Radmin): players join on the local "
                      "network, or from the internet with the game port forwarded");
}

/* ---- UDP, on the game port: helping the two players of a match connect ----------------------------------------------
 * Each match game registers its netplay socket: "MVP1", its token (32 hex), the match (u32 LE). The answer, "MVPE",
 * carries the other player's IPv4 address and port as seen here (4 + 2 bytes, network order; zero while unknown): the
 * host sends to it to open its router for the joiner (hole punching), the joiner says hello to it. Anything else that
 * comes from one registered player of the current match goes to the other: the relay, when no direct connection can
 * be made. Nothing is relayed for anyone else. Handled before everything else in the loop: it is the match. */
static sock_t g_us = SOCK_BAD;
static char g_inst[24];             /* this run of the server, so a game that hears it on two networks lists it once */
static sock_t udp_on(int port)
{
    struct sockaddr_in6 a;
    sock_t s = socket(AF_INET6, SOCK_DGRAM, 0);
    int zero = 0;
    if (s == SOCK_BAD) return SOCK_BAD;
    setsockopt(s, IPPROTO_IPV6, IPV6_V6ONLY, (const char *)&zero, sizeof zero);
    memset(&a, 0, sizeof a);
    a.sin6_family = AF_INET6;
    a.sin6_addr = bind_addr();
    a.sin6_port = htons((uint16_t)port);
    if (bind(s, (struct sockaddr *)&a, sizeof a)) { sock_close(s); return SOCK_BAD; }
    set_nonblock(s);
    return s;
}
static int udp_same(const struct sockaddr_in6 *a, const struct sockaddr_in6 *b)
{
    return a->sin6_port == b->sin6_port && !memcmp(&a->sin6_addr, &b->sin6_addr, sizeof a->sin6_addr);
}
/* An address may have FIND_PER_SEC answers to "MVQ1" a second (a small table by hash: two addresses sharing a slot
 * share the allowance, which only slows a search down). */
static int find_allowed(const struct sockaddr_in6 *from)
{
    static struct { uint8_t a[16]; uint64_t sec; int n; } t[512];
    uint32_t h = 2166136261u;
    uint64_t sec = now_ms() / 1000;
    int i;
    for (i = 0; i < 16; i++) h = (h ^ from->sin6_addr.s6_addr[i]) * 16777619u;
    h %= 512;
    if (t[h].sec != sec || memcmp(t[h].a, from->sin6_addr.s6_addr, 16)) {
        memcpy(t[h].a, from->sin6_addr.s6_addr, 16);
        t[h].sec = sec;
        t[h].n = 0;
    }
    return ++t[h].n <= FIND_PER_SEC;
}
/* A player's relay allowance: RELAY_BPS, saved up for at most a second. */
static int relay_allowed(int side, int n)
{
    static uint64_t t_last[2];
    static double room[2];
    uint64_t t = now_ms();
    room[side] += (double)(t - t_last[side]) * RELAY_BPS / 1000.0;
    if (room[side] > RELAY_BPS) room[side] = RELAY_BPS;
    t_last[side] = t;
    if (room[side] < n) return 0;
    room[side] -= n;
    return 1;
}
static void udp_drain(void)
{
    static const uint8_t v4map[12] = { 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0xFF, 0xFF };
    uint8_t b[1600];
    int k;
    for (k = 0; k < 512; k++) {
        struct sockaddr_in6 from;
        socklen_t fl = sizeof from;
        int n = (int)recvfrom(g_us, (char *)b, sizeof b, 0, (struct sockaddr *)&from, &fl);
        int side;
        if (n < 0) break;
        g_bytes_in += (uint64_t)n;
        if (n == 8 && !memcmp(b, "MVQ1", 4)) {          /* a game looking for rooms on its networks (the F1 menu) */
            char t[200];
            int len;
            if (!find_allowed(&from)) continue;
            memcpy(t, "MVQR", 4);
            memcpy(t + 4, b + 4, 4);                    /* the asker's nonce */
            len = 8 + snprintf(t + 8, sizeof t - 8, "proto=%d\nname=%s\nplayers=%d\nmax=%d\nport=%d\nid=%s\n", PROTO, S.name,
                               room_count(), S.max_players, S.port, g_inst);
            if (len > (int)sizeof t) len = (int)sizeof t;
            sendto(g_us, t, len, 0, (struct sockaddr *)&from, fl);
            continue;
        }
        if (g_fin_known && n >= 8 && now_ms() < g_fin_until &&
            (udp_same(&g_fin_udp[0], &from) || udp_same(&g_fin_udp[1], &from))) {      /* the match just over: its finish */
            side = udp_same(&g_fin_udp[0], &from) ? 0 : 1;
            if (relay_allowed(side, n)) {
                sendto(g_us, (const char *)b, n, 0, (struct sockaddr *)&g_fin_udp[!side], sizeof g_fin_udp[!side]);
                g_bytes_out += (uint64_t)n;
                g_bytes_relay += (uint64_t)n;
            }
            continue;
        }
        if (g_m.state == MS_NONE) continue;
        if (n == 40 && !memcmp(b, "MVP1", 4)) {
            char tok[33];
            uint32_t id;
            Client *c;
            uint8_t r[10];
            memcpy(tok, b + 4, 32); tok[32] = 0;
            memcpy(&id, b + 36, 4);
            if (id != g_m.id) continue;
            for (side = 0; side < 2; side++) {
                c = by_num(g_m.num[side]);
                if (c && c->token[0] && !strcmp(c->token, tok)) break;
            }
            if (side == 2) continue;
            if (!g_m.udp_known[side] || !udp_same(&g_m.udp[side], &from)) {
                char at[64];
                struct sockaddr_storage ss;
                memset(&ss, 0, sizeof ss);
                memcpy(&ss, &from, sizeof from);
                addr_text(&ss, at, sizeof at);
                logf_("match %u: player %d's netplay is at %s port %u", g_m.id, side + 1, at, ntohs(from.sin6_port));
            }
            g_m.udp[side] = from;
            if (!g_m.regs[side]++) g_m.t_known[side] = now_ms();
            g_m.t_reg[side] = now_ms();
            g_m.udp_known[side] = 1;
            memset(r, 0, sizeof r);
            memcpy(r, "MVPE", 4);
            if (g_m.udp_known[!side] && !memcmp(g_m.udp[!side].sin6_addr.s6_addr, v4map, 12)) {
                memcpy(r + 4, &g_m.udp[!side].sin6_addr.s6_addr[12], 4);
                memcpy(r + 8, &g_m.udp[!side].sin6_port, 2);
                /* The other player runs on this server's PC (seen as 127.x): give this player the server's address
                 * as this player reaches it instead (its connection's local end), where that game is too. */
                if (r[4] == 127 && from.sin6_addr.s6_addr[12] != 127) {
                    struct sockaddr_in6 me;
                    socklen_t ml = sizeof me;
                    if (!getsockname(c->s, (struct sockaddr *)&me, &ml) && me.sin6_family == AF_INET6 &&
                        !memcmp(me.sin6_addr.s6_addr, v4map, 12))
                        memcpy(r + 4, &me.sin6_addr.s6_addr[12], 4);
                }
            }
            sendto(g_us, (const char *)r, sizeof r, 0, (struct sockaddr *)&from, fl);
            continue;
        }
        for (side = 0; side < 2; side++) if (g_m.udp_known[side] && udp_same(&g_m.udp[side], &from)) break;
        if (side == 2 || !g_m.udp_known[!side] || n < 8) continue;
        if (!g_m.relayed[0] && !g_m.relayed[1]) logf_("match %u: relaying the players' packets (no direct connection between them)", g_m.id);
        if (!relay_allowed(side, n)) {
            if (!g_m.relay_capped[side]) logf_("match %u: player %d sends more than the relay passes on (%u KB/s): the rest dropped", g_m.id, side + 1, RELAY_BPS >> 10);
            g_m.relay_capped[side] = 1;
            continue;
        }
        g_m.relayed[side] += (uint64_t)n;
        g_m.relayed_n[side]++;
        g_bytes_out += (uint64_t)n;
        g_bytes_relay += (uint64_t)n;
        sendto(g_us, (const char *)b, n, 0, (struct sockaddr *)&g_m.udp[!side], sizeof g_m.udp[!side]);
    }
}

static void on_accept(sock_t ls)
{
    for (;;) {
        struct sockaddr_storage ss;
        socklen_t sl = sizeof ss;
        sock_t s = accept(ls, (struct sockaddr *)&ss, &sl);
        int i, one = 1;
        if (s == SOCK_BAD) return;
        for (i = 0; i < MAX_CONN && g_c[i].used; i++) ;
        if (i == MAX_CONN) { sock_close(s); continue; }
        if (!S.test_unlimited && !addr_is_loopback(&ss)) {
            char ip[64];
            int k, same = 0;
            addr_text(&ss, ip, sizeof ip);
            for (k = 0; k < MAX_CONN; k++) if (g_c[k].used && !strcmp(g_c[k].ip, ip)) same++;
            if (same >= PER_IP_CONN) {
                static uint64_t t_said;
                if (now_ms() - t_said > 60000) { t_said = now_ms(); logf_("%s has %d connections open already: more refused", ip, same); }
                sock_close(s);
                continue;
            }
        }
        set_nonblock(s);
        setsockopt(s, IPPROTO_TCP, TCP_NODELAY, (const char *)&one, sizeof one);
        memset(&g_c[i], 0, sizeof g_c[i]);
        g_c[i].used = 1;
        g_c[i].s = s;
        g_c[i].t_conn = g_c[i].t_rx = now_ms();
        addr_text(&ss, g_c[i].ip, sizeof g_c[i].ip);
    }
}

static void on_readable(Client *c)
{
    uint8_t tmp[16384];
    for (;;) {
        int r = (int)recv(c->s, (char *)tmp, sizeof tmp, 0);
        if (r > 0) { buf_add(&c->in, tmp, (size_t)r); g_bytes_in += (uint64_t)r; c->t_rx = now_ms(); continue; }
        if (r == 0 || !ERR_AGAIN(sock_err())) { client_drop(c, "disconnected"); return; }
        break;
    }
    while (c->used && c->in.n >= 5) {
        uint32_t len = rd32(c->in.p);
        if (len < 1 || len > MAX_MSG) { room_leave(c, "bad data"); client_close(c, 0); return; }
        if (c->in.n < 4 + (size_t)len) break;
        on_message(c, c->in.p[4], c->in.p + 5, len - 1);
        if (!c->used) return;
        buf_drop(&c->in, 4 + (size_t)len);
    }
}

static void on_writable(Client *c)
{
    while (c->out.n) {
        int w = (int)send(c->s, (const char *)c->out.p, (int)(c->out.n > 65536 ? 65536 : c->out.n), 0);
        if (w > 0) { buf_drop(&c->out, (size_t)w); g_bytes_out += (uint64_t)w; continue; }
        if (w < 0 && ERR_AGAIN(sock_err())) return;
        client_drop(c, "disconnected");
        return;
    }
    if (c->closing) client_close(c, 0);
}

static void tick(void)
{
    uint64_t now = now_ms();
    int i;
    static uint64_t t_room;
    for (i = 0; i < MAX_CONN; i++) {
        Client *c = &g_c[i];
        if (!c->used) continue;
        if (c->mute_until && now >= c->mute_until && c->num) {   /* a spam mute over */
            c->mute_until = 0;
            chat_tell(c, "You can chat again");
            g_dirty = 1;
        }
        if (c->away) {
            if (now - c->t_away > (uint64_t)S.resume_secs * 1000u) { logf_("%s did not come back", c->name); room_leave(c, "left"); client_close(c, 0); }
            continue;
        }
        if (c->out.n > OUT_LIMIT) { logf_("%s is too far behind reading, dropped", c->name[0] ? c->name : c->ip); room_leave(c, "too slow"); client_close(c, 0); continue; }
        if (c->closing) { if (now - c->t_rx > 5000) client_close(c, 0); continue; }
        if (!c->num && now - c->t_conn > HELLO_MS) { client_close(c, 0); continue; }
        if (now - c->t_rx > IDLE_MS) { client_drop(c, "timed out"); continue; }
        if (c->num && now - c->t_ping >= PING_MS) {
            int k;
            if (c->ping_wait) { ping_note(c, 2000); usage_ping(c, -1); }   /* the last one is not back yet */
            for (k = 0; k < 8; k++) c->ping_tok[k] = (uint8_t)rand();
            c->t_ping = now;
            c->ping_wait = 1;
            send_msg(c, 'P', c->ping_tok, 8);
        }
    }
    net_look();
    if (g_m.state == MS_STARTING && now - g_m.t_start > (uint64_t)S.start_secs * 1000u) {
        if (g_m.running[0] != g_m.running[1]) match_left_early(g_m.running[0] ? 1 : 0);   /* the one who never came */
        else match_end(-1, "void-no-start");
    } else if (g_m.state != MS_NONE && now - g_m.t_start > (uint64_t)S.match_mins * 60000u) {
        match_end(-1, "void-too-long");
    } else if (g_m.state != MS_NONE && g_m.t_report && now - g_m.t_report > REPORT_WAIT_MS) {
        match_end(-1, "void-one-result");
    }
    match_lost_tick();
    bots_line();
    match_try_start();
    if ((g_dirty && now - t_room >= 250) || now - t_room > PING_MS) { send_room(); t_room = now; }   /* at most 4 a second */
}

/* the web UI, and the stats and history files it shows */
typedef struct Account Account;
typedef struct WebConn WebConn;
static void history_state_json(Buf *b, const Account *a);
static const char *history_action(const Account *a, const char *act, const char *body, WebConn *w);
static void history_get(WebConn *w, const Account *a, const char *what);
static void usage_state_json(Buf *b, int num);
static void usage_get(WebConn *w, const char *what, const char *query);
static void bots_state_json(Buf *b);
static void upd_state_json(Buf *b);
static const char *upd_action(const Account *a, const char *act);
static const char *bots_action(const Account *a, const char *act, const char *body);
static void bots_web(WebConn *w, const Account *a, const char *method, const char *what, const char *query, char *body);
#include "lobby_web.c"
#include "lobby_stats.c"
#include "lobby_net.c"
#include "lobby_usage.c"
#include "lobby_bots.c"

#ifdef _WIN32
static BOOL WINAPI on_ctrl(DWORD t) { (void)t; g_quit = 1; return TRUE; }
#else
static void on_signal(int sig) { (void)sig; g_quit = 1; }
#endif

static void default_data_dir(const char *argv0)
{
    const char *e = getenv("MVC2_LOBBY_DATA");
    if (e && *e) { snprintf(g_data, sizeof g_data, "%s", e); return; }
#ifdef _WIN32
    {
        char exe[MAX_PATH], *sl;
        (void)argv0;
        char old[MAX_PATH + 32];
        GetModuleFileNameA(NULL, exe, sizeof exe);
        if ((sl = strrchr(exe, '\\')) != NULL) *sl = 0;
        /* "server" beside the exe: beside the game, its own "data" folder is the game's. A server that already keeps
         * its settings in "data" (before 1.1.0) goes on using them. */
        snprintf(old, sizeof old, "%s\\data\\lobby.ini", exe);
        snprintf(g_data, sizeof g_data, GetFileAttributesA(old) != INVALID_FILE_ATTRIBUTES ? "%s\\data" : "%s\\server", exe);
    }
#else
    (void)argv0;
    /* root, or the service's folder open to this user: /var/lib/mvc2-lobby, as before. Anyone else (the tray on a
     * desktop, the AppImage): ~/.local/share/mvc2-server. */
    if (geteuid() == 0 || access("/var/lib/mvc2-lobby", W_OK) == 0) snprintf(g_data, sizeof g_data, "/var/lib/mvc2-lobby");
    else {
        const char *x = getenv("XDG_DATA_HOME"), *h = getenv("HOME");
        if (x && *x) snprintf(g_data, sizeof g_data, "%s/mvc2-server", x);
        else if (h && *h) {
            char share[560];
            snprintf(share, sizeof share, "%s/.local", h);
            mkdir(share, 0755);
            snprintf(share, sizeof share, "%s/.local/share", h);
            mkdir(share, 0755);
            snprintf(g_data, sizeof g_data, "%s/.local/share/mvc2-server", h);
        } else snprintf(g_data, sizeof g_data, "/var/lib/mvc2-lobby");
    }
#endif
}

#ifdef _WIN32
/* ---- Windows service -------------------------------------------------------------------------------------------- */
#include <aclapi.h>
#define SVC_NAME "MvC2Lobby"
static SERVICE_STATUS_HANDLE g_svc;
static SERVICE_STATUS g_svc_st;
static int g_svc_argc;
static char **g_svc_argv;
static int server_main(int argc, char **argv);

static volatile int g_upd_restart;     /* lobby_update.c */
static void upd_again(char **argv);

static void svc_set(DWORD state, DWORD code)
{
    g_svc_st.dwServiceType = SERVICE_WIN32_OWN_PROCESS;
    g_svc_st.dwCurrentState = state;
    g_svc_st.dwControlsAccepted = state == SERVICE_RUNNING ? SERVICE_ACCEPT_STOP | SERVICE_ACCEPT_SHUTDOWN : 0;
    g_svc_st.dwWin32ExitCode = code ? ERROR_SERVICE_SPECIFIC_ERROR : 0;
    g_svc_st.dwServiceSpecificExitCode = code;
    g_svc_st.dwWaitHint = state == SERVICE_STOP_PENDING ? 5000 : 0;
    SetServiceStatus(g_svc, &g_svc_st);
}
static DWORD WINAPI svc_ctrl(DWORD c, DWORD t, LPVOID e, LPVOID x)
{
    (void)t; (void)e; (void)x;
    if (c == SERVICE_CONTROL_STOP || c == SERVICE_CONTROL_SHUTDOWN) { g_quit = 1; svc_set(SERVICE_STOP_PENDING, 0); }
    return NO_ERROR;
}
static void WINAPI svc_main(DWORD n, LPSTR *a)
{
    int r;
    (void)n; (void)a;
    if (!(g_svc = RegisterServiceCtrlHandlerExA(SVC_NAME, svc_ctrl, NULL))) return;
    svc_set(SERVICE_RUNNING, 0);
    r = server_main(g_svc_argc, g_svc_argv);
    if (g_upd_restart) upd_again(NULL);
    svc_set(SERVICE_STOPPED, (DWORD)r);
}

static void svc_data_default(char *out, size_t n)
{
    const char *pd = getenv("ProgramData");
    snprintf(out, n, "%s\\MvC2 Lobby", pd && *pd ? pd : "C:\\ProgramData");
}

/* --install-service: the data folder (Local Service may change it), then the service, started now and with Windows. */
/* Runs a command line hidden and waits for it: its exit code, or -1. */
static int run_hidden(const char *line)
{
    STARTUPINFOA si;
    PROCESS_INFORMATION pi;
    char cmd[1600];
    DWORD code = (DWORD)-1;
    memset(&si, 0, sizeof si);
    si.cb = sizeof si;
    snprintf(cmd, sizeof cmd, "%s", line);
    if (!CreateProcessA(NULL, cmd, NULL, NULL, FALSE, CREATE_NO_WINDOW, NULL, NULL, &si, &pi)) return -1;
    WaitForSingleObject(pi.hProcess, 20000);
    GetExitCodeProcess(pi.hProcess, &code);
    CloseHandle(pi.hProcess); CloseHandle(pi.hThread);
    return (int)code;
}
#include "lobby_update.c"

/* Windows Firewall rules for the server, on every kind of network (Hamachi, Radmin and ZeroTier are often "Public"):
 * the game port, TCP and UDP, from anywhere (players, the search, netplay's help); the rest of the server (the web UI)
 * only from the local network and the VPN ranges (the web UI checks who it answers itself too). */
#define FW_RULE "MvC2 lobby server"
static const char FW_NEAR[] = "LocalSubnet,10.0.0.0/8,172.16.0.0/12,192.168.0.0/16,100.64.0.0/10,25.0.0.0/8,26.0.0.0/8,"
                              "fc00::/7,fe80::/10,2620:9b::/96";
static void fw_remove(void)
{
    run_hidden("netsh advfirewall firewall delete rule name=\"" FW_RULE " (game port)\"");
    run_hidden("netsh advfirewall firewall delete rule name=\"" FW_RULE " (local network and VPNs)\"");
}
static int fw_add(const char *exe, int port)
{
    char c[1600];
    int bad = 0;
    fw_remove();
    snprintf(c, sizeof c, "netsh advfirewall firewall add rule name=\"" FW_RULE " (game port)\" dir=in action=allow "
             "program=\"%s\" protocol=TCP localport=%d profile=any", exe, port);
    bad |= run_hidden(c) != 0;
    snprintf(c, sizeof c, "netsh advfirewall firewall add rule name=\"" FW_RULE " (game port)\" dir=in action=allow "
             "program=\"%s\" protocol=UDP localport=%d profile=any", exe, port);
    bad |= run_hidden(c) != 0;
    snprintf(c, sizeof c, "netsh advfirewall firewall add rule name=\"" FW_RULE " (local network and VPNs)\" dir=in "
             "action=allow program=\"%s\" protocol=TCP remoteip=%s profile=any", exe, FW_NEAR);
    bad |= run_hidden(c) != 0;
    return !bad;
}

static int svc_install(const char *data, int port)
{
    char exe[MAX_PATH], dir[600], cmd[1400];
    SC_HANDLE m, h;
    PSID sid = NULL;
    SID_IDENTIFIER_AUTHORITY nt = SECURITY_NT_AUTHORITY;
    EXPLICIT_ACCESSA ea;
    PACL acl = NULL;
    DWORD e;
    if (!(m = OpenSCManagerA(NULL, NULL, SC_MANAGER_CREATE_SERVICE))) {
        printf("can't open the service manager (error %lu): run this as administrator\n", GetLastError());
        return 1;
    }
    GetModuleFileNameA(NULL, exe, sizeof exe);
    if (data && *data) snprintf(dir, sizeof dir, "%s", data); else svc_data_default(dir, sizeof dir);
    CreateDirectoryA(dir, NULL);
    if (AllocateAndInitializeSid(&nt, 1, SECURITY_LOCAL_SERVICE_RID, 0, 0, 0, 0, 0, 0, 0, &sid)) {
        memset(&ea, 0, sizeof ea);
        ea.grfAccessPermissions = GENERIC_READ | GENERIC_WRITE | GENERIC_EXECUTE | DELETE;
        ea.grfAccessMode = GRANT_ACCESS;
        ea.grfInheritance = SUB_CONTAINERS_AND_OBJECTS_INHERIT;
        ea.Trustee.TrusteeForm = TRUSTEE_IS_SID;
        ea.Trustee.TrusteeType = TRUSTEE_IS_WELL_KNOWN_GROUP;
        ea.Trustee.ptstrName = (LPSTR)sid;
        {
            PACL old = NULL;
            PSECURITY_DESCRIPTOR sd = NULL;
            if (GetNamedSecurityInfoA(dir, SE_FILE_OBJECT, DACL_SECURITY_INFORMATION, NULL, NULL, &old, NULL, &sd) == ERROR_SUCCESS
                && SetEntriesInAclA(1, &ea, old, &acl) == ERROR_SUCCESS)
                SetNamedSecurityInfoA(dir, SE_FILE_OBJECT, DACL_SECURITY_INFORMATION, NULL, NULL, acl, NULL);
            if (sd) LocalFree(sd);
        }
        if (acl) LocalFree(acl);
        FreeSid(sid);
    }
    if (port) snprintf(cmd, sizeof cmd, "\"%s\" --service --data \"%s\" --port %d", exe, dir, port);
    else snprintf(cmd, sizeof cmd, "\"%s\" --service --data \"%s\"", exe, dir);
    h = CreateServiceA(m, SVC_NAME, "MvC2 lobby server", SERVICE_ALL_ACCESS, SERVICE_WIN32_OWN_PROCESS, SERVICE_AUTO_START,
                       SERVICE_ERROR_NORMAL, cmd, NULL, NULL, NULL, "NT AUTHORITY\\LocalService", NULL);
    if (!h) {
        e = GetLastError();
        printf(e == ERROR_SERVICE_EXISTS ? "the service is already installed (--uninstall-service removes it)\n"
                                         : "can't make the service (error %lu)\n", e);
        CloseServiceHandle(m);
        return 1;
    }
    {
        SERVICE_DESCRIPTIONA d = { "The MvC2 recomp's lobby room (quarters): the line, matches, chat, spectators, stats." };
        SERVICE_FAILURE_ACTIONSA fa;
        SC_ACTION act[2] = { { SC_ACTION_RESTART, 5000 }, { SC_ACTION_RESTART, 60000 } };
        ChangeServiceConfig2A(h, SERVICE_CONFIG_DESCRIPTION, &d);
        memset(&fa, 0, sizeof fa);
        fa.dwResetPeriod = 86400; fa.cActions = 2; fa.lpsaActions = act;
        ChangeServiceConfig2A(h, SERVICE_CONFIG_FAILURE_ACTIONS, &fa);
    }
    if (fw_add(exe, port ? port : 7400))
        printf("Windows Firewall: the game port (TCP and UDP %d) is open on every network, VPNs included; the web UI only "
               "to the local network and VPNs\n", port ? port : 7400);
    else printf("Windows Firewall: could not add the rules: let TCP and UDP %d in yourself\n", port ? port : 7400);
    if (!StartServiceA(h, 0, NULL)) printf("installed, but it did not start (error %lu): see %s\\lobby.log\n", GetLastError(), dir);
    else printf("installed and started. Data and log (lobby.log): %s\n"
                "The web UI's first password is in lobby.log. Forward only the game port on the router, never the web UI's.\n", dir);
    CloseServiceHandle(h);
    CloseServiceHandle(m);
    return 0;
}

static int svc_uninstall(void)
{
    SC_HANDLE m, h;
    SERVICE_STATUS st;
    int k;
    if (!(m = OpenSCManagerA(NULL, NULL, SC_MANAGER_CONNECT))) { printf("can't open the service manager: run this as administrator\n"); return 1; }
    if (!(h = OpenServiceA(m, SVC_NAME, SERVICE_STOP | SERVICE_QUERY_STATUS | DELETE))) {
        printf("the service is not installed (or run this as administrator)\n");
        CloseServiceHandle(m);
        return 1;
    }
    if (ControlService(h, SERVICE_CONTROL_STOP, &st))
        for (k = 0; k < 50 && QueryServiceStatus(h, &st) && st.dwCurrentState != SERVICE_STOPPED; k++) Sleep(200);
    printf(DeleteService(h) ? "removed (the data folder is kept)\n" : "can't remove it (error %lu)\n", GetLastError());
    fw_remove();
    CloseServiceHandle(h);
    CloseServiceHandle(m);
    return 0;
}

#ifdef MVC2_TRAY
static void tray_server_tick(void);
#include "lobby_tray.c"
#endif

int main(int argc, char **argv)
{
    int i, port = 0;
    const char *data = NULL;
    if (argc >= 2 && !strcmp(argv[1], "--version")) { printf("mvc2_lobby %s\n", LOBBY_VERSION); return 0; }
#ifdef MVC2_TRAY
    if (tray_wants_icon(argc, argv)) return tray_main(argc, argv);
    tray_console(argc, argv);
#endif
    for (i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--data") && i + 1 < argc) data = argv[i + 1];
        if (!strcmp(argv[i], "--port") && i + 1 < argc) port = atoi(argv[i + 1]);
    }
    for (i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--install-service")) return svc_install(data, port);
        if (!strcmp(argv[i], "--uninstall-service")) return svc_uninstall();
        if (!strcmp(argv[i], "--service")) {
            SERVICE_TABLE_ENTRYA t[] = { { SVC_NAME, svc_main }, { NULL, NULL } };
            g_service = 1;
            g_svc_argc = argc; g_svc_argv = argv;
            if (!StartServiceCtrlDispatcherA(t)) { printf("--service is for the service manager (--install-service installs it)\n"); return 1; }
            return 0;
        }
    }
    i = server_main(argc, argv);
    if (g_upd_restart) upd_again(argv);
    return i;
}
#else
static int server_main(int argc, char **argv);
#include "lobby_update.c"
#include "lobby_tray_linux.c"
int main(int argc, char **argv)
{
    int rc;
    int i;
    if (argc >= 2 && !strcmp(argv[1], "--version")) { printf("mvc2_lobby %s\n", LOBBY_VERSION); return 0; }
    {   /* the LCD HAT's hub (lcd_hub_main.c): this program installed as lcd-hub, or --lcd-hub */
        const char *b = strrchr(argv[0], '/');
        if (!strcmp(b ? b + 1 : argv[0], "lcd-hub") || (argc >= 2 && !strcmp(argv[1], "--lcd-hub"))) return lcd_hub_main(argc, argv);
    }
    if (argc >= 2 && !strcmp(argv[1], "console")) return lx_console_client(argc, argv);
    for (i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--install-service")) return lx_service_install(argc, argv);
        if (!strcmp(argv[i], "--uninstall-service")) return lx_service_uninstall();
    }
    rc = server_main(argc, argv);
    lx_end(rc);
    if (g_upd_restart) upd_again(argv);
    if (lx_lcd_restart) {                               /* the LCD's "Restart the server": this program again */
        execv("/proc/self/exe", argv);
        perror("restart");
    }
    /* The console's thread waits in a read of stdin and has its lock, which exit() would wait for: out without it. */
    fflush(stdout); fflush(stderr);
    _exit(rc);
}
#endif

/* The program's name as it was started, for the usage text: mvc2_lobby, mvc2_server_cli. */
static const char *prog_name(const char *argv0)
{
    static char n[64];
    const char *b = argv0, *p;
    char *dot;
    for (p = argv0; *p; p++) if (*p == '/' || *p == '\\') b = p + 1;
    snprintf(n, sizeof n, "%s", *b ? b : "mvc2_lobby");
    dot = strrchr(n, '.');
    if (dot && (!strcmp(dot, ".exe") || !strcmp(dot, ".EXE"))) *dot = 0;
    return n;
}

static int server_main(int argc, char **argv)
{
    sock_t ls;
    int i, port_arg = 0;
#ifdef _WIN32
    WSADATA wd;
    WSAStartup(MAKEWORD(2, 2), &wd);
    {   /* once (the tray's thread may run this after its window has queued a command) */
        static int ready;
        if (!ready) { InitializeCriticalSection(&g_cmd_lock); ready = 1; }
    }
    if (!g_service) SetConsoleCtrlHandler(on_ctrl, TRUE);
    else {
        char d[MAX_PATH];
        svc_data_default(d, sizeof d);
        snprintf(g_data, sizeof g_data, "%s", d);
    }
#else
    signal(SIGINT, on_signal);
    signal(SIGTERM, on_signal);
    signal(SIGPIPE, SIG_IGN);
    /* An empty TZ (Unraid passes TZ= when no zone is set) means UTC to the C library: drop it so the log uses
       /etc/localtime, the host's zone when the container maps it. */
    if (getenv("TZ") && !getenv("TZ")[0]) unsetenv("TZ");
    tzset();
#endif
#ifdef _WIN32
    if (!g_service)
#endif
    default_data_dir(argv[0]);
    for (i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--data") && i + 1 < argc) snprintf(g_data, sizeof g_data, "%s", argv[++i]);
        else if (!strcmp(argv[i], "--port") && i + 1 < argc) port_arg = atoi(argv[++i]);
        else if (!strcmp(argv[i], "--service") || !strcmp(argv[i], "-cli") || !strcmp(argv[i], "--cli") || !strcmp(argv[i], "/cli")
                 || !strcmp(argv[i], "--headless")) continue;
        else {
            printf(
#ifdef MVC2_TRAY
                   "usage: mvc2_server [--data <folder>] [--port <n>]          (the icon in the notification area)\n"
                   "       mvc2_server -cli [--data <folder>] [--port <n>]     (in a console window; Ctrl+C stops it)\n"
                   "       mvc2_server --install-service [--data <folder>] [--port <n>]   (as administrator)\n"
                   "       mvc2_server --uninstall-service\n"
#elif !defined(_WIN32)
                   "usage: %s [--data <folder>] [--port <n>]            (on a desktop, with an icon in the tray)\n"
                   "       %s --headless [--data <folder>] [--port <n>] (no desktop: in this terminal only; also -cli)\n"
                   "       %s console [--data <folder>] [command]       (the running server's console)\n"
                   "       sudo %s --install-service [--data <folder>] [--port <n>] [--web-access local|lan|vpn|lan+vpn]\n"
                   "                                     [--init systemd|sysv] [--lcd]  (headless at boot: a systemd or SysVinit\n"
                   "                                     service; --lcd: a Raspberry Pi's Waveshare 1.3inch LCD HAT)\n"
                   "       sudo %s --uninstall-service\n"
#else
                   "usage: %s [--data <folder>] [--port <n>]\n"
#ifdef _WIN32
                   "       %s --install-service [--data <folder>] [--port <n>]   (as administrator)\n"
                   "       %s --uninstall-service\n"
#endif
#endif
#if !defined(MVC2_TRAY)
                   , prog_name(argv[0]), prog_name(argv[0]), prog_name(argv[0])
#if !defined(_WIN32)
                   , prog_name(argv[0]), prog_name(argv[0])
#endif
#endif
                   );
            return 2;
        }
    }
    make_dir(g_data);
#ifndef _WIN32
    if (lx_start(argc, argv)) return 3;              /* one server per data folder */
#endif
#ifdef _WIN32
    if (g_service) {                                  /* no console: the log goes to a file */
        char lp[600];
        path_of(lp, sizeof lp, "lobby.log");
        if (!freopen(lp, "a", stdout)) { /* nowhere to log */ }
    }
#endif
    settings_load();
    if (port_arg) S.port = port_arg;
    bans_load();
    srand((unsigned)time(NULL));
    ls = listen_on(S.port);
    if (ls == SOCK_BAD) { logf_("can't listen on port %d (in use?)", S.port); return 1; }
    g_us = udp_on(S.port);
    if (g_us == SOCK_BAD) logf_("can't use UDP port %d: players' games connect only directly", S.port);
    snprintf(g_inst, sizeof g_inst, "%llx", (unsigned long long)(now_ms() * 2654435761ull ^ (uint64_t)time(NULL) << 20 ^ (uint64_t)(uintptr_t)&S));
    logf_("MvC2 lobby " LOBBY_VERSION " \"%s\" on port %d, data in %s, room size %d (type help for commands)", S.name, S.port, g_data, S.max_players);
    web_init();
    stats_init();
    usage_init();
    bots_init();
    vpn_report(S.port);
    {
#ifdef _WIN32
        HANDLE th = CreateThread(NULL, 0, stdin_thread, NULL, 0, NULL);
        if (th) CloseHandle(th);
#else
        pthread_t th;
        if (!pthread_create(&th, NULL, stdin_thread, NULL)) pthread_detach(th);
#endif
    }
    while (!g_quit) {
        struct pollfd pf[MAX_CONN + WEB_MAX + 4];
        int map[MAX_CONN + WEB_MAX + 4], n = 0, r;
#ifndef _WIN32
        if (lx_wake_fd() >= 0) { pf[n].fd = lx_wake_fd(); pf[n].events = POLLIN; pf[n].revents = 0; map[n++] = -4; }
#endif
        if (g_us != SOCK_BAD) { udp_drain(); pf[n].fd = g_us; pf[n].events = POLLIN; pf[n].revents = 0; map[n++] = -3; }
        pf[n].fd = ls; pf[n].events = POLLIN; pf[n].revents = 0; map[n++] = -1;
        for (i = 0; i < MAX_CONN; i++) {
            if (!g_c[i].used || g_c[i].away) continue;
            pf[n].fd = g_c[i].s;
            pf[n].events = (short)((g_c[i].closing ? 0 : POLLIN) | (g_c[i].out.n ? POLLOUT : 0));
            pf[n].revents = 0;
            map[n++] = i;
        }
        n = web_poll_fill(pf, map, n);
        {   /* standby: nobody here, no match, no web page open: wake every 2 s, not 20 times a second (any packet,
               connection or web visit still wakes it at once) */
            int idle = g_m.state == MS_NONE && !web_any();
            for (i = 0; i < MAX_CONN && idle; i++) if (g_c[i].used) idle = 0;
            r = poll_fn(pf, (unsigned)n, idle ? 2000 : 50);
        }
        if (r > 0) {
            for (i = 0; i < n; i++) {
                Client *c;
                if (!pf[i].revents) continue;
                if (map[i] == -3) { udp_drain(); continue; }
#ifndef _WIN32
                if (map[i] == -4) { lx_wake_drain(); continue; }
#endif
                if (map[i] == -1) { on_accept(ls); continue; }
                if (map[i] < -1) { web_poll_event(map[i], pf[i].revents); continue; }
                c = &g_c[map[i]];
                if (!c->used) continue;
                if (pf[i].revents & (POLLIN | POLLERR | POLLHUP)) on_readable(c);
                if (c->used && (pf[i].revents & POLLOUT)) on_writable(c);
            }
        }
        for (i = 0; i < MAX_CONN; i++) if (g_c[i].used && !g_c[i].away && g_c[i].out.n) on_writable(&g_c[i]);
        web_flush();
        for (;;) {                                  /* console commands */
            char line[512];
            int have = 0;
            CMD_LOCK();
            if (g_cmd_tail != g_cmd_head) {
                snprintf(line, sizeof line, "%s", g_cmd[g_cmd_tail]);
                memset(g_cmd[g_cmd_tail], 0, sizeof g_cmd[0]);       /* a password from the tray stays nowhere */
                g_cmd_tail = (g_cmd_tail + 1) % 16;
                have = 1;
            }
            CMD_UNLOCK();
            if (!have) break;
            if (line[0] == 0x1e) { web_tray_cmd(line + 1); memset(line, 0, sizeof line); continue; }
#ifndef _WIN32
            if (line[0] == 0x1d) { lx_cmd_mark(line); continue; }   /* a one-command console's command is done */
#endif
            console_cmd(line);
        }
        tick();
        web_tick();
        usage_tick();
        bots_tick();
        upd_tick();
#ifdef MVC2_TRAY
        tray_server_tick();
#elif !defined(_WIN32)
        lx_tick();
#endif
    }
    logf_("shutting down");
    bots_stop();
    usage_stop();
    for (i = 0; i < MAX_CONN; i++) if (g_c[i].used && !g_c[i].away) { send_text(&g_c[i], 'O', "the server is closing"); on_writable(&g_c[i]); client_close(&g_c[i], 0); }
    settings_save();
    sock_close(ls);
    return 0;
}
