/*
 * mvc2_ui.h -- GDI drawing in the look of the Marvel vs. Capcom 2 manual and Prima's strategy guide: a deep navy page
 * with the cover's faint rings, a white strip with red type across the top, heavy yellow headings, rounded royal-blue
 * tabs, dark boxes with pale lavender outlines, red for the main action. Shared by config.exe and the game's F1 and Esc
 * menus (src/mvc2_overlay.c), after Halo 2 Recomp's halo_ui.c.
 */
#ifndef MVC2_UI_H
#define MVC2_UI_H

#include <windows.h>

/* The palette (also used by scripts/build_installer.py for the Setup pictures). */
#define UI_BG_TOP     RGB(20, 32, 96)
#define UI_BG_MID     RGB(9, 15, 52)
#define UI_BG_BOT     RGB(3, 4, 16)
#define UI_RING       RGB(30, 42, 118)
#define UI_STRIP      RGB(244, 244, 248)
#define UI_RED        RGB(222, 30, 36)
#define UI_RED_HOT    RGB(250, 64, 64)
#define UI_PANEL      RGB(40, 64, 178)
#define UI_PANEL_HOT  RGB(58, 90, 214)
#define UI_EDGE       RGB(156, 172, 240)
#define UI_BOX        RGB(7, 9, 26)
#define UI_BOX_HOT    RGB(16, 22, 62)
#define UI_BOX_EDGE   RGB(96, 112, 200)
#define UI_YELLOW     RGB(252, 228, 32)
#define UI_WHITE      RGB(246, 246, 252)
#define UI_TEXT       RGB(214, 222, 246)
#define UI_DIM        RGB(128, 142, 198)
#define UI_SHADOW     RGB(0, 0, 0)

typedef struct {
    float s;                              /* scale: 1.0 for the 900x640 settings window */
    HFONT title, art, strip, head, body, fine, key;
} UiFonts;

void ui_fonts_make(UiFonts *f, float scale);
void ui_fonts_free(UiFonts *f);
int  ui_px(const UiFonts *f, int v);

/* The page: navy gradient, the cover's rings at the lower right, the guide's striped bars at the left edge. */
void ui_background(HDC dc, const RECT *r);
void ui_round(HDC dc, const RECT *r, int radius, COLORREF fill, COLORREF edge, int edge_w);
void ui_text(HDC dc, HFONT font, COLORREF color, const RECT *r, const char *s, UINT fmt);
/* A heavy heading with a drop shadow (the guide's yellow "MOVES LIST"). */
void ui_heading(HDC dc, HFONT font, COLORREF color, const RECT *r, const char *s, UINT fmt, int shadow);
int  ui_text_w(HDC dc, HFONT font, const char *s);

/* The top: a white strip with red type across the band, the title in yellow under it at the left, tabs after the
 * title. tab_rects gets each tab's rectangle; tabs may be NULL. */
void ui_header(HDC dc, const UiFonts *f, const RECT *band, const char *strip_text, const char *title,
               const char *const *tabs, int ntabs, int active, int hover, RECT *tab_rects);

/* Outlined comic type: black outline (outline px), colour fill, a red drop shadow. fmt: DT_LEFT / DT_CENTER / DT_RIGHT,
 * centred vertically. */
void ui_comic_text(HDC dc, HFONT font, COLORREF fill_c, const RECT *r, const char *s, UINT fmt, int outline);

/* The art column: the front cover's colour panels with halftone dots around a dark diamond with the back cover's
 * rings, the VS badge (icon) on it, and the game's name with a few lines under it on a dark plate. Its left edge is
 * slanted; the page shows through there. */
void ui_art_panel(HDC dc, const UiFonts *f, const RECT *r, HICON icon, const char *name, const char *const *lines,
                  int nlines);

/* A progress bar: a dark box filled in red to permille/1000 (none when permille < 0), text centred on it. */
void ui_progress(HDC dc, const UiFonts *f, const RECT *r, int permille, const char *text);

/* A section name on a blue tab, with a line after it (the guide's "SPECIAL MOVES"). */
void ui_section(HDC dc, const UiFonts *f, const RECT *row, const char *text);

/* A setting: label at the left, "<  value  >" at the right. disabled greys it out. left/right get the arrows. */
void ui_option_row(HDC dc, const UiFonts *f, const RECT *row, const char *label, const char *value,
                   int selected, int hover, int disabled, RECT *left, RECT *right);

/* A button. primary: the red one (Save, Yes). */
void ui_button(HDC dc, const UiFonts *f, const RECT *r, const char *text, int primary, int selected, int hover);
void ui_pad_glyph(HDC dc, const UiFonts *f, int cx, int cy, int rad, char letter);   /* A, B, X, Y: a face button */
void ui_button_glyph(HDC dc, const UiFonts *f, const RECT *r, const char *text, char letter, int primary, int selected, int hover);

/* A dark box with wrapped text in it (the guide's description boxes). Returns the height used. */
int  ui_note_box(HDC dc, const UiFonts *f, const RECT *r, const char *text);

/* A key slot on the controls page. listening: waiting for a key. */
void ui_key_slot(HDC dc, const UiFonts *f, const RECT *r, const char *name, int selected, int listening, int hover);

#endif
