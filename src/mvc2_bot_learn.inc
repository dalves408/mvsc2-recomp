/*
 * mvc2_bot_learn.inc -- what the bot learns from its fights (included by mvc2_bot.c).
 *
 * Each choice it makes (which move, from which distance, in which situation; to attack, walk in, dash, jump or wait;
 * to guard or not) is followed for LN_FRAMES: the health it took off the other team less the health its own team lost.
 * The averages of those shift the choices it makes later, more the more often a choice was tried.
 *
 * The learning is a text file, the brain (MVC2_BOT_BRAIN=<file>), read when the game starts; in a room every match is a
 * newly started game, so a changed brain is used from the next match on. One record a line, "<key> <times> <sum>":
 *   m:<character>:<situation>:<distance>:<move>   situation 0 attack, 1 combo, 2 punish and anti-air
 *   n:<character>:<distance>:<attack|walk|dash|jump|wait|assist>
 *   g:<character>:<distance>:<0 no guard|1 guard>
 *   a:<character>:<assist type 0-2>               fights with it, fights won
 * and "!<name>=<value>" sets how it plays (s_set below). Characters in hex. Lines it does not know are left alone.
 *
 * After each fight what was learned in it goes to MVC2_BOT_LEARNED=<file> in the same form: the room's window sends it
 * to the room server, which adds it to the brain all its bots share (lobby/lobby_bots.c). MVC2_BOT_SELF=1 (training
 * without a server) adds it to the brain file here instead.
 */
#define LN_FRAMES 75
#define LN_MOVES  40
#define LN_DIST   5
enum { LC_ATTACK, LC_COMBO, LC_PUNISH, LC_N };
enum { LA_ATTACK, LA_WALK, LA_DASH, LA_JUMP, LA_WAIT, LA_ASSIST, LA_N };
static const char *const LA_NAME[LA_N] = { "attack", "walk", "dash", "jump", "wait", "assist" };
typedef struct { float n, s; } LnCell;
typedef struct {
    LnCell m[64][LC_N][LN_DIST][LN_MOVES], act[64][LN_DIST][LA_N], g[64][LN_DIST][2], as[64][3];
} LnTab;
static LnTab s_ln, s_lnew;                 /* the brain with what this game added; only what it added */
static int s_ln_on, s_ln_char, s_ln_ctx, s_ln_added;
static int s_ln_self;                      /* MVC2_BOT_SELF: fights against the CPU count */
extern int mvc2_net_session(void);
static int ln_counts(void) { return s_ln_on && (s_ln_self || mvc2_net_session()); }    /* not the title screen's demo fights */
static int s_tot[2];                       /* the health of the bot's team and of the other */
enum { SET_REACT, SET_GUARD, SET_ATTACK, SET_PUNISH, SET_ANTIAIR, SET_JUMP, SET_ASSIST, SET_LEARN, SET_N };
static struct { const char *name; int v; } s_set[SET_N] = {   /* percent added to the level's own chance, but: */
    { "react", 0 },                        /* frames it reacts later (or, below 0, sooner) */
    { "guard", 0 }, { "attack", 0 }, { "punish", 0 }, { "antiair", 0 }, { "jump", 0 }, { "assist", 0 },
    { "learn", 100 } };                    /* how much the learning counts, in percent */

typedef struct { LnCell *a, *b; uint32_t t; int me, opp; } LnWait;
static LnWait s_lw[64];
static int s_nlw;

static int ln_dist(int d) { return d < 130 ? 0 : d < 200 ? 1 : d < 300 ? 2 : d < 420 ? 3 : 4; }

static void ln_settle(int all)
{
    int i, k = 0;
    for (i = 0; i < s_nlw; i++) {
        LnWait *w = &s_lw[i];
        if (all || s_frame - w->t >= LN_FRAMES) {
            float r = (float)((w->opp - s_tot[1]) - (w->me - s_tot[0]));
            if (r > 200) r = 200;
            if (r < -200) r = -200;
            w->a->n += 1; w->a->s += r; w->b->n += 1; w->b->s += r;
        } else s_lw[k++] = *w;
    }
    if (k < s_nlw) s_ln_added = 1;
    s_nlw = k;
}
static void ln_note(LnCell *a, LnCell *b)
{
    LnWait *w;
    if (s_nlw >= 64 || !ln_counts()) return;
    w = &s_lw[s_nlw++];
    w->a = a; w->b = b; w->t = s_frame; w->me = s_tot[0]; w->opp = s_tot[1];
}
static void ln_move(int dist, int i)
{
    int d = ln_dist(dist), c = s_ln_char & 63;
    if (i < LN_MOVES) ln_note(&s_ln.m[c][s_ln_ctx][d][i], &s_lnew.m[c][s_ln_ctx][d][i]);
}
static void ln_act(int dist, int a) { int d = ln_dist(dist), c = s_ln_char & 63; ln_note(&s_ln.act[c][d][a], &s_lnew.act[c][d][a]); }
static void ln_guard(int dist, int g) { int d = ln_dist(dist), c = s_ln_char & 63; ln_note(&s_ln.g[c][d][g], &s_lnew.g[c][d][g]); }

/* How much better than the usual result here a choice did, in health, held back while it was tried only a few times. */
static float ln_better(const LnCell *c, float n, float s, float hold)
{
    if (c->n < 1 || n < 1) return 0;
    return (c->s / c->n - s / n) * c->n / (c->n + hold);
}
static int ln_clamp(float v, int lim) { v *= (float)s_set[SET_LEARN].v / 100.0f; return v > (float)lim ? lim : v < (float)-lim ? -lim : (int)v; }

/* Points for each move of the character from here (pick() counts 40 points for 1 health). */
static void ln_points(int dist, int n, int *out)
{
    int c = s_ln_char & 63, d = ln_dist(dist), i, x, y;
    float tn = 0, ts = 0;
    memset(out, 0, sizeof *out * LN_MOVES);
    if (!s_ln_on || !s_set[SET_LEARN].v) return;
    if (n > LN_MOVES) n = LN_MOVES;
    for (i = 0; i < n; i++) { tn += s_ln.m[c][s_ln_ctx][d][i].n; ts += s_ln.m[c][s_ln_ctx][d][i].s; }
    for (i = 0; i < n; i++) {
        LnCell all = { 0, 0 };
        float v;
        for (x = 0; x < LC_N; x++) for (y = 0; y < LN_DIST; y++) { all.n += s_ln.m[c][x][y][i].n; all.s += s_ln.m[c][x][y][i].s; }
        v = ln_better(&s_ln.m[c][s_ln_ctx][d][i], tn, ts, 12);
        if (s_ln.m[c][s_ln_ctx][d][i].n < 12 && all.n > 0 && tn > 0) v += 0.4f * ln_better(&all, tn, ts, 30);   /* little known from here: the move elsewhere */
        out[i] = ln_clamp(40.0f * v, 500);
    }
}
/* Percent to add to the chance of an action from here, by how it went against the others. */
static int ln_adj(int dist, int a)
{
    int c = s_ln_char & 63, d = ln_dist(dist), i;
    float tn = 0, ts = 0;
    if (!s_ln_on) return 0;
    for (i = 0; i < LA_N; i++) { tn += s_ln.act[c][d][i].n; ts += s_ln.act[c][d][i].s; }
    return ln_clamp(6.0f * ln_better(&s_ln.act[c][d][a], tn, ts, 40), 20);
}
static int ln_guard_adj(int dist)
{
    const LnCell *g = s_ln.g[s_ln_char & 63][ln_dist(dist)];
    if (!s_ln_on || g[0].n < 1 || g[1].n < 1) return 0;
    return ln_clamp(6.0f * (g[1].s / g[1].n - g[0].s / g[0].n) * (g[0].n < g[1].n ? g[0].n : g[1].n) / ((g[0].n < g[1].n ? g[0].n : g[1].n) + 40), 25);
}

static void ln_key(char *out, size_t n, const char *name)      /* a move's name without blanks */
{
    size_t i;
    for (i = 0; name[i] && i + 1 < n; i++) out[i] = name[i] == ' ' ? '_' : name[i];
    out[i] = 0;
}
static LnCell *ln_find(LnTab *t, const char *key)
{
    unsigned c, x, d, i;
    char nm[48], k2[48];
    if (sscanf(key, "m:%x:%u:%u:%47s", &c, &x, &d, nm) == 4 && c < 64 && x < LC_N && d < LN_DIST) {
        int n = 0;
        const Mvc2Move *mv = mvc2_moves_of((int)c, &n);
        for (i = 0; mv && (int)i < n && i < LN_MOVES; i++) { ln_key(k2, sizeof k2, mv[i].name); if (!strcmp(k2, nm)) return &t->m[c][x][d][i]; }
        return NULL;
    }
    if (sscanf(key, "n:%x:%u:%47s", &c, &d, nm) == 3 && c < 64 && d < LN_DIST) {
        for (i = 0; i < LA_N; i++) if (!strcmp(nm, LA_NAME[i])) return &t->act[c][d][i];
        return NULL;
    }
    if (sscanf(key, "g:%x:%u:%u", &c, &d, &i) == 3 && c < 64 && d < LN_DIST && i < 2) return &t->g[c][d][i];
    if (sscanf(key, "a:%x:%u", &c, &i) == 2 && c < 64 && i < 3) return &t->as[c][i];
    return NULL;
}
static void ln_write(FILE *f, const LnTab *t)
{
    int c, x, d, i, n;
    char k[48];
    for (c = 0; c < 64; c++) {
        const Mvc2Move *mv = mvc2_moves_of(c, &n);
        for (x = 0; mv && x < LC_N; x++) for (d = 0; d < LN_DIST; d++) for (i = 0; i < n && i < LN_MOVES; i++)
            if (t->m[c][x][d][i].n > 0) { ln_key(k, sizeof k, mv[i].name); fprintf(f, "m:%02X:%d:%d:%s %.6g %.6g\n", c, x, d, k, t->m[c][x][d][i].n, t->m[c][x][d][i].s); }
        for (d = 0; d < LN_DIST; d++) for (i = 0; i < LA_N; i++)
            if (t->act[c][d][i].n > 0) fprintf(f, "n:%02X:%d:%s %.6g %.6g\n", c, d, LA_NAME[i], t->act[c][d][i].n, t->act[c][d][i].s);
        for (d = 0; d < LN_DIST; d++) for (i = 0; i < 2; i++)
            if (t->g[c][d][i].n > 0) fprintf(f, "g:%02X:%d:%d %.6g %.6g\n", c, d, i, t->g[c][d][i].n, t->g[c][d][i].s);
        for (i = 0; i < 3; i++) if (t->as[c][i].n > 0) fprintf(f, "a:%02X:%d %.6g %.6g\n", c, i, t->as[c][i].n, t->as[c][i].s);
    }
}
static void ln_load(void)
{
    const char *p = getenv("MVC2_BOT_BRAIN");
    char line[200], key[100];
    float n, s;
    int i, recs = 0;
    FILE *f;
    if (!p || !*p) return;
    s_ln_self = getenv("MVC2_BOT_SELF") && atoi(getenv("MVC2_BOT_SELF"));
    s_ln_on = 1;                                          /* no file yet: it starts learning from nothing */
    if ((f = fopen(p, "r")) == NULL) return;
    while (fgets(line, sizeof line, f)) {
        if (line[0] == '!') {
            char *eq = strchr(line, '=');
            if (!eq) continue;
            *eq = 0;
            for (i = 0; i < SET_N; i++) if (!strcmp(line + 1, s_set[i].name)) { int v = atoi(eq + 1); s_set[i].v = v < -60 ? -60 : v > 300 ? 300 : v; }
        } else if (sscanf(line, "%99s %f %f", key, &n, &s) == 3 && n > 0 && n < 1e7f && s > -3e9f && s < 3e9f) {
            LnCell *c = ln_find(&s_ln, key);
            if (c) { c->n = n; c->s = s; recs++; }
        }
    }
    fclose(f);
    fprintf(stderr, "[BOT] brain: %d records from %s\n", recs, p);
}
/* A fight is over: what it taught goes out. */
static void ln_flush(void)
{
    const char *p = getenv("MVC2_BOT_LEARNED"), *b = getenv("MVC2_BOT_BRAIN");
    FILE *f;
    if (!s_ln_on) return;
    ln_settle(1);
    if (!s_ln_added) return;
    s_ln_added = 0;
    if (s_ln_self && b && *b) {
        char tmp[MAX_PATH + 8];
        int i;
        snprintf(tmp, sizeof tmp, "%s.new", b);
        if ((f = fopen(tmp, "w")) != NULL) {
            for (i = 0; i < SET_N; i++) if (s_set[i].v != (i == SET_LEARN ? 100 : 0)) fprintf(f, "!%s=%d\n", s_set[i].name, s_set[i].v);
            ln_write(f, &s_ln);
            fclose(f);
            MoveFileExA(tmp, b, MOVEFILE_REPLACE_EXISTING);
        }
    } else if (p && *p && (f = fopen(p, "a")) != NULL) { ln_write(f, &s_lnew); fclose(f); }
    memset(&s_lnew, 0, sizeof s_lnew);
}
