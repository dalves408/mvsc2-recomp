/* Custom music (issue #14).
 *
 * The game's music is 23 CRI ADX tracks in game\xbox\AFS00.AFS (stereo, 44.1 kHz, most of them looped). A player puts
 * .ogg, .mp3, .wav or .adx files in the music folder beside the exe, named after the track each one replaces
 * (music\README.txt has the names). At start each one is decoded, resampled to 44.1 kHz stereo and encoded to ADX like
 * the game's own tracks, and the game is served a rebuilt AFS00.AFS with them in place (xbox_FileReplace, toolkit patch
 * 0035); the file on disk is never changed. Encoded tracks are kept in <data>\music_cache, so only the first start
 * after a song is added or changed takes longer.
 *
 * A song loops when the track it replaces does: from its start, or from loop_start in music\music.ini, or from the
 * LOOPSTART tag that game rips in .ogg often carry. music.ini, one section per track name:
 *     [menu]
 *     loop_start = 12.5   ; seconds; the loop runs from here to the end (or to loop_end)
 *     loop_end = 95       ; seconds; the song is cut here
 *     loop = off          ; on or off; default: as the game's track
 *     volume = 80         ; percent, default 100
 */
#include <windows.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <wchar.h>

#include "../third_party/dr_libs/dr_wav.h"
#include "../third_party/dr_libs/dr_mp3.h"
#define STB_VORBIS_HEADER_ONLY
#define STB_VORBIS_NO_STDIO
#define STB_VORBIS_NO_PUSHDATA_API
#include "../third_party/stb/stb_vorbis.c"

extern int xbox_FileReplace(const char *path, const void *data, unsigned long long size);
extern const char *mvc2_data_dir(void);

#define RATE        44100
#define ADX_HDR     0x800               /* header size, as the game's looped tracks */
#define FRAME       36                  /* one ADX frame: 32 samples of 2 channels, 18 bytes each */
#define CACHE_FMT   "adx1"              /* part of the cache key: change it when the encoder changes */

/* AFS00.AFS entry i, its file names, and what plays it. "game" is the name the game's own code gives the track. */
static const struct { const char *name, *game; } k_tracks[] = {
    { "stage_01", "ADX_S000" }, { "stage_02", "ADX_S010" }, { "stage_03", "ADX_S020" }, { "stage_04", "ADX_S030" },
    { "stage_05", "ADX_S040" }, { "stage_06", "ADX_S050" }, { "stage_07", "ADX_S060" }, { "stage_08", "ADX_S070" },
    { "stage_09", "ADX_S080" }, { "stage_10", "ADX_S090" }, { "stage_11", "ADX_S0A0" }, { "stage_12", "ADX_S0B0" },
    { "capcom_logo", "ADX_CAPL" }, { "opening", "ADX_OPEN" }, { "credits", "ADX_STAF" }, { "select", "ADX_SELC" },
    { "continue", "ADX_CONT" }, { "new_challenger", "ADX_HERE" }, { "game_over", "ADX_OVER" }, { "ranking", "ADX_RANK" },
    { "win", "ADX_WINS" }, { "menu", "ADX_MENU" }, { "track_23", NULL },
};
#define NTRACKS ((int)(sizeof k_tracks / sizeof k_tracks[0]))

static void be16(uint8_t *p, unsigned v) { p[0] = (uint8_t)(v >> 8); p[1] = (uint8_t)v; }
static void be32(uint8_t *p, uint32_t v) { p[0] = (uint8_t)(v >> 24); p[1] = (uint8_t)(v >> 16); p[2] = (uint8_t)(v >> 8); p[3] = (uint8_t)v; }
static uint32_t rbe32(const uint8_t *p) { return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3]; }
static uint32_t rle32(const uint8_t *p) { return (uint32_t)p[3] << 24 | (uint32_t)p[2] << 16 | (uint32_t)p[1] << 8 | p[0]; }

static uint8_t *read_all(const WCHAR *path, size_t *size)
{
    HANDLE h = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, NULL);
    LARGE_INTEGER sz;
    uint8_t *buf = NULL;
    size_t got = 0;
    if (h == INVALID_HANDLE_VALUE) return NULL;
    if (GetFileSizeEx(h, &sz) && sz.QuadPart > 0 && sz.QuadPart < (1ll << 30) && (buf = (uint8_t *)malloc((size_t)sz.QuadPart)) != NULL) {
        while (got < (size_t)sz.QuadPart) {
            DWORD r = 0, want = (DWORD)((size_t)sz.QuadPart - got > (16u << 20) ? (16u << 20) : (size_t)sz.QuadPart - got);
            if (!ReadFile(h, buf + got, want, &r, NULL) || !r) break;
            got += r;
        }
        if (got != (size_t)sz.QuadPart) { free(buf); buf = NULL; }
    }
    CloseHandle(h);
    if (buf) *size = got;
    return buf;
}

static int write_all(const WCHAR *path, const void *data, size_t size)
{
    WCHAR tmp[MAX_PATH];
    HANDLE h;
    DWORD w = 0;
    int ok;
    _snwprintf(tmp, MAX_PATH, L"%s.tmp", path);
    h = CreateFileW(tmp, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, 0, NULL);
    if (h == INVALID_HANDLE_VALUE) return 0;
    ok = WriteFile(h, data, (DWORD)size, &w, NULL) && w == size;
    CloseHandle(h);
    if (ok) ok = MoveFileExW(tmp, path, MOVEFILE_REPLACE_EXISTING) != 0;
    if (!ok) DeleteFileW(tmp);
    return ok;
}

/* ---- Decoding: any of the formats to 2-channel float -------------------------------------------------------------- */

typedef struct {
    float *pcm;                         /* interleaved stereo */
    size_t frames;
    unsigned rate;
    long long tag_start, tag_end;       /* loop from the file's tags, in its own samples; -1 none */
} pcm_t;

static float *to_stereo(float *in, size_t frames, unsigned ch)
{
    float *out;
    size_t i;
    if (ch == 2) return in;
    out = (float *)malloc(frames * 2 * sizeof(float));
    if (out)
        for (i = 0; i < frames; i++) {
            out[2 * i] = in[i * ch];
            out[2 * i + 1] = in[i * ch + (ch > 1 ? 1 : 0)];
        }
    return out;
}

static long long tag_value(const char *c, const char *key)
{
    size_t n = strlen(key);
    if (_strnicmp(c, key, n) || c[n] != '=') return -1;
    return _atoi64(c + n + 1);
}

static int decode(const uint8_t *data, size_t size, const WCHAR *ext, pcm_t *p)
{
    float *raw = NULL;
    unsigned ch = 0;
    memset(p, 0, sizeof *p);
    p->tag_start = p->tag_end = -1;
    if (!_wcsicmp(ext, L"wav")) {
        drwav_uint64 n = 0;
        raw = drwav_open_memory_and_read_pcm_frames_f32(data, size, &ch, &p->rate, &n, NULL);
        p->frames = (size_t)n;
        if (raw && ch != 2) { p->pcm = to_stereo(raw, p->frames, ch); drwav_free(raw, NULL); }
        else p->pcm = raw;
    } else if (!_wcsicmp(ext, L"mp3")) {
        drmp3_config cfg = {0};
        drmp3_uint64 n = 0;
        raw = drmp3_open_memory_and_read_pcm_frames_f32(data, size, &cfg, &n, NULL);
        ch = cfg.channels; p->rate = cfg.sampleRate; p->frames = (size_t)n;
        if (raw && ch != 2) { p->pcm = to_stereo(raw, p->frames, ch); drmp3_free(raw, NULL); }
        else p->pcm = raw;
    } else if (!_wcsicmp(ext, L"ogg")) {
        int err = 0, i;
        long long len_tag = -1;
        stb_vorbis *v = stb_vorbis_open_memory(data, (int)size, &err, NULL);
        stb_vorbis_info info;
        stb_vorbis_comment cm;
        size_t cap, got = 0;
        if (!v) return 0;
        info = stb_vorbis_get_info(v);
        cm = stb_vorbis_get_comment(v);
        for (i = 0; i < cm.comment_list_length; i++) {
            long long x;
            if ((x = tag_value(cm.comment_list[i], "LOOPSTART")) >= 0) p->tag_start = x;
            if ((x = tag_value(cm.comment_list[i], "LOOPEND")) >= 0) p->tag_end = x;
            if ((x = tag_value(cm.comment_list[i], "LOOPLENGTH")) >= 0) len_tag = x;
        }
        if (len_tag > 0 && p->tag_start >= 0 && p->tag_end < 0) p->tag_end = p->tag_start + len_tag;
        p->rate = info.sample_rate;
        cap = stb_vorbis_stream_length_in_samples(v);
        if (!cap) cap = (size_t)info.sample_rate * 60;
        p->pcm = (float *)malloc(cap * 2 * sizeof(float));
        while (p->pcm) {
            int n;
            if (got == cap) {
                float *more = (float *)realloc(p->pcm, cap * 2 * 2 * sizeof(float));
                if (!more) { free(p->pcm); p->pcm = NULL; break; }
                p->pcm = more; cap *= 2;
            }
            n = stb_vorbis_get_samples_float_interleaved(v, 2, p->pcm + got * 2, (int)((cap - got) * 2 > 0x40000000 ? 0x40000000 : (cap - got) * 2));
            if (n <= 0) break;
            got += (size_t)n;
        }
        p->frames = got;
        stb_vorbis_close(v);
        return p->pcm && p->frames && p->rate;
    }
    if (p->pcm != raw && raw == NULL) return 0;
    return p->pcm && p->frames && p->rate;
}

static void pcm_free(pcm_t *p, const WCHAR *ext)
{
    if (!p->pcm) return;
    /* the wav and mp3 buffers come from the decoders (malloc by default), as do the copies made here */
    if (!_wcsicmp(ext, L"wav")) drwav_free(p->pcm, NULL);
    else if (!_wcsicmp(ext, L"mp3")) drmp3_free(p->pcm, NULL);
    else free(p->pcm);
    p->pcm = NULL;
}

/* ---- Resampling to 44.1 kHz: windowed sinc ------------------------------------------------------------------------- */

#define RS_ZC   16                      /* zero crossings each side */
#define RS_RES  512                     /* table steps per zero crossing */
#define RS_PHASES_MAX 2048              /* rates whose ratio to 44.1 kHz needs more phases take the table path */

static float s_kern[RS_ZC * RS_RES + 2]; /* sinc with a Blackman window, |x| in zero crossings */

static void kern_init(void)
{
    const double pi = 3.14159265358979;
    int k;
    for (k = 0; k <= RS_ZC * RS_RES + 1; k++) {
        double x = (double)k / RS_RES, sn = x == 0 ? 1.0 : sin(pi * x) / (pi * x);
        double w = x >= RS_ZC ? 0.0 : 0.42 + 0.5 * cos(pi * x / RS_ZC) + 0.08 * cos(2 * pi * x / RS_ZC);
        s_kern[k] = (float)(sn * w);
    }
}

static double kern(double x)            /* x >= 0, in zero crossings */
{
    double q = x * RS_RES;
    int k = (int)q;
    if (k >= RS_ZC * RS_RES) return 0;
    return s_kern[k] + (s_kern[k + 1] - s_kern[k]) * (q - k);
}

static unsigned gcd(unsigned a, unsigned b) { while (b) { unsigned t = a % b; a = b; b = t; } return a; }

static float *resample(const float *in, size_t n, unsigned rate, size_t *out_n)
{
    const double step = (double)rate / RATE;        /* input samples per output sample */
    const double fc = step > 1.0 ? 0.97 / step : 1.0;  /* cut-off, relative to the input's Nyquist */
    const int K = (int)ceil(RS_ZC / fc);            /* taps each side */
    const unsigned g = gcd(rate, RATE), L = RATE / g, M = rate / g;   /* output i sits at input i*M/L */
    size_t m = (size_t)((unsigned long long)n * L / M), i;
    float *out = (float *)malloc((m ? m : 1) * 2 * sizeof(float)), *w = NULL;
    if (!out) return NULL;
    if (L <= RS_PHASES_MAX && (w = (float *)malloc((size_t)L * 2 * K * sizeof(float))) != NULL) {
        unsigned ph;                    /* polyphase: each phase's taps, normalised, once */
        for (ph = 0; ph < L; ph++) {
            double frac = (double)ph / L, sum = 0;
            int k;
            for (k = 0; k < 2 * K; k++) sum += (w[ph * 2 * K + k] = (float)kern(fabs((double)(K - 1 - k) + frac) * fc));
            if (sum > 1e-9) for (k = 0; k < 2 * K; k++) w[ph * 2 * K + k] = (float)(w[ph * 2 * K + k] / sum);
        }
    }
    for (i = 0; i < m; i++) {
        unsigned long long pos = (unsigned long long)i * M;
        long long c = (long long)(pos / L), j0 = c - K + 1;
        double l = 0, r = 0;
        int k;
        if (w) {
            const float *wp = w + (size_t)(pos % L) * 2 * K;
            if (j0 >= 0 && j0 + 2 * K <= (long long)n) {
                const float *x = in + 2 * j0;
                for (k = 0; k < 2 * K; k++) { l += x[2 * k] * wp[k]; r += x[2 * k + 1] * wp[k]; }
            } else
                for (k = 0; k < 2 * K; k++) {
                    long long j = j0 + k;
                    if (j < 0 || j >= (long long)n) continue;
                    l += in[2 * j] * wp[k]; r += in[2 * j + 1] * wp[k];
                }
        } else {                        /* an odd rate: the kernel per tap */
            double t = (double)pos / L, norm = 0;
            for (k = 0; k < 2 * K; k++) {
                long long j = j0 + k;
                double wt;
                if (j < 0 || j >= (long long)n) continue;
                wt = kern(fabs(t - (double)j) * fc);
                l += in[2 * j] * wt; r += in[2 * j + 1] * wt; norm += wt;
            }
            if (norm > 1e-9) { l /= norm; r /= norm; }
        }
        out[2 * i] = (float)l;
        out[2 * i + 1] = (float)r;
    }
    free(w);
    *out_n = m;
    return out;
}

/* ---- ADX encoding (CRI type 3, 4 bits, as the game's tracks) -------------------------------------------------------- */

static int s_c1, s_c2;                  /* prediction coefficients for a 500 Hz high-pass at 44.1 kHz, 12-bit fixed */

static void adx_coefs(void)
{
    const double pi = 3.14159265358979;
    double a = sqrt(2.0) - cos(2.0 * pi * 500.0 / RATE), b = sqrt(2.0) - 1.0, c = (a - sqrt((a + b) * (a - b))) / b;
    s_c1 = (int)floor(c * 8192.0);
    s_c2 = (int)floor(c * c * -4096.0);
}

static int clip16(int v) { return v > 32767 ? 32767 : v < -32768 ? -32768 : v; }

/* One channel's 32 samples into 18 bytes. The decoder adds its prediction from the samples it decoded, so the error is
 * measured against those (closed loop). The stored scale is one less than the step, as the game's decoder adds one. */
static void adx_block(const short *x, int *h1, int *h2, uint8_t *out)
{
    int j, mx = 0, mn = 0, s1 = *h1, s2 = *h2, scale;
    for (j = 0; j < 32; j++) {
        int d = x[j] - ((s_c1 * s1 + s_c2 * s2) >> 12);
        if (d > mx) mx = d;
        if (d < mn) mn = d;
        s2 = s1; s1 = x[j];
    }
    scale = (mx + 6) / 7;
    if ((-mn + 7) / 8 > scale) scale = (-mn + 7) / 8;
    if (scale < 1) scale = 1;
    if (scale > 0x1000) scale = 0x1000;
    be16(out, (unsigned)(scale - 1));
    s1 = *h1; s2 = *h2;
    for (j = 0; j < 32; j++) {
        int p = (s_c1 * s1 + s_c2 * s2) >> 12, d = x[j] - p, q, y;
        q = d >= 0 ? (d + scale / 2) / scale : -((-d + scale / 2) / scale);
        if (q > 7) q = 7;
        if (q < -8) q = -8;
        y = clip16(q * scale + p);
        s2 = s1; s1 = y;
        if (j & 1) out[2 + j / 2] |= (uint8_t)(q & 15);
        else out[2 + j / 2] = (uint8_t)((q & 15) << 4);
    }
    *h1 = s1; *h2 = s2;
}

/* frames: a multiple of 32. loop_start: in samples, a multiple of 32, or -1 for no loop (the loop ends at the end). */
static uint8_t *adx_encode(const float *pcm, size_t frames, long long loop_start, double volume, size_t *size)
{
    size_t blocks = frames / 32, data = blocks * FRAME, end = ADX_HDR + data, pad, total, b;
    uint8_t *buf;
    int h[2][2] = {{0, 0}, {0, 0}};
    short x[2][32];
    pad = (2048 - (end + 4) % 2048) % 2048;
    if (pad < 14) pad += 2048;
    total = end + 4 + pad;
    buf = (uint8_t *)calloc(1, total);
    if (!buf) return NULL;
    be16(buf, 0x8000);
    be16(buf + 2, ADX_HDR - 4);
    buf[4] = 3; buf[5] = 18; buf[6] = 4; buf[7] = 2;
    be32(buf + 8, RATE);
    be32(buf + 12, (uint32_t)frames);
    be16(buf + 16, 500);
    buf[18] = 3;
    if (loop_start >= 0) {
        be16(buf + 0x16, 1);
        be32(buf + 0x18, 1);
        be32(buf + 0x1C, (uint32_t)loop_start);
        be32(buf + 0x20, (uint32_t)(ADX_HDR + (size_t)loop_start / 32 * FRAME));
        be32(buf + 0x24, (uint32_t)frames);
        be32(buf + 0x28, (uint32_t)end);
    }
    memcpy(buf + ADX_HDR - 6, "(c)CRI", 6);
    for (b = 0; b < blocks; b++) {
        int j, c;
        for (j = 0; j < 32; j++)
            for (c = 0; c < 2; c++) {
                double v = pcm[(b * 32 + j) * 2 + c] * volume * 32767.0;
                x[c][j] = (short)(v > 32767 ? 32767 : v < -32768 ? -32768 : (v >= 0 ? v + 0.5 : v - 0.5));
            }
        adx_block(x[0], &h[0][0], &h[0][1], buf + ADX_HDR + b * FRAME);
        adx_block(x[1], &h[1][0], &h[1][1], buf + ADX_HDR + b * FRAME + 18);
    }
    be16(buf + end, 0x8001);            /* end of stream, then padding to a 2 KB sector, as the game's tracks */
    be16(buf + end + 2, (unsigned)pad);
    *size = total;
    return buf;
}

/* ---- Settings and the cache ---------------------------------------------------------------------------------------- */

static WCHAR s_dir[MAX_PATH];           /* <exe dir>\music */
static char s_afs[MAX_PATH];            /* the game's AFS00.AFS */
static uint32_t s_toc_off[64], s_toc_size[64], s_ntoc;   /* the archive the game is served: where each track is */
static uint8_t s_mine[64];              /* track i is the player's */

/* The format from the file's first bytes; the extension only when they say nothing (a renamed file still plays). */
static const WCHAR *sniff(const WCHAR *path, const WCHAR *ext)
{
    uint8_t h[12] = {0};
    DWORD r = 0;
    HANDLE f = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
    if (f == INVALID_HANDLE_VALUE) return ext;
    ReadFile(f, h, sizeof h, &r, NULL);
    CloseHandle(f);
    if (r < sizeof h) return ext;
    if (!memcmp(h, "RIFF", 4) && !memcmp(h + 8, "WAVE", 4)) return L"wav";
    if (!memcmp(h, "RIFX", 4) || !memcmp(h, "RF64", 4)) return L"wav";
    if (!memcmp(h, "OggS", 4)) return L"ogg";
    if (!memcmp(h, "ID3", 3) || (h[0] == 0xFF && (h[1] & 0xE0) == 0xE0)) return L"mp3";
    if (h[0] == 0x80 && h[1] == 0x00) return L"adx";
    return ext;
}

static double ini_num(const WCHAR *sec, const WCHAR *key, double def)
{
    WCHAR ini[MAX_PATH], v[64];
    _snwprintf(ini, MAX_PATH, L"%s\\music.ini", s_dir);
    GetPrivateProfileStringW(sec, key, L"", v, 64, ini);
    return v[0] ? _wtof(v) : def;
}

static int ini_flag(const WCHAR *sec, const WCHAR *key, int def)
{
    WCHAR ini[MAX_PATH], v[16];
    _snwprintf(ini, MAX_PATH, L"%s\\music.ini", s_dir);
    GetPrivateProfileStringW(sec, key, L"", v, 16, ini);
    if (!v[0]) return def;
    return !_wcsicmp(v, L"on") || !_wcsicmp(v, L"yes") || !_wcsicmp(v, L"true") || !_wcsicmp(v, L"1");
}

static uint64_t fnv(uint64_t h, const void *p, size_t n)
{
    const uint8_t *b = (const uint8_t *)p;
    while (n--) { h ^= *b++; h *= 1099511628211ull; }
    return h;
}

/* Is entry e of the original archive a looped track? */
static int orig_loops(const uint8_t *e, size_t n)
{
    unsigned doff;
    if (n < 0x30 || e[0] != 0x80 || e[1] != 0x00) return 0;
    doff = (unsigned)e[2] << 8 | e[3];
    if (e[18] == 3 && doff >= 0x2C - 4) return rbe32(e + 0x18) != 0;
    if (e[18] == 4 && doff >= 0x38 - 4) return rbe32(e + 0x24) != 0;
    return 0;
}

/* The encoded track for a player's file: from the cache, or made now. */
static uint8_t *track_for(int idx, const WCHAR *path, const WCHAR *ext, const WIN32_FIND_DATAW *fd, int def_loop, size_t *size)
{
    WCHAR sec[64], cdir[MAX_PATH], cfile[MAX_PATH], pat[MAX_PATH];
    char cdir_a[MAX_PATH];
    uint64_t key = 1469598103934665603ull;
    double ls, le, vol;
    int loop;
    uint8_t *src, *out = NULL;
    size_t src_n = 0;
    MultiByteToWideChar(CP_ACP, 0, k_tracks[idx].name, -1, sec, 64);
    ext = sniff(path, ext);
    if (!_wcsicmp(ext, L"adx")) {       /* already ADX: as it is */
        out = read_all(path, size);
        if (out && (*size < 0x20 || out[0] != 0x80 || out[1] != 0x00)) { free(out); out = NULL; }
        return out;
    }
    ls = ini_num(sec, L"loop_start", -1);
    le = ini_num(sec, L"loop_end", -1);
    vol = ini_num(sec, L"volume", 100) / 100.0;
    loop = ini_flag(sec, L"loop", def_loop);
    key = fnv(key, CACHE_FMT, 4);
    key = fnv(key, ext, wcslen(ext) * sizeof(WCHAR));
    key = fnv(key, &fd->nFileSizeLow, sizeof fd->nFileSizeLow);
    key = fnv(key, &fd->nFileSizeHigh, sizeof fd->nFileSizeHigh);
    key = fnv(key, &fd->ftLastWriteTime, sizeof fd->ftLastWriteTime);
    key = fnv(key, &ls, sizeof ls); key = fnv(key, &le, sizeof le); key = fnv(key, &vol, sizeof vol); key = fnv(key, &loop, sizeof loop);
    snprintf(cdir_a, MAX_PATH, "%s\\music_cache", mvc2_data_dir());
    MultiByteToWideChar(CP_ACP, 0, cdir_a, -1, cdir, MAX_PATH);
    CreateDirectoryW(cdir, NULL);
    _snwprintf(cfile, MAX_PATH, L"%s\\%s-%016llx.adx", cdir, sec, (unsigned long long)key);
    if ((out = read_all(cfile, size)) != NULL) return out;

    {                                   /* a stale cache file of this track goes */
        WIN32_FIND_DATAW cf;
        HANDLE fh;
        _snwprintf(pat, MAX_PATH, L"%s\\%s-*.adx", cdir, sec);
        if ((fh = FindFirstFileW(pat, &cf)) != INVALID_HANDLE_VALUE) {
            do { WCHAR old[MAX_PATH]; _snwprintf(old, MAX_PATH, L"%s\\%s", cdir, cf.cFileName); DeleteFileW(old); } while (FindNextFileW(fh, &cf));
            FindClose(fh);
        }
    }
    if ((src = read_all(path, &src_n)) != NULL) {
        pcm_t p;
        if (decode(src, src_n, ext, &p)) {
            float *pcm = p.pcm;
            size_t frames = p.frames;
            long long start = -1, endf = -1;
            double ratio = (double)RATE / p.rate;
            if (p.rate != RATE) {
                size_t m = 0;
                float *rs = resample(p.pcm, p.frames, p.rate, &m);
                if (rs) { pcm = rs; frames = m; }
            }
            if (p.tag_start >= 0) start = (long long)(p.tag_start * ratio + 0.5);
            if (p.tag_end > 0) endf = (long long)(p.tag_end * ratio + 0.5);
            if (ls >= 0) start = (long long)(ls * RATE + 0.5);
            if (le > 0) endf = (long long)(le * RATE + 0.5);
            if (endf > 0 && (size_t)endf < frames) frames = (size_t)endf;
            if (!loop) start = -1;
            else if (start < 0 || (size_t)start >= frames) start = 0;
            if (start > 0) start = (start + 16) / 32 * 32;
            if (loop) frames = frames / 32 * 32;            /* a loop ends on a whole frame */
            else {
                size_t padded = (frames + 31) / 32 * 32;     /* silence to the end of the last frame */
                if (padded != frames) {
                    float *grown = pcm == p.pcm ? NULL : (float *)realloc(pcm, padded * 2 * sizeof(float));
                    if (pcm == p.pcm) frames = frames / 32 * 32;
                    else if (grown) { memset(grown + frames * 2, 0, (padded - frames) * 2 * sizeof(float)); pcm = grown; frames = padded; }
                    else frames = frames / 32 * 32;
                }
            }
            if (start >= (long long)frames) start = 0;
            if (frames >= 32) out = adx_encode(pcm, frames, start, vol, size);
            if (out) write_all(cfile, out, *size);
            if (pcm != p.pcm) free(pcm);
            fprintf(stderr, "[MUSIC] %s: %.1f s from %u Hz%s\n", k_tracks[idx].name, (double)frames / RATE, p.rate,
                    start < 0 ? ", no loop" : start ? ", loops from its loop point" : ", loops");
            pcm_free(&p, ext);
        }
        free(src);
    }
    return out;
}

/* ---- Making the tracks, in parallel -------------------------------------------------------------------------------- */

typedef struct {
    int idx, loops;
    WIN32_FIND_DATAW fd;
    WCHAR path[MAX_PATH], ext[8];
    uint8_t *out;
    size_t size;
} music_job;

static music_job *s_jobs;
static LONG s_njobs;
static volatile LONG *s_next;

static DWORD WINAPI music_worker(LPVOID unused)
{
    LONG j;
    (void)unused;
    while ((j = InterlockedIncrement(s_next) - 1) < s_njobs) {
        music_job *m = &s_jobs[j];
        m->out = track_for(m->idx, m->path, m->ext, &m->fd, m->loops, &m->size);
    }
    return 0;
}

/* ---- The archive --------------------------------------------------------------------------------------------------- */

static int track_index(const WCHAR *stem)
{
    int i;
    for (i = 0; i < NTRACKS; i++) {
        WCHAR a[64], b[64] = L"";
        MultiByteToWideChar(CP_ACP, 0, k_tracks[i].name, -1, a, 64);
        if (k_tracks[i].game) MultiByteToWideChar(CP_ACP, 0, k_tracks[i].game, -1, b, 64);
        if (!_wcsicmp(stem, a) || (b[0] && !_wcsicmp(stem, b))) return i;
    }
    return -1;
}

/* The track table of the file as it is (no songs of the player's), for mvc2_music_now. */
static void read_toc(const WCHAR *afs)
{
    uint8_t h[8 + 64 * 8];
    DWORD r = 0;
    uint32_t i, n;
    HANDLE f = CreateFileW(afs, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
    if (f == INVALID_HANDLE_VALUE) return;
    ReadFile(f, h, sizeof h, &r, NULL);
    CloseHandle(f);
    if (r < 16 || memcmp(h, "AFS", 4)) return;
    n = rle32(h + 4);
    if (n > 64 || 8 + n * 8 > r) return;
    for (i = 0; i < n; i++) { s_toc_off[i] = rle32(h + 8 + i * 8); s_toc_size[i] = rle32(h + 12 + i * 8); }
    s_ntoc = n;
}

/* The name of the track playing now (the music archive's last read), with " (YOURS)" for a player's song, in buf;
 * NULL when not known (nothing played yet, or the archive is read from the drive). For the F1 menu. */
/* The music level, 0-100 (F1 > GAME > Music volume; [sound] music in settings.ini, default 100; MVC2_MUSIC_VOLUME for
 * tests), as 0.1 dB added to the game's own volume of each track (recomp_manual.c, music_setvol). A level is heard as
 * the square of its fraction (half way: -12 dB), the way volume sliders are; 0 is silence. */
static volatile LONG s_music_pct = -1;
static void music_ini(char *out, size_t n) { snprintf(out, n, "%s\\settings.ini", mvc2_data_dir()); }
int mvc2_music_volume(void)
{
    if (s_music_pct < 0) {
        char ini[MAX_PATH];
        const char *e = getenv("MVC2_MUSIC_VOLUME");
        int v;
        music_ini(ini, sizeof ini);
        v = e ? atoi(e) : (int)GetPrivateProfileIntA("sound", "music", 100, ini);
        InterlockedExchange(&s_music_pct, v < 0 ? 0 : v > 100 ? 100 : v);
    }
    return (int)s_music_pct;
}
int mvc2_music_atten(void)
{
    int p = mvc2_music_volume();
    if (p >= 100) return 0;
    if (p <= 0) return -999;
    return (int)floor(400.0 * log10(p / 100.0) + 0.5);
}
void mvc2_music_volume_set(int pct)
{
    extern void mvc2_music_resend(void);
    char ini[MAX_PATH], v[16];
    pct = pct < 0 ? 0 : pct > 100 ? 100 : pct;
    InterlockedExchange(&s_music_pct, pct);
    music_ini(ini, sizeof ini);
    snprintf(v, sizeof v, "%d", pct);
    WritePrivateProfileStringA("sound", "music", v, ini);
    mvc2_music_resend();
}
/* The sound effects level, 0-100 (F1 > GAME > Effects volume; [sound] effects in settings.ini, default 100;
 * MVC2_SFX_VOLUME for tests): every voice of the sound chip but the music's is scaled by it (the toolkit's
 * apu_set_sfx_gain), heard as the square of its fraction like the music's. */
static volatile LONG s_sfx_pct = -1, s_sfx_sent = -1;
int mvc2_sfx_volume(void)
{
    if (s_sfx_pct < 0) {
        char ini[MAX_PATH];
        const char *e = getenv("MVC2_SFX_VOLUME");
        int v;
        music_ini(ini, sizeof ini);
        v = e ? atoi(e) : (int)GetPrivateProfileIntA("sound", "effects", 100, ini);
        InterlockedExchange(&s_sfx_pct, v < 0 ? 0 : v > 100 ? 100 : v);
    }
    return (int)s_sfx_pct;
}
void mvc2_sfx_volume_set(int pct)
{
    char ini[MAX_PATH], v[16];
    pct = pct < 0 ? 0 : pct > 100 ? 100 : pct;
    InterlockedExchange(&s_sfx_pct, pct);
    music_ini(ini, sizeof ini);
    snprintf(v, sizeof v, "%d", pct);
    WritePrivateProfileStringA("sound", "effects", v, ini);
}
/* Once a frame (mvc2_net_run_frame): the effects level to the sound chip when it changes, and the music's volume sent
 * again, 4 times a second and when a voice the music played on went off: the sound chip marks a voice as the music's
 * when the music's volume reaches it, and the console's DirectSound only passes a volume on to a buffer that plays
 * (a track's first volume comes before it plays). */
void mvc2_music_frame(void)
{
    extern void apu_set_sfx_gain(float g);
    extern long apu_music_voice_offs(void);
    extern void mvc2_music_resend(void);
    static long offs;
    static int n;
    int p = mvc2_sfx_volume();
    long o = apu_music_voice_offs();
    if (p != s_sfx_sent) { apu_set_sfx_gain((float)(p / 100.0) * (float)(p / 100.0)); InterlockedExchange(&s_sfx_sent, p); }
    if (o != offs || ++n >= 15) { offs = o; n = 0; mvc2_music_resend(); }
}
/* TEST (MVC2_MUSIC_STEPTEST=seconds,level): the level changes that long after the start, as the F1 slider changes it. */
static DWORD WINAPI music_step_test(LPVOID unused)
{
    const char *e = getenv("MVC2_MUSIC_STEPTEST");
    (void)unused;
    Sleep((DWORD)(atof(e) * 1000));
    fprintf(stderr, "[MUSIC] test: the level goes to %d\n", atoi(strchr(e, ',') ? strchr(e, ',') + 1 : "0"));
    mvc2_music_volume_set(atoi(strchr(e, ',') ? strchr(e, ',') + 1 : "0"));
    return 0;
}

const char *mvc2_music_now(char *buf, size_t n)
{
    extern long long xbox_FileLastRead(const char *path);
    long long off;
    uint32_t i;
    if (!s_afs[0] || !s_ntoc || (off = xbox_FileLastRead(s_afs)) < 0) return NULL;
    for (i = 0; i < s_ntoc && i < (uint32_t)NTRACKS; i++)
        if ((unsigned long long)off >= s_toc_off[i] && (unsigned long long)off < (unsigned long long)s_toc_off[i] + s_toc_size[i]) {
            snprintf(buf, n, "%s%s", k_tracks[i].name, s_mine[i] ? " (YOURS)" : "");
            return buf;
        }
    return NULL;
}

/* Rebuild AFS00.AFS with the player's songs and serve it in place of the file. Call before the game opens it (before
 * xbox_FilePreload). game_dir: the game folder. */
void mvc2_music_init(const char *game_dir)
{
    if (getenv("MVC2_MUSIC_STEPTEST")) CloseHandle(CreateThread(NULL, 0, music_step_test, NULL, 0, NULL));
    char afs_a[MAX_PATH];
    WCHAR afs[MAX_PATH], pat[MAX_PATH];
    WIN32_FIND_DATAW fd;
    HANDLE fh;
    uint8_t *orig, *rep[NTRACKS] = {0}, *out;
    size_t orig_n = 0, rep_n[NTRACKS] = {0}, total, pos;
    uint32_t n, first, i;
    int found = 0, same = getenv("RECOMP_MUSIC_SAME") != NULL;   /* dev: serve the archive unchanged, to trace it */
    DWORD t0 = GetTickCount();
    WCHAR *sl;

    if (!GetModuleFileNameW(NULL, s_dir, MAX_PATH - 8) || (sl = wcsrchr(s_dir, L'\\')) == NULL) { s_dir[0] = 0; wcsncat(s_dir, L".\\music", 16); }
    else { *sl = 0; wcsncat(s_dir, L"\\music", 16); }   /* not wcscpy: on Linux its letters are 32-bit */
    snprintf(afs_a, MAX_PATH, "%s\\xbox\\AFS00.AFS", game_dir);
    MultiByteToWideChar(CP_ACP, 0, afs_a, -1, afs, MAX_PATH);

    _snwprintf(pat, MAX_PATH, L"%s\\*.*", s_dir);
    fh = FindFirstFileW(pat, &fd);
    snprintf(s_afs, MAX_PATH, "%s", afs_a);
    if (fh == INVALID_HANDLE_VALUE && !same) { read_toc(afs); return; }
    if (fh != INVALID_HANDLE_VALUE) {
        do {
            WCHAR stem[MAX_PATH], *dot;
            if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
            wcsncpy(stem, fd.cFileName, MAX_PATH - 1); stem[MAX_PATH - 1] = 0;
            if ((dot = wcsrchr(stem, L'.')) == NULL) continue;
            *dot = 0;
            if (_wcsicmp(dot + 1, L"ogg") && _wcsicmp(dot + 1, L"mp3") && _wcsicmp(dot + 1, L"wav") && _wcsicmp(dot + 1, L"adx")) continue;
            if (track_index(stem) < 0) fprintf(stderr, "[MUSIC] %S: no track has that name (see music\\README.txt)\n", fd.cFileName);
            else found++;
        } while (FindNextFileW(fh, &fd));
        FindClose(fh);
    }
    if (!found && !same) { read_toc(afs); return; }

    if ((orig = read_all(afs, &orig_n)) == NULL || orig_n < 16 || memcmp(orig, "AFS", 4)) {
        fprintf(stderr, "[MUSIC] could not read %s, the game's own music plays\n", afs_a);
        free(orig);
        return;
    }
    n = rle32(orig + 4);
    if (n == 0 || n > 4096 || 8 + (size_t)n * 8 + 8 > orig_n) { free(orig); return; }
    for (i = 0; i < n; i++) {
        uint32_t o = rle32(orig + 8 + i * 8), s = rle32(orig + 12 + i * 8);
        if ((size_t)o + s > orig_n) { fprintf(stderr, "[MUSIC] %s is not as expected, the game's own music plays\n", afs_a); free(orig); return; }
    }
    if (n != (uint32_t)NTRACKS) fprintf(stderr, "[MUSIC] AFS00.AFS has %u tracks, expected %d\n", n, NTRACKS);
    adx_coefs();
    kern_init();

    if (found) {                        /* the songs, on as many threads as there are cores */
        static music_job jobs[NTRACKS];
        uint8_t claimed[NTRACKS] = {0};
        LONG nj = 0, next = 0;
        HANDLE th[16];
        SYSTEM_INFO si;
        int nt, t;
        fh = FindFirstFileW(pat, &fd);
        do {
            WCHAR stem[MAX_PATH], *dot;
            int idx;
            if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
            wcsncpy(stem, fd.cFileName, MAX_PATH - 1); stem[MAX_PATH - 1] = 0;
            if ((dot = wcsrchr(stem, L'.')) == NULL) continue;
            *dot = 0;
            if (_wcsicmp(dot + 1, L"ogg") && _wcsicmp(dot + 1, L"mp3") && _wcsicmp(dot + 1, L"wav") && _wcsicmp(dot + 1, L"adx")) continue;
            idx = track_index(stem);
            if (idx < 0 || (uint32_t)idx >= n) continue;
            if (claimed[idx]) { fprintf(stderr, "[MUSIC] %S: %s already has a song, this one is left out\n", fd.cFileName, k_tracks[idx].name); continue; }
            claimed[idx] = 1;
            jobs[nj].idx = idx;
            jobs[nj].fd = fd;
            _snwprintf(jobs[nj].path, MAX_PATH, L"%s\\%s", s_dir, fd.cFileName);
            wcsncpy(jobs[nj].ext, dot + 1, 7); jobs[nj].ext[7] = 0;
            jobs[nj].loops = orig_loops(orig + rle32(orig + 8 + idx * 8), rle32(orig + 12 + idx * 8));
            jobs[nj].out = NULL; jobs[nj].size = 0;
            nj++;
        } while (FindNextFileW(fh, &fd) && nj < NTRACKS);
        FindClose(fh);
        GetSystemInfo(&si);
        nt = (int)si.dwNumberOfProcessors;
        if (nt > nj) nt = nj;
        if (nt > 16) nt = 16;
        if (nt < 1) nt = 1;
        s_jobs = jobs; s_njobs = nj; s_next = &next;
        for (t = 0; t < nt; t++) th[t] = CreateThread(NULL, 0, music_worker, NULL, 0, NULL);
        for (t = 0; t < nt; t++) if (th[t]) { WaitForSingleObject(th[t], INFINITE); CloseHandle(th[t]); }
        if (nt && !th[0]) music_worker(NULL);   /* no thread: here */
        for (t = 0; t < nj; t++) {
            rep[jobs[t].idx] = jobs[t].out;
            rep_n[jobs[t].idx] = jobs[t].size;
            if (!jobs[t].out) fprintf(stderr, "[MUSIC] %S could not be read as %S, the game's own track plays\n", jobs[t].fd.cFileName, jobs[t].ext);
        }
    }

    first = rle32(orig + 8);            /* the data starts where the original's does (it leaves room for the table) */
    total = first;
    for (i = 0; i < n; i++) total += ((rep[i] ? rep_n[i] : rle32(orig + 12 + i * 8)) + 2047) & ~(size_t)2047;
    out = (uint8_t *)calloc(1, total);
    if (!out) { free(orig); for (i = 0; i < n; i++) free(rep[i]); return; }
    memcpy(out, orig, 8);
    pos = first;
    found = 0;
    for (i = 0; i < n; i++) {
        size_t s = rep[i] ? rep_n[i] : rle32(orig + 12 + i * 8);
        memcpy(out + pos, rep[i] ? rep[i] : orig + rle32(orig + 8 + i * 8), s);
        out[8 + i * 8] = (uint8_t)pos; out[9 + i * 8] = (uint8_t)(pos >> 8); out[10 + i * 8] = (uint8_t)(pos >> 16); out[11 + i * 8] = (uint8_t)(pos >> 24);
        out[12 + i * 8] = (uint8_t)s; out[13 + i * 8] = (uint8_t)(s >> 8); out[14 + i * 8] = (uint8_t)(s >> 16); out[15 + i * 8] = (uint8_t)(s >> 24);
        if (i < 64) { s_toc_off[i] = (uint32_t)pos; s_toc_size[i] = (uint32_t)s; s_mine[i] = rep[i] != NULL; }
        pos += (s + 2047) & ~(size_t)2047;
        if (rep[i]) found++;
        free(rep[i]);
    }
    free(orig);
    s_ntoc = n < 64 ? n : 64;
    if (!xbox_FileReplace(afs_a, out, total)) {
        fprintf(stderr, "[MUSIC] could not serve the new AFS00.AFS, the game's own music plays\n");
        free(out);
        memset(s_mine, 0, sizeof s_mine);
        read_toc(afs);
        return;
    }
    fprintf(stderr, "[MUSIC] %d of %u tracks replaced (%lu ms)\n", found, n, GetTickCount() - t0);
}
