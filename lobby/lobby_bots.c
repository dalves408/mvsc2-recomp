/*
 * lobby_bots.c -- the room's own bots, for the web UI's Bots page. Included by mvc2_lobby.c.
 *
 * A bot is the game itself, played by its built-in bot (src/mvc2_bot.c), without a screen, joining the room as anyone
 * does; its moves go through netplay like a person's, so nobody's game needs to know. bots.txt holds them, a line each:
 *   id <tab> key <tab> name <tab> level <tab> away <tab> wins <tab> losses <tab> wins over bots <tab> losses to bots
 * id is its install ID, key what lets a game be this bot (the hello's bot=), away 1 for one that runs on another PC.
 * The settings: bots (how many of this server's own are in the room), bots_when (people: while someone is here; always:
 * they also practise against each other in an empty room; alone: only while fewer than two people are here),
 * bots_ranked, and, in lobby.ini only, bot_program: the game to start (a Linux build; it needs its game files).
 *
 * bots_upto: a bot lines up only while 1 to that many people wait: with 1, only for one who has nobody to play; when a
 * second one gets in line it steps out, and after its match it gives its place up, the winner's too. While nobody is ready
 * they practise against each other: in an empty room with bots_when=always, and with people in it too with bots_idle.
 * bots_below: only while fewer people than that are here. bots_from, bots_to: the hours. bots_row, bots_rest: a rest after
 * that many matches in a row. bots_ask: only for who writes !bot. bots_any: !bot
 * works at any time, whatever the other rules say (people still go first). !bot !bot: the bots play each other once,
 * for whoever watches, while nobody waits. While a bot fights, neither is accepted. bots_adapt: the level that suits each person. bots_chars.
 * bots_wait: after a match with a person in it they give people that many seconds to line up first.
 *
 * People come first: in the line a bot stands behind everyone, a bot that won steps back when two people wait, a match
 * between bots ends when a person gets ready, and a bot leaves when the room is full.
 *
 * What the bots learn is one file for all of them, bots_brain.txt (the form: src/mvc2_bot_learn.inc), wherever they run:
 * each gets it when it joins and after its matches ('A'), and sends what the last fight taught it, which is added here.
 * So this server is the bots' hub. The page downloads the brain, puts another in its place or adds one to it: that is how
 * bots are updated without a new version of the game. A copy is kept before each change and once a day.
 */
#ifndef _WIN32
#include <dirent.h>
#include <sys/wait.h>
#include <sys/stat.h>
#include <sys/prctl.h>
#include <sys/resource.h>
#endif

#define BOTS_MAX    16
#define BRAIN_MAX   60000           /* records */
#define BRAIN_KEEP  4000.0          /* a record past this many tries is halved: what is new goes on counting */
#define BRAIN_COPIES 14

typedef struct {
    char id[33], key[33], name[NAME_LEN + 1];
    int level, away, w, l, bw, bl;
    int pid, stopping, fails;       /* its game, started here */
    uint64_t t_start, t_next, t_stop;
    int other_build;                /* its game is another version than the room's */
} Bot;
static Bot g_bot[BOTS_MAX];
static int g_nbot;

typedef struct { char key[64]; double n, s; int next; } BrainRec;
static BrainRec *g_brain;           /* one more than needed is never used: 0 ends a chain */
static int g_nbrain, g_brain_hash[8192];
static char g_brain_set[600];       /* its "!name=value" lines */
static uint32_t g_brain_ver;        /* counts the changes */
static long long g_brain_t;         /* the last one */
static double g_brain_tries;
static int g_brain_dirty;
static uint64_t g_brain_saved, g_bot_hold;

static void bots_save(void)
{
    char p[600], tmp[620];
    FILE *f;
    int i;
    path_of(p, sizeof p, "bots.txt");
    snprintf(tmp, sizeof tmp, "%s.new", p);
    if (!(f = fopen(tmp, "w"))) { logf_("can't write %s: %s", tmp, strerror(errno)); return; }
    fprintf(f, "# the room's bots: id, key (keep it secret), name, level, runs on another PC, wins, losses, wins over bots, losses to bots; tab separated\n");
    for (i = 0; i < g_nbot; i++)
        fprintf(f, "%s\t%s\t%s\t%d\t%d\t%d\t%d\t%d\t%d\n", g_bot[i].id, g_bot[i].key, g_bot[i].name, g_bot[i].level, g_bot[i].away, g_bot[i].w, g_bot[i].l, g_bot[i].bw, g_bot[i].bl);
    fclose(f);
    remove(p);
    rename(tmp, p);
}

static Bot *bot_find(const char *id)
{
    int i;
    for (i = 0; i < g_nbot; i++) if (!strcmp(g_bot[i].id, id)) return &g_bot[i];
    return NULL;
}
static Client *bot_client(const Bot *b)
{
    int i;
    for (i = 0; i < MAX_CONN; i++) if (g_c[i].used && g_c[i].num && g_c[i].bot && !strcmp(g_c[i].install, b->id)) return &g_c[i];
    return NULL;
}

/* ---- the brain ---------------------------------------------------------------------------------------------------- */

static unsigned brain_h(const char *k) { unsigned h = 2166136261u; while (*k) { h ^= (unsigned char)*k++; h *= 16777619u; } return h & 8191; }
static int brain_key_ok(const char *k)
{
    size_t i;
    if (!isalpha((unsigned char)k[0]) || k[1] != ':') return 0;
    for (i = 0; k[i]; i++) if (i >= 63 || !(isalnum((unsigned char)k[i]) || strchr(":_+-./,'()[]&*#", k[i]))) return 0;
    return 1;
}
/* One record more, or added to the one there. */
static int brain_add(const char *key, double n, double s)
{
    unsigned h = brain_h(key);
    int i;
    BrainRec *r;
    if (!g_brain && !(g_brain = (BrainRec *)calloc(BRAIN_MAX + 1, sizeof *g_brain))) return 0;
    for (i = g_brain_hash[h]; i; i = g_brain[i].next) if (!strcmp(g_brain[i].key, key)) break;
    if (!i) {
        if (g_nbrain >= BRAIN_MAX) return 0;
        i = ++g_nbrain;
        memset(&g_brain[i], 0, sizeof g_brain[i]);
        snprintf(g_brain[i].key, sizeof g_brain[i].key, "%s", key);
        g_brain[i].next = g_brain_hash[h];
        g_brain_hash[h] = i;
    }
    r = &g_brain[i];
    r->n += n; r->s += s;
    while (r->n > BRAIN_KEEP) { r->n *= 0.5; r->s *= 0.5; }
    return 1;
}
static void brain_clear(void) { g_nbrain = 0; memset(g_brain_hash, 0, sizeof g_brain_hash); g_brain_set[0] = 0; }

/* A brain's text into the one here. limit: the most tries a record may bring (what one fight can teach), 0 for any.
 * Returns the records taken, -1 when the text is no brain. text is changed. */
static int brain_parse(char *text, double limit)
{
    char *p = text, *e;
    int got = 0, bad = 0, sets = 0;
    for (; *p; p = e) {
        char key[100];
        double n, s;
        e = p + strcspn(p, "\r\n");
        while (*e == '\r' || *e == '\n') *e++ = 0;
        if (!*p || *p == '#') continue;
        if (*p == '!') {
            char k[24];
            int v;
            if (limit > 0) continue;                      /* a bot does not set these */
            if (sscanf(p, "!%23[a-z]=%d", k, &v) == 2 && strlen(g_brain_set) + 40 < sizeof g_brain_set) {
                if (!sets++) g_brain_set[0] = 0;          /* the newcomer's settings take the old ones' place */
                snprintf(g_brain_set + strlen(g_brain_set), sizeof g_brain_set - strlen(g_brain_set), "!%s=%d\n", k, v);
            } else bad++;
            continue;
        }
        if (sscanf(p, "%99s %lf %lf", key, &n, &s) != 3 || !brain_key_ok(key) || !(n > 0 && n <= 1e6) || !(s >= -450 * n && s <= 450 * n) || (limit > 0 && n > limit)) { bad++; continue; }
        got += brain_add(key, n, s);
    }
    return got || !bad ? got : -1;
}
static void brain_text(Buf *b)
{
    char t[160];
    int i;
    snprintf(t, sizeof t, "# MvC2 bots' brain, change %u: what to play and how it went (tries, health won less health lost)\n", g_brain_ver);
    buf_add(b, t, strlen(t));
    buf_add(b, g_brain_set, strlen(g_brain_set));
    for (i = 1; i <= g_nbrain; i++) {
        snprintf(t, sizeof t, "%s %.6g %.6g\n", g_brain[i].key, g_brain[i].n, g_brain[i].s);
        buf_add(b, t, strlen(t));
    }
}
static void brain_changed(void)
{
    int i;
    g_brain_ver++;
    g_brain_t = (long long)time(NULL);
    g_brain_dirty = 1;
    for (i = 1, g_brain_tries = 0; i <= g_nbrain; i++) if (g_brain[i].key[0] == 'm') g_brain_tries += g_brain[i].n;
}
static int brain_write(const char *name)
{
    char p[600], tmp[620];
    Buf b = { 0 };
    FILE *f;
    int ok;
    path_of(p, sizeof p, name);
    snprintf(tmp, sizeof tmp, "%s.new", p);
    brain_text(&b);
    if (!(f = fopen(tmp, "wb"))) { buf_free(&b); logf_("can't write %s: %s", tmp, strerror(errno)); return 0; }
    ok = fwrite(b.p, 1, b.n, f) == b.n;
    if (fclose(f)) ok = 0;
    buf_free(&b);
    if (!ok) { remove(tmp); return 0; }
    remove(p);
    return rename(tmp, p) == 0;
}
static void brain_save(void) { if (brain_write("bots_brain.txt")) g_brain_dirty = 0; g_brain_saved = now_ms(); }

static char *file_text(const char *name, size_t max)
{
    char p[600], *t;
    long n;
    FILE *f;
    path_of(p, sizeof p, name);
    if (!(f = fopen(p, "rb"))) return NULL;
    fseek(f, 0, SEEK_END); n = ftell(f); fseek(f, 0, SEEK_SET);
    if (n < 0 || (size_t)n > max || !(t = (char *)malloc((size_t)n + 1))) { fclose(f); return NULL; }
    n = (long)fread(t, 1, (size_t)n, f);
    t[n] = 0;
    fclose(f);
    return t;
}

/* The copies, bots_brain-<date>-<time>.txt: the names, newest first. */
static int name_cmp(const void *a, const void *b) { return strcmp((const char *)b, (const char *)a); }
static int copy_name_ok(const char *n)
{
    int i;
    if (strlen(n) != 30 || strncmp(n, "bots_brain-", 11) || strcmp(n + 26, ".txt")) return 0;
    for (i = 11; i < 26; i++) if (i == 19 ? n[i] != '-' : !isdigit((unsigned char)n[i])) return 0;
    return 1;
}
static int copies(char (*out)[32], int max)
{
    int n = 0;
#ifdef _WIN32
    WIN32_FIND_DATAA d;
    char p[600];
    HANDLE h;
    path_of(p, sizeof p, "bots_brain-*.txt");
    if ((h = FindFirstFileA(p, &d)) != INVALID_HANDLE_VALUE) {
        do { if (n < max && copy_name_ok(d.cFileName)) memcpy(out[n++], d.cFileName, 31); } while (FindNextFileA(h, &d));
        FindClose(h);
    }
#else
    DIR *d = opendir(g_data);
    struct dirent *e;
    while (d && (e = readdir(d)) != NULL) if (n < max && copy_name_ok(e->d_name)) memcpy(out[n++], e->d_name, 31);
    if (d) closedir(d);
#endif
    qsort(out, (size_t)n, 32, name_cmp);
    return n;
}
static void brain_copy(char *made)                         /* made: its name, 32 bytes, or NULL */
{
    char n[64][32], name[32], p[600];
    time_t t = time(NULL);
    int k;
    if (made) made[0] = 0;
    if (!g_nbrain && !g_brain_set[0]) return;
    for (;; t++) {                                        /* two in one second: the next second's name */
        FILE *f;
        strftime(name, sizeof name, "bots_brain-%Y%m%d-%H%M%S.txt", localtime(&t));
        path_of(p, sizeof p, name);
        if (!(f = fopen(p, "rb"))) break;
        fclose(f);
    }
    if (made) memcpy(made, name, sizeof name);
    brain_write(name);
    for (k = copies(n, 64); k > BRAIN_COPIES; k--) { path_of(p, sizeof p, n[k - 1]); remove(p); }   /* the oldest go */
}

static void bot_send(Client *c, int level)               /* level 0: its own */
{
    Buf b = { 0 };
    char t[260];
    Bot *o = bot_find(c->install);
    if (!o || !c->used || !c->num || c->away || c->closing) return;
    snprintf(t, sizeof t, "level=%d\n%s%s%s\n", level ? level : o->level, S.bots_chars[0] ? "chars=" : "", S.bots_chars, S.bots_chars[0] ? "\n" : "");
    buf_add(&b, t, strlen(t));
    brain_text(&b);
    send_msg(c, 'A', b.p, b.n);
    buf_free(&b);
}
static void bot_brain_send(Client *c) { bot_send(c, 0); }
static void bots_brain_send_all(void)
{
    int i;
    for (i = 0; i < MAX_CONN; i++) if (g_c[i].used && g_c[i].num && g_c[i].bot) bot_brain_send(&g_c[i]);
}

/* 'A' from a bot: what its last fight taught. */
static void on_learned(Client *c, char *text)
{
    int n;
    if (!c->bot || (n = brain_parse(text, 5000)) <= 0) return;
    brain_changed();
    logf_("%s learned from its fight: %d records, the brain has %d", c->name, n, g_nbrain);
    bot_brain_send(c);
}

/* ---- in the room -------------------------------------------------------------------------------------------------- */

/* The hello's bot=<key>: NULL and *out set, or why it is refused. A game without one is a person's. */
static const char *bot_hello(const char *key, const char *install, Bot **out)
{
    Bot *b = bot_find(install);
    *out = NULL;
    if (!key[0]) return b ? "that install ID belongs to one of the room's bots" : NULL;
    if (!b || strcmp(b->key, key)) return "the room has no such bot";
    *out = b;
    return NULL;
}
/* The hello: c->bot set, and the name the operator gave it. */
static const char *bot_check(Client *c, const char *key, char *name, size_t n)
{
    Bot *b;
    const char *no = bot_hello(key, c->install, &b);
    if (no || !b) return no;
    c->bot = 1;
    b->other_build = 0;
    snprintf(name, n, "%s", b->name);
    return NULL;
}
static void bot_wrong_build(const Client *c) { Bot *b = bot_find(c->install); if (b) b->other_build = 1; }
static void bots_other_build(void)                         /* the room took a person's version: bots of another leave */
{
    int i;
    for (i = 0; i < MAX_CONN; i++) {
        Client *c = &g_c[i];
        if (!c->used || !c->num || !c->bot || c->closing) continue;
        room_leave(c, NULL);
        client_close(c, 1);                            /* they come back by themselves if theirs is the same */
    }
}
static int people_here(void)
{
    int i, n = 0;
    for (i = 0; i < MAX_CONN; i++) if (g_c[i].used && g_c[i].num && !g_c[i].closing && !g_c[i].bot) n++;
    return n;
}
static int is_bot(int num) { Client *c = by_num(num); return c && c->bot; }
static int people_waiting(void)                          /* away ones do not count: nobody can play them now */
{
    int i, n = 0;
    for (i = 0; i < g_nline; i++) n += !is_bot(g_line[i]) && !is_away(g_line[i]);
    return n;
}
static int match_of_bots(void) { return g_m.state != MS_NONE && g_m.bot[0] && g_m.bot[1]; }

/* People ready to play who have no opponent: those in the line, and the last match's winner. */
static int people_ready(void) { return people_waiting() + (g_champ && !is_bot(g_champ) && !is_away(g_champ)); }
static uint64_t g_bots_over;            /* when the last match with a person in it ended */
static uint64_t g_bots_one;             /* since when just one person is ready */
static int g_bots_row;                  /* matches with people since the last rest */
static uint64_t g_bots_rest_until;
static int g_bots_asker;                /* who asked for a bot (bots_ask): until they play a person or leave */

static int bots_hours(void)                                /* 1: they play at this hour */
{
    time_t t = time(NULL);
    int h = localtime(&t)->tm_hour, a = S.bots_from, b = S.bots_to;
    return a == b || (a < b ? h >= a && h < b : h >= a || h < b);
}
static uint64_t g_bots_show;            /* !bot !bot: the bots play each other, once; asked for then */
static int bots_showing(void) { return g_bots_show && !people_ready(); }
/* bots_any: who wrote !bot is ready, so no other rule holds. */
static int bots_called(void)
{
    return S.bots_any && g_bots_asker && by_num(g_bots_asker) && (line_pos(g_bots_asker) >= 0 || g_champ == g_bots_asker);
}
/* The rules that hold however many people wait. */
static int bots_allowed(void)
{
    if (bots_called()) return 1;
    if (S.bots_below && people_here() >= S.bots_below) return 0;
    if (!bots_hours() || (g_bots_rest_until && now_ms() < g_bots_rest_until)) return 0;
    if (S.bots_ask && !(g_bots_asker && by_num(g_bots_asker) && (line_pos(g_bots_asker) >= 0 || g_champ == g_bots_asker))) return 0;
    return 1;
}
/* Nobody is ready: the bots play each other, in an empty room (bots_when=always) or while people are here too (bots_idle).
 * The other rules are for playing people; only the hours hold, and the time people get after their match. */
static int bots_practise(void)
{
    if (people_here() ? !S.bots_idle : strcmp(S.bots_when, "always") != 0) return 0;
    if (people_ready() || (g_m.state != MS_NONE && !match_of_bots()) || !bots_hours()) return 0;
    return !g_bots_over || now_ms() - g_bots_over >= (uint64_t)S.bots_wait * 1000u;
}
/* Whether a bot may be in the line now. */
static int bots_may_line(void)
{
    uint64_t now = now_ms(), wait = (uint64_t)S.bots_wait * 1000u;
    int ready = people_ready();
    if (bots_called() || bots_showing() || bots_practise()) return 1;
    if (!bots_allowed()) return 0;
    if (g_bots_over && now - g_bots_over < wait) return 0;
    if (!S.bots_upto) return 1;
    if (g_m.state != MS_NONE) return S.bots_upto > 1 && ready + 1 <= S.bots_upto;   /* the match's winner will be ready too */
    if (ready < 1 || ready > S.bots_upto) return 0;
    if (ready > 1 || people_here() < 2) return 1;
    return g_bots_one && now - g_bots_one >= wait;         /* others are here: time for one of them to line up instead */
}
/* The bots that may not be in the line leave it. */
static void bots_line(void)
{
    int i;
    if (g_bots_asker && !by_num(g_bots_asker)) g_bots_asker = 0;
    if (g_bots_show && g_m.state != MS_NONE) g_bots_show = now_ms();
    else if (g_bots_show && (now_ms() - g_bots_show > 60000 || !people_here())) g_bots_show = 0;
    if (g_m.state != MS_NONE || people_ready() != 1) g_bots_one = 0;
    else if (!g_bots_one) {
        g_bots_one = now_ms();
        if (S.bots_ask) {                                 /* one person waits: how to ask, once */
            int n = g_champ && !is_bot(g_champ) ? g_champ : 0, here = 0;
            Client *c;
            for (i = 0; i < g_nline && !n; i++) if (!is_away(g_line[i])) n = g_line[i];
            c = by_num(n);
            for (i = 0; i < MAX_CONN; i++) here += g_c[i].used && g_c[i].num && g_c[i].bot;
            if (c && !c->bot && !c->bot_told && g_bots_asker != n && here && bots_hours()) {
                c->bot_told = 1;
                chat_tell(c, "Nobody to play? Write !bot in the chat to play the bot");
            }
        }
    }
    if (g_champ && is_bot(g_champ) && (S.bots_upto || (people_ready() && !bots_allowed()))) {
        by_num(g_champ)->streak = 0;
        g_champ = 0;
        g_dirty = 1;
    }
    if (bots_may_line()) return;
    for (i = g_nline - 1; i >= 0; i--) if (is_bot(g_line[i])) line_remove(g_line[i]);
}

/* How many times a line says !bot, in any letters; 0 when it says anything else too. */
static int bots_said(const char *t)
{
    int n = 0;
    for (;;) {
        while (*t == ' ') t++;
        if (!*t) return n;
        if (t[0] != '!' || (t[1] | 32) != 'b' || (t[2] | 32) != 'o' || (t[3] | 32) != 't' || (t[4] && t[4] != ' ' && t[4] != '!')) return 0;
        t += 4;
        n++;
    }
}
/* !bot in the chat: 1 when it was that (not shown to the others). */
static int bots_asked(Client *c, const char *t)
{
    int i, here = 0, said = bots_said(t);
    if ((!S.bots_ask && !S.bots_any) || c->bot || !said) return 0;
    for (i = 0; i < MAX_CONN; i++) here += g_c[i].used && g_c[i].num && g_c[i].bot;
    if (!here) { chat_tell(c, "No bot is here now"); return 1; }
    if (g_m.state != MS_NONE && (g_m.bot[0] || g_m.bot[1])) { chat_tell(c, "A bot is fighting now: ask again when the fight is over"); return 1; }
    if (!S.bots_any && !bots_hours()) { chat_tell(c, "The bot does not play at this hour"); return 1; }
    if (!S.bots_any && g_bots_rest_until && now_ms() < g_bots_rest_until) { chat_tell(c, "The bot rests for %d more min", (int)((g_bots_rest_until - now_ms() + 59999) / 60000)); return 1; }
    c->bot_told = 1;
    if (said > 1) {                                       /* one fight for each time it is asked */
        if (here < 2) { chat_tell(c, "Only one bot is here: it has no other to play"); return 1; }
        if (people_ready() && g_m.state == MS_NONE) { chat_tell(c, "Someone is ready to play: the bots play each other only while nobody is"); return 1; }
        if (g_bots_show) { chat_tell(c, "Already asked for: the bots play each other next"); return 1; }
        logf_("%s asks the bots to play each other", c->name);
        g_bots_show = now_ms();
        g_bot_hold = 0;
        chat_tell(c, g_m.state != MS_NONE ? "The bots play each other after this match, if nobody is ready" : "The bots play each other");
        return 1;
    }
    if (g_bots_asker != c->num) logf_("%s asks for a bot", c->name);
    g_bots_asker = c->num;
    chat_tell(c, "The bot plays you when you are ready and nobody else is waiting");
    return 1;
}

/* ---- the level that suits each person (bots_adapt): bots_people.txt, "install level wins" a line,
 * newest last. A new person starts at bots_start. The bot goes down one level when it has won bots_down matches in a row
 * against them, over as many visits as it takes; when it loses: bots_up. ---- */

#define SKILL_MAX 1000
typedef struct { char id[33]; int level, wins; } Skill;      /* wins: the bot's, in a row, at this level */
static Skill g_skill[SKILL_MAX];
static int g_nskill;

static void skills_load(void)
{
    char p[600], line[100];
    FILE *f;
    path_of(p, sizeof p, "bots_people.txt");
    if (!(f = fopen(p, "r"))) return;
    while (g_nskill < SKILL_MAX && fgets(line, sizeof line, f))
        if (g_skill[g_nskill].wins = 0, sscanf(line, "%32[0-9a-f] %d %d", g_skill[g_nskill].id, &g_skill[g_nskill].level, &g_skill[g_nskill].wins) >= 2) {
            g_skill[g_nskill].level = clampi(g_skill[g_nskill].level, 1, 10);
            g_nskill++;
        }
    fclose(f);
}
static int skill_of(const char *install, int *wins)
{
    int i;
    for (i = 0; i < g_nskill; i++) if (!strcmp(g_skill[i].id, install)) { *wins = g_skill[i].wins; return g_skill[i].level; }
    *wins = 0;
    return S.bots_start;
}
static void skill_result(const char *install, int won)
{
    int wins, level = skill_of(install, &wins);
    char p[600], tmp[620];
    FILE *f;
    int i;
    if (strlen(install) != 32) return;
    for (i = 0; i < g_nskill; i++) if (!strcmp(g_skill[i].id, install)) break;
    if (i == SKILL_MAX) i = 0;                            /* full: who played longest ago goes */
    if (i < g_nskill) { memmove(&g_skill[i], &g_skill[i + 1], (size_t)(g_nskill - i - 1) * sizeof g_skill[0]); g_nskill--; }
    snprintf(g_skill[g_nskill].id, sizeof g_skill[0].id, "%s", install);
    if (won) { if (++wins >= S.bots_down) { level--; wins = 0; } }
    else { wins = 0; if (S.bots_up == 1) level++; else if (S.bots_up == 2 && level < S.bots_start) level = S.bots_start; }
    g_skill[g_nskill].wins = wins;
    g_skill[g_nskill++].level = clampi(level, 1, 10);
    path_of(p, sizeof p, "bots_people.txt");
    snprintf(tmp, sizeof tmp, "%s.new", p);
    if (!(f = fopen(tmp, "w"))) return;
    for (i = 0; i < g_nskill; i++) fprintf(f, "%s %d %d\n", g_skill[i].id, g_skill[i].level, g_skill[i].wins);
    fclose(f);
    remove(p);
    rename(tmp, p);
}
/* A match is about to be sent out: the bot's game reads its level when it starts. */
static void bots_match_starts(void)
{
    int k, l, wins;
    if (!g_m.bot[0] && !g_m.bot[1]) g_bots_asker = 0;     /* two people play */
    g_bots_show = 0;
    if (!S.bots_adapt || g_m.bot[0] == g_m.bot[1]) return;
    k = g_m.bot[1] ? 1 : 0;
    {
        Client *c = by_num(g_m.num[k]);
        Bot *b = bot_find(g_m.install[k]);
        if (!c || !b) return;
        l = skill_of(g_m.install[!k], &wins);
        bot_send(c, l);
        logf_("%s plays %s at level %d", b->name, g_m.name[!k], l);
    }
}

/* Before a match starts: 0 while the bots hold back. */
static int bots_may_start(void)
{
    int waiting = people_waiting(), champ_bot = g_champ && is_bot(g_champ);
    uint64_t now = now_ms();
    if (champ_bot && waiting >= 2) {                      /* two people wait: they play each other */
        int n = g_champ;
        by_num(n)->streak = 0;
        g_champ = 0;
        line_add(n);
        return 1;
    }
    if (waiting + (g_champ && !champ_bot) >= 2) return 1;     /* two people */
    if (waiting + (g_champ && !champ_bot) == 1) return now >= g_bot_hold;   /* one: after people's match, time for the other to get ready again */
    if (strcmp(S.bots_when, "always") && !people_here()) return 0;      /* nobody to watch */
    return now >= g_bot_hold;
}
static void bots_match_over(int winner_side, const char *result)
{
    int k;
    if (!g_m.bot[0] || !g_m.bot[1]) {                     /* a person played */
        uint64_t now = now_ms(), rest = (uint64_t)S.bots_rest * 60000u;
        if (!g_m.bot[0] && !g_m.bot[1]) { g_bots_row = 0; g_bots_rest_until = 0; }
        else if (winner_side >= 0) {
            if (g_bots_over && now - g_bots_over >= rest) g_bots_row = 0;
            if (S.bots_row && ++g_bots_row >= S.bots_row) {
                g_bots_row = 0;
                g_bots_rest_until = now + rest;
                server_say("The bot rests for %d minute%s", S.bots_rest, S.bots_rest == 1 ? "" : "s");
            }
        }
        g_bots_over = now;
    }
    if (!g_m.bot[0] && !g_m.bot[1]) { g_bot_hold = S.bots_upto ? 0 : now_ms() + (uint64_t)(S.winner_secs + 15) * 1000u; return; }   /* bots_upto: bots_wait does it */
    if (g_m.bot[0] && g_m.bot[1]) g_bot_hold = now_ms() + 8000;
    if (winner_side < 0) return;
    for (k = 0; k < 2; k++) {
        Bot *b = g_m.bot[k] ? bot_find(g_m.install[k]) : NULL;
        int won = winner_side == k;
        if (!b || strcmp(result, "ok")) continue;
        if (g_m.bot[!k]) { if (won) b->bw++; else b->bl++; }
        else {
            if (won) b->w++; else b->l++;
            if (S.bots_adapt) skill_result(g_m.install[!k], won);
        }
    }
    bots_save();
}
/* The room is full and a person comes: a bot that is not playing leaves, else one that plays another bot. */
static int bots_make_room(void)
{
    int i, pass;
    for (pass = 0; pass < 2; pass++)
        for (i = MAX_CONN - 1; i >= 0; i--) {
            Client *c = &g_c[i];
            Bot *b;
            if (!c->used || !c->num || !c->bot || c->closing || (in_match(c->num) && !(pass && match_of_bots()))) continue;
            if ((b = bot_find(c->install)) != NULL) b->t_next = now_ms() + 60000;
            send_text(c, 'K', "a person needs the place");
            room_leave(c, NULL);
            client_close(c, 1);
            return 1;
        }
    return 0;
}

/* ---- starting them (Linux) ---------------------------------------------------------------------------------------- */

static char g_bot_prog[600];        /* the game to start; empty: this server can't start bots */
static const char *g_bot_why = "";

static void bots_program(void)
{
#ifdef _WIN32
    g_bot_why = "A server on Windows can't start bots itself: add bots that run on another PC (Linux).";
#else
    char self[500], *e;
    ssize_t n;
    g_bot_prog[0] = 0;
    if (S.bot_program[0]) snprintf(g_bot_prog, sizeof g_bot_prog, "%s", S.bot_program);
    else if ((n = readlink("/proc/self/exe", self, sizeof self - 1)) > 0) {      /* beside the server */
        self[n] = 0;
        if ((e = strrchr(self, '/')) != NULL) { *e = 0; snprintf(g_bot_prog, sizeof g_bot_prog, "%s/mvc2_recomp", self); }
    }
    if (g_bot_prog[0] && !access(g_bot_prog, X_OK)) { g_bot_why = ""; return; }
    g_bot_why = S.bot_program[0] ? "The game set as bot_program in lobby.ini is not there or can't be run."
                                 : "The server doesn't know where the game is: put its path in lobby.ini as bot_program=<path>.";
    g_bot_prog[0] = 0;
#endif
}

#ifndef _WIN32
static void bot_start(Bot *b)
{
    char dir[700], lib[700], v[16][760], addr[40], *e;
    const char *log = getenv("MVC2_LOBBY_BOTLOG");
    int i = (int)(b - g_bot), n = 0, k, fd, max;
    pid_t p;
    path_of(dir, sizeof dir, "bots");
    make_dir(dir);
    snprintf(dir + strlen(dir), sizeof dir - strlen(dir), "/%s", b->id);
    make_dir(dir);
    if ((e = realpath(dir, NULL)) != NULL) {          /* the game runs in its own folder: a relative --data means nothing there */
        if (strlen(e) < sizeof dir) strcpy(dir, e);
        free(e);
    }
    snprintf(v[n++], sizeof v[0], "RECOMP_HEADLESS=1");
    snprintf(v[n++], sizeof v[0], "MVC2_PUBLIC_SERVER=off");
    snprintf(v[n++], sizeof v[0], "MVC2_BOT_KEY=%s", b->key);
    snprintf(v[n++], sizeof v[0], "MVC2_BOT_LEVEL=%d", b->level);
    snprintf(v[n++], sizeof v[0], "MVC2_LOBBY_ID=%s", b->id);
    snprintf(v[n++], sizeof v[0], "MVC2_LOBBY_NAME=%s", b->name);
    snprintf(v[n++], sizeof v[0], "MVC2_LOBBY_PORT=%d", 7100 + i);
    snprintf(v[n++], sizeof v[0], "MVC2_BOT_MEMORY=%s/bot_assists.txt", dir);
    snprintf(v[n++], sizeof v[0], "MVC2_BOT_DIR=%s", dir);
    snprintf(v[n++], sizeof v[0], "RECOMP_SAVE_DIR=%s", dir);
    snprintf(v[n++], sizeof v[0], "XDG_DATA_HOME=%s", dir);
    snprintf(lib, sizeof lib, "%s", g_bot_prog);
    if ((e = strrchr(lib, '/')) != NULL) *e = 0;
    snprintf(v[n++], sizeof v[0], "LD_LIBRARY_PATH=%s/lib", lib);
    snprintf(addr, sizeof addr, "127.0.0.1:%d", S.port);
    max = (int)sysconf(_SC_OPEN_MAX);
    if (max < 0 || max > 4096) max = 4096;
    p = fork();
    if (p < 0) { logf_("can't start %s: %s", b->name, strerror(errno)); b->t_next = now_ms() + 60000; return; }
    if (!p) {
        sigset_t none;
        sigemptyset(&none);
        sigprocmask(SIG_SETMASK, &none, NULL);
        signal(SIGPIPE, SIG_DFL); signal(SIGINT, SIG_DFL); signal(SIGTERM, SIG_DFL);
        setsid();
        prctl(PR_SET_PDEATHSIG, SIGTERM);             /* it ends with the server */
        if (setpriority(PRIO_PROCESS, 0, 5)) {}       /* the room comes first */
        for (k = 0; k < n; k++) { char *q = strdup(v[k]); if (q) putenv(q); }
        unsetenv("DISPLAY"); unsetenv("WAYLAND_DISPLAY"); unsetenv("MVC2_LOBBY");
        fd = open("/dev/null", O_RDWR);
        if (fd >= 0) { dup2(fd, 0); dup2(fd, 1); dup2(fd, 2); }
        if (log && *log == '1') {                     /* tests: what its games say (it is a lot) */
            char lp[760];
            snprintf(lp, sizeof lp, "%s/bot.log", dir);
            if ((fd = open(lp, O_WRONLY | O_CREAT | O_TRUNC, 0644)) >= 0) { dup2(fd, 1); dup2(fd, 2); }
        }
        for (k = 3; k < max; k++) close(k);
        if (chdir(lib)) {}
        execl(g_bot_prog, g_bot_prog, "--lobby", addr, (char *)NULL);
        _exit(127);
    }
    b->pid = (int)p; b->stopping = 0; b->t_start = now_ms();
    logf_("bot %s started (level %d, process %d)", b->name, b->level, b->pid);
}
static void bot_stop(Bot *b)
{
    if (!b->pid || b->stopping) return;
    b->stopping = 1; b->t_stop = now_ms();
    kill(-b->pid, SIGTERM); kill(b->pid, SIGTERM);
}
static void bots_reap(uint64_t now)
{
    int i, st;
    for (i = 0; i < g_nbot; i++) {
        Bot *b = &g_bot[i];
        if (!b->pid) continue;
        if (b->stopping && now - b->t_stop > 5000) { kill(-b->pid, SIGKILL); kill(b->pid, SIGKILL); }
        if (waitpid(b->pid, &st, WNOHANG) != b->pid) continue;
        kill(-b->pid, SIGKILL);                       /* its game, if that is still there */
        b->pid = 0;
        if (b->stopping) { logf_("bot %s stopped", b->name); b->fails = 0; b->t_next = now + 1000; }
        else {
            if (now - b->t_start > 120000) b->fails = 0;
            b->fails++;
            b->t_next = now + (b->fails > 6 ? 300000u : 5000u << (b->fails - 1));
            logf_("bot %s ended by itself (%s %d): again in %d s", b->name, WIFEXITED(st) ? "code" : "signal", WIFEXITED(st) ? WEXITSTATUS(st) : WTERMSIG(st), (int)((b->t_next - now) / 1000));
        }
        b->stopping = 0;
    }
}
#endif

/* How many of the server's own bots are wanted now. */
static int bots_wanted(void)
{
    static uint64_t last_person;
    int people = people_here();
    uint64_t now = now_ms();
    if (people) last_person = now;
    if (S.paused) return -1;                              /* as it is */
    if (!strcmp(S.bots_when, "always") && bots_hours()) return S.bots;
    if (!bots_hours() && !S.bots_any) return 0;           /* bots_any: they stay, someone may ask */
    if (!people) return last_person && now - last_person < 60000 ? -1 : 0;
    if (!strcmp(S.bots_when, "alone") && people >= 2) return 0;
    return S.bots;
}

static Bot *bot_new(const char *name, int level, int away)
{
    uint8_t r[16];
    Bot *b;
    int i, k;
    if (g_nbot >= BOTS_MAX) return NULL;
    b = &g_bot[g_nbot];
    memset(b, 0, sizeof *b);
    random_bytes(r, sizeof r); to_hex(r, sizeof r, b->id);
    random_bytes(r, sizeof r); to_hex(r, sizeof r, b->key);
    if (name && name[0]) snprintf(b->name, sizeof b->name, "%s", name);
    else for (k = 1; ; k++) {
        snprintf(b->name, sizeof b->name, "Bot %d", k);
        for (i = 0; i < g_nbot; i++) if (!strcmp(g_bot[i].name, b->name)) break;
        if (i == g_nbot) break;
    }
    b->level = level; b->away = away;
    g_nbot++;
    return b;
}

static void bots_tick(void)
{
    static uint64_t t_last;
    static int day = -1;
    uint64_t now = now_ms();
    time_t tt;
    int i, own = 0;
    if (now - t_last < 500) return;
    t_last = now;
    if (match_of_bots() && people_waiting()) {
        logf_("a person is ready: the bots' match %u ends", g_m.id);
        match_end(-1, "void-bots");
        g_bot_hold = 0;
    }
    if (g_brain_dirty && now - g_brain_saved > 30000) brain_save();
    tt = time(NULL);
    { int d = localtime(&tt)->tm_yday; if (day >= 0 && d != day) brain_copy(NULL); day = d; }
    for (i = 0; i < g_nbot; i++) own += !g_bot[i].away;
    while (own < S.bots) { if (!bot_new(NULL, S.bot_level, 0)) break; own++; bots_save(); }
#ifndef _WIN32
    {
        int want = bots_wanted(), k = 0;
        bots_reap(now);
        for (i = 0; i < g_nbot; i++) {
            Bot *b = &g_bot[i];
            if (b->away) continue;
            k++;
            if (k > S.bots || (want >= 0 && k > want)) {
                Client *c = bot_client(b);
                if (!b->pid || b->stopping || (k <= S.bots && c && in_match(c->num))) continue;   /* it plays its match out */
                if (c) { room_leave(c, NULL); client_close(c, 1); }
                bot_stop(b);
            } else if (want > 0 && !b->pid && g_bot_prog[0] && now >= b->t_next) { bot_start(b); return; }   /* one at a time */
        }
    }
#endif
}

static void bots_init(void)
{
    char p[600], line[400], *t;
    FILE *f;
    path_of(p, sizeof p, "bots.txt");
    if ((f = fopen(p, "r")) != NULL) {
        while (fgets(line, sizeof line, f) && g_nbot < BOTS_MAX) {
            Bot *b = &g_bot[g_nbot];
            memset(b, 0, sizeof *b);
            if (line[0] != '#' && sscanf(line, "%32[0-9a-f]\t%32[0-9a-f]\t%32[^\t\r\n]\t%d\t%d\t%d\t%d\t%d\t%d", b->id, b->key, b->name, &b->level, &b->away, &b->w, &b->l, &b->bw, &b->bl) >= 5) {
                b->level = clampi(b->level, 1, 10);
                g_nbot++;
            }
        }
        fclose(f);
    }
    if ((t = file_text("bots_brain.txt", BRAIN_BYTES)) != NULL) {
        char *v = strstr(t, "change ");
        if (v && v < t + 80) g_brain_ver = (uint32_t)strtoul(v + 7, NULL, 10);
        brain_parse(t, 0);
        free(t);
        brain_changed();
        g_brain_ver--;
        g_brain_dirty = 0;
    }
    skills_load();
    bots_program();
    if (S.bots && g_bot_why[0]) logf_("no bots: %s", g_bot_why);
}

static void bots_stop(void)
{
    if (g_brain_dirty) brain_save();
#ifndef _WIN32
    {
        int i, k, left = 1;
        for (i = 0; i < g_nbot; i++) bot_stop(&g_bot[i]);
        for (k = 0; k < 30 && left; k++) {
            for (i = 0, left = 0; i < g_nbot; i++) if (g_bot[i].pid) { if (waitpid(g_bot[i].pid, NULL, WNOHANG) == g_bot[i].pid) { kill(-g_bot[i].pid, SIGKILL); g_bot[i].pid = 0; } else left++; }
            if (left) usleep(100000);
        }
        for (i = 0; i < g_nbot; i++) if (g_bot[i].pid) kill(-g_bot[i].pid, SIGKILL);
    }
#endif
}

/* ---- the web UI --------------------------------------------------------------------------------------------------- */

static void bots_state_json(Buf *b)                       /* in /api/state */
{
    char t[300];
    int i;
    snprintf(t, sizeof t, ",\"bots\":{\"count\":%d,\"when\":\"%s\",\"ranked\":%d,\"level\":%d,\"max\":%d,\"upto\":%d,\"below\":%d,\"wait\":%d", S.bots, S.bots_when, S.bots_ranked, S.bot_level, BOTS_MAX, S.bots_upto, S.bots_below, S.bots_wait);
    buf_add(b, t, strlen(t));
    {
        time_t tt = time(NULL);
        struct tm g = *gmtime(&tt), l = *localtime(&tt);
        int off = (l.tm_hour - g.tm_hour) * 60 + l.tm_min - g.tm_min;     /* the server's clock against UTC, minutes */
        if (l.tm_yday != g.tm_yday) off += (l.tm_year != g.tm_year ? l.tm_year > g.tm_year : l.tm_yday > g.tm_yday) ? 1440 : -1440;
        snprintf(t, sizeof t, ",\"from\":%d,\"to\":%d,\"utc\":%d,\"row\":%d,\"rest\":%d,\"ask\":%d,\"any\":%d,\"idle\":%d,\"adapt\":%d,\"start\":%d,\"down\":%d,\"up\":%d", S.bots_from, S.bots_to, off, S.bots_row, S.bots_rest, S.bots_ask, S.bots_any, S.bots_idle, S.bots_adapt, S.bots_start, S.bots_down, S.bots_up);
        buf_add(b, t, strlen(t));
    }
    jkv_str(b, "chars", S.bots_chars, 1);
    jkv_str(b, "why", g_bot_why, 1);
    snprintf(t, sizeof t, ",\"brain\":{\"records\":%d,\"tries\":%.0f,\"change\":%u,\"time\":%lld},\"list\":[", g_nbrain, g_brain_tries, g_brain_ver, g_brain_t);
    buf_add(b, t, strlen(t));
    for (i = 0; i < g_nbot; i++) {
        Bot *o = &g_bot[i];
        Client *c = bot_client(o);
        buf_add(b, i ? ",{" : "{", i ? 2 : 1);
        jkv_str(b, "id", o->id, 0);
        jkv_str(b, "name", o->name, 1);
        jkv_int(b, "level", o->level, 1);
        jkv_int(b, "away", o->away, 1);
        jkv_str(b, "state", c ? in_match(c->num) ? "playing" : "in the room" : o->other_build ? "its game is another version than the room's" : o->pid ? o->stopping ? "leaving" : "starting" : o->fails ? "stopped by itself, starts again" : "not here", 1);
        snprintf(t, sizeof t, ",\"w\":%d,\"l\":%d,\"bw\":%d,\"bl\":%d}", o->w, o->l, o->bw, o->bl);
        buf_add(b, t, strlen(t));
    }
    buf_add(b, "]}", 2);
}

/* "bot_..." actions, the operator's. */
static const char *bots_action(const Account *a, const char *act, const char *body)
{
    char id[64], name[200], v[32];
    Bot *b;
    Client *c;
    form_get(body, "id", id, sizeof id);
    form_get(body, "name", name, sizeof name);
    form_get(body, "level", v, sizeof v);
    clean_text(name, NAME_LEN + 1);
    if (!strcmp(act, "bot_add")) {
        char away[8];
        form_get(body, "away", away, sizeof away);
        if (name[0] && name_reserved(name)) return "that name is kept for the room's own messages";
        if (!(b = bot_new(name, v[0] ? clampi(atoi(v), 1, 10) : S.bot_level, atoi(away) != 0))) return "there are as many bots as the room can hold";
        if (!b->away) { int i, own = 0; for (i = 0; i < g_nbot; i++) own += !g_bot[i].away; if (S.bots < own) { S.bots = own; settings_save(); } }
        bots_save();
        action_log(a->name, "added the bot %s (level %d%s)", b->name, b->level, b->away ? ", on another PC" : "");
        return NULL;
    }
    if (!(b = bot_find(id))) return "no such bot";
    c = bot_client(b);
    if (!strcmp(act, "bot_set")) {
        if (name[0] && strcmp(name, b->name)) {
            if (name_reserved(name)) return "that name is kept for the room's own messages";
            action_log(a->name, "renamed the bot %s to %s", b->name, name);
            snprintf(b->name, sizeof b->name, "%s", name);
            if (c && !in_match(c->num)) { snprintf(c->name, sizeof c->name, "%s", name); g_dirty = 1; }
        }
        if (v[0] && clampi(atoi(v), 1, 10) != b->level) {
            b->level = clampi(atoi(v), 1, 10);
            action_log(a->name, "set the bot %s to level %d", b->name, b->level);
            if (c) bot_brain_send(c);
        }
        bots_save();
        return NULL;
    }
    if (!strcmp(act, "bot_del")) {
        int i = (int)(b - g_bot), own = 0, k;
        action_log(a->name, "removed the bot %s", b->name);
        if (c) { send_text(c, 'K', "this bot was removed"); room_leave(c, NULL); client_close(c, 1); }
#ifndef _WIN32
        if (b->pid) { kill(-b->pid, SIGKILL); kill(b->pid, SIGKILL); waitpid(b->pid, NULL, 0); }
#endif
        memmove(&g_bot[i], &g_bot[i + 1], (size_t)(g_nbot - i - 1) * sizeof g_bot[0]);
        g_nbot--;
        for (k = 0; k < g_nbot; k++) own += !g_bot[k].away;
        if (S.bots > own) { S.bots = own; settings_save(); }
        bots_save();
        return NULL;
    }
    return "unknown action";
}

static void web_json(WebConn *w, int code, const char *json);
/* /api/bots/...: brain (GET the file; POST another: mode=replace or merge), copies (GET), copy (POST name=: back to it),
 * reset (POST), key (GET id=: what a bot on another PC needs). The operator's. */
static void bots_web(WebConn *w, const Account *a, const char *method, const char *what, const char *query, char *body)
{
    char v[64];
    int post = !strcmp(method, "POST");
    if (!post && !strcmp(what, "brain")) {
        Buf b = { 0 };
        brain_text(&b);
        web_send(w, 200, "text/plain; charset=utf-8", b.p, b.n, "Content-Disposition: attachment; filename=\"bots_brain.txt\"\r\n");
        buf_free(&b);
    } else if (!post && !strcmp(what, "copies")) {
        char n[64][32];
        Buf b = { 0 };
        int i, k = copies(n, 64);
        buf_add(&b, "{\"copies\":[", 11);
        for (i = 0; i < k; i++) { if (i) buf_add(&b, ",", 1); json_str(&b, n[i]); }
        buf_add(&b, "]}", 2);
        web_send(w, 200, "application/json", b.p, b.n, NULL);
        buf_free(&b);
    } else if (!post && !strcmp(what, "key")) {
        Bot *o;
        Buf b = { 0 };
        form_get(query, "id", v, sizeof v);
        if (!(o = bot_find(v)) || !o->away) { web_err(w, 404, "no such bot"); return; }
        buf_add(&b, "{", 1);
        jkv_str(&b, "key", o->key, 0);
        jkv_str(&b, "id", o->id, 1);
        jkv_str(&b, "name", o->name, 1);
        buf_add(&b, "}", 1);
        web_send(w, 200, "application/json", b.p, b.n, NULL);
        buf_free(&b);
    } else if (post && (!strcmp(what, "brain") || !strcmp(what, "copy") || !strcmp(what, "reset"))) {
        char *text = NULL, *old, mode[16], made[32];
        Buf o = { 0 };
        int n = 0, merge;
        form_get(query, "mode", mode, sizeof mode);
        merge = !strcmp(what, "brain") && !strcmp(mode, "merge");
        if (!strcmp(what, "copy")) {
            form_get(body, "name", v, sizeof v);
            if (!copy_name_ok(v) || !(text = file_text(v, BRAIN_BYTES))) { web_err(w, 404, "that copy is not there"); return; }
        }
        brain_text(&o);                                   /* if the new one is no good, the old one stays */
        buf_add(&o, "", 1);
        old = (char *)o.p;
        brain_copy(made);
        if (!merge) brain_clear();
        if (strcmp(what, "reset")) n = brain_parse(text ? text : body, 0);
        free(text);
        if (strcmp(what, "reset") && n <= 0 && !g_brain_set[0]) {
            brain_clear();
            brain_parse(old, 0);
            if (made[0]) { char p[600]; path_of(p, sizeof p, made); remove(p); }
            buf_free(&o);
            web_err(w, 400, "that is not a bots' brain file");
            return;
        }
        buf_free(&o);
        brain_changed();
        brain_save();
        bots_brain_send_all();
        if (!strcmp(what, "reset")) action_log(a->name, "reset what the bots learned");
        else action_log(a->name, "%s the bots' brain (%d records)", merge ? "added to" : !strcmp(what, "copy") ? "went back to a copy of" : "replaced", n);
        web_json(w, 200, "{\"ok\":true}");
    } else web_err(w, 404, "not found");
}
