/* mvc2_panel.c -- the room panel: the right side of the game window while in a lobby room (docs/LOBBY.md, "The game
 * window"), like watching a stream: the game on the left, the room on the right, nothing drawn over the game.
 *
 * A child window of the game's window, on a thread of its own, drawn with the GDI look of the F1 menu (mvc2_ui.c).
 * The toolkit leaves it the window's right strip (gpu_present_set_reserve_right, patch 0037) and fits the 4:3 game into
 * the rest: in a 16:9 window the panel takes the bars beside the game, so the game keeps its size; a narrower window
 * shrinks the game. Top to bottom: the room, now playing, Ready / Leave line, the line, the chat and its text box.
 *
 * F2 hides or shows it (settings.ini [lobby] panel); hidden, the game takes the whole window and the taskbar button
 * flashes when it is this player's turn next or a message comes. T (or a click in the box) types into chat: the
 * keyboard goes to the box, and the pads are held at nothing (mvc2_panel_typing, the pad hook) so typing never moves
 * a fighter. Enter sends, Esc goes back to the game.
 */
#include <windows.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "mvc2_ui.h"
#include "mvc2_room.h"
#include "video/gpu_present.h"

extern HWND xbox_fb_window(void);
extern const char *mvc2_data_dir(void);

#define ID_EDIT  101
#define MIN_W    300
#define MAX_W    560

static HWND s_parent, s_wnd, s_edit;
static WNDPROC s_edit_proc;
static volatile LONG s_shown = 1, s_typing, s_want_focus;
static int s_w;                         /* the panel's width now, 0 hidden */
static RoomView s_v;                    /* the room as last drawn */
static uint32_t s_seq_drawn = ~0u, s_chat_drawn = ~0u;
static UiFonts s_f;
static float s_scale;
static RECT s_btn;                      /* Ready / Leave line */
static HBRUSH s_edit_bg;
static int s_hover_btn;

int mvc2_panel_typing(void) { return s_typing; }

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

static void layout(void)
{
    RECT c;
    int w;
    if (!s_parent || !GetClientRect(s_parent, &c)) return;
    w = s_shown ? panel_width(c.right, c.bottom) : 0;
    if (w != s_w || !s_wnd) {
        s_w = w;
        gpu_present_set_reserve_right((uint32_t)w);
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

/* Chat lines from the newest up, wrapped, until the space runs out. */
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
        DrawTextA(dc, line, -1, &r, DT_WORDBREAK | DT_CALCRECT | DT_NOPREFIX);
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
            SetTextColor(dc, c->from ? UI_WHITE : UI_YELLOW);
            DrawTextA(dc, line, -1, &r, DT_WORDBREAK | DT_NOPREFIX);     /* whole line white (server yellow) */
            nr.right = nr.left + nw;
            nr.bottom = nr.top + (r.bottom - r.top > 0 ? ui_px(&s_f, 22) : 0);
            SetTextColor(dc, c->from ? UI_EDGE : UI_YELLOW);
            DrawTextA(dc, nm, -1, &nr, DT_SINGLELINE | DT_NOPREFIX | DT_TOP);
        }
    }
    SelectObject(dc, old);
}

static void paint(HDC dc, int w, int h)
{
    RECT r, row;
    int pad = ui_px(&s_f, 14), y = pad, lh = ui_px(&s_f, 26), pos = line_pos(&s_v), playing = 0, i;
    const RoomPerson *me = person(&s_v, s_v.you);
    char t[300];
    r.left = 0; r.top = 0; r.right = w; r.bottom = h;
    ui_background(dc, &r);
    if (me && strpbrk(me->flags, "PW")) playing = 1;
    /* the room */
    row.left = pad; row.right = w - pad; row.top = y; row.bottom = y + ui_px(&s_f, 34);
    ui_heading(dc, s_f.head, UI_YELLOW, &row, s_v.room[0] ? s_v.room : "Room", DT_LEFT | DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS, 1);
    y = row.bottom;
    row.top = y; row.bottom = y + lh;
    if (s_v.refused[0]) snprintf(t, sizeof t, "%s", s_v.refused);
    else if (!s_v.connected) snprintf(t, sizeof t, "Connecting...");
    else snprintf(t, sizeof t, "%d here%s  -  you are %s", s_v.people_total, s_v.paused ? " (line paused)" : "", s_v.you_name);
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
        y = row.bottom;
        row.top = y; row.bottom = y + lh;
        snprintf(t, sizeof t, "%s%s", s_v.match_running ? "Fighting" : "Getting ready", a && a->streak ? "" : "");
        if (a && a->streak) snprintf(t + strlen(t), sizeof t - strlen(t), "  -  %s has won %d in a row", a->name, a->streak);
        else if (b && b->streak) snprintf(t + strlen(t), sizeof t - strlen(t), "  -  %s has won %d in a row", b->name, b->streak);
        ui_text(dc, s_f.fine, UI_DIM, &row, t, DT_CENTER | DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS);
    } else {
        ui_text(dc, s_f.body, UI_DIM, &row, s_v.nline >= 2 || s_v.paused ? "Next match coming up" : "Waiting for two players in line",
                DT_CENTER | DT_SINGLELINE | DT_VCENTER);
    }
    y = row.bottom + pad;
    /* you: Ready / Leave line */
    s_btn.left = pad; s_btn.right = w - pad; s_btn.top = y; s_btn.bottom = y + ui_px(&s_f, 40);
    if (playing) snprintf(t, sizeof t, me && strchr(me->flags, 'P') ? "You're playing" : "You won: waiting for a challenger");
    else if (pos) snprintf(t, sizeof t, "Leave the line (you're %d%s)", pos, pos == 1 ? "st" : pos == 2 ? "nd" : pos == 3 ? "rd" : "th");
    else snprintf(t, sizeof t, "Ready: get in line");
    ui_button(dc, &s_f, &s_btn, t, !playing && !pos, 0, s_hover_btn && !playing);
    if (playing) SetRectEmpty(&s_btn);
    y += ui_px(&s_f, 40) + pad;
    /* the line */
    row.top = y; row.bottom = y + ui_px(&s_f, 30);
    snprintf(t, sizeof t, "THE LINE (%d)", s_v.nline);
    ui_section(dc, &s_f, &row, t);
    y = row.bottom + pad / 3;
    for (i = 0; i < s_v.nline && i < 5; i++) {
        row.top = y; row.bottom = y + lh;
        snprintf(t, sizeof t, "%d.  %s", i + 1, name_of(&s_v, s_v.line[i]));
        ui_text(dc, s_f.body, s_v.line[i] == s_v.you ? UI_YELLOW : UI_TEXT, &row, t, DT_LEFT | DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS);
        y = row.bottom;
    }
    if (s_v.nline > 5) {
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
    /* chat, down to the box */
    row.top = y; row.bottom = y + ui_px(&s_f, 30);
    ui_section(dc, &s_f, &row, "CHAT");
    y = row.bottom + pad / 3;
    {
        RECT ca = { pad, y, w - pad, h - ui_px(&s_f, 92) };
        draw_chat(dc, &ca);
    }
    {   /* the chat box's frame (the edit control sits inside it) */
        RECT eb = { pad - ui_px(&s_f, 4), h - ui_px(&s_f, 68), w - pad + ui_px(&s_f, 4), h - ui_px(&s_f, 30) };
        ui_round(dc, &eb, ui_px(&s_f, 6), UI_BOX, s_typing ? UI_YELLOW : UI_BOX_EDGE, s_typing ? 2 : 1);
    }
    row.top = h - ui_px(&s_f, 30); row.bottom = h - ui_px(&s_f, 6);
    ui_text(dc, s_f.fine, UI_DIM, &row, s_typing ? "Enter sends, Esc goes back to the game" : "T: chat    F2: hide this panel",
            DT_LEFT | DT_SINGLELINE | DT_VCENTER);
}

static LRESULT CALLBACK edit_proc(HWND h, UINT m, WPARAM w, LPARAM l)
{
    if (m == WM_KEYDOWN && (w == VK_RETURN || w == VK_ESCAPE)) {
        if (w == VK_RETURN) {
            char t[400];
            GetWindowTextA(h, t, sizeof t);
            if (t[0]) mvc2_room_chat(t);
            SetWindowTextA(h, "");
        }
        SetFocus(s_parent);
        return 0;
    }
    if (m == WM_CHAR && (w == '\r' || w == 27)) return 0;      /* no beep */
    return CallWindowProcA(s_edit_proc, h, m, w, l);
}

static LRESULT CALLBACK panel_proc(HWND h, UINT m, WPARAM w, LPARAM l)
{
    switch (m) {
    case WM_CREATE:
        s_edit = CreateWindowExA(0, "EDIT", "", WS_CHILD | WS_VISIBLE | ES_AUTOHSCROLL, 0, 0, 10, 10, h, (HMENU)(INT_PTR)ID_EDIT, NULL, NULL);
        SendMessageA(s_edit, EM_LIMITTEXT, 300, 0);
        s_edit_proc = (WNDPROC)SetWindowLongPtrA(s_edit, GWLP_WNDPROC, (LONG_PTR)edit_proc);
        s_edit_bg = CreateSolidBrush(UI_BOX);
        SetTimer(h, 1, 100, NULL);
        return 0;
    case WM_SIZE: {
        int pad = ui_px(&s_f, 14);
        MoveWindow(s_edit, pad, HIWORD(l) - ui_px(&s_f, 64), LOWORD(l) - 2 * pad, ui_px(&s_f, 30), TRUE);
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
        int hv = PtInRect(&s_btn, p);
        if (hv != s_hover_btn) { s_hover_btn = hv; InvalidateRect(h, &s_btn, FALSE); }
        return 0;
    }
    case WM_LBUTTONDOWN: {
        POINT p = { (short)LOWORD(l), (short)HIWORD(l) };
        if (PtInRect(&s_btn, p)) mvc2_room_ready(!line_pos(&s_v));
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
    while (!(s_parent = xbox_fb_window())) Sleep(100);           /* the game's window, once it is up */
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
    while (GetMessageA(&msg, NULL, 0, 0) > 0) { TranslateMessage(&msg); DispatchMessageA(&msg); }
    return 0;
}

/* F2: hide or show, kept in settings.ini. */
void mvc2_panel_toggle(void)
{
    char ini[MAX_PATH];
    if (!mvc2_room_active()) return;
    InterlockedExchange(&s_shown, !s_shown);
    ini_path(ini, sizeof ini);
    WritePrivateProfileStringA("lobby", "panel", s_shown ? "1" : "0", ini);
}

/* T: type into chat (the panel's thread moves the focus). */
int mvc2_panel_chat_key(void)
{
    if (!mvc2_room_active() || !s_wnd) return 0;
    if (!s_shown) InterlockedExchange(&s_shown, 1);
    InterlockedExchange(&s_want_focus, 1);
    return 1;
}

void mvc2_panel_init(void)
{
    char ini[MAX_PATH];
    HANDLE th;
    if (!mvc2_room_active()) return;                              /* offline: the window as always */
    ini_path(ini, sizeof ini);
    s_shown = GetPrivateProfileIntA("lobby", "panel", 1, ini) != 0;
    th = CreateThread(NULL, 0, panel_thread, NULL, 0, NULL);
    if (th) CloseHandle(th);
}
