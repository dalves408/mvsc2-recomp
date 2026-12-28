/* How a match's two games got connected, or why not (part of mvc2_lobby.c).
 *
 * What the server sees by itself, whatever the games' version: each game registers over UDP ("MVP1") about four times a
 * second until it is connected to the other one, then stops; and what the relay passes on from each side. A game newer
 * than 1.1.2 also says ('S', net=) whether it is connected, whether the server's answers reach it, and whether it
 * refused the other game. From these comes one line for the log, the usage page and, once, the two players.
 */
#define NET_REG_MS     2500          /* registered this recently: still not connected */
#define NET_WARN_MS    15000         /* both games known this long without a connection: said once */
#define NET_WARN_START 45000         /* a game not heard from at all this long after the match was made: the same */

enum { NW_NONE, NW_NO_UDP, NW_NO_REPLY, NW_SILENT, NW_NOT_THROUGH, NW_VERSION, NW_SETTINGS, NW_OTHER_MATCH, NW_STOPPED, NW_NEITHER, NW_MAX };
enum { NL_NONE, NL_DIRECT, NL_RELAY };

/* why is NW_* * 2 + the side it is about. */
static void net_text(int why, const char *p1, const char *p2, char *out, size_t n)
{
    const char *a = why & 1 ? p2 : p1, *b = why & 1 ? p1 : p2;
    out[0] = 0;
    switch (why >> 1) {
    case NW_NO_UDP:      snprintf(out, n, "%s's game never reached the server over UDP: it was still starting, or their firewall or network blocks UDP", a); break;
    case NW_NO_REPLY:    snprintf(out, n, "the server's UDP answers never reached %s's game: their firewall or network blocks incoming UDP", a); break;
    case NW_SILENT:      snprintf(out, n, "%s's game was running but nothing from %s's seems to reach it: their firewall or network probably blocks incoming UDP", a, b); break;
    case NW_NOT_THROUGH: snprintf(out, n, "the server's answers reached %s's game, but nothing from %s's did", a, b); break;
    case NW_VERSION:     snprintf(out, n, "%s's game refused %s's: a different version of the game", a, b); break;
    case NW_SETTINGS:    snprintf(out, n, "%s's game refused %s's: different game settings (Unlock everything)", a, b); break;
    case NW_OTHER_MATCH: snprintf(out, n, "%s's game refused %s's: it was for another match", a, b); break;
    case NW_STOPPED:     snprintf(out, n, "%s's game stopped before the two were connected", a); break;
    case NW_NEITHER:     snprintf(out, n, "neither game reached the server over UDP: still starting, or UDP to this server is blocked"); break;
    }
}

static const char *net_version(const Client *c)
{
    static char t[64];
    if (!c->ver[0]) return "version 1.1.2 or older";
    snprintf(t, sizeof t, "version %s%s%s", c->ver, c->sys[0] ? ", " : "", c->sys);
    return t;
}

/* A game's own word: 'S' with net=waiting (addr=1: the server's answers reach it; refused=version|settings|match) or
 * net=connected (via=direct|relay). */
static void net_report(int side, const char *text)
{
    char v[32];
    if (!kv_get(text, "net", v, sizeof v)) return;
    if (!strcmp(v, "connected")) g_m.rp[side] = 2;
    else if (!strcmp(v, "waiting")) g_m.rp[side] = 1;
    else return;
    g_m.rp_addr[side] = kv_get(text, "addr", v, sizeof v) && atoi(v);
    g_m.rp_refused[side] = !kv_get(text, "refused", v, sizeof v) ? 0 : !strcmp(v, "version") ? NW_VERSION : !strcmp(v, "settings") ? NW_SETTINGS : !strcmp(v, "match") ? NW_OTHER_MATCH : 0;
}

/* Nothing gets to this side: what its game says about it, if it does. */
static int net_deaf(int side)
{
    return (!g_m.rp[side] ? NW_SILENT : g_m.rp_addr[side] ? NW_NOT_THROUGH : NW_NO_REPLY) * 2 + side;
}

static void net_look(void)
{
    static uint64_t t_last;
    uint64_t now = now_ms(), known;
    int wait[2], k;
    if (g_m.state == MS_NONE || g_m.link || now - t_last < 500) return;
    t_last = now;
    for (k = 0; k < 2; k++) {
        const Client *c = by_num(g_m.num[k]);
        if (!c || c->away) return;                   /* leaving: what was last known stays */
        wait[k] = g_m.regs[k] && now - g_m.t_reg[k] < NET_REG_MS;
    }
    if (!g_m.udp_known[0] || !g_m.udp_known[1]) {
        if (g_m.running[0] && g_m.running[1]) return;
        g_m.why = !g_m.udp_known[0] && !g_m.udp_known[1] ? NW_NEITHER * 2 : NW_NO_UDP * 2 + (g_m.udp_known[0] ? 1 : 0);
        known = g_m.t_start + NET_WARN_START - NET_WARN_MS;
    } else {
        known = g_m.t_known[0] > g_m.t_known[1] ? g_m.t_known[0] : g_m.t_known[1];
        if ((!wait[0] && !wait[1] && g_m.rp[0] != 1 && g_m.rp[1] != 1) || (g_m.rp[0] == 2 && g_m.rp[1] == 2) || (g_m.running[0] && g_m.running[1])) {
            g_m.link = g_m.relayed_n[0] && g_m.relayed_n[1] ? NL_RELAY : NL_DIRECT;
            g_m.why = 0;
            logf_("match %u: the games are connected %s%s", g_m.id, g_m.link == NL_RELAY ? "through this server" : "directly", g_m.net_said ? ", after all" : "");
            return;
        }
        if (now < known + 4500) return;              /* the joiner tries the relay after 2.5 s */
        if (g_m.rp_refused[0]) g_m.why = g_m.rp_refused[0] * 2;
        else if (g_m.rp_refused[1]) g_m.why = g_m.rp_refused[1] * 2 + 1;
        else if (wait[0] && wait[1]) g_m.why = net_deaf(g_m.relayed_n[1] ? 0 : 1);      /* 0 never heard the hello, or 1 the server */
        else if (wait[1]) g_m.why = g_m.relayed_n[0] || g_m.rp[0] == 2 ? net_deaf(1) : NW_STOPPED * 2;
        else if (wait[0]) g_m.why = NW_STOPPED * 2 + 1;
        else g_m.why = NW_STOPPED * 2 + (g_m.rp[0] == 1 ? 0 : 1);
    }
    if (!g_m.net_said && now > g_m.t_start + 1000 && now >= known + NET_WARN_MS) {
        char t[260];
        g_m.net_said = 1;
        net_text(g_m.why, g_m.name[0], g_m.name[1], t, sizeof t);
        logf_("match %u: still not connected after %d s: %s", g_m.id, (int)((now - g_m.t_start) / 1000), t);
        for (k = 0; k < 2; k++) {
            Client *c = by_num(g_m.num[k]);
            if (!c || c->bot) continue;
            chat_tell(c, "The two games are not connected yet: %s", t);
            chat_tell(c, "If it stays like this: let the game through the firewall, or turn a VPN off, then try again");
        }
    }
}

/* The match is over: how its connection went. Before g_m is cleared. */
static void net_end(void)
{
    char t[260];
    uint64_t now = now_ms();
    int k;
    if (g_m.link || (g_m.running[0] && g_m.running[1])) g_m.why = 0;
    if (g_m.why) {
        net_text(g_m.why, g_m.name[0], g_m.name[1], t, sizeof t);
        logf_("match %u: the games never connected: %s", g_m.id, t);
    }
    for (k = 0; k < 2; k++) {
        static const char *RP[3] = { "nothing", "waiting", "connected" };
        if (!g_m.regs[k]) snprintf(t, sizeof t, "never reached this server over UDP");
        else snprintf(t, sizeof t, "reached this server over UDP after %.1f s, registered %u times (last %.0f s ago), %u packets relayed from it", (double)(g_m.t_known[k] - g_m.t_start) / 1000.0,
                      g_m.regs[k], (double)(now - g_m.t_reg[k]) / 1000.0, g_m.relayed_n[k]);
        logf_("match %u: player %d, %s (%s): %s; it reported %s", g_m.id, k + 1, g_m.name[k], g_m.ver[k], t, RP[g_m.rp[k]]);
    }
}
