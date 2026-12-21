/* mvc2_phone.c -- chat from a phone, through this PC: the room panel's "Chat on your phone" (mvc2_panel.c).
 *
 * The room's window (the lobby process, mvc2_room.c) serves a small page to phones on this PC's own network: a QR
 * code of http://<this PC's address>:<port>/p#<code>. The phone talks only to this PC, which posts its lines through
 * its own room connection (mvc2_room_chat), so the room server opens nothing for phones and its address is never in
 * the code. The server's limits are the same as for lines typed in the game (it sees no difference).
 *
 * Started the first time the button is used (mvc2_phone_open), on the first free TCP port from PHONE_PORT; one thread
 * answers one request at a time:
 *   GET  /p             the page (resources/phone_chat.html)
 *   GET  /p/api/chat    the room's name, this player's, and the chat (the page asks every 2 s)
 *   POST /p/api/say     text=: a line as this player
 * The code is 32 random hex digits, made again at each opening (the old one ends); it is in the address's #part, so
 * the page sends it as X-MVC2-Phone and it is never in a request line. Only addresses of private networks are
 * answered (a home network, a VPN's), whatever a router forwards. Plain HTTP, as the game's own connections. The
 * Windows Firewall rule for the game (mvc2_firewall.c: the program, TCP in, every port) lets phones in.
 */
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <bcrypt.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>
#include "mvc2_room.h"
#include "phone_chat_html.h"         /* generated from resources/phone_chat.html: PHONE_HTML, PHONE_HTML_LEN */

#pragma comment(lib, "ws2_32.lib")
#pragma comment(lib, "bcrypt.lib")

#define PHONE_PORT  7402             /* the first one tried; the next 15 if taken (another game on this PC) */
#define REQ_MAX     16384

static CRITICAL_SECTION s_cs;
static volatile LONG s_started;
static SOCKET s_ls = INVALID_SOCKET;
static int s_port;
static char s_code[33];

/* A private network's address (where a phone on the same Wi-Fi or VPN comes from), IPv4 in network order. */
static int private_addr(uint32_t ip_be)
{
    uint32_t a = ntohl(ip_be);
    return (a >> 24) == 10 || (a >> 24) == 127 || (a >> 20) == 0xAC1 || (a >> 16) == 0xC0A8 || (a >> 16) == 0xA9FE
        || (a >> 22) == (100u << 2 | 1);                     /* 10/8, 127/8, 172.16/12, 192.168/16, 169.254/16, 100.64/10 */
}

static void new_code(void)
{
    uint8_t r[16];
    int i;
    BCryptGenRandom(NULL, r, sizeof r, BCRYPT_USE_SYSTEM_PREFERRED_RNG);
    EnterCriticalSection(&s_cs);
    for (i = 0; i < 16; i++) sprintf(s_code + i * 2, "%02x", r[i]);
    LeaveCriticalSection(&s_cs);
    SecureZeroMemory(r, sizeof r);
}

static int code_ok(const char *c)
{
    int ok, i, d = 0;
    EnterCriticalSection(&s_cs);
    ok = s_code[0] && strlen(c) == 32;
    for (i = 0; ok && i < 32; i++) d |= c[i] ^ s_code[i];   /* the same time whatever matches */
    LeaveCriticalSection(&s_cs);
    return ok && !d;
}

/* ---- a small HTTP answer -------------------------------------------------------------------------------------------- */
typedef struct { char *p; size_t n, cap; } Out;
static void out_add(Out *o, const char *s, size_t n)
{
    if (o->n + n + 1 > o->cap) {
        size_t c = o->cap ? o->cap * 2 : 4096;
        char *q;
        while (c < o->n + n + 1) c *= 2;
        if (!(q = (char *)realloc(o->p, c))) return;
        o->p = q; o->cap = c;
    }
    memcpy(o->p + o->n, s, n);
    o->n += n;
    o->p[o->n] = 0;
}
static void out_str(Out *o, const char *s) { out_add(o, s, strlen(s)); }
static void out_json(Out *o, const char *s)                  /* a JSON string, quoted */
{
    char e[8];
    out_add(o, "\"", 1);
    for (; *s; s++) {
        unsigned char c = (unsigned char)*s;
        if (c == '"' || c == '\\') { e[0] = '\\'; e[1] = (char)c; out_add(o, e, 2); }
        else if (c < 0x20) { snprintf(e, sizeof e, "\\u%04x", c); out_str(o, e); }
        else out_add(o, (const char *)&c, 1);
    }
    out_add(o, "\"", 1);
}

static void send_all(SOCKET s, const char *p, size_t n)
{
    while (n) {
        int w = send(s, p, (int)(n > 65536 ? 65536 : n), 0);
        if (w <= 0) return;
        p += w; n -= (size_t)w;
    }
}
static void reply(SOCKET s, int code, const char *ctype, const void *body, size_t n, const char *extra)
{
    char h[600];
    const char *st = code == 200 ? "OK" : code == 401 ? "Unauthorized" : code == 404 ? "Not Found" : code == 503 ? "Service Unavailable" : "Bad Request";
    int k = snprintf(h, sizeof h, "HTTP/1.1 %d %s\r\nContent-Type: %s\r\nContent-Length: %u\r\nCache-Control: no-store\r\n"
                     "X-Content-Type-Options: nosniff\r\nX-Frame-Options: DENY\r\nReferrer-Policy: no-referrer\r\nConnection: close\r\n%s\r\n",
                     code, st, ctype, (unsigned)n, extra ? extra : "");
    send_all(s, h, (size_t)k);
    if (n) send_all(s, (const char *)body, n);
}
static void reply_err(SOCKET s, int code, const char *msg)
{
    Out o = { 0 };
    out_str(&o, "{\"error\":");
    out_json(&o, msg);
    out_str(&o, "}");
    reply(s, code, "application/json", o.p, o.n, NULL);
    free(o.p);
}

static void header(const char *head, const char *name, char *out, size_t n)
{
    size_t nl = strlen(name);
    const char *p = head;
    out[0] = 0;
    while ((p = strstr(p, "\r\n")) != NULL) {
        p += 2;
        if (!_strnicmp(p, name, nl) && p[nl] == ':') {
            const char *v = p + nl + 1, *e;
            while (*v == ' ') v++;
            e = strstr(v, "\r\n");
            snprintf(out, n, "%.*s", (int)(e ? e - v : (ptrdiff_t)strlen(v)), v);
            return;
        }
    }
}

/* text= from a form body, decoded; control characters dropped. */
static void form_text(const char *body, char *out, size_t n)
{
    const char *p = strstr(body, "text=");
    size_t k = 0;
    out[0] = 0;
    if (!p || (p != body && p[-1] != '&')) return;
    for (p += 5; *p && *p != '&' && k + 1 < n; p++) {
        int c = (unsigned char)*p;
        if (c == '+') c = ' ';
        else if (c == '%' && isxdigit((unsigned char)p[1]) && isxdigit((unsigned char)p[2])) {
            char h[3] = { p[1], p[2], 0 };
            c = (int)strtol(h, NULL, 16);
            p += 2;
        }
        if (c >= 0x20 && c != 0x7F) out[k++] = (char)c;
    }
    out[k] = 0;
}

static void chat_json(SOCKET s)
{
    RoomView *v = (RoomView *)malloc(sizeof *v);
    Out o = { 0 };
    char t[64];
    int k, first = 1, muted = 0;
    if (!v) { reply_err(s, 503, "busy"); return; }
    if (!mvc2_room_view_copy(v)) { free(v); reply_err(s, 503, "This game is not in a room any more"); return; }
    for (k = 0; k < v->npeople; k++) if (v->people[k].num == v->you && strchr(v->people[k].flags, 'M')) muted = 1;
    out_str(&o, "{\"room\":"); out_json(&o, v->room);
    out_str(&o, ",\"you\":"); out_json(&o, v->you_name);
    snprintf(t, sizeof t, ",\"num\":%d,\"muted\":%d,\"connected\":%d,\"chat\":[", v->you, muted, v->connected);
    out_str(&o, t);
    for (k = v->nchat - 1; k >= 0; k--) {                    /* oldest first */
        const RoomChat *c = &v->chat[(v->chat_pos - 1 - k + ROOM_CHAT) % ROOM_CHAT];
        if (c->deleted) continue;
        snprintf(t, sizeof t, "%s{\"id\":%u,\"from\":%d,\"admin\":%d,\"name\":", first ? "" : ",", c->id, c->from, c->admin);
        out_str(&o, t);
        out_json(&o, c->name);
        out_str(&o, ",\"text\":");
        out_json(&o, c->text);
        out_str(&o, "}");
        first = 0;
    }
    out_str(&o, "]}");
    reply(s, 200, "application/json", o.p, o.n, NULL);
    free(o.p);
    free(v);
}

static void answer(SOCKET s, const char *req, size_t hl, const char *body)
{
    char method[8], path[128], code[40], head[REQ_MAX + 1];
    snprintf(head, sizeof head, "%.*s", (int)hl, req);
    if (sscanf(head, "%7s %127s", method, path) != 2) { reply_err(s, 400, "bad request"); return; }
    { char *q = strchr(path, '?'); if (q) *q = 0; }
    if (!strcmp(method, "GET") && !strcmp(path, "/p")) {
        reply(s, 200, "text/html; charset=utf-8", PHONE_HTML, PHONE_HTML_LEN,
              "Content-Security-Policy: default-src 'self'; script-src 'unsafe-inline'; style-src 'unsafe-inline'; frame-ancestors 'none'\r\n");
        return;
    }
    if (strncmp(path, "/p/api/", 7)) { reply_err(s, 404, "not found"); return; }
    header(head, "X-MVC2-Phone", code, sizeof code);
    if (!code_ok(code)) { reply_err(s, 401, "This chat link has ended: get a new QR code from the game"); return; }
    if (!strcmp(method, "GET") && !strcmp(path, "/p/api/chat")) { chat_json(s); return; }
    if (!strcmp(method, "POST") && !strcmp(path, "/p/api/say")) {
        char text[320];
        form_text(body, text, sizeof text);
        if (!text[0]) { reply_err(s, 400, "nothing to send"); return; }
        if (!mvc2_room_active()) { reply_err(s, 503, "This game is not in a room any more"); return; }
        mvc2_room_chat(text);                                /* the server's answer (slow down, muted) comes as a chat line */
        reply(s, 200, "application/json", "{\"ok\":true}", 11, NULL);
        return;
    }
    reply_err(s, 404, "not found");
}

static void serve(SOCKET s)
{
    static char buf[REQ_MAX + 1];
    size_t n = 0, hl = 0, blen = 0;
    DWORD to = 3000;
    setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, (const char *)&to, sizeof to);
    setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, (const char *)&to, sizeof to);
    for (;;) {
        int r = recv(s, buf + n, (int)(REQ_MAX - n), 0);
        char *e;
        if (r <= 0) return;
        n += (size_t)r;
        buf[n] = 0;
        if (!hl && (e = strstr(buf, "\r\n\r\n")) != NULL) {
            char cl[24];
            hl = (size_t)(e - buf) + 4;
            header(buf, "Content-Length", cl, sizeof cl);
            blen = (size_t)atol(cl);
            if (hl + blen > REQ_MAX) { reply_err(s, 400, "too big"); return; }
        }
        if (hl && n >= hl + blen) break;
        if (n >= REQ_MAX) { reply_err(s, 400, "too big"); return; }
    }
    buf[hl + blen] = 0;
    answer(s, buf, hl, buf + hl);
}

static DWORD WINAPI phone_thread(LPVOID unused)
{
    (void)unused;
    for (;;) {
        struct sockaddr_in from;
        int fl = sizeof from;
        SOCKET s = accept(s_ls, (struct sockaddr *)&from, &fl);
        if (s == INVALID_SOCKET) { Sleep(100); continue; }
        if (from.sin_family == AF_INET && private_addr(from.sin_addr.s_addr)) serve(s);
        shutdown(s, SD_SEND);
        closesocket(s);
    }
}

/* This PC's address on its network: the one it would use to reach outside (a UDP "connect" sends nothing). */
static int lan_addr(char *out, size_t n)
{
    SOCKET u = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    struct sockaddr_in to, me;
    int ml = sizeof me, ok = 0;
    memset(&to, 0, sizeof to);
    to.sin_family = AF_INET;
    to.sin_port = htons(9);
    to.sin_addr.s_addr = htonl(0xC0000201u);                 /* 192.0.2.1, a documentation address */
    if (u != INVALID_SOCKET && !connect(u, (struct sockaddr *)&to, sizeof to) && !getsockname(u, (struct sockaddr *)&me, &ml)
        && me.sin_addr.s_addr && private_addr(me.sin_addr.s_addr) && (ntohl(me.sin_addr.s_addr) >> 24) != 127) {
        snprintf(out, n, "%s", inet_ntoa(me.sin_addr));
        ok = 1;
    }
    if (u != INVALID_SOCKET) closesocket(u);
    return ok;
}

/* The button: starts the page's server if it is not yet, and makes a new code (the old one ends). 0 if it could not. */
int mvc2_phone_open(void)
{
    if (InterlockedCompareExchange(&s_started, 1, 0) == 0) {
        WSADATA w;
        int p;
        HANDLE th;
        InitializeCriticalSection(&s_cs);
        WSAStartup(MAKEWORD(2, 2), &w);
        for (p = PHONE_PORT; p < PHONE_PORT + 16 && s_ls == INVALID_SOCKET; p++) {
            struct sockaddr_in a;
            SOCKET s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
            BOOL excl = TRUE;
            if (s == INVALID_SOCKET) break;
            setsockopt(s, SOL_SOCKET, SO_EXCLUSIVEADDRUSE, (const char *)&excl, sizeof excl);
            memset(&a, 0, sizeof a);
            a.sin_family = AF_INET;
            a.sin_port = htons((u_short)p);
            a.sin_addr.s_addr = htonl(INADDR_ANY);
            if (!bind(s, (struct sockaddr *)&a, sizeof a) && !listen(s, 8)) { s_ls = s; s_port = p; }
            else closesocket(s);
        }
        if (s_ls == INVALID_SOCKET) { fprintf(stderr, "[PHONE] no free port from %d for the phone chat page\n", PHONE_PORT); return 0; }
        th = CreateThread(NULL, 0, phone_thread, NULL, 0, NULL);
        if (th) CloseHandle(th);
        fprintf(stderr, "[PHONE] the phone chat page is on port %d\n", s_port);
        InterlockedExchange(&s_started, 2);
    }
    if (s_started != 2) return 0;
    new_code();
    return 1;
}

/* The QR code's address: http://<this PC>:<port>/p#<code>; 0 if there is none (not opened, or no network). */
int mvc2_phone_url(char *out, size_t n)
{
    char ip[64];
    if (s_started != 2 || !lan_addr(ip, sizeof ip)) return 0;
    EnterCriticalSection(&s_cs);
    snprintf(out, n, "http://%s:%d/p#%s", ip, s_port, s_code);
    LeaveCriticalSection(&s_cs);
    return 1;
}
