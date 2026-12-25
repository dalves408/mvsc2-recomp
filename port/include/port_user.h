/* port_user.h - the part of Windows' window system the game's menus, panel and room use (port/src/user.c), for Linux and
 * Android: windows inside the game's one real (SDL) window, whose client area stands for the screen. */
#ifndef MVC2_PORT_USER_H
#define MVC2_PORT_USER_H
#include "port_gdi.h"
#include <wchar.h>
#include <wctype.h>
#ifdef __cplusplus
extern "C" {
#endif
/* ---- rectangles ---- */
static inline BOOL SetRect(RECT *r, int a, int b, int c, int d) { r->left = a; r->top = b; r->right = c; r->bottom = d; return TRUE; }
static inline BOOL SetRectEmpty(RECT *r) { return SetRect(r, 0, 0, 0, 0); }
static inline BOOL InflateRect(RECT *r, int x, int y) { r->left -= x; r->top -= y; r->right += x; r->bottom += y; return TRUE; }
static inline BOOL OffsetRect(RECT *r, int x, int y) { r->left += x; r->top += y; r->right += x; r->bottom += y; return TRUE; }
static inline BOOL PtInRect(const RECT *r, POINT p) { return p.x >= r->left && p.x < r->right && p.y >= r->top && p.y < r->bottom; }
static inline BOOL IsRectEmpty(const RECT *r) { return r->right <= r->left || r->bottom <= r->top; }
#define GET_X_LPARAM(l) ((int)(short)((DWORD)(l) & 0xFFFF))
#define GET_Y_LPARAM(l) ((int)(short)((DWORD)(l) >> 16 & 0xFFFF))
#ifndef MAKELPARAM
#define MAKELPARAM(a, b) ((LPARAM)(DWORD)(((DWORD)(a) & 0xFFFF) | ((DWORD)(b) & 0xFFFF) << 16))
#endif
#define MAKEINTRESOURCEA(i) ((LPSTR)(ULONG_PTR)(WORD)(i))
#define MAKEINTRESOURCEW(i) ((LPWSTR)(ULONG_PTR)(WORD)(i))
#define MAKEINTRESOURCE MAKEINTRESOURCEA
#define IDC_ARROW MAKEINTRESOURCEA(32512)
#define IMAGE_ICON 1

/* ---- windows ---- */
#ifndef CALLBACK
#define CALLBACK
#endif
typedef LRESULT (CALLBACK *WNDPROC)(HWND, UINT, WPARAM, LPARAM);
typedef void (CALLBACK *TIMERPROC)(HWND, UINT, UINT_PTR, DWORD);
typedef struct { UINT style; WNDPROC lpfnWndProc; int cbClsExtra, cbWndExtra; HMODULE hInstance; HICON hIcon; HCURSOR hCursor; HBRUSH hbrBackground; LPCSTR lpszMenuName, lpszClassName; } WNDCLASSA;
typedef struct { UINT style; WNDPROC lpfnWndProc; int cbClsExtra, cbWndExtra; HMODULE hInstance; HICON hIcon; HCURSOR hCursor; HBRUSH hbrBackground; LPCWSTR lpszMenuName, lpszClassName; } WNDCLASSW;
typedef struct { HDC hdc; BOOL fErase; RECT rcPaint; } PAINTSTRUCT;
typedef struct { DWORD cbSize, dwFlags; HWND hwndTrack; DWORD dwHoverTime; } TRACKMOUSEEVENT;
typedef struct { UINT cbSize; HWND hwnd; DWORD dwFlags; UINT uCount; DWORD dwTimeout; } FLASHWINFO;
typedef void *HMONITOR;
typedef struct { DWORD cbSize; RECT rcMonitor, rcWork; DWORD dwFlags; } MONITORINFO;
typedef struct { DWORD cbSize; RECT rcMonitor, rcWork; DWORD dwFlags; CHAR szDevice[32]; } MONITORINFOEXA;
typedef struct { WORD dmSize; DWORD dmPelsWidth, dmPelsHeight, dmDisplayFrequency; } DEVMODEA;
#define WS_OVERLAPPED 0u
#define WS_POPUP 0x80000000u
#define WS_CHILD 0x40000000u
#define WS_VISIBLE 0x10000000u
#define WS_CLIPSIBLINGS 0x04000000u
#define WS_CLIPCHILDREN 0x02000000u
#define WS_CAPTION 0x00C00000u
#define WS_OVERLAPPEDWINDOW 0x00CF0000u
#define WS_EX_TRANSPARENT 0x20u
#define WS_EX_TOOLWINDOW 0x80u
#define WS_EX_TOPMOST 8u
#define WS_EX_LAYERED 0x80000u
#define WS_EX_NOACTIVATE 0x08000000u
#define ES_AUTOHSCROLL 0x80u
#define CS_HREDRAW 2
#define CS_VREDRAW 1
#define CS_DBLCLKS 8
#define GWL_STYLE (-16)
#define GWL_EXSTYLE (-20)
#define GWLP_WNDPROC (-4)
#define GWLP_USERDATA (-21)
#define SW_HIDE 0
#define SW_SHOWNORMAL 1
#define SW_SHOWNOACTIVATE 4
#define SW_SHOW 5
#define SW_SHOWNA 8
#define SW_RESTORE 9
#define SWP_NOSIZE 1u
#define SWP_NOMOVE 2u
#define SWP_NOZORDER 4u
#define SWP_NOACTIVATE 0x10u
#define SWP_FRAMECHANGED 0x20u
#define SWP_SHOWWINDOW 0x40u
#define SWP_HIDEWINDOW 0x80u
#define SWP_ASYNCWINDOWPOS 0x4000u
#define HWND_TOP ((HWND)0)
#define HWND_BOTTOM ((HWND)1)
#define HWND_TOPMOST ((HWND)(LONG_PTR)-1)
#define ULW_ALPHA 2
#define TME_LEAVE 2
#define FLASHW_ALL 3
#define FLASHW_TRAY 2
#define FLASHW_TIMERNOFG 12
#define MONITOR_DEFAULTTONEAREST 2
#define ENUM_CURRENT_SETTINGS ((DWORD)-1)
#define SPI_GETWORKAREA 0x30
#define HTCLIENT 1
#define HTTRANSPARENT (-1)
#define MA_NOACTIVATE 3
#define WA_INACTIVE 0
#define WM_CREATE 1
#define WM_DESTROY 2
#define WM_MOVE 3
#define WM_SIZE 5
#define WM_ACTIVATE 6
#define WM_SETFOCUS 7
#define WM_KILLFOCUS 8
#define WM_SETTEXT 0xC
#define WM_PAINT 0xF
#define WM_CLOSE 0x10
#define WM_ERASEBKGND 0x14
#define WM_SHOWWINDOW 0x18
#define WM_SETCURSOR 0x20
#define WM_MOUSEACTIVATE 0x21
#define WM_SETFONT 0x30
#define WM_NCHITTEST 0x84
#define WM_SYSKEYDOWN 0x104
#define WM_SYSKEYUP 0x105
#define WM_COMMAND 0x111
#define WM_TIMER 0x113
#define WM_CTLCOLOREDIT 0x133
#define WM_MOUSEMOVE 0x200
#define WM_LBUTTONDOWN 0x201
#define WM_LBUTTONUP 0x202
#define WM_LBUTTONDBLCLK 0x203
#define WM_RBUTTONDOWN 0x204
#define WM_MOUSEWHEEL 0x20A
#define WM_MOUSELEAVE 0x2A3
#define WM_APP 0x8000
#define EM_SETSEL 0xB1
#define EM_LIMITTEXT 0xC5
#define EN_SETFOCUS 0x100
#define EN_KILLFOCUS 0x200
#define EN_CHANGE 0x300
#ifndef VK_F6
#define VK_F6 0x75
#define VK_F7 0x76
#define VK_F8 0x77
#endif
#ifndef VK_F9
#define VK_F9 0x78
#define VK_F10 0x79
#endif
#ifndef VK_F11
#define VK_F11 0x7A
#endif

WORD RegisterClassA(const WNDCLASSA *c);
WORD RegisterClassW(const WNDCLASSW *c);
HWND CreateWindowExA(DWORD ex, LPCSTR cls, LPCSTR text, DWORD style, int x, int y, int w, int h, HWND parent, HMENU id, HMODULE inst, void *param);
HWND CreateWindowExW(DWORD ex, LPCWSTR cls, LPCWSTR text, DWORD style, int x, int y, int w, int h, HWND parent, HMENU id, HMODULE inst, void *param);
BOOL DestroyWindow(HWND h);
LRESULT DefWindowProcA(HWND h, UINT m, WPARAM w, LPARAM l);
#define DefWindowProcW DefWindowProcA
BOOL port_set_text(HWND h, LPCSTR t);
int  port_get_text(HWND h, LPSTR out, int n);
#define SetWindowTextA port_set_text
#define GetWindowTextA port_get_text
LRESULT CallWindowProcA(WNDPROC p, HWND h, UINT m, WPARAM w, LPARAM l);
LRESULT SendMessageA(HWND h, UINT m, WPARAM w, LPARAM l);
BOOL PostMessageA(HWND h, UINT m, WPARAM w, LPARAM l);
void PostQuitMessage(int code);
BOOL GetMessageA(MSG *m, HWND h, UINT a, UINT b);
BOOL ShowWindow(HWND h, int cmd);
BOOL IsWindow(HWND h);
BOOL IsWindowVisible(HWND h);
BOOL IsIconic(HWND h);
BOOL SetWindowPos(HWND h, HWND after, int x, int y, int w, int hh, UINT f);
BOOL MoveWindow(HWND h, int x, int y, int w, int hh, BOOL paint);
BOOL GetClientRect(HWND h, RECT *r);
BOOL GetWindowRect(HWND h, RECT *r);
BOOL AdjustWindowRect(RECT *r, DWORD style, BOOL menu);
BOOL ClientToScreen(HWND h, POINT *p);
BOOL ScreenToClient(HWND h, POINT *p);
int  MapWindowPoints(HWND from, HWND to, POINT *p, UINT n);
HWND GetParent(HWND h);
BOOL EnumChildWindows(HWND h, WNDENUMPROC cb, LPARAM l);
int  GetClassNameA(HWND h, LPSTR out, int n);
LONG_PTR GetWindowLongPtrA(HWND h, int i);
LONG_PTR SetWindowLongPtrA(HWND h, int i, LONG_PTR v);
BOOL InvalidateRect(HWND h, const RECT *r, BOOL erase);
BOOL UpdateWindow(HWND h);
HDC  BeginPaint(HWND h, PAINTSTRUCT *ps);
BOOL EndPaint(HWND h, const PAINTSTRUCT *ps);
HDC  GetDC(HWND h);
int  ReleaseDC(HWND h, HDC dc);
BOOL UpdateLayeredWindow(HWND h, HDC s, POINT *pos, SIZE *sz, HDC src, POINT *sp, COLORREF key, BLENDFUNCTION *bf, DWORD f);
UINT_PTR SetTimer(HWND h, UINT_PTR id, UINT ms, TIMERPROC cb);
BOOL KillTimer(HWND h, UINT_PTR id);
HWND SetFocus(HWND h);
HWND GetFocus(void);
HWND GetForegroundWindow(void);
BOOL TrackMouseEvent(TRACKMOUSEEVENT *t);
BOOL FlashWindowEx(FLASHWINFO *f);
HCURSOR SetCursor(HCURSOR c);
HCURSOR LoadCursorA(HMODULE m, LPCSTR id);
#define LoadCursor LoadCursorA
HICON LoadIconA(HMODULE m, LPCSTR id);
HANDLE LoadImageA(HMODULE m, LPCSTR id, UINT type, int w, int h, UINT f);
HMONITOR MonitorFromWindow(HWND h, DWORD f);
BOOL GetMonitorInfoA(HMONITOR m, MONITORINFO *mi);
BOOL EnumDisplaySettingsA(LPCSTR dev, DWORD mode, DEVMODEA *dm);
BOOL SystemParametersInfoA(UINT a, UINT b, void *p, UINT f);
SHORT GetKeyState(int vk);
BOOL GetKeyboardState(BYTE *k);
int  ToUnicode(UINT vk, UINT scan, const BYTE *ks, WCHAR *out, int n, UINT f);
LPSTR CharUpperA(LPSTR s);
#ifndef PORT_NO_MODULE
HMODULE GetModuleHandleA(LPCSTR n);
HMODULE GetModuleHandleW(LPCWSTR n);
#endif

/* ---- for port/src/window.c, on its thread ---- */
void port_ui_size(int w, int h, int visible);                    /* the real window's client area, in pixels */
int  port_ui_tick(void);                                         /* posted messages, timers, painting; 1: something to show changed */
int  port_ui_key(unsigned vk, long lparam, int down, const char *text);   /* 1: a window took it */
int  port_ui_mouse(int x, int y, int button, int down, int wheel);        /* button 0: moved. 1: a window took it */
typedef struct { int x, y, w, h, opaque; unsigned id, version; const uint32_t *px; } PortLayer;
int  port_ui_layers(PortLayer *out, int max);                    /* bottom first, premultiplied; good until the next tick */
HWND port_ui_root(void);                                         /* the room's window, or NULL */
int  port_ui_quitting(void);
void port_ui_lock(void);
void port_ui_unlock(void);
#ifdef __cplusplus
}
#endif
#endif
