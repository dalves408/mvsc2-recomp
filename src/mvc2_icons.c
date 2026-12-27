/* mvc2_icons.c - the button icons in the game's own screens (Button Config and wherever else it names a button), for the
 * pad in use.
 *
 * The game has them in one row of its font sheet (256x256, line 128): A B X Y L R White Black START BACK, 16 pixels each,
 * the first Xbox's pad. A draw that takes only that row gets it from a sheet drawn here instead, with the icons of the
 * prompts (mvc2_ui.c): the bumpers and triggers as LB RB LT RT, and a PlayStation, Nintendo or Retro pad's own marks. An
 * Xbox pad keeps the game's A B X Y, START and BACK. Every other letter of the sheet stays the game's (or the pack's),
 * but for the one after "Press" ("Press A to continue."), which becomes the icon on a pad that calls it something else.
 *
 * Both renderers ask for each draw (gpu_backend.c, port/src/render_gpu.c), on their one drawing thread. */
#include <windows.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include "mvc2_ui.h"
#include "mvc2_icons.h"

#define CELL (ICONS_H)              /* a cell in the sheet given out */
#define BIG  (CELL * 2)             /* drawn at twice that, then halved: Windows' shapes have hard edges */
#define ROW_Y 128
#define NCELL 10

static const char *const TOK[NCELL] = { "A", "B", "X", "Y", "LT", "RT", "RB", "LB", "START", "BACK" };  /* White is RB */

/* Is this sheet the font, or the other one, of the loading and saving messages (512x512, 24 pixels a letter)? Which of the row's pixels are clear, whatever the colours are. */
static uint32_t texel(uint32_t x, uint32_t y)       /* where a swizzled sheet keeps a pixel */
{
    uint32_t at = 0, k;
    for (k = 0; k < 9; k++) at |= (x >> k & 1u) << (2 * k) | (y >> k & 1u) << (2 * k + 1);
    return at;
}

static int is_font(const Nv2aTexture *t, const uint8_t *mem)
{
    /* pixels that are drawn, clear, drawn, ... in the real one: most other sheets are out after two or three */
    static const uint16_t PROBE[2][12][2] = {
        { { 91, 128 }, { 146, 135 }, { 3, 134 }, { 0, 128 }, { 53, 134 }, { 47, 143 }, { 120, 133 }, { 110, 130 }, { 53, 138 }, { 79, 138 }, { 20, 132 }, { 79, 143 } },
        { { 304, 131 }, { 333, 133 }, { 252, 130 }, { 106, 124 }, { 86, 133 }, { 190, 124 }, { 232, 139 }, { 352, 143 }, { 255, 130 }, { 92, 122 }, { 251, 128 }, { 263, 137 } } };
    const uint8_t *px = mem + t->offset;
    const uint32_t *pal = (const uint32_t *)(mem + t->palette);
    int memo = t->width == 512;
    uint32_t h = 2166136261u, x, y, y0 = memo ? 120 : ROW_Y, y1 = memo ? 144 : ROW_Y + 16, w = memo ? 384 : NCELL * 16;
    for (x = 0; x < 12; x++)
        if ((pal[px[texel(PROBE[memo][x][0], PROBE[memo][x][1])]] >> 24 != 0) != !(x & 1)) return 0;
    for (y = y0; y < y1; y++)
        for (x = 0; x < w; x++) h = (h ^ (pal[px[texel(x, y)]] >> 24 ? 1u : 0u)) * 16777619u;
    return h == (memo ? ICONS_MEMO_HASH : ICONS_FONT_HASH);
}

/* One icon on black and on white: what is the same on both is the icon, the rest shows how clear it is. */
static void draw_cell(uint32_t *out, int cell, int style)
{
    BITMAPINFO bi;
    void *bits = NULL;
    HDC sdc = GetDC(NULL), dc = CreateCompatibleDC(sdc);
    HBITMAP bm;
    HGDIOBJ ob, ob2;
    uint32_t *px;
    const char *word;
    int i, x, y;
    float s;
    UiFonts f;
    memset(&bi, 0, sizeof bi);
    bi.bmiHeader.biSize = sizeof bi.bmiHeader; bi.bmiHeader.biWidth = BIG * 2; bi.bmiHeader.biHeight = -BIG;
    bi.bmiHeader.biPlanes = 1; bi.bmiHeader.biBitCount = 32; bi.bmiHeader.biCompression = BI_RGB;
    bm = CreateDIBSection(dc, &bi, DIB_RGB_COLORS, &bits, NULL, 0);
    if (!bm || !bits) { if (bm) DeleteObject(bm); DeleteDC(dc); ReleaseDC(NULL, sdc); return; }
    ob = SelectObject(dc, bm);
    px = (uint32_t *)bits;
    for (y = 0; y < BIG; y++) for (x = 0; x < BIG * 2; x++) px[y * BIG * 2 + x] = x < BIG ? 0u : 0xFFFFFFu;
    word = ui_prompt_word(TOK[cell], style);
    s = (float)BIG / 17.0f;                        /* the word as large as fits: "OPTIONS" is much smaller than "LB" */
    for (;;) {
        SIZE sz;
        ui_fonts_make(&f, s);
        if (!word || s < 1.0f) break;
        ob2 = SelectObject(dc, f.head);
        GetTextExtentPoint32A(dc, word, (int)strlen(word), &sz);
        SelectObject(dc, ob2);
        if (sz.cx <= BIG - 14 && sz.cy <= BIG * 9 / 10) break;
        ui_fonts_free(&f);
        s *= 0.95f;
    }
    SetBkMode(dc, TRANSPARENT);
    for (i = 0; i < 2; i++) {
        RECT r;
        if (!word) { ui_prompt_icon(dc, &f, i * BIG + 5, BIG / 2, BIG - 10, TOK[cell], style, 1); continue; }
        SetRect(&r, i * BIG + 1, BIG * 9 / 64, i * BIG + BIG - 1, BIG - BIG * 9 / 64);
        ui_round(dc, &r, BIG / 5, RGB(14, 14, 22), RGB(236, 238, 246), 6);
        ui_text(dc, f.head, UI_WHITE, &r, word, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX | DT_NOCLIP);
    }
    GdiFlush();
    for (y = 0; y < CELL; y++)
        for (x = 0; x < CELL; x++) {
            uint32_t b[3] = { 0, 0, 0 }, wh = 0, a, c, v = 0;
            for (i = 0; i < 4; i++) {
                uint32_t p = px[(y * 2 + (i >> 1)) * BIG * 2 + x * 2 + (i & 1)], q = px[(y * 2 + (i >> 1)) * BIG * 2 + BIG + x * 2 + (i & 1)];
                for (c = 0; c < 3; c++) b[c] += p >> (8 * c) & 255u;
                wh += q >> 8 & 255u;
            }
            a = wh > b[1] ? 1020u - (wh - b[1]) : 1020u;       /* of 4 * 255 */
            if (a < 8u || !x || !y || x == CELL - 1 || y == CELL - 1) {     /* clear all round: "Press A" shows past the edge */ out[y * ICONS_W + x] = 0x000E0E16u; continue; }
            for (c = 0; c < 3; c++) { uint32_t k = b[c] * 255u / a; v |= (k > 255u ? 255u : k) << (8 * c); }
            out[y * ICONS_W + x] = v | (a / 4u) << 24;
        }
    ui_fonts_free(&f);
    SelectObject(dc, ob);
    DeleteObject(bm); DeleteDC(dc); ReleaseDC(NULL, sdc);
}

/* The same sheet for a whole picture: looked at once in each. */
static int font_here(const Nv2aTexture *t, const uint8_t *mem, unsigned frame)
{
    static struct { uint32_t at, pal; unsigned frame; int is; } s_c[8];
    static unsigned n;
    unsigned i;
    for (i = 0; i < 8; i++) if (s_c[i].at == t->offset && s_c[i].pal == t->palette && s_c[i].frame == frame + 1u) return s_c[i].is;
    i = n++ & 7u;
    s_c[i].at = t->offset; s_c[i].pal = t->palette; s_c[i].frame = frame + 1u;
    return s_c[i].is = is_font(t, mem);
}

const uint32_t *mvc2_icons_for(const Nv2aBatch *b, const uint8_t *mem, unsigned frame, unsigned *serial, float *du, float *dv, float *scale)
{
    static uint32_t sheet[ICONS_W * ICONS_H];
    static unsigned s_serial;
    static int have = -1;
    static char said[6];                        /* the last letters drawn from the sheet */
    const Nv2aTexture *t = b->texture;
    float u0 = 1e9f, u1 = -1e9f, v0 = 1e9f, v1 = -1e9f;
    uint32_t i;
    int style, key, k, memo;
    if (!t || t->color != 0x0B || (t->width != 256 && t->width != 512) || t->height != t->width || !t->palette || !b->count) return NULL;
    memo = t->width == 512;
    for (i = 0; i < b->count; i++) {
        const Nv2aVertex *v = &b->vertices[i];
        if (v->u < u0) u0 = v->u;
        if (v->u > u1) u1 = v->u;
        if (v->v < v0) v0 = v->v;
        if (v->v > v1) v1 = v->v;
    }
    if (!(u0 >= -0.6f && v0 >= -0.6f && u1 <= (memo ? 384.6f : 256.6f) && v1 <= (memo ? 216.6f : ROW_Y + 16.6f) && u1 - u0 > 1.0f && v1 - v0 > 1.0f)) return NULL;
    style = mvc2_prompt_pad_style();
    if ((memo || v0 < ROW_Y - 0.6f) && (style <= PR_XBOX || style == PR_RETRO) && !(ui_face_swap & 3)) return NULL;   /* the letters are right */
    if (!font_here(t, mem, frame)) return NULL;
    *scale = 1.0f;
    if (!memo && v0 >= ROW_Y - 0.6f) {                   /* the icons */
        if (u1 > NCELL * 16 + 0.6f) return NULL;
        if (style <= PR_XBOX && !(ui_face_swap & 3))
            for (k = (int)((u0 + 1.0f) / 16.0f); k <= (int)((u1 - 1.0f) / 16.0f); k++) if (k < 4 || k > 7) return NULL;    /* the game's own */
        *du = 0.0f; *dv = ROW_Y;
    } else {                                    /* a letter: "Press A" and the like name a button too */
        int cell = memo ? 24 : 16, col = (int)((u0 + u1) / (2 * cell)), row = (int)((v0 + v1) / (2 * cell)), c = 0;
        const char *at;
        if (u1 - u0 <= cell + 1.2f && v1 - v0 <= cell + 1.2f) {
            c = row * 16 + col;
            if (!memo) c += 32;
            else if (row == 4) c = 1;               /* marks */
            else { if (row > 4) c -= 80; c = c < 10 ? '0' + c : c < 36 ? 'A' + c - 10 : c < 62 ? 'a' + c - 36 : ' '; }
        }
        if (c == ' ') return NULL;
        at = !memcmp(said, "Press", 5) || !memcmp(said, "PRESS", 5) ? strchr("ABXY", c) : NULL;
        memmove(said, said + 1, 4);
        said[4] = (char)c;
        if (!c || !at || !*at) return NULL;
        /* as wide as the letter, which is narrower than its cell, and in the middle of its height */
        *scale = 16.0f / (u1 - u0);
        *du = u0 - (float)(c == 'A' ? 0 : c == 'B' ? 1 : c == 'X' ? 2 : 3) * (u1 - u0);
        *dv = (v0 + v1 - (u1 - u0)) * 0.5f;
    }
    key = style * 4 + (ui_face_swap & 3);
    if (have != key) {
        memset(sheet, 0, sizeof sheet);
        for (k = 0; k < NCELL; k++) draw_cell(sheet + k * CELL, k, style);
        have = key;
        s_serial++;
    }
    *serial = s_serial;
    return sheet;
}
