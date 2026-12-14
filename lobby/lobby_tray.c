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
#define ID_CONSOLE 1001
#define ID_WEB     1002
#define ID_COPY    1003
#define ID_STARTUP 1004
#define ID_QUIT    1005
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
static void tray_join_address(char *out, size_t n)
{
    SOCKET s = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    struct sockaddr_in a, me;
    int len = sizeof me;
    char ip[64] = "127.0.0.1";
    memset(&a, 0, sizeof a);
    a.sin_family = AF_INET;
    a.sin_port = htons(53);
    inet_pton(AF_INET, "192.0.2.1", &a.sin_addr);  /* nothing is sent: connect only picks the route */
    if (s != INVALID_SOCKET) {
        if (!connect(s, (struct sockaddr *)&a, sizeof a) && !getsockname(s, (struct sockaddr *)&me, &len))
            inet_ntop(AF_INET, &me.sin_addr, ip, sizeof ip);
        closesocket(s);
    }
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

static void tray_web(void)
{
    char url[64];
    snprintf(url, sizeof url, "http://localhost:%d/", S.web_port);
    ShellExecuteA(NULL, "open", url, NULL, NULL, SW_SHOWNORMAL);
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

static void con_layout(HWND h)
{
    RECT r;
    int pad = 8, ih = 28, bw = 80;
    GetClientRect(h, &r);
    MoveWindow(g_clog, pad, pad, r.right - 2 * pad, r.bottom - 3 * pad - ih, TRUE);
    MoveWindow(g_cin, pad, r.bottom - pad - ih, r.right - 3 * pad - bw, ih, TRUE);
    MoveWindow(g_csend, r.right - pad - bw, r.bottom - pad - ih, bw, ih, TRUE);
}

static LRESULT CALLBACK con_proc(HWND h, UINT m, WPARAM w, LPARAM l)
{
    switch (m) {
    case WM_SIZE: con_layout(h); return 0;
    case WM_COMMAND: if (LOWORD(w) == ID_SEND) { con_send(); SetFocus(g_cin); } return 0;
    case WM_SETFOCUS: SetFocus(g_cin); return 0;
    case WM_CTLCOLORSTATIC: case WM_CTLCOLOREDIT:
        SetTextColor((HDC)w, RGB(220, 226, 240));
        SetBkColor((HDC)w, RGB(14, 16, 28));
        return (LRESULT)g_dark;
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
        wc.hbrBackground = g_dark;
        wc.lpszClassName = L"MvC2ServerConsole";
        RegisterClassW(&wc);
        MultiByteToWideChar(CP_UTF8, 0, S.name, -1, name, ARRAYSIZE(name));
        swprintf(title, ARRAYSIZE(title), L"MvC2 server: %ls", name);
        g_cw = CreateWindowExW(0, wc.lpszClassName, title, WS_OVERLAPPEDWINDOW, CW_USEDEFAULT, CW_USEDEFAULT, 980, 560, NULL, NULL, wc.hInstance, NULL);
        g_clog = CreateWindowExW(0, L"EDIT", L"", WS_CHILD | WS_VISIBLE | WS_VSCROLL | ES_MULTILINE | ES_READONLY | ES_AUTOVSCROLL,
                                 0, 0, 10, 10, g_cw, (HMENU)(INT_PTR)ID_LOG, wc.hInstance, NULL);
        g_cin = CreateWindowExW(WS_EX_CLIENTEDGE, L"EDIT", L"", WS_CHILD | WS_VISIBLE | WS_TABSTOP | ES_AUTOHSCROLL,
                                0, 0, 10, 10, g_cw, (HMENU)(INT_PTR)ID_INPUT, wc.hInstance, NULL);
        g_csend = CreateWindowExW(0, L"BUTTON", L"Send", WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON,
                                  0, 0, 10, 10, g_cw, (HMENU)(INT_PTR)ID_SEND, wc.hInstance, NULL);
        SendMessageW(g_clog, WM_SETFONT, (WPARAM)g_mono, TRUE);
        SendMessageW(g_cin, WM_SETFONT, (WPARAM)g_mono, TRUE);
        SendMessageW(g_csend, WM_SETFONT, (WPARAM)g_ui, TRUE);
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
    AppendMenuA(m, MF_STRING, ID_WEB, "Open the web page");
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
    case WM_TIMER: tray_icon(NIM_MODIFY, 0); return 0;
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
        TranslateMessage(&msg);
        DispatchMessageA(&msg);
    }
    if (g_logf != INVALID_HANDLE_VALUE) CloseHandle(g_logf);
    ReleaseMutex(mx);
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
