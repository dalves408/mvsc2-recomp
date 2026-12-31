/* firstrun_posix.c - the first start on Linux and Android: the game files are copied out of the player's own disc image.
 * What src/mvc2_firstrun.c and installer/mvc2_import.c do on Windows, in the game's own window: an .iso or .xiso beside the
 * game (or in "Game Files" there) is taken by itself, else the player picks one. Only the files in installer/manifest.h are
 * written, once default.xbe is the version this build was made from, into a folder beside game_files that is moved into
 * place at the end. Read through SDL, which also reads what Android's file picker gives. */
#include <windows.h>
#include <SDL3/SDL.h>
#include <pthread.h>
#include <stdlib.h>
#include <string.h>
#include "mvc2_ui.h"
#include "manifest.h"
#include "sha256.h"
#include "render_gpu.h"
#include "storage.h"

#define SECTOR 2048ull
enum { ASK, BUSY, FAILED, READY, GONE };
enum { FIRST, LOST, MOVE };              /* the page: the first start; the SD card with the game files is not there; moving them */
static int s_page, s_card;               /* s_card: this first start copies to the SD card */
static volatile int s_state = ASK;
static volatile unsigned long long s_done;
static char s_src[1100], s_err[300], s_dest[1100], s_stage[1100];
static SDL_IOStream *s_img;
static unsigned long long s_base;
static unsigned char s_have[MANIFEST_COUNT];
static int s_only_xbe, s_bad;
static pthread_mutex_t s_mx = PTHREAD_MUTEX_INITIALIZER;
static char s_pick[1100];
extern HWND xbox_fb_window(void);
static HWND s_w;
volatile int port_first_run_open;                       /* no touch controls over this page (touch.c) */
static UiFonts s_f;
static RECT s_btn[3];
static int s_hot = -1;

/* ---- the disc ------------------------------------------------------------------------------------ */

static int find(const char *rel) { int i; for (i = 0; i < MANIFEST_COUNT; i++) if (!_stricmp(MANIFEST[i].path, rel)) return i; return -1; }
static int img_read(unsigned long long off, void *b, size_t n) { return SDL_SeekIO(s_img, (Sint64)off, SDL_IO_SEEK_SET) >= 0 && SDL_ReadIO(s_img, b, n) == n; }

static int write_file(int i, unsigned long long at, Sha *sha)
{
    static unsigned char buf[1 << 20];
    unsigned long long left = MANIFEST[i].size;
    char p[1400], *q;
    FILE *f;
    snprintf(p, sizeof p, "%s/%s", s_stage, MANIFEST[i].path);
    for (q = p + strlen(s_stage) + 1; (q = strchr(q, '/')) != NULL; q++) { *q = 0; CreateDirectoryA(p, NULL); *q = '/'; }
    if (!(f = fopen(p, "wb"))) return 6;
    while (left) {
        size_t n = left < sizeof buf ? (size_t)left : sizeof buf;
        if (!img_read(at, buf, n)) { fclose(f); return 5; }
        if (fwrite(buf, 1, n, f) != n) { fclose(f); return 6; }
        if (sha) sha_add(sha, buf, n);
        left -= n; at += n;
        if (!s_only_xbe) s_done += n;
    }
    return fclose(f) ? 6 : 0;
}

/* The directory is a binary tree of entries: left and right in units of 4 bytes. */
static void walk(unsigned long long sector, unsigned size, const char *prefix, int depth)
{
    struct { unsigned pos; int state; } st[512];
    unsigned char *d;
    int sp = 1;
    if (s_bad || !size || size > (16u << 20) || depth > 8) return;
    if (!(d = malloc(size)) || !img_read(s_base + sector * SECTOR, d, size)) { free(d); s_bad = 3; return; }
    st[0].pos = 0; st[0].state = 0;
    while (sp && !s_bad) {
        unsigned pos = st[sp - 1].pos, l, r;
        const unsigned char *e = d + pos;
        if (pos + 14 > size || pos + 14 + e[13] > size) { sp--; continue; }
        l = e[0] | (unsigned)e[1] << 8; r = e[2] | (unsigned)e[3] << 8;
        if (l == 0xFFFF) { sp--; continue; }
        if (st[sp - 1].state == 0) { st[sp - 1].state = 1; if (l && sp < 512) { st[sp].pos = l * 4; st[sp++].state = 0; } continue; }
        {
            unsigned sec = e[4] | (unsigned)e[5] << 8 | (unsigned)e[6] << 16 | (unsigned)e[7] << 24, sz = e[8] | (unsigned)e[9] << 8 | (unsigned)e[10] << 16 | (unsigned)e[11] << 24;
            char rel[700];
            int i;
            snprintf(rel, sizeof rel, "%s%.*s%s", prefix, (int)e[13], (const char *)e + 14, (e[12] & 0x10) ? "/" : "");
            if (e[12] & 0x10) walk(sec, sz, rel, depth + 1);
            else if ((i = find(rel)) >= 0 && !s_have[i] && (!s_only_xbe || !_stricmp(rel, "default.xbe"))) {
                Sha sha = SHA_START;
                char hex[65], ok[65];
                int k;
                if (sz != MANIFEST[i].size) s_bad = s_only_xbe ? 4 : 5;
                else s_bad = write_file(i, s_base + (unsigned long long)sec * SECTOR, s_only_xbe ? &sha : NULL);
                if (!s_bad && s_only_xbe) {
                    sha_hex(&sha, hex);
                    for (k = 0; k < 32; k++) sprintf(ok + k * 2, "%02x", XBE_SHA256[k]);
                    if (strcmp(hex, ok)) s_bad = 4;
                }
                if (!s_bad) s_have[i] = 1;
            }
        }
        sp--;
        if (r && sp < 512) { st[sp].pos = r * 4; st[sp++].state = 0; }
    }
    free(d);
}

/* An extracted copy: the folder with default.xbe in it, or the one above it. */
static int import_folder(const char *src)
{
    char root[1200], p[1500], b[1500];
    WIN32_FIND_DATAA fd;
    HANDLE h;
    int i, k, found = 0;
    snprintf(root, sizeof root, "%s", src);
    snprintf(p, sizeof p, "%s/default.xbe", root);
    found = GetFileAttributesA(p) != INVALID_FILE_ATTRIBUTES;
    snprintf(p, sizeof p, "%s\\*", src);
    if (!found && (h = FindFirstFileA(p, &fd)) != INVALID_HANDLE_VALUE) {
        do {
            if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) || fd.cFileName[0] == '.') continue;
            snprintf(root, sizeof root, "%s/%s", src, fd.cFileName);
            snprintf(p, sizeof p, "%s/default.xbe", root);
            found = GetFileAttributesA(p) != INVALID_FILE_ATTRIBUTES;
        } while (!found && FindNextFileA(h, &fd));
        FindClose(h);
    }
    if (!found) return 4;
    for (k = 0; k < 2; k++) for (i = 0; i < MANIFEST_COUNT; i++) {      /* the version first */
        Sha sha = SHA_START;
        char hex[65], ok[65];
        int r, n;
        if (!k == !!_stricmp(MANIFEST[i].path, "default.xbe")) continue;
        snprintf(p, sizeof p, "%s/%s", root, MANIFEST[i].path);
        if (!(s_img = SDL_IOFromFile(port_path(p, b, sizeof b), "rb"))) { fprintf(stderr, "[SETUP] missing %s\n", MANIFEST[i].path); return 5; }
        r = SDL_GetIOSize(s_img) == (Sint64)MANIFEST[i].size ? write_file(i, 0, k ? NULL : &sha) : k ? 5 : 4;
        SDL_CloseIO(s_img);
        if (r) return r;
        if (k) continue;
        sha_hex(&sha, hex);
        for (n = 0; n < 32; n++) sprintf(ok + n * 2, "%02x", XBE_SHA256[n]);
        if (strcmp(hex, ok)) return 4;
    }
    return 0;
}

static int import(const char *src)
{
    static const unsigned long long AT[] = { 0, 0x18300000ull, 0x0FD90000ull, 0x02080000ull };     /* where a disc image's game part begins */
    unsigned char v[28];
    int i, r = 3;
    s_done = 0; s_bad = 0;
    memset(s_have, 0, sizeof s_have);
    snprintf(s_stage, sizeof s_stage, "%s.stage", s_dest);
    port_rmtree(s_stage);
    { DWORD a = GetFileAttributesA(src);
      if (a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY)) {
        if (!CreateDirectoryA(s_stage, NULL)) return 6;
        r = import_folder(src);
        goto copied;
      } }
    if (!(s_img = SDL_IOFromFile(src, "rb"))) return 2;
    if (!CreateDirectoryA(s_stage, NULL)) { SDL_CloseIO(s_img); return 6; }
    for (i = 0; i < 4; i++) if (img_read(AT[i] + 32 * SECTOR, v, 28) && !memcmp(v, "MICROSOFT*XBOX*MEDIA", 20)) break;
    if (i < 4) {
        unsigned sec = v[20] | (unsigned)v[21] << 8 | (unsigned)v[22] << 16 | (unsigned)v[23] << 24, sz = v[24] | (unsigned)v[25] << 8 | (unsigned)v[26] << 16 | (unsigned)v[27] << 24;
        s_base = AT[i];
        s_only_xbe = 1; walk(sec, sz, "", 0);           /* the version first */
        if (!s_bad && !s_have[find("default.xbe")]) s_bad = 4;
        s_only_xbe = 0;
        s_have[find("default.xbe")] = 0;
        if (!s_bad) walk(sec, sz, "", 0);
        for (i = 0; !s_bad && i < MANIFEST_COUNT; i++) if (!s_have[i]) { fprintf(stderr, "[SETUP] missing %s\n", MANIFEST[i].path); s_bad = 5; }
        r = s_bad;
    }
    SDL_CloseIO(s_img);
copied:
    for (i = 0; !r && i < (int)(sizeof MANIFEST_EMPTY_DIRS / sizeof *MANIFEST_EMPTY_DIRS); i++) {     /* folders the game looks in */
        char p[1400], *q;
        snprintf(p, sizeof p, "%s/%s/", s_stage, MANIFEST_EMPTY_DIRS[i]);
        for (q = p + strlen(s_stage) + 1; (q = strchr(q, '/')) != NULL; q++) { *q = 0; CreateDirectoryA(p, NULL); *q = '/'; }
    }
    if (!r) {
        char old[1200];
        snprintf(old, sizeof old, "%s.old", s_dest);
        port_rmtree(old);
        if (GetFileAttributesA(s_dest) != INVALID_FILE_ATTRIBUTES) MoveFileExA(s_dest, old, 0);
        if (!MoveFileExA(s_stage, s_dest, 0)) { MoveFileExA(old, s_dest, 0); r = 6; } else port_rmtree(old);
    }
    if (r) port_rmtree(s_stage);
    return r;
}

static const char *const WHY[] = { "", "", "The disc image could not be opened.", "This is not an Xbox disc image.",
    "This is not the supported version of Marvel vs. Capcom 2 (Xbox, NTSC-U, CC-007).", "The disc image is damaged or incomplete.",
    "The game files could not be written. Is the drive full?" };
static void *copy_thread(void *u)
{
    int r = import(s_src);
    (void)u;
    fprintf(stderr, "[SETUP] game files: %s\n", r ? WHY[r] : "copied");
    snprintf(s_err, sizeof s_err, "%s", WHY[r]);
    s_state = r ? FAILED : READY;
    return NULL;
}

#ifndef __ANDROID__
/* --prepare [--game=<disc image or folder>] --out=<folder>: RecompLauncher's setup step, as mvc2_import.exe on Windows. It
 * runs again for every release: complete files stay, and --game= is left out when the player no longer has the copy. */
static int complete(void)
{
    char p[1400], hex[65], ok[65];
    static unsigned char buf[1 << 16];
    Sha sha = SHA_START;
    SDL_IOStream *f;
    size_t n;
    int i;
    for (i = 0; i < MANIFEST_COUNT; i++) {
        SDL_PathInfo a;
        snprintf(p, sizeof p, "%s/%s", s_dest, MANIFEST[i].path);
        if (!SDL_GetPathInfo(p, &a) || a.type != SDL_PATHTYPE_FILE || a.size != MANIFEST[i].size) return 0;
    }
    snprintf(p, sizeof p, "%s/default.xbe", s_dest);
    if (!(f = SDL_IOFromFile(p, "rb"))) return 0;
    while ((n = SDL_ReadIO(f, buf, sizeof buf)) > 0) sha_add(&sha, buf, n);
    SDL_CloseIO(f);
    sha_hex(&sha, hex);
    for (i = 0; i < 32; i++) sprintf(ok + i * 2, "%02x", XBE_SHA256[i]);
    return !strcmp(hex, ok);
}
static volatile int s_result = -1;
static void *prepare_thread(void *u) { (void)u; s_result = import(s_src); return NULL; }
int port_prepare(int argc, char **argv)
{
    const char *out = NULL, *src = NULL;
    char parent[1100], *s;
    pthread_t t;
    int i;
    setvbuf(stdout, NULL, _IOLBF, 0);
    for (i = 2; i < argc; i++) {
        if (!strncmp(argv[i], "--game=", 7)) src = argv[i] + 7;
        else if (!strncmp(argv[i], "--out=", 6)) out = argv[i] + 6;
    }
    if (!out || !*out) { puts("--out=<folder> is missing."); return 6; }
    snprintf(s_dest, sizeof s_dest, "%s", out);
    while (strlen(s_dest) > 1 && s_dest[strlen(s_dest) - 1] == '/') s_dest[strlen(s_dest) - 1] = 0;
    if (complete()) { puts("progress 1 Already set up"); return 0; }
    if (!src || !*src) { puts("The game files are not complete. Choose your disc image or folder again."); return 2; }
    snprintf(parent, sizeof parent, "%s", s_dest);
    if ((s = strrchr(parent, '/')) != NULL && s > parent) { *s = 0; SDL_CreateDirectory(parent); }
    puts("progress 0.02 Checking your copy of the game");
    snprintf(s_src, sizeof s_src, "%s", src);
    if (pthread_create(&t, NULL, prepare_thread, NULL)) return 6;
    while (s_result < 0) { SDL_Delay(250); printf("progress %.3f Copying the game files\n", 0.05 + 0.9 * (double)s_done / (double)MANIFEST_BYTES); }
    pthread_join(t, NULL);
    if (!s_result) { puts("progress 1 The game files are ready"); return 0; }
    if (s_result < 6) printf("wrong-input game %s\n", WHY[s_result]);
    puts(WHY[s_result]);
    return s_result;
}
#endif

static void start(const char *src)
{
    pthread_t t;
    snprintf(s_src, sizeof s_src, "%s", src);
    s_done = 0; s_state = BUSY;
    if (pthread_create(&t, NULL, copy_thread, NULL)) { s_state = FAILED; return; }
    pthread_detach(t);
}

/* The largest .iso or .xiso in a folder (a full image beats a stray small one). */
static unsigned long long find_in(const char *dir, char *out, size_t n)
{
    unsigned long long best = 0;
    WIN32_FIND_DATAA fd;
    char pat[1100];
    HANDLE h;
    snprintf(pat, sizeof pat, "%s\\*", dir);
    if ((h = FindFirstFileA(pat, &fd)) == INVALID_HANDLE_VALUE) return 0;
    do {
        unsigned long long z = (unsigned long long)fd.nFileSizeHigh << 32 | fd.nFileSizeLow;
        const char *e = strrchr(fd.cFileName, '.');
        if ((fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) || !e || (_stricmp(e, ".iso") && _stricmp(e, ".xiso")) || z <= best) continue;
        best = z; snprintf(out, n, "%s/%s", dir, fd.cFileName);
    } while (FindNextFileA(h, &fd));
    FindClose(h);
    return best;
}

/* ---- the page ------------------------------------------------------------------------------------ */

static void SDLCALL picked(void *u, const char *const *files, int filter)
{
    (void)u; (void)filter;
    if (!files) { fprintf(stderr, "[SETUP] no file picker: %s\n", SDL_GetError()); snprintf(s_err, sizeof s_err, "This system has no file picker. Put the disc image beside the game and start it again."); if (s_state != BUSY) s_state = FAILED; return; }
    if (!files[0]) return;
    pthread_mutex_lock(&s_mx); snprintf(s_pick, sizeof s_pick, "%s", files[0]); pthread_mutex_unlock(&s_mx);
}
static void choose(void)                    /* on the window's thread, as SDL wants it */
{
    static const SDL_DialogFileFilter k[] = { { "Xbox disc image", "iso;xiso" }, { "All files", "*" } };
#ifdef __ANDROID__
    SDL_ShowOpenFileDialog(picked, NULL, NULL, NULL, 0, NULL, false);
#else
    SDL_ShowOpenFileDialog(picked, NULL, NULL, k, 2, NULL, false);
#endif
}
/* The first start's files go to the other place; kept once they are there. */
static void swap_place(void)
{
    if (!s_card && !port_storage_card()[0]) return;
    s_card = !s_card;
    snprintf(s_dest, sizeof s_dest, "%s/game_files", s_card ? port_storage_card() : port_storage_home());
    if (port_storage_has_game(s_card ? port_storage_card() : port_storage_home())) s_state = READY;       /* they are there already */
}
static int third(void) { return s_page == LOST || (s_page == FIRST && port_storage_card()[0]); }
static void press(int b)
{
    if (s_page == MOVE) {
        if (s_state == BUSY && b == 1) port_storage_stop = 1;
        else if (s_state == FAILED && b == 0) s_state = GONE;
        return;
    }
    if (s_state != ASK && s_state != FAILED) return;
    if (b == 1) s_state = GONE;
    else if (s_page == LOST) {
        if (b == 0) { if (!port_storage_missing()) s_state = READY; else { snprintf(s_err, sizeof s_err, "The game files are still not there."); s_state = FAILED; } }
        else if (b == 2) { s_err[0] = 0; s_state = ASK; s_page = FIRST; s_card = 1; swap_place(); }
    }
    else if (b == 0) choose();
    else if (b == 2 && third()) swap_place();
}
static void left_right(void) { if (s_page == FIRST) press(2); }

static const char *const MOVE_WHY[] = { "", "The game files could not be read.", "The files could not be written.", "There is not enough free space.",
    "A copied file was not the same as its original. The card may be damaged.", "The SD card is not there.", "Stopped." };
static void *move_thread(void *u)
{
    int e = port_storage_move();
    (void)u;
    if (e) port_storage_no_move();
    snprintf(s_err, sizeof s_err, "%s Nothing was changed: the game goes on from where the files are.", MOVE_WHY[e]);
    s_state = !e ? READY : e == PORT_MOVE_STOPPED ? GONE : FAILED;
    return NULL;
}
static int permille(void)
{
    unsigned long long d = s_page == MOVE ? port_storage_done : s_done, t = s_page == MOVE ? port_storage_total : MANIFEST_BYTES;
    return t ? d >= t ? 1000 : (int)(d * 1000 / t) : 0;
}

static void paint(HWND h)
{
    PAINTSTRUCT ps;
    HDC dc = BeginPaint(h, &ps);
    RECT r, t;
    char line[1300];
    const char *name;
    int w, m, y;
    GetClientRect(h, &r);
    w = r.right; m = ui_px(&s_f, 40);
    ui_background(dc, &r);
    SetRect(&t, 0, 0, w, ui_px(&s_f, 90));
    ui_header(dc, &s_f, &t, "MARVEL VS. CAPCOM 2   RECOMP    ", s_page == MOVE ? "MOVING THE FILES" : s_page == LOST ? "SD CARD" : "WELCOME", NULL, 0, 0, -1, NULL);
    y = r.bottom * 30 / 100;
    SetRect(&t, m, y, w - m, y + ui_px(&s_f, 90));
    ui_text(dc, s_f.body, UI_TEXT, &t, s_page == MOVE ? s_state == FAILED ? "The files were not moved." : port_storage_to_card() ? "Moving the game files to the SD card. Leave the card in; every file is checked."
                : "Moving the game files to built-in storage. Leave the card in; every file is checked."
            : s_page == LOST ? "The game files are on an SD card that is not in this device. Put the card back, then choose Try again. Your saves are safe in built-in storage."
            : s_state == BUSY ? "Copying the game files from your disc. This happens only once."
            : "The game needs the files from your own copy of the Xbox disc (NTSC-U, CC-007). Choose your disc image (.iso or .xiso). This happens only once.", DT_LEFT | DT_WORDBREAK);
    y += ui_px(&s_f, 100);
    if (s_state == BUSY) {
        SetRect(&t, m, y, w - m, y + ui_px(&s_f, 34));
        snprintf(line, sizeof line, "%d%%", permille() / 10);
        ui_progress(dc, &s_f, &t, permille(), line);
        if (s_page == MOVE) {
            int bw = ui_px(&s_f, 300);
            y += ui_px(&s_f, 70);
            SetRect(&s_btn[1], (w - bw) / 2, y, (w + bw) / 2, y + ui_px(&s_f, 48));
            ui_button(dc, &s_f, &s_btn[1], "CANCEL", 1, 0, s_hot == 1);
            EndPaint(h, &ps);
            return;
        }
        name = strrchr(s_src, '/');
        SetRect(&t, m, y + ui_px(&s_f, 44), w - m, y + ui_px(&s_f, 74));
        if (strncmp(s_src, "content:", 8)) ui_text(dc, s_f.fine, UI_DIM, &t, name ? name + 1 : s_src, DT_LEFT | DT_SINGLELINE | DT_END_ELLIPSIS);
    } else {
        int bw = ui_px(&s_f, 300), g = ui_px(&s_f, 20), k = (w - 2 * bw - g) / 2;
        if (k < m) { k = m; bw = (w - 2 * m - g) / 2; }
        SetRect(&t, m, y, w - m, y + ui_px(&s_f, 60));
        if (s_state == FAILED) ui_text(dc, s_f.body, UI_YELLOW, &t, s_err, DT_LEFT | DT_WORDBREAK);
        y += ui_px(&s_f, 70);
        SetRect(&s_btn[0], k, y, k + bw, y + ui_px(&s_f, 48));
        SetRect(&s_btn[1], k + bw + g, y, k + 2 * bw + g, y + ui_px(&s_f, 48));
        if (s_page == MOVE) SetRect(&s_btn[0], (w - bw) / 2, y, (w + bw) / 2, y + ui_px(&s_f, 48));
        ui_button(dc, &s_f, &s_btn[0], s_page == MOVE ? "CONTINUE" : s_page == LOST ? "TRY AGAIN" : "CHOOSE DISC IMAGE", 0, 1, s_hot == 0);
        if (s_page == MOVE) SetRectEmpty(&s_btn[1]);
        else ui_button(dc, &s_f, &s_btn[1], "QUIT", 1, 0, s_hot == 1);
        if (third()) {
            y += ui_px(&s_f, 64);
            SetRect(&s_btn[2], k, y, k + 2 * bw + g, y + ui_px(&s_f, 48));
            snprintf(line, sizeof line, "< FILES GO TO: %s, %llu GB FREE >", s_card ? "SD CARD" : "BUILT-IN STORAGE", port_storage_free(s_card ? port_storage_card() : port_storage_home()) >> 30);
            ui_button(dc, &s_f, &s_btn[2], s_page == LOST ? "SET UP AGAIN WITH THE DISC IMAGE" : line, 0, 0, s_hot == 2);
        } else SetRectEmpty(&s_btn[2]);
    }
    EndPaint(h, &ps);
}

static LRESULT CALLBACK page_proc(HWND h, UINT m, WPARAM w, LPARAM l)
{
    POINT p = { GET_X_LPARAM(l), GET_Y_LPARAM(l) };
    int i, hot = -1;
    switch (m) {
    case WM_PAINT: paint(h); return 0;
    case WM_ERASEBKGND: return 1;
    case WM_TIMER: {
        static int pad = 1, drawn = -1;
        int now;
        static RECT was;
        struct { DWORD n; WORD b; BYTE rest[10]; } x;
        extern DWORD xbox_InputHostState(DWORD port, void *state);
        RECT r;
        GetClientRect(xbox_fb_window(), &r);
        if (memcmp(&r, &was, sizeof r)) {
            float k = (float)r.right / 900.0f, k2 = (float)r.bottom / 640.0f;
            was = r; drawn = -1;
            ui_fonts_free(&s_f); ui_fonts_make(&s_f, k < k2 ? k : k2);
            MoveWindow(h, 0, 0, r.right, r.bottom, TRUE);
        }
        memset(&x, 0, sizeof x);
        if (!xbox_InputHostState(0, &x)) { int on = x.b & 0x700C; if (on && !pad) { if (on & 0x3000) press(on & 0x1000 ? 0 : 1); else if (on & 0x4000) press(2); else left_right(); } pad = on; }
        /* drawn again only when something on it changed: the whole page in software is a core's work at 20 a second */
        now = (s_page * 2 + s_card) * 100000 + s_state * 10000 + (s_state == BUSY ? permille() : (int)strlen(s_err));
        if (now != drawn) { drawn = now; InvalidateRect(h, NULL, FALSE); }
        return 0; }
    case WM_MOUSEMOVE:
    case WM_LBUTTONDOWN:
        for (i = 0; i < 3; i++) if (PtInRect(&s_btn[i], p)) hot = i;
        if (hot != s_hot) { s_hot = hot; InvalidateRect(h, NULL, FALSE); }
        if (m == WM_LBUTTONDOWN && hot >= 0) press(hot);
        return 0;
    case WM_KEYDOWN:
        if (w == VK_RETURN) press(0); else if (w == VK_ESCAPE) press(1); else if (w == VK_LEFT || w == VK_RIGHT) left_right(); else if (w == VK_DOWN) press(2);
        return 0;
    }
    return DefWindowProcA(h, m, w, l);
}

static int beside(char *dir, size_t n)       /* the AppImage's own folder */
{
    char *e;
    snprintf(dir, n, "%s", getenv("APPIMAGE"));
    if (!(e = strrchr(dir, '/')) || e == dir) return 0;
    *e = 0;
    return 1;
}

static void page_open(void)
{
    WNDCLASSA wc;
    ui_fonts_make(&s_f, 1.0f);
    memset(&wc, 0, sizeof wc);
    wc.lpfnWndProc = page_proc; wc.hInstance = GetModuleHandleA(NULL); wc.lpszClassName = "Mvc2FirstRun";
    RegisterClassA(&wc);
    s_w = CreateWindowExA(0, wc.lpszClassName, "", WS_CHILD | WS_VISIBLE, 0, 0, 10, 10, xbox_fb_window(), NULL, wc.hInstance, NULL);
    port_first_run_open = 1;
    SetTimer(s_w, 1, 50, NULL);
    SetFocus(s_w);
}
static void page_close(void)
{
    KillTimer(s_w, 1);
    DestroyWindow(s_w);
    port_first_run_open = 0;
}

/* The move the menu asked for (storage.c). game: the folder's name, changed with it. 0: end. */
int port_storage_page(char *game, size_t n)
{
    pthread_t t;
    if (!port_storage_moving()) return 1;
    s_page = MOVE; s_state = BUSY; s_err[0] = 0;
    page_open();
    if (pthread_create(&t, NULL, move_thread, NULL)) { port_storage_no_move(); s_state = GONE; } else pthread_detach(t);
    while (s_state != READY && s_state != GONE) Sleep(30);
    page_close();
    snprintf(game, n, "%s/game_files", port_storage_big()[0] ? port_storage_big() : port_storage_home());
    return 1;
}

/* On the game's thread. 1: the files are there (dest: where); 0: the player gave up. */
int port_first_run(char *dest, size_t n)
{
    char base[1100], dir[1200], src[1200], *s;
    int ok;
    port_path(dest, s_dest, sizeof s_dest);
    snprintf(base, sizeof base, "%s", s_dest);
    if ((s = strrchr(base, '/')) != NULL) *s = 0;
    s_page = port_storage_missing() ? LOST : FIRST;
    page_open();
    if (s_page == LOST) goto wait;
    snprintf(dir, sizeof dir, "%s/Game Files", base);
    if (find_in(dir, src, sizeof src) || find_in(base, src, sizeof src) || (getenv("APPIMAGE") && beside(dir, sizeof dir) && find_in(dir, src, sizeof src))) start(src);
wait:
    while (s_state != READY && s_state != GONE) {
        char p[1100];
        Sleep(30);
        pthread_mutex_lock(&s_mx); snprintf(p, sizeof p, "%s", s_pick); s_pick[0] = 0; pthread_mutex_unlock(&s_mx);
        if (p[0] && s_state != BUSY) start(p);
    }
    ok = s_state == READY;
    page_close();
    if (ok && s_page == FIRST && (s_card || port_storage_big()[0])) port_storage_use(s_card ? port_storage_card() : "");
    if (ok && s_page == FIRST) snprintf(dest, n, "%s", s_dest);
    return ok;
}
