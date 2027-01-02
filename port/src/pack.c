/* pack.c - the hi-res texture pack on Linux and Android: src/gpu_backend.c's rules, for SDL3's GPU API.
 * <16 hex digits of pixel_hash>_<16 hex digits of alpha_hash>*.dds or .png in data/texture_pack or a texture_pack folder
 * next to the game (subfolders allowed) replace the decoded texture of that hash, any size; those in the mod that is
 * switched on (src/mvc2_mods.c) go before them. A replacement whose alpha_hash
 * differs is not used: the original is drawn instead. */
#include <windows.h>
#include <SDL3/SDL.h>
#include <stdlib.h>
#include <string.h>
#include "render_gpu.h"

typedef struct { uint64_t hash, alpha; char path[MAX_PATH]; int mod; } PackEnt;
static PackEnt *s_pack;
static int s_npack, s_pack_cap, s_pack_scanned, s_pack_mod, s_bc7 = -1, s_astc;

static int is_ext(const char *n, const char *e) { size_t l = strlen(n); return l > 4 && !_stricmp(n + l - 4, e); }

static void pack_scan(const char *dir, int depth)
{
    char pat[MAX_PATH], sub[MAX_PATH];
    WIN32_FIND_DATAA fd;
    HANDLE h;
    if (snprintf(pat, sizeof pat, "%s\\*", dir) >= (int)sizeof pat) return;
    if ((h = FindFirstFileA(pat, &fd)) == INVALID_HANDLE_VALUE) return;
    do {
        const char *n = fd.cFileName;
        char hex[17];
        if (n[0] == '.') continue;
        if (snprintf(sub, sizeof sub, "%s\\%s", dir, n) >= (int)sizeof sub) continue;
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) { if (depth < 4) pack_scan(sub, depth + 1); continue; }
        if (strlen(n) <= 38 || !(is_ext(n, ".png") || (is_ext(n, ".dds"))) || strspn(n, "0123456789abcdefABCDEF") != 16 || n[16] != '_'
            || strspn(n + 17, "0123456789abcdefABCDEF") != 16) continue;
        if (s_npack == s_pack_cap) {
            int cap = s_pack_cap ? s_pack_cap * 2 : 1024;
            PackEnt *p = realloc(s_pack, (size_t)cap * sizeof *p);
            if (!p) break;
            s_pack = p; s_pack_cap = cap;
        }
        memcpy(hex, n, 16); hex[16] = 0; s_pack[s_npack].hash = strtoull(hex, NULL, 16);
        memcpy(hex, n + 17, 16); s_pack[s_npack].alpha = strtoull(hex, NULL, 16);
        s_pack[s_npack].mod = s_pack_mod;
        strcpy(s_pack[s_npack++].path, sub);
    } while (FindNextFileA(h, &fd));
    FindClose(h);
}

static int pack_cmp(const void *a, const void *b)
{
    const PackEnt *x = a, *y = b;
    if (x->hash != y->hash) return x->hash < y->hash ? -1 : 1;
    if (x->mod != y->mod) return y->mod - x->mod;
    return is_ext(y->path, ".dds") - is_ext(x->path, ".dds");       /* one hash in two forms: the .dds first, as it needs no decoding */
}

static void pack_scan_all(void)
{
    extern const char *mvc2_data_dir(void), *mvc2_mods_folder(void);
    char dir[MAX_PATH], *sl;
    int r, w = 1, n = 0;
    s_npack = 0;
    s_pack_mod = 1; if (mvc2_mods_folder()[0]) pack_scan(mvc2_mods_folder(), 0);
    s_pack_mod = 0;
    snprintf(dir, sizeof dir, "%s\\texture_pack", mvc2_data_dir());
    pack_scan(dir, 0);
    { extern const char *port_storage_big(void); if (port_storage_big()[0]) { snprintf(dir, sizeof dir, "%s\\texture_pack", port_storage_big()); pack_scan(dir, 0); } }
    if (GetModuleFileNameA(NULL, dir, MAX_PATH) && (sl = strrchr(dir, '\\')) != NULL && (size_t)(sl - dir) < MAX_PATH - 20) { strcpy(sl, "\\texture_pack"); pack_scan(dir, 0); }
    if (s_npack) {
        qsort(s_pack, (size_t)s_npack, sizeof *s_pack, pack_cmp);
        for (r = 1; r < s_npack; r++) if (s_pack[r].hash != s_pack[w - 1].hash) s_pack[w++] = s_pack[r];
        s_npack = w;
    }
    for (r = 0; r < s_npack; r++) n += s_pack[r].mod;
    fprintf(stderr, "[GPU] hi-res texture pack: %d files, %d of them the mod's\n", s_npack, n);
}

int mvc2_pack_count(void)
{
    if (!s_pack_scanned) { s_pack_scanned = 1; pack_scan_all(); }
    return s_npack;
}

/* How many of them are the main pack's, not the mod's: the F1 menu offers the download while there are none. */
int mvc2_pack_main(void)
{
    int i, n = 0;
    mvc2_pack_count();
    for (i = 0; i < s_npack; i++) n += !s_pack[i].mod;
    return n;
}

/* Just installed (the F1 menu): asked for from any thread, done on the renderer's before its next texture. */
static volatile LONG s_rescan;
void mvc2_pack_rescan(void) { InterlockedExchange(&s_rescan, 1); }
void port_pack_take_rescan(void) { if (s_rescan && InterlockedExchange(&s_rescan, 0)) { s_pack_scanned = 1; pack_scan_all(); } }

/* gpu_backend.c's pixel_hash (every pixel's colour) and alpha_hash (alpha in 32 steps), position-dependent */
static uint64_t hash_of(const uint32_t *argb, uint32_t w, uint32_t h, uint32_t shift, uint32_t mask)
{
    const uint64_t K = 0x9E3779B97F4A7C15ull;
    uint64_t x = ((uint64_t)w << 32) | h, mul = K;
    size_t i, n = (size_t)w * h;
    for (i = 0; i < n; i++, mul += K * 2) x += (uint64_t)((argb[i] >> shift) & mask) * mul;
    x ^= x >> 29;
    x *= K;
    return x ^ (x >> 32);
}

/* The pack is BC7 for PCs and ASTC for phones and tablets, many of which read no BC7. A pack of either kind works wherever the card reads it. */
int port_pack_usable(void)
{
    if (s_bc7 < 0 && g_port_gpu) {
        s_bc7 = SDL_GPUTextureSupportsFormat(g_port_gpu, SDL_GPU_TEXTUREFORMAT_BC7_RGBA_UNORM, SDL_GPU_TEXTURETYPE_2D, SDL_GPU_TEXTUREUSAGE_SAMPLER);
        s_astc = SDL_GPUTextureSupportsFormat(g_port_gpu, SDL_GPU_TEXTUREFORMAT_ASTC_4x4_UNORM, SDL_GPU_TEXTURETYPE_2D, SDL_GPU_TEXTUREUSAGE_SAMPLER)
              && SDL_GPUTextureSupportsFormat(g_port_gpu, SDL_GPU_TEXTUREFORMAT_ASTC_6x6_UNORM, SDL_GPU_TEXTURETYPE_2D, SDL_GPU_TEXTUREUSAGE_SAMPLER);
        fprintf(stderr, "[GPU] packed textures this card reads:%s%s%s\n", s_bc7 ? " BC7" : "", s_astc ? " ASTC" : "", s_bc7 || s_astc ? "" : " none");
    }
    return s_bc7 > 0 || s_astc;
}

/* Can this device show the pack this build downloads? ASTC on Android, BC7 elsewhere (cmake/texture_payload.cmake). */
int port_pack_ours(void)
{
    port_pack_usable();
#ifdef __ANDROID__
    return s_astc > 0;
#else
    return s_bc7 > 0;
#endif
}

/* A .dds with a DX10 header, mips as stored: no decoding and no mip generation. */
static SDL_GPUTexture *from_dds(const char *path, PortUpload up)
{
    enum { HDR = 4 + 124 + 20, BC7 = 98, BGRA = 87, ASTC4 = 134, ASTC6 = 150 };       /* DXGI's numbers; ASTC's were once set aside there */
    FILE *f = fopen(path, "rb");
    SDL_GPUTexture *t = NULL;
    uint8_t *buf = NULL;
    long size;
    if (!f) return NULL;
    fseek(f, 0, SEEK_END); size = ftell(f); fseek(f, 0, SEEK_SET);
    if (size > HDR && (buf = malloc((size_t)size)) != NULL && fread(buf, 1, (size_t)size, f) == (size_t)size && !memcmp(buf, "DDS ", 4) && !memcmp(buf + 84, "DX10", 4)) {
        uint32_t w, h, mips, fmt, m, mw, mh, need = 0;
        memcpy(&h, buf + 12, 4); memcpy(&w, buf + 16, 4); memcpy(&mips, buf + 28, 4); memcpy(&fmt, buf + 128, 4);
        if (!mips) mips = 1;
        port_pack_usable();
#define SIDE (fmt == ASTC6 ? 6u : 4u)
#define LEVEL(a, b) (fmt != BGRA ? (((a) + SIDE - 1) / SIDE) * (((b) + SIDE - 1) / SIDE) * 16 : (a) * (b) * 4)
        if (((fmt == BC7 && s_bc7 > 0) || ((fmt == ASTC4 || fmt == ASTC6) && s_astc) || fmt == BGRA) && mips <= 16 && w && h && w <= 16384 && h <= 16384) {
            for (m = 0, mw = w, mh = h; m < mips; m++) { need += LEVEL(mw, mh); mw = mw > 1 ? mw / 2 : 1; mh = mh > 1 ? mh / 2 : 1; }
            if (need <= (uint32_t)(size - HDR)
                && (t = port_gpu_texture(w, h, fmt == BC7 ? SDL_GPU_TEXTUREFORMAT_BC7_RGBA_UNORM : fmt == ASTC4 ? SDL_GPU_TEXTUREFORMAT_ASTC_4x4_UNORM
                                             : fmt == ASTC6 ? SDL_GPU_TEXTUREFORMAT_ASTC_6x6_UNORM : SDL_GPU_TEXTUREFORMAT_B8G8R8A8_UNORM, SDL_GPU_TEXTUREUSAGE_SAMPLER, mips)) != NULL) {
                const uint8_t *q = buf + HDR;
                for (m = 0, mw = w, mh = h; m < mips; m++) { up(t, mw, mh, m, q, LEVEL(mw, mh)); q += LEVEL(mw, mh); mw = mw > 1 ? mw / 2 : 1; mh = mh > 1 ? mh / 2 : 1; }
            }
        }
    }
    free(buf);
    fclose(f);
    return t;
}

static SDL_GPUTexture *from_png(const char *path, PortUpload up)
{
    extern uint32_t *port_load_picture(const char *path, UINT *w, UINT *h);
    UINT w = 0, h = 0;
    uint32_t *px = port_load_picture(path, &w, &h), mips = 1, m, x, y, k;
    SDL_GPUTexture *t = NULL;
    if (px && w && h) {
        while ((w >> mips) || (h >> mips)) mips++;
        if ((t = port_gpu_texture(w, h, SDL_GPU_TEXTUREFORMAT_B8G8R8A8_UNORM, SDL_GPU_TEXTUREUSAGE_SAMPLER, mips)) != NULL)
            for (m = 0; m < mips; m++) {
                uint32_t nw = w > 1 ? w / 2 : 1, nh = h > 1 ? h / 2 : 1;
                up(t, w, h, m, px, w * h * 4);
                for (y = 0; y < nh; y++) for (x = 0; x < nw; x++) {         /* half the size, in place: the average of four */
                    uint32_t x1 = x * 2 + 1 < w ? x * 2 + 1 : w - 1, y1 = y * 2 + 1 < h ? y * 2 + 1 : h - 1, x0 = w > 1 ? x * 2 : 0, y0 = h > 1 ? y * 2 : 0, v = 0;
                    const uint32_t p[4] = { px[y0 * w + x0], px[y0 * w + x1], px[y1 * w + x0], px[y1 * w + x1] };
                    for (k = 0; k < 32; k += 8) v |= (((p[0] >> k & 255) + (p[1] >> k & 255) + (p[2] >> k & 255) + (p[3] >> k & 255) + 2) / 4) << k;
                    px[y * nw + x] = v;
                }
                w = nw; h = nh;
            }
    }
    free(px);
    return t;
}

SDL_GPUTexture *port_pack_texture(const uint32_t *argb, uint32_t w, uint32_t h, PortUpload up)
{
    static unsigned n, nd;
    uint64_t hash = hash_of(argb, w, h, 0, 0xFFFFFFu);
    int lo = 0, hi = s_npack - 1, m = 0;
    SDL_GPUTexture *t;
    while (lo <= hi) {
        m = (lo + hi) / 2;
        if (s_pack[m].hash == hash) break;
        if (s_pack[m].hash < hash) lo = m + 1; else hi = m - 1;
    }
    if (lo > hi) return NULL;
    if (s_pack[m].alpha != hash_of(argb, w, h, 27, 31)) {
        if (nd++ < 40) fprintf(stderr, "[GPU] pack alpha differs, keeping the original: %s\n", s_pack[m].path);
        return NULL;
    }
    t = is_ext(s_pack[m].path, ".dds") ? from_dds(s_pack[m].path, up) : from_png(s_pack[m].path, up);
    if (n++ < 40 || n % 100 == 0) fprintf(stderr, "[GPU] pack #%u ok=%d %016llX\n", n, t != NULL, (unsigned long long)hash);
    return t;
}
