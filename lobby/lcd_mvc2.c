/* lcd_mvc2.c - the MvC2 room server's screens on a Raspberry Pi's Waveshare 1.3inch LCD HAT (included by
 * lobby_tray_linux.c). The hardware and the hand-off between servers are lcd_hub.c's, shared with the Halo 2
 * server; the look and the controls follow the Halo 2 server's screens, so the two feel like one device (the user,
 * 2026-12-18: "a central hub where I can select to control either server").
 *
 * On with MVC2_LCD=1 (mvc2_lobby --install-service --lcd sets it) or enabled=1 in lcd.ini in the data folder;
 * MVC2_LCD=0 turns it off. lcd.ini also keeps rotate=180 (a HAT mounted upside down), timeout= (seconds without a key
 * before the screen goes dark, default 300, 0 = never) and the admin PIN's hash.
 *
 * Controls, as the Halo 2 server's:
 *   joystick   up / down move, press opens / picks; left / right only inside an editor
 *   KEY1       enter / change / OK          KEY2  back, or cancel a prompt
 *   KEY3       home, admin locked; on the locked dashboard: screen off
 * Showing is open to anyone at the HAT; every change asks for the admin PIN (four joystick directions) first.
 * What drops people (a restart, reboot, shutdown, voiding the fight) asks twice. The menu's first row, "Servers",
 * is the hub: it shows when two or more servers are installed on the Pi, and hands the screen to the one picked. */
#include "lcd_hub.h"

#define W LCD_W
#define H LCD_H

/* ---- what the screen shows: a copy of the room, made by the server's loop (lx_lcd_tick) ---- */
typedef struct { int num, streak, playing, champ, muted, line, ping; char name[NAME_LEN + 1]; } LcdPerson;
typedef struct { char key[64], label[48]; } LcdBan;
static struct {
    int ready, count, max, paused, streak_cap, select_secs, web_port, port, mstate;
    uint32_t matches;
    char name[64], web_access[32], join[96], p1[NAME_LEN + 1], p2[NAME_LEN + 1];
    LcdPerson people[MAX_CONN < 48 ? MAX_CONN : 48];
    int npeople;
    LcdBan bans[32];
    int nbans;
    char qr_url[160];        /* the web page's one-time sign-in link, asked for by the screen */
} g_ls;
static pthread_mutex_t g_ls_lock = PTHREAD_MUTEX_INITIALIZER;
static volatile int lx_lcd_on, lx_lcd_qr_want, lx_lcd_restart;

/* lcd.ini in the data folder: a few key=value lines */
static int lcd_ini_get(const char *key, char *out, int n)
{
    char p[600], l[160];
    size_t kl = strlen(key);
    FILE *f;
    out[0] = 0;
    snprintf(p, sizeof p, "%s/lcd.ini", g_data);
    if (!(f = fopen(p, "r"))) return 0;
    while (fgets(l, sizeof l, f))
        if (!strncmp(l, key, kl) && l[kl] == '=') { l[strcspn(l, "\r\n")] = 0; snprintf(out, n, "%s", l + kl + 1); fclose(f); return 1; }
    fclose(f);
    return 0;
}
static int lcd_ini_int(const char *key, int def) { char v[32]; return lcd_ini_get(key, v, sizeof v) && v[0] ? atoi(v) : def; }
static int lcd_ini_set(const char *key, const char *val)
{
    char p[600], tmp[620], l[160];
    size_t kl = strlen(key);
    int done = 0;
    FILE *in, *out;
    snprintf(p, sizeof p, "%s/lcd.ini", g_data);
    snprintf(tmp, sizeof tmp, "%s.new", p);
    if (!(out = fopen(tmp, "w"))) return 0;
    if ((in = fopen(p, "r")) != NULL) {
        while (fgets(l, sizeof l, in)) {
            if (!strncmp(l, key, kl) && l[kl] == '=') { if (!done) fprintf(out, "%s=%s\n", key, val); done = 1; }
            else fputs(l, out);
        }
        fclose(in);
    }
    if (!done) fprintf(out, "%s=%s\n", key, val);
    if (fclose(out) != 0 || rename(tmp, p) != 0) { unlink(tmp); return 0; }
    return 1;
}

/* ===================== drawing (as the Halo 2 server's lcd_hat.c) ===================== */
/* MvC2's own colours, as the game's windows (src/mvc2_ui.h) */
#define C_TOP   0x142060
#define C_MID   0x090F34
#define C_BOT   0x030410
#define C_PANEL 0x2840B2
#define C_PANEL_HOT 0x3A5AD6
#define C_EDGE  0x9CACF0
#define C_BOX   0x07091A
#define C_BOX_HOT 0x10163E
#define C_BOX_EDGE 0x6070C8
#define C_WHITE 0xF6F6FC
#define C_TXT   0xD6DEF6
#define C_DIM   0x9CACF0
#define C_ACC   0xFCE420
#define C_GOLD  0xFCE420
#define C_RED   0xDE1E24
#define C_WARN  0xFA4040
#define C_OK    0x78E68C
#define C_INK   0x08060E

#include "lcd_draw.h"

static void bar(int x, int y, int w, int h, double pct, uint32_t on)
{
    int f = (int)((w - 4) * (pct < 0 ? 0 : pct > 100 ? 100 : pct) / 100.0 + 0.5);
    rbox(x, y, x + w, y + h, h / 2, C_BOX, C_BOX_EDGE, 1);
    if (f > 2) rbox(x + 2, y + 2, x + 2 + f, y + h - 2, (h - 4) / 2, on, 0, 0);
}
/* the game's window background (src/mvc2_ui.c ui_background): a blue gradient, the back cover's rings off the lower
 * right, speed lines from the upper left, halftone in two corners and the guide's striped bars; made once */
static uint16_t s_bg[W * H];
static void bg_make(void)
{
    static int made;
    int x, y, i, big = W > H ? W : H, mid = H * 2 / 5;
    if (made) return;
    made = 1;
    for (y = 0; y < H; y++) fill(0, y, W, y + 1, y < mid ? mix(C_TOP, C_MID, y, mid) : mix(C_MID, C_BOT, y - mid, H - mid));
    {
        float cx = W - W / 8.0f, cy = H - H / 6.0f, t = big / 160.0f + 2;
        for (y = 0; y < H; y++)
            for (x = 0; x < W; x++) {
                float d = hypotf(x + 0.5f - cx, y + 0.5f - cy);
                for (i = 1; i <= 10; i++) {
                    float e = fabsf(d - big * i / 12.0f), a = t / 2 + 0.5f - e;
                    if (a > 0) put(x, y, mix(0x2C288C, C_MID, i, 15), (int)((a > 1 ? 1 : a) * 255));
                }
            }
    }
    for (i = 0; i < 7; i++) {
        float x0 = W * (8 + i * 13) / 100.0f, t = (float)(big / 300 + 1 + i % 3);
        uint32_t c = mix(0x3446AA, C_MID, i % 4, 6);
        for (y = 0; y < H; y++) {
            float xc = x0 - y * 0.6f;
            for (x = (int)(xc - t - 1); x <= (int)(xc + t + 1); x++) {
                float a = t / 2 + 0.5f - fabsf(x + 0.5f - xc);
                if (a > 0) put(x, y, c, (int)((a > 1 ? 1 : a) * 255));
            }
        }
    }
    halftone(W * 70 / 100, 0, W, H * 30 / 100, 0x223080, big / 70 + 4, 1, 0);
    halftone(0, H * 72 / 100, W * 28 / 100, H, 0x161E56, big / 80 + 4, 0, 1);
    for (i = 0; i < 6; i++) {
        int bh = H / 90 + 1, by = H * 34 / 100 + i * bh * 2;
        fill(0, by, W / 36 + 2, by + bh, 0x3C50BE);
    }
    memcpy(s_bg, s_fb, sizeof s_bg);
}

/* ---- the machine ---- */
static void lan_ip(char *out, size_t n)
{
    struct ifaddrs *ifs = NULL, *f;
    snprintf(out, n, "no network");
    if (getifaddrs(&ifs)) return;
    for (f = ifs; f; f = f->ifa_next) {     /* wired first, then any other */
        const unsigned char *ip;
        if (!f->ifa_addr || f->ifa_addr->sa_family != AF_INET) continue;
        ip = (const unsigned char *)&((struct sockaddr_in *)f->ifa_addr)->sin_addr;
        if (ip[0] == 127 || (ip[0] == 100 && ip[1] >= 64 && ip[1] < 128)) continue;   /* loopback, Tailscale */
        snprintf(out, n, "%u.%u.%u.%u", ip[0], ip[1], ip[2], ip[3]);
        if (!strncmp(f->ifa_name, "eth", 3) || !strncmp(f->ifa_name, "en", 2)) break;
    }
    freeifaddrs(ifs);
}
static void ts_ip(char *out, size_t n)           /* the Tailscale address (100.64.0.0/10), if any */
{
    struct ifaddrs *ifs = NULL, *f;
    out[0] = 0;
    if (getifaddrs(&ifs)) return;
    for (f = ifs; f; f = f->ifa_next) {
        const unsigned char *ip;
        if (!f->ifa_addr || f->ifa_addr->sa_family != AF_INET) continue;
        ip = (const unsigned char *)&((struct sockaddr_in *)f->ifa_addr)->sin_addr;
        if (ip[0] == 100 && ip[1] >= 64 && ip[1] < 128) { snprintf(out, n, "%u.%u.%u.%u", ip[0], ip[1], ip[2], ip[3]); break; }
    }
    freeifaddrs(ifs);
}
static double cpu_pct(void)
{
    static unsigned long long last_idle, last_total;
    unsigned long long v[8] = { 0 }, idle, total = 0;
    double p = -1;
    int i;
    FILE *f = fopen("/proc/stat", "r");
    if (!f) return -1;
    if (fscanf(f, "cpu %llu %llu %llu %llu %llu %llu %llu %llu", &v[0], &v[1], &v[2], &v[3], &v[4], &v[5], &v[6], &v[7]) == 8) {
        for (i = 0; i < 8; i++) total += v[i];
        idle = v[3] + v[4];
        if (last_total && total > last_total) p = 100.0 * (1.0 - (double)(idle - last_idle) / (double)(total - last_total));
        last_idle = idle; last_total = total;
    }
    fclose(f);
    return p;
}
static double mem_pct(long *used_mb, long *total_mb)
{
    char k[64];
    long v, tot = 0, avail = -1;
    FILE *f = fopen("/proc/meminfo", "r");
    if (!f) return -1;
    while (fscanf(f, "%63s %ld kB", k, &v) == 2) {
        if (!strcmp(k, "MemTotal:")) tot = v;
        else if (!strcmp(k, "MemAvailable:")) avail = v;
    }
    fclose(f);
    if (tot <= 0 || avail < 0) return -1;
    *used_mb = (tot - avail) / 1024; *total_mb = tot / 1024;
    return 100.0 * (double)(tot - avail) / (double)tot;
}
static int cpu_temp(void)
{
    int t = -1;
    FILE *f = fopen("/sys/class/thermal/thermal_zone0/temp", "r");
    if (f) { if (fscanf(f, "%d", &t) != 1) t = -1; fclose(f); }
    return t < 0 ? -1 : (t + 500) / 1000;
}
static long uptime_s(void)
{
    double u = 0;
    FILE *f = fopen("/proc/uptime", "r");
    if (f) { if (fscanf(f, "%lf", &u) != 1) u = 0; fclose(f); }
    return (long)u;
}

/* ===================== the screens ===================== */
enum { B_K1 = LCD_K1, B_K2 = LCD_K2, B_K3 = LCD_K3, B_UP = LCD_UP, B_DOWN = LCD_DOWN, B_LEFT = LCD_LEFT,
       B_RIGHT = LCD_RIGHT, B_PRESS = LCD_PRESS };
enum { S_DASH, S_MAIN, S_HUB, S_FIGHT, S_LINE, S_LINEP, S_PEOPLE, S_PERSON, S_BANS, S_ROOM, S_SCREEN, S_SYSTEM,
       S_NET, S_QR };
enum { T_NONE, T_OPEN, T_HUB, T_VOID, T_PAUSE, T_LINEP, T_FRONT, T_OUT, T_PERSON, T_KICK, T_BAN, T_MUTE, T_UNBAN,
       T_RNAME, T_RSIZE, T_STREAK, T_SELECT, T_WEBACC, T_TIMEOUT, T_ROTATE, T_OFF, T_RESTART, T_REBOOT, T_POWEROFF,
       T_UNLOCK, T_LOCKNOW, T_SETPIN, T_TOHUB };

typedef struct { int id, sel, top; } Frame;
typedef struct { char label[48], value[32]; int tag, arg, open, lock; uint32_t color; } Item;

static Frame s_stack[12];
static int s_depth;
static Item s_items[64];
static int s_nitems;
static char s_title[48];
static int s_page, s_bl = 1, s_rot, s_timeout = 300;
static int s_pnum;                              /* the person picked */
static char s_pname[NAME_LEN + 1];
static char s_hub_id[16];

static char s_toast[96];
static long s_toast_until;
static void toast(const char *fmt, ...)
{
    va_list a;
    va_start(a, fmt);
    vsnprintf(s_toast, sizeof s_toast, fmt, a);
    va_end(a);
    s_toast_until = lcd_now_ms() + 3000;
}
/* a console command, run by the server's loop (its answer goes to the log) */
static void run(const char *fmt, ...)
{
    char line[200];
    va_list a;
    va_start(a, fmt);
    vsnprintf(line, sizeof line, fmt, a);
    va_end(a);
    printf("> %s (the LCD)\n", line);
    lx_cmd_push(line);
}

/* ---- the admin PIN, as the Halo 2 server's: four joystick directions, kept hashed in lcd.ini ---- */
static int s_unlocked, s_has_pending, s_pin_bad;
static Item s_pending;
static long s_pin_wait_until;
static void pin_hash(const char *code, char *out, size_t n)
{
    static const char salt[] = "mvc2-lcd-admin-pin:";
    uint64_t h = 1469598103934665603ull;
    const char *p;
    int r;
    for (r = 0; r < 1000; r++) {
        for (p = salt; *p; p++) { h ^= (unsigned char)*p; h *= 1099511628211ull; }
        for (p = code; *p; p++) { h ^= (unsigned char)*p; h *= 1099511628211ull; }
    }
    snprintf(out, n, "%016llx", (unsigned long long)h);
}
static int pin_set(void) { char v[40]; return lcd_ini_get("pin", v, sizeof v) && strlen(v) == 16; }

/* the editor on top of a list: a number, a choice, a name, a yes / no, the PIN pad */
enum { E_NONE, E_NUM, E_CHOICE, E_TEXT, E_CONFIRM, E_PIN };
static struct {
    int kind, tag, arg, val, min, max, step, cur;
    const char *const *choices;
    char title[48], text[24];
} s_ed;

static void go(int id)
{
    if (s_depth < (int)(sizeof s_stack / sizeof *s_stack) - 1) s_depth++;
    s_stack[s_depth].id = id; s_stack[s_depth].sel = 0; s_stack[s_depth].top = 0;
}
static void back(void) { if (s_depth > 0) s_depth--; }
static void home(void) { s_depth = 0; s_stack[0].id = S_DASH; s_ed.kind = E_NONE; }

static Item *add(const char *label, const char *value, int tag, int arg)
{
    Item *it;
    if (s_nitems >= (int)(sizeof s_items / sizeof *s_items)) return &s_items[s_nitems - 1];
    it = &s_items[s_nitems++];
    memset(it, 0, sizeof *it);
    snprintf(it->label, sizeof it->label, "%s", label);
    snprintf(it->value, sizeof it->value, "%s", value ? value : "");
    it->tag = tag; it->arg = arg; it->color = C_TXT;
    return it;
}
static Item *add_open(const char *label, int screen) { Item *it = add(label, NULL, T_OPEN, screen); it->open = 1; return it; }
static const char *onoff(int v) { return v ? "on" : "off"; }
static const char *const s_timeouts_l[] = { "never", "30 s", "1 min", "2 min", "5 min", "10 min", "30 min" };
static const int s_timeouts_v[] = { 0, 30, 60, 120, 300, 600, 1800 };
static const char *const s_onoff_l[] = { "off", "on" };
static const char *const s_access_l[] = { "this Pi only", "local network", "VPNs", "network + VPNs" };
static const char *const s_access_v[] = { "local", "lan", "vpn", "lan+vpn" };
static const char *const s_ban_l[] = { "1 hour", "1 day", "1 week", "for good" };
static const long s_ban_v[] = { 60, 1440, 10080, 0 };
static int access_i(const char *a)
{
    if (!strcmp(a, "lan")) return 1;
    if (!strcmp(a, "vpn") || !strcmp(a, "tailscale")) return 2;
    if (!strcmp(a, "lan+vpn") || !strcmp(a, "lan+tailscale")) return 3;
    return 0;
}
static const char *timeout_s(int v)
{
    int i;
    for (i = 0; i < 7; i++) if (s_timeouts_v[i] == v) return s_timeouts_l[i];
    return "custom";
}
static const LcdPerson *person(int num)
{
    int i;
    for (i = 0; i < g_ls.npeople; i++) if (g_ls.people[i].num == num) return &g_ls.people[i];
    return NULL;
}

/* what a row changes: those ask for the PIN (the hub's switch and anything that only shows do not) */
static int needs_pin(const Item *it)
{
    switch (it->tag) {
    case T_OPEN: return it->arg == S_QR;     /* the QR signs a phone in to the web page */
    case T_NONE: case T_HUB: case T_TOHUB: case T_LINEP: case T_PERSON: case T_OFF: case T_UNLOCK: case T_LOCKNOW: return 0;
    }
    return 1;
}

static LcdHubServer s_hub[8];
static int s_nhub;
static long s_hub_t;
static void hub_refresh(int now)
{
    if (!now && lcd_now_ms() - s_hub_t < 3000) return;
    s_nhub = lcd_hub_servers(s_hub, 8);
    s_hub_t = lcd_now_ms();
}
static int hub_installed(void)
{
    int i, k = 0;
    hub_refresh(0);
    for (i = 0; i < s_nhub; i++) if (s_hub[i].installed || s_hub[i].running) k++;
    return k;
}

static void build(void)
{
    char v[48], b[64];
    int i, id = s_stack[s_depth].id;
    s_nitems = 0;
    switch (id) {
    case S_MAIN:
        snprintf(s_title, sizeof s_title, "Menu");
        if (lcd_hub_has_hub()) add("Back to the hub", NULL, T_TOHUB, 0)->color = C_ACC;   /* the other servers are there */
        else if (hub_installed() >= 2) { Item *it = add_open("Servers", S_HUB); snprintf(it->value, sizeof it->value, "%d", hub_installed()); it->color = C_ACC; }
        add_open("Fight", S_FIGHT);
        snprintf(v, sizeof v, "%d", g_ls.npeople); add_open("People", S_PEOPLE);
        snprintf(s_items[s_nitems - 1].value, sizeof s_items[0].value, "%s", v);
        { int n = 0; for (i = 0; i < g_ls.npeople; i++) if (g_ls.people[i].line) n++;
          snprintf(v, sizeof v, "%d", n); add_open("Line", S_LINE); snprintf(s_items[s_nitems - 1].value, sizeof s_items[0].value, "%s", v); }
        snprintf(v, sizeof v, "%d", g_ls.nbans); add_open("Bans", S_BANS); snprintf(s_items[s_nitems - 1].value, sizeof s_items[0].value, "%s", v);
        add_open("Room settings", S_ROOM);
        add_open("Screen", S_SCREEN);
        add_open("System", S_SYSTEM);
        if (s_unlocked) add("Lock admin now", NULL, T_LOCKNOW, 0)->color = C_OK;
        else add(pin_set() ? "Unlock admin (PIN)" : "Set an admin PIN", NULL, T_UNLOCK, 0)->color = C_ACC;
        break;
    case S_HUB:
        snprintf(s_title, sizeof s_title, "Servers");
        hub_refresh(0);
        for (i = 0; i < s_nhub; i++) {
            const LcdHubServer *s = &s_hub[i];
            Item *it = add(s->name, s->self ? "here" : s->running ? "running" : "stopped", T_HUB, i);
            if (s->self) it->color = C_OK;
            else if (!s->running) it->color = C_DIM;
            else it->open = 1;
        }
        break;
    case S_FIGHT:
        snprintf(s_title, sizeof s_title, "Fight");
        if (g_ls.mstate != MS_NONE) {
            snprintf(b, sizeof b, "%s vs %s", g_ls.p1, g_ls.p2);
            add(b, g_ls.mstate == MS_RUNNING ? "on" : "starting", T_NONE, 0)->color = C_ACC;
            add("Void this fight", "no result", T_VOID, 0)->color = C_WARN;
        } else add("No fight on now", NULL, T_NONE, 0)->color = C_DIM;
        add("Line paused", onoff(g_ls.paused), T_PAUSE, 0);
        break;
    case S_LINE: {
        int pos;
        snprintf(s_title, sizeof s_title, "Line");
        for (pos = 1; pos <= g_ls.npeople; pos++)
            for (i = 0; i < g_ls.npeople; i++)
                if (g_ls.people[i].line == pos) {
                    Item *it;
                    snprintf(b, sizeof b, "%d  %s", pos, g_ls.people[i].name);
                    it = add(b, NULL, T_LINEP, g_ls.people[i].num);
                    it->open = 1;
                }
        if (!s_nitems) add("Nobody in line", NULL, T_NONE, 0)->color = C_DIM;
        break; }
    case S_LINEP: {
        const LcdPerson *p = person(s_pnum);
        snprintf(s_title, sizeof s_title, "%s", s_pname);
        if (!p || !p->line) { add("Not in the line now", NULL, T_NONE, 0)->color = C_DIM; break; }
        if (p->line > 1) add("Move to the front", NULL, T_FRONT, 0);
        add("Out of the line", NULL, T_OUT, 0)->color = C_WARN;
        break; }
    case S_PEOPLE:
        snprintf(s_title, sizeof s_title, "People (%d)", g_ls.npeople);
        for (i = 0; i < g_ls.npeople; i++) {
            const LcdPerson *p = &g_ls.people[i];
            Item *it;
            if (p->playing) snprintf(v, sizeof v, "playing");
            else if (p->champ) snprintf(v, sizeof v, "winner");
            else if (p->line) snprintf(v, sizeof v, "line %d", p->line);
            else v[0] = 0;
            it = add(p->name, v, T_PERSON, p->num);
            it->open = 1;
            if (p->muted) it->color = C_DIM;
        }
        if (!g_ls.npeople) add("Nobody here", NULL, T_NONE, 0)->color = C_DIM;
        break;
    case S_PERSON: {
        const LcdPerson *p = person(s_pnum);
        snprintf(s_title, sizeof s_title, "%s", s_pname);
        if (!p) { add("Gone from the room", NULL, T_NONE, 0)->color = C_DIM; break; }
        snprintf(v, sizeof v, "%d ms", p->ping); add("Ping", v, T_NONE, 0)->color = C_DIM;
        if (p->streak) { snprintf(v, sizeof v, "%d", p->streak); add("Win streak", v, T_NONE, 0)->color = C_DIM; }
        add("Kick", "can join again", T_KICK, 0);
        add("Ban", "kept out", T_BAN, 0)->color = C_WARN;
        add(p->muted ? "Unmute" : "Mute", "chat", T_MUTE, 0);
        if (p->line) add("Out of the line", NULL, T_OUT, 0);
        break; }
    case S_BANS:
        snprintf(s_title, sizeof s_title, "Bans (%d)", g_ls.nbans);
        for (i = 0; i < g_ls.nbans; i++) add(g_ls.bans[i].label, "unban", T_UNBAN, i);
        if (!g_ls.nbans) add("No bans", NULL, T_NONE, 0)->color = C_DIM;
        break;
    case S_ROOM:
        snprintf(s_title, sizeof s_title, "Room settings");
        add("Room name", g_ls.name, T_RNAME, 0);
        snprintf(v, sizeof v, "%d", g_ls.max); add("Room size", v, T_RSIZE, 0);
        if (g_ls.streak_cap) snprintf(v, sizeof v, "%d", g_ls.streak_cap); else snprintf(v, sizeof v, "off");
        add("Win streak cap", v, T_STREAK, 0);
        snprintf(v, sizeof v, "%d s", g_ls.select_secs); add("Character select", v, T_SELECT, 0);
        add("Web page from", s_access_l[access_i(g_ls.web_access)], T_WEBACC, 0);
        break;
    case S_SCREEN:
        snprintf(s_title, sizeof s_title, "Screen");
        add("Turn off after", timeout_s(s_timeout), T_TIMEOUT, 0);
        add("Upside down", onoff(s_rot == 180), T_ROTATE, 0);
        add("Turn off now", NULL, T_OFF, 0);
        break;
    case S_SYSTEM:
        snprintf(s_title, sizeof s_title, "System");
        add_open("Network and about", S_NET);
        add_open("Web page sign-in QR", S_QR);
        add("Restart the server", NULL, T_RESTART, 0)->color = C_GOLD;
        add("Reboot the Pi", NULL, T_REBOOT, 0)->color = C_WARN;
        add("Shut down the Pi", NULL, T_POWEROFF, 0)->color = C_WARN;
        if (pin_set()) add("Change admin PIN", NULL, T_SETPIN, 0);
        break;
    }
    for (i = 0; i < s_nitems; i++) s_items[i].lock = !s_unlocked && needs_pin(&s_items[i]);
}

/* ---- editors ---- */
static void ed_num(int tag, int arg, const char *title, int val, int min, int max, int step)
{
    memset(&s_ed, 0, sizeof s_ed);
    s_ed.kind = E_NUM; s_ed.tag = tag; s_ed.arg = arg;
    s_ed.val = val < min ? min : val > max ? max : val; s_ed.min = min; s_ed.max = max; s_ed.step = step;
    snprintf(s_ed.title, sizeof s_ed.title, "%s", title);
}
static void ed_choice(int tag, int arg, const char *title, const char *const *choices, int n, int cur)
{
    memset(&s_ed, 0, sizeof s_ed);
    s_ed.kind = E_CHOICE; s_ed.tag = tag; s_ed.arg = arg; s_ed.choices = choices;
    s_ed.min = 0; s_ed.max = n - 1; s_ed.step = 1; s_ed.val = cur < 0 ? 0 : cur >= n ? n - 1 : cur;
    snprintf(s_ed.title, sizeof s_ed.title, "%s", title);
}
#define TEXT_MAX 20
static void ed_text(int tag, int arg, const char *title, const char *text)
{
    memset(&s_ed, 0, sizeof s_ed);
    s_ed.kind = E_TEXT; s_ed.tag = tag; s_ed.arg = arg;
    snprintf(s_ed.text, TEXT_MAX + 1, "%s", text);
    if (!s_ed.text[0]) snprintf(s_ed.text, sizeof s_ed.text, "A");
    s_ed.cur = (int)strlen(s_ed.text) - 1;
    snprintf(s_ed.title, sizeof s_ed.title, "%s", title);
}
static void ed_confirm(int tag, int arg, const char *fmt, ...)
{
    va_list a;
    memset(&s_ed, 0, sizeof s_ed);
    s_ed.kind = E_CONFIRM; s_ed.tag = tag; s_ed.arg = arg; s_ed.val = 0;   /* No first */
    va_start(a, fmt);
    vsnprintf(s_ed.title, sizeof s_ed.title, fmt, a);
    va_end(a);
}
static const char s_chars[] = " ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_.'!";

static void ed_done(void)
{
    char b[64];
    int v = s_ed.val, tag = s_ed.tag, arg = s_ed.arg;
    /* what drops people asks twice; the second box has Yes and No the other way round */
    if (s_ed.kind == E_CONFIRM && v && !s_ed.min && (tag == T_RESTART || tag == T_REBOOT || tag == T_POWEROFF || tag == T_VOID)) {
        ed_confirm(tag, arg, "%s", tag == T_RESTART ? "Really restart? All drop." : tag == T_REBOOT ? "Really reboot the Pi?"
                   : tag == T_POWEROFF ? "Really shut it down?" : "Really void the fight?");
        s_ed.min = 1;
        return;
    }
    s_ed.kind = E_NONE;
    switch (tag) {
    case T_VOID: if (v) { run("void"); toast("Fight voided."); } break;
    case T_PAUSE: run(v ? "pause" : "resume"); toast(v ? "Line paused." : "Line going again."); break;
    case T_FRONT: break;
    case T_OUT: if (v) { run("out %d", s_pnum); toast("%s is out of the line.", s_pname); back(); } break;
    case T_KICK: if (v) { run("kick %d from the room's screen", s_pnum); toast("Kicked %s.", s_pname); back(); } break;
    case T_BAN: run("ban %d %ld from the room's screen", s_pnum, s_ban_v[v]); toast("Banned %s, %s.", s_pname, s_ban_l[v]); back(); break;
    case T_MUTE: if (v) { const LcdPerson *p = person(s_pnum); run("%s %d", p && p->muted ? "unmute" : "mute", s_pnum); toast("Done."); } break;
    case T_UNBAN: if (v && arg < g_ls.nbans) { run("unban %s", g_ls.bans[arg].key); toast("Unbanned %s.", g_ls.bans[arg].label); } break;
    case T_RNAME: run("set name %s", s_ed.text); toast("Room name saved."); break;
    case T_RSIZE: run("set max_players %d", v); toast("Room size %d.", v); break;
    case T_STREAK: run("set streak_cap %d", v); toast(v ? "Streak cap %d." : "No streak cap.", v); break;
    case T_SELECT: run("set select_secs %d", v); toast("Character select: %d s.", v); break;
    case T_WEBACC: run("set web_access %s", s_access_v[v]); toast("Web page: %s.", s_access_l[v]); break;
    case T_TIMEOUT:
        s_timeout = s_timeouts_v[v];
        snprintf(b, sizeof b, "%d", s_timeout); lcd_ini_set("timeout", b);
        toast("Screen turns off after %s.", s_timeouts_l[v]);
        break;
    case T_ROTATE:
        s_rot = v ? 180 : 0;
        lcd_rotate(s_rot);
        lcd_ini_set("rotate", v ? "180" : "0");
        toast(v ? "Turned upside down." : "Turned the right way up.");
        break;
    case T_RESTART: if (v) { toast("Restarting the server..."); lx_lcd_restart = 1; g_quit = 1; } break;
    case T_REBOOT: case T_POWEROFF:
        if (v) {
            /* through logind: the service has NoNewPrivileges; --install-service --lcd adds a polkit rule that lets the
             * server's user reboot and power off, nothing else */
            int rc = system(tag == T_REBOOT ? "systemctl reboot >/dev/null 2>&1 || sudo -n /sbin/reboot >/dev/null 2>&1"
                                            : "systemctl poweroff >/dev/null 2>&1 || sudo -n /sbin/poweroff >/dev/null 2>&1");
            toast(rc == 0 ? (tag == T_REBOOT ? "Rebooting..." : "Shutting down...") : "Not allowed: install the service again with --lcd.");
        }
        break;
    }
}

static void pin_start(int stage)
{
    memset(&s_ed, 0, sizeof s_ed);
    s_ed.kind = E_PIN; s_ed.cur = stage;
    snprintf(s_ed.title, sizeof s_ed.title, "%s", stage == 0 ? "Enter the admin PIN" : stage == 1 ? "Set a new admin PIN" : "Enter it again");
}
static void pick(const Item *it);
static void pin_digit(char d)
{
    char code[5];
    if (s_ed.val >= 4) return;
    s_ed.text[s_ed.val++] = d;
    if (s_ed.val < 4) return;
    memcpy(code, s_ed.text, 4); code[4] = 0;
    if (s_ed.cur == 0) {
        char want[40], got[20];
        lcd_ini_get("pin", want, sizeof want);
        pin_hash(code, got, sizeof got);
        if (strcmp(want, got)) {
            if (++s_pin_bad >= 5) { s_pin_wait_until = lcd_now_ms() + 30000; s_pin_bad = 0; s_ed.kind = E_NONE; toast("Wrong PIN. Wait 30 s."); }
            else { toast("Wrong PIN."); pin_start(0); }
            return;
        }
        s_pin_bad = 0; s_unlocked = 1; s_ed.kind = E_NONE;
        toast("Admin unlocked.");
    } else if (s_ed.cur == 1) {
        char keep[5];
        memcpy(keep, code, 5);
        pin_start(2);
        memcpy(s_ed.text + 8, keep, 5);       /* the first entry, kept past the shown digits */
        return;
    } else {
        char h[20];
        if (memcmp(code, s_ed.text + 8, 4)) { toast("The PINs did not match. Again."); pin_start(1); return; }
        pin_hash(code, h, sizeof h);
        if (!lcd_ini_set("pin", h)) { toast("Could not save the PIN."); s_ed.kind = E_NONE; return; }
        s_unlocked = 1; s_ed.kind = E_NONE;
        toast("Admin PIN saved. Unlocked.");
    }
    if (s_has_pending) { s_has_pending = 0; pick(&s_pending); }
}
static void ask_pin(const Item *it)
{
    if (lcd_now_ms() < s_pin_wait_until) { toast("Too many wrong tries: wait %ld s.", (s_pin_wait_until - lcd_now_ms() + 999) / 1000); return; }
    if (it) { s_pending = *it; s_has_pending = 1; } else s_has_pending = 0;
    pin_start(pin_set() ? 0 : 1);
}

/* back to the hub (dark: asleep, as after a timeout); 0 when there is none */
static int to_hub(int dark)
{
    if (!lcd_hub_home(dark)) return 0;
    home(); s_unlocked = 0; s_has_pending = 0; s_toast_until = 0;
    return 1;
}
static void pick(const Item *it)
{
    if (!s_unlocked && needs_pin(it)) { ask_pin(it); return; }
    switch (it->tag) {
    case T_UNLOCK: if (!s_unlocked) ask_pin(NULL); break;
    case T_LOCKNOW: s_unlocked = 0; toast("Admin locked."); break;
    case T_SETPIN: s_has_pending = 0; pin_start(1); break;
    case T_OPEN: go(it->arg); break;
    case T_HUB: {
        const LcdHubServer *s = &s_hub[it->arg];
        char why[96];
        if (s->self) { toast("This is %s.", s->name); break; }
        if (!s->running) { toast("%s is stopped.", s->name); break; }
        snprintf(s_hub_id, sizeof s_hub_id, "%s", s->id);
        if (lcd_hub_switch(s_hub_id, why, sizeof why)) { home(); s_unlocked = 0; }   /* the other server draws now */
        else toast("%s", why[0] ? why : "It did not take the screen.");
        hub_refresh(1);
        break; }
    case T_VOID: ed_confirm(T_VOID, 0, "Void %s vs %s?", g_ls.p1, g_ls.p2); break;
    case T_PAUSE: ed_choice(T_PAUSE, 0, "Line paused", s_onoff_l, 2, g_ls.paused); break;
    case T_LINEP: case T_PERSON: {
        const LcdPerson *p = person(it->arg);
        s_pnum = it->arg;
        snprintf(s_pname, sizeof s_pname, "%s", p ? p->name : "?");
        go(it->tag == T_LINEP ? S_LINEP : S_PERSON);
        break; }
    case T_FRONT: run("move %d 1", s_pnum); toast("%s is first in line.", s_pname); back(); break;
    case T_OUT: ed_confirm(T_OUT, 0, "Take %s out of the line?", s_pname); break;
    case T_KICK: ed_confirm(T_KICK, 0, "Kick %s?", s_pname); break;
    case T_BAN: ed_choice(T_BAN, 0, "Ban for", s_ban_l, 4, 1); break;
    case T_MUTE: { const LcdPerson *p = person(s_pnum); ed_confirm(T_MUTE, 0, "%s %s?", p && p->muted ? "Unmute" : "Mute", s_pname); break; }
    case T_UNBAN: ed_confirm(T_UNBAN, it->arg, "Unban %s?", g_ls.bans[it->arg].label); break;
    case T_RNAME: ed_text(T_RNAME, 0, "Room name", g_ls.name); break;
    case T_RSIZE: ed_num(T_RSIZE, 0, "Room size (people)", g_ls.max, 2, 16, 1); break;
    case T_STREAK: ed_num(T_STREAK, 0, "Win streak cap (0: none)", g_ls.streak_cap, 0, 20, 1); break;
    case T_SELECT: ed_num(T_SELECT, 0, "Character select time", g_ls.select_secs, 10, 120, 5); break;
    case T_WEBACC: ed_choice(T_WEBACC, 0, "Who may open the web page", s_access_l, 4, access_i(g_ls.web_access)); break;
    case T_TIMEOUT: {
        int cur = 4, i;
        for (i = 0; i < 7; i++) if (s_timeouts_v[i] == s_timeout) cur = i;
        ed_choice(T_TIMEOUT, 0, "Turn the screen off after", s_timeouts_l, 7, cur);
        break; }
    case T_ROTATE: ed_choice(T_ROTATE, 0, "Upside down", s_onoff_l, 2, s_rot == 180); break;
    case T_TOHUB: if (!to_hub(0)) toast("The hub is not running."); break;
    case T_OFF: if (!to_hub(1)) { s_bl = 0; lcd_backlight(0); home(); s_unlocked = 0; s_toast_until = 0; } break;
    case T_RESTART: ed_confirm(T_RESTART, 0, "Restart the server? All drop."); break;
    case T_REBOOT: ed_confirm(T_REBOOT, 0, "Reboot the Pi?"); break;
    case T_POWEROFF: ed_confirm(T_POWEROFF, 0, "Shut the Pi down?"); break;
    }
}

/* ---- drawing the screens, in the game's look: its window background, comic lettering, the front cover's colour
 * bands, rounded rows with a yellow edge on the one picked ---- */
static void chip(int x1, int y, const char *s, uint32_t c)        /* a small label in a pill, ending at x1 */
{
    int w = (int)text_w(s, 12) + 14;
    rbox(x1 - w, y, x1, y + 18, 9, C_INK, c, 1);
    text(x1 - w + 7, y + 1, s, 12, c);
}
static void header(const char *title, uint32_t chip_c, const char *chip_text)
{
    static const uint32_t band[5] = { 0xFACE18, 0x2E963A, 0xCE1C78, 0x2060D6, 0xE22428 };
    int x, y, cw = chip_text ? (int)text_w(chip_text, 12) + 14 : 0;
    fill(0, 0, W, 30, C_PANEL);
    halftone(0, 0, W - 60, 30, mix(C_PANEL, 0, 28, 100), 6, 0, 1);
    for (y = 0; y < 30; y++)                        /* the cover's bands, slanting in from the right */
        for (x = W - 90; x < W; x++) {
            float s = x + 0.6f * y - (W - 66), m;
            if (s < 0) continue;
            m = fmodf(s, 15.0f);
            put(x, y, s < 2.5f || m < 2.0f ? C_WHITE : band[(int)(s / 15.0f) % 5], 255);
        }
    fill(0, 30, W, 32, C_WHITE);
    comic_fit(8, 4, W - 18 - (cw ? cw + 8 : 0), title, 18, C_ACC, 1);
    if (chip_text) chip(W - 6, 6, chip_text, chip_c);
}
static void footer_w(const char *hint, int maxw)
{
    const char *p = hint;
    float x = 6, px = 11;
    fill(0, H - 18, W, H, C_BOT);
    fill(0, H - 18, W, H - 17, C_BOX_EDGE);
    while (text_w(hint, px) > maxw && px > 9) px -= 0.5f;
    while (*p) {                                    /* the keys in yellow, what they do in blue */
        char w[32];
        size_t n = strcspn(p, " ");
        snprintf(w, sizeof w, "%.*s", (int)(n < 31 ? n : 31), p);
        x = text(x, H - 16, w, px, !strncmp(w, "KEY", 3) ? C_ACC : C_DIM);
        for (p += n; *p == ' '; p++) x += text_w(" ", px);
    }
}
static void footer(const char *hint) { footer_w(hint, W - 12); }
#define ROW_H 26
#define LIST_Y 36
#define ROWS ((H - LIST_Y - 18) / ROW_H)
static void draw_list(void)
{
    Frame *fr = &s_stack[s_depth];
    int i, scroll = s_nitems > ROWS, right = W - 6 - (scroll ? 6 : 0);
    if (fr->sel >= s_nitems) fr->sel = s_nitems ? s_nitems - 1 : 0;
    if (fr->sel < fr->top) fr->top = fr->sel;
    if (fr->sel >= fr->top + ROWS) fr->top = fr->sel - ROWS + 1;
    header(s_title, s_unlocked ? C_OK : C_DIM, s_unlocked ? "admin" : "view");
    for (i = 0; i < ROWS && fr->top + i < s_nitems; i++) {
        const Item *it = &s_items[fr->top + i];
        int y = LIST_Y + i * ROW_H, sel = fr->top + i == fr->sel, vw = 0, vr = right - 8 - (it->open ? 10 : 0);
        uint32_t lc = it->color == C_TXT ? (sel ? C_WHITE : C_TXT) : it->color;
        rbox(4, y, right, y + ROW_H - 3, 7, sel ? C_BOX_HOT : C_BOX, sel ? C_ACC : C_BOX_EDGE, sel ? 2 : 1);
        if (it->open) tri(right - 10, y + (ROW_H - 3) / 2, 4, 1, sel ? C_ACC : C_EDGE);
        if (it->value[0]) {
            vw = (int)text_w(it->value, 13);
            if (vw > 92) vw = 92;
            text_fit(vr - vw, y + 4, 92, it->value, 13, it->color == C_TXT ? (sel ? C_ACC : C_DIM) : it->color);
        }
        text_fit(12, y + 2, vr - 18 - vw - (it->lock ? 16 : 0), it->label, 15, lc);
        if (it->lock) {                             /* a small padlock: this row asks for the PIN */
            int lx = vr - vw - 16, ly = y + 5;
            fill(lx + 2, ly, lx + 9, ly + 2, C_DIM); fill(lx + 2, ly, lx + 4, ly + 6, C_DIM); fill(lx + 7, ly, lx + 9, ly + 6, C_DIM);
            fill(lx, ly + 6, lx + 11, ly + 13, C_DIM);
        }
    }
    if (scroll) {
        int track = ROWS * ROW_H - 3, th = track * ROWS / s_nitems, ty = LIST_Y + track * fr->top / s_nitems;
        rbox(W - 8, LIST_Y, W - 3, LIST_Y + track, 2, C_BOX, C_BOX_EDGE, 1);
        rbox(W - 8, ty, W - 3, ty + (th < 10 ? 10 : th), 2, C_ACC, 0, 0);
    }
    footer("KEY1 open  KEY2 back  KEY3 home");
}
static void draw_editor(void)
{
    char b[48];
    int x0 = 10, y0 = 46, x1 = W - 10, y1 = H - 30;
    rbox(x0, y0, x1, y1, 12, C_BOX, C_WHITE, 2);
    {   /* the question, on two lines when long */
        char l1[48];
        int cut = (int)strlen(s_ed.title), mw = x1 - x0 - 24;
        snprintf(l1, sizeof l1, "%s", s_ed.title);
        while (text_w(l1, 14) > mw) {
            while (--cut > 0 && s_ed.title[cut] != ' ') {}
            if (cut <= 0) break;
            l1[cut] = 0;
        }
        if (cut <= 0 || !s_ed.title[cut]) text_fit(x0 + 12, y0 + 8, mw, s_ed.title, 14, C_TXT);
        else { text(x0 + 12, y0 + 6, l1, 14, C_TXT); text_fit(x0 + 12, y0 + 23, mw, s_ed.title + cut + 1, 14, C_TXT); }
    }
    if (s_ed.kind == E_PIN) {
        int i, bx = (W - 4 * 36 + 8) / 2;
        for (i = 0; i < 4; i++) {
            int x = bx + i * 36, done = i < s_ed.val, cur = i == s_ed.val;
            rbox(x, y0 + 40, x + 28, y0 + 74, 6, done ? C_PANEL : C_BOX_HOT, cur ? C_ACC : done ? C_EDGE : C_BOX_EDGE, cur ? 2 : 1);
            if (done) diamond(x + 14, y0 + 57, 6, C_ACC);
        }
        text(x0 + 12, y1 - 30, "joystick: up down left right", 12, C_DIM);
        footer("press: clear   KEY2 cancel");
        return;
    }
    if (s_ed.kind == E_CONFIRM) {
        int bw = (x1 - x0 - 30) / 2, by = y1 - 50, sw = s_ed.min, side;
        for (side = 0; side < 2; side++) {
            int is_yes = side == 0 ? sw : !sw, on = is_yes ? s_ed.val : !s_ed.val;
            int bx = side == 0 ? x0 + 10 : x1 - 10 - bw;
            rbox(bx, by, bx + bw, by + 36, 10, is_yes ? (on ? C_WARN : C_RED) : (on ? C_PANEL_HOT : C_PANEL),
                 on ? C_ACC : (is_yes ? 0xFF9696 : C_EDGE), on ? 2 : 1);
            comic_mid(bx + bw / 2, by + 7, bw - 8, is_yes ? "Yes" : "No", 18, on && !is_yes ? C_ACC : C_WHITE, 1);
        }
        if (sw) comic(x0 + 12, by - 24, "2nd check!", 14, C_ACC, 1);
        footer("< >   KEY1 OK   KEY2 cancel");
        return;
    }
    if (s_ed.kind == E_TEXT) {
        int i, n = (int)strlen(s_ed.text);
        float px = n > 13 ? 15 : 20, x = x0 + 10;
        for (i = 0; i < n; i++) {
            char c[2] = { s_ed.text[i] == ' ' ? '_' : s_ed.text[i], 0 };
            float w = text_w(c, px);
            if (i == s_ed.cur) rbox((int)x - 2, y0 + 34, (int)(x + w) + 3, y0 + 64, 3, C_PANEL_HOT, C_ACC, 1);
            text(x, y0 + 36 + (px < 20 ? 4 : 0), c, px, i == s_ed.cur ? C_ACC : C_WHITE);
            x += w + 1;
        }
        text(x0 + 12, y1 - 46, "up/down: letter   < >: move", 12, C_DIM);
        text(x0 + 12, y1 - 30, "press: delete a letter", 12, C_DIM);
        footer("KEY1 save   KEY2 cancel");
        return;
    }
    {   /* a number or a choice, as the game's option rows: a blue box with yellow arrows */
        const char *shown = s_ed.kind == E_CHOICE ? s_ed.choices[s_ed.val] : (snprintf(b, sizeof b, "%d", s_ed.val), b);
        int bx0 = x0 + 10, bx1 = x1 - 10, by0 = y0 + 44, by1 = y0 + 84;
        rbox(bx0, by0, bx1, by1, 8, C_PANEL_HOT, C_EDGE, 1);
        tri(bx0 + 13, (by0 + by1) / 2, 6, -1, s_ed.val > s_ed.min ? C_ACC : C_BOX_EDGE);
        tri(bx1 - 13, (by0 + by1) / 2, 6, 1, s_ed.val < s_ed.max ? C_ACC : C_BOX_EDGE);
        comic_mid(W / 2, by0 + 8, bx1 - bx0 - 50, shown, text_w(shown, 22) > bx1 - bx0 - 50 ? 16 : 22, C_WHITE, 1);
    }
    footer("< > change   KEY1 save   KEY2 cancel");
}
static void page_dots(void)
{
    int i;
    for (i = 0; i < 3; i++) diamond(W - 38 + i * 12, H - 9, 4, i == s_page ? C_ACC : C_BOX_EDGE);
}
static void stat_box(int x, int w, const char *label, const char *value)
{
    rbox(x, 98, x + w, 144, 8, C_BOX, C_BOX_EDGE, 1);
    text(x + 8, 101, label, 11, C_DIM);
    comic(x + 8, 114, value, 22, C_ACC, 1);
}
static void draw_dash(void)
{
    char ip[40], t[96];
    int i;
    lan_ip(ip, sizeof ip);
    header(g_ls.name[0] ? g_ls.name : "MvC2 room", g_ls.mstate == MS_RUNNING ? C_WARN : g_ls.paused ? C_DIM : g_ls.mstate ? C_ACC : C_OK,
           g_ls.mstate == MS_RUNNING ? "fight!" : g_ls.paused ? "paused" : g_ls.mstate ? "starting" : "room");
    if (s_page == 0) {                              /* the room */
        int bw = (W - 12 - 8) / 3, n = 0;
        if (g_ls.mstate != MS_NONE) {               /* the fighters, 1P over 2P, VS between */
            rbox(6, 38, W - 40, 62, 8, C_BOX, C_RED, 1);
            text(12, 43, "1P", 12, C_WARN);
            text_fit(34, 40, W - 82, g_ls.p1, 16, C_WHITE);
            rbox(40, 68, W - 6, 92, 8, C_BOX, C_PANEL_HOT, 1);
            text(46, 73, "2P", 12, 0x6C8CFF);
            text_fit(68, 70, W - 82, g_ls.p2, 16, C_WHITE);
            comic(8, 66, "VS", 22, C_ACC, 1);
        } else comic_fit(10, 52, W - 20, g_ls.npeople ? "Waiting for a fight" : "Waiting for players", 18, C_WHITE, 1);
        for (i = 0; i < g_ls.npeople; i++) if (g_ls.people[i].line) n++;
        snprintf(t, sizeof t, "%d/%d", g_ls.count, g_ls.max); stat_box(6, bw, "PEOPLE", t);
        snprintf(t, sizeof t, "%d", n); stat_box(10 + bw, bw, "LINE", t);
        snprintf(t, sizeof t, "%u", g_ls.matches); stat_box(14 + 2 * bw, bw, "FIGHTS", t);
        for (i = 0; i < g_ls.npeople; i++)
            if (g_ls.people[i].streak >= 2) {     /* the best streak in the room */
                int j, best = i;
                for (j = 0; j < g_ls.npeople; j++) if (g_ls.people[j].streak > g_ls.people[best].streak) best = j;
                snprintf(t, sizeof t, "%s: %d wins in a row!", g_ls.people[best].name, g_ls.people[best].streak);
                comic_fit(10, 150, W - 20, t, 14, C_ACC, 1);
                break;
            }
        rbox(6, 172, W - 6, 198, 8, C_BOX, C_BOX_EDGE, 1);
        rbox(10, 176, 52, 194, 8, C_RED, 0, 0);
        text(16, 177, "JOIN", 12, C_WHITE);
        text_fit(58, 175, W - 70, g_ls.join[0] ? g_ls.join : ip, 15, C_WHITE);
        snprintf(t, sizeof t, "web page port %d", g_ls.web_port); text(10, 203, t, 11, C_DIM);
    } else if (s_page == 1) {                       /* the people and the line */
        int shown = 0, pos;
        comic(10, 37, "Playing, then the line", 14, C_ACC, 1);
        for (i = 0; i < g_ls.npeople && shown < 8; i++)
            if (g_ls.people[i].playing) {
                int y = 58 + shown * 20;
                rbox(6, y, W - 6, y + 18, 6, C_BOX, C_RED, 1);
                text_fit(30, y + 1, 140, g_ls.people[i].name, 14, C_WHITE);
                text(W - 14 - text_w("playing", 11), y + 3, "playing", 11, C_WARN);
                shown++;
            }
        for (pos = 1; pos <= g_ls.npeople && shown < 8; pos++)
            for (i = 0; i < g_ls.npeople; i++)
                if (g_ls.people[i].line == pos && shown < 8) {
                    int y = 58 + shown * 20;
                    rbox(6, y, W - 6, y + 18, 6, C_BOX, C_BOX_EDGE, 1);
                    snprintf(t, sizeof t, "%d", pos);
                    text(12, y + 2, t, 12, C_ACC);
                    text_fit(30, y + 1, 140, g_ls.people[i].name, 14, C_TXT);
                    if (g_ls.people[i].streak) { snprintf(t, sizeof t, "%d W", g_ls.people[i].streak); text(W - 14 - text_w(t, 11), y + 3, t, 11, C_ACC); }
                    shown++;
                }
        if (!shown) text(14, 60, "(nobody yet)", 15, C_DIM);
    } else {                                        /* the machine */
        long mu = 0, mt = 0, up = uptime_s();
        double cpu = cpu_pct(), mem = mem_pct(&mu, &mt);
        int temp = cpu_temp();
        char ts[40];
        struct statvfs sv;
        snprintf(t, sizeof t, "CPU %.0f%%", cpu < 0 ? 0 : cpu); text(10, 37, t, 15, C_WHITE);
        if (temp >= 0) { snprintf(t, sizeof t, "%d\xB0" "C", temp); text(W - 10 - text_w(t, 15), 37, t, 15, temp >= 75 ? C_WARN : C_DIM); }
        bar(10, 56, W - 20, 10, cpu, cpu >= 90 ? C_WARN : C_ACC);
        snprintf(t, sizeof t, "Memory %.0f%%", mem < 0 ? 0 : mem); text(10, 70, t, 15, C_WHITE);
        if (mt) { snprintf(t, sizeof t, "%ld / %ld MB", mu, mt); text(W - 10 - text_w(t, 12), 72, t, 12, C_DIM); }
        bar(10, 89, W - 20, 10, mem, mem >= 90 ? C_WARN : C_OK);
        if (!statvfs(g_data, &sv) && sv.f_blocks) {
            double used = 100.0 * (double)(sv.f_blocks - sv.f_bavail) / (double)sv.f_blocks;
            snprintf(t, sizeof t, "Disk %.0f%%", used); text(10, 103, t, 15, C_WHITE);
            snprintf(t, sizeof t, "%.1f GB free", (double)sv.f_bavail * sv.f_frsize / 1e9); text(W - 10 - text_w(t, 12), 105, t, 12, C_DIM);
            bar(10, 122, W - 20, 10, used, used >= 90 ? C_WARN : C_PANEL_HOT);
        }
        snprintf(t, sizeof t, "Up %ldd %ldh %ldm", up / 86400, up / 3600 % 24, up / 60 % 60); text(10, 138, t, 15, C_WHITE);
        text(10, 160, "LAN", 13, C_DIM); text_fit(52, 158, W - 60, ip, 16, C_WHITE);
        ts_ip(ts, sizeof ts);
        text(10, 182, "Tailscale", 13, C_DIM); text_fit(80, 180, W - 88, ts[0] ? ts : "-", 16, C_WHITE);
    }
    footer_w("up/down page   KEY1 menu", W - 52);
    page_dots();
}
static void draw_net(void)
{
    char ip[40], ts[40], t[96];
    long up = uptime_s();
    header("Network and about", 0, NULL);
    lan_ip(ip, sizeof ip); ts_ip(ts, sizeof ts);
    text(10, 38, "Players join at", 13, C_DIM); text_fit(10, 54, W - 20, g_ls.join[0] ? g_ls.join : ip, 18, C_TXT);
    text(10, 80, "Tailscale", 13, C_DIM); text_fit(10, 96, W - 20, ts[0] ? ts : "not connected", 18, ts[0] ? C_TXT : C_DIM);
    text(10, 122, "Web page", 13, C_DIM);
    snprintf(t, sizeof t, "http://%s:%d/", ip, g_ls.web_port); text_fit(10, 139, W - 20, t, 13, C_TXT);
    snprintf(t, sizeof t, "from: %s", s_access_l[access_i(g_ls.web_access)]); text_fit(10, 156, W - 20, t, 12, C_DIM);
    snprintf(t, sizeof t, "game port %d (TCP and UDP)", g_ls.port); text(10, 178, t, 12, C_DIM);
    snprintf(t, sizeof t, "Pi up %ldd %ldh %ldm", up / 86400, up / 3600 % 24, up / 60 % 60); text(10, 198, t, 12, C_DIM);
    footer("KEY2 back");
}
static long s_qr_t;
static void draw_qr(void)
{
    char url[160];
    QrCode q;
    int x, y, px, ox, oy;
    header("Web page sign-in", 0, NULL);
    if (!s_qr_t || lcd_now_ms() - s_qr_t > 120000) {   /* a sign-in code works once, for a few minutes: a fresh one every 2 */
        pthread_mutex_lock(&g_ls_lock); g_ls.qr_url[0] = 0; pthread_mutex_unlock(&g_ls_lock);
        lx_lcd_qr_want = 1; lx_poke();
        s_qr_t = lcd_now_ms();
    }
    pthread_mutex_lock(&g_ls_lock); snprintf(url, sizeof url, "%s", g_ls.qr_url); pthread_mutex_unlock(&g_ls_lock);
    if (!url[0] || !qr_encode(url, &q)) {
        text(10, 60, url[0] ? "The link is too long" : "Making a sign-in code...", 15, C_TXT);
        footer("KEY2 back");
        return;
    }
    px = (H - 34 - 18 - 30) / (q.size + 4);
    if (px < 1) px = 1;
    ox = (W - (q.size + 4) * px) / 2; oy = 36;
    fill(ox, oy, ox + (q.size + 4) * px, oy + (q.size + 4) * px, 0xFFFFFF);
    for (y = 0; y < q.size; y++)
        for (x = 0; x < q.size; x++)
            if (q.m[y][x]) fill(ox + (x + 2) * px, oy + (y + 2) * px, ox + (x + 3) * px, oy + (y + 3) * px, 0x000000);
    text_fit(8, oy + (q.size + 4) * px + 3, W - 16, !strcmp(g_ls.web_access, "local") ? "Web page is this Pi only: change it" :
             "Scan: signs a phone in (one use)", 12, !strcmp(g_ls.web_access, "local") ? C_WARN : C_DIM);
    footer("KEY1 new code   KEY2 back");
}
static void draw(void)
{
    int id = s_stack[s_depth].id;
    pthread_mutex_lock(&g_ls_lock);                 /* the room's copy stays still while drawing */
    bg_make();
    memcpy(s_fb, s_bg, sizeof s_fb);
    if (id == S_DASH) draw_dash();
    else if (id == S_NET) draw_net();
    else if (id != S_QR) { build(); draw_list(); }
    if (id != S_QR && s_ed.kind != E_NONE) draw_editor();
    pthread_mutex_unlock(&g_ls_lock);
    if (id == S_QR) draw_qr();
    if (s_toast[0] && lcd_now_ms() < s_toast_until) {   /* over the title bar, in two lines when long */
        char l1[96];
        int n = (int)strlen(s_toast), cut = n;
        snprintf(l1, sizeof l1, "%s", s_toast);
        while (cut > 0 && text_w(l1, 13) > W - 12) {
            while (--cut > 0 && s_toast[cut] != ' ') {}
            if (cut <= 0) { cut = n; break; }
            l1[cut] = 0;
        }
        fill(0, 0, W, 30, C_RED);                     /* a red banner, as the game's announcements */
        halftone(0, 0, W, 30, mix(C_RED, 0, 22, 100), 6, 1, 0);
        fill(0, 30, W, 32, C_ACC);
        if (cut >= n) text_fit(6, 6, W - 12, s_toast, 14, C_WHITE);
        else { text_fit(6, 1, W - 12, l1, 13, C_WHITE); text_fit(6, 15, W - 12, s_toast + cut + 1, 13, C_WHITE); }
    }
}

/* ---- keys ---- */
static void key(unsigned ev)
{
    int id = s_stack[s_depth].id;
    Frame *fr = &s_stack[s_depth];
    if (ev & B_K3) {                                /* home, admin locked; on the locked dashboard: the screen off */
        if (s_depth == 0 && s_ed.kind == E_NONE && !s_unlocked) {   /* the hub when there is one, else dark */
            if (!to_hub(0)) { s_bl = 0; lcd_backlight(0); s_toast_until = 0; }
            return;
        }
        if (s_unlocked) toast("Admin locked.");
        home(); s_unlocked = 0; s_has_pending = 0;
        return;
    }
    if (s_ed.kind != E_NONE) {
        if (ev & B_K2) { s_ed.kind = E_NONE; s_has_pending = 0; return; }
        if (s_ed.kind == E_PIN) {
            if (ev & B_PRESS) { s_ed.val = 0; return; }
            if (ev & B_UP) pin_digit('U');
            else if (ev & B_DOWN) pin_digit('D');
            else if (ev & B_LEFT) pin_digit('L');
            else if (ev & B_RIGHT) pin_digit('R');
            return;
        }
        if (s_ed.kind == E_TEXT) {
            int n = (int)strlen(s_ed.text), ci;
            const char *p = strchr(s_chars, s_ed.text[s_ed.cur]);
            ci = p ? (int)(p - s_chars) : 0;
            if (ev & (B_UP | B_DOWN)) {
                int nc = (int)sizeof s_chars - 1;
                ci = (ci + ((ev & B_UP) ? nc - 1 : 1)) % nc;
                s_ed.text[s_ed.cur] = s_chars[ci];
            }
            if ((ev & B_LEFT) && s_ed.cur > 0) s_ed.cur--;
            if (ev & B_RIGHT) { if (s_ed.cur < n - 1) s_ed.cur++; else if (n < TEXT_MAX) { s_ed.text[n] = s_ed.text[n - 1] == ' ' ? 'A' : ' '; s_ed.text[n + 1] = 0; s_ed.cur = n; } }
            if ((ev & B_PRESS) && n > 1) { memmove(s_ed.text + s_ed.cur, s_ed.text + s_ed.cur + 1, (size_t)(n - s_ed.cur)); if (s_ed.cur >= n - 1) s_ed.cur = n - 2; }
            if (ev & B_K1) {
                int e = (int)strlen(s_ed.text);
                while (e > 0 && s_ed.text[e - 1] == ' ') s_ed.text[--e] = 0;
                if (e) ed_done();
            }
            return;
        }
        if (s_ed.kind == E_CONFIRM) {
            if (ev & (B_LEFT | B_UP)) s_ed.val = s_ed.min ? 1 : 0;
            if (ev & (B_RIGHT | B_DOWN)) s_ed.val = s_ed.min ? 0 : 1;
            if (ev & (B_PRESS | B_K1)) ed_done();
            return;
        }
        if (ev & (B_RIGHT | B_UP)) s_ed.val = s_ed.val + s_ed.step > s_ed.max ? s_ed.max : s_ed.val + s_ed.step;
        if (ev & (B_LEFT | B_DOWN)) s_ed.val = s_ed.val - s_ed.step < s_ed.min ? s_ed.min : s_ed.val - s_ed.step;
        if (ev & (B_PRESS | B_K1)) ed_done();
        return;
    }
    if (ev & B_K1) ev |= B_PRESS;
    if (id == S_DASH) {
        if (ev & B_UP) s_page = (s_page + 2) % 3;
        if (ev & B_DOWN) s_page = (s_page + 1) % 3;
        if (ev & B_PRESS) go(S_MAIN);
        return;
    }
    if (ev & B_K2) { back(); return; }
    if (id == S_NET) return;
    if (id == S_QR) { if (ev & B_PRESS) s_qr_t = 0; return; }
    pthread_mutex_lock(&g_ls_lock);
    build();
    if ((ev & B_UP) && s_nitems) fr->sel = (fr->sel + s_nitems - 1) % s_nitems;
    if ((ev & B_DOWN) && s_nitems) fr->sel = (fr->sel + 1) % s_nitems;
    if ((ev & B_PRESS) && fr->sel < s_nitems) { Item it = s_items[fr->sel]; pthread_mutex_unlock(&g_ls_lock); pick(&it); return; }
    pthread_mutex_unlock(&g_ls_lock);
}

/* the screen is idle (another server may take it back without asking): dark, or on the dashboard with no prompt */
static int lcd_idle(void) { return !s_bl || (s_depth == 0 && s_ed.kind == E_NONE); }

/* a test hook, as the Halo 2 server's: lcd_input.txt in the data folder holds key names (k1 k2 k3 up down left right
 * press, shot); one is pressed each tick (the file is removed when read), and shot saves the screen as
 * lcd_shot<N>.ppm in the data folder */
static char s_inj[64][8];
static int s_inj_n, s_inj_at, s_shot_n;
static void shot(void)
{
    char path[620];
    FILE *f;
    int i;
    snprintf(path, sizeof path, "%s/lcd_shot%d.ppm", g_data, ++s_shot_n);
    if ((f = fopen(path, "wb")) == NULL) return;
    fprintf(f, "P6\n%d %d\n255\n", W, H);
    for (i = 0; i < W * H; i++) {
        uint16_t c = s_fb[i];
        fputc((c >> 8) & 0xF8, f); fputc((c >> 3) & 0xFC, f); fputc((c << 3) & 0xF8, f);
    }
    fclose(f);
}
static unsigned injected(void)
{
    static const char *const names[] = { "k1", "k2", "k3", "up", "down", "left", "right", "press" };
    char path[620];
    int i;
    if (s_inj_at >= s_inj_n) {
        FILE *f;
        snprintf(path, sizeof path, "%s/lcd_input.txt", g_data);
        if (!(f = fopen(path, "r"))) return 0;
        s_inj_n = s_inj_at = 0;
        while (s_inj_n < 64 && fscanf(f, "%7s", s_inj[s_inj_n]) == 1) s_inj_n++;
        fclose(f);
        remove(path);
        if (!s_inj_n) return 0;
    }
    {
        const char *k = s_inj[s_inj_at++];
        if (!strcmp(k, "shot")) { draw(); if (lcd_hub_holding()) lcd_flush(s_fb); shot(); return 0; }
        for (i = 0; i < 8; i++) if (!strcmp(k, names[i])) { lcd_hub_touch(); return 1u << i; }   /* as a real key: a hub's visit stays */
    }
    return 0;
}

static void *lcd_thread(void *arg)
{
    unsigned was = 0;
    long last_key = lcd_now_ms(), next_draw = 0, rep_at[8] = { 0 }, taken = 0;
    int dirty = 1, i, held = 0;
    (void)arg;
    s_stack[0].id = S_DASH;
    for (;;) {
        unsigned k, ev, inj;
        long t = lcd_now_ms();
        struct timespec tick = { 0, 40000000 };   /* 25 key checks a second */
        if (!lcd_hub_poll(s_rot)) {             /* another server has the screen: wait */
            if (held) { held = 0; home(); s_unlocked = 0; s_has_pending = 0; }
            inj = injected();                   /* the test hook still works, for a shot */
            (void)inj;
            tick.tv_nsec = 25000000;              /* a hand-off here is served within 25 ms */
            nanosleep(&tick, NULL);
            continue;
        }
        if (!held || lcd_hub_taken_ms() != taken) {   /* just took it: the dashboard, lit */
            held = 1; taken = lcd_hub_taken_ms();
            home(); s_unlocked = 0; s_bl = 1; lcd_backlight(1); last_key = t; dirty = 1; was = lcd_keys();
        }
        k = lcd_keys();
        inj = injected();
        ev = (k & ~was) | inj;
        for (i = 3; i < 7; i++) {               /* the joystick's four ways repeat when held */
            unsigned b = 1u << i;
            if (!(k & b)) continue;
            if (!(was & b)) { rep_at[i] = t + 450; continue; }
            if (t >= rep_at[i]) { ev |= b; rep_at[i] = t + 110; }
        }
        was = k;
        if (ev) {
            last_key = t;
            if (!s_bl) { s_bl = 1; lcd_backlight(1); dirty = 1; ev = 0; }   /* a key that wakes the screen does nothing else */
        } else if (s_bl && s_timeout > 0 && t - last_key >= (long)s_timeout * 1000) {
            if (!to_hub(1)) { s_bl = 0; lcd_backlight(0); home(); s_unlocked = 0; s_toast_until = 0; }   /* the hub, asleep */
        }
        if (ev) { key(ev); dirty = 1; }
        if (!lcd_hub_holding()) continue;      /* the key handed the screen to another server */
        if (t - last_key > 90000 && (s_depth > 0 || s_ed.kind != E_NONE)) { home(); s_has_pending = 0; dirty = 1; }
        if (s_bl && (dirty || t >= next_draw)) {
            draw(); lcd_flush(s_fb);
            dirty = 0;
            next_draw = t + (s_stack[s_depth].id == S_DASH ? 2000 : 1000);
        }
        nanosleep(&tick, NULL);
    }
    return NULL;
}

/* ---- from the server's loop ---- */
static void lx_lcd_snapshot(void)
{
    int i, n = 0;
    pthread_mutex_lock(&g_ls_lock);
    snprintf(g_ls.name, sizeof g_ls.name, "%s", S.name);
    g_ls.count = room_count(); g_ls.max = S.max_players; g_ls.paused = S.paused; g_ls.streak_cap = S.streak_cap;
    g_ls.select_secs = S.select_secs; g_ls.web_port = S.web_port; g_ls.port = S.port; g_ls.matches = S.match_seq;
    snprintf(g_ls.web_access, sizeof g_ls.web_access, "%s", S.web_access);
    lx_join_address(g_ls.join, sizeof g_ls.join);
    g_ls.mstate = g_m.state;
    snprintf(g_ls.p1, sizeof g_ls.p1, "%s", g_m.state != MS_NONE ? g_m.name[0] : "");
    snprintf(g_ls.p2, sizeof g_ls.p2, "%s", g_m.state != MS_NONE ? g_m.name[1] : "");
    for (i = 0; i < MAX_CONN && n < (int)(sizeof g_ls.people / sizeof g_ls.people[0]); i++) {
        Client *c = &g_c[i];
        LcdPerson *p;
        if (!c->used || !c->num || c->closing) continue;
        p = &g_ls.people[n++];
        p->num = c->num; p->streak = c->streak; p->muted = c->muted; p->ping = c->ping_ms;
        p->playing = in_match(c->num); p->champ = g_champ == c->num; p->line = line_pos(c->num) + 1;
        snprintf(p->name, sizeof p->name, "%s", c->name);
    }
    g_ls.npeople = n;
    for (i = 0, n = 0; i < g_nbans && n < 32; i++, n++) {
        snprintf(g_ls.bans[n].key, sizeof g_ls.bans[n].key, "%s", g_bans[i].install[0] ? g_bans[i].install : g_bans[i].ip);
        snprintf(g_ls.bans[n].label, sizeof g_ls.bans[n].label, "%s", g_bans[i].name[0] ? g_bans[i].name : g_bans[i].ip);
    }
    g_ls.nbans = n;
    g_ls.ready = 1;
    pthread_mutex_unlock(&g_ls_lock);
}

/* Each pass of the server's loop: starts the screen once (when it is on), then keeps its copy of the room fresh. */
static void lx_lcd_tick(void)
{
    static int tried;
    static long long last;
    long long t = now_ms();
    if (!tried) {
        const char *e = getenv("MVC2_LCD");
        pthread_t th;
        tried = 1;
        if (e && *e ? e[0] == '0' : !lcd_ini_int("enabled", 0)) return;
        s_rot = lcd_ini_int("rotate", 0) == 180 ? 180 : 0;
        s_timeout = lcd_ini_int("timeout", 300);
        lx_lcd_snapshot();
        if (!lcd_hub_start("mvc2", "MvC2 room", lcd_idle)) {
            logf_("LCD: another MvC2 server on this machine has the hub; this one leaves the screen alone");
            return;
        }
        if (pthread_create(&th, NULL, lcd_thread, NULL) != 0) { logf_("LCD: no thread"); return; }
        pthread_detach(th);
        lx_lcd_on = 1;
        logf_("LCD: the Waveshare 1.3inch LCD HAT's screens are on (KEY1 menu, KEY2 back, KEY3 home%s); the hub shares it with the other servers here",
              s_rot ? ", turned 180 degrees" : "");
    }
    if (!lx_lcd_on) return;
    if (lx_lcd_qr_want) {                       /* a one-time sign-in link for the QR screen */
        char key[25], ip[64], url[160];
        lx_lcd_qr_want = 0;
        lx_lan_ip(ip, sizeof ip);
        web_code_new(key);
        snprintf(url, sizeof url, "http://%s:%d/k/%s", ip, S.web_port, key);
        pthread_mutex_lock(&g_ls_lock); snprintf(g_ls.qr_url, sizeof g_ls.qr_url, "%s", url); pthread_mutex_unlock(&g_ls_lock);
    }
    if (t - last < 500) return;
    last = t;
    lx_lcd_snapshot();
}
