/*
 * lobby_web.c -- the operator's and moderators' web UI (docs/LOBBY.md, "The web UI"). Included by mvc2_lobby.c.
 *
 * A small HTTP/1.1 server on its own port (web_port, default 7401): the page (webui.html, built in), a JSON API and a
 * Server-Sent Events stream that pushes the room to the page whenever it changes.
 *
 * - Network access: only from the networks the operator chose (web_access: local, lan, vpn, lan+vpn; "tailscale" is vpn; the
 *   server's own PC always). A visitor from anywhere else is disconnected before any page or login.
 * - Accounts (accounts.txt): the operator and moderators, passwords as PBKDF2-HMAC-SHA-256 with a random salt. On first
 *   run an account "operator" is made with MVC2_LOBBY_ADMIN_PASSWORD, or a random password printed in the log.
 * - Sessions (sessions.txt): a random token in an HttpOnly, SameSite=Strict cookie, kept 30 days from last use, so a
 *   phone stays signed in across server restarts until it signs out or the operator signs it out.
 * - Requests that change anything are POSTs carrying the header X-MVC2 (a page on another site cannot send it without
 *   the server's permission, which it never gives) and a form-encoded body.
 * - Failed logins: 5 a minute per address.
 */
#include "webui_html.h"     /* generated from webui.html: WEBUI_HTML, WEBUI_HTML_LEN */

#define WEB_MAX        48
#define WEB_REQ_MAX    (64 * 1024)
#define BRAIN_BYTES    (3u << 20)          /* the bots' brain file (lobby_bots.c) */
#define PBKDF2_ITERS   60000
#define SESSION_DAYS   30

struct Account { char name[33]; int role; int stats; char salt[33]; char hash[65]; };   /* role: 1 operator, 2 moderator */
enum { ROLE_OP = 1, ROLE_MOD = 2 };
static Account g_acc[64];
static int g_nacc;

typedef struct { char tok[65]; char acct[33]; long long created, last; char ip[64]; } Session;
static Session g_ses[256];
static int g_nses;

struct WebConn {
    int used;
    sock_t s;
    char ip[64];
    Buf in, out;
    int sse;                 /* an event stream: the room is pushed to it */
    char tok[65];
    uint64_t t_conn, t_alive;
    uint32_t last_hash;
    int closing;
};
static WebConn g_w[WEB_MAX];
static sock_t g_wls = SOCK_BAD;

typedef struct { char ip[64]; uint64_t t[5]; } LoginFails;
static LoginFails g_fails[32];

/* The tray (lobby_tray.c, lobby_tray_linux.c). Its first run makes the operator with no password: the tray's
 * "Open the web page (create a password to enable)" asks for one. A server without the tray makes a random one and
 * prints it, as before. The tray signs browsers in with one-time codes, /k/<code>: Open the web page on this PC, the
 * QR code on a phone. A code works once and for 3 minutes; the tray's thread makes them (under CMD_LOCK). */
static int g_web_tray;
static volatile int g_web_has_pw;            /* an operator has a password (the tray's menu) */
static volatile int g_web_lan;               /* the local network may open the page (the QR window) */
typedef struct { char code[25]; uint64_t t; int used; char who[64]; } SignCode;
static SignCode g_codes[8];

static double g_cpu_pct;
static double g_out_kbs;

/* ---------------------------------------------------------------------------------------------------------------- */
/* who may connect */

enum { NET_LOCAL = 1, NET_LAN = 2, NET_VPN = 4 };

/* ip: who connected; here: the address of this machine it came in on. A VPN's range counts only when both are in it. */
static int net_class(const char *ip, const char *here)
{
    uint8_t a[16];
    int v = vpn_range(ip);
    if (v != VPN_NONE) return v == vpn_range(here) ? NET_VPN : 0;
    if (inet_pton(AF_INET, ip, a) == 1) {
        if (a[0] == 127) return NET_LOCAL;
        if (a[0] == 10 || (a[0] == 172 && (a[1] & 0xF0) == 16) || (a[0] == 192 && a[1] == 168) || (a[0] == 169 && a[1] == 254)) return NET_LAN;
        return 0;
    }
    if (inet_pton(AF_INET6, ip, a) == 1) {
        static const uint8_t lo[16] = { 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1 };
        if (!memcmp(a, lo, 16)) return NET_LOCAL;
        if ((a[0] & 0xFE) == 0xFC || (a[0] == 0xFE && (a[1] & 0xC0) == 0x80)) return NET_LAN;   /* fc00::/7, fe80::/10 */
    }
    return 0;
}

static int web_allowed(const char *ip, const char *here)
{
    int allow = NET_LOCAL, c = net_class(ip, here);
    if (strstr(S.web_access, "lan")) allow |= NET_LAN;
    if (strstr(S.web_access, "tailscale") || strstr(S.web_access, "vpn")) allow |= NET_VPN;
    return (c & allow) != 0;
}

/* ---------------------------------------------------------------------------------------------------------------- */
/* accounts and sessions */

static void accounts_save(void)
{
    char p[600];
    FILE *f;
    int i;
    path_of(p, sizeof p, "accounts.txt");
    if (!(f = fopen(p, "w"))) return;
    fprintf(f, "# web UI accounts: name, role (1 operator, 2 moderator), can change stats and history, salt, PBKDF2-SHA-256 (%d)\n", PBKDF2_ITERS);
    for (i = 0; i < g_nacc; i++) fprintf(f, "%s\t%d\t%d\t%s\t%s\n", g_acc[i].name, g_acc[i].role, g_acc[i].stats, g_acc[i].salt, g_acc[i].hash);
    fclose(f);
}

static void sessions_save(void)
{
    char p[600];
    FILE *f;
    int i;
    path_of(p, sizeof p, "sessions.txt");
    if (!(f = fopen(p, "w"))) return;
    for (i = 0; i < g_nses; i++) fprintf(f, "%s\t%s\t%lld\t%lld\t%s\n", g_ses[i].tok, g_ses[i].acct, g_ses[i].created, g_ses[i].last, g_ses[i].ip);
    fclose(f);
}

static int split_tabs(char *line, char **fld, int max)
{
    int n = 0;
    char *nl = strpbrk(line, "\r\n");
    if (nl) *nl = 0;
    while (n < max) { fld[n++] = line; line = strchr(line, '\t'); if (!line) break; *line++ = 0; }
    return n;
}

static Account *acct_find(const char *name)
{
    int i;
    for (i = 0; i < g_nacc; i++) if (!strcmp(g_acc[i].name, name)) return &g_acc[i];
    return NULL;
}

static void acct_set_password(Account *a, const char *pw)
{
    uint8_t salt[16], h[32];
    random_bytes(salt, sizeof salt);
    pbkdf2_sha256(pw, salt, sizeof salt, PBKDF2_ITERS, h);
    to_hex(salt, sizeof salt, a->salt);
    to_hex(h, sizeof h, a->hash);
}

static int acct_check(const Account *a, const char *pw)
{
    uint8_t salt[16], want[32], h[32];
    if (!from_hex(a->salt, salt, sizeof salt) || !from_hex(a->hash, want, sizeof want)) return 0;
    pbkdf2_sha256(pw, salt, sizeof salt, PBKDF2_ITERS, h);
    return same_bytes(h, want, 32);
}

static int name_ok(const char *n)
{
    size_t i, l = strlen(n);
    if (l < 2 || l > 32) return 0;
    for (i = 0; i < l; i++) if (!isalnum((unsigned char)n[i]) && n[i] != '-' && n[i] != '_' && n[i] != '.') return 0;
    return 1;
}

static void sessions_drop_acct(const char *name)
{
    int i;
    for (i = 0; i < g_nses; ) { if (!strcmp(g_ses[i].acct, name)) g_ses[i] = g_ses[--g_nses]; else i++; }
    sessions_save();
}

static Session *session_find(const char *tok)
{
    int i;
    long long t = (long long)time(NULL);
    if (!tok || strlen(tok) != 64) return NULL;
    for (i = 0; i < g_nses; i++)
        if (!strcmp(g_ses[i].tok, tok)) {
            if (t - g_ses[i].last > SESSION_DAYS * 86400LL || !acct_find(g_ses[i].acct)) { g_ses[i] = g_ses[--g_nses]; sessions_save(); return NULL; }
            if (t - g_ses[i].last > 600) { g_ses[i].last = t; sessions_save(); }
            return &g_ses[i];
        }
    return NULL;
}

static void web_load(void)
{
    char p[600], line[512], *fld[6];
    FILE *f;
    path_of(p, sizeof p, "accounts.txt");
    g_nacc = 0;
    if ((f = fopen(p, "r")) != NULL) {
        while (fgets(line, sizeof line, f) && g_nacc < (int)(sizeof g_acc / sizeof g_acc[0])) {
            if (line[0] == '#' || split_tabs(line, fld, 5) < 5) continue;
            snprintf(g_acc[g_nacc].name, sizeof g_acc[0].name, "%s", fld[0]);
            g_acc[g_nacc].role = atoi(fld[1]) == ROLE_OP ? ROLE_OP : ROLE_MOD;
            g_acc[g_nacc].stats = atoi(fld[2]) != 0;
            snprintf(g_acc[g_nacc].salt, sizeof g_acc[0].salt, "%s", fld[3]);
            snprintf(g_acc[g_nacc].hash, sizeof g_acc[0].hash, "%s", fld[4]);
            g_nacc++;
        }
        fclose(f);
    }
    if (!g_nacc) {                                   /* first run: the operator's account */
        const char *pw = getenv("MVC2_LOBBY_ADMIN_PASSWORD");
        Account *a = &g_acc[g_nacc++];
        memset(a, 0, sizeof *a);
        snprintf(a->name, sizeof a->name, "operator");
        a->role = ROLE_OP;
        a->stats = 1;
        if (pw && *pw) { acct_set_password(a, pw); logf_("web UI: first run, account \"operator\" made with MVC2_LOBBY_ADMIN_PASSWORD"); }
        else if (g_web_tray) logf_("web UI: first run, account \"operator\" made; its password: the tray's \"Open the web page\"");
        accounts_save();
    }
    {   /* an operator with no password yet (made by the tray) and no tray now: a random one, printed */
        int i;
        for (i = 0; i < g_nacc && !g_web_tray; i++)
            if (g_acc[i].role == ROLE_OP && !g_acc[i].hash[0]) {
                static const char al[] = "abcdefghijkmnpqrstuvwxyzACDEFGHJKLMNPQRTUVWXY34679";
                uint8_t r[12];
                char gen[16];
                int k;
                random_bytes(r, sizeof r);
                for (k = 0; k < 12; k++) gen[k] = al[r[k] % (sizeof al - 1)];
                gen[12] = 0;
                acct_set_password(&g_acc[i], gen);
                accounts_save();
                logf_("web UI: account \"%s\" made with the password %s (change it in the web UI)", g_acc[i].name, gen);
            }
    }
    path_of(p, sizeof p, "sessions.txt");
    g_nses = 0;
    if ((f = fopen(p, "r")) != NULL) {
        while (fgets(line, sizeof line, f) && g_nses < (int)(sizeof g_ses / sizeof g_ses[0])) {
            if (split_tabs(line, fld, 5) < 5 || strlen(fld[0]) != 64) continue;
            snprintf(g_ses[g_nses].tok, sizeof g_ses[0].tok, "%s", fld[0]);
            snprintf(g_ses[g_nses].acct, sizeof g_ses[0].acct, "%s", fld[1]);
            g_ses[g_nses].created = atoll(fld[2]);
            g_ses[g_nses].last = atoll(fld[3]);
            snprintf(g_ses[g_nses].ip, sizeof g_ses[0].ip, "%s", fld[4]);
            g_nses++;
        }
        fclose(f);
    }
}

/* ---------------------------------------------------------------------------------------------------------------- */
/* requests */

static void url_decode(char *s)
{
    char *o = s;
    for (; *s; s++) {
        if (*s == '+') *o++ = ' ';
        else if (*s == '%' && isxdigit((unsigned char)s[1]) && isxdigit((unsigned char)s[2])) {
            char h[3] = { s[1], s[2], 0 };
            *o++ = (char)strtol(h, NULL, 16);
            s += 2;
        } else *o++ = *s;
    }
    *o = 0;
}

/* The value of a form field (decoded), or "" . */
static const char *form_get(const char *body, const char *key, char *out, size_t n)
{
    size_t kl = strlen(key);
    const char *p = body;
    out[0] = 0;
    while (p && *p) {
        const char *e = strchr(p, '&');
        size_t ll = e ? (size_t)(e - p) : strlen(p);
        if (ll > kl && !strncmp(p, key, kl) && p[kl] == '=') {
            size_t vl = ll - kl - 1;
            if (vl >= n) vl = n - 1;
            memcpy(out, p + kl + 1, vl);
            out[vl] = 0;
            url_decode(out);
            return out;
        }
        p = e ? e + 1 : NULL;
    }
    return out;
}

static const char *header_get(const char *head, const char *name, char *out, size_t n)
{
    size_t nl = strlen(name);
    const char *p = strstr(head, "\r\n");
    out[0] = 0;
    while (p && p[2]) {
        p += 2;
        if (!strncmp(p, "\r\n", 2)) break;
        {
            const char *e = strstr(p, "\r\n");
            size_t i;
            int same = 1;
            for (i = 0; i < nl; i++) if (tolower((unsigned char)p[i]) != tolower((unsigned char)name[i])) { same = 0; break; }
            if (same && p[nl] == ':') {
                const char *v = p + nl + 1;
                size_t vl;
                while (*v == ' ') v++;
                vl = e ? (size_t)(e - v) : strlen(v);
                if (vl >= n) vl = n - 1;
                memcpy(out, v, vl);
                out[vl] = 0;
                return out;
            }
            p = e;
        }
    }
    return out;
}

static void web_send(WebConn *w, int code, const char *ctype, const void *body, size_t n, const char *extra)
{
    char h[512];
    const char *st = code == 200 ? "OK" : code == 401 ? "Unauthorized" : code == 403 ? "Forbidden" : code == 404 ? "Not Found" : code == 429 ? "Too Many Requests" : code == 303 ? "See Other" : "Bad Request";
    snprintf(h, sizeof h, "HTTP/1.1 %d %s\r\nContent-Type: %s\r\nContent-Length: %u\r\nCache-Control: no-store\r\n"
             "X-Content-Type-Options: nosniff\r\nX-Frame-Options: DENY\r\nReferrer-Policy: no-referrer\r\nConnection: close\r\n%s\r\n",
             code, st, ctype, (unsigned)n, extra ? extra : "");
    buf_add(&w->out, h, strlen(h));
    if (n) buf_add(&w->out, body, n);
    w->closing = 1;
}

static void web_json(WebConn *w, int code, const char *json) { web_send(w, code, "application/json", json, strlen(json), NULL); }

static void web_err(WebConn *w, int code, const char *msg)
{
    Buf b = { 0 };
    buf_add(&b, "{\"error\":", 9);
    json_str(&b, msg);
    buf_add(&b, "}", 1);
    web_send(w, code, "application/json", b.p, b.n, NULL);
    buf_free(&b);
}

/* ---------------------------------------------------------------------------------------------------------------- */
/* the room as JSON, for one account */

static void jkv_int(Buf *b, const char *k, long long v, int comma)
{
    char t[96];
    snprintf(t, sizeof t, "%s\"%s\":%lld", comma ? "," : "", k, v);
    buf_add(b, t, strlen(t));
}
static void jkv_str(Buf *b, const char *k, const char *v, int comma)
{
    char t[64];
    snprintf(t, sizeof t, "%s\"%s\":", comma ? "," : "", k);
    buf_add(b, t, strlen(t));
    json_str(b, v);
}

static char g_log_ring[200][300];
static int g_log_n, g_log_pos;
static void web_log_add(const char *when, const char *by, const char *msg)
{
    snprintf(g_log_ring[g_log_pos], sizeof g_log_ring[0], "%s  %s  %s", when, by, msg);
    g_log_pos = (g_log_pos + 1) % 200;
    if (g_log_n < 200) g_log_n++;
}

static int is_op(const Account *a) { return a->role == ROLE_OP; }
static void state_json(Buf *b, const Account *a)
{
    int i, k, first;
    buf_add(b, "{\"me\":{", 7);
    jkv_str(b, "name", a->name, 0);
    jkv_str(b, "role", a->role == ROLE_OP ? "operator" : "moderator", 1);
    jkv_int(b, "stats", a->role == ROLE_OP || a->stats, 1);
    buf_add(b, "},\"room\":{", 10);
    jkv_str(b, "name", S.name, 0);
    jkv_int(b, "max_players", S.max_players, 1);
    jkv_int(b, "streak_cap", S.streak_cap, 1);
    jkv_int(b, "chat_burst", S.chat_burst, 1);
    jkv_int(b, "chat_window", S.chat_window, 1);
    jkv_int(b, "chat_repeat_secs", S.chat_repeat_secs, 1);
    jkv_int(b, "chat_max_len", S.chat_max_len, 1);
    jkv_int(b, "chat_strikes", S.chat_strikes, 1);
    jkv_int(b, "chat_mute_mins", S.chat_mute_mins, 1);
    jkv_int(b, "chat_no_links", S.chat_no_links, 1);
    jkv_int(b, "chat_filter", S.chat_filter, 1);
    jkv_int(b, "select_secs", S.select_secs, 1);
    jkv_int(b, "start_secs", S.start_secs, 1);
    jkv_int(b, "match_mins", S.match_mins, 1);
    jkv_str(b, "motd", S.motd, 1);
    jkv_str(b, "history", S.history, 1);
    jkv_int(b, "paused", S.paused, 1);
    jkv_str(b, "web_access", S.web_access, 1);
    jkv_int(b, "web_port", S.web_port, 1);
    jkv_int(b, "port", S.port, 1);
    jkv_int(b, "mod_ban_mins", S.mod_ban_mins, 1);
    jkv_int(b, "unlock_all", S.unlock_all, 1);
    jkv_int(b, "arcade_rules", S.arcade_rules, 1);
    jkv_int(b, "auto_versus", S.auto_versus, 1);
    jkv_int(b, "resume_secs", S.resume_secs, 1);
    jkv_int(b, "early_leave_secs", S.early_leave_secs, 1);
    jkv_int(b, "winner_secs", S.winner_secs, 1);
    jkv_int(b, "pause_secs", S.pause_secs, 1);
    jkv_str(b, "stages", S.stages, 1);
    jkv_str(b, "build", g_room_build, 1);
    buf_add(b, "},\"people\":[", 12);
    for (i = 0, first = 1, k = 0; i < MAX_CONN; i++) {
        Client *c = &g_c[i];
        if (!c->used || !c->num || c->closing) continue;
        if (++k > 64) break;
        buf_add(b, first ? "{" : ",{", first ? 1 : 2);
        first = 0;
        jkv_int(b, "num", c->num, 0);
        jkv_str(b, "name", c->name, 1);
        jkv_int(b, "ping", c->ping_ms, 1);
        usage_state_json(b, c->num);
        jkv_int(b, "streak", c->streak, 1);
        jkv_int(b, "playing", in_match(c->num), 1);
        jkv_int(b, "waiting", g_champ == c->num, 1);
        jkv_int(b, "muted", c->muted, 1);
        jkv_int(b, "away", c->away, 1);
        jkv_int(b, "slow_pc", c->slow_pc, 1);
        jkv_int(b, "weak", c->weak, 1);
        jkv_int(b, "bot", c->bot, 1);
        jkv_int(b, "line", line_pos(c->num) + 1, 1);
        jkv_str(b, "ver", c->ver, 1);
        jkv_str(b, "sys", c->sys, 1);
        jkv_str(b, "ip", c->ip, 1);
        jkv_str(b, "install", c->install, 1);
        jkv_int(b, "secs", (long long)((now_ms() - c->t_conn) / 1000u), 1);
        buf_add(b, "}", 1);
    }
    buf_add(b, "],\"line\":[", 10);
    for (i = 0; i < g_nline; i++) { char t[16]; snprintf(t, sizeof t, i ? ",%d" : "%d", g_line[i]); buf_add(b, t, strlen(t)); }
    buf_add(b, "],\"match\":", 10);
    if (g_m.state == MS_NONE) buf_add(b, "null", 4);
    else {
        buf_add(b, "{", 1);
        jkv_int(b, "id", g_m.id, 0);
        jkv_str(b, "state", g_m.state == MS_RUNNING ? "running" : "starting", 1);
        jkv_str(b, "p1", g_m.name[0], 1);
        jkv_str(b, "p2", g_m.name[1], 1);
        jkv_int(b, "n1", g_m.num[0], 1);
        jkv_int(b, "n2", g_m.num[1], 1);
        jkv_int(b, "frames", g_m.frames, 1);
        jkv_int(b, "ping", g_m.p2p_ping, 1);
        jkv_int(b, "link", g_m.link, 1);
        { char t[260]; net_text(g_m.net_said ? g_m.why : 0, g_m.name[0], g_m.name[1], t, sizeof t); jkv_str(b, "why", t, 1); }
        jkv_int(b, "secs", (long long)((now_ms() - g_m.t_start) / 1000u), 1);
        {   /* how the connection is now, as each game says, and what makes it lag so far */
            int v[2][NQ_N];
            char t[260];
            for (k = 0; k < 2; k++) net_sums(&g_m.q[k], v[k]);
            net_cause(v[0], v[1], g_m.name[0], g_m.name[1], t, sizeof t);
            jkv_str(b, "cause", t, 1);
            buf_add(b, ",\"q\":[", 6);
            for (k = 0; k < 2; k++) {
                const NetQ *q = &g_m.q[k];
                buf_add(b, k ? ",{" : "{", k ? 2 : 1);
                jkv_int(b, "n", q->n, 0);
                jkv_int(b, "ping", q->ping, 1);
                jkv_int(b, "loss", q->loss, 1);
                jkv_int(b, "delay", q->delay, 1);
                jkv_int(b, "fps", q->fps, 1);
                jkv_int(b, "slow", q->slow, 1);
                jkv_int(b, "rb", v[k][5], 1);
                jkv_int(b, "held", v[k][6], 1);
                jkv_int(b, "pad", q->pad_off, 1);
                buf_add(b, "}", 1);
            }
            buf_add(b, "]", 1);
        }
        buf_add(b, "}", 1);
    }
    buf_add(b, ",\"chat\":[", 9);
    for (k = 0, first = 1; k < g_nchat; k++) {
        const ChatLine *l = &g_chat[(g_chat_pos - g_nchat + k + CHAT_KEEP) % CHAT_KEEP];
        if (l->deleted) continue;
        buf_add(b, first ? "{" : ",{", first ? 1 : 2);
        first = 0;
        jkv_int(b, "id", l->id, 0);
        jkv_int(b, "from", l->from, 1);
        jkv_str(b, "name", l->name, 1);
        jkv_str(b, "text", l->text, 1);
        jkv_int(b, "time", l->when, 1);
        if (l->admin) jkv_int(b, "admin", 1, 1);
        buf_add(b, "}", 1);
    }
    buf_add(b, "],\"bans\":[", 10);
    for (i = 0, first = 1; i < g_nbans; i++) {
        if (g_bans[i].until && g_bans[i].until < (long long)time(NULL)) continue;
        buf_add(b, first ? "{" : ",{", first ? 1 : 2);
        first = 0;
        jkv_str(b, "install", g_bans[i].install, 0);
        jkv_str(b, "ip", g_bans[i].ip, 1);
        jkv_str(b, "name", g_bans[i].name, 1);
        jkv_int(b, "until", g_bans[i].until, 1);
        jkv_str(b, "reason", g_bans[i].reason, 1);
        jkv_str(b, "by", g_bans[i].by, 1);
        buf_add(b, "}", 1);
    }
    buf_add(b, "],\"load\":{", 10);
    {
        char t[160];
        int spec = 0, conns = 0;
        for (i = 0; i < MAX_CONN; i++) if (g_c[i].used) { conns++; if (g_c[i].num && !in_match(g_c[i].num)) spec++; }
        snprintf(t, sizeof t, "\"cpu\":%.1f,\"out_kbs\":%.1f,\"spectators\":%d,\"connections\":%d", g_cpu_pct, g_out_kbs, spec, conns);
        buf_add(b, t, strlen(t));
    }
    buf_add(b, "}", 1);
    history_state_json(b, a);
    if (a->role == ROLE_OP) {
        buf_add(b, ",\"accounts\":[", 13);
        for (i = 0; i < g_nacc; i++) {
            buf_add(b, i ? ",{" : "{", i ? 2 : 1);
            jkv_str(b, "name", g_acc[i].name, 0);
            jkv_str(b, "role", g_acc[i].role == ROLE_OP ? "operator" : "moderator", 1);
            jkv_int(b, "stats", g_acc[i].stats, 1);
            buf_add(b, "}", 1);
        }
        buf_add(b, "],\"sessions\":[", 14);
        for (i = 0; i < g_nses; i++) {
            char id[9];
            snprintf(id, sizeof id, "%.8s", g_ses[i].tok);
            buf_add(b, i ? ",{" : "{", i ? 2 : 1);
            jkv_str(b, "id", id, 0);
            jkv_str(b, "account", g_ses[i].acct, 1);
            jkv_str(b, "ip", g_ses[i].ip, 1);
            jkv_int(b, "last", g_ses[i].last, 1);
            buf_add(b, "}", 1);
        }
        buf_add(b, "]", 1);
    }
    if (is_op(a)) { bots_state_json(b); upd_state_json(b); }
    buf_add(b, ",\"log\":[", 8);
    for (k = 0; k < g_log_n; k++) {
        if (k) buf_add(b, ",", 1);
        json_str(b, g_log_ring[(g_log_pos - g_log_n + k + 200) % 200]);
    }
    buf_add(b, "]}", 2);
}

/* ---------------------------------------------------------------------------------------------------------------- */
/* actions from the page */

static int can_stats(const Account *a) { return a->role == ROLE_OP || a->stats; }

/* Does what the form asks; returns NULL, or what went wrong. */
static const char *web_action(const Account *a, const char *body, WebConn *w)
{
    char act[32], v1[512], v2[512], v3[512];
    int num;
    form_get(body, "a", act, sizeof act);
    form_get(body, "num", v1, sizeof v1);
    num = atoi(v1);
    if (!strcmp(act, "say")) { form_get(body, "text", v1, sizeof v1); clean_text(v1, CHAT_LEN + 1); if (v1[0]) chat_admin(v1); return NULL; }
    if (!strcmp(act, "kick")) { form_get(body, "reason", v2, sizeof v2); clean_text(v2, 120); return act_kick(num, v2, a->name) ? NULL : "that person has left"; }
    if (!strcmp(act, "ban")) {
        long mins;
        form_get(body, "minutes", v2, sizeof v2);
        form_get(body, "reason", v3, sizeof v3);
        clean_text(v3, 120);
        mins = atol(v2);
        if (!is_op(a) && (mins <= 0 || mins > S.mod_ban_mins)) return "moderators can ban for a limited time only";
        return act_ban(num, mins, v3, a->name) ? NULL : "that person has left";
    }
    if (!strcmp(act, "unban")) { if (!is_op(a)) return "only the operator can unban"; form_get(body, "key", v2, sizeof v2); return act_unban(v2, a->name) ? NULL : "no such ban"; }
    if (!strcmp(act, "mute") || !strcmp(act, "unmute")) return act_mute(num, act[0] == 'm', a->name) ? NULL : "that person has left";
    if (!strcmp(act, "delmsg")) { form_get(body, "id", v2, sizeof v2); return act_delmsg((uint32_t)strtoul(v2, NULL, 10), a->name) ? NULL : "no such message"; }
    if (!strcmp(act, "move")) { form_get(body, "pos", v2, sizeof v2); return act_line_move(num, atoi(v2) - 1, a->name) ? NULL : "can't move that person"; }
    if (!strcmp(act, "out")) return act_line_out(num, a->name) ? NULL : "not in the line";
    if (!strcmp(act, "pause") || !strcmp(act, "resume")) { act_pause(act[0] == 'p', a->name); return NULL; }
    if (!strcmp(act, "void")) { if (g_m.state == MS_NONE) return "no match is on"; act_void(a->name); return NULL; }
    if (!strcmp(act, "set")) {
        static const char *allowed[] = { "name", "max_players", "streak_cap", "select_secs", "start_secs", "match_mins", "motd",
                                         "mod_ban_mins", "web_access", "web_port", "port", "unlock_all", "arcade_rules", "resume_secs", "early_leave_secs", "winner_secs", "pause_secs", "auto_versus", "stages",
                                         "chat_burst", "chat_window", "chat_repeat_secs", "chat_max_len", "chat_strikes", "chat_mute_mins", "chat_no_links", "chat_filter",
                                         "bots", "bots_when", "bot_level", "bots_ranked", "bots_upto", "bots_below", "bots_wait", "bots_from", "bots_to", "bots_row", "bots_rest", "bots_ask", "bots_any", "bots_idle", "bots_adapt", "bots_start", "bots_down", "bots_up", "bots_chars", "update_check" };
        size_t i;
        if (!is_op(a)) return "only the operator can change settings";
        form_get(body, "key", v2, sizeof v2);
        form_get(body, "value", v3, sizeof v3);
        for (i = 0; i < sizeof allowed / sizeof allowed[0]; i++)
            if (!strcmp(allowed[i], v2)) return act_set(v2, v3, a->name) ? NULL : "that value is not allowed";
        return "unknown setting";
    }
    if (!strncmp(act, "upd_", 4)) return is_op(a) ? upd_action(a, act) : "only the operator can update the server";
    if (!strncmp(act, "bot_", 4)) return is_op(a) ? bots_action(a, act, body) : "only the operator can change the bots";
    if (!strcmp(act, "acct_add")) {
        Account *n;
        if (!is_op(a)) return "only the operator can add moderators";
        form_get(body, "name", v2, sizeof v2);
        form_get(body, "password", v3, sizeof v3);
        if (!name_ok(v2)) return "a name is 2-32 letters, digits, - _ or .";
        if (strlen(v3) < 8) return "a password needs at least 8 characters";
        if (acct_find(v2)) return "that name is taken";
        if (g_nacc >= (int)(sizeof g_acc / sizeof g_acc[0])) return "too many accounts";
        n = &g_acc[g_nacc++];
        memset(n, 0, sizeof *n);
        snprintf(n->name, sizeof n->name, "%s", v2);
        n->role = ROLE_MOD;
        form_get(body, "stats", v1, sizeof v1);
        n->stats = atoi(v1) != 0;
        acct_set_password(n, v3);
        accounts_save();
        action_log(a->name, "added moderator %s%s", n->name, n->stats ? " (can change stats and history)" : "");
        return NULL;
    }
    if (!strcmp(act, "acct_del")) {
        Account *t;
        if (!is_op(a)) return "only the operator can remove moderators";
        form_get(body, "name", v2, sizeof v2);
        if (!(t = acct_find(v2)) || t->role == ROLE_OP) return "can't remove that account";
        action_log(a->name, "removed moderator %s", t->name);
        sessions_drop_acct(t->name);
        *t = g_acc[--g_nacc];
        accounts_save();
        return NULL;
    }
    if (!strcmp(act, "acct_stats")) {
        Account *t;
        int on;
        if (!is_op(a)) return "only the operator can change permissions";
        form_get(body, "name", v2, sizeof v2);
        form_get(body, "on", v3, sizeof v3);
        on = atoi(v3) != 0;
        if (!strcmp(v2, "*")) {
            int i;
            for (i = 0; i < g_nacc; i++) if (g_acc[i].role == ROLE_MOD) g_acc[i].stats = on;
            action_log(a->name, "%s every moderator to change stats and history", on ? "allowed" : "stopped");
        } else {
            if (!(t = acct_find(v2)) || t->role == ROLE_OP) return "no such moderator";
            t->stats = on;
            action_log(a->name, "%s %s to change stats and history", on ? "allowed" : "stopped", t->name);
        }
        accounts_save();
        return NULL;
    }
    if (!strcmp(act, "acct_pw")) {
        Account *t;
        form_get(body, "name", v2, sizeof v2);
        form_get(body, "password", v3, sizeof v3);
        if (!(t = acct_find(v2))) return "no such account";
        if (!is_op(a) && strcmp(t->name, a->name)) return "you can change your own password only";
        if (strlen(v3) < 8) return "a password needs at least 8 characters";
        acct_set_password(t, v3);
        accounts_save();
        action_log(a->name, "changed the password of %s", t->name);
        return NULL;
    }
    if (!strcmp(act, "signout")) {
        int i;
        if (!is_op(a)) return "only the operator can sign others out";
        form_get(body, "id", v2, sizeof v2);
        if (strlen(v2) < 8) return "no such session";
        for (i = 0; i < g_nses; i++)
            if (!strncmp(g_ses[i].tok, v2, 8)) {
                action_log(a->name, "signed out %s (%s)", g_ses[i].acct, g_ses[i].ip);
                g_ses[i] = g_ses[--g_nses];
                sessions_save();
                return NULL;
            }
        return "no such session";
    }
    if (!strncmp(act, "hist_", 5)) {
        if (!can_stats(a)) return "you don't have permission to change stats and history";
        return history_action(a, act, body, w);
    }
    return "unknown action";
}

/* ---------------------------------------------------------------------------------------------------------------- */
/* connections */

static int login_blocked(const char *ip)
{
    int i;
    uint64_t now = now_ms();
    for (i = 0; i < 32; i++) if (!strcmp(g_fails[i].ip, ip)) return g_fails[i].t[0] && now - g_fails[i].t[0] < 60000;
    return 0;
}
static void login_failed(const char *ip)
{
    int i, slot = 0;
    uint64_t oldest = ~0ull;
    for (i = 0; i < 32; i++) {
        if (!strcmp(g_fails[i].ip, ip)) { slot = i; oldest = 0; break; }
        if (g_fails[i].t[4] < oldest) { oldest = g_fails[i].t[4]; slot = i; }
    }
    if (strcmp(g_fails[slot].ip, ip)) { memset(&g_fails[slot], 0, sizeof g_fails[slot]); snprintf(g_fails[slot].ip, sizeof g_fails[0].ip, "%s", ip); }
    memmove(&g_fails[slot].t[0], &g_fails[slot].t[1], 4 * sizeof(uint64_t));
    g_fails[slot].t[4] = now_ms();
}

/* A new session for this browser: its cookie in extra. */
static void session_new(WebConn *w, const Account *t, char *extra, size_t n)
{
    Session *s;
    uint8_t r[32];
    if (g_nses >= (int)(sizeof g_ses / sizeof g_ses[0])) {      /* the least recently used goes */
        int i, o = 0;
        for (i = 1; i < g_nses; i++) if (g_ses[i].last < g_ses[o].last) o = i;
        g_ses[o] = g_ses[--g_nses];
    }
    s = &g_ses[g_nses++];
    random_bytes(r, sizeof r);
    to_hex(r, sizeof r, s->tok);
    snprintf(s->acct, sizeof s->acct, "%s", t->name);
    s->created = s->last = (long long)time(NULL);
    snprintf(s->ip, sizeof s->ip, "%s", w->ip);
    sessions_save();
    snprintf(extra, n, "Set-Cookie: mvc2s=%s; Path=/; HttpOnly; SameSite=Strict; Max-Age=%d\r\n", s->tok, SESSION_DAYS * 86400);
}

/* ---- one-time sign-in codes (any thread) ---- */

static void web_code_new(char out[25])
{
    uint8_t r[12];
    int i, slot = 0;
    uint64_t now = now_ms();
    random_bytes(r, sizeof r);
    to_hex(r, sizeof r, out);
    CMD_LOCK();
    for (i = 0; i < 8; i++) {
        if (!g_codes[i].code[0] || now - g_codes[i].t > 180000) { slot = i; break; }
        if (g_codes[i].t < g_codes[slot].t) slot = i;
    }
    memset(&g_codes[slot], 0, sizeof g_codes[slot]);
    snprintf(g_codes[slot].code, sizeof g_codes[slot].code, "%s", out);
    g_codes[slot].t = now;
    CMD_UNLOCK();
}

/* 1: a good code, now used (by who) */
static int web_code_use(const char *code, const char *who)
{
    int i, ok = 0;
    uint64_t now = now_ms();
    if (strlen(code) != 24) return 0;
    CMD_LOCK();
    for (i = 0; i < 8; i++)
        if (g_codes[i].code[0] && !g_codes[i].used && same_bytes((const uint8_t *)g_codes[i].code, (const uint8_t *)code, 24)) {
            ok = now - g_codes[i].t <= 180000;
            g_codes[i].used = 1;
            snprintf(g_codes[i].who, sizeof g_codes[i].who, "%s", who);
        }
    CMD_UNLOCK();
    return ok;
}

/* The QR window asks: 1 used (who in out), 0 waiting, -1 gone (old or unknown) */
static int web_code_state(const char *code, char *who, size_t n)
{
    int i, st = -1;
    CMD_LOCK();
    for (i = 0; i < 8; i++)
        if (g_codes[i].code[0] && !strcmp(g_codes[i].code, code)) {
            if (g_codes[i].used) { st = 1; snprintf(who, n, "%s", g_codes[i].who); }
            else st = now_ms() - g_codes[i].t <= 180000 ? 0 : -1;
        }
    CMD_UNLOCK();
    return st;
}

/* The tray's commands, through the console's queue (a line starting with 0x1e, never printed):
 *   PW <password>   the operator's password (the first one, from "Open the web page")
 *   LAN             let the local network open the page (the QR window, for a phone) */
static void web_tray_cmd(const char *c)
{
    if (!strncmp(c, "PW ", 3)) {
        Account *a = NULL;
        int i;
        for (i = 0; i < g_nacc && !a; i++) if (g_acc[i].role == ROLE_OP) a = &g_acc[i];
        if (!a && g_nacc < (int)(sizeof g_acc / sizeof g_acc[0])) {
            a = &g_acc[g_nacc++];
            memset(a, 0, sizeof *a);
            snprintf(a->name, sizeof a->name, "operator");
            a->role = ROLE_OP;
            a->stats = 1;
        }
        if (!a || strlen(c + 3) < 8) return;
        acct_set_password(a, c + 3);
        accounts_save();
        action_log("tray", "set the password of %s", a->name);
        logf_("web UI: the password of \"%s\" was set from the tray", a->name);
    } else if (!strcmp(c, "LAN") && !strstr(S.web_access, "lan")) {
        int vpn = strstr(S.web_access, "vpn") || strstr(S.web_access, "tailscale");
        if (act_set("web_access", vpn ? "lan+vpn" : "lan", "tray"))
            logf_("web UI: the local network may open it now (the tray's QR code)");
    }
}

static void web_request(WebConn *w, const char *head, const char *body)
{
    char method[8], path[256], cookie[512], hdr[64], tok[65];
    const char *c, *query = "";
    Session *ses;
    const Account *a = NULL;
    if (sscanf(head, "%7s %255s", method, path) != 2) { web_err(w, 400, "bad request"); return; }
    { char *q = strchr(path, '?'); if (q) { *q = 0; query = q + 1; } }
    header_get(head, "Cookie", cookie, sizeof cookie);
    tok[0] = 0;
    if ((c = strstr(cookie, "mvc2s=")) != NULL) { snprintf(tok, sizeof tok, "%.64s", c + 6); }
    if ((ses = session_find(tok)) != NULL) a = acct_find(ses->acct);

    if (!strcmp(method, "GET") && (!strcmp(path, "/") || !strcmp(path, "/index.html"))) {
        web_send(w, 200, "text/html; charset=utf-8", WEBUI_HTML, WEBUI_HTML_LEN,
                 "Content-Security-Policy: default-src 'self'; script-src 'self' 'unsafe-inline'; style-src 'self' 'unsafe-inline'; frame-ancestors 'none'\r\n");
        return;
    }
    if (!strcmp(method, "GET") && !strcmp(path, "/api/health")) { web_json(w, 200, "{\"ok\":true}"); return; }
    if (!strcmp(method, "GET") && !strncmp(path, "/k/", 3)) {
        /* a one-time sign-in link (the tray's Open the web page, its QR code): this browser signed in as the operator,
         * then the page (which asks for the password when the code was no good) */
        Account *op = NULL;
        char extra[320] = "", ck[256] = "";
        int i;
        if (login_blocked(w->ip)) { web_err(w, 429, "too many failed sign-ins: wait a minute"); return; }
        for (i = 0; i < g_nacc && !op; i++) if (g_acc[i].role == ROLE_OP) op = &g_acc[i];
        if (op && web_code_use(path + 3, w->ip)) {
            session_new(w, op, ck, sizeof ck);
            action_log(op->name, "signed in to the web UI from %s with the tray's sign-in code", w->ip);
        } else {
            login_failed(w->ip);
            logf_("web UI: an old or wrong sign-in code from %s", w->ip);
        }
        snprintf(extra, sizeof extra, "%sLocation: /\r\n", ck);
        web_send(w, 303, "text/plain", "", 0, extra);
        return;
    }
    if (!strcmp(method, "POST")) {
        header_get(head, "X-MVC2", hdr, sizeof hdr);
        if (strcmp(hdr, "1")) { web_err(w, 403, "missing X-MVC2 header"); return; }
    }
    if (!strcmp(method, "POST") && !strcmp(path, "/api/login")) {
        char name[64], pw[256];
        Account *t;
        if (login_blocked(w->ip)) { web_err(w, 429, "too many failed sign-ins: wait a minute"); return; }
        form_get(body, "name", name, sizeof name);
        form_get(body, "password", pw, sizeof pw);
        t = acct_find(name);
        if (!t || !acct_check(t, pw)) { login_failed(w->ip); logf_("web UI: failed sign-in as \"%s\" from %s", name, w->ip); web_err(w, 401, "wrong name or password"); return; }
        {
            char extra[256];
            session_new(w, t, extra, sizeof extra);
            web_send(w, 200, "application/json", "{\"ok\":true}", 11, extra);
            action_log(t->name, "signed in to the web UI from %s", w->ip);
        }
        return;
    }
    if (!a) { web_err(w, 401, "sign in first"); return; }
    if (!strcmp(method, "POST") && !strcmp(path, "/api/logout")) {
        int i;
        for (i = 0; i < g_nses; i++) if (&g_ses[i] == ses) { g_ses[i] = g_ses[--g_nses]; break; }
        sessions_save();
        web_send(w, 200, "application/json", "{\"ok\":true}", 11, "Set-Cookie: mvc2s=; Path=/; HttpOnly; SameSite=Strict; Max-Age=0\r\n");
        return;
    }
    if (!strcmp(method, "GET") && !strcmp(path, "/api/state")) {
        Buf b = { 0 };
        state_json(&b, a);
        web_send(w, 200, "application/json", b.p, b.n, NULL);
        buf_free(&b);
        return;
    }
    if (!strcmp(method, "GET") && !strcmp(path, "/api/events")) {
        static const char h[] = "HTTP/1.1 200 OK\r\nContent-Type: text/event-stream\r\nCache-Control: no-store\r\nX-Accel-Buffering: no\r\n\r\n";
        buf_add(&w->out, h, sizeof h - 1);
        w->sse = 1;
        snprintf(w->tok, sizeof w->tok, "%s", tok);
        w->last_hash = 0;
        w->t_alive = 0;
        return;
    }
    if (!strncmp(path, "/api/bots/", 10)) {
        if (!is_op(a)) { web_err(w, 403, "only the operator can change the bots"); return; }
        bots_web(w, a, method, path + 10, query, (char *)body);
        return;
    }
    if (!strcmp(path, "/api/words")) {                    /* the chat's word list (chat_words.txt): the operator's */
        if (!is_op(a)) { web_err(w, 403, "only the operator can change the word list"); return; }
        if (!strcmp(method, "POST")) {
            char *t = (char *)calloc(1, 65536);
            int ok;
            if (!t) { web_err(w, 500, "out of memory"); return; }
            form_get(body, "text", t, 65536);
            ok = words_save(t);
            free(t);
            if (!ok) { web_err(w, 500, "the list could not be saved"); return; }
            action_log(a->name, "changed the chat's word list (%d words)", g_nwords);
        } else if (strcmp(method, "GET")) { web_err(w, 404, "not found"); return; }
        {
            Buf b = { 0 };
            char *t = words_text();
            buf_add(&b, "{\"ok\":true", 10);
            jkv_str(&b, "text", t ? t : "", 1);
            jkv_int(&b, "words", g_nwords, 1);
            buf_add(&b, "}", 1);
            web_send(w, 200, "application/json", b.p, b.n, NULL);
            buf_free(&b);
            free(t);
        }
        return;
    }
    if (!strcmp(method, "GET") && (!strcmp(path, "/api/usage") || !strcmp(path, "/api/usage/ping"))) { usage_get(w, path + 10, query); return; }
    if (!strncmp(path, "/api/history/", 13) && !strcmp(method, "GET")) { history_get(w, a, path + 13); return; }
    if (!strcmp(method, "POST") && !strcmp(path, "/api/action")) {
        const char *err = web_action(a, body, w);
        if (w->out.n) return;                       /* the action answered (a download) */
        if (err) web_err(w, 400, err); else web_json(w, 200, "{\"ok\":true}");
        return;
    }
    web_err(w, 404, "not found");
}

static void web_close(WebConn *w)
{
    sock_close(w->s);
    buf_free(&w->in);
    buf_free(&w->out);
    memset(w, 0, sizeof *w);
}

static void web_accept(void)
{
    for (;;) {
        struct sockaddr_storage ss;
        socklen_t sl = sizeof ss;
        sock_t s = accept(g_wls, (struct sockaddr *)&ss, &sl);
        struct sockaddr_storage ls_;
        socklen_t ll = sizeof ls_;
        char ip[64], here[64] = "";
        int i;
        if (s == SOCK_BAD) return;
        addr_text(&ss, ip, sizeof ip);
        if (!getsockname(s, (struct sockaddr *)&ls_, &ll)) addr_text(&ls_, here, sizeof here);
        if (!web_allowed(ip, here)) { sock_close(s); continue; }      /* not from an allowed network: nothing at all */
        for (i = 0; i < WEB_MAX && g_w[i].used; i++) ;
        if (i == WEB_MAX) { sock_close(s); continue; }
        set_nonblock(s);
        memset(&g_w[i], 0, sizeof g_w[i]);
        g_w[i].used = 1;
        g_w[i].s = s;
        g_w[i].t_conn = now_ms();
        snprintf(g_w[i].ip, sizeof g_w[i].ip, "%s", ip);
    }
}

/* The most a request may be: a brain for the bots, sent by the signed-in operator, is larger than anything else. */
static size_t web_req_max(const WebConn *w)
{
    static const char big[] = "POST /api/bots/brain";
    char head[4096], cookie[512];
    const char *c;
    size_t n = w->in.n < sizeof head - 1 ? w->in.n : sizeof head - 1;
    Session *s;
    Account *a;
    if (n < sizeof big || memcmp(w->in.p, big, sizeof big - 1)) return WEB_REQ_MAX;
    memcpy(head, w->in.p, n);
    head[n] = 0;
    header_get(head, "Cookie", cookie, sizeof cookie);
    if ((c = strstr(cookie, "mvc2s=")) == NULL) return WEB_REQ_MAX;
    { char tok[65]; snprintf(tok, sizeof tok, "%.64s", c + 6); s = session_find(tok); }
    return s && (a = acct_find(s->acct)) != NULL && is_op(a) ? BRAIN_BYTES + 8192 : WEB_REQ_MAX;
}

static void web_readable(WebConn *w)
{
    char tmp[8192];
    for (;;) {
        int r = (int)recv(w->s, tmp, sizeof tmp, 0);
        if (r > 0) { buf_add(&w->in, tmp, (size_t)r); if (w->in.n > WEB_REQ_MAX && w->in.n > web_req_max(w)) { web_close(w); return; } continue; }
        if (r == 0 || !ERR_AGAIN(sock_err())) { web_close(w); return; }
        break;
    }
    if (w->sse || w->closing) { w->in.n = 0; return; }
    {
        char *end, *head, cl[32];
        size_t hl, blen;
        buf_add(&w->in, "", 1);                 /* a 0 after what came, for the string functions */
        w->in.n--;
        end = strstr((char *)w->in.p, "\r\n\r\n");
        if (!end) return;
        hl = (size_t)(end - (char *)w->in.p) + 4;
        head = (char *)malloc(hl + 1);
        if (!head) { web_close(w); return; }
        memcpy(head, w->in.p, hl);
        head[hl] = 0;
        header_get(head, "Content-Length", cl, sizeof cl);
        blen = (size_t)atol(cl);
        if (blen > WEB_REQ_MAX && blen > web_req_max(w)) { free(head); web_close(w); return; }
        if (w->in.n < hl + blen) { free(head); return; }
        {
            char *body = (char *)malloc(blen + 1);
            if (body) {
                memcpy(body, w->in.p + hl, blen);
                body[blen] = 0;
                web_request(w, head, body);
                free(body);
            }
        }
        free(head);
        w->in.n = 0;
    }
}

static void web_writable(WebConn *w)
{
    while (w->out.n) {
        int n = (int)send(w->s, (const char *)w->out.p, (int)(w->out.n > 65536 ? 65536 : w->out.n), 0);
        if (n > 0) { buf_drop(&w->out, (size_t)n); continue; }
        if (n < 0 && ERR_AGAIN(sock_err())) return;
        web_close(w);
        return;
    }
    if (w->closing && !w->sse) web_close(w);
}

static uint32_t fnv1a(const uint8_t *p, size_t n)
{
    uint32_t h = 2166136261u;
    while (n--) { h ^= *p++; h *= 16777619u; }
    return h;
}

static void web_cpu(void)
{
    static uint64_t t_last, cpu_last, bytes_last;
    uint64_t now = now_ms(), cpu;
#ifdef _WIN32
    FILETIME c, e, k, u;
    GetProcessTimes(GetCurrentProcess(), &c, &e, &k, &u);
    cpu = ((((uint64_t)k.dwHighDateTime << 32) | k.dwLowDateTime) + (((uint64_t)u.dwHighDateTime << 32) | u.dwLowDateTime)) / 10000u;
#else
    struct rusage ru;
    getrusage(RUSAGE_SELF, &ru);
    cpu = (uint64_t)ru.ru_utime.tv_sec * 1000u + (uint64_t)ru.ru_utime.tv_usec / 1000u + (uint64_t)ru.ru_stime.tv_sec * 1000u + (uint64_t)ru.ru_stime.tv_usec / 1000u;
#endif
    if (t_last && now > t_last) {
        g_cpu_pct = 100.0 * (double)(cpu - cpu_last) / (double)(now - t_last);
        g_out_kbs = (double)(g_bytes_out - bytes_last) / 1024.0 / ((double)(now - t_last) / 1000.0);
    }
    t_last = now;
    cpu_last = cpu;
    bytes_last = g_bytes_out;
}

/* Someone has the web UI open (or a request is under way). */
static int web_any(void)
{
    int i;
    for (i = 0; i < WEB_MAX; i++) if (g_w[i].used) return 1;
    return 0;
}

static void web_tick(void)
{
    static uint64_t t_push, t_cpu;
    uint64_t now = now_ms();
    int i;
    if (now - t_cpu >= 2000) { web_cpu(); t_cpu = now; }
    {   /* for the tray */
        int pw = 0;
        for (i = 0; i < g_nacc; i++) if (g_acc[i].role == ROLE_OP && g_acc[i].hash[0]) pw = 1;
        g_web_has_pw = pw;
        g_web_lan = strstr(S.web_access, "lan") != NULL;
    }
    for (i = 0; i < WEB_MAX; i++) {
        WebConn *w = &g_w[i];
        if (!w->used) continue;
        if (!w->sse && now - w->t_conn > 30000) { web_close(w); continue; }   /* a request that never finished */
        if (w->out.n > (4u << 20)) { web_close(w); continue; }
    }
    if (now - t_push < 300) return;
    t_push = now;
    for (i = 0; i < WEB_MAX; i++) {
        WebConn *w = &g_w[i];
        Session *s;
        const Account *a;
        Buf b = { 0 };
        uint32_t h;
        if (!w->used || !w->sse) continue;
        if (!(s = session_find(w->tok)) || !(a = acct_find(s->acct))) {        /* signed out meanwhile */
            static const char bye[] = "event: signedout\ndata: {}\n\n";
            buf_add(&w->out, bye, sizeof bye - 1);
            w->sse = 0;
            w->closing = 1;
            continue;
        }
        state_json(&b, a);
        h = fnv1a(b.p, b.n);
        if (h != w->last_hash) {
            buf_add(&w->out, "data: ", 6);
            buf_add(&w->out, b.p, b.n);
            buf_add(&w->out, "\n\n", 2);
            w->last_hash = h;
            w->t_alive = now;
        } else if (now - w->t_alive > 15000) {
            buf_add(&w->out, ": alive\n\n", 9);
            w->t_alive = now;
        }
        buf_free(&b);
    }
}

static void web_init(void)
{
    web_load();
    g_wls = listen_on(S.web_port);
    if (g_wls == SOCK_BAD) logf_("web UI: can't listen on port %d (in use?)", S.web_port);
    else logf_("web UI on port %d, reachable from: this PC%s%s", S.web_port, strstr(S.web_access, "lan") ? ", the local network" : "",
               strstr(S.web_access, "tailscale") || strstr(S.web_access, "vpn") ? ", VPNs (Tailscale, NetBird, Hamachi, Radmin)" : "");
}

/* Adds the web UI's sockets to the poll set; map: -2 the web listener, -100-i web connection i. */
static int web_poll_fill(struct pollfd *pf, int *map, int n)
{
    int i;
    if (g_wls != SOCK_BAD) { pf[n].fd = g_wls; pf[n].events = POLLIN; pf[n].revents = 0; map[n++] = -2; }
    for (i = 0; i < WEB_MAX; i++) {
        if (!g_w[i].used) continue;
        pf[n].fd = g_w[i].s;
        pf[n].events = (short)(POLLIN | (g_w[i].out.n ? POLLOUT : 0));
        pf[n].revents = 0;
        map[n++] = -100 - i;
    }
    return n;
}

static void web_poll_event(int m, short rev)
{
    WebConn *w;
    if (m == -2) { web_accept(); return; }
    w = &g_w[-100 - m];
    if (!w->used) return;
    if (rev & (POLLIN | POLLERR | POLLHUP)) web_readable(w);
    if (w->used && (rev & POLLOUT)) web_writable(w);
}

static void web_flush(void)
{
    int i;
    for (i = 0; i < WEB_MAX; i++) if (g_w[i].used && g_w[i].out.n) web_writable(&g_w[i]);
}
