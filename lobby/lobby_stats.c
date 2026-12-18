/*
 * lobby_stats.c -- match history files, player stats and rankings (docs/LOBBY.md, "Stats and rankings"). Included by
 * mvc2_lobby.c after lobby_web.c.
 *
 * Each history is a file history/<name>.jsonl, one accepted match a line; histories.txt lists them (name, archived,
 * created). New matches go into the history named by the history setting. Players are their install IDs; merges.txt maps
 * an old install ID to the one it was merged into (a reinstall), for every history.
 *
 * A match line: {"match","time","length_s","winner" (1 or 2),"result","void" (1 if voided),"p1":{"id","name","report"},
 * "p2":{...}}. The reports are the players' games' key=value lines: winner, and the fight stats, as far as the game
 * reports them: chars (three hex IDs, "13,14,15"), dmg (damage dealt), left (characters left standing), perfect (1),
 * tags, supers, assists, combo (longest), throws.
 *
 * Stats are worked out from the file when asked (a room's history is small): wins, losses, streaks, characters and
 * teams with their win rates, the fight stats' totals, head-to-head records, and an Elo rating (start 1500, K 32;
 * provisional for the first 10 matches).
 */

#define ELO_START   1500.0
#define ELO_K       32.0
#define PROVISIONAL 10
#define MAX_HIST    64

typedef struct { char name[64]; int archived; long long created; } HistInfo;
static HistInfo g_hist[MAX_HIST];
static int g_nhist;

typedef struct { char from[40], to[40]; } Merge;
static Merge g_merge[256];
static int g_nmerge;

/* ---------------------------------------------------------------------------------------------------------------- */
/* a small JSON reader, for the history files' lines */

typedef struct JV {
    int t;                    /* 0 null, 1 number, 2 string, 3 object, 4 array, 5 true, 6 false */
    double num;
    char *str;
    int n;
    char **keys;
    struct JV *items;
} JV;

static void jv_free(JV *v)
{
    int i;
    free(v->str);
    for (i = 0; i < v->n; i++) { if (v->keys) free(v->keys[i]); jv_free(&v->items[i]); }
    free(v->keys);
    free(v->items);
    memset(v, 0, sizeof *v);
}

static void jskip(const char **p) { while (**p == ' ' || **p == '\t' || **p == '\r' || **p == '\n') (*p)++; }

static char *jstring(const char **p)
{
    Buf b = { 0 };
    const char *s = *p + 1;
    char z = 0;
    while (*s && *s != '"') {
        if (*s == '\\' && s[1]) {
            s++;
            if (*s == 'n') buf_add(&b, "\n", 1);
            else if (*s == 't') buf_add(&b, "\t", 1);
            else if (*s == 'u' && isxdigit((unsigned char)s[1])) {
                char h[5];
                unsigned cp;
                memcpy(h, s + 1, 4); h[4] = 0;
                cp = (unsigned)strtoul(h, NULL, 16);
                if (cp < 0x80) { char c = (char)cp; buf_add(&b, &c, 1); }
                else if (cp < 0x800) { char u[2] = { (char)(0xC0 | cp >> 6), (char)(0x80 | (cp & 63)) }; buf_add(&b, u, 2); }
                else { char u[3] = { (char)(0xE0 | cp >> 12), (char)(0x80 | ((cp >> 6) & 63)), (char)(0x80 | (cp & 63)) }; buf_add(&b, u, 3); }
                s += 4;
            } else buf_add(&b, s, 1);
            s++;
        } else buf_add(&b, s++, 1);
    }
    buf_add(&b, &z, 1);
    *p = *s ? s + 1 : s;
    return (char *)b.p;
}

static int jvalue(const char **p, JV *v, int depth)
{
    memset(v, 0, sizeof *v);
    jskip(p);
    if (depth > 16) return 0;
    if (**p == '"') { v->t = 2; v->str = jstring(p); return 1; }
    if (**p == '{' || **p == '[') {
        int obj = **p == '{';
        v->t = obj ? 3 : 4;
        (*p)++;
        for (;;) {
            jskip(p);
            if (**p == (obj ? '}' : ']')) { (*p)++; return 1; }
            v->items = (JV *)realloc(v->items, (size_t)(v->n + 1) * sizeof(JV));
            if (obj) v->keys = (char **)realloc(v->keys, (size_t)(v->n + 1) * sizeof(char *));
            if (!v->items || (obj && !v->keys)) return 0;
            if (obj) {
                if (**p != '"') return 0;
                v->keys[v->n] = jstring(p);
                jskip(p);
                if (**p != ':') { free(v->keys[v->n]); return 0; }
                (*p)++;
            }
            if (!jvalue(p, &v->items[v->n], depth + 1)) { if (obj) free(v->keys[v->n]); return 0; }
            v->n++;
            jskip(p);
            if (**p == ',') (*p)++;
        }
    }
    if (!strncmp(*p, "true", 4)) { v->t = 5; *p += 4; return 1; }
    if (!strncmp(*p, "false", 5)) { v->t = 6; *p += 5; return 1; }
    if (!strncmp(*p, "null", 4)) { *p += 4; return 1; }
    {
        char *e;
        v->num = strtod(*p, &e);
        if (e == *p) return 0;
        v->t = 1;
        *p = e;
        return 1;
    }
}

static const JV *jget(const JV *o, const char *k)
{
    int i;
    if (!o || o->t != 3) return NULL;
    for (i = 0; i < o->n; i++) if (!strcmp(o->keys[i], k)) return &o->items[i];
    return NULL;
}
static double jnum(const JV *o, const char *k) { const JV *v = jget(o, k); return v && v->t == 1 ? v->num : 0; }
static const char *jstr(const JV *o, const char *k) { const JV *v = jget(o, k); return v && v->t == 2 ? v->str : ""; }

/* ---------------------------------------------------------------------------------------------------------------- */
/* match records */

typedef struct {
    uint32_t id;
    long long time;
    int length, winner, voided;     /* winner 1 or 2 */
    char result[32];
    char pid[2][40], pname[2][NAME_LEN + 1];
    char *rep[2];
} MRec;

static void mrec_free(MRec *m) { free(m->rep[0]); free(m->rep[1]); m->rep[0] = m->rep[1] = NULL; }

static int mrec_parse(const char *line, MRec *m)
{
    JV v;
    const char *p = line;
    int k;
    memset(m, 0, sizeof *m);
    if (!jvalue(&p, &v, 0) || v.t != 3) { jv_free(&v); return 0; }
    m->id = (uint32_t)jnum(&v, "match");
    m->time = (long long)jnum(&v, "time");
    m->length = (int)jnum(&v, "length_s");
    m->winner = (int)jnum(&v, "winner");
    m->voided = (int)jnum(&v, "void");
    snprintf(m->result, sizeof m->result, "%s", jstr(&v, "result"));
    for (k = 0; k < 2; k++) {
        const JV *pl = jget(&v, k ? "p2" : "p1");
        const char *r = jstr(pl, "report");
        snprintf(m->pid[k], sizeof m->pid[k], "%s", jstr(pl, "id"));
        snprintf(m->pname[k], sizeof m->pname[k], "%s", jstr(pl, "name"));
        m->rep[k] = (char *)malloc(strlen(r) + 1);
        if (m->rep[k]) strcpy(m->rep[k], r);
    }
    jv_free(&v);
    return m->winner == 1 || m->winner == 2;
}

static void mrec_write(Buf *b, const MRec *m)
{
    char t[160];
    int k;
    snprintf(t, sizeof t, "{\"match\":%u,\"time\":%lld,\"length_s\":%d,\"winner\":%d,\"void\":%d,\"result\":", m->id, m->time, m->length, m->winner, m->voided);
    buf_add(b, t, strlen(t));
    json_str(b, m->result);
    for (k = 0; k < 2; k++) {
        snprintf(t, sizeof t, ",\"p%d\":{\"id\":", k + 1);
        buf_add(b, t, strlen(t));
        json_str(b, m->pid[k]);
        buf_add(b, ",\"name\":", 8);
        json_str(b, m->pname[k]);
        buf_add(b, ",\"report\":", 10);
        json_str(b, m->rep[k] ? m->rep[k] : "");
        buf_add(b, "}", 1);
    }
    buf_add(b, "}\n", 2);
}

static int hist_name_ok(const char *n)
{
    size_t i, l = strlen(n);
    if (!l || l > 48) return 0;
    for (i = 0; i < l; i++) if (!isalnum((unsigned char)n[i]) && n[i] != '-' && n[i] != '_') return 0;
    return 1;
}

static void hist_path(const char *name, char *out, size_t n) { snprintf(out, n, "%s/history/%s.jsonl", g_data, name); }

static HistInfo *hist_find(const char *name)
{
    int i;
    for (i = 0; i < g_nhist; i++) if (!strcmp(g_hist[i].name, name)) return &g_hist[i];
    return NULL;
}

static void hist_index_save(void)
{
    char p[600];
    FILE *f;
    int i;
    path_of(p, sizeof p, "histories.txt");
    if (!(f = fopen(p, "w"))) return;
    fprintf(f, "# history files: name, archived (read-only), created (unix time)\n");
    for (i = 0; i < g_nhist; i++) fprintf(f, "%s\t%d\t%lld\n", g_hist[i].name, g_hist[i].archived, g_hist[i].created);
    fclose(f);
}

static HistInfo *hist_register(const char *name, int archived)
{
    HistInfo *h = hist_find(name);
    if (h) return h;
    if (g_nhist >= MAX_HIST) return NULL;
    h = &g_hist[g_nhist++];
    snprintf(h->name, sizeof h->name, "%s", name);
    h->archived = archived;
    h->created = (long long)time(NULL);
    hist_index_save();
    return h;
}

static void merges_save(void)
{
    char p[600];
    FILE *f;
    int i;
    path_of(p, sizeof p, "merges.txt");
    if (!(f = fopen(p, "w"))) return;
    fprintf(f, "# player records merged: this install ID's matches count for that one\n");
    for (i = 0; i < g_nmerge; i++) fprintf(f, "%s\t%s\n", g_merge[i].from, g_merge[i].to);
    fclose(f);
}

static const char *resolve_id(const char *id)
{
    int i, hops;
    for (hops = 0; hops < 8; hops++) {
        for (i = 0; i < g_nmerge; i++) if (!strcmp(g_merge[i].from, id)) break;
        if (i == g_nmerge) return id;
        id = g_merge[i].to;
    }
    return id;
}

static void stats_init(void)
{
    char p[600], line[256], *fld[4];
    FILE *f;
    path_of(p, sizeof p, "history");
    make_dir(p);
    path_of(p, sizeof p, "histories.txt");
    g_nhist = 0;
    if ((f = fopen(p, "r")) != NULL) {
        while (fgets(line, sizeof line, f) && g_nhist < MAX_HIST) {
            if (line[0] == '#' || split_tabs(line, fld, 3) < 3 || !hist_name_ok(fld[0])) continue;
            snprintf(g_hist[g_nhist].name, sizeof g_hist[0].name, "%s", fld[0]);
            g_hist[g_nhist].archived = atoi(fld[1]) != 0;
            g_hist[g_nhist].created = atoll(fld[2]);
            g_nhist++;
        }
        fclose(f);
    }
    hist_register(S.history, 0);
    path_of(p, sizeof p, "merges.txt");
    g_nmerge = 0;
    if ((f = fopen(p, "r")) != NULL) {
        while (fgets(line, sizeof line, f) && g_nmerge < 256) {
            if (line[0] == '#' || split_tabs(line, fld, 2) < 2) continue;
            snprintf(g_merge[g_nmerge].from, sizeof g_merge[0].from, "%s", fld[0]);
            snprintf(g_merge[g_nmerge].to, sizeof g_merge[0].to, "%s", fld[1]);
            g_nmerge++;
        }
        fclose(f);
    }
}

/* All the matches of a history, in order; returns how many (*out to free with hist_free). */
static int hist_load(const char *name, MRec **out)
{
    char p[700];
    FILE *f;
    Buf line = { 0 };
    int n = 0, cap = 0, ch;
    MRec *v = NULL;
    *out = NULL;
    hist_path(name, p, sizeof p);
    if (!(f = fopen(p, "rb"))) return 0;
    for (;;) {
        ch = fgetc(f);
        if (ch == EOF || ch == '\n') {
            if (line.n) {
                MRec m;
                char z = 0;
                buf_add(&line, &z, 1);
                if (mrec_parse((const char *)line.p, &m)) {
                    if (n == cap) { cap = cap ? cap * 2 : 64; v = (MRec *)realloc(v, (size_t)cap * sizeof(MRec)); if (!v) break; }
                    v[n++] = m;
                } else mrec_free(&m);
                line.n = 0;
            }
            if (ch == EOF) break;
        } else { char c = (char)ch; buf_add(&line, &c, 1); }
    }
    fclose(f);
    buf_free(&line);
    *out = v;
    return n;
}

static void hist_free(MRec *v, int n)
{
    int i;
    for (i = 0; i < n; i++) mrec_free(&v[i]);
    free(v);
}

static int hist_save_all(const char *name, const MRec *v, int n)
{
    char p[700], tmp[720];
    Buf b = { 0 };
    FILE *f;
    int i, ok;
    hist_path(name, p, sizeof p);
    snprintf(tmp, sizeof tmp, "%s.new", p);
    for (i = 0; i < n; i++) mrec_write(&b, &v[i]);
    if (!(f = fopen(tmp, "wb"))) { buf_free(&b); return 0; }
    ok = fwrite(b.p ? (const void *)b.p : (const void *)"", 1, b.n, f) == b.n;
    fclose(f);
    buf_free(&b);
    if (!ok) return 0;
    remove(p);
    return rename(tmp, p) == 0;
}

/* A match the server accepted (from match_end): into the current history. */
static long long rep_num(const char *rep, const char *key);
static void stats_record_match(int winner_side, const char *result)
{
    char p[700];
    MRec m;
    Buf b = { 0 };
    FILE *f;
    int k;
    memset(&m, 0, sizeof m);
    m.id = g_m.id;
    m.time = (long long)time(NULL);
    m.length = (int)((now_ms() - g_m.t_start) / 1000u);
    m.winner = winner_side + 1;
    snprintf(m.result, sizeof m.result, "%s", result);
    for (k = 0; k < 2; k++) {
        snprintf(m.pid[k], sizeof m.pid[k], "%s", g_m.install[k]);
        snprintf(m.pname[k], sizeof m.pname[k], "%s", g_m.name[k]);
        m.rep[k] = g_m.report[k];
    }
    {   /* the fight's own length, when the players' games agree on it (frames from Versus to the result, 60 a second) */
        long long f1 = rep_num(m.rep[0], "fight"), f2 = rep_num(m.rep[1], "fight");
        if (f1 > 0 && (f1 == f2 || !m.rep[1] || !m.rep[0])) m.length = (int)((f1 + 30) / 60);
        else if (f2 > 0 && !m.rep[0]) m.length = (int)((f2 + 30) / 60);
    }
    mrec_write(&b, &m);
    hist_register(S.history, 0);
    hist_path(S.history, p, sizeof p);
    if ((f = fopen(p, "ab")) != NULL) { fwrite(b.p, 1, b.n, f); fclose(f); }
    else logf_("can't write %s: %s", p, strerror(errno));
    buf_free(&b);
}

/* ---------------------------------------------------------------------------------------------------------------- */
/* stats */

#define MAXP 512
typedef struct { int ch, n, w; } CharStat;
typedef struct { char team[16]; int n, w; } TeamStat;
typedef struct { int other, w, l; } H2H;
typedef struct {
    char id[40], name[NAME_LEN + 1];
    double rating;
    int matches, wins, losses, streak, best;
    long long dmg, dmg_taken, perfects, tags, supers, assists, throws, combo, left;
    CharStat chars[64];
    int nchars;
    TeamStat teams[32];
    int nteams;
    H2H h2h[64];
    int nh2h;
} PStat;

static int pstat_of(PStat *ps, int *np, const char *id, const char *name)
{
    int i;
    for (i = 0; i < *np; i++) if (!strcmp(ps[i].id, id)) { snprintf(ps[i].name, sizeof ps[i].name, "%s", name); return i; }
    if (*np >= MAXP) return -1;
    memset(&ps[*np], 0, sizeof ps[0]);
    snprintf(ps[*np].id, sizeof ps[0].id, "%s", id);
    snprintf(ps[*np].name, sizeof ps[0].name, "%s", name);
    ps[*np].rating = ELO_START;
    return (*np)++;
}

static long long rep_num(const char *rep, const char *key)
{
    char v[32];
    return rep && kv_get(rep, key, v, sizeof v) ? atoll(v) : 0;
}

static void add_char(PStat *p, int ch, int won)
{
    int i;
    for (i = 0; i < p->nchars; i++) if (p->chars[i].ch == ch) break;
    if (i == p->nchars) { if (p->nchars >= 64) return; p->chars[i].ch = ch; p->chars[i].n = p->chars[i].w = 0; p->nchars++; }
    p->chars[i].n++;
    p->chars[i].w += won;
}

static void add_team(PStat *p, const char *team, int won)
{
    int i;
    for (i = 0; i < p->nteams; i++) if (!strcmp(p->teams[i].team, team)) break;
    if (i == p->nteams) { if (p->nteams >= 32) return; snprintf(p->teams[i].team, sizeof p->teams[i].team, "%s", team); p->teams[i].n = p->teams[i].w = 0; p->nteams++; }
    p->teams[i].n++;
    p->teams[i].w += won;
}

static void add_h2h(PStat *p, int other, int won)
{
    int i;
    for (i = 0; i < p->nh2h; i++) if (p->h2h[i].other == other) break;
    if (i == p->nh2h) { if (p->nh2h >= 64) return; p->h2h[i].other = other; p->h2h[i].w = p->h2h[i].l = 0; p->nh2h++; }
    if (won) p->h2h[i].w++; else p->h2h[i].l++;
}

/* Works out every player's stats from a history's matches (in order); returns how many players. */
static int stats_compute(const MRec *v, int n, PStat *ps)
{
    int np = 0, i, k;
    for (i = 0; i < n; i++) {
        const MRec *m = &v[i];
        int ix[2];
        double ea;
        if (m->voided) continue;
        for (k = 0; k < 2; k++) ix[k] = pstat_of(ps, &np, resolve_id(m->pid[k]), m->pname[k]);
        if (ix[0] < 0 || ix[1] < 0 || ix[0] == ix[1]) continue;
        ea = 1.0 / (1.0 + pow(10.0, (ps[ix[1]].rating - ps[ix[0]].rating) / 400.0));
        for (k = 0; k < 2; k++) {
            PStat *p = &ps[ix[k]];
            int won = m->winner == k + 1;
            char chars[64];
            const char *rep = m->rep[k];
            double expect = k ? 1.0 - ea : ea;
            p->matches++;
            if (won) { p->wins++; p->streak++; if (p->streak > p->best) p->best = p->streak; }
            else { p->losses++; p->streak = 0; }
            p->rating += ELO_K * ((won ? 1.0 : 0.0) - expect);
            p->dmg += rep_num(rep, "dmg");
            p->dmg_taken += rep_num(m->rep[!k], "dmg");
            p->perfects += won && rep_num(rep, "perfect");
            p->tags += rep_num(rep, "tags");
            p->supers += rep_num(rep, "supers");
            p->assists += rep_num(rep, "assists");
            p->throws += rep_num(rep, "throws");
            p->left += rep_num(rep, "left");
            if (rep_num(rep, "combo") > p->combo) p->combo = rep_num(rep, "combo");
            if (rep && kv_get(rep, "chars", chars, sizeof chars) && chars[0]) {
                char *t = chars, *e;
                add_team(p, chars, won);
                while (*t) { add_char(p, (int)strtol(t, &e, 16), won); if (e == t) break; t = *e == ',' ? e + 1 : e; }
            }
            add_h2h(p, ix[!k], won);
        }
    }
    return np;
}

static int by_rating(const void *a, const void *b)
{
    const PStat *x = (const PStat *)a, *y = (const PStat *)b;
    int px = x->matches < PROVISIONAL, py = y->matches < PROVISIONAL;
    if (px != py) return px - py;                    /* provisional players after the ranked ones */
    return x->rating < y->rating ? 1 : x->rating > y->rating ? -1 : 0;
}

/* ---------------------------------------------------------------------------------------------------------------- */
/* The board ('B'): what a room's games show while the next game loads -- the standings, the latest results and the
 * match about to start, with each player's record. Worked out again from the history in use after each match (or a
 * change in the web UI), and sent to a player when they join and to everyone when a match starts or ends. One line a
 * row, fields split by tabs (names never hold one: clean_text drops control characters):
 *   room=, now= (the server's clock, for "5 min ago"), matches=, players=
 *   L=rank  name  rating  wins  losses  streak  best  provisional  chars       (the top 30)
 *   R=time  name1  name2  winner  result  seconds  chars1  chars2              (the last 12, newest first)
 *   M=id  state ; P=side  name  rating  wins  losses  streak  rank  provisional  chars ; H=p1's wins  p2's wins
 *   Q=..., q=...: the stat panels (board_panels)
 * chars: the character IDs in hex, comma-separated (a player's: their three most played). */
#define BOARD_TOP    30
#define BOARD_RECENT 12
typedef struct { long long time; int length, winner; char result[32], name[2][NAME_LEN + 1], chars[2][16]; } BRec;
static PStat *g_bps;
static int g_bnp, g_bn, g_border[MAXP], g_nbrec;
static BRec g_brec[BOARD_RECENT];
static int g_pick[64], g_pick_w[64];      /* by character ID: how often picked, and won with */

static int by_rating_ix(const void *a, const void *b) { return by_rating(&g_bps[*(const int *)a], &g_bps[*(const int *)b]); }

static void board_panels(const MRec *v, int n, const PStat *ps, int np);

static void board_refresh(void)
{
    MRec *v = NULL;
    int n, i, k;
    g_board_dirty = 0;
    if (!g_bps && !(g_bps = (PStat *)calloc(MAXP, sizeof(PStat)))) return;
    n = hist_load(S.history, &v);
    g_bnp = stats_compute(v, n, g_bps);
    for (i = 0; i < g_bnp; i++) g_border[i] = i;
    qsort(g_border, (size_t)g_bnp, sizeof(int), by_rating_ix);
    g_bn = g_nbrec = 0;
    memset(g_pick, 0, sizeof g_pick); memset(g_pick_w, 0, sizeof g_pick_w);
    for (i = 0; i < n; i++) {
        if (v[i].voided) continue;
        g_bn++;
        for (k = 0; k < 2; k++) {
            char ch[32], *t, *e;
            if (!v[i].rep[k] || !kv_get(v[i].rep[k], "chars", ch, sizeof ch)) continue;
            for (t = ch; *t; t = *e ? e + 1 : e) {
                long id = strtol(t, &e, 16);
                if (e == t) break;
                if (id >= 0 && id < 64) { g_pick[id]++; g_pick_w[id] += v[i].winner == k + 1; }
            }
        }
    }
    for (i = n - 1; i >= 0 && g_nbrec < BOARD_RECENT; i--) {
        BRec *r = &g_brec[g_nbrec];
        if (v[i].voided) continue;
        memset(r, 0, sizeof *r);
        r->time = v[i].time;
        r->length = v[i].length;
        r->winner = v[i].winner;
        snprintf(r->result, sizeof r->result, "%s", v[i].result);
        for (k = 0; k < 2; k++) {
            snprintf(r->name[k], sizeof r->name[k], "%s", v[i].pname[k]);
            if (v[i].rep[k]) kv_get(v[i].rep[k], "chars", r->chars[k], sizeof r->chars[k]);
        }
        g_nbrec++;
    }
    board_panels(v, n, g_bps, g_bnp);
    hist_free(v, n);
}

/* The stat panels ('Q' and 'q' lines of the board): the room's games show one at a time, a random one every few
 * seconds, while the next game loads. Each comes ready to draw:
 *   Q=art  title          q=character  line1  line2  line3        (up to 5 portraits; line1 empty: the name)
 *   Q=teams  title        q=chars  line1  line2                     (up to 3 lineups)
 *   Q=main  title  sub    q=character  line1  line2                 (one player's three most played)
 *   Q=table  title  h1  h2  h3  h4    q=c1  c2  c3  c4             (up to 8 rows; "tablef": the featured one,
 *                                                                     shown every other time)
 * A panel with no rows is left out. */
static Buf g_bpanels;

static void bp(Buf *b, const char *fmt, ...)
{
    char t[600];
    va_list ap;
    int n;
    va_start(ap, fmt);
    n = vsnprintf(t, sizeof t, fmt, ap);
    va_end(ap);
    if (n > 0) buf_add(b, t, (size_t)(n < (int)sizeof t ? n : (int)sizeof t - 1));
}

static int pct(int w, int n) { return n ? (100 * w + n / 2) / n : 0; }
static void mmss(int s, char *o, size_t n) { snprintf(o, n, "%d:%02d", s / 60, s % 60); }

/* The n best of cnt items by key (higher first; ties by index), skipping keys <= 0: their indexes in out. */
static int top_by(const double *key, int cnt, int n, int *out)
{
    int k, i, got = 0;
    char *used = (char *)calloc((size_t)(cnt ? cnt : 1), 1);
    if (!used) return 0;
    for (k = 0; k < n; k++) {
        int best = -1;
        for (i = 0; i < cnt; i++) if (!used[i] && key[i] > 0 && (best < 0 || key[i] > key[best])) best = i;
        if (best < 0) break;
        used[best] = 1;
        out[got++] = best;
    }
    free(used);
    return got;
}

static int ids_of(const char *rep, int *ids)
{
    char ch[32], *t, *e;
    int n = 0;
    if (!rep || !kv_get(rep, "chars", ch, sizeof ch)) return 0;
    for (t = ch; *t && n < 3; t = *e ? e + 1 : e) {
        long id = strtol(t, &e, 16);
        if (e == t) break;
        ids[n++] = (int)id;
    }
    return n;
}

static void board_panels(const MRec *v, int n, const PStat *ps, int np)
{
    Buf *b = &g_bpanels;
    long long now = (long long)time(NULL), today;
    int pick7[64] = {0}, anc[64] = {0}, anc_w[64] = {0}, i, k, j, out[8], cnt;
    double key[MAXP > 256 ? MAXP : 256];
    int *comeback = (int *)calloc((size_t)(np ? np : 1), sizeof(int)), *today_n = (int *)calloc((size_t)(np ? np : 1), sizeof(int));
    int hours[24] = {0};
    struct { char t[16]; int n, w; } *team = calloc(256, sizeof *team);
    int nteam = 0;
    char t1[64], t2[64];
    {
        time_t tt = (time_t)now;
        struct tm lt = *localtime(&tt);
        lt.tm_hour = lt.tm_min = lt.tm_sec = 0;
        today = (long long)mktime(&lt);
    }
    b->n = 0;
    if (!comeback || !today_n || !team) goto done;
    for (i = 0; i < n; i++) {
        const MRec *m = &v[i];
        if (m->voided) continue;
        {
            time_t tt = (time_t)m->time;
            struct tm *lt = localtime(&tt);
            if (lt) hours[lt->tm_hour]++;
        }
        for (k = 0; k < 2; k++) {
            int ids[3], c = ids_of(m->rep[k], ids), won = m->winner == k + 1, x;
            char ts[16];
            if (m->time >= now - 7 * 86400) for (x = 0; x < c; x++) if (ids[x] >= 0 && ids[x] < 64) pick7[ids[x]]++;
            if (c == 3 && ids[2] >= 0 && ids[2] < 64) { anc[ids[2]]++; anc_w[ids[2]] += won; }
            if (c == 3) {
                snprintf(ts, sizeof ts, "%02x,%02x,%02x", ids[0] & 255, ids[1] & 255, ids[2] & 255);
                for (x = 0; x < nteam; x++) if (!strcmp(team[x].t, ts)) break;
                if (x == nteam && nteam < 256) { snprintf(team[x].t, sizeof team[x].t, "%s", ts); team[x].n = team[x].w = 0; nteam++; }
                if (x < nteam) { team[x].n++; team[x].w += won; }
            }
            for (x = 0; x < np; x++) if (!strcmp(ps[x].id, resolve_id(m->pid[k]))) break;
            if (x < np) {
                if (won && rep_num(m->rep[k], "left") == 1) comeback[x]++;
                if (m->time >= today) today_n[x]++;
            }
        }
    }

    /* the room's wins and losses: the featured panel (every other one shown) */
    for (i = 0; i < np; i++) key[i] = ps[i].matches ? ps[i].wins * 10000.0 + (10000 - ps[i].losses) : 0;
    if ((cnt = top_by(key, np, 8, out)) > 0) {
        bp(b, "Q=tablef\tWINS / LOSSES\tPLAYER\tWINS\tLOSSES\tWIN %%\n");
        for (i = 0; i < cnt; i++) bp(b, "q=%s\t%d\t%d\t%d%%\n", ps[out[i]].name, ps[out[i]].wins, ps[out[i]].losses, pct(ps[out[i]].wins, ps[out[i]].matches));
    }
    /* best win rate: picked 10 times or more */
    for (i = 0; i < 64; i++) key[i] = g_pick[i] >= 10 ? pct(g_pick_w[i], g_pick[i]) * 1000.0 + g_pick[i] : 0;
    if ((cnt = top_by(key, 64, 5, out)) > 0) {
        bp(b, "Q=art\tBEST WIN RATE\n");
        for (i = 0; i < cnt; i++) bp(b, "q=%02x\t\t%d%% wins\t%d picks\n", out[i], pct(g_pick_w[out[i]], g_pick[out[i]]), g_pick[out[i]]);
    }
    /* rising: the most picked this week, against their place in all */
    for (i = 0; i < 64; i++) key[i] = pick7[i];
    if ((cnt = top_by(key, 64, 5, out)) > 0) {
        int allrank[64], ord[64], m2;
        double k2[64];
        for (i = 0; i < 64; i++) { k2[i] = g_pick[i]; allrank[i] = 0; }
        m2 = top_by(k2, 64, 64, ord);
        for (i = 0; i < m2; i++) allrank[ord[i]] = i + 1;
        bp(b, "Q=art\tHOT THIS WEEK\n");
        for (i = 0; i < cnt; i++) {
            int now_r = i + 1, was = allrank[out[i]];
            bp(b, "q=%02x\t\t%d picks\t%s\n", out[i], pick7[out[i]],
               !was ? "new" : was > now_r ? "rising" : was < now_r ? "cooling" : "steady");
        }
    }
    /* underdogs: seldom picked, winning more than half */
    {
        int tot = 0, used = 0;
        for (i = 0; i < 64; i++) if (g_pick[i]) { tot += g_pick[i]; used++; }
        for (i = 0; i < 64; i++)   /* picked less than the average character, winning more than half */
            key[i] = g_pick[i] >= 3 && used && g_pick[i] * used < tot && pct(g_pick_w[i], g_pick[i]) > 50 ? 100000.0 - g_pick[i] : 0;
    }
    if ((cnt = top_by(key, 64, 5, out)) > 0) {
        bp(b, "Q=art\tUNDERDOGS\n");
        for (i = 0; i < cnt; i++) bp(b, "q=%02x\t\t%d picks\t%d%% wins\n", out[i], g_pick[out[i]], pct(g_pick_w[out[i]], g_pick[out[i]]));
    }
    /* anchors: the third character, by wins there */
    for (i = 0; i < 64; i++) key[i] = anc[i] >= 3 ? anc_w[i] * 1000.0 + pct(anc_w[i], anc[i]) : 0;
    if ((cnt = top_by(key, 64, 5, out)) > 0) {
        bp(b, "Q=art\tBEST ANCHORS\n");
        for (i = 0; i < cnt; i++) bp(b, "q=%02x\t\t%d wins\t%d%% of %d\n", out[i], anc_w[out[i]], pct(anc_w[out[i]], anc[out[i]]), anc[out[i]]);
    }
    /* the most played teams */
    for (i = 0; i < nteam; i++) key[i] = team[i].n * 1000.0 + team[i].w;
    if ((cnt = top_by(key, nteam, 3, out)) > 0) {
        bp(b, "Q=teams\tTOP TEAMS\n");
        for (i = 0; i < cnt; i++) bp(b, "q=%s\t%d games\t%d%% wins\n", team[out[i]].t, team[out[i]].n, pct(team[out[i]].w, team[out[i]].n));
    }
    /* hot streaks */
    for (i = 0; i < np; i++) key[i] = ps[i].streak >= 2 ? ps[i].streak * 1000.0 + ps[i].best : 0;
    if ((cnt = top_by(key, np, 8, out)) > 0) {
        bp(b, "Q=table\tHOT STREAKS\tPLAYER\tNOW\tBEST\tRECORD\n");
        for (i = 0; i < cnt; i++) bp(b, "q=%s\t%d\t%d\t%d-%d\n", ps[out[i]].name, ps[out[i]].streak, ps[out[i]].best, ps[out[i]].wins, ps[out[i]].losses);
    } else {
        for (i = 0; i < np; i++) key[i] = ps[i].best >= 2 ? ps[i].best : 0;
        if ((cnt = top_by(key, np, 8, out)) > 0) {
            bp(b, "Q=table\tLONGEST WIN STREAKS\tPLAYER\tBEST\tWINS\tMATCHES\n");
            for (i = 0; i < cnt; i++) bp(b, "q=%s\t%d\t%d\t%d\n", ps[out[i]].name, ps[out[i]].best, ps[out[i]].wins, ps[out[i]].matches);
        }
    }
    /* rivalries: the pairs with the most matches */
    {
        int pa[64], pb[64], np2 = 0;
        double pk[64] = { 0 };
        for (i = 0; i < np; i++)
            for (j = 0; j < ps[i].nh2h; j++) {
                int o = ps[i].h2h[j].other, tot = ps[i].h2h[j].w + ps[i].h2h[j].l, x, worst = 0;
                if (o <= i || tot < 2) continue;
                if (np2 < 64) { pa[np2] = i; pb[np2] = j; pk[np2] = tot; np2++; continue; }
                for (x = 1; x < 64; x++) if (pk[x] < pk[worst]) worst = x;
                if (tot > pk[worst]) { pa[worst] = i; pb[worst] = j; pk[worst] = tot; }
            }
        if ((cnt = top_by(pk, np2, 6, out)) > 0) {
            bp(b, "Q=table\tRIVALRIES\tPLAYERS\tMATCHES\tSCORE\tLAST WIN\n");
            for (i = 0; i < cnt; i++) {
                const PStat *a = &ps[pa[out[i]]];
                const H2H *h = &a->h2h[pb[out[i]]];
                const PStat *o = &ps[h->other];
                const char *last = "";
                for (k = n - 1; k >= 0; k--) {
                    const char *i0 = resolve_id(v[k].pid[0]), *i1 = resolve_id(v[k].pid[1]);
                    if (v[k].voided || !((!strcmp(i0, a->id) && !strcmp(i1, o->id)) || (!strcmp(i0, o->id) && !strcmp(i1, a->id)))) continue;
                    last = v[k].pname[v[k].winner == 2 ? 1 : 0];
                    break;
                }
                bp(b, "q=%s vs %s\t%d\t%d-%d\t%s\n", a->name, o->name, h->w + h->l, h->w, h->l, last);
            }
        }
    }
    /* damage */
    for (i = 0; i < np; i++) key[i] = ps[i].matches >= 3 && ps[i].dmg > 0 ? (double)ps[i].dmg / ps[i].matches : 0;
    if ((cnt = top_by(key, np, 8, out)) > 0) {
        long long bestd = 0;
        const char *bestn = "";
        for (i = 0; i < n; i++) for (k = 0; k < 2; k++) if (!v[i].voided && rep_num(v[i].rep[k], "dmg") > bestd) { bestd = rep_num(v[i].rep[k], "dmg"); bestn = v[i].pname[k]; }
        bp(b, "Q=table\tDAMAGE DEALERS\tPLAYER\tAVERAGE\tTOTAL\tMATCHES\n");
        for (i = 0; i < cnt; i++) bp(b, "q=%s\t%d\t%lld\t%d\n", ps[out[i]].name, (int)(key[out[i]] + 0.5), ps[out[i]].dmg, ps[out[i]].matches);
        if (bestd) bp(b, "q=Most in one match: %s\t\t%lld\t\n", bestn, bestd);
    }
    /* perfects and comebacks */
    for (i = 0; i < np; i++) key[i] = (ps[i].perfects + comeback[i]) * 1000.0 + ps[i].wins;
    for (i = 0; i < np; i++) if (!ps[i].perfects && !comeback[i]) key[i] = 0;
    if ((cnt = top_by(key, np, 8, out)) > 0) {
        bp(b, "Q=table\tPERFECTS AND COMEBACKS\tPLAYER\tPERFECT\tCOMEBACK\tWINS\n");
        for (i = 0; i < cnt; i++) bp(b, "q=%s\t%lld\t%d\t%d\n", ps[out[i]].name, ps[out[i]].perfects, comeback[out[i]], ps[out[i]].wins);
    }
    /* fastest wins */
    {
        int fi[5], fn = 0, x;
        for (i = 0; i < n; i++) {
            if (v[i].voided || strcmp(v[i].result, "ok") || v[i].length <= 10) continue;
            if (fn < 5) fi[fn++] = i;
            else { int worst = 0; for (x = 1; x < 5; x++) if (v[fi[x]].length > v[fi[worst]].length) worst = x; if (v[i].length < v[fi[worst]].length) fi[worst] = i; }
        }
        if (fn) {
            for (x = 0; x < fn; x++) for (j = x + 1; j < fn; j++) if (v[fi[j]].length < v[fi[x]].length) { int tmp = fi[x]; fi[x] = fi[j]; fi[j] = tmp; }
            bp(b, "Q=table\tFASTEST WINS\tWINNER\tTIME\tBEAT\tTEAM\n");
            for (x = 0; x < fn; x++) {
                const MRec *m = &v[fi[x]];
                int w = m->winner == 2 ? 1 : 0, ids[3], c = ids_of(m->rep[w], ids);
                char team_s[80] = "";
                if (c == 3) snprintf(team_s, sizeof team_s, "%02x,%02x,%02x", ids[0] & 255, ids[1] & 255, ids[2] & 255);
                mmss(m->length, t1, sizeof t1);
                bp(b, "q=%s\t%s\t%s\t#%s\n", m->pname[w], t1, m->pname[!w], team_s);
            }
        }
    }
    /* room records */
    if (np) {
        int longest = -1, most = 0, act = 0, hr = 0;
        for (i = 0; i < n; i++) if (!v[i].voided && (longest < 0 || v[i].length > v[longest].length)) longest = i;
        for (i = 1; i < np; i++) { if (ps[i].matches > ps[most].matches) most = i; if (today_n[i] > today_n[act]) act = i; }
        for (i = 1; i < 24; i++) if (hours[i] > hours[hr]) hr = i;
        bp(b, "Q=table\tROOM RECORDS\tRECORD\t\n");
        if (longest >= 0) {
            mmss(v[longest].length, t1, sizeof t1);
            bp(b, "q=Longest match\t%s  (%s vs %s)\n", t1, v[longest].pname[0], v[longest].pname[1]);
        }
        bp(b, "q=Most matches played\t%s  (%d)\n", ps[most].name, ps[most].matches);
        if (today_n[act]) bp(b, "q=Most active today\t%s  (%d matches)\n", ps[act].name, today_n[act]);
        snprintf(t2, sizeof t2, "%d:00 - %d:00", hr, (hr + 1) % 24);
        bp(b, "q=Busiest hour\t%s  (%d matches)\n", t2, hours[hr]);
        bp(b, "q=Matches in this room\t%d\n", g_bn);
        if (g_bnp) bp(b, "q=Players ranked\t%d\n", g_bnp);
    }
done:
    free(comeback); free(today_n); free(team);
}

/* One player's three most played: a ranked player at random, new each time the board goes out. */
static void board_main_panel(Buf *b)
{
    int cand[BOARD_TOP], nc = 0, i, k, r;
    for (i = 0; g_bps && i < g_bnp && i < BOARD_TOP; i++) if (g_bps[g_border[i]].nchars) cand[nc++] = i;
    if (!nc) return;
    r = cand[rand() % nc];
    {
        const PStat *p = &g_bps[g_border[r]];
        int used[64] = {0};
        bp(b, "Q=main\tPLAYER SPOTLIGHT\t%s\t#%d  -  rating %d  -  %d-%d\n", p->name, r + 1, (int)(p->rating + 0.5), p->wins, p->losses);
        for (k = 0; k < 3; k++) {
            int best = -1;
            for (i = 0; i < p->nchars; i++) if (!used[i] && (best < 0 || p->chars[i].n > p->chars[best].n)) best = i;
            if (best < 0) break;
            used[best] = 1;
            bp(b, "q=%02x\t%d games\t%d%% wins\n", p->chars[best].ch & 255, p->chars[best].n, pct(p->chars[best].w, p->chars[best].n));
        }
    }
}

static void board_chars(const PStat *p, char *out, size_t n)   /* the three most played */
{
    int used[64] = {0}, k, i, o = 0;
    out[0] = 0;
    for (k = 0; k < 3; k++) {
        int best = -1;
        for (i = 0; i < p->nchars; i++) if (!used[i] && (best < 0 || p->chars[i].n > p->chars[best].n)) best = i;
        if (best < 0) break;
        used[best] = 1;
        o += snprintf(out + o, n - (size_t)o, "%s%02x", k ? "," : "", p->chars[best].ch & 0xFF);
        if ((size_t)o >= n) break;
    }
}

static void board_build(Buf *b)
{
    char t[400], ch[16];
    int i, k;
    if (g_board_dirty || !g_bps) board_refresh();
    snprintf(t, sizeof t, "room=%s\nnow=%lld\nmatches=%d\nplayers=%d\n", S.name, (long long)time(NULL), g_bn, g_bnp);
    buf_add(b, t, strlen(t));
    for (i = 0; g_bps && i < g_bnp && i < BOARD_TOP; i++) {
        const PStat *p = &g_bps[g_border[i]];
        board_chars(p, ch, sizeof ch);
        snprintf(t, sizeof t, "L=%d\t%s\t%d\t%d\t%d\t%d\t%d\t%d\t%s\n", i + 1, p->name, (int)(p->rating + 0.5), p->wins, p->losses,
                 p->streak, p->best, p->matches < PROVISIONAL, ch);
        buf_add(b, t, strlen(t));
    }
    for (i = 0; i < g_nbrec; i++) {
        const BRec *r = &g_brec[i];
        snprintf(t, sizeof t, "R=%lld\t%s\t%s\t%d\t%s\t%d\t%s\t%s\n", r->time, r->name[0], r->name[1], r->winner, r->result, r->length,
                 r->chars[0], r->chars[1]);
        buf_add(b, t, strlen(t));
    }
    {   /* the panels: the most picked, the worked-out ones, a player in the spotlight */
        int used[64] = {0}, r, any = 0;
        for (r = 0; r < 5; r++) {
            int best = -1;
            for (i = 0; i < 64; i++) if (!used[i] && g_pick[i] && (best < 0 || g_pick[i] > g_pick[best])) best = i;
            if (best < 0) break;
            used[best] = 1;
            if (!any++) buf_add(b, "Q=art\tMOST PICKED\n", strlen("Q=art\tMOST PICKED\n"));
            snprintf(t, sizeof t, "q=%02x\t\t%d picks\t%d%% wins\n", best, g_pick[best], pct(g_pick_w[best], g_pick[best]));
            buf_add(b, t, strlen(t));
        }
        if (g_bpanels.n) buf_add(b, g_bpanels.p, g_bpanels.n);
        board_main_panel(b);
    }
    if (g_m.state != MS_NONE) {
        int ix[2] = { -1, -1 };
        snprintf(t, sizeof t, "M=%u\t%s\n", g_m.id, g_m.state == MS_RUNNING ? "running" : "starting");
        buf_add(b, t, strlen(t));
        for (k = 0; k < 2; k++) {
            const char *id = resolve_id(g_m.install[k]);
            int rank = 0;
            for (i = 0; g_bps && i < g_bnp; i++) if (!strcmp(g_bps[g_border[i]].id, id)) { ix[k] = g_border[i]; rank = i + 1; break; }
            if (ix[k] >= 0) {
                const PStat *p = &g_bps[ix[k]];
                board_chars(p, ch, sizeof ch);
                snprintf(t, sizeof t, "P=%d\t%s\t%d\t%d\t%d\t%d\t%d\t%d\t%s\n", k + 1, g_m.name[k], (int)(p->rating + 0.5), p->wins, p->losses,
                         p->streak, rank, p->matches < PROVISIONAL, ch);
            } else snprintf(t, sizeof t, "P=%d\t%s\t%d\t0\t0\t0\t0\t1\t\n", k + 1, g_m.name[k], (int)ELO_START);
            buf_add(b, t, strlen(t));
        }
        if (ix[0] >= 0 && ix[1] >= 0) {
            const PStat *p = &g_bps[ix[0]];
            int w = 0, l = 0;
            for (i = 0; i < p->nh2h; i++) if (p->h2h[i].other == ix[1]) { w = p->h2h[i].w; l = p->h2h[i].l; }
            snprintf(t, sizeof t, "H=%d\t%d\n", w, l);
            buf_add(b, t, strlen(t));
        }
    }
}

static void board_send(Client *c)
{
    Buf b = { 0 };
    board_build(&b);
    if (b.n) {
        if (c) send_msg(c, 'B', b.p, b.n);
        else {
            int i;
            for (i = 0; i < MAX_CONN; i++) if (g_c[i].used && g_c[i].num && !g_c[i].closing && !g_c[i].away) send_msg(&g_c[i], 'B', b.p, b.n);
        }
    }
    buf_free(&b);
}

/* ---------------------------------------------------------------------------------------------------------------- */
/* for the web UI */

static void history_state_json(Buf *b, const Account *a)
{
    int i;
    (void)a;
    buf_add(b, ",\"histories\":[", 14);
    for (i = 0; i < g_nhist; i++) {
        buf_add(b, i ? ",{" : "{", i ? 2 : 1);
        jkv_str(b, "name", g_hist[i].name, 0);
        jkv_int(b, "archived", g_hist[i].archived, 1);
        jkv_int(b, "active", !strcmp(g_hist[i].name, S.history), 1);
        jkv_int(b, "created", g_hist[i].created, 1);
        buf_add(b, "}", 1);
    }
    buf_add(b, "]", 1);
}

/* GET /api/history/<name> (stats and matches) or /api/history/<name>/download (the file). */
static void history_get(WebConn *w, const Account *a, const char *what)
{
    char name[64];
    const char *sl = strchr(what, '/');
    MRec *v;
    PStat *ps;
    Buf b = { 0 };
    int n, np, i, k;
    (void)a;
    snprintf(name, sizeof name, "%.*s", (int)(sl ? (size_t)(sl - what) : strlen(what)), what);
    if (!hist_name_ok(name) || !hist_find(name)) { web_err(w, 404, "no such history"); return; }
    if (sl && !strcmp(sl, "/download")) {
        char p[700], extra[200];
        FILE *f;
        hist_path(name, p, sizeof p);
        if ((f = fopen(p, "rb")) != NULL) {
            char tmp[8192];
            size_t r;
            while ((r = fread(tmp, 1, sizeof tmp, f)) > 0) buf_add(&b, tmp, r);
            fclose(f);
        }
        snprintf(extra, sizeof extra, "Content-Disposition: attachment; filename=\"mvc2-lobby-%s.jsonl\"\r\n", name);
        web_send(w, 200, "application/x-ndjson", b.p ? (const void *)b.p : (const void *)"", b.n, extra);
        buf_free(&b);
        return;
    }
    n = hist_load(name, &v);
    ps = (PStat *)calloc(MAXP, sizeof(PStat));
    if (!ps) { hist_free(v, n); web_err(w, 400, "out of memory"); return; }
    np = stats_compute(v, n, ps);
    buf_add(&b, "{", 1);
    jkv_str(&b, "name", name, 0);
    jkv_int(&b, "matches", n, 1);
    buf_add(&b, ",\"players\":[", 12);
    /* (head-to-head entries point at players by their index in ps, which sorting a copy leaves as it is) */
    {
        int *order = (int *)malloc((size_t)(np ? np : 1) * sizeof(int));
        PStat *sorted = (PStat *)malloc((size_t)(np ? np : 1) * sizeof(PStat));
        if (order && sorted) {
            memcpy(sorted, ps, (size_t)np * sizeof(PStat));
            qsort(sorted, (size_t)np, sizeof(PStat), by_rating);
            for (i = 0; i < np; i++) {
                const PStat *p = &sorted[i];
                char t[64];
                buf_add(&b, i ? ",{" : "{", i ? 2 : 1);
                jkv_str(&b, "id", p->id, 0);
                jkv_str(&b, "name", p->name, 1);
                snprintf(t, sizeof t, ",\"rating\":%.0f", p->rating);
                buf_add(&b, t, strlen(t));
                jkv_int(&b, "provisional", p->matches < PROVISIONAL, 1);
                jkv_int(&b, "matches", p->matches, 1);
                jkv_int(&b, "wins", p->wins, 1);
                jkv_int(&b, "losses", p->losses, 1);
                jkv_int(&b, "streak", p->streak, 1);
                jkv_int(&b, "best", p->best, 1);
                jkv_int(&b, "dmg", p->dmg, 1);
                jkv_int(&b, "dmg_taken", p->dmg_taken, 1);
                jkv_int(&b, "perfects", p->perfects, 1);
                jkv_int(&b, "tags", p->tags, 1);
                jkv_int(&b, "supers", p->supers, 1);
                jkv_int(&b, "assists", p->assists, 1);
                jkv_int(&b, "throws", p->throws, 1);
                jkv_int(&b, "combo", p->combo, 1);
                buf_add(&b, ",\"chars\":[", 10);
                for (k = 0; k < p->nchars; k++) { snprintf(t, sizeof t, "%s[%d,%d,%d]", k ? "," : "", p->chars[k].ch, p->chars[k].n, p->chars[k].w); buf_add(&b, t, strlen(t)); }
                buf_add(&b, "],\"teams\":[", 11);
                for (k = 0; k < p->nteams; k++) {
                    buf_add(&b, k ? ",[" : "[", k ? 2 : 1);
                    json_str(&b, p->teams[k].team);
                    snprintf(t, sizeof t, ",%d,%d]", p->teams[k].n, p->teams[k].w);
                    buf_add(&b, t, strlen(t));
                }
                buf_add(&b, "],\"h2h\":[", 9);
                for (k = 0; k < p->nh2h; k++) {
                    buf_add(&b, k ? ",[" : "[", k ? 2 : 1);
                    json_str(&b, ps[p->h2h[k].other].id);
                    buf_add(&b, ",", 1);
                    json_str(&b, ps[p->h2h[k].other].name);
                    snprintf(t, sizeof t, ",%d,%d]", p->h2h[k].w, p->h2h[k].l);
                    buf_add(&b, t, strlen(t));
                }
                buf_add(&b, "]}", 2);
            }
        }
        free(order);
        free(sorted);
    }
    buf_add(&b, "],\"list\":[", 10);
    for (i = n - 1, k = 0; i >= 0 && k < 500; i--, k++) {         /* newest first */
        const MRec *m = &v[i];
        char c1[64], c2[64];
        if (k) buf_add(&b, ",", 1);
        buf_add(&b, "{", 1);
        jkv_int(&b, "id", m->id, 0);
        jkv_int(&b, "time", m->time, 1);
        jkv_int(&b, "length", m->length, 1);
        jkv_int(&b, "winner", m->winner, 1);
        jkv_int(&b, "void", m->voided, 1);
        jkv_str(&b, "result", m->result, 1);
        jkv_str(&b, "p1", m->pname[0], 1);
        jkv_str(&b, "p2", m->pname[1], 1);
        jkv_str(&b, "id1", resolve_id(m->pid[0]), 1);
        jkv_str(&b, "id2", resolve_id(m->pid[1]), 1);
        jkv_str(&b, "chars1", m->rep[0] && kv_get(m->rep[0], "chars", c1, sizeof c1) ? c1 : "", 1);
        jkv_str(&b, "chars2", m->rep[1] && kv_get(m->rep[1], "chars", c2, sizeof c2) ? c2 : "", 1);
        jkv_int(&b, "dmg1", rep_num(m->rep[0], "dmg"), 1);
        jkv_int(&b, "dmg2", rep_num(m->rep[1], "dmg"), 1);
        buf_add(&b, "}", 1);
    }
    buf_add(&b, "]}", 2);
    web_send(w, 200, "application/json", b.p, b.n, NULL);
    buf_free(&b);
    free(ps);
    hist_free(v, n);
}

/* hist_* actions (the account may change stats and history). */
static const char *history_action(const Account *a, const char *act, const char *body, WebConn *w)
{
    char name[64], v2[128], v3[128];
    HistInfo *h;
    (void)w;
    g_board_dirty = 1;                       /* a switch, merge or void changes the standings */
    form_get(body, "name", name, sizeof name);
    if (!hist_name_ok(name)) return "a history name is letters, digits, - and _";
    h = hist_find(name);
    if (!strcmp(act, "hist_new")) {
        char p[700];
        FILE *f;
        if (h) return "that history exists";
        if (!hist_register(name, 0)) return "too many histories";
        hist_path(name, p, sizeof p);
        if ((f = fopen(p, "ab")) != NULL) fclose(f);
        action_log(a->name, "created the history %s", name);
        return NULL;
    }
    if (!h) return "no such history";
    if (!strcmp(act, "hist_use")) {
        if (h->archived) return "an archived history is read-only";
        snprintf(S.history, sizeof S.history, "%s", name);
        settings_save();
        action_log(a->name, "new matches now go into the history %s", name);
        server_say("New matches now count for \"%s\"", name);
        return NULL;
    }
    if (!strcmp(act, "hist_archive")) {
        form_get(body, "on", v2, sizeof v2);
        if (atoi(v2) && !strcmp(name, S.history)) return "the history in use can't be archived: switch to another first";
        h->archived = atoi(v2) != 0;
        hist_index_save();
        action_log(a->name, "%s the history %s", h->archived ? "archived" : "unarchived", name);
        return NULL;
    }
    if (!strcmp(act, "hist_rename")) {
        char from[700], to[700];
        form_get(body, "to", v2, sizeof v2);
        if (!hist_name_ok(v2)) return "a history name is letters, digits, - and _";
        if (hist_find(v2)) return "that name is taken";
        hist_path(name, from, sizeof from);
        hist_path(v2, to, sizeof to);
        if (rename(from, to) && errno != ENOENT) return "couldn't rename the file";
        snprintf(h->name, sizeof h->name, "%s", v2);
        hist_index_save();
        if (!strcmp(S.history, name)) { snprintf(S.history, sizeof S.history, "%s", v2); settings_save(); }
        action_log(a->name, "renamed the history %s to %s", name, v2);
        return NULL;
    }
    if (!strcmp(act, "hist_reset")) {                  /* a copy first, archived, so a reset can be undone */
        char bak[64];
        time_t tt = time(NULL);
        MRec *v;
        int n;
        if (h->archived) return "an archived history is read-only";
        strftime(v3, sizeof v3, "%Y%m%d-%H%M%S", localtime(&tt));
        snprintf(bak, sizeof bak, "%.24s-backup-%s", name, v3);
        n = hist_load(name, &v);
        if (!hist_save_all(bak, v, n)) { hist_free(v, n); return "couldn't save the backup copy: nothing was cleared"; }
        hist_free(v, n);
        hist_register(bak, 1);
        if (!hist_save_all(name, NULL, 0)) return "couldn't clear the history";
        action_log(a->name, "reset the history %s (copy saved as %s)", name, bak);
        return NULL;
    }
    if (!strcmp(act, "hist_delete")) {
        char p[700];
        int i;
        if (a->role != ROLE_OP) return "only the operator can delete a history for good";
        if (!h->archived) return "only an archived history can be deleted";
        hist_path(name, p, sizeof p);
        remove(p);
        i = (int)(h - g_hist);
        g_hist[i] = g_hist[--g_nhist];
        hist_index_save();
        action_log(a->name, "deleted the archived history %s for good", name);
        return NULL;
    }
    if (!strcmp(act, "hist_void") || !strcmp(act, "hist_unvoid") || !strcmp(act, "hist_winner")) {
        MRec *v;
        int n, i;
        uint32_t id;
        const char *err = "no such match";
        if (h->archived) return "an archived history is read-only";
        form_get(body, "id", v2, sizeof v2);
        id = (uint32_t)strtoul(v2, NULL, 10);
        n = hist_load(name, &v);
        for (i = 0; i < n; i++) {
            if (v[i].id != id) continue;
            if (!strcmp(act, "hist_winner")) {
                int wv;
                form_get(body, "winner", v3, sizeof v3);
                wv = atoi(v3);
                if (wv != 1 && wv != 2) { err = "the winner is 1 or 2"; break; }
                action_log(a->name, "corrected match %u in %s (%s vs %s): winner %s, was %s", id, name, v[i].pname[0], v[i].pname[1],
                           v[i].pname[wv - 1], v[i].pname[v[i].winner - 1]);
                v[i].winner = wv;
                snprintf(v[i].result, sizeof v[i].result, "corrected");
            } else {
                v[i].voided = act[5] == 'v';
                action_log(a->name, "%s match %u in %s (%s vs %s)", v[i].voided ? "voided" : "restored", id, name, v[i].pname[0], v[i].pname[1]);
            }
            err = hist_save_all(name, v, n) ? NULL : "couldn't save the history";
            break;
        }
        hist_free(v, n);
        return err;
    }
    if (!strcmp(act, "hist_merge")) {
        int i;
        form_get(body, "from", v2, sizeof v2);
        form_get(body, "to", v3, sizeof v3);
        if (!v2[0] || !v3[0] || !strcmp(v2, v3)) return "two different players are needed";
        if (!strcmp(resolve_id(v3), v2)) return "that would merge a player into itself";
        for (i = 0; i < g_nmerge; i++) if (!strcmp(g_merge[i].from, v2)) break;
        if (i == g_nmerge) { if (g_nmerge >= 256) return "too many merges"; g_nmerge++; }
        snprintf(g_merge[i].from, sizeof g_merge[0].from, "%s", v2);
        snprintf(g_merge[i].to, sizeof g_merge[0].to, "%s", v3);
        merges_save();
        action_log(a->name, "merged player %s into %s", v2, v3);
        return NULL;
    }
    return "unknown action";
}

static void console_accounts(void)
{
    int i;
    for (i = 0; i < g_nacc; i++) printf("  %-24s %s%s\n", g_acc[i].name, g_acc[i].role == ROLE_OP ? "operator" : "moderator",
                                        g_acc[i].role != ROLE_OP && g_acc[i].stats ? ", can change stats and history" : "");
    fflush(stdout);
}

static void console_passwd(char *arg)
{
    char *sp = strchr(arg, ' ');
    Account *a;
    if (!sp) { printf("passwd <account> <new password>\n"); return; }
    *sp = 0;
    if (!(a = acct_find(arg))) { printf("no such account\n"); return; }
    if (strlen(sp + 1) < 8) { printf("a password needs at least 8 characters\n"); return; }
    acct_set_password(a, sp + 1);
    accounts_save();
    sessions_drop_acct(a->name);
    action_log("console", "changed the password of %s (its sessions signed out)", a->name);
}
