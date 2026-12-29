/*
 * lobby_usage.c -- how the server is used, for the web UI's Usage page: who came and for how long, matches, waits,
 * everyone's ping, and what the server itself takes (processor, memory, traffic). Included by mvc2_lobby.c after
 * lobby_stats.c. The idea is the Halo 2 server's Statistics page.
 *
 * It is kept in usage.txt in the data folder, one event a line, fields split by tabs (names hold no tab: clean_text):
 *   S time                                    the server started (visits still open before it ended with the server)
 *   J time id name                            someone joined (a game that restarts for a match does not leave)
 *   L time id name secs matches waited ping ping_max lost waiting
 *                                             they left: seconds here, matches played, seconds in the line in all, their
 *                                             ping (average, highest; -1 unknown), pings lost in 1000, and how long they
 *                                             had been in the line when they left (0: they were not)
 *   M time id1 name1 id2 name2 secs winner result ping relay_kb watching wait1 wait2 ping1 ping2 link why q1 q2
 *     (link: 0 never connected, 1 directly, 2 relayed; why: lobby_net.c's reason; neither up to 1.1.2;
 *      q1, q2: how each game found the connection, lobby_net.c's net_sums, commas between; empty from a game up to 1.1.2)
 *                                             a match ended (time = its start): winner 1, 2 or 0; ping between the two
 *                                             games; KB relayed through the server; the most who watched; each player's
 *                                             wait in the line before it and their ping to the server in it
 *   U time secs people people_max watching cpu cpu_max rss_kb in_kb out_kb relay_kb
 *                                             a minute of the server (ten while it is empty): people and watching in
 *                                             tenths, processor in tenths of a percent of one core
 *   P time id name ping ping_max sent lost    a minute of one person's ping, from the server's ping every 2 s
 * Times are Unix seconds, id the install ID. Everything is read once, at the start, and kept in memory: a page visit
 * must not hold up the match being relayed. The file moves to usage.old.txt past USAGE_FILE_MAX (looked at when the
 * server starts and once a minute); both are read. No addresses are kept here.
 */
#ifdef _WIN32
#define PSAPI_VERSION 2              /* in kernel32: no psapi.dll */
#include <psapi.h>
#endif

#define USAGE_FILE_MAX (16l << 20)
#define USAGE_U_MAX    200000        /* minutes (139 days with someone always there) */
#define USAGE_P_MAX    400000
#define USAGE_E_MAX    40000
#define USAGE_SEND     3000          /* the most visits' events, and matches, sent to the page (the newest) */

typedef struct { char id[40], name[NAME_LEN + 1]; } UWho;
typedef struct { char type; int t, a, b, v[12]; char result[20]; short q[2][9]; } UEv;       /* q: NQ_N */
typedef struct { int t, secs, people, people_max, watching, cpu, cpu_max, rss, in, out, relay; } UMin;
typedef struct { int t, who; unsigned short avg, max; unsigned char sent, lost; } UPing;

/* a list that forgets its oldest quarter when it is full */
typedef struct { void *p; int n, cap; } UList;
static UList g_uw, g_ue, g_uu, g_up;
static int *g_uhash;                 /* g_uw by id: index + 1, open addressing */
static int g_uhash_n;

typedef struct {                     /* someone in the room now, by their number (kept while their game restarts) */
    int num, who, matches, waited;
    time_t joined, wait_from;        /* wait_from: in the line since, 0 if not in it */
    int last_wait;                   /* the wait before the match they are in */
    long long sum; int n, max, sent, lost;                /* this visit's pings */
    long long msum; int mn, mmax, msent, mlost;           /* this minute's */
    long long gsum; int gn;                               /* this match's */
} UNow;
static UNow g_un[ROOM_LIMIT + 8];

static struct { time_t t0; uint64_t ms0, ms_last, cpu0, in0, out0, relay0; double people_ms, watch_ms; int people_max; double cpu_max; } g_um;
static struct { uint32_t id; time_t t0; long long psum; int pn, watch; } g_ug;   /* the match on */
static FILE *g_usage_file;
static int g_usage_secs = 60;
static time_t g_ustarted;

static void *ulist_add(UList *l, size_t item, int max)
{
    if (l->n >= max) {
        int drop = max / 4;
        memmove(l->p, (char *)l->p + (size_t)drop * item, (size_t)(l->n - drop) * item);
        l->n -= drop;
    }
    if (l->n >= l->cap) {
        int cap = l->cap ? l->cap * 2 : 256;
        void *p = realloc(l->p, (size_t)cap * item);
        if (!p) return NULL;
        l->p = p;
        l->cap = cap;
    }
    memset((char *)l->p + (size_t)l->n * item, 0, item);
    return (char *)l->p + (size_t)l->n++ * item;
}

static uint32_t uhash(const char *s) { uint32_t h = 2166136261u; while (*s) { h ^= (uint8_t)*s++; h *= 16777619u; } return h; }

/* The person with this id (-1: none); name: added when new, and their newest name kept. */
static int uwho(const char *id, const char *name)
{
    UWho *w;
    int i, k;
    if (g_uhash_n < (g_uw.n + 1) * 2) {
        int n = g_uhash_n ? g_uhash_n * 2 : 1024, *h = (int *)calloc((size_t)n, sizeof(int));
        if (!h) return -1;
        for (i = 0; i < g_uw.n; i++) {
            for (k = (int)(uhash(((UWho *)g_uw.p)[i].id) % (uint32_t)n); h[k]; k = (k + 1) % n) {}
            h[k] = i + 1;
        }
        free(g_uhash);
        g_uhash = h;
        g_uhash_n = n;
    }
    for (k = (int)(uhash(id) % (uint32_t)g_uhash_n); g_uhash[k]; k = (k + 1) % g_uhash_n) {
        w = &((UWho *)g_uw.p)[g_uhash[k] - 1];
        if (strcmp(w->id, id)) continue;
        if (name && *name) snprintf(w->name, sizeof w->name, "%s", name);
        return g_uhash[k] - 1;
    }
    if (!name || !(w = (UWho *)ulist_add(&g_uw, sizeof *w, 1 << 24))) return -1;
    snprintf(w->id, sizeof w->id, "%s", id);
    snprintf(w->name, sizeof w->name, "%s", name);
    g_uhash[k] = g_uw.n;
    return g_uw.n - 1;
}

static void uwrite(const char *fmt, ...)
{
    va_list ap;
    if (!g_usage_file) return;
    va_start(ap, fmt);
    vfprintf(g_usage_file, fmt, ap);
    va_end(ap);
}

/* One line of the file into memory. */
static void uload(char *line)
{
    char *f[20], *s = line, *nl;
    int n = 0, i, k, t;
    if ((nl = strpbrk(line, "\r\n")) != NULL) *nl = 0;
    while (n < 20) { f[n++] = s; s = strchr(s, '\t'); if (!s) break; *s++ = 0; }
    if (n < 2 || f[0][1]) return;
    t = atoi(f[1]);
    if (f[0][0] == 'U' && n >= 12) {
        UMin *u = (UMin *)ulist_add(&g_uu, sizeof *u, USAGE_U_MAX);
        int *v = (int *)u;
        if (u) for (i = 0; i < 11; i++) v[i] = atoi(f[1 + i]);
    } else if (f[0][0] == 'P' && n >= 8) {
        int who = uwho(f[2], f[3]);
        UPing *p = who < 0 ? NULL : (UPing *)ulist_add(&g_up, sizeof *p, USAGE_P_MAX);
        if (p) { p->t = t; p->who = who; p->avg = (unsigned short)atoi(f[4]); p->max = (unsigned short)atoi(f[5]); p->sent = (unsigned char)atoi(f[6]); p->lost = (unsigned char)atoi(f[7]); }
    } else if (f[0][0] == 'S' || (f[0][0] == 'J' && n >= 4) || (f[0][0] == 'L' && n >= 11) || (f[0][0] == 'M' && n >= 16)) {
        UEv *e = (UEv *)ulist_add(&g_ue, sizeof *e, USAGE_E_MAX);
        if (!e) return;
        e->type = f[0][0];
        e->t = t;
        e->a = e->b = -1;
        if (e->type != 'S') e->a = uwho(f[2], f[3]);
        if (e->type == 'L') for (i = 0; i < 7; i++) e->v[i] = atoi(f[4 + i]);
        if (e->type == 'M') {
            e->b = uwho(f[4], f[5]);
            e->v[0] = atoi(f[6]);
            e->v[1] = atoi(f[7]);
            snprintf(e->result, sizeof e->result, "%s", f[8]);
            for (i = 0; i < 7; i++) e->v[2 + i] = atoi(f[9 + i]);
            for (i = 0; i < 2; i++) e->v[9 + i] = n > 16 + i ? atoi(f[16 + i]) : i ? 0 : -1;    /* link and why: after 1.1.2 */
            for (k = 0; k < 2; k++) {
                const char *c = n > 18 + k ? f[18 + k] : "";
                for (i = 0; i < NQ_N; i++) { e->q[k][i] = (short)atoi(c); c = strchr(c, ','); if (!c) break; c++; }
            }
        }
    }
}

static void uevent(const char *fmt, ...)         /* written to the file, and kept */
{
    char line[512];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(line, sizeof line, fmt, ap);
    va_end(ap);
    uwrite("%s\n", line);
    uload(line);
}

static uint64_t ucpu_ms(void)                    /* processor time this process has used */
{
#ifdef _WIN32
    FILETIME c, e, k, u;
    GetProcessTimes(GetCurrentProcess(), &c, &e, &k, &u);
    return ((((uint64_t)k.dwHighDateTime << 32) | k.dwLowDateTime) + (((uint64_t)u.dwHighDateTime << 32) | u.dwLowDateTime)) / 10000u;
#else
    struct rusage ru;
    getrusage(RUSAGE_SELF, &ru);
    return (uint64_t)(ru.ru_utime.tv_sec + ru.ru_stime.tv_sec) * 1000u + (uint64_t)(ru.ru_utime.tv_usec + ru.ru_stime.tv_usec) / 1000u;
#endif
}

static int urss_kb(void)                         /* memory in use */
{
#ifdef _WIN32
    PROCESS_MEMORY_COUNTERS m;
    memset(&m, 0, sizeof m);
    return GetProcessMemoryInfo(GetCurrentProcess(), &m, sizeof m) ? (int)(m.WorkingSetSize / 1024u) : 0;
#else
    long all = 0, res = 0;
    FILE *f = fopen("/proc/self/statm", "r");
    if (!f) return 0;
    if (fscanf(f, "%ld %ld", &all, &res) != 2) res = 0;
    fclose(f);
    return (int)(res * (sysconf(_SC_PAGESIZE) / 1024));
#endif
}

static UNow *unow(int num)
{
    size_t i;
    if (!num) return NULL;
    for (i = 0; i < sizeof g_un / sizeof g_un[0]; i++) if (g_un[i].num == num) return &g_un[i];
    return NULL;
}

/* ---- what happens in the room ------------------------------------------------------------------------------------ */

static void usage_join(const Client *c)
{
    size_t i;
    if (S.test_unlimited || c->bot) return;      /* the load test's people are not real, nor are the bots */
    for (i = 0; i < sizeof g_un / sizeof g_un[0]; i++) if (!g_un[i].num) break;
    uevent("J\t%lld\t%s\t%s", (long long)time(NULL), c->install, c->name);
    if (i == sizeof g_un / sizeof g_un[0]) return;
    memset(&g_un[i], 0, sizeof g_un[i]);
    g_un[i].num = c->num;
    g_un[i].who = uwho(c->install, c->name);
    g_un[i].joined = time(NULL);
    g_un[i].max = -1;
}

static void usage_leave(const Client *c)
{
    UNow *p = unow(c->num);
    int waiting;
    time_t t = time(NULL);
    if (!p) return;
    waiting = p->wait_from ? (int)(t - p->wait_from) : 0;
    uevent("L\t%lld\t%s\t%s\t%d\t%d\t%d\t%d\t%d\t%d\t%d", (long long)t, c->install, c->name, (int)(t - p->joined), p->matches,
           p->waited + waiting, p->n ? (int)(p->sum / p->n) : -1, p->max, p->sent ? p->lost * 1000 / p->sent : 0, waiting);
    p->num = 0;
}

static void usage_ping(const Client *c, int ms)            /* ms < 0: no answer in 2 s */
{
    UNow *p = unow(c->num);
    if (!p) return;
    p->sent++; p->msent++;
    if (ms < 0) { p->lost++; p->mlost++; return; }
    p->sum += ms; p->n++;
    p->msum += ms; p->mn++;
    if (ms > p->max) p->max = ms;
    if (ms > p->mmax) p->mmax = ms;
    if (in_match(c->num)) { p->gsum += ms; p->gn++; }
}

static void usage_match_ping(int ms) { if (ms >= 0 && ms < 10000) { g_ug.psum += ms; g_ug.pn++; } }

static void usage_match_start(void)
{
    int k;
    memset(&g_ug, 0, sizeof g_ug);
    g_ug.id = g_m.id;
    g_ug.t0 = time(NULL);
    for (k = 0; k < 2; k++) {
        UNow *p = unow(g_m.num[k]);
        if (!p) continue;
        p->last_wait = p->wait_from ? (int)(g_ug.t0 - p->wait_from) : 0;
        p->waited += p->last_wait;
        p->wait_from = 0;
        p->gsum = 0; p->gn = 0;
    }
}

static void usage_match_end(int winner_side, const char *result)
{
    int k, i, wait[2] = { 0, 0 }, ping[2] = { -1, -1 }, v[NQ_N];
    char q[2][80] = { "", "" };
    if (g_ug.id != g_m.id || S.test_unlimited || (g_m.bot[0] && g_m.bot[1])) return;
    for (k = 0; k < 2; k++) {
        UNow *p = unow(g_m.num[k]);
        if (!p) continue;
        p->matches++;
        wait[k] = p->last_wait;
        if (p->gn) ping[k] = (int)(p->gsum / p->gn);
    }
    for (k = 0; k < 2; k++) {
        if (!g_m.q[k].n) continue;
        net_sums(&g_m.q[k], v);
        for (i = 0; i < NQ_N; i++) snprintf(q[k] + strlen(q[k]), sizeof q[k] - strlen(q[k]), i ? ",%d" : "%d", v[i]);
    }
    uevent("M\t%lld\t%s\t%s\t%s\t%s\t%d\t%d\t%.18s\t%d\t%llu\t%d\t%d\t%d\t%d\t%d\t%d\t%d\t%s\t%s", (long long)g_ug.t0, g_m.install[0], g_m.name[0],
           g_m.install[1], g_m.name[1], (int)(time(NULL) - g_ug.t0), winner_side + 1, result, g_ug.pn ? (int)(g_ug.psum / g_ug.pn) : -1,
           (unsigned long long)((g_m.relayed[0] + g_m.relayed[1]) / 1024u), g_ug.watch, wait[0], wait[1], ping[0], ping[1],
           g_m.link, g_m.why, q[0], q[1]);
    g_ug.id = 0;
}

/* ---- the minutes -------------------------------------------------------------------------------------------------- */

static void umin_start(uint64_t now)
{
    memset(&g_um, 0, sizeof g_um);
    g_um.t0 = time(NULL);
    g_um.ms0 = g_um.ms_last = now;
    g_um.cpu0 = ucpu_ms();
    g_um.in0 = g_bytes_in; g_um.out0 = g_bytes_out; g_um.relay0 = g_bytes_relay;
}

static void umin_write(uint64_t now)
{
    size_t i;
    double ms = (double)(now - g_um.ms0);
    time_t t = time(NULL);
    double cpu;
    if (ms < 1) return;
    cpu = 1000.0 * (double)(ucpu_ms() - g_um.cpu0) / ms;
    uevent("U\t%lld\t%d\t%.0f\t%d\t%.0f\t%.0f\t%.0f\t%d\t%llu\t%llu\t%llu", (long long)t, (int)(ms / 1000 + 0.5), 10 * g_um.people_ms / ms,
           g_um.people_max, 10 * g_um.watch_ms / ms, cpu, g_um.cpu_max * 10 > cpu ? g_um.cpu_max * 10 : cpu, urss_kb(),
           (unsigned long long)((g_bytes_in - g_um.in0 + 512) / 1024u), (unsigned long long)((g_bytes_out - g_um.out0 + 512) / 1024u),
           (unsigned long long)((g_bytes_relay - g_um.relay0 + 512) / 1024u));
    for (i = 0; i < sizeof g_un / sizeof g_un[0]; i++) {
        UNow *p = &g_un[i];
        const UWho *w;
        if (!p->num || !p->msent || p->who < 0) continue;
        w = &((UWho *)g_uw.p)[p->who];
        {
            char id[40], name[NAME_LEN + 1];             /* copies: uevent may move the list */
            snprintf(id, sizeof id, "%s", w->id);
            snprintf(name, sizeof name, "%s", w->name);
            uevent("P\t%lld\t%s\t%s\t%d\t%d\t%d\t%d", (long long)t, id, name, p->mn ? (int)(p->msum / p->mn) : 0, p->mmax,
                   p->msent > 255 ? 255 : p->msent, p->mlost > 255 ? 255 : p->mlost);
        }
        p->msum = 0; p->mn = p->mmax = p->msent = p->mlost = 0;
    }
    if (g_usage_file) {
        fflush(g_usage_file);
        if (ftell(g_usage_file) > USAGE_FILE_MAX) {
            char a[600], b[600];
            path_of(a, sizeof a, "usage.txt");
            path_of(b, sizeof b, "usage.old.txt");
            fclose(g_usage_file);
            remove(b);
            rename(a, b);
            g_usage_file = fopen(a, "a");
        }
    }
}

static void usage_tick(void)
{
    uint64_t now = now_ms();
    int i, people = 0, watching = 0;
    double dt = (double)(now - g_um.ms_last);
    if (dt < 1000) return;
    if (S.test_unlimited) { umin_start(now); return; }
    g_um.ms_last = now;
    for (i = 0; i < MAX_CONN; i++) {
        const Client *c = &g_c[i];
        UNow *p;
        if (!c->used || !c->num || c->closing || c->bot) continue;
        people++;
        if (g_m.state != MS_NONE && !in_match(c->num)) watching++;
        if (!(p = unow(c->num))) continue;
        if (line_pos(c->num) >= 0) { if (!p->wait_from) p->wait_from = time(NULL); }
        else if (p->wait_from) { p->waited += (int)(time(NULL) - p->wait_from); p->wait_from = 0; }     /* left the line */
    }
    if (people && !g_um.people_max) { umin_write(now); umin_start(now); }      /* the first one in: the empty time ends */
    g_um.people_ms += people * dt;
    g_um.watch_ms += watching * dt;
    if (people > g_um.people_max) g_um.people_max = people;
    if (watching > g_ug.watch) g_ug.watch = watching;
    if (g_cpu_pct > g_um.cpu_max) g_um.cpu_max = g_cpu_pct;
    if (now - g_um.ms0 >= (uint64_t)g_usage_secs * 1000u * (g_um.people_max ? 1u : 10u)) {
        umin_write(now);
        umin_start(now);
        g_um.people_max = people;
    }
}

static void usage_init(void)
{
    static const char *const files[2] = { "usage.old.txt", "usage.txt" };
    char p[600], line[512];
    const char *e = getenv("MVC2_LOBBY_USAGE_SECS");       /* tests: a shorter minute */
    int k;
    if (e && atoi(e) > 0) g_usage_secs = atoi(e);
    for (k = 0; k < 2; k++) {
        FILE *f;
        path_of(p, sizeof p, files[k]);
        if (!(f = fopen(p, "r"))) continue;
        while (fgets(line, sizeof line, f)) uload(line);
        fclose(f);
    }
    g_usage_file = fopen(p, "a");
    g_ustarted = time(NULL);
    if (!g_usage_file) logf_("usage.txt can't be written: the web UI's Usage page starts empty each time");
    uevent("S\t%lld", (long long)g_ustarted);
    if (g_usage_file) fflush(g_usage_file);
    umin_start(now_ms());
}

static void usage_stop(void)
{
    int i;
    umin_write(now_ms());
    for (i = 0; i < MAX_CONN; i++) if (g_c[i].used && g_c[i].num) usage_leave(&g_c[i]);
    if (g_usage_file) fclose(g_usage_file);
    g_usage_file = NULL;
}

/* ---- for the web UI ------------------------------------------------------------------------------------------------ */

/* one person's live numbers, for /api/state */
static void usage_state_json(Buf *b, int num)
{
    const UNow *p = unow(num);
    if (!p) return;
    jkv_int(b, "ping_avg", p->n ? p->sum / p->n : -1, 1);
    jkv_int(b, "ping_max", p->max, 1);
    jkv_int(b, "ping_lost", p->sent ? p->lost * 1000 / p->sent : 0, 1);
    jkv_int(b, "waited", p->wait_from ? (long long)(time(NULL) - p->wait_from) : 0, 1);
}

static int ustep(long long span)                 /* the graphs' step: at most 240 of them */
{
    static const int s[] = { 60, 120, 300, 600, 900, 1800, 3600, 7200, 10800, 21600, 43200, 86400 };
    size_t i;
    for (i = 0; i < sizeof s / sizeof s[0]; i++) if (span <= 240ll * s[i]) return s[i];
    return (int)((span / 240 / 86400 + 1) * 86400);
}

/* GET /api/usage?h=<hours, 0: everything> , and /api/usage/ping?h=<hours>&id=<install ID> (one person's ping) */
static void usage_get(WebConn *w, const char *what, const char *query)
{
    typedef struct { double secs, people, watching, cpu, rss, in, out, relay; int people_max, cpu_max; } Bk;
    typedef struct { double ping, n; int max, sent, lost; } Pk;
    char v[64], t[400];
    Buf b = { 0 };
    long long now = (long long)time(NULL), from, hours;
    int step, nb, i, k, ne = 0, nm = 0, first;
    const UMin *um = (const UMin *)g_uu.p;
    const UPing *up = (const UPing *)g_up.p;
    const UEv *ev = (const UEv *)g_ue.p;
    const UWho *wh = (const UWho *)g_uw.p;
    form_get(query, "h", v, sizeof v);
    hours = atoll(v);
    if (hours < 0 || hours > 24 * 3660) hours = 24;
    from = hours ? now - hours * 3600 : now;
    if (!hours) {
        if (g_ue.n && ev[0].t < from) from = ev[0].t;
        if (g_uu.n && um[0].t - um[0].secs < from) from = um[0].t - um[0].secs;
    }
    step = ustep(now - from);
    from = from / step * step;
    nb = (int)((now - from) / step) + 1;
    snprintf(t, sizeof t, "{\"now\":%lld,\"from\":%lld,\"step\":%d,\"started\":%lld", now, from, step, (long long)g_ustarted);
    buf_add(&b, t, strlen(t));
    if (!strcmp(what, "/ping")) {
        Pk *q = (Pk *)calloc((size_t)nb, sizeof *q);
        int who;
        form_get(query, "id", v, sizeof v);
        who = uwho(v, NULL);
        if (!q || who < 0) { free(q); buf_free(&b); web_err(w, 404, "nobody with that ID was here"); return; }
        for (i = 0; i < g_up.n; i++) {
            Pk *x;
            int ok = up[i].sent - up[i].lost;
            if (up[i].who != who || up[i].t < from || (k = (int)((up[i].t - from) / step)) >= nb) continue;
            x = &q[k];
            x->ping += (double)up[i].avg * ok; x->n += ok;
            if (up[i].max > x->max) x->max = up[i].max;
            x->sent += up[i].sent; x->lost += up[i].lost;
        }
        jkv_str(&b, "id", wh[who].id, 1);
        jkv_str(&b, "name", wh[who].name, 1);
        buf_add(&b, ",\"ping\":[", 9);
        for (k = 0, first = 1; k < nb; k++) {
            if (!q[k].sent) continue;
            snprintf(t, sizeof t, "%s[%lld,%.0f,%d,%d,%d]", first ? "" : ",", from + (long long)k * step, q[k].n ? q[k].ping / q[k].n : -1.0,
                     q[k].max, q[k].sent, q[k].lost);
            first = 0;
            buf_add(&b, t, strlen(t));
        }
        free(q);
        buf_add(&b, "]}", 2);
        web_send(w, 200, "application/json", b.p, b.n, NULL);
        buf_free(&b);
        return;
    }
    {   /* the server, by step: [time, people, most, watching, cpu %, most, memory MB, in KB/s, out KB/s, relayed KB/s] */
        Bk *q = (Bk *)calloc((size_t)nb, sizeof *q);
        double in = 0, out = 0, relay = 0;
        if (!q) { buf_free(&b); web_err(w, 500, "out of memory"); return; }
        for (i = 0; i < g_uu.n; i++) {
            const UMin *u = &um[i];
            long long a = (long long)u->t - u->secs, e = u->t;
            if (u->t < from || u->secs < 1) continue;
            if (a < from) a = from;
            in += u->in; out += u->out; relay += u->relay;
            for (k = (int)((a - from) / step); k < nb && from + (long long)k * step < e; k++) {
                long long s0 = from + (long long)k * step, s1 = s0 + step;
                double part;
                if (s0 < a) s0 = a;
                if (s1 > e) s1 = e;
                if ((part = (double)(s1 - s0)) <= 0) continue;
                q[k].secs += part;
                q[k].people += u->people * part; q[k].watching += u->watching * part;
                q[k].cpu += u->cpu * part; q[k].rss += u->rss * part;
                q[k].in += u->in * part / u->secs; q[k].out += u->out * part / u->secs; q[k].relay += u->relay * part / u->secs;
                if (u->people_max > q[k].people_max) q[k].people_max = u->people_max;
                if (u->cpu_max > q[k].cpu_max) q[k].cpu_max = u->cpu_max;
            }
        }
        snprintf(t, sizeof t, ",\"in_kb\":%.0f,\"out_kb\":%.0f,\"relay_kb\":%.0f,\"cpu\":%.1f,\"rss_kb\":%d,\"load\":[", in, out, relay, g_cpu_pct, urss_kb());
        buf_add(&b, t, strlen(t));
        for (k = 0, first = 1; k < nb; k++) {
            const Bk *x = &q[k];
            if (x->secs <= 0) continue;
            snprintf(t, sizeof t, "%s[%lld,%.2f,%d,%.2f,%.2f,%.1f,%.1f,%.2f,%.2f,%.2f]", first ? "" : ",", from + (long long)k * step,
                     x->people / x->secs / 10, x->people_max, x->watching / x->secs / 10, x->cpu / x->secs / 10, x->cpu_max / 10.0,
                     x->rss / x->secs / 1024, x->in / x->secs, x->out / x->secs, x->relay / x->secs);
            first = 0;
            buf_add(&b, t, strlen(t));
        }
        free(q);
    }
    /* visits and matches: the newest USAGE_SEND of each in the range; the page adds them up */
    for (i = g_ue.n; i > 0 && ev[i - 1].t + (ev[i - 1].type == 'M' ? ev[i - 1].v[0] : 0) >= from; i--)
        if (ev[i - 1].type == 'M') { if (++nm > USAGE_SEND) break; } else if (++ne > USAGE_SEND) break;
    snprintf(t, sizeof t, "],\"cut\":%d,\"events\":[", i > 0 && (nm > USAGE_SEND || ne > USAGE_SEND));
    buf_add(&b, t, strlen(t));
    {
        char *seen = (char *)calloc((size_t)g_uw.n + 1, 1);
        Pk *q = (Pk *)calloc((size_t)g_uw.n + 1, sizeof *q);
        if (!seen || !q) { free(seen); free(q); buf_free(&b); web_err(w, 500, "out of memory"); return; }
        for (first = 1; i < g_ue.n; i++) {
            const UEv *e = &ev[i];
            int nv = e->type == 'L' ? 7 : e->type == 'M' ? 9 : 0;
            snprintf(t, sizeof t, "%s[\"%c\",%d,%d,%d", first ? "" : ",", e->type, e->t, e->a, e->b);
            first = 0;
            for (k = 0; k < nv; k++) snprintf(t + strlen(t), sizeof t - strlen(t), ",%d", e->v[k]);
            if (e->type == 'M') { snprintf(t + strlen(t), sizeof t - strlen(t), ","); buf_add(&b, t, strlen(t)); json_str(&b, e->result);
                net_text(e->v[10] > 0 && e->v[10] < NW_MAX * 2 ? e->v[10] : 0, e->a >= 0 ? ((UWho *)g_uw.p)[e->a].name : "?", e->b >= 0 ? ((UWho *)g_uw.p)[e->b].name : "?", t, sizeof t);
                buf_add(&b, ",", 1); json_str(&b, t);
                snprintf(t, sizeof t, ",%d", e->v[9]);
                buf_add(&b, t, strlen(t));
                {   /* how the connection was: what made it lag, then each game's numbers ([] from an older one) */
                    int qv[2][NQ_N], y;
                    for (k = 0; k < 2; k++) for (y = 0; y < NQ_N; y++) qv[k][y] = e->q[k][y];
                    net_cause(qv[0], qv[1], e->a >= 0 ? ((UWho *)g_uw.p)[e->a].name : "?", e->b >= 0 ? ((UWho *)g_uw.p)[e->b].name : "?", t, sizeof t);
                    buf_add(&b, ",", 1); json_str(&b, t);
                    for (k = 0; k < 2; k++) {
                        buf_add(&b, ",[", 2);
                        for (y = 0; qv[k][7] && y < NQ_N; y++) { snprintf(t, sizeof t, y ? ",%d" : "%d", qv[k][y]); buf_add(&b, t, strlen(t)); }
                        buf_add(&b, "]", 1);
                    }
                }
                t[0] = 0;
            }
            buf_add(&b, t, strlen(t));
            buf_add(&b, "]", 1);
            if (e->a >= 0) seen[e->a] = 1;
            if (e->b >= 0) seen[e->b] = 1;
        }
        for (i = 0; i < g_up.n; i++) {
            Pk *x = &q[up[i].who];
            int ok = up[i].sent - up[i].lost;
            if (up[i].t < from) continue;
            seen[up[i].who] = 1;
            x->ping += (double)up[i].avg * ok; x->n += ok;
            if (up[i].max > x->max) x->max = up[i].max;
            x->sent += up[i].sent; x->lost += up[i].lost;
        }
        /* people: index: [id, name, ping, highest, lost in 1000] (the ping is -1 while none is known) */
        buf_add(&b, "],\"who\":{", 9);
        for (i = 0, first = 1; i < g_uw.n; i++) {
            if (!seen[i]) continue;
            snprintf(t, sizeof t, "%s\"%d\":[", first ? "" : ",", i);
            first = 0;
            buf_add(&b, t, strlen(t));
            json_str(&b, wh[i].id);
            buf_add(&b, ",", 1);
            json_str(&b, wh[i].name);
            snprintf(t, sizeof t, ",%.0f,%d,%d]", q[i].n ? q[i].ping / q[i].n : -1.0, q[i].n ? q[i].max : -1, q[i].sent ? q[i].lost * 1000 / q[i].sent : 0);
            buf_add(&b, t, strlen(t));
        }
        free(seen);
        free(q);
    }
    buf_add(&b, "}}", 2);
    web_send(w, 200, "application/json", b.p, b.n, NULL);
    buf_free(&b);
}
