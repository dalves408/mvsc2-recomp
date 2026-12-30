/* mvc2_panel.c -- the room panel: the right side of the game window while in a lobby room (docs/LOBBY.md, "The game
 * window"), like watching a stream: the game on the left, the room on the right, nothing drawn over the game.
 *
 * A child window of the game's window, on a thread of its own, drawn with the GDI look of the F1 menu (mvc2_ui.c).
 * The toolkit leaves it the window's right strip (gpu_present_set_reserve_right, patch 0039) and fits the 4:3 game into
 * the rest: in a 16:9 window the panel takes the bars beside the game, so the game keeps its size; a narrower window
 * shrinks the game. Top to bottom: the room, now playing, Ready / Leave line, the line, the chat and its text box.
 *
 * F2 hides or shows it (settings.ini [lobby] panel); hidden, the game takes the whole window and the taskbar button
 * flashes when it is this player's turn next or a message comes. T (or a click in the box) types into chat: the
 * keyboard goes to the box, and the pads are held at nothing (mvc2_panel_typing, the pad hook) so typing never moves
 * a fighter. Enter sends, Esc goes back to the game.
 *
 * Chat with only a controller (the letter dial, after NHL Hitz Pro's lobby): Back opens it when this game is not
 * playing in the match (watching, or waiting in the room). The d-pad or stick points at one of 8 slices of 4 letters,
 * and A, B, X, Y type the letter drawn where that button sits; LB (the Xbox's Black) deletes (held: again and again),
 * RB (White) adds a space, LT switches capitals, RT takes the suggested word, Start sends, Back closes it. The pads do nothing in the
 * game while it is open (mvc2_panel_pad, from the pad hook).
 *
 * Android (docs/PORTS.md, "The room on a phone"): held upright, the game is on top, the panel under it and the touch
 * controls at the foot, on the panel's own page (s_strip); while the phone's keyboard is up the window is what is above
 * it, and game and panel share that. A panel wider than high has two columns: the room at the left, the chat at the right.
 */
#include <windows.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <math.h>
#include <stdlib.h>
#include <ctype.h>
#include "mvc2_ui.h"
#include "mvc2_room.h"
#include "video/gpu_present.h"
#include "../lobby/lobby_qr.c"      /* the QR code encoder the server's tray uses: the phone chat link */

extern HWND xbox_fb_window(void);
extern const char *mvc2_data_dir(void);
/* The panel lives in the lobby process (the room's window, mvc2_room.c); in the game beside it these calls go there. */
extern int  mvc2_room_role(void);                 /* 1 the lobby, 2 a game in its window */
extern HWND mvc2_room_frame_hwnd(void);
extern int  mvc2_room_game_pad(uint32_t b, int playing);
extern int  mvc2_room_game_typing(void);
extern void mvc2_room_game_key(char k);
#define IN_GAME() (mvc2_room_role() == 2)

#define ADMIN_NAME RGB(255, 64, 64)     /* the operator's chat lines (RoomChat.admin) */
#define ADMIN_TEXT RGB(255, 150, 150)
#define ID_EDIT  101
#define MIN_W    300
#define MAX_W    560

void mvc2_panel_toggle(void);
static HWND s_parent, s_wnd, s_edit;
static WNDPROC s_edit_proc;
static volatile LONG s_shown = 1, s_typing, s_want_focus, s_want_game;
static int s_w;                         /* the panel's width now, 0 hidden */
static RoomView s_v;                    /* the room as last drawn */
static uint32_t s_seq_drawn = ~0u, s_chat_drawn = ~0u;
static UiFonts s_f;
static float s_scale;
static RECT s_btn;                      /* Ready / Leave line */
static RECT s_phone_btn, s_qr_box;      /* Chat on your phone, and its QR code (over the chat) */
static int  s_phone_show, s_hover_phone;
extern int mvc2_phone_open(void);       /* mvc2_phone.c: the page's server, a new code */
extern int mvc2_phone_url(char *out, size_t n);
extern int mvc2_fw_state(void);         /* mvc2_firewall.c: 1, the game's rule is there */
extern void mvc2_fw_check(void);
static HBRUSH s_edit_bg;
static int s_hover_btn;
static int s_two, s_strip;              /* Android: two columns; the foot left to the touch controls */
static RECT s_send, s_close, s_hide;    /* Android: buttons for what the keys do elsewhere */
#ifdef __ANDROID__
extern int port_window_typing(void), port_window_tall(void), port_window_strip(void), port_touch_shown(void);
extern void port_edit_hint(HWND h, const char *t);
static int by_touch(void) { return port_touch_shown() || s_typing; }
#else
static int by_touch(void) { return 0; }
#endif

/* the letter dial */
#define PAD_UP 0x1u
#define PAD_DOWN 0x2u
#define PAD_LEFT 0x4u
#define PAD_RIGHT 0x8u
#define PAD_A 0x10u
#define PAD_B 0x20u
#define PAD_BLACK 0x40u
#define PAD_LT 0x80u
#define PAD_X 0x100u
#define PAD_Y 0x200u
#define PAD_WHITE 0x400u
#define PAD_RT 0x800u
#define PAD_BACK 0x4000u
#define PAD_START 0x8000u
#define DIAL_MAX 200
static const char *const DIAL[8] = { "abcd", "efgh", "ijkl", "mnop", "qrst", "uvwx", "yz.,", "?!'-" };
static const char *const WORDS[] = {   /* the more common first */
    "gg", "good", "game", "nice", "the", "you", "that", "this", "what", "wow", "lol", "haha", "yes", "yeah", "no",
    "not", "now", "next", "rematch", "ready", "again", "one", "more", "thanks", "sorry", "close", "clutch", "comeback",
    "combo", "combos", "infinite", "reset", "assist", "assists", "team", "teams", "pick", "picks", "point", "anchor",
    "magneto", "storm", "sentinel", "cable", "strider", "doom", "cyclops", "psylocke", "spiral", "captain", "commando",
    "wolverine", "hyper", "super", "snapback", "chip", "guard", "block", "blocked", "punish", "punished", "lag",
    "laggy", "rollback", "beam", "beams", "rushdown", "zoning", "keepaway", "tag", "happy", "birthday", "hello", "hey",
    "hi", "how", "here", "have", "with", "was", "are", "who", "win", "won", "wins", "lost", "lose", "beat", "best",
    "fast", "fun", "funny", "really", "well", "luck", "lucky", "later", "brb", "bye", "let's", "go", "great",
    "amazing", "awesome", "insane", "crazy", "sick", "clean", "dirty", "cheap", "broken", "streak", "line", "turn",
    "my", "me", "and", "but", "for", "from", "of", "to", "in", "is", "it", "be", "so", "too", "very", "why", "when",
    "where", "all", "any", "some", "sure", "cool", "okay", "ok", "can", "can't", "don't", "it's", "i'm", "that's",
};
static CRITICAL_SECTION s_dlock;
static volatile LONG s_back;              /* solo play: Back is held (1), or was, with X or Y (2) */
static volatile LONG s_dial, s_drelease;  /* open; closed but buttons still held (kept from the game) */
static char s_dtext[DIAL_MAX + 1];
static int s_dslice = -1, s_dcaps;
static uint32_t s_dprev;
static DWORD s_drep;
static int s_dtest;                       /* MVC2_PANEL_DIAL_TEST: the slice stays where the test put it */

int mvc2_panel_typing(void) { return IN_GAME() ? mvc2_room_game_typing() : (s_typing || s_dial || s_drelease || s_back); }
int mvc2_panel_width_now(void) { return s_wnd && IsWindowVisible(s_wnd) ? s_w : 0; }
int mvc2_panel_hidden(void) { return s_wnd && !s_shown; }

/* The suggested word for what is being typed (or NULL). */
static const char *dial_word(const char *text)
{
    const char *w = strrchr(text, ' ');
    size_t n, i, k;
    w = w ? w + 1 : text;
    n = strlen(w);
    if (!n) return NULL;
    for (i = 0; i < sizeof WORDS / sizeof WORDS[0]; i++) {
        if (strlen(WORDS[i]) <= n) continue;
        for (k = 0; k < n && tolower((unsigned char)w[k]) == WORDS[i][k]; k++) {}
        if (k == n) return WORDS[i];
    }
    return NULL;
}

static void dial_put(const char *t)
{
    size_t n = strlen(s_dtext), m = strlen(t);
    if (n + m <= DIAL_MAX) memcpy(s_dtext + n, t, m + 1);
}

static int line_pos(const RoomView *v);
static const RoomPerson *person(const RoomView *v, int num);

/* From the pad hook, every frame: b the pads' buttons (the game's bits, all pads together). 1: the pads must do
 * nothing in the game this frame. */
int mvc2_panel_pad(uint32_t b, int playing)
{
    uint32_t press = b & ~s_dprev;
    int changed = 0, slice = -1;
    if (IN_GAME()) return mvc2_room_game_pad(b, playing);
    s_dprev = b;
    if (!s_wnd) return 0;
    {   /* the prompts follow the device in use (the game tells which with the pads: mvc2_room.c 'p') */
        static int last = -1;
        int st = mvc2_prompt_style() * 8 + mvc2_prompt_pad_style() + 64 * mvc2_room_solo();
        if (st != last) { last = st; InvalidateRect(s_wnd, NULL, FALSE); }
    }
    if (!s_dial) {
        if (s_drelease) { if (!(b & 0xFFFFu)) InterlockedExchange(&s_drelease, 0); return 1; }
        /* Solo play: X and Y are the game's, in its menus and fights. With Back held they are the room's (the game gets
         * nothing meanwhile); Back alone, let go within half a second, is the chat. Elsewhere (the winner's screen, the
         * board, a match being watched) there is no game to play: X and Y by themselves, Back at once. */
        int solo = mvc2_room_solo();
        static DWORD back_t;
        if (s_back && (playing || s_typing)) InterlockedExchange(&s_back, 0);
        if (solo && !s_back && (press & PAD_BACK) && !playing && !s_typing) { back_t = GetTickCount(); InterlockedExchange(&s_back, 1); return 1; }
        if (s_back && !(b & PAD_BACK)) {
            int tap = s_back == 1 && GetTickCount() - back_t < 500;
            InterlockedExchange(&s_back, 0);
            if (!tap) { InterlockedExchange(&s_drelease, 1); return 1; }
            press |= PAD_BACK;                                /* the chat, below */
            solo = 0;
        }
        if ((press & (PAD_X | PAD_Y)) && !playing && !s_typing && (s_back || !solo)) {
            /* Y: into the line; X: out of it. Not for the two players of the match (the button is off then too). The
             * press stays the panel's until let go, so the game does not take it as well. */
            const RoomPerson *me = person(&s_v, s_v.you);
            int pos = line_pos(&s_v), mine = 0;
            if (me && strchr(me->flags, 'W')) {              /* the winner: X leaves the queue, Y plays on at once */
                if (press & PAD_X) { mvc2_room_ready(0); mine = 1; }
                else if (s_v.choosing) { mvc2_room_ready(1); mine = 1; }
            } else if (!(me && strchr(me->flags, 'P'))) {
                if ((press & PAD_Y) && !pos) { mvc2_room_ready(1); mine = 1; }
                else if ((press & PAD_X) && pos) { mvc2_room_ready(0); mine = 1; }
            }
            if (s_back) { InterlockedExchange(&s_back, 2); return 1; }
            if (mine) { InterlockedExchange(&s_drelease, 1); return 1; }
        }
        if (s_back) return 1;
        if (!(press & PAD_BACK) || playing || s_typing) return 0;
        EnterCriticalSection(&s_dlock);
        s_dslice = -1;
        LeaveCriticalSection(&s_dlock);
        if (!s_shown) InterlockedExchange(&s_shown, 1);
        InterlockedExchange(&s_dial, 1);
        InvalidateRect(s_wnd, NULL, FALSE);
        return 1;
    }
    if (playing || (press & PAD_BACK)) {                     /* closed (or this game starts playing) */
        InterlockedExchange(&s_dial, 0);
        InterlockedExchange(&s_drelease, 1);
        InvalidateRect(s_wnd, NULL, FALSE);
        return 1;
    }
    if (b & (PAD_UP | PAD_DOWN | PAD_LEFT | PAD_RIGHT)) {
        int u = b & PAD_UP, d = b & PAD_DOWN, l = b & PAD_LEFT, r = b & PAD_RIGHT;
        slice = u ? (r ? 1 : l ? 7 : 0) : d ? (r ? 3 : l ? 5 : 4) : r ? 2 : 6;
    }
    EnterCriticalSection(&s_dlock);
    if (s_dtest) slice = s_dslice;
    if (slice != s_dslice) { s_dslice = slice; changed = 1; }
    if ((press & (PAD_A | PAD_B | PAD_X | PAD_Y)) && slice >= 0) {
        int k = press & PAD_A ? 0 : press & PAD_B ? 1 : press & PAD_X ? 2 : 3;
        char c[2] = { DIAL[slice][k], 0 };
        if (s_dcaps && c[0] >= 'a' && c[0] <= 'z') c[0] = (char)(c[0] - 32);
        dial_put(c);
        changed = 1;
    }
    if (press & PAD_BLACK) { size_t n = strlen(s_dtext); if (n) s_dtext[n - 1] = 0; s_drep = GetTickCount() + 400; changed = 1; }
    else if ((b & PAD_BLACK) && (LONG)(GetTickCount() - s_drep) >= 0) {   /* LB held: deletes again and again */
        size_t n = strlen(s_dtext); if (n) s_dtext[n - 1] = 0; s_drep = GetTickCount() + 70; changed = 1;
    }
    if (press & PAD_WHITE) { dial_put(" "); changed = 1; }                  /* RB: a space */
    if (press & PAD_LT) { s_dcaps ^= 1; changed = 1; }
    if (press & PAD_RT) {
        const char *w = dial_word(s_dtext);
        if (w) {
            char *cur = strrchr(s_dtext, ' '), t[64];
            int cap;
            cur = cur ? cur + 1 : s_dtext;
            cap = cur[0] >= 'A' && cur[0] <= 'Z';
            snprintf(t, sizeof t, "%s ", w);
            if (cap && t[0] >= 'a' && t[0] <= 'z') t[0] = (char)(t[0] - 32);
            *cur = 0;
            dial_put(t);
            changed = 1;
        }
    }
    if (press & PAD_START) {
        char t[DIAL_MAX + 1];
        snprintf(t, sizeof t, "%s", s_dtext);
        s_dtext[0] = 0;
        changed = 1;
        LeaveCriticalSection(&s_dlock);
        { char *e = t + strlen(t); while (e > t && e[-1] == ' ') *--e = 0; }
        if (t[0]) mvc2_room_chat(t);
        EnterCriticalSection(&s_dlock);
    }
    LeaveCriticalSection(&s_dlock);
    if (changed) InvalidateRect(s_wnd, NULL, FALSE);
    return 1;
}

/* The dial in a square of side d at (x, y), and the keys under it. */
static void draw_dial(HDC dc, int x, int y, int d)
{
    static const COLORREF XBC[4] = { RGB(64, 176, 72), RGB(214, 52, 52), RGB(44, 112, 226), RGB(236, 196, 28) };
    static const COLORREF PSC[4] = { RGB(84, 140, 214), RGB(224, 72, 72), RGB(214, 76, 196), RGB(40, 180, 140) };
    static const COLORREF NIC[4] = { RGB(90, 96, 120), RGB(90, 96, 120), RGB(90, 96, 120), RGB(90, 96, 120) };
    int pst = mvc2_prompt_pad_style();
    const COLORREF *KEYC = pst == PR_PS4 || pst == PR_PS5 ? PSC : pst == PR_NINTENDO || pst == PR_RETRO ? NIC : XBC;   /* by the pad's colours */
    static const int DX[4] = { 0, 1, -1, 0 }, DY[4] = { 1, 0, 0, -1 };    /* A bottom, B right, X left, Y top */
    const double PI = 3.14159265358979;
    double cx = x + d / 2.0, cy = y + d / 2.0, R = d / 2.0 - 2, r0 = d * 0.15;
    int i, k, sel, caps;
    HPEN pen = CreatePen(PS_SOLID, 1, UI_BOX_EDGE), op = (HPEN)SelectObject(dc, pen);
    HFONT of = (HFONT)SelectObject(dc, s_f.body);
    EnterCriticalSection(&s_dlock);
    sel = s_dslice; caps = s_dcaps;
    LeaveCriticalSection(&s_dlock);
    SetBkMode(dc, TRANSPARENT);
    for (i = 0; i < 8; i++) {
        POINT p[21];
        double a0 = (-90 + i * 45 - 22.5) * PI / 180, a1 = a0 + 45 * PI / 180;
        HBRUSH br = CreateSolidBrush(i == sel ? UI_YELLOW : i % 2 ? UI_PANEL : UI_BOX_HOT), ob;
        int n = 0;
        for (k = 0; k <= 16; k++) { double a = a0 + (a1 - a0) * k / 16; p[n].x = (LONG)(cx + R * cos(a)); p[n++].y = (LONG)(cy + R * sin(a)); }
        for (k = 0; k <= 3; k++) { double a = a1 - (a1 - a0) * k / 3; p[n].x = (LONG)(cx + r0 * cos(a)); p[n++].y = (LONG)(cy + r0 * sin(a)); }
        ob = (HBRUSH)SelectObject(dc, br);
        Polygon(dc, p, n);
        SelectObject(dc, ob);
        DeleteObject(br);
    }
    {
        HBRUSH br = CreateSolidBrush(UI_BOX), ob = (HBRUSH)SelectObject(dc, br);
        Ellipse(dc, (int)(cx - r0 + 3), (int)(cy - r0 + 3), (int)(cx + r0 - 3), (int)(cy + r0 - 3));
        SelectObject(dc, ob); DeleteObject(br);
    }
    for (i = 0; i < 8; i++) {
        double a = (-90 + i * 45) * PI / 180, mx = cx + R * 0.64 * cos(a), my = cy + R * 0.64 * sin(a);
        double off = (i == sel ? 0.17 : 0.12) * R;
        for (k = 0; k < 4; k++) {
            char t[2] = { DIAL[i][k], 0 };
            int q = (ui_face_swap & 1) && k < 2 ? k ^ 1 : (ui_face_swap & 2) && k >= 2 ? 5 - k : k;   /* where its button is */
            if (pst == PR_RETRO) q ^= 1;             /* A right, B bottom, X top, Y left */
            int lx = (int)(mx + DX[q] * off), ly = (int)(my + DY[q] * off), rr = (int)(R * 0.085);
            RECT r = { lx - rr - 4, ly - rr - 4, lx + rr + 4, ly + rr + 4 };
            if (caps && t[0] >= 'a' && t[0] <= 'z') t[0] = (char)(t[0] - 32);
            if (i == sel) {
                HBRUSH br = CreateSolidBrush(KEYC[q]), ob = (HBRUSH)SelectObject(dc, br);
                HPEN np = (HPEN)SelectObject(dc, GetStockObject(NULL_PEN));
                Ellipse(dc, lx - rr - 2, ly - rr - 2, lx + rr + 3, ly + rr + 3);
                SelectObject(dc, np); SelectObject(dc, ob); DeleteObject(br);
                SetTextColor(dc, q == 3 && KEYC == XBC ? UI_BOX : UI_WHITE);
            } else
                SetTextColor(dc, i % 2 ? UI_WHITE : UI_TEXT);
            ui_drawtext(dc, t, 1, &r, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
        }
    }
    SelectObject(dc, of);
    SelectObject(dc, op);
    DeleteObject(pen);
}

static void ini_path(char *out, size_t n) { snprintf(out, n, "%s\\settings.ini", mvc2_data_dir()); }

static int line_pos(const RoomView *v)
{
    int i;
    for (i = 0; i < v->nline; i++) if (v->line[i] == v->you) return i + 1;
    return 0;
}
static const RoomPerson *person(const RoomView *v, int num)
{
    int i;
    for (i = 0; i < v->npeople; i++) if (v->people[i].num == num) return &v->people[i];
    return NULL;
}
static const char *name_of(const RoomView *v, int num) { const RoomPerson *p = person(v, num); return p ? p->name : "?"; }

/* The panel's width for a client area cw x ch: the bars a 4:3 game leaves, at least MIN_W. */
static int panel_width(int cw, int ch)
{
    int bars = cw - ch * 4 / 3, w = bars;
    if (w < MIN_W) w = MIN_W;
    if (w > MAX_W) w = MAX_W;
    if (cw - w < 320) w = cw / 3;       /* a tiny window: the game keeps most of it */
    return w;
}

#ifdef __ANDROID__
/* The window c between the game and the panel. */
static void share_out(const RECT *c, int shown, RECT *game, RECT *panel)
{
    int W = c->right, H = c->bottom;
    *game = *c; *panel = *c;
    if (!shown) { SetRectEmpty(panel); return; }
    if (port_window_tall()) {
        int gh = W * 3 / 4, least = W * (port_window_typing() ? 24 : 41) / 100, strip = port_window_strip();
        if (gh > H - strip - least) gh = H - strip - least;
        if (gh < H / 4) gh = H / 4;
        game->bottom = panel->top = gh;
    } else {
        int gw = W - panel_width(W, H);
        if (port_window_typing()) { gw = H * 4 / 3; if (gw > W / 2) gw = W / 2; }
        game->right = panel->left = gw;
    }
}
#endif
/* The game's part of the window (mvc2_room.c). */
void mvc2_panel_game_rect(RECT *c)
{
#ifdef __ANDROID__
    RECT all = *c, p;
    share_out(&all, s_wnd && IsWindowVisible(s_wnd), c, &p);
#else
    c->right -= mvc2_panel_width_now();
#endif
}
/* The chat box's frame in a panel w x h. */
static void box_rect(int w, int h, RECT *r)
{
    int pad = ui_px(&s_f, 14);
#ifdef __ANDROID__
    int foot = ui_px(&s_f, by_touch() ? 12 : 30);
    r->left = (s_two ? w * 42 / 100 + pad / 2 : pad) - ui_px(&s_f, 4);
    r->right = w - pad + ui_px(&s_f, 4) - (s_typing ? ui_px(&s_f, 92) : 0);
    r->bottom = h - s_strip - foot; r->top = r->bottom - ui_px(&s_f, 44);
#else
    r->left = pad - ui_px(&s_f, 4); r->top = h - ui_px(&s_f, 68); r->right = w - pad + ui_px(&s_f, 4); r->bottom = h - ui_px(&s_f, 30);
#endif
}
#ifdef __ANDROID__
static void layout(void)
{
    RECT c, g, p, r, b;
    int pw, ph, strip, two;
    float sc;
    if (!s_parent || !s_wnd || !GetClientRect(s_parent, &c)) return;
    share_out(&c, s_shown, &g, &p);
    pw = p.right - p.left; ph = p.bottom - p.top;
    s_w = pw;
    if (pw > 0 && ph > 0) {
        strip = port_window_tall() ? port_window_strip() : 0;
        two = (port_window_tall() || port_window_typing()) && pw * 10 > (ph - strip) * 13;
        if (two) { float a = (float)pw / 800.0f, d = (float)(ph - strip) / 225.0f; sc = a < d ? a : d; }
        else if (port_window_tall()) { float a = (float)pw / 480.0f, d = (float)(ph - strip) / 620.0f; sc = a < d ? a : d; }
        else { sc = (float)c.bottom / 900.0f; if (sc > 1.3f) sc = 1.3f; }
        if (sc < 0.7f) sc = 0.7f;
        if (sc > 2.6f) sc = 2.6f;
        if (sc != s_scale) {
            if (s_scale) ui_fonts_free(&s_f);
            ui_fonts_make(&s_f, sc);
            s_scale = sc;
            SendMessageA(s_edit, WM_SETFONT, (WPARAM)s_f.body, TRUE);
            InvalidateRect(s_wnd, NULL, FALSE);
        }
        if (strip != s_strip || two != s_two) { s_strip = strip; s_two = two; InvalidateRect(s_wnd, NULL, FALSE); }
        GetWindowRect(s_wnd, &r);
        MapWindowPoints(NULL, s_parent, (POINT *)&r, 2);
        if (memcmp(&r, &p, sizeof r)) MoveWindow(s_wnd, p.left, p.top, pw, ph, TRUE);
        box_rect(pw, ph, &b);                                   /* the line itself, inside its frame */
        InflateRect(&b, -ui_px(&s_f, 8), -ui_px(&s_f, 6));
        GetWindowRect(s_edit, &r);
        MapWindowPoints(NULL, s_wnd, (POINT *)&r, 2);
        if (memcmp(&r, &b, sizeof r)) { MoveWindow(s_edit, b.left, b.top, b.right - b.left, b.bottom - b.top, TRUE); InvalidateRect(s_wnd, NULL, FALSE); }
        port_edit_hint(s_edit, by_touch() ? "Tap here to chat" : "");
    }
    if (s_shown && !IsWindowVisible(s_wnd)) ShowWindow(s_wnd, SW_SHOWNA);
    if (!s_shown && IsWindowVisible(s_wnd)) { ShowWindow(s_wnd, SW_HIDE); if (s_typing) SetFocus(s_parent); }
}
void mvc2_panel_relayout(void) { if (s_wnd) layout(); }          /* the window changed: at once, with the game */
#else
static void layout(void)
{
    RECT c;
    int w;
    if (!s_parent || !GetClientRect(s_parent, &c)) return;
    w = s_shown ? panel_width(c.right, c.bottom) : 0;
    if (w != s_w || !s_wnd) {
        s_w = w;
        if (mvc2_room_role() != 1) gpu_present_set_reserve_right((uint32_t)w);   /* the lobby's window: the game is beside it */
    }
    if (s_wnd) {
        RECT r;
        GetWindowRect(s_wnd, &r);
        MapWindowPoints(NULL, s_parent, (POINT *)&r, 2);
        if (w && (r.left != c.right - w || r.right - r.left != w || r.bottom - r.top != c.bottom)) {
            float sc = (float)c.bottom / 900.0f;
            if (sc < 0.7f) sc = 0.7f;
            if (sc > 1.3f) sc = 1.3f;
            if (sc != s_scale) {
                if (s_scale) ui_fonts_free(&s_f);
                ui_fonts_make(&s_f, sc);
                s_scale = sc;
                SendMessageA(s_edit, WM_SETFONT, (WPARAM)s_f.body, TRUE);
            }
            MoveWindow(s_wnd, c.right - w, 0, w, c.bottom, TRUE);
        }
        if (w && !IsWindowVisible(s_wnd)) ShowWindow(s_wnd, SW_SHOWNA);
        if (!w && IsWindowVisible(s_wnd)) { ShowWindow(s_wnd, SW_HIDE); if (s_typing) SetFocus(s_parent); }
    }
}
#endif

/* Chat lines from the newest up, wrapped, until the space runs out. */
/* The phone chat link's QR code (mvc2_phone.c: a page on this PC, which passes the lines on) in the chat's place:
 * a white square, the words under it. */
static void draw_phone_qr(HDC dc, const RECT *area)
{
    static QrCode q;
    static char made_for[160];
    char url[160];
    int lh = ui_px(&s_f, 22), avail_w = area->right - area->left, avail_h = area->bottom - area->top - 3 * lh - ui_px(&s_f, 8);
    int side, mod, x0, y0, x, y, ok;
    RECT t;
    ok = mvc2_phone_url(url, sizeof url);
    if (ok && strcmp(made_for, url)) {
        if (qr_encode(url, &q)) snprintf(made_for, sizeof made_for, "%s", url);
        else made_for[0] = 0;
    }
    SecureZeroMemory(url, sizeof url);
    if (!ok || !made_for[0]) {
        SetRectEmpty(&s_qr_box);
        t = *area; t.bottom = t.top + lh * 2;
        ui_text(dc, s_f.body, UI_DIM, &t, "No network for a phone to reach this PC", DT_CENTER | DT_SINGLELINE | DT_VCENTER);
        return;
    }
    side = avail_w < avail_h ? avail_w : avail_h;
    if (side > ui_px(&s_f, 300)) side = ui_px(&s_f, 300);
    mod = side / (q.size + 8);                                 /* 4 modules of quiet zone each side */
    if (mod < 2) mod = 2;
    side = mod * (q.size + 8);
    x0 = (area->left + area->right - side) / 2;
    y0 = area->top + ui_px(&s_f, 4);
    SetRect(&s_qr_box, x0, y0, x0 + side, y0 + side);
    {
        HBRUSH wb = CreateSolidBrush(RGB(255, 255, 255)), kb = CreateSolidBrush(RGB(0, 0, 0));
        FillRect(dc, &s_qr_box, wb);
        for (y = 0; y < q.size; y++)
            for (x = 0; x < q.size; x++)
                if (q.m[y][x]) {
                    RECT m = { x0 + (x + 4) * mod, y0 + (y + 4) * mod, x0 + (x + 5) * mod, y0 + (y + 5) * mod };
                    FillRect(dc, &m, kb);
                }
        DeleteObject(wb); DeleteObject(kb);
    }
    t.left = area->left; t.right = area->right; t.top = y0 + side + ui_px(&s_f, 6); t.bottom = t.top + lh;
    ui_text(dc, s_f.body, UI_YELLOW, &t, "Scan with your phone's camera to chat", DT_CENTER | DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS);
    t.top += lh; t.bottom += lh;
    ui_text(dc, s_f.fine, UI_DIM, &t, "Your phone on this PC's Wi-Fi; the game sends for it", DT_CENTER | DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS);
    t.top += lh; t.bottom += lh;
    if (mvc2_fw_state() >= 2)                                   /* closed, or the player said no */
        ui_text(dc, s_f.fine, UI_RED_HOT, &t, "Allow the game through the firewall: F1, ONLINE", DT_CENTER | DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS);
    else
        ui_text(dc, s_f.fine, UI_DIM, &t, "Your own link, as you: a new code ends the old one", DT_CENTER | DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS);
}

static void draw_chat(HDC dc, const RECT *area)
{
    int y = area->bottom, k;
    HFONT old = (HFONT)SelectObject(dc, s_f.body);
    for (k = 0; k < s_v.nchat && y > area->top; k++) {
        const RoomChat *c = &s_v.chat[(s_v.chat_pos - 1 - k + ROOM_CHAT) % ROOM_CHAT];
        char line[420];
        RECT r = { area->left, 0, area->right, 0 };
        int h;
        if (c->deleted) continue;
        snprintf(line, sizeof line, "%s: %s", c->name, c->text);
        ui_drawtext(dc, line, -1, &r, DT_WORDBREAK | DT_CALCRECT | DT_NOPREFIX);
        h = r.bottom - r.top + ui_px(&s_f, 4);
        y -= h;
        r.top = y; r.bottom = y + h; r.left = area->left; r.right = area->right;
        if (r.top < area->top) break;
        {   /* the name in colour, then the text */
            RECT nr = r;
            char nm[60];
            int nw;
            snprintf(nm, sizeof nm, "%s: ", c->name);
            nw = ui_text_w(dc, s_f.body, nm);
            SetBkMode(dc, TRANSPARENT);
            /* players white (their names blue-grey), the room's lines yellow, the operator's (Admin) a light red with a
             * strong red name, so they stand out from both */
            SetTextColor(dc, c->admin ? ADMIN_TEXT : c->from ? UI_WHITE : UI_YELLOW);
            ui_drawtext(dc, line, -1, &r, DT_WORDBREAK | DT_NOPREFIX);
            nr.right = nr.left + nw;
            nr.bottom = nr.top + (r.bottom - r.top > 0 ? ui_px(&s_f, 22) : 0);
            SetTextColor(dc, c->admin ? ADMIN_NAME : c->from ? UI_EDGE : UI_YELLOW);
            ui_drawtext(dc, nm, -1, &nr, DT_SINGLELINE | DT_NOPREFIX | DT_TOP);
        }
    }
    SelectObject(dc, old);
}

static void paint(HDC dc, int w, int h)
{
    RECT r, row;
    int pad = ui_px(&s_f, 14), y = pad, lh = ui_px(&s_f, 26), pos = line_pos(&s_v), playing = 0, champ, i;
    int x1 = s_two ? w * 42 / 100 - pad / 2 : w - pad, cx = s_two ? w * 42 / 100 + pad / 2 : pad;   /* the room's right edge, the chat's left */
    int hb = h - s_strip, touch = by_touch();
    const RoomPerson *me = person(&s_v, s_v.you);
    char t[300];
    r.left = 0; r.top = 0; r.right = w; r.bottom = h;
#ifdef __ANDROID__
    r.left -= w / 30 + 4;                                       /* the page's bars would run through the names */
#endif
    ui_background(dc, &r);
    if (me && strchr(me->flags, 'P')) playing = 1;
    /* the room */
    SetRectEmpty(&s_send); SetRectEmpty(&s_close); SetRectEmpty(&s_hide);
    row.left = pad; row.right = x1; row.top = y; row.bottom = y + ui_px(&s_f, 34);
    ui_heading(dc, s_f.head, UI_YELLOW, &row, s_v.room[0] ? s_v.room : "Room", DT_LEFT | DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS, 1);
    if (touch && !s_typing) {
        SetRect(&s_hide, x1 - ui_px(&s_f, 70), row.top + ui_px(&s_f, 2), x1, row.bottom - ui_px(&s_f, 2));
        ui_round(dc, &s_hide, ui_px(&s_f, 8), UI_PANEL, UI_EDGE, ui_px(&s_f, 2));
        ui_text(dc, s_f.fine, UI_WHITE, &s_hide, "Hide", DT_CENTER | DT_SINGLELINE | DT_VCENTER);
    }
    y = row.bottom;
    row.top = y; row.bottom = y + lh;
    if (s_v.refused[0]) snprintf(t, sizeof t, "%s", s_v.refused);
    else if (!s_v.connected) snprintf(t, sizeof t, "Connecting...");
    else snprintf(t, sizeof t, "%d here%s  -  you are %s", s_v.people_total, s_v.paused ? " (line paused)" : "", s_v.you_name);
#ifdef __ANDROID__
    if (s_v.refused[0]) {                                       /* why, in full */
        HGDIOBJ of = SelectObject(dc, s_f.fine);
        RECT m = row;
        ui_drawtext(dc, t, -1, &m, DT_WORDBREAK | DT_CALCRECT | DT_NOPREFIX);
        SelectObject(dc, of);
        row.bottom = row.top + (m.bottom - m.top) + ui_px(&s_f, 4);
        ui_text(dc, s_f.fine, UI_RED_HOT, &row, t, DT_LEFT | DT_WORDBREAK | DT_NOPREFIX);
    } else
#endif
    ui_text(dc, s_f.fine, s_v.refused[0] ? UI_RED_HOT : UI_DIM, &row, t, DT_LEFT | DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS);
    y = row.bottom + pad / 2;
    /* now playing */
    row.top = y; row.bottom = y + ui_px(&s_f, 30);
    ui_section(dc, &s_f, &row, "NOW PLAYING");
    y = row.bottom + pad / 2;
    row.top = y; row.bottom = y + ui_px(&s_f, 40);
    if (s_v.match_id) {
        const RoomPerson *a = person(&s_v, s_v.match_p[0]), *b = person(&s_v, s_v.match_p[1]);
        snprintf(t, sizeof t, "%s  vs  %s", a ? a->name : "?", b ? b->name : "?");
        ui_comic_text(dc, s_f.head, UI_WHITE, &row, t, DT_CENTER, 2);
        {   /* a player who holds the match back: a sign beside the name, and which it is */
            int ta = mvc2_room_trouble(a), tb = mvc2_room_trouble(b), ih = ui_px(&s_f, 18), cy = (row.top + row.bottom) / 2, gap = ui_px(&s_f, 8);
            SIZE sz;
            HGDIOBJ of = SelectObject(dc, s_f.head);
            ui_extent(dc, t, (int)strlen(t), &sz);
            SelectObject(dc, of);
            if (ta) ui_trouble_icons(dc, (row.left + row.right - sz.cx) / 2 - gap - ui_trouble_icons(dc, 0, 0, ih, ta, 0), cy, ih, ta, 1);
            if (tb) ui_trouble_icons(dc, (row.left + row.right + sz.cx) / 2 + gap, cy, ih, tb, 1);
            if (ta || tb) {
                const RoomPerson *who = ta ? a : b;
                y = row.bottom;
                row.top = y; row.bottom = y + lh;
                if (ta && tb) snprintf(t, sizeof t, "Both players are slowing the match down");
                else snprintf(t, sizeof t, "%s has %s", who->name, (ta | tb) == (UI_WEAK_NET | UI_SLOW_PC) ? "a weak connection and a slow PC"
                              : (ta | tb) & UI_WEAK_NET ? "a weak connection" : "a PC that is too slow for 60 fps");
                ui_text(dc, s_f.fine, UI_YELLOW, &row, t, DT_CENTER | DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS);
            }
        }
        y = row.bottom;
        row.top = y; row.bottom = y + lh;
        snprintf(t, sizeof t, "%s%s", s_v.match_running ? "Fighting" : "Getting ready", a && a->streak ? "" : "");
        if (a && a->streak) snprintf(t + strlen(t), sizeof t - strlen(t), "  -  %s has won %d in a row", a->name, a->streak);
        else if (b && b->streak) snprintf(t + strlen(t), sizeof t - strlen(t), "  -  %s has won %d in a row", b->name, b->streak);
        ui_text(dc, s_f.fine, UI_DIM, &row, t, DT_CENTER | DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS);
        if (s_v.net.ping > 0) {
            y = row.bottom;
            row.top = y; row.bottom = y + lh;
            snprintf(t, sizeof t, "%d ms between them  -  input delay %d and %d", s_v.net.ping, (s_v.net.delay[0] + 5) / 10, (s_v.net.delay[1] + 5) / 10);
            if (s_v.net.loss >= 10) snprintf(t + strlen(t), sizeof t - strlen(t), "  -  %d%% lost", (s_v.net.loss + 5) / 10);
            ui_text(dc, s_f.fine, s_v.net.ping > 180 || s_v.net.loss >= 30 ? UI_YELLOW : UI_DIM, &row, t, DT_CENTER | DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS);
        }
    } else {
        const char *q = s_v.nline >= 2 || s_v.paused ? "Next match coming up" : s_v.choosing && s_v.nline ? "The winner is deciding" : "Waiting for two players in line";
        ui_text(dc, ui_text_w(dc, s_f.body, q) > row.right - row.left ? s_f.fine : s_f.body, UI_DIM, &row, q,
                DT_CENTER | DT_SINGLELINE | DT_VCENTER);
    }
    y = row.bottom + pad;
    champ = me && strchr(me->flags, 'W');
    /* you: Ready / Leave line, or the winner leaving the queue */
    s_btn.left = pad; s_btn.right = x1; s_btn.top = y; s_btn.bottom = y + ui_px(&s_f, 40);
    if (playing) snprintf(t, sizeof t, "You're playing");
    else if (me && strchr(me->flags, 'W')) snprintf(t, sizeof t, "You won: leave the queue");
    else if (pos) snprintf(t, sizeof t, "Leave the line (you're %d%s)", pos, pos == 1 ? "st" : pos == 2 ? "nd" : pos == 3 ? "rd" : "th");
    else snprintf(t, sizeof t, "Ready: get in line");
    if (playing) ui_button(dc, &s_f, &s_btn, t, 0, 0, 0);
    else ui_button_glyph(dc, &s_f, &s_btn, t, pos || champ ? (mvc2_room_solo() ? "BACK+X" : "X") : mvc2_room_solo() ? "BACK+Y" : "Y",
                              mvc2_room_game_playing() || touch ? PR_KEYS : mvc2_prompt_style(), !pos && (!champ || s_v.choosing), 0, s_hover_btn);   /* the pad's button */
    if (playing) SetRectEmpty(&s_btn);
    y += ui_px(&s_f, 40) + pad;
    /* the line */
    if (s_two && y + ui_px(&s_f, 30) + pad / 3 + lh > hb) goto chat;     /* no room for it */
    row.top = y; row.bottom = y + ui_px(&s_f, 30);
    snprintf(t, sizeof t, "THE LINE (%d)", s_v.nline);
    ui_section(dc, &s_f, &row, t);
    y = row.bottom + pad / 3;
    for (i = 0; i < s_v.nline && i < 5 && (!s_two || y + lh <= hb); i++) {
        row.top = y; row.bottom = y + lh;
        snprintf(t, sizeof t, "%d.  %s", i + 1, name_of(&s_v, s_v.line[i]));
        ui_text(dc, s_f.body, s_v.line[i] == s_v.you ? UI_YELLOW : UI_TEXT, &row, t, DT_LEFT | DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS);
        {
            int tr = mvc2_room_trouble(person(&s_v, s_v.line[i])), ih = ui_px(&s_f, 15);
            if (tr) ui_trouble_icons(dc, row.right - ui_trouble_icons(dc, 0, 0, ih, tr, 0), (row.top + row.bottom) / 2, ih, tr, 1);
        }
        y = row.bottom;
    }
    if (s_v.nline > 5 && (!s_two || y + lh <= hb)) {
        row.top = y; row.bottom = y + lh;
        snprintf(t, sizeof t, "+%d more", s_v.nline - 5);
        ui_text(dc, s_f.fine, UI_DIM, &row, t, DT_LEFT | DT_SINGLELINE | DT_VCENTER);
        y = row.bottom;
    }
    if (!s_v.nline) {
        row.top = y; row.bottom = y + lh;
        ui_text(dc, s_f.fine, UI_DIM, &row, "Nobody waiting", DT_LEFT | DT_SINGLELINE | DT_VCENTER);
        y = row.bottom;
    }
    y += pad / 2;
chat:
    if (s_two) y = pad;
    row.left = cx; row.right = w - pad;
    /* chat, down to the box; at the heading's right, Chat on your phone */
    row.top = y; row.bottom = y + ui_px(&s_f, 30);
    ui_section(dc, &s_f, &row, "CHAT");
    s_phone_btn.right = w - pad; s_phone_btn.left = s_phone_btn.right - ui_px(&s_f, 150);
    s_phone_btn.top = row.top + ui_px(&s_f, 1); s_phone_btn.bottom = row.bottom - ui_px(&s_f, 1);
    if (touch && s_typing) {
        s_close = s_phone_btn; SetRectEmpty(&s_phone_btn);
        ui_round(dc, &s_close, ui_px(&s_f, 8), UI_PANEL, UI_EDGE, ui_px(&s_f, 2));
        ui_text(dc, s_f.fine, UI_WHITE, &s_close, "Back to the game", DT_CENTER | DT_SINGLELINE | DT_VCENTER);
    }
    else if (s_phone_btn.left < cx + ui_px(&s_f, 110)) SetRectEmpty(&s_phone_btn);   /* too narrow */
    else {
        ui_round(dc, &s_phone_btn, ui_px(&s_f, 8), s_hover_phone || s_phone_show ? UI_PANEL_HOT : UI_PANEL, s_phone_show ? UI_YELLOW : UI_EDGE, ui_px(&s_f, 2));
        ui_text(dc, s_f.fine, s_phone_show ? UI_YELLOW : UI_WHITE, &s_phone_btn, s_phone_show ? "Close the QR code" : "Chat on your phone",
                DT_CENTER | DT_SINGLELINE | DT_VCENTER);
    }
    y = row.bottom + pad / 3;
    if (s_dial) {                                                /* the letter dial, the keys, the word, above the box */
        int fl = ui_px(&s_f, 20), boxt = hb - ui_px(&s_f, 68), d = w - pad - cx, top;
        char text[DIAL_MAX + 1];
        const char *word;
        RECT kr;
        EnterCriticalSection(&s_dlock);
        snprintf(text, sizeof text, "%s", s_dtext);
        LeaveCriticalSection(&s_dlock);
        word = dial_word(text);
        if (d > ui_px(&s_f, 250)) d = ui_px(&s_f, 250);
        top = boxt - 4 * fl - ui_px(&s_f, 8) - d;
        if (top < y + ui_px(&s_f, 40)) { d -= y + ui_px(&s_f, 40) - top; top = y + ui_px(&s_f, 40); }
        {
            RECT ca = { cx, y, w - pad, top - ui_px(&s_f, 6) };
            draw_chat(dc, &ca);
        }
        if (d > 60) draw_dial(dc, (cx + w - pad - d) / 2, top, d);
        kr.left = cx; kr.right = w - pad; kr.top = top + d + ui_px(&s_f, 4); kr.bottom = kr.top + fl;
        {   /* the pad's own buttons: the dial is for a pad only */
            int ps = mvc2_prompt_pad_style();
            ui_prompt_text(dc, &s_f, s_f.fine, UI_DIM, &kr, "{A} {B} {X} {Y} type    {LB} delete", DT_CENTER | DT_VCENTER, ps);
            kr.top += fl; kr.bottom += fl;
            snprintf(t, sizeof t, "{RB} space    {LT} %s", s_dcaps ? "small letters" : "capitals");
            ui_prompt_text(dc, &s_f, s_f.fine, UI_DIM, &kr, t, DT_CENTER | DT_VCENTER, ps);
            kr.top += fl; kr.bottom += fl;
            ui_prompt_text(dc, &s_f, s_f.fine, UI_DIM, &kr, "{START} send    {BACK} close", DT_CENTER | DT_VCENTER, ps);
            kr.top += fl; kr.bottom += fl;
            if (word) {
                snprintf(t, sizeof t, "{RT} %s", word);
                ui_prompt_text(dc, &s_f, s_f.fine, UI_YELLOW, &kr, t, DT_CENTER | DT_VCENTER, ps);
            }
        }
        {
            RECT eb = { cx - ui_px(&s_f, 4), boxt, w - pad + ui_px(&s_f, 4), hb - ui_px(&s_f, 30) }, tr;
            char shown[DIAL_MAX + 2];
            ui_round(dc, &eb, ui_px(&s_f, 6), UI_BOX, UI_YELLOW, 2);
            snprintf(shown, sizeof shown, "%s_", text);
            tr = eb; tr.left += ui_px(&s_f, 10); tr.right -= ui_px(&s_f, 6);
            {   /* the end of a long message stays in view */
                const char *v = shown;
                while (*v && ui_text_w(dc, s_f.body, v) > tr.right - tr.left) v++;
                ui_text(dc, s_f.body, UI_WHITE, &tr, v, DT_LEFT | DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX);
            }
        }
        row.top = hb - ui_px(&s_f, 30); row.bottom = hb - ui_px(&s_f, 6);
        ui_prompt_text(dc, &s_f, s_f.fine, UI_DIM, &row, "Stick or {DPAD} point at the letters", DT_LEFT | DT_VCENTER,
                       mvc2_prompt_pad_style());
        return;
    }
    {
        RECT ca = { cx, y, w - pad, h - ui_px(&s_f, 92) };
#ifdef __ANDROID__
        { RECT b; box_rect(w, h, &b); ca.bottom = b.top - ui_px(&s_f, 6); }
        if (s_v.refused[0] || !s_v.connected) {
            RECT n = ca; n.top = n.bottom - ui_px(&s_f, 24); ca.bottom = n.top;
            ui_text(dc, s_f.fine, UI_YELLOW, &n, "Not in the room: messages can't be sent", DT_LEFT | DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS);
        }
#endif
        if (s_phone_show) draw_phone_qr(dc, &ca);
        else { SetRectEmpty(&s_qr_box); draw_chat(dc, &ca); }
    }
    {   /* the chat box's frame (the edit control sits inside it) */
        RECT eb;
        box_rect(w, h, &eb);
        ui_round(dc, &eb, ui_px(&s_f, 6), UI_BOX, s_typing ? UI_YELLOW : UI_BOX_EDGE, s_typing ? 2 : 1);
        if (touch && s_typing) {
            SetRect(&s_send, eb.right + ui_px(&s_f, 8), eb.top, w - pad + ui_px(&s_f, 4), eb.bottom);
            ui_button(dc, &s_f, &s_send, "Send", 1, 0, 0);
        }
    }
    if (touch) return;                                          /* buttons, not keys */
    row.top = hb - ui_px(&s_f, 30); row.bottom = hb - ui_px(&s_f, 6);
    {   /* the device in use: its keys, or the pad's button (the pad cannot chat while it plays) */
        int st = mvc2_prompt_style();
        ui_prompt_text(dc, &s_f, s_f.fine, UI_DIM, &row, s_typing ? "{k:Enter} send    {k:Esc} back to the game"
                       : playing || st == PR_KEYS ? "{k:T} chat    {k:F2} hide this panel" : "{BACK} chat",
                       DT_LEFT | DT_VCENTER, st);
    }
}

/* The chat box takes any letters: on Windows its messages have to stay wide all the way. */
#ifdef _WIN32
#define EDIT_CALL     CallWindowProcW
#define EDIT_SETPTR   SetWindowLongPtrW
#define EDIT_GET      GetMessageW
#define EDIT_DISPATCH DispatchMessageW
#else
#define EDIT_CALL     CallWindowProcA
#define EDIT_SETPTR   SetWindowLongPtrA
#define EDIT_GET      GetMessageA
#define EDIT_DISPATCH DispatchMessageA
#endif
static LRESULT CALLBACK edit_proc(HWND h, UINT m, WPARAM w, LPARAM l)
{
    if (m == WM_KEYDOWN) mvc2_prompt_key(); else if (m == WM_LBUTTONDOWN) mvc2_prompt_click();   /* typing: the keyboard's prompts */
    if (m == WM_KEYDOWN && (w == VK_RETURN || w == VK_ESCAPE)) {
        if (w == VK_RETURN) {
            char t[400];
            ui_window_text(h, t, sizeof t);
#ifdef __ANDROID__
            if (s_v.refused[0] || !s_v.connected) { InvalidateRect(s_wnd, NULL, FALSE); return 0; }    /* nobody to send it to: it stays */
#endif
            if (t[0]) mvc2_room_chat(t);
            ui_set_window_text(h, "");
        }
        SetFocus(s_parent);
        return 0;
    }
    if (m == WM_CHAR && (w == '\r' || w == 27)) return 0;      /* no beep */
    return EDIT_CALL(s_edit_proc, h, m, w, l);
}

static LRESULT CALLBACK panel_proc(HWND h, UINT m, WPARAM w, LPARAM l)
{
    switch (m) {
    case WM_CREATE:
        s_edit = CreateWindowExW(0, L"EDIT", L"", WS_CHILD | WS_VISIBLE | ES_AUTOHSCROLL, 0, 0, 10, 10, h, (HMENU)(INT_PTR)ID_EDIT, NULL, NULL);
        SendMessageA(s_edit, EM_LIMITTEXT, 300, 0);
        s_edit_proc = (WNDPROC)EDIT_SETPTR(s_edit, GWLP_WNDPROC, (LONG_PTR)edit_proc);
        s_edit_bg = CreateSolidBrush(UI_BOX);
        SetTimer(h, 1, 100, NULL);
        return 0;
    case WM_SIZE: {
#ifndef __ANDROID__                                             /* layout places it */
        int pad = ui_px(&s_f, 14);
        MoveWindow(s_edit, pad, HIWORD(l) - ui_px(&s_f, 64), LOWORD(l) - 2 * pad, ui_px(&s_f, 30), TRUE);
#endif
        s_seq_drawn = ~0u;
        InvalidateRect(h, NULL, FALSE);
        return 0;
    }
    case WM_TIMER: {
        static uint32_t last_chat;
        static int last_pos;
        int pos;
        layout();
        if (s_want_focus) { s_want_focus = 0; if (s_shown) SetFocus(s_edit); }
        if (InterlockedExchange(&s_want_game, 0) && GetFocus() == s_edit) SetFocus(s_parent);
        if (!!IsWindowVisible(s_edit) == !!s_dial) ShowWindow(s_edit, s_dial ? SW_HIDE : SW_SHOWNA);
        if (!mvc2_room_view_copy(&s_v)) return 0;
        pos = line_pos(&s_v);
        if (!s_shown && ((pos == 1 && last_pos != 1) || (s_v.chat_seq != last_chat && last_chat))) {
            FLASHWINFO fi = { sizeof fi, s_parent, FLASHW_TRAY | FLASHW_TIMERNOFG, 3, 0 };
            FlashWindowEx(&fi);
        }
        last_pos = pos;
        last_chat = s_v.chat_seq;
        if (s_v.seq != s_seq_drawn || s_v.chat_seq != s_chat_drawn) {
            s_seq_drawn = s_v.seq; s_chat_drawn = s_v.chat_seq;
            InvalidateRect(h, NULL, FALSE);
        }
        return 0;
    }
    case WM_COMMAND:
        if (LOWORD(w) == ID_EDIT && (HIWORD(w) == EN_SETFOCUS || HIWORD(w) == EN_KILLFOCUS)) {
            InterlockedExchange(&s_typing, HIWORD(w) == EN_SETFOCUS);
            InvalidateRect(h, NULL, FALSE);
        }
        return 0;
    case WM_CTLCOLOREDIT:
        SetTextColor((HDC)w, UI_WHITE);
        SetBkColor((HDC)w, UI_BOX);
        return (LRESULT)s_edit_bg;
    case WM_MOUSEMOVE: {
        POINT p = { (short)LOWORD(l), (short)HIWORD(l) };
        int hv = PtInRect(&s_btn, p), hp = PtInRect(&s_phone_btn, p);
        if (hv != s_hover_btn) { s_hover_btn = hv; InvalidateRect(h, &s_btn, FALSE); }
        if (hp != s_hover_phone) { s_hover_phone = hp; InvalidateRect(h, &s_phone_btn, FALSE); }
        return 0;
    }
    case WM_LBUTTONDOWN: {
        mvc2_prompt_key();
        POINT p = { (short)LOWORD(l), (short)HIWORD(l) };
        if (PtInRect(&s_btn, p)) {
            const RoomPerson *me = person(&s_v, s_v.you);
            mvc2_room_ready(!line_pos(&s_v) && !(me && strchr(me->flags, 'W')));
        }
        else if (PtInRect(&s_send, p)) { SendMessageA(s_edit, WM_KEYDOWN, VK_RETURN, 0); return 0; }
        else if (PtInRect(&s_hide, p)) { mvc2_panel_toggle(); return 0; }
        else if (PtInRect(&s_phone_btn, p) || (s_phone_show && PtInRect(&s_qr_box, p))) {
            s_phone_show = !s_phone_show;                       /* each opening: a new code, the old one ends */
            if (s_phone_show) { mvc2_phone_open(); mvc2_fw_check(); }
            InvalidateRect(h, NULL, FALSE);
        }
        SetFocus(s_parent);                                      /* a click anywhere else: back to the game */
        return 0;
    }
    case WM_ERASEBKGND:
        return 1;
    case WM_PAINT: {
        PAINTSTRUCT ps;
        RECT c;
        HDC dc = BeginPaint(h, &ps), mem;
        HBITMAP bm, ob;
        GetClientRect(h, &c);
        mem = CreateCompatibleDC(dc);
        bm = CreateCompatibleBitmap(dc, c.right, c.bottom);
        ob = (HBITMAP)SelectObject(mem, bm);
        if (s_scale) paint(mem, c.right, c.bottom);
        BitBlt(dc, 0, 0, c.right, c.bottom, mem, 0, 0, SRCCOPY);
        SelectObject(mem, ob);
        DeleteObject(bm);
        DeleteDC(mem);
        EndPaint(h, &ps);
        return 0;
    }
    }
    return DefWindowProcA(h, m, w, l);
}

static DWORD WINAPI panel_thread(LPVOID unused)
{
    WNDCLASSA wc;
    MSG msg;
    (void)unused;
    while (!(s_parent = mvc2_room_role() == 1 ? mvc2_room_frame_hwnd() : xbox_fb_window())) Sleep(100);   /* the window, once up */
    memset(&wc, 0, sizeof wc);
    wc.lpfnWndProc = panel_proc;
    wc.hInstance = GetModuleHandleA(NULL);
    wc.lpszClassName = "MvC2RoomPanel";
    wc.hCursor = LoadCursor(NULL, IDC_ARROW);
    RegisterClassA(&wc);
    ui_fonts_make(&s_f, 1.0f);
    s_scale = 1.0f;
    s_wnd = CreateWindowExA(0, wc.lpszClassName, "", WS_CHILD | WS_CLIPCHILDREN, 0, 0, 10, 10, s_parent, NULL, wc.hInstance, NULL);
    if (!s_wnd) { fprintf(stderr, "[PANEL] could not make the room panel (error %lu)\n", GetLastError()); return 0; }
    /* the parent must not draw over its child (the D3D11 present leaves the strip black anyway) */
    SetWindowLongPtrA(s_parent, GWL_STYLE, GetWindowLongPtrA(s_parent, GWL_STYLE) | WS_CLIPCHILDREN);
    layout();
    fprintf(stderr, "[PANEL] room panel on (F2 hides it)\n");
    while (EDIT_GET(&msg, NULL, 0, 0) > 0) { TranslateMessage(&msg); EDIT_DISPATCH(&msg); }
    return 0;
}

/* F2: hide or show, kept in settings.ini. */
void mvc2_panel_toggle(void)
{
    char ini[MAX_PATH];
    if (!mvc2_room_active()) return;
    if (IN_GAME()) { mvc2_room_game_key('2'); return; }
    InterlockedExchange(&s_shown, !s_shown);
    ini_path(ini, sizeof ini);
    WritePrivateProfileStringA("lobby", "panel", s_shown ? "1" : "0", ini);
}

/* A pad press in this player's own fight (the lobby's thread): a chat box still open took every button, and the player
 * had no idea why. The game has the pads at once, the keyboard as soon as the panel's thread moves the focus; what was
 * typed stays. (Keys typed into the box never get here: the game's window does not see them.) */
void mvc2_panel_play(void)
{
    if (!s_typing) return;
    InterlockedExchange(&s_typing, 0);
    InterlockedExchange(&s_want_game, 1);
}

/* T: type into chat (the panel's thread moves the focus). */
int mvc2_panel_chat_key(void)
{
    if (IN_GAME()) { mvc2_room_game_key('T'); return 1; }
    if (!mvc2_room_active() || !s_wnd) return 0;
    if (!s_shown) InterlockedExchange(&s_shown, 1);
    InterlockedExchange(&s_want_focus, 1);
    return 1;
}

void mvc2_panel_init(void)
{
    char ini[MAX_PATH];
    HANDLE th;
    if (!mvc2_room_active() || IN_GAME()) return;                 /* offline: the window as always; a game: the lobby's */
    ini_path(ini, sizeof ini);
    s_shown = GetPrivateProfileIntA("lobby", "panel", 1, ini) != 0;
    InitializeCriticalSection(&s_dlock);
    {   /* MVC2_PANEL_DIAL_TEST=<slice>: the dial open from the start, pointing there, with text (screenshots) */
        const char *e = getenv("MVC2_PANEL_DIAL_TEST");
        if (e && *e) { s_dial = 1; s_dtest = 1; s_dslice = atoi(e); snprintf(s_dtext, sizeof s_dtext, "Good ga"); }
    }
    th = CreateThread(NULL, 0, panel_thread, NULL, 0, NULL);
    if (th) CloseHandle(th);
}
