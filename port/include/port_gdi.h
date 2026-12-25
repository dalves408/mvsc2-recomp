/* port_gdi.h - the part of Windows GDI the game's menus and room draw with (port/src/gdi.c), for Linux and Android.
 * Memory DCs over 32-bit bitmaps only; the shapes are anti-aliased. As on Windows, drawing leaves a pixel's alpha 0. */
#ifndef MVC2_PORT_GDI_H
#define MVC2_PORT_GDI_H
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif
typedef void *HGDIOBJ;
typedef void *HPEN, *HBRUSH, *HFONT, *HRGN;     /* HDC, HBITMAP, HICON, COLORREF: the toolkit's xbox_winnt.h */
#ifndef RGB
#define RGB(r, g, b) ((COLORREF)((BYTE)(r) | (DWORD)(BYTE)(g) << 8 | (DWORD)(BYTE)(b) << 16))
#endif
#define GetRValue(c) ((BYTE)(c))
#define GetGValue(c) ((BYTE)((c) >> 8))
#define GetBValue(c) ((BYTE)((c) >> 16))
#define CLR_INVALID 0xFFFFFFFFu
#ifndef GDI_ERROR
#define GDI_ERROR 0xFFFFFFFFu
#endif

enum { WHITE_BRUSH, LTGRAY_BRUSH, GRAY_BRUSH, DKGRAY_BRUSH, BLACK_BRUSH, NULL_BRUSH, WHITE_PEN, BLACK_PEN, NULL_PEN, DEFAULT_GUI_FONT = 17, DC_BRUSH, DC_PEN };
#define HOLLOW_BRUSH NULL_BRUSH
#define PS_SOLID 0
#define PS_NULL 5
#define PS_INSIDEFRAME 6
#define PS_GEOMETRIC 0x10000
#define PS_JOIN_ROUND 0
#define PS_ENDCAP_ROUND 0
#define PS_ENDCAP_FLAT 0x200
#define PS_JOIN_MITER 0x2000
#define BS_SOLID 0
#define TRANSPARENT 1
#define OPAQUE 2
#define ALTERNATE 1
#define WINDING 2
#define RGN_AND 1
#define RGN_OR 2
#define RGN_DIFF 4
#define RGN_COPY 5
#define NULLREGION 1
#define SIMPLEREGION 2
#define COMPLEXREGION 3
#define SRCCOPY 0xCC0020u
#define HALFTONE 4
#define COLORONCOLOR 3
#define DIB_RGB_COLORS 0
#ifndef BI_RGB
#define BI_RGB 0
#endif
#define AC_SRC_OVER 0
#define AC_SRC_ALPHA 1
#define DI_NORMAL 3
#define FW_NORMAL 400
#define FW_MEDIUM 500
#define FW_SEMIBOLD 600
#define FW_BOLD 700
#define FW_HEAVY 900
#define DEFAULT_CHARSET 1
#define ANSI_CHARSET 0
#define OUT_TT_PRECIS 4
#define OUT_DEFAULT_PRECIS 0
#define CLIP_DEFAULT_PRECIS 0
#define DEFAULT_PITCH 0
#define FF_DONTCARE 0
#define ANTIALIASED_QUALITY 4
#define CLEARTYPE_QUALITY 5
#define DT_LEFT 0
#define DT_TOP 0
#define DT_CENTER 1
#define DT_RIGHT 2
#define DT_VCENTER 4
#define DT_BOTTOM 8
#define DT_WORDBREAK 0x10
#define DT_SINGLELINE 0x20
#define DT_NOCLIP 0x100
#define DT_CALCRECT 0x400
#define DT_NOPREFIX 0x800
#define DT_EDITCONTROL 0x2000
#define DT_END_ELLIPSIS 0x8000

typedef struct { BYTE BlendOp, BlendFlags, SourceConstantAlpha, AlphaFormat; } BLENDFUNCTION;
typedef struct { DWORD lbStyle; COLORREF lbColor; ULONG_PTR lbHatch; } LOGBRUSH;
typedef struct { LONG lfHeight, lfWidth, lfEscapement, lfOrientation, lfWeight; BYTE lfItalic, lfUnderline, lfStrikeOut, lfCharSet, lfOutPrecision, lfClipPrecision, lfQuality, lfPitchAndFamily; CHAR lfFaceName[32]; } LOGFONTA;
typedef struct { LONG tmHeight, tmAscent, tmDescent, tmInternalLeading, tmExternalLeading, tmAveCharWidth, tmMaxCharWidth, tmWeight; } TEXTMETRICA;
typedef TEXTMETRICA TEXTMETRICW;
typedef int (CALLBACK *FONTENUMPROCA)(const LOGFONTA *, const TEXTMETRICA *, DWORD, LPARAM);
#ifndef PORT_HAS_BITMAPINFO
typedef struct { DWORD biSize; LONG biWidth, biHeight; WORD biPlanes, biBitCount; DWORD biCompression, biSizeImage; LONG biXPelsPerMeter, biYPelsPerMeter; DWORD biClrUsed, biClrImportant; } BITMAPINFOHEADER;
typedef struct { BYTE rgbBlue, rgbGreen, rgbRed, rgbReserved; } RGBQUAD;
typedef struct { BITMAPINFOHEADER bmiHeader; RGBQUAD bmiColors[1]; } BITMAPINFO;
#endif
typedef struct { LONG bmType, bmWidth, bmHeight, bmWidthBytes; WORD bmPlanes, bmBitsPixel; void *bmBits; } BITMAP;

HDC  CreateCompatibleDC(HDC dc);
BOOL DeleteDC(HDC dc);
int  SaveDC(HDC dc);
BOOL RestoreDC(HDC dc, int level);
HGDIOBJ SelectObject(HDC dc, HGDIOBJ o);
HGDIOBJ GetStockObject(int i);
BOOL DeleteObject(HGDIOBJ o);
int  GetObjectA(HGDIOBJ o, int n, void *out);
HBITMAP CreateDIBSection(HDC dc, const BITMAPINFO *bi, UINT use, void **bits, HANDLE sec, DWORD off);
HBITMAP CreateCompatibleBitmap(HDC dc, int w, int h);
HBRUSH CreateSolidBrush(COLORREF c);
HPEN CreatePen(int style, int w, COLORREF c);
HPEN ExtCreatePen(DWORD style, DWORD w, const LOGBRUSH *b, DWORD n, const DWORD *s);
HFONT CreateFontA(int h, int w, int esc, int ori, int weight, DWORD it, DWORD ul, DWORD so, DWORD cs, DWORD op, DWORD cp, DWORD q, DWORD pf, LPCSTR face);
HFONT CreateFontIndirectA(const LOGFONTA *lf);
int  EnumFontFamiliesExA(HDC dc, LOGFONTA *lf, FONTENUMPROCA cb, LPARAM l, DWORD f);
BOOL GdiFlush(void);

int  FillRect(HDC dc, const RECT *r, HBRUSH b);
int  FrameRect(HDC dc, const RECT *r, HBRUSH b);
BOOL Rectangle(HDC dc, int l, int t, int r, int b);
BOOL RoundRect(HDC dc, int l, int t, int r, int b, int ew, int eh);
BOOL Ellipse(HDC dc, int l, int t, int r, int b);
BOOL Arc(HDC dc, int l, int t, int r, int b, int x0, int y0, int x1, int y1);
BOOL Polygon(HDC dc, const POINT *p, int n);
BOOL Polyline(HDC dc, const POINT *p, int n);
BOOL MoveToEx(HDC dc, int x, int y, POINT *old);
BOOL LineTo(HDC dc, int x, int y);
COLORREF SetPixel(HDC dc, int x, int y, COLORREF c);
COLORREF GetPixel(HDC dc, int x, int y);
int  SetPolyFillMode(HDC dc, int m);
BOOL BeginPath(HDC dc);
BOOL EndPath(HDC dc);
BOOL StrokePath(HDC dc);
BOOL FillPath(HDC dc);
BOOL StrokeAndFillPath(HDC dc);

HRGN CreateRectRgn(int l, int t, int r, int b);
HRGN CreatePolygonRgn(const POINT *p, int n, int mode);
HRGN CreateRoundRectRgn(int l, int t, int r, int b, int ew, int eh);
BOOL FillRgn(HDC dc, HRGN r, HBRUSH b);
int  GetRgnBox(HRGN r, RECT *out);
int  ExtSelectClipRgn(HDC dc, HRGN r, int mode);
int  SelectClipRgn(HDC dc, HRGN r);
int  IntersectClipRect(HDC dc, int l, int t, int r, int b);
int  GetClipBox(HDC dc, RECT *r);

BOOL BitBlt(HDC d, int x, int y, int w, int h, HDC s, int sx, int sy, DWORD rop);
BOOL StretchBlt(HDC d, int x, int y, int w, int h, HDC s, int sx, int sy, int sw, int sh, DWORD rop);
BOOL GdiAlphaBlend(HDC d, int x, int y, int w, int h, HDC s, int sx, int sy, int sw, int sh, BLENDFUNCTION bf);
#define AlphaBlend GdiAlphaBlend
int  StretchDIBits(HDC d, int x, int y, int w, int h, int sx, int sy, int sw, int sh, const void *bits, const BITMAPINFO *bi, UINT use, DWORD rop);
int  SetStretchBltMode(HDC dc, int m);
BOOL SetBrushOrgEx(HDC dc, int x, int y, POINT *old);
BOOL DrawIconEx(HDC dc, int x, int y, HICON i, int w, int h, UINT step, HBRUSH b, UINT f);
HICON port_icon(int w, int h, const uint32_t *bgra);       /* straight alpha; the pixels stay the caller's */

int  SetBkMode(HDC dc, int m);
COLORREF SetTextColor(HDC dc, COLORREF c);
COLORREF SetBkColor(HDC dc, COLORREF c);
int  SetTextCharacterExtra(HDC dc, int e);
BOOL TextOutA(HDC dc, int x, int y, LPCSTR s, int n);
int  DrawTextA(HDC dc, LPCSTR s, int n, RECT *r, UINT fmt);
BOOL GetTextExtentPoint32A(HDC dc, LPCSTR s, int n, SIZE *sz);
BOOL GetTextExtentExPointA(HDC dc, LPCSTR s, int n, int max, int *fit, int *dx, SIZE *sz);
BOOL GetTextMetricsA(HDC dc, TEXTMETRICA *tm);

const uint32_t *port_dc_bits(HDC dc, int *w, int *h, int *pitch);   /* the bitmap in it: top row first, pitch in pixels */
#ifdef __cplusplus
}
#endif
#endif
