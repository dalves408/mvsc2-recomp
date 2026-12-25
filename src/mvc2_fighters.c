/*
 * mvc2_fighters.c -- reading the six fighters (mvc2_fighters.h), and the F9 debug panel that shows them live: for each
 * team its three characters with health, position, facing, what each is doing and its animation, at the bottom of the
 * game window. For checking the memory map against the screen and, later, for watching the bot think.
 *
 * The panel is a layered, click-through popup like the F1 menu's (mvc2_overlay.c, which forwards F9 and its tick
 * here). It only reads guest memory; the game is not paused or changed.
 */
#include <windows.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "mvc2_fighters.h"

extern ptrdiff_t g_xbox_mem_offset;
extern HWND xbox_fb_window(void);

#define GP(a)  ((const uint8_t *)g_xbox_mem_offset + (uint32_t)(a))

/* Character IDs: the Dreamcast version's list, the same game data. */
static const char *const CHAR_NAMES[] = {
    "Ryu", "Zangief", "Guile", "Morrigan", "Anakaris", "Strider", "Cyclops", "Wolverine", "Psylocke", "Iceman",
    "Rogue", "Captain America", "Spider-Man", "Hulk", "Venom", "Dr. Doom", "Tron Bonne", "Jill", "Hayato",
    "Ruby Heart", "SonSon", "Amingo", "Marrow", "Cable", "Abyss 1", "Abyss 2", "Abyss 3", "Chun-Li", "Mega Man",
    "Roll", "Akuma", "B.B. Hood", "Felicia", "Charlie", "Sakura", "Dan", "Cammy", "Dhalsim", "M. Bison", "Ken",
    "Gambit", "Juggernaut", "Storm", "Sabretooth", "Magneto", "Shuma-Gorath", "War Machine", "Silver Samurai",
    "Omega Red", "Spiral", "Colossus", "Iron Man", "Sentinel", "Blackheart", "Thanos", "Jin", "Captain Commando",
    "Bonerine", "Kobun" };

const char *mvc2_char_name(int id)
{
    static char t[16];
    if (id >= 0 && id < (int)(sizeof CHAR_NAMES / sizeof CHAR_NAMES[0])) return CHAR_NAMES[id];
    snprintf(t, sizeof t, "char %02X", id);
    return t;
}

const char *mvc2_state_name(int st)
{
    static char t[16];
    switch (st) {
    case MVC2_ST_STAND: return "stand";
    case MVC2_ST_WALK: return "walk";
    case MVC2_ST_JUMP_START: return "jump start";
    case MVC2_ST_AIR: return "in the air";
    case MVC2_ST_LAND: return "landing";
    case MVC2_ST_CROUCH_DOWN: return "crouching";
    case MVC2_ST_CROUCH: return "crouch";
    case MVC2_ST_CROUCH_UP: return "standing up";
    case MVC2_ST_DASH: return "dash";
    case MVC2_ST_BLOCK: return "BLOCK";
    case MVC2_ST_NORMAL: return "ATTACK";
    case MVC2_ST_SPECIAL: return "SPECIAL";
    case MVC2_ST_HYPER: return "HYPER";
    case MVC2_ST_BACKDASH: return "back dash";
    case MVC2_ST_HIT: return "HIT";
    }
    snprintf(t, sizeof t, "state %d", st);
    return t;
}

int mvc2_match_on(void)
{
    return *(const volatile uint8_t *)GP(MVC2_FIGHT_ON) != 0;
}

int mvc2_fighter_read(int slot, Mvc2Fighter *o)
{
    const uint8_t *p;
    if (slot < 0 || slot > 5 || !mvc2_match_on()) return 0;
    p = GP(MVC2_FIGHTER_BASE + MVC2_FIGHTER_STRIDE * (uint32_t)slot);
    o->point = p[MVC2_F_POINT];
    o->character = p[MVC2_F_CHAR];
    o->side = p[MVC2_F_SIDE];
    o->facing = p[MVC2_F_FACING];
    o->state = p[MVC2_F_STATE];
    o->prev_state = p[MVC2_F_PREV];
    o->stun = p[MVC2_F_STUN];
    o->health = *(const int32_t *)(p + MVC2_F_HEALTH);
    o->red = *(const int32_t *)(p + MVC2_F_RED);
    o->x = *(const float *)(p + MVC2_F_X);
    o->y = *(const float *)(p + MVC2_F_Y);
    o->anim = *(const uint32_t *)(p + MVC2_F_ANIM);
    o->action = *(const uint32_t *)(p + MVC2_F_ACTION);
    return 1;
}

#ifdef _WIN32
/* ---- the F9 panel ---------------------------------------------------------------------------- */

static HWND s_win;
static int s_on;

static LRESULT CALLBACK panel_proc(HWND h, UINT m, WPARAM w, LPARAM l)
{
    if (m == WM_NCHITTEST) return HTTRANSPARENT;
    if (m == WM_MOUSEACTIVATE) return MA_NOACTIVATE;
    return DefWindowProcA(h, m, w, l);
}

static void panel_draw(void)
{
    HWND game = xbox_fb_window();
    RECT cr;
    POINT o = { 0, 0 };
    int cw, ph, pw, py, i, line_h;
    HDC sdc, mdc;
    HBITMAP bm;
    HGDIOBJ oldbm, oldf;
    HFONT font;
    BITMAPINFO bi;
    void *bits = NULL;
    uint32_t *px;
    BLENDFUNCTION bf;
    SIZE sz;
    POINT p0 = { 0, 0 };

    if (!s_win || !game || IsIconic(game)) return;
    GetClientRect(game, &cr);
    ClientToScreen(game, &o);
    cw = cr.right;
    line_h = (int)((cw / 2 - 16) / (52 * 0.55f));  /* 52 characters a column (Consolas: width about 0.55 of height) */
    if (line_h > cr.bottom / 30) line_h = cr.bottom / 30;
    if (line_h < 10) line_h = 10;
    ph = line_h * 6 + 6;
    pw = cw;
    py = cr.bottom - ph;
    if (pw <= 0 || ph <= 0) return;
    memset(&bi, 0, sizeof bi);
    bi.bmiHeader.biSize = sizeof bi.bmiHeader;
    bi.bmiHeader.biWidth = pw; bi.bmiHeader.biHeight = -ph;
    bi.bmiHeader.biPlanes = 1; bi.bmiHeader.biBitCount = 32; bi.bmiHeader.biCompression = BI_RGB;
    sdc = GetDC(NULL);
    mdc = CreateCompatibleDC(sdc);
    bm = CreateDIBSection(sdc, &bi, DIB_RGB_COLORS, &bits, NULL, 0);
    if (!bm || !bits) { if (bm) DeleteObject(bm); DeleteDC(mdc); ReleaseDC(NULL, sdc); return; }
    oldbm = SelectObject(mdc, bm);
    px = (uint32_t *)bits;
    for (i = 0; i < pw * ph; i++) px[i] = 0x00000000u;
    font = CreateFontA(-(line_h - 2), 0, 0, 0, FW_SEMIBOLD, 0, 0, 0, DEFAULT_CHARSET, 0, 0, ANTIALIASED_QUALITY, FIXED_PITCH, "Consolas");
    oldf = SelectObject(mdc, font);
    SetBkMode(mdc, TRANSPARENT);
    {
        Mvc2Fighter f[6];
        int have = 1, s, col;
        char t[200];
        for (s = 0; s < 6 && have; s++) have = mvc2_fighter_read(s, &f[s]);
        if (!have) {
            RECT r = { 8, 2, pw, line_h + 2 };
            SetTextColor(mdc, RGB(255, 255, 255));
            DrawTextA(mdc, "F9 fighter panel: no match on", -1, &r, DT_LEFT | DT_SINGLELINE);
        } else {
            for (col = 0; col < 2; col++) {
                RECT r = { 8 + col * pw / 2, 2, (col + 1) * pw / 2 - 4, line_h + 2 };
                SetTextColor(mdc, RGB(255, 228, 32));
                if (col) DrawTextA(mdc, "PLAYER 2", -1, &r, DT_LEFT | DT_SINGLELINE);
                else {
                    snprintf(t, sizeof t, "PLAYER 1          time %d", *(const uint8_t *)GP(MVC2_TIMER));
                    DrawTextA(mdc, t, -1, &r, DT_LEFT | DT_SINGLELINE);
                }
                for (i = 0; i < 3; i++) {
                    const Mvc2Fighter *q = &f[MVC2_FIGHTER_SLOT(col, i)];
                    OffsetRect(&r, 0, line_h);
                    if (q->point)
                        snprintf(t, sizeof t, ">%-11.11s %3d/%-3d %5.0f,%-4.0f%s %-8.8s%3d %06X",
                                 mvc2_char_name(q->character), q->health, q->red, q->x, q->y, q->facing ? ">" : "<",
                                 mvc2_state_name(q->state), q->stun, q->anim & 0xFFFFFFu);
                    else
                        snprintf(t, sizeof t, " %-11.11s %3d/%-3d", mvc2_char_name(q->character), q->health, q->red);
                    SetTextColor(mdc, q->health <= 0 ? RGB(128, 128, 128) : q->point ? RGB(255, 255, 255) : RGB(180, 190, 220));
                    DrawTextA(mdc, t, -1, &r, DT_LEFT | DT_SINGLELINE);
                }
            }
            {
                extern void mvc2_bot_status(char *out, size_t n);
                RECT r = { 8, 2 + line_h * 4, pw - 8, 2 + line_h * 5 };
                mvc2_bot_status(t, sizeof t);
                SetTextColor(mdc, RGB(120, 230, 140));
                DrawTextA(mdc, t, -1, &r, DT_LEFT | DT_SINGLELINE);
            }
        }
    }
    GdiFlush();
    for (i = 0; i < pw * ph; i++)                   /* text opaque, the rest a dark veil */
        px[i] = (px[i] & 0x00FFFFFFu) ? (px[i] | 0xFF000000u) : 0xA0000000u;
    SelectObject(mdc, oldf);
    DeleteObject(font);
    bf.BlendOp = AC_SRC_OVER; bf.BlendFlags = 0; bf.SourceConstantAlpha = 255; bf.AlphaFormat = AC_SRC_ALPHA;
    sz.cx = pw; sz.cy = ph;
    o.y += py;
    UpdateLayeredWindow(s_win, sdc, &o, &sz, mdc, &p0, 0, &bf, ULW_ALPHA);
    SelectObject(mdc, oldbm);
    DeleteObject(bm);
    DeleteDC(mdc);
    ReleaseDC(NULL, sdc);
}

void mvc2_fighters_toggle(void)
{
    if (!s_win) {
        WNDCLASSA wc;
        memset(&wc, 0, sizeof wc);
        wc.lpfnWndProc = panel_proc;
        wc.hInstance = GetModuleHandleA(NULL);
        wc.lpszClassName = "Mvc2FighterPanel";
        RegisterClassA(&wc);
        s_win = CreateWindowExA(WS_EX_LAYERED | WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW | WS_EX_TRANSPARENT, wc.lpszClassName, "",
                                WS_POPUP, 0, 0, 1, 1, xbox_fb_window(), NULL, wc.hInstance, NULL);
        if (!s_win) return;
    }
    s_on = !s_on;
    if (s_on) { panel_draw(); ShowWindow(s_win, SW_SHOWNOACTIVATE); }
    else ShowWindow(s_win, SW_HIDE);
}

/* From the game window's tick (mvc2_overlay.c): redraw about ten times a second. */
void mvc2_fighters_tick(void)
{
    static DWORD last;
    if (!s_on || GetTickCount() - last < 100) return;
    last = GetTickCount();
    panel_draw();
}
#else
void mvc2_fighters_toggle(void) {}
void mvc2_fighters_tick(void) {}
#endif
