/*
 * lobby_tray.c -- mvc2_server.exe, the Windows server in the notification area (the tray). Included by mvc2_lobby.c
 * when MVC2_TRAY is defined; the same server as mvc2_lobby / mvc2_server_cli.exe, run on a thread of its own while
 * this one keeps the icon and the console window.
 *
 *   mvc2_server.exe [--data <folder>] [--port <n>]        the icon; the server runs until Quit
 *   mvc2_server.exe -cli [--data <folder>] [--port <n>]   in a console window instead (the terminal it is started
 *                                                         from, or a new one from a shortcut); Ctrl+C stops it
 *
 * The icon's menu: Console (also a double click: the log, and a line for the server's commands, "help" lists them),
 * Open the web page, Copy the join address, Start with Windows (the user's Run key), Quit. Its tooltip: the room's
 * name and who is in it. Everything the server prints also goes to lobby.log in the data folder.
 */
#include <shellapi.h>
#include <io.h>
#include <fcntl.h>

#ifndef NIIF_RESPECT_QUIET_TIME
#define NIIF_RESPECT_QUIET_TIME 0x00000080
#endif
#ifndef EM_SETCUEBANNER
#define EM_SETCUEBANNER 0x1501                     /* commctrl.h's, not included for one message */
#endif
#define WM_TRAY      (WM_APP + 1)   /* the icon's events */
#define WM_LOGTEXT   (WM_APP + 2)   /* new text from the server */
#define WM_SRV_DONE  (WM_APP + 3)   /* the server's thread has ended: wParam its exit code */
#define WM_SRV_UP    (WM_APP + 4)   /* the server is listening */
#include "mvc2_ui.h"                       /* the game's look: src/mvc2_ui.c */
#define ID_CONSOLE 1001
#define ID_WEB     1002
#define ID_COPY    1003
#define ID_STARTUP 1004
#define ID_QUIT    1005
#define ID_QR      1006
#define ID_LANBTN  2101
#define ID_PW1     2201
#define ID_PW2     2202
#define T_PW_WAIT  3                /* g_tw's timer: the new password reaches the server */
#define ID_INPUT   2001
#define ID_SEND    2002
#define ID_LOG     2003
#define RUN_KEY    "Software\\Microsoft\\Windows\\CurrentVersion\\Run"
#define RUN_VALUE  "MvC2 Server"

static HWND  g_tw;                          /* the hidden window that owns the icon */
static HWND  g_cw, g_clog, g_cin, g_csend;  /* the console window, its log, its input line, its button */
static HICON g_ico_s, g_ico_l;
static UINT  g_taskbar_created;
static int   g_tray_argc;
static char **g_tray_argv;
static int   g_srv_up;                      /* the server got as far as listening */
static CRITICAL_SECTION g_tlock;            /* the two below */
static char  g_tip[128];                    /* the tooltip's second line, set by the server's thread */
static char *g_pend; static size_t g_pend_n, g_pend_cap;   /* printed text not yet in the console */
static char  g_tail[2048];                  /* the last lines printed, for a server that could not start */
static volatile LONG g_people;              /* in the room now (the Quit question) */
static HANDLE g_logf = INVALID_HANDLE_VALUE;
static HBRUSH g_dark;
static HFONT  g_mono, g_ui;
static char   g_chist[32][256];              /* the console's typed lines, Up / Down */
static int    g_nchist, g_chpos;
static WNDPROC g_in_proc;
static HWND   g_pw, g_pw1, g_pw2;             /* the password window, its two boxes */
static int    g_pw_after, g_pw_wait;          /* then: 1 open the web page, 2 the QR window */
static HWND   g_qw;                           /* the QR window */
static UiFonts g_uf;                          /* the game's look (src/mvc2_ui.c), as config.exe and the F1 menu */
static HBRUSH g_box;                          /* UI_BOX: the text boxes */
static HCURSOR g_hand;

#include "lobby_qr.c"

/* ---- the windows' look: the game's (src/mvc2_ui.c). Painted buttons; text boxes are EDIT controls on dark boxes ---- */

typedef struct { RECT r; const char *text; int primary, hover, shown; } UiBtn;

static int ui_btn_at(UiBtn *b, int n, int x, int y)
{
    POINT p;
    int i;
    p.x = x; p.y = y;
    for (i = 0; i < n; i++) if (b[i].shown && PtInRect(&b[i].r, p)) return i;
    return -1;
}

/* hover: 1 when it changed (repaint) */
static int ui_btn_hover(UiBtn *b, int n, int x, int y)
{
    int i, at = ui_btn_at(b, n, x, y), ch = 0;
    for (i = 0; i < n; i++) if (b[i].hover != (i == at)) { b[i].hover = i == at; ch = 1; }
    return ch;
}

/* WM_MOUSEMOVE / WM_MOUSELEAVE for a window's buttons */
static void ui_btn_mouse(HWND h, UINT m, LPARAM l, UiBtn *b, int n)
{
    TRACKMOUSEEVENT tm;
    int x = m == WM_MOUSELEAVE ? -1 : (short)LOWORD(l), y = m == WM_MOUSELEAVE ? -1 : (short)HIWORD(l);
    if (m == WM_MOUSEMOVE) { tm.cbSize = sizeof tm; tm.dwFlags = TME_LEAVE; tm.hwndTrack = h; tm.dwHoverTime = 0; TrackMouseEvent(&tm); }
    if (ui_btn_hover(b, n, x, y)) InvalidateRect(h, NULL, FALSE);
}

static void ui_btns_draw(HDC dc, UiBtn *b, int n)
{
    int i;
    for (i = 0; i < n; i++) if (b[i].shown) ui_button(dc, &g_uf, &b[i].r, b[i].text, b[i].primary, 0, b[i].hover);
}

/* A whole window drawn off screen, then shown (no flicker; its EDIT children paint themselves) */
static void ui_paint(HWND h, void (*draw)(HDC, const RECT *))
{
    PAINTSTRUCT ps;
    HDC dc = BeginPaint(h, &ps), mem = CreateCompatibleDC(dc);
    RECT r;
    HBITMAP bm;
    HGDIOBJ old;
    GetClientRect(h, &r);
    bm = CreateCompatibleBitmap(dc, r.right, r.bottom);
    old = SelectObject(mem, bm);
    ui_background(mem, &r);
    SetBkMode(mem, TRANSPARENT);
    draw(mem, &r);
    BitBlt(dc, 0, 0, r.right, r.bottom, mem, 0, 0, SRCCOPY);
    SelectObject(mem, old);
    DeleteObject(bm);
    DeleteDC(mem);
    EndPaint(h, &ps);
}

/* The height ui_note_box takes for this text at this width */
static int ui_note_h(int w, const char *text)
{
    HDC dc = CreateCompatibleDC(NULL);
    HBITMAP bm = CreateCompatibleBitmap(GetDC(NULL), w + 8, 600);
    HGDIOBJ old = SelectObject(dc, bm);
    RECT r = { 0, 0, w, 600 };
    int h = ui_note_box(dc, &g_uf, &r, text);
    SelectObject(dc, old);
    DeleteObject(bm);
    DeleteDC(dc);
    return h;
}

/* A text box: a dark rounded box, the EDIT inside it */
static void ui_edit_box(HDC dc, const RECT *r, int focused)
{
    ui_round(dc, r, ui_px(&g_uf, 8), UI_BOX, focused ? UI_EDGE : UI_BOX_EDGE, focused ? 2 : 1);
}

static HWND ui_edit(HWND p, const RECT *box, DWORD style, int id)
{
    int ih = ui_px(&g_uf, 22);
    HWND c = CreateWindowExW(0, L"EDIT", L"", WS_CHILD | WS_VISIBLE | WS_TABSTOP | ES_AUTOHSCROLL | style,
                             box->left + ui_px(&g_uf, 12), box->top + (box->bottom - box->top - ih) / 2,
                             box->right - box->left - ui_px(&g_uf, 24), ih, p, (HMENU)(INT_PTR)id, GetModuleHandleW(NULL), NULL);
    SendMessageW(c, WM_SETFONT, (WPARAM)g_uf.body, TRUE);
    return c;
}

static HWND ui_window(const wchar_t *cls, WNDPROC proc, const wchar_t *title, int w, int h, DWORD style, DWORD ex)
{
    WNDCLASSW wc;
    RECT r = { 0, 0, w, h };
    memset(&wc, 0, sizeof wc);
    wc.lpfnWndProc = proc;
    wc.hInstance = GetModuleHandleW(NULL);
    wc.hIcon = g_ico_l;
    wc.hCursor = LoadCursor(NULL, IDC_ARROW);
    wc.lpszClassName = cls;
    RegisterClassW(&wc);
    AdjustWindowRectEx(&r, style, FALSE, ex);
    return CreateWindowExW(ex, cls, title, style | WS_CLIPCHILDREN,
                           (GetSystemMetrics(SM_CXSCREEN) - (r.right - r.left)) / 2, (GetSystemMetrics(SM_CYSCREEN) - (r.bottom - r.top)) / 2,
                           r.right - r.left, r.bottom - r.top, NULL, NULL, wc.hInstance, NULL);
}

/* ---- what the server prints: a pipe in place of stdout, read here into the console and lobby.log ---- */

static void tray_log_open(void)
{
    char p[600], old[620];
    LARGE_INTEGER sz;
    path_of(p, sizeof p, "lobby.log");
    g_logf = CreateFileA(p, FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (g_logf != INVALID_HANDLE_VALUE && GetFileSizeEx(g_logf, &sz) && sz.QuadPart > 8 * 1024 * 1024) {   /* keep one older log */
        CloseHandle(g_logf);
        snprintf(old, sizeof old, "%s.1", p);
        MoveFileExA(p, old, MOVEFILE_REPLACE_EXISTING);
        g_logf = CreateFileA(p, FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    }
}

static DWORD WINAPI tray_pipe_thread(LPVOID a)
{
    HANDLE rd = (HANDLE)a;
    char b[4096];
    DWORD got, w;
    while (ReadFile(rd, b, sizeof b, &got, NULL) && got) {
        if (g_logf != INVALID_HANDLE_VALUE) WriteFile(g_logf, b, got, &w, NULL);
        EnterCriticalSection(&g_tlock);
        if (g_pend_n + got > g_pend_cap) {
            size_t c = g_pend_cap ? g_pend_cap : 8192;
            while (c < g_pend_n + got) c *= 2;
            g_pend = (char *)realloc(g_pend, c);
            g_pend_cap = c;
        }
        memcpy(g_pend + g_pend_n, b, got);
        g_pend_n += got;
        {   /* the tail, for a start that fails */
            size_t tl = strlen(g_tail), add = got < sizeof g_tail - 1 ? got : sizeof g_tail - 1;
            if (tl + add >= sizeof g_tail) { size_t drop = tl + add - (sizeof g_tail - 1); memmove(g_tail, g_tail + drop, tl - drop + 1); tl -= drop; }
            memcpy(g_tail + tl, b + got - add, add);
            g_tail[tl + add] = 0;
        }
        LeaveCriticalSection(&g_tlock);
        if (g_tw) PostMessageA(g_tw, WM_LOGTEXT, 0, 0);
    }
    return 0;
}

static void tray_capture_stdout(void)
{
    HANDLE rd, wr, th;
    SECURITY_ATTRIBUTES sa = { sizeof sa, NULL, FALSE };
    int fd;
    if (!CreatePipe(&rd, &wr, &sa, 0)) return;
    fd = _open_osfhandle((intptr_t)wr, _O_TEXT);
    if (fd < 0) return;
    if (!freopen("NUL", "w", stdout)) return;       /* a FILE with a descriptor of its own, then the pipe under it */
    _dup2(fd, _fileno(stdout));
    if (freopen("NUL", "w", stderr)) _dup2(fd, _fileno(stderr));
    setvbuf(stdout, NULL, _IONBF, 0);
    th = CreateThread(NULL, 0, tray_pipe_thread, rd, 0, NULL);
    if (th) CloseHandle(th);
}

/* ---- the server's side: called from its loop ---- */

static void tray_server_tick(void)
{
    static long long last;
    long long t = now_ms();
    char tip[128];
    int people;
    if (!g_tw) return;                              /* -cli: no icon */
    if (!g_srv_up) { g_srv_up = 1; if (g_tw) PostMessageA(g_tw, WM_SRV_UP, 0, 0); }
    if (t - last < 1000) return;
    last = t;
    people = room_count();
    InterlockedExchange(&g_people, people);
    if (g_m.state == MS_RUNNING) snprintf(tip, sizeof tip, "%d in the room, %s vs %s", people, g_m.name[0], g_m.name[1]);
    else snprintf(tip, sizeof tip, "%d in the room%s", people, S.paused ? ", line paused" : "");
    EnterCriticalSection(&g_tlock);
    snprintf(g_tip, sizeof g_tip, "%s", tip);
    LeaveCriticalSection(&g_tlock);
}

static void tray_cmd_push(const char *line)
{
    CMD_LOCK();
    if ((g_cmd_head + 1) % 16 != g_cmd_tail) { snprintf(g_cmd[g_cmd_head], sizeof g_cmd[0], "%s", line); g_cmd_head = (g_cmd_head + 1) % 16; }
    CMD_UNLOCK();
}

static DWORD WINAPI tray_server_thread(LPVOID a)
{
    int r;
    (void)a;
    r = server_main(g_tray_argc, g_tray_argv);
    fflush(stdout);
    Sleep(150);                                     /* the pipe's last lines reach the console first */
    if (g_tw) PostMessageA(g_tw, WM_SRV_DONE, (WPARAM)r, 0);
    return 0;
}

/* ---- the icon ---- */

static void tray_icon(DWORD op, int balloon)
{
    NOTIFYICONDATAW n;
    char tip[128];
    memset(&n, 0, sizeof n);
    n.cbSize = sizeof n;
    n.hWnd = g_tw;
    n.uID = 1;
    n.uFlags = NIF_MESSAGE | NIF_ICON | NIF_TIP | NIF_SHOWTIP;
    n.uCallbackMessage = WM_TRAY;
    n.hIcon = g_ico_s;
    EnterCriticalSection(&g_tlock);
    snprintf(tip, sizeof tip, "MvC2 server: %s\n%s", S.name, g_srv_up ? (g_tip[0] ? g_tip : "running") : "starting");
    LeaveCriticalSection(&g_tlock);
    MultiByteToWideChar(CP_UTF8, 0, tip, -1, n.szTip, ARRAYSIZE(n.szTip));
    n.szTip[ARRAYSIZE(n.szTip) - 1] = 0;
    if (balloon) {
        n.uFlags |= NIF_INFO;
        n.dwInfoFlags = NIIF_INFO | NIIF_RESPECT_QUIET_TIME;
        wcscpy_s(n.szInfoTitle, ARRAYSIZE(n.szInfoTitle), L"MvC2 server is running");
        wcscpy_s(n.szInfo, ARRAYSIZE(n.szInfo), L"Right-click this icon for the console, the web page, or to quit.");
    }
    if (op == NIM_DELETE) { Shell_NotifyIconW(NIM_DELETE, &n); return; }
    if (!Shell_NotifyIconW(op, &n) && op == NIM_MODIFY) Shell_NotifyIconW(NIM_ADD, &n);
    if (op == NIM_ADD) { n.uVersion = NOTIFYICON_VERSION_4; Shell_NotifyIconW(NIM_SETVERSION, &n); }
}

/* "<this PC's address>:<port>", the one other PCs on its network join (the address the default route leaves from). */
/* This PC's address on the way out (no packet is sent) */
static void tray_lan_ip(char *ip, size_t n)
{
    SOCKET s = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    struct sockaddr_in a, me;
    int len = sizeof me;
    snprintf(ip, n, "127.0.0.1");
    memset(&a, 0, sizeof a);
    a.sin_family = AF_INET;
    a.sin_port = htons(53);
    inet_pton(AF_INET, "192.0.2.1", &a.sin_addr);
    if (s != INVALID_SOCKET) {
        if (!connect(s, (struct sockaddr *)&a, sizeof a) && !getsockname(s, (struct sockaddr *)&me, &len))
            inet_ntop(AF_INET, &me.sin_addr, ip, (socklen_t)n);
        closesocket(s);
    }
}

static void tray_join_address(char *out, size_t n)
{
    char ip[64];
    tray_lan_ip(ip, sizeof ip);
    snprintf(out, n, "%s:%d", ip, S.port);
}

static void tray_copy(const char *s)
{
    int wn = MultiByteToWideChar(CP_UTF8, 0, s, -1, NULL, 0);
    HGLOBAL h = GlobalAlloc(GMEM_MOVEABLE, (SIZE_T)wn * sizeof(wchar_t));
    if (!h) return;
    MultiByteToWideChar(CP_UTF8, 0, s, -1, (wchar_t *)GlobalLock(h), wn);
    GlobalUnlock(h);
    if (OpenClipboard(g_tw)) { EmptyClipboard(); if (!SetClipboardData(CF_UNICODETEXT, h)) GlobalFree(h); CloseClipboard(); }
    else GlobalFree(h);
}

/* Start with Windows: this exe (and its --data, if one was given) in the user's Run key. */
static void tray_run_cmd(char *out, size_t n)
{
    char exe[MAX_PATH];
    int i;
    GetModuleFileNameA(NULL, exe, sizeof exe);
    snprintf(out, n, "\"%s\"", exe);
    for (i = 1; i + 1 < g_tray_argc; i++)
        if (!strcmp(g_tray_argv[i], "--data") || !strcmp(g_tray_argv[i], "--port")) {
            size_t l = strlen(out);
            snprintf(out + l, n - l, " %s \"%s\"", g_tray_argv[i], g_tray_argv[i + 1]);
            i++;
        }
}

static int tray_startup_on(void)
{
    char v[1024], want[1024];
    DWORD sz = sizeof v, type = 0;
    HKEY k;
    int on = 0;
    if (RegOpenKeyExA(HKEY_CURRENT_USER, RUN_KEY, 0, KEY_QUERY_VALUE, &k) != ERROR_SUCCESS) return 0;
    if (RegQueryValueExA(k, RUN_VALUE, NULL, &type, (BYTE *)v, &sz) == ERROR_SUCCESS && type == REG_SZ) {
        v[sizeof v - 1] = 0;
        tray_run_cmd(want, sizeof want);
        on = !_stricmp(v, want) ? 1 : 2;           /* 2: on, for another copy of the server */
    }
    RegCloseKey(k);
    return on;
}

static void tray_startup_set(int on)
{
    HKEY k;
    char cmd[1024];
    if (RegCreateKeyExA(HKEY_CURRENT_USER, RUN_KEY, 0, NULL, 0, KEY_SET_VALUE, NULL, &k, NULL) != ERROR_SUCCESS) return;
    if (on) {
        tray_run_cmd(cmd, sizeof cmd);
        RegSetValueExA(k, RUN_VALUE, 0, REG_SZ, (const BYTE *)cmd, (DWORD)strlen(cmd) + 1);
        logf_("tray: starts with Windows (%s)", cmd);
    } else {
        RegDeleteValueA(k, RUN_VALUE);
        logf_("tray: no longer starts with Windows");
    }
    RegCloseKey(k);
}

/* ---- the web page: a first password, then opened signed in (a one-time code) ---- */

static void pw_show(int after);
static void qr_show(void);

static void tray_web_open(void)
{
    char url[96], code[25];
    web_code_new(code);
    snprintf(url, sizeof url, "http://localhost:%d/k/%s", S.web_port, code);
    ShellExecuteA(NULL, "open", url, NULL, NULL, SW_SHOWNORMAL);
}

static void tray_web(void)
{
    if (!g_srv_up) return;
    if (!g_web_has_pw) pw_show(1);
    else tray_web_open();
}

static void tray_qr(void)
{
    if (!g_srv_up) return;
    if (!g_web_has_pw) pw_show(2);
    else qr_show();
}

/* g_tw's timer after OK in the password window: on once the server has the password */
static void pw_wait_tick(void)
{
    if (g_web_has_pw) {
        KillTimer(g_tw, T_PW_WAIT);
        if (g_pw_after == 2) qr_show(); else tray_web_open();
    } else if (++g_pw_wait > 80) {
        KillTimer(g_tw, T_PW_WAIT);
        MessageBoxA(NULL, "The server did not take the password. Try again, or look in the console.", "MvC2 server", MB_OK | MB_ICONWARNING);
    }
}

/* "Open the web page (create a password to enable)": two password boxes; OK gives it to the server */
static const char PW_NOTE[] = "Create a password for the server's web page, where you run the room. You sign in with it from a "
                              "browser on this PC or another one. The QR code in the tray's menu signs your phone in without it.";
static RECT g_pw_band, g_pw_note, g_pw_box1, g_pw_box2, g_pw_lab1, g_pw_lab2, g_pw_errr;
static UiBtn g_pw_btn[2];                     /* OK, CANCEL */
static char g_pw_err[120];

static void pw_ok(void)
{
    wchar_t w1[160], w2[160];
    char pw[400], cmd[420];
    const char *err = NULL;
    GetWindowTextW(g_pw1, w1, ARRAYSIZE(w1));
    GetWindowTextW(g_pw2, w2, ARRAYSIZE(w2));
    pw[0] = 0;
    WideCharToMultiByte(CP_UTF8, 0, w1, -1, pw, sizeof pw, NULL, NULL);
    if (wcscmp(w1, w2)) err = "The two passwords are not the same. Try again.";
    else if (strlen(pw) < 8) err = "A password needs at least 8 characters.";
    else if (strlen(pw) > 127) err = "That password is too long (127 characters at most).";
    if (err) { snprintf(g_pw_err, sizeof g_pw_err, "%s", err); InvalidateRect(g_pw, NULL, FALSE); }
    else {
        snprintf(cmd, sizeof cmd, "\x1e" "PW %s", pw);
        tray_cmd_push(cmd);
        g_pw_wait = 0;
        SetTimer(g_tw, T_PW_WAIT, 100, NULL);
        DestroyWindow(g_pw);
    }
    SecureZeroMemory(w1, sizeof w1); SecureZeroMemory(w2, sizeof w2);
    SecureZeroMemory(pw, sizeof pw); SecureZeroMemory(cmd, sizeof cmd);
}

static void pw_draw(HDC dc, const RECT *r)
{
    HWND f = GetFocus();
    (void)r;
    ui_header(dc, &g_uf, &g_pw_band, "MVC2 RECOMP SERVER", "WEB PAGE PASSWORD", NULL, 0, 0, -1, NULL);
    ui_note_box(dc, &g_uf, &g_pw_note, PW_NOTE);
    ui_text(dc, g_uf.head, UI_TEXT, &g_pw_lab1, "PASSWORD (8 CHARACTERS OR MORE)", DT_LEFT | DT_BOTTOM | DT_SINGLELINE);
    ui_edit_box(dc, &g_pw_box1, f == g_pw1);
    ui_text(dc, g_uf.head, UI_TEXT, &g_pw_lab2, "THE SAME AGAIN", DT_LEFT | DT_BOTTOM | DT_SINGLELINE);
    ui_edit_box(dc, &g_pw_box2, f == g_pw2);
    if (g_pw_err[0]) ui_text(dc, g_uf.body, UI_RED_HOT, &g_pw_errr, g_pw_err, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
    ui_btns_draw(dc, g_pw_btn, 2);
}
static void pw_paint_cb(HDC dc, const RECT *r) { pw_draw(dc, r); }

static LRESULT CALLBACK pw_proc(HWND h, UINT m, WPARAM w, LPARAM l)
{
    switch (m) {
    case WM_ERASEBKGND: return 1;
    case WM_PAINT: ui_paint(h, pw_paint_cb); return 0;
    case WM_CTLCOLOREDIT:
        SetBkColor((HDC)w, UI_BOX);
        SetTextColor((HDC)w, UI_WHITE);
        return (LRESULT)g_box;
    case WM_MOUSEMOVE: case WM_MOUSELEAVE: ui_btn_mouse(h, m, l, g_pw_btn, 2); return 0;
    case WM_SETCURSOR:
        if (LOWORD(l) == HTCLIENT) {
            POINT p; GetCursorPos(&p); ScreenToClient(h, &p);
            if (ui_btn_at(g_pw_btn, 2, p.x, p.y) >= 0) { SetCursor(g_hand); return TRUE; }
        }
        break;
    case WM_LBUTTONUP:
        switch (ui_btn_at(g_pw_btn, 2, (short)LOWORD(l), (short)HIWORD(l))) {
        case 0: pw_ok(); break;
        case 1: DestroyWindow(h); break;
        }
        return 0;
    case WM_COMMAND:
        if (LOWORD(w) == IDOK) { pw_ok(); return 0; }
        if (LOWORD(w) == IDCANCEL) { DestroyWindow(h); return 0; }
        if (HIWORD(w) == EN_SETFOCUS || HIWORD(w) == EN_KILLFOCUS) InvalidateRect(h, NULL, FALSE);   /* the focused box's edge */
        break;
    case WM_CLOSE: DestroyWindow(h); return 0;
    case WM_DESTROY: g_pw = NULL; return 0;
    }
    return DefWindowProcW(h, m, w, l);
}

static void pw_show(int after)
{
    g_pw_after = after;
    if (!g_pw) {
        int W = ui_px(&g_uf, 640), pad = ui_px(&g_uf, 30), y, bh = ui_px(&g_uf, 40), eh = ui_px(&g_uf, 40), lh = ui_px(&g_uf, 26);
        SetRect(&g_pw_band, pad, ui_px(&g_uf, 18), W - pad, ui_px(&g_uf, 100));
        y = g_pw_band.bottom + ui_px(&g_uf, 10);
        SetRect(&g_pw_note, pad, y, W - pad, y + 10);
        g_pw_note.bottom = y + ui_note_h(W - 2 * pad, PW_NOTE);
        y = g_pw_note.bottom + ui_px(&g_uf, 14);
        SetRect(&g_pw_lab1, pad, y, W - pad, y + lh); y += lh + ui_px(&g_uf, 4);
        SetRect(&g_pw_box1, pad, y, W - pad, y + eh); y += eh + ui_px(&g_uf, 12);
        SetRect(&g_pw_lab2, pad, y, W - pad, y + lh); y += lh + ui_px(&g_uf, 4);
        SetRect(&g_pw_box2, pad, y, W - pad, y + eh); y += eh + ui_px(&g_uf, 6);
        SetRect(&g_pw_errr, pad, y, W - pad, y + lh); y += lh + ui_px(&g_uf, 10);
        memset(g_pw_btn, 0, sizeof g_pw_btn);
        SetRect(&g_pw_btn[1].r, W - pad - ui_px(&g_uf, 150), y, W - pad, y + bh);
        SetRect(&g_pw_btn[0].r, g_pw_btn[1].r.left - ui_px(&g_uf, 12) - ui_px(&g_uf, 150), y, g_pw_btn[1].r.left - ui_px(&g_uf, 12), y + bh);
        g_pw_btn[0].text = "OK"; g_pw_btn[0].primary = 1; g_pw_btn[0].shown = 1;
        g_pw_btn[1].text = "CANCEL"; g_pw_btn[1].shown = 1;
        y += bh + pad;
        g_pw_err[0] = 0;
        g_pw = ui_window(L"MvC2ServerPassword", pw_proc, L"MvC2 server: the web page's password", W, y,
                         WS_CAPTION | WS_SYSMENU, WS_EX_TOPMOST);
        g_pw1 = ui_edit(g_pw, &g_pw_box1, ES_PASSWORD, ID_PW1);
        g_pw2 = ui_edit(g_pw, &g_pw_box2, ES_PASSWORD, ID_PW2);
    }
    ShowWindow(g_pw, SW_SHOW);
    SetForegroundWindow(g_pw);
    SetFocus(g_pw1);
}

/* ---- the QR code: a one-time sign-in link for a phone on this PC's network ---- */

static const char QR_NOTE[] = "Scan this with your phone's camera. It opens the server's web page signed in as the operator, "
                              "with no password. The code works once and changes every 2 minutes.";
static char g_qkey[25], g_qurl[160], g_qshown[96], g_qlast[120];
static uint64_t g_qt;
static QrCode g_qcode;
static int g_qlan_was = -1;
static RECT g_q_band, g_q_note, g_q_card, g_q_addr, g_q_last, g_q_warn;
static UiBtn g_q_btn[1];                      /* LET THE LOCAL NETWORK IN */

static void qr_new(void)
{
    char ip[64];
    tray_lan_ip(ip, sizeof ip);
    web_code_new(g_qkey);
    snprintf(g_qshown, sizeof g_qshown, "http://%s:%d/", ip, S.web_port);
    snprintf(g_qurl, sizeof g_qurl, "http://%s:%d/k/%s", ip, S.web_port, g_qkey);
    if (!qr_encode(g_qurl, &g_qcode)) g_qcode.size = 0;
    g_qt = now_ms();
    if (g_qw) InvalidateRect(g_qw, NULL, FALSE);
}

static void qr_tick(void)
{
    char who[64];
    int st = web_code_state(g_qkey, who, sizeof who);
    if (st == 1) { snprintf(g_qlast, sizeof g_qlast, "Signed in: the browser at %s", who); qr_new(); }
    else if (st < 0 || now_ms() - g_qt > 120000) qr_new();
    if (g_qlan_was != g_web_lan) {
        g_qlan_was = g_web_lan;
        g_q_btn[0].shown = !g_web_lan;
        g_q_btn[0].text = "LET THE LOCAL NETWORK IN";
        InvalidateRect(g_qw, NULL, FALSE);
    }
}

static void qr_draw(HDC dc, const RECT *r)
{
    (void)r;
    ui_header(dc, &g_uf, &g_q_band, "MVC2 RECOMP SERVER", "PHONE SIGN-IN", NULL, 0, 0, -1, NULL);
    ui_note_box(dc, &g_uf, &g_q_note, QR_NOTE);
    ui_round(dc, &g_q_card, ui_px(&g_uf, 14), RGB(255, 255, 255), UI_EDGE, 3);
    if (g_qcode.size) {
        int n = g_qcode.size + 8, sc = (g_q_card.right - g_q_card.left - ui_px(&g_uf, 8)) / n, x0, y0, x, y;
        HBRUSH black = CreateSolidBrush(RGB(0, 0, 0));
        x0 = g_q_card.left + (g_q_card.right - g_q_card.left - sc * g_qcode.size) / 2;
        y0 = g_q_card.top + (g_q_card.bottom - g_q_card.top - sc * g_qcode.size) / 2;
        for (y = 0; y < g_qcode.size; y++)
            for (x = 0; x < g_qcode.size; x++)
                if (g_qcode.m[y][x]) { RECT m = { x0 + x * sc, y0 + y * sc, x0 + (x + 1) * sc, y0 + (y + 1) * sc }; FillRect(dc, &m, black); }
        DeleteObject(black);
    }
    ui_text(dc, g_uf.head, UI_WHITE, &g_q_addr, g_qshown, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
    if (g_qlast[0]) ui_text(dc, g_uf.body, RGB(120, 230, 140), &g_q_last, g_qlast, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
    if (!g_web_lan)
        ui_text(dc, g_uf.body, UI_YELLOW, &g_q_warn, "The web page answers this PC only, so a phone cannot open it yet.",
                DT_CENTER | DT_WORDBREAK);
    else
        ui_text(dc, g_uf.fine, UI_DIM, &g_q_warn, "The phone must be on this PC's network (its Wi-Fi). If the page does not open, "
                "let mvc2_server through Windows Firewall on private networks.", DT_CENTER | DT_WORDBREAK);
    ui_btns_draw(dc, g_q_btn, 1);
}

static LRESULT CALLBACK qr_proc(HWND h, UINT m, WPARAM w, LPARAM l)
{
    switch (m) {
    case WM_ERASEBKGND: return 1;
    case WM_PAINT: ui_paint(h, qr_draw); return 0;
    case WM_TIMER: qr_tick(); return 0;
    case WM_MOUSEMOVE: case WM_MOUSELEAVE: ui_btn_mouse(h, m, l, g_q_btn, 1); return 0;
    case WM_SETCURSOR:
        if (LOWORD(l) == HTCLIENT) {
            POINT p; GetCursorPos(&p); ScreenToClient(h, &p);
            if (ui_btn_at(g_q_btn, 1, p.x, p.y) >= 0) { SetCursor(g_hand); return TRUE; }
        }
        break;
    case WM_LBUTTONUP:
        if (ui_btn_at(g_q_btn, 1, (short)LOWORD(l), (short)HIWORD(l)) == 0) {
            g_q_btn[0].text = "ONE MOMENT...";
            InvalidateRect(h, NULL, FALSE);
            tray_cmd_push("\x1e" "LAN");
        }
        return 0;
    case WM_COMMAND:
        if (LOWORD(w) == IDCANCEL) { DestroyWindow(h); return 0; }
        break;
    case WM_CLOSE: DestroyWindow(h); return 0;
    case WM_DESTROY: KillTimer(h, 1); g_qw = NULL; g_qlan_was = -1; return 0;
    }
    return DefWindowProcW(h, m, w, l);
}

static void qr_show(void)
{
    if (!g_qw) {
        int W = ui_px(&g_uf, 560), pad = ui_px(&g_uf, 30), y, cs = ui_px(&g_uf, 380), lh = ui_px(&g_uf, 28);
        SetRect(&g_q_band, pad, ui_px(&g_uf, 18), W - pad, ui_px(&g_uf, 100));
        y = g_q_band.bottom + ui_px(&g_uf, 10);
        SetRect(&g_q_note, pad, y, W - pad, y + ui_note_h(W - 2 * pad, QR_NOTE));
        y = g_q_note.bottom + ui_px(&g_uf, 16);
        SetRect(&g_q_card, (W - cs) / 2, y, (W + cs) / 2, y + cs); y += cs + ui_px(&g_uf, 10);
        SetRect(&g_q_addr, pad, y, W - pad, y + lh); y += lh;
        SetRect(&g_q_last, pad, y, W - pad, y + lh); y += lh + ui_px(&g_uf, 4);
        SetRect(&g_q_warn, pad, y, W - pad, y + ui_px(&g_uf, 44)); y += ui_px(&g_uf, 48);
        memset(g_q_btn, 0, sizeof g_q_btn);
        SetRect(&g_q_btn[0].r, (W - ui_px(&g_uf, 320)) / 2, y, (W + ui_px(&g_uf, 320)) / 2, y + ui_px(&g_uf, 42));
        g_q_btn[0].primary = 1;
        g_q_btn[0].text = "LET THE LOCAL NETWORK IN";
        y += ui_px(&g_uf, 42) + pad;
        g_qw = ui_window(L"MvC2ServerQR", qr_proc, L"MvC2 server: sign in on your phone", W, y,
                         WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX, 0);
        g_qlast[0] = 0;
        qr_new();
        qr_tick();
        SetTimer(g_qw, 1, 1000, NULL);
    }
    ShowWindow(g_qw, IsIconic(g_qw) ? SW_RESTORE : SW_SHOW);
    SetForegroundWindow(g_qw);
}

static void tray_quit(void)
{
    LONG p = g_people;
    if (!g_srv_up) { PostMessageA(g_tw, WM_SRV_DONE, 0, 0); return; }
    if (p > 0) {
        char q[160];
        snprintf(q, sizeof q, "%ld %s in the room. Stop the server? Everyone is dropped, and a match in progress is void.", (long)p,
                 p == 1 ? "person is" : "people are");
        if (MessageBoxA(g_cw && IsWindowVisible(g_cw) ? g_cw : NULL, q, "MvC2 server", MB_YESNO | MB_ICONQUESTION | MB_DEFBUTTON2 | MB_SETFOREGROUND) != IDYES)
            return;
    }
    tray_cmd_push("quit");
}

/* ---- the console window: the log, a line for commands ---- */

static void con_append(const char *s, size_t n)
{
    int len, wn, i, o;
    wchar_t *w, *crlf;
    if (!g_clog || !n) return;
    wn = MultiByteToWideChar(CP_UTF8, 0, s, (int)n, NULL, 0);
    w = (wchar_t *)malloc(((size_t)wn + 1) * sizeof(wchar_t));
    crlf = (wchar_t *)malloc(((size_t)wn * 2 + 1) * sizeof(wchar_t));
    if (!w || !crlf) { free(w); free(crlf); return; }
    MultiByteToWideChar(CP_UTF8, 0, s, (int)n, w, wn);
    for (i = o = 0; i < wn; i++) { if (w[i] == L'\r') continue; if (w[i] == L'\n') crlf[o++] = L'\r'; crlf[o++] = w[i]; }
    crlf[o] = 0;
    len = GetWindowTextLengthW(g_clog);
    if (len > 600000) {                             /* the newest half stays */
        SendMessageW(g_clog, EM_SETSEL, 0, len / 2);
        SendMessageW(g_clog, EM_REPLACESEL, FALSE, (LPARAM)L"");
        len = GetWindowTextLengthW(g_clog);
    }
    SendMessageW(g_clog, EM_SETSEL, len, len);
    SendMessageW(g_clog, EM_REPLACESEL, FALSE, (LPARAM)crlf);
    SendMessageW(g_clog, EM_SCROLLCARET, 0, 0);
    free(w);
    free(crlf);
}

static void con_send(void)
{
    char line[512];
    wchar_t w[512];
    GetWindowTextW(g_cin, w, ARRAYSIZE(w));
    WideCharToMultiByte(CP_UTF8, 0, w, -1, line, sizeof line, NULL, NULL);
    SetWindowTextW(g_cin, L"");
    if (!line[0]) return;
    if (g_nchist == 0 || strcmp(g_chist[(g_nchist - 1) % 32], line)) { snprintf(g_chist[g_nchist % 32], sizeof g_chist[0], "%s", line); g_nchist++; }
    g_chpos = g_nchist;
    {
        char echo[600];
        snprintf(echo, sizeof echo, "> %s\n", line);
        con_append(echo, strlen(echo));
    }
    if (!strcmp(line, "quit")) { tray_quit(); return; }   /* asks first, as the menu's Quit does */
    if (!strcmp(line, "clear") || !strcmp(line, "cls")) { SetWindowTextW(g_clog, L""); return; }
    tray_cmd_push(line);
}

static LRESULT CALLBACK con_input_proc(HWND h, UINT m, WPARAM w, LPARAM l)
{
    if (m == WM_KEYDOWN && w == VK_RETURN) { con_send(); return 0; }
    if (m == WM_CHAR && (w == '\r' || w == '\n')) return 0;
    if (m == WM_KEYDOWN && (w == VK_UP || w == VK_DOWN) && g_nchist) {
        int lo = g_nchist > 32 ? g_nchist - 32 : 0;
        g_chpos += w == VK_UP ? -1 : 1;
        if (g_chpos < lo) g_chpos = lo;
        if (g_chpos > g_nchist) g_chpos = g_nchist;
        if (g_chpos == g_nchist) SetWindowTextW(h, L"");
        else {
            wchar_t t[256];
            MultiByteToWideChar(CP_UTF8, 0, g_chist[g_chpos % 32], -1, t, ARRAYSIZE(t));
            SetWindowTextW(h, t);
            SendMessageW(h, EM_SETSEL, wcslen(t), wcslen(t));
        }
        return 0;
    }
    return CallWindowProcW(g_in_proc, h, m, w, l);
}

static RECT g_c_band, g_c_logbox, g_c_inbox;
static UiBtn g_c_btn[1];                      /* SEND */

static void con_layout(HWND h)
{
    RECT r;
    int pad = ui_px(&g_uf, 20), ih = ui_px(&g_uf, 40), bw = ui_px(&g_uf, 120), in = ui_px(&g_uf, 10);
    GetClientRect(h, &r);
    SetRect(&g_c_band, pad + ui_px(&g_uf, 10), ui_px(&g_uf, 14), r.right - pad, ui_px(&g_uf, 96));
    SetRect(&g_c_logbox, pad, g_c_band.bottom + ui_px(&g_uf, 8), r.right - pad, r.bottom - 2 * pad - ih + ui_px(&g_uf, 8));
    SetRect(&g_c_inbox, pad, r.bottom - pad - ih, r.right - 2 * pad - bw + ui_px(&g_uf, 8), r.bottom - pad);
    SetRect(&g_c_btn[0].r, r.right - pad - bw, r.bottom - pad - ih, r.right - pad, r.bottom - pad);
    g_c_btn[0].text = "SEND"; g_c_btn[0].primary = 1; g_c_btn[0].shown = 1;
    MoveWindow(g_clog, g_c_logbox.left + in, g_c_logbox.top + in, g_c_logbox.right - g_c_logbox.left - 2 * in,
               g_c_logbox.bottom - g_c_logbox.top - 2 * in, TRUE);
    MoveWindow(g_cin, g_c_inbox.left + ui_px(&g_uf, 12), g_c_inbox.top + (ih - ui_px(&g_uf, 22)) / 2,
               g_c_inbox.right - g_c_inbox.left - ui_px(&g_uf, 24), ui_px(&g_uf, 22), TRUE);
    InvalidateRect(h, NULL, FALSE);
}

static void con_draw(HDC dc, const RECT *r)
{
    char title[96];
    (void)r;
    snprintf(title, sizeof title, "CONSOLE");
    ui_header(dc, &g_uf, &g_c_band, S.name, title, NULL, 0, 0, -1, NULL);
    ui_round(dc, &g_c_logbox, ui_px(&g_uf, 10), UI_BOX, UI_BOX_EDGE, 1);
    ui_edit_box(dc, &g_c_inbox, GetFocus() == g_cin);
    ui_btns_draw(dc, g_c_btn, 1);
}

static LRESULT CALLBACK con_proc(HWND h, UINT m, WPARAM w, LPARAM l)
{
    switch (m) {
    case WM_SIZE: con_layout(h); return 0;
    case WM_ERASEBKGND: return 1;
    case WM_PAINT: ui_paint(h, con_draw); return 0;
    case WM_MOUSEMOVE: case WM_MOUSELEAVE: ui_btn_mouse(h, m, l, g_c_btn, 1); return 0;
    case WM_SETCURSOR:
        if (LOWORD(l) == HTCLIENT) {
            POINT p; GetCursorPos(&p); ScreenToClient(h, &p);
            if (ui_btn_at(g_c_btn, 1, p.x, p.y) >= 0) { SetCursor(g_hand); return TRUE; }
        }
        break;
    case WM_LBUTTONUP:
        if (ui_btn_at(g_c_btn, 1, (short)LOWORD(l), (short)HIWORD(l)) == 0) { con_send(); SetFocus(g_cin); }
        return 0;
    case WM_COMMAND:
        if (HIWORD(w) == EN_SETFOCUS || HIWORD(w) == EN_KILLFOCUS) InvalidateRect(h, NULL, FALSE);
        return 0;
    case WM_SETFOCUS: SetFocus(g_cin); return 0;
    case WM_CTLCOLORSTATIC: case WM_CTLCOLOREDIT:
        SetTextColor((HDC)w, (HWND)l == g_cin ? UI_WHITE : UI_TEXT);
        SetBkColor((HDC)w, UI_BOX);
        return (LRESULT)g_box;
    case WM_CLOSE: ShowWindow(h, SW_HIDE); return 0;   /* the server goes on: Quit is in the icon's menu */
    }
    return DefWindowProcW(h, m, w, l);
}

static void con_show(void)
{
    if (!g_cw) {
        WNDCLASSW wc;
        wchar_t title[128], name[80];
        memset(&wc, 0, sizeof wc);
        wc.lpfnWndProc = con_proc;
        wc.hInstance = GetModuleHandleW(NULL);
        wc.hIcon = g_ico_l;
        wc.hCursor = LoadCursor(NULL, IDC_ARROW);
        wc.hbrBackground = NULL;
        wc.lpszClassName = L"MvC2ServerConsole";
        RegisterClassW(&wc);
        MultiByteToWideChar(CP_UTF8, 0, S.name, -1, name, ARRAYSIZE(name));
        swprintf(title, ARRAYSIZE(title), L"MvC2 server: %ls", name);
        g_cw = CreateWindowExW(0, wc.lpszClassName, title, WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN, CW_USEDEFAULT, CW_USEDEFAULT, 1000, 640,
                               NULL, NULL, wc.hInstance, NULL);
        g_clog = CreateWindowExW(0, L"EDIT", L"", WS_CHILD | WS_VISIBLE | WS_VSCROLL | ES_MULTILINE | ES_READONLY | ES_AUTOVSCROLL,
                                 0, 0, 10, 10, g_cw, (HMENU)(INT_PTR)ID_LOG, wc.hInstance, NULL);
        g_cin = CreateWindowExW(0, L"EDIT", L"", WS_CHILD | WS_VISIBLE | WS_TABSTOP | ES_AUTOHSCROLL,
                                0, 0, 10, 10, g_cw, (HMENU)(INT_PTR)ID_INPUT, wc.hInstance, NULL);
        SendMessageW(g_clog, WM_SETFONT, (WPARAM)g_mono, TRUE);
        SendMessageW(g_cin, WM_SETFONT, (WPARAM)g_mono, TRUE);
        SendMessageW(g_clog, EM_SETLIMITTEXT, 0, 0);
        SendMessageW(g_cin, EM_SETCUEBANNER, TRUE, (LPARAM)L"A command for the server (help lists them), then Enter");
        g_in_proc = (WNDPROC)SetWindowLongPtrW(g_cin, GWLP_WNDPROC, (LONG_PTR)con_input_proc);
        con_layout(g_cw);
        {   /* what was printed before the window was opened: the log file has it all */
            char p[600];
            HANDLE f;
            path_of(p, sizeof p, "lobby.log");
            f = CreateFileA(p, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
            if (f != INVALID_HANDLE_VALUE) {
                LARGE_INTEGER sz;
                DWORD want, got = 0;
                char *b;
                GetFileSizeEx(f, &sz);
                want = sz.QuadPart > 200000 ? 200000 : (DWORD)sz.QuadPart;
                SetFilePointer(f, -(LONG)want, NULL, FILE_END);
                b = (char *)malloc(want + 1);
                if (b && ReadFile(f, b, want, &got, NULL)) {
                    char *s = b;
                    if (want == 200000) { while (s < b + got && *s != '\n') s++; if (s < b + got) s++; }   /* from a whole line */
                    con_append(s, (size_t)(b + got - s));
                }
                free(b);
                CloseHandle(f);
            }
        }
        EnterCriticalSection(&g_tlock);
        g_pend_n = 0;                               /* already in the log file read above */
        LeaveCriticalSection(&g_tlock);
    }
    ShowWindow(g_cw, IsIconic(g_cw) ? SW_RESTORE : SW_SHOW);
    SetForegroundWindow(g_cw);
    SetFocus(g_cin);
}

/* ---- the icon's window ---- */

static void tray_menu(int x, int y)
{
    HMENU m = CreatePopupMenu();
    int st = tray_startup_on();
    char addr[96], label[160];
    tray_join_address(addr, sizeof addr);
    snprintf(label, sizeof label, "Copy the join address (%s)", addr);
    AppendMenuA(m, MF_STRING, ID_CONSOLE, "Console");
    AppendMenuA(m, MF_STRING | (g_srv_up ? 0 : MF_GRAYED), ID_WEB,
                g_web_has_pw ? "Open the web page" : "Open the web page (create a password to enable)");
    AppendMenuA(m, MF_STRING | (g_srv_up ? 0 : MF_GRAYED), ID_QR, "QR code: sign in on your phone");
    AppendMenuA(m, MF_STRING, ID_COPY, label);
    AppendMenuA(m, MF_SEPARATOR, 0, NULL);
    AppendMenuA(m, MF_STRING | (st == 1 ? MF_CHECKED : 0), ID_STARTUP,
                st == 2 ? "Start with Windows (now another copy does)" : "Start with Windows");
    AppendMenuA(m, MF_SEPARATOR, 0, NULL);
    AppendMenuA(m, MF_STRING, ID_QUIT, "Quit");
    SetMenuDefaultItem(m, ID_CONSOLE, FALSE);
    SetForegroundWindow(g_tw);
    switch (TrackPopupMenu(m, TPM_RETURNCMD | TPM_RIGHTBUTTON | TPM_NONOTIFY, x, y, 0, g_tw, NULL)) {
    case ID_CONSOLE: con_show(); break;
    case ID_WEB: tray_web(); break;
    case ID_QR: tray_qr(); break;
    case ID_COPY: tray_copy(addr); break;
    case ID_STARTUP: tray_startup_set(st != 1); break;
    case ID_QUIT: tray_quit(); break;
    }
    PostMessageA(g_tw, WM_NULL, 0, 0);
    DestroyMenu(m);
}

static LRESULT CALLBACK tray_proc(HWND h, UINT m, WPARAM w, LPARAM l)
{
    if (m == g_taskbar_created && m) { tray_icon(NIM_ADD, 0); return 0; }   /* Explorer restarted */
    switch (m) {
    case WM_TRAY:
        switch (LOWORD(l)) {
        case WM_CONTEXTMENU: tray_menu((short)LOWORD(w), (short)HIWORD(w)); break;
        case WM_LBUTTONDBLCLK: case NIN_KEYSELECT: con_show(); break;
        }
        return 0;
    case WM_LOGTEXT: {
        char *b = NULL;
        size_t n = 0;
        EnterCriticalSection(&g_tlock);
        if (g_pend_n) { b = (char *)malloc(g_pend_n); if (b) { memcpy(b, g_pend, g_pend_n); n = g_pend_n; } g_pend_n = 0; }
        LeaveCriticalSection(&g_tlock);
        if (b) { con_append(b, n); free(b); }
        return 0;
    }
    case WM_SRV_UP:
        tray_icon(NIM_MODIFY, 1);
        SetTimer(h, 1, 2000, NULL);
        return 0;
    case WM_TIMER:
        if (w == T_PW_WAIT) pw_wait_tick();
        else tray_icon(NIM_MODIFY, 0);
        return 0;
    case WM_SRV_DONE:
        KillTimer(h, 1);
        tray_icon(NIM_DELETE, 0);
        if (!g_srv_up && w) {                       /* it never got going: say why */
            char msg[2400];
            EnterCriticalSection(&g_tlock);
            snprintf(msg, sizeof msg, "The MvC2 server could not start.\n\n%s", g_tail);
            LeaveCriticalSection(&g_tlock);
            MessageBoxA(NULL, msg, "MvC2 server", MB_OK | MB_ICONERROR | MB_SETFOREGROUND);
        }
        if (g_cw) DestroyWindow(g_cw);
        PostQuitMessage((int)w);
        return 0;
    }
    return DefWindowProcA(h, m, w, l);
}

/* One server per data folder: a second start says so instead of failing on the port. */
static HANDLE tray_single(void)
{
    char name[96], low[512];
    uint32_t hsh = 2166136261u;
    size_t i;
    HANDLE mx;
    snprintf(low, sizeof low, "%s", g_data);
    for (i = 0; low[i]; i++) hsh = (hsh ^ (uint8_t)tolower((unsigned char)(low[i] == '/' ? '\\' : low[i]))) * 16777619u;
    snprintf(name, sizeof name, "Local\\MvC2Server-%08x", hsh);
    mx = CreateMutexA(NULL, TRUE, name);
    if (mx && GetLastError() == ERROR_ALREADY_EXISTS) { CloseHandle(mx); return NULL; }
    return mx;
}

static int tray_main(int argc, char **argv)
{
    WNDCLASSA wc;
    MSG msg;
    HANDLE mx, th;
    int i;

    g_tray_argc = argc; g_tray_argv = argv;
    InitializeCriticalSection(&g_tlock);
    default_data_dir(argv[0]);
    for (i = 1; i + 1 < argc; i++) if (!strcmp(argv[i], "--data")) snprintf(g_data, sizeof g_data, "%s", argv[i + 1]);
    make_dir(g_data);
    mx = tray_single();
    if (!mx) {
        MessageBoxA(NULL, "The MvC2 server is already running from this folder: its icon is in the notification area (the "
                    "arrow beside the clock).", "MvC2 server", MB_OK | MB_ICONINFORMATION);
        return 1;
    }
    tray_log_open();
    tray_capture_stdout();
    g_ico_s = (HICON)LoadImageA(GetModuleHandleA(NULL), MAKEINTRESOURCEA(1), IMAGE_ICON, GetSystemMetrics(SM_CXSMICON), GetSystemMetrics(SM_CYSMICON), 0);
    g_ico_l = (HICON)LoadImageA(GetModuleHandleA(NULL), MAKEINTRESOURCEA(1), IMAGE_ICON, GetSystemMetrics(SM_CXICON), GetSystemMetrics(SM_CYICON), 0);
    if (!g_ico_s) g_ico_s = LoadIcon(NULL, IDI_APPLICATION);
    if (!g_ico_l) g_ico_l = g_ico_s;
    g_dark = CreateSolidBrush(RGB(14, 16, 28));
    g_mono = CreateFontA(-15, 0, 0, 0, FW_NORMAL, 0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, FIXED_PITCH, "Consolas");
    g_ui = CreateFontA(-14, 0, 0, 0, FW_NORMAL, 0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, "Segoe UI");
    ui_fonts_make(&g_uf, 0.8f);
    g_box = CreateSolidBrush(UI_BOX);
    g_hand = LoadCursor(NULL, IDC_HAND);
    g_web_tray = 1;                                 /* the first password comes from "Open the web page" */
    g_taskbar_created = RegisterWindowMessageA("TaskbarCreated");
    memset(&wc, 0, sizeof wc);
    wc.lpfnWndProc = tray_proc;
    wc.hInstance = GetModuleHandleA(NULL);
    wc.lpszClassName = "MvC2ServerTray";
    RegisterClassA(&wc);
    g_tw = CreateWindowExA(0, wc.lpszClassName, "MvC2 server", WS_OVERLAPPED, 0, 0, 0, 0, NULL, NULL, wc.hInstance, NULL);
    tray_icon(NIM_ADD, 0);
    th = CreateThread(NULL, 0, tray_server_thread, NULL, 0, NULL);
    if (!th) { tray_icon(NIM_DELETE, 0); return 1; }
    CloseHandle(th);
    while (GetMessageA(&msg, NULL, 0, 0) > 0) {
        if (g_cw && IsDialogMessageA(g_cw, &msg)) continue;
        if (g_pw && IsDialogMessageW(g_pw, &msg)) continue;
        if (g_qw && IsDialogMessageW(g_qw, &msg)) continue;
        TranslateMessage(&msg);
        DispatchMessageA(&msg);
    }
    if (g_logf != INVALID_HANDLE_VALUE) CloseHandle(g_logf);
    ReleaseMutex(mx);
    CloseHandle(mx);
    if (g_upd_restart) upd_again(NULL);              /* the updated server, with its icon */
    return (int)msg.wParam;
}

/* -cli and the service switches print: the terminal this was started from, else a console of its own. */
static int tray_wants_icon(int argc, char **argv)
{
    int i;
    for (i = 1; i < argc; i++)
        if (!strcmp(argv[i], "-cli") || !strcmp(argv[i], "--cli") || !strcmp(argv[i], "/cli") || !strcmp(argv[i], "--service") ||
            !strcmp(argv[i], "--install-service") || !strcmp(argv[i], "--uninstall-service") || !strcmp(argv[i], "--help") ||
            !strcmp(argv[i], "-h") || !strcmp(argv[i], "/?"))
            return 0;
    return 1;
}

static void tray_console(int argc, char **argv)
{
    int i, own = 0;
    for (i = 1; i < argc; i++) if (!strcmp(argv[i], "--service")) return;   /* the service manager's: no console */
    if (!AttachConsole(ATTACH_PARENT_PROCESS)) { AllocConsole(); own = 1; }
    if (!freopen("CONOUT$", "w", stdout)) return;
    if (!freopen("CONOUT$", "w", stderr)) { /* stdout is enough */ }
    if (!freopen("CONIN$", "r", stdin)) { /* no commands, then */ }
    SetConsoleOutputCP(CP_UTF8);
    if (own) SetConsoleTitleA("MvC2 server");
    else printf("\n");                              /* below the prompt the terminal has already printed */
}
