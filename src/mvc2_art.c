/*
 * mvc2_art.c -- the character select screen's portraits, for the room's window (mvc2_room.c: the board and the
 * winner's screen).
 *
 * They come from the player's own game files: xbox\afs02.afs holds SELTEX.BIN, the select screen's textures,
 * compressed. The compression works on 16-bit words: a 16-bit control word (little-endian) says, from its top bit
 * down, whether each of the next 16 tokens is a literal word (0) or a copy (1). A copy is one word: its low 11 bits
 * are how many words back to copy from, its top 5 bits how many words to copy; 0 there means the count is in the next
 * word. Decompressed, the file starts with a table (16 bytes an entry, the texture's offset at +8) and holds TIM2
 * textures (PS2's format: 256x256, 8-bit, a 256-colour RGBA palette in the PS2's CSM1 order, alpha 0-128). The first
 * 15 hold the portraits, four to a texture, 64x256 each, in character ID order; the three Abyss forms share one.
 * Loaded once, on first use, into one 32-bit bitmap (57 portraits side by side).
 */
#include <windows.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The game files' folder beside the exe, as in main.c: the player build's is game_files. */
#ifdef MVC2_RELEASE
#define GAME_DIR "game_files"
#else
#define GAME_DIR "game"
#endif

#define PORTRAITS 57
#define PW 64
#define PH 256

static int     s_state;          /* 0 not tried, 1 loaded, -1 not available */
static HDC     s_dc;
static HBITMAP s_bm, s_old;

static uint32_t rd32(const uint8_t *p) { return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24; }
static uint16_t rd16(const uint8_t *p) { return (uint16_t)(p[0] | p[1] << 8); }

static uint8_t *afs_file(const char *afs, const char *want, uint32_t *size)
{
    FILE *f = fopen(afs, "rb");
    uint8_t h[8], *toc = NULL, *names = NULL, *out = NULL, e[8];
    uint32_t n, i, nt_off = 0;
    if (!f) return NULL;
    if (fread(h, 1, 8, f) != 8 || memcmp(h, "AFS", 3) || (n = rd32(h + 4)) == 0 || n > 8192) goto done;
    if (!(toc = (uint8_t *)malloc((size_t)n * 8 + 8)) || fread(toc, 1, (size_t)n * 8 + 8, f) != (size_t)n * 8 + 8) goto done;
    nt_off = rd32(toc + (size_t)n * 8);
    if (!nt_off || !(names = (uint8_t *)malloc((size_t)n * 48)) || fseek(f, (long)nt_off, SEEK_SET) ||
        fread(names, 1, (size_t)n * 48, f) != (size_t)n * 48) goto done;
    for (i = 0; i < n; i++) {
        if (_strnicmp((const char *)names + i * 48, want, 32)) continue;
        memcpy(e, toc + i * 8, 8);
        *size = rd32(e + 4);
        if (*size > (64u << 20) || !(out = (uint8_t *)malloc(*size)) || fseek(f, (long)rd32(e), SEEK_SET) ||
            fread(out, 1, *size, f) != *size) { free(out); out = NULL; }
        break;
    }
done:
    free(toc); free(names);
    fclose(f);
    return out;
}

static uint8_t *unpack(const uint8_t *b, uint32_t n, uint32_t *outn)
{
    uint32_t cap = 4u << 20, o = 0, p = 0;
    uint8_t *out = (uint8_t *)malloc(cap);
    if (!out) return NULL;
    while (p + 2 <= n) {
        uint16_t ctl = rd16(b + p);
        int k;
        p += 2;
        for (k = 0; k < 16 && p + 2 <= n; k++) {
            uint32_t need;
            if (ctl & (0x8000 >> k)) {
                uint16_t w = rd16(b + p);
                uint32_t d = (uint32_t)(w & 0x7FF) * 2, c = w >> 11, i;
                p += 2;
                if (!c) { if (p + 2 > n) goto end; c = rd16(b + p); p += 2; }
                c *= 2;
                if (!d || d > o) goto end;
                need = o + c;
                if (need > cap) { uint8_t *nb; while (need > cap) cap *= 2; if (cap > (64u << 20) || !(nb = (uint8_t *)realloc(out, cap))) goto end; out = nb; }
                for (i = 0; i < c; i++, o++) out[o] = out[o - d];
            } else {
                need = o + 2;
                if (need > cap) { uint8_t *nb; cap *= 2; if (!(nb = (uint8_t *)realloc(out, cap))) goto end; out = nb; }
                out[o++] = b[p]; out[o++] = b[p + 1];
                p += 2;
            }
        }
    }
end:
    *outn = o;
    return out;
}

/* One 256x256 8-bit TIM2 at t (n bytes left) into px (BGRA, 256x256); 0 if it is not one. */
static int tim2_8(const uint8_t *t, uint32_t n, uint32_t *px)
{
    uint32_t clut_sz, img_sz, hdr, pal[256], i;
    const uint8_t *img, *clut;
    if (n < 64 || memcmp(t, "TIM2", 4)) return 0;
    clut_sz = rd32(t + 20); img_sz = rd32(t + 24); hdr = rd16(t + 28);
    if (t[35] != 5 || rd16(t + 36) != 256 || rd16(t + 38) != 256 || clut_sz < 1024 || img_sz < 65536 || 16 + hdr + img_sz + 1024 > n) return 0;
    img = t + 16 + hdr;
    clut = img + img_sz;
    for (i = 0; i < 256; i++) {
        uint32_t j = i, a;
        if ((t[34] & 0x80) == 0 && (i & 0x18) == 0x08) j = i + 8;          /* CSM1: entries 8-15 and 16-23 of each 32 swap */
        else if ((t[34] & 0x80) == 0 && (i & 0x18) == 0x10) j = i - 8;
        a = clut[j * 4 + 3] * 2u; if (a > 255) a = 255;
        pal[i] = (a << 24) | ((uint32_t)clut[j * 4] << 16) | ((uint32_t)clut[j * 4 + 1] << 8) | clut[j * 4 + 2];
    }
    for (i = 0; i < 65536; i++) px[i] = pal[img[i]];
    return 1;
}

static void load(void)
{
    char afs[MAX_PATH], *sl;
    uint8_t *raw, *sel = NULL;
    uint32_t rn = 0, sn = 0, *tex = NULL, *bits = NULL;
    int k, ok = 0;
    BITMAPINFO bi;
    s_state = -1;
    snprintf(afs, sizeof afs, GAME_DIR "\\xbox\\afs02.afs");
    if (GetFileAttributesA(afs) == INVALID_FILE_ATTRIBUTES && GetModuleFileNameA(NULL, afs, MAX_PATH - 32) && (sl = strrchr(afs, '\\')) != NULL)
        strcpy(sl, "\\" GAME_DIR "\\xbox\\afs02.afs");
#ifdef __ANDROID__
    { extern const char *port_storage_big(void); if (port_storage_big()[0]) snprintf(afs, sizeof afs, "%s\\" GAME_DIR "\\xbox\\afs02.afs", port_storage_big()); }     /* on the SD card */
#endif
    if (!(raw = afs_file(afs, "SELTEX.BIN", &rn))) { fprintf(stderr, "[ART] no SELTEX.BIN in %s: no portraits\n", afs); return; }
    sel = unpack(raw, rn, &sn);
    free(raw);
    if (!sel || sn < 16 * 15) goto done;
    memset(&bi, 0, sizeof bi);
    bi.bmiHeader.biSize = sizeof bi.bmiHeader;
    bi.bmiHeader.biWidth = PW * PORTRAITS;
    bi.bmiHeader.biHeight = -PH;
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    if (!(s_dc = CreateCompatibleDC(NULL)) || !(s_bm = CreateDIBSection(s_dc, &bi, DIB_RGB_COLORS, (void **)&bits, NULL, 0)) || !bits) goto done;
    s_old = (HBITMAP)SelectObject(s_dc, s_bm);
    if (!(tex = (uint32_t *)malloc(256 * 256 * 4))) goto done;
    for (k = 0; k < 15; k++) {
        uint32_t off = rd32(sel + k * 16 + 8), x, y, c;
        if (off >= sn || !tim2_8(sel + off, sn - off, tex)) goto done;
        for (c = 0; c < 4; c++) {
            uint32_t p = (uint32_t)k * 4 + c;
            if (p >= PORTRAITS) break;
            for (y = 0; y < PH; y++)
                for (x = 0; x < PW; x++) {
                    uint32_t v = tex[y * 256 + c * PW + x], a = v >> 24;
                    /* over the board's dark box (the art is opaque but for a few edge pixels) */
                    uint32_t r = (((v >> 16) & 255) * a + 7 * (255 - a)) / 255, g = (((v >> 8) & 255) * a + 9 * (255 - a)) / 255,
                             b = ((v & 255) * a + 26 * (255 - a)) / 255;
                    bits[y * (PW * PORTRAITS) + p * PW + x] = 0xFF000000u | r << 16 | g << 8 | b;
                }
        }
    }
    ok = 1;
done:
    free(tex); free(sel);
    if (ok) { s_state = 1; fprintf(stderr, "[ART] %d character portraits from %s\n", PORTRAITS, afs); }
    else {
        fprintf(stderr, "[ART] %s: SELTEX.BIN is not as expected, no portraits\n", afs);
        if (s_dc) { if (s_old) SelectObject(s_dc, s_old); if (s_bm) DeleteObject(s_bm); DeleteDC(s_dc); }
        s_dc = NULL; s_bm = NULL;
    }
}

int mvc2_art_ready(void)
{
    if (!s_state) load();
    return s_state == 1;
}

/* Character ID (mvc2_fighters.c) to portrait: the Abyss forms (0x18-0x1A) share one. */
static int portrait_of(int id)
{
    if (id < 0 || id > 0x3A) return -1;
    if (id <= 0x18) return id;
    if (id <= 0x1A) return 0x18;
    return id - 2;
}

/* A character's portrait in r, cut from the top to r's shape; dim > 0 darkens it (0-255). 0 if there is none. */
int mvc2_art_portrait(HDC dc, int id, const RECT *r, int dim)
{
    int p = portrait_of(id), w = r->right - r->left, h = r->bottom - r->top, sh;
    POINT org;
    if (p < 0 || w <= 0 || h <= 0 || !mvc2_art_ready()) return 0;
    sh = (int)((long long)PW * h / w);
    if (sh > PH) sh = PH;
    if (sh < 1) sh = 1;
    SetStretchBltMode(dc, HALFTONE);
    SetBrushOrgEx(dc, 0, 0, &org);
    StretchBlt(dc, r->left, r->top, w, h, s_dc, p * PW, 0, PW, sh, SRCCOPY);
    SetBrushOrgEx(dc, org.x, org.y, NULL);
    if (dim > 0) {
        BLENDFUNCTION bf = { AC_SRC_OVER, 0, (BYTE)(dim > 255 ? 255 : dim), 0 };
        HDC bdc = CreateCompatibleDC(dc);
        HBITMAP bb = CreateCompatibleBitmap(dc, 1, 1);
        HGDIOBJ ob = SelectObject(bdc, bb);
        SetPixel(bdc, 0, 0, RGB(3, 4, 16));
        GdiAlphaBlend(dc, r->left, r->top, w, h, bdc, 0, 0, 1, 1, bf);
        SelectObject(bdc, ob); DeleteObject(bb); DeleteDC(bdc);
    }
    return 1;
}
