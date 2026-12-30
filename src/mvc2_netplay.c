/* mvc2_netplay.c - frame-locked input, input record/replay, a rollback sync test and rollback netplay.
 *
 * How the game is driven (docs/ROLLBACK_NETPLAY.md has the evidence):
 *   main sub_001F5D60 loops { sub_001F5AF0 frame timer; sub_0004A9E0 one frame; sub_001F66A0 DirectSound work }.
 *   Inside a frame the pad poll sub_001EC1F0 first calls sub_001F6570, which fills 5 raw pad entries of 0x34 bytes at
 *   0x590380 from XInput; +8 of an entry is the whole digital state (buttons, triggers, stick directions as bits).
 *
 * Hooks (scripts/patch_gen.ps1):
 *   sub_001F5D60  the call of sub_0004A9E0 goes through mvc2_net_run_frame(), which may run several frames
 *   sub_001EC1F0  mvc2_net_pad_hook() after sub_001F6570: reads the local pad, then writes the frame's inputs
 *   sub_00285ED0  (D3D BlockUntilVerticalBlank) returns at once while frames are being re-simulated
 *   sub_002893C0  (D3D KickOff) does not wait for the write-combine flush while frames are being re-simulated
 *   sub_001F03E0  (sound command push) mvc2_net_snd_push(): a re-run frame does not queue its sounds again
 * Runtime patches: 0036 (xbox_nv2a_skip_draws: the GPU skips drawing), 0037 (file operations counted: loading),
 * 0038 (xbox_fb_title_note: the netplay state after the window title).
 *
 * Players: --host [port], --join <address>[:port], --delay <frames>, --menu-rollback on the command line (net_args);
 * config.exe's Netplay page and the game's F1 menu start the game with them. The input delay's default is settings.ini
 * [netplay] delay: auto (the default: auto_delay_tick) or frames; the F1 menu changes it during a session
 * too (mvc2_net_set_delay, mvc2_net_set_delay_auto).
 * Modes, from the environment (MVC2_NET_*), all off by default:
 *   MVC2_NET_RECORD=<file>    inputs of pads 1 and 2 by frame, plus a state hash per frame
 *   MVC2_NET_PLAY=<file>      play those inputs back and compare the hashes: the determinism test
 *   MVC2_NET_PLAY_OUT=<file>  with MVC2_NET_PLAY: the rows again with this system's hashes, then the game ends (compare
 *                             Windows, Linux and Android: scripts/port_compare.py)
 *   MVC2_NET_SYNCTEST=<n>     every frame: go back n frames, run them again, compare (local, no network)
 *   MVC2_NET=host:<port> | join:<address>:<port>     two-player rollback netplay over UDP
 *   MVC2_NET_DELAY=<frames>   input delay in a match (default 2), MVC2_NET_MAXRB=<frames> rollback window (default 7)
 *   MVC2_NET_MENURB=1         roll back in menus too (default: matches only, the rest in lockstep)
 *   MVC2_NET_WALK=<n>        the walk to a room match's character select runs n times as fast (default 8; 1: real time)
 *   MVC2_NET_TURBO=1          never wait for vblank (tests run as fast as the machine can)
 *   MVC2_NET_RANGES / MVC2_NET_EXCLUDE   lo-hi,lo-hi (guest VA, hex): override what a state contains
 *   MVC2_NET_DRAWRESIM=1      draw re-simulated frames too (diagnosis)
 *   MVC2_NET_DUMP=<dir>, MVC2_NET_DUMP_EVERY=<n>   write the state every n frames (compare two runs or two PCs)
 *   MVC2_NET_DESYNC_RING=<n> (with MVC2_NET_DUMP): the last n confirmed frames' states, written at the first mismatch
 *   Tests on one PC: MVC2_NET_SIMLAG=<ms>[:<jitter>], MVC2_NET_SIMLOSS=<percent> (a bad connection),
 *   MVC2_NET_FEED=<recording> (this PC's player from a recording, by frame; with MVC2_NET_SYNCTEST both players),
 *   MVC2_NET_FUZZ=<seed> (random input in matches), MVC2_BOT_NET=1 with MVC2_BOT=1 (the bot plays this PC's
 *   player in matches; after MVC2_NET_FEED's end when both are set).
 *   MVC2_PROBE=<file> with MVC2_NET_PLAY: input experiments from one moment of the replay (probe_run, for the bot).
 *   MVC2_NET_WATCH=1          watch a lobby match: both players' inputs arrive from the lobby server (mvc2_room.c,
 *                             mvc2_net_watch_feed) and are played from the session's first frame, a little behind.
 *
 * The rollback state is the game's own memory only (the .data section by default), copied at the top of the frame
 * loop where the main thread holds no game locks. Threads, GPU and sound keep running and are never rewound. */
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <shellapi.h>
#include <stdint.h>
#include <stdio.h>
#include <ctype.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>
#include "mvc2_netquality.h"

#pragma comment(lib, "ws2_32.lib")
#pragma comment(lib, "shell32.lib")

extern ptrdiff_t g_xbox_mem_offset;
#ifndef RECOMP_REGS_SLOT   /* Android: port/include/recomp_regs.h */
extern __declspec(thread) uint32_t g_esp, g_eax;
#endif
extern void sub_0004A9E0(void);
extern void sub_00285ED0(void);

#define GP(a)  ((uint8_t *)g_xbox_mem_offset + (uint32_t)(a))
#define G32(a) (*(volatile uint32_t *)GP(a))

#define RAW_PADS    0x590380u
#define RAW_STRIDE  0x34u
#define RAW_COUNT   5
#define FRAME_RET   0x001F5D7Au     /* return address of the call in sub_001F5D60 */
#define GAME_FRAMES 0x6555A4u       /* the game's own frame counter */

#define RING        128             /* input ring, frames */
#define MAX_RB      15

enum { M_OFF, M_RECORD, M_PLAY, M_SYNCTEST, M_NET, M_WATCH };

typedef struct { uint32_t lo, hi; } Range;

static int      s_mode;
static int      s_delay = 2, s_maxrb = 7, s_turbo, s_synctest_n;
static int      s_delay_auto = 1;           /* the input delay follows the ping (auto_delay_tick); a set delay turns it off */
static uint32_t s_frame;                     /* next frame to run */
static uint32_t s_run_frame;                 /* the frame being run (the pad entries carry it) */
static __declspec(thread) int s_fast;        /* main thread is re-simulating: no vblank waits */
static int      s_capture;                   /* the next pad poll is a real frame's: read the local pad */
static uint32_t s_cur_in[2];                 /* inputs written into the raw entries this frame */
static uint8_t  s_tmpl[8] = { 0x01, 0x63, 0x01, 0x00 };  /* raw entry header: connected, type (the emulated pad's) */
static int      s_have_tmpl = 1;
static FILE    *s_log;

/* ---- state: ranges of guest memory, a ring of copies ---------------------------------------- */
static Range    s_ranges[64];
static int      s_nranges;
static size_t   s_state_size;
static uint8_t *s_states[MAX_RB + 3];
static uint32_t s_state_frame[MAX_RB + 3];
static uint64_t s_state_hash[MAX_RB + 3];
#define NSLOTS (s_maxrb + 3)

static void logf_(const char *fmt, ...)
{
    va_list ap;
    char line[512];
    va_start(ap, fmt);
    vsnprintf(line, sizeof line, fmt, ap);
    va_end(ap);
    fprintf(stderr, "[NET] %s\n", line);
    if (s_log) { fprintf(s_log, "%s\n", line); fflush(s_log); }
}

static int parse_ranges(const char *spec, Range *out, int max)
{
    int n = 0;
    while (spec && *spec && n < max) {
        char *end;
        uint32_t lo = strtoul(spec, &end, 16), hi;
        if (*end != '-') break;
        hi = strtoul(end + 1, &end, 16);
        if (hi > lo) { out[n].lo = lo & ~3u; out[n].hi = (hi + 3) & ~3u; n++; }
        spec = (*end == ',') ? end + 1 : end;
        if (*end != ',') break;
    }
    return n;
}

/* Cut the exclusions out of the range list. */
static void apply_exclusions(const Range *ex, int nex)
{
    int i, j;
    for (j = 0; j < nex; j++) {
        Range out[64];
        int n = 0;
        for (i = 0; i < s_nranges && n < 62; i++) {
            Range r = s_ranges[i];
            if (ex[j].hi <= r.lo || ex[j].lo >= r.hi) { out[n++] = r; continue; }
            if (ex[j].lo > r.lo) { out[n].lo = r.lo; out[n].hi = ex[j].lo; n++; }
            if (ex[j].hi < r.hi) { out[n].lo = ex[j].hi; out[n].hi = r.hi; n++; }
        }
        memcpy(s_ranges, out, sizeof out[0] * n);
        s_nranges = n;
    }
}

static void state_init(void)
{
    /* Default: the game's .data section (initialized data and BSS) without
     *  - the system libraries' data (XAPI, C runtime, D3D, DirectSound, USB): the ranges below are referenced only by
     *    library code (addresses >= 0x200000) in the generated C. Their threads keep running through a rollback and
     *    must not see their state rewound; their values also depend on time (vblank counts, sound positions).
     *  - the game's input wrapper (0x5902C0-0x591A00): frame timer, raw pad entries and XInput states, rewritten from
     *    the frame's inputs at every poll,
     *  - renderer bookkeeping: a texture-page counter and a timer (0x345FC0) and the draw layer's buffers and flags (0x38EDD8-
     *    0x3D0000, used by sub_001EF040.. sub_001F0xxx), which follow the texture cache and the GPU, not the match.
     * docs/ROLLBACK_NETPLAY.md: how the list was made and checked. */
    static const Range def[] = { { 0x002DFB20u, 0x0068A6BCu } };
    static const Range defex[] = {
        { 0x002DFB20u, 0x002E06A8u },
        { 0x002FE000u, 0x002FE09Cu },
        { 0x00300580u, 0x003005BCu },
        { 0x00300B80u, 0x00300B94u },
        { 0x0032BEB0u, 0x003334F8u },
        { 0x00333B88u, 0x00334F20u },
        { 0x0036EE80u, 0x00373918u },
        { 0x003FF000u, 0x00400000u },
        { 0x0040007Fu, 0x00421000u },
        { 0x004B0000u, 0x004FA000u },
        { 0x00593B90u, 0x00593B94u },
        { 0x00593B98u, 0x00593BA4u },
        { 0x00593BB4u, 0x00593BC8u },
        { 0x00593BD0u, 0x00593C0Cu },
        { 0x00593C10u, 0x005991B4u },
        { 0x005B6900u, 0x005C99E0u },
        { 0x00600100u, 0x00600920u },
        { 0x006013D4u, 0x00602220u },
        { 0x0064732Eu, 0x006537C0u },
        { 0x00676720u, 0x00681000u },
        { 0x006813C8u, 0x00688840u },
        { 0x005902C0u, 0x00591A00u },
        { 0x00345FC0u, 0x00346000u },
        { 0x0038EDD8u, 0x003D0000u },
        /* the texture cache: 0xD4-byte entries from 0x34BE7C to 0x3739A8 (sub_001EB400) that point at GPU memory,
         * and the staging buffer textures are decoded into (0x421000-0x4B0000, sub_001EE760/sub_001F5400) */
        { 0x0034BE00u, 0x00373A00u },
        { 0x00421000u, 0x004B0000u },
        /* the progress of the load in flight (bytes done / left), which the game's loader layer (sub_0001A010, "GD Load")
         * updates from the loader thread's transfer: it runs in real time, the frames around it do not */
        { 0x003355E0u, 0x003355F8u },
        /* the sound driver (sub_001FE4C0..sub_002055D0): its update runs from the frame and from the vblank thread
         * (sub_00200B10), and its voices play in real time */
        { 0x0032BCA8u, 0x0032C2A8u },
        { 0x00591A00u, 0x00591A60u },
        { 0x00593A18u, 0x00594200u },
        { 0x00682580u, 0x0068A6BCu },
    };
    Range ex[64];
    int nex, i;
    const char *r = getenv("MVC2_NET_RANGES"), *e = getenv("MVC2_NET_EXCLUDE");
    if (r) s_nranges = parse_ranges(r, s_ranges, 64);
    else { memcpy(s_ranges, def, sizeof def); s_nranges = (int)(sizeof def / sizeof def[0]); }
    memcpy(ex, defex, sizeof defex);
    nex = (int)(sizeof defex / sizeof defex[0]);
    if (e) nex += parse_ranges(e, ex + nex, 64 - nex);
    apply_exclusions(ex, nex);
    /* Whole 8-byte words only, so a hash over the ranges one by one equals a hash over the packed copy. */
    {
        int n = 0;
        for (i = 0; i < s_nranges; i++) {
            Range r = { (s_ranges[i].lo + 7u) & ~7u, s_ranges[i].hi & ~7u };
            if (r.hi > r.lo) s_ranges[n++] = r;
        }
        s_nranges = n;
    }
    s_state_size = 0;
    for (i = 0; i < s_nranges; i++) s_state_size += s_ranges[i].hi - s_ranges[i].lo;
    for (i = 0; i < NSLOTS; i++) {
        s_states[i] = (uint8_t *)VirtualAlloc(NULL, s_state_size, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
        s_state_frame[i] = 0xFFFFFFFFu;
    }
    for (i = 0; i < s_nranges; i++) logf_("state range %08X-%08X", s_ranges[i].lo, s_ranges[i].hi);
    logf_("state size %zu bytes, %d slots", s_state_size, NSLOTS);
}

static uint64_t hash_mem(const uint8_t *p, size_t n, uint64_t h)
{
    const uint64_t *w = (const uint64_t *)p;
    size_t i, k = n / 8;
    for (i = 0; i < k; i++) h = (h ^ w[i]) * 0x100000001B3ull;
    for (i = k * 8; i < n; i++) h = (h ^ p[i]) * 0x100000001B3ull;
    return h;
}

/* For comparing two runs or two PCs: dwords that look like heap or contiguous-memory addresses are skipped, since
 * other threads' allocations (sound, loading) land at different addresses from run to run. */
static int ptr_like(uint32_t v) { return (v >= 0x00F80000u && v < 0x04000000u) || (v >= 0x80000000u && v < 0x84000000u); }
static uint64_t hash_np(const uint8_t *p, size_t n, uint64_t h)
{
    const uint32_t *w = (const uint32_t *)p;
    size_t i, k = n / 4;
    for (i = 0; i < k; i++) h = (h ^ (ptr_like(w[i]) ? 0u : w[i])) * 0x100000001B3ull;
    return h;
}
static uint32_t rng_get(void);
static int loads_between(uint32_t a, uint32_t b);
static void dump_state(uint32_t f);
static void desync_ring_write(void);
static uint32_t s_lw_waits, s_lw_timeouts, s_lw_ms;   /* mvc2_net_read_poll */

/* Part of the rollback state but left out of the hash two PCs compare: the game's loader layer (sub_00018EB0 ..
 * sub_0001A010, "GD Load" / "Sound"), whose request queue and channel states follow the loader thread while a load is
 * in flight and so differ for a few frames between two PCs, then agree again once the load is done. */
static const Range s_nohash[] = { { 0x003355F8u, 0x00335FD8u } };
#define NNOHASH ((int)(sizeof s_nohash / sizeof s_nohash[0]))

/* hash_np of the bytes at p, which hold guest addresses [lo, hi), without the s_nohash words */
static uint64_t hash_span(const uint8_t *p, uint32_t lo, uint32_t hi, uint64_t h)
{
    int j;
    for (j = 0; j < NNOHASH; j++) {
        uint32_t a = s_nohash[j].lo, b = s_nohash[j].hi;
        if (b <= lo || a >= hi) continue;
        if (a < lo) a = lo;
        if (b > hi) b = hi;
        h = hash_span(p, lo, a, h);
        return hash_span(p + (b - lo), b, hi, h);
    }
    return hash_np(p, hi - lo, h);
}

static uint64_t hash_live_np(void)
{
    uint64_t h = 0xCBF29CE484222325ull;
    int i;
    for (i = 0; i < s_nranges; i++) h = hash_span(GP(s_ranges[i].lo), s_ranges[i].lo, s_ranges[i].hi, h);
    return h ^ rng_get();
}

static uint64_t hash_packed_np(const uint8_t *p)
{
    uint64_t h = 0xCBF29CE484222325ull;
    int i;
    for (i = 0; i < s_nranges; i++) {
        h = hash_span(p, s_ranges[i].lo, s_ranges[i].hi, h);
        p += s_ranges[i].hi - s_ranges[i].lo;
    }
    return h;
}

static int state_equal_live(const uint8_t *saved)
{
    int i;
    for (i = 0; i < s_nranges; i++) {
        size_t n = s_ranges[i].hi - s_ranges[i].lo;
        if (memcmp(saved, GP(s_ranges[i].lo), n)) return 0;
        saved += n;
    }
    return 1;
}

static uint64_t hash_live(void)
{
    uint64_t h = 0xCBF29CE484222325ull;
    int i;
    for (i = 0; i < s_nranges; i++) h = hash_mem(GP(s_ranges[i].lo), s_ranges[i].hi - s_ranges[i].lo, h);
    return h;
}

/* The C runtime's rand() (sub_00278E96) keeps its seed in the calling thread's runtime block (+0x14), on the heap:
 * fs:[0x28] says whether the thread has TLS, then [fs:[4] + [0x597328]*4] + 8 holds the block's address
 * (sub_0027CB31). Game and effects code call it from the main thread, so the main thread's seed is part of the
 * state. */
#ifndef RECOMP_REGS_SLOT   /* Android: port/include/recomp_regs.h */
extern __declspec(thread) uint32_t g_fs_base;
#endif
static uint32_t s_rng[MAX_RB + 3];
static uint32_t *rng_seed(void)
{
    uint32_t slot, ptd;
    if (!g_fs_base) return NULL;
    if (G32(g_fs_base + 0x28)) slot = G32(G32(g_fs_base + 4) + G32(0x00597328u) * 4) + 8;
    else slot = 0x0068C9ACu;
    ptd = G32(slot);
    return ptd ? (uint32_t *)GP(ptd + 0x14) : NULL;
}
static uint32_t rng_get(void) { uint32_t *p = rng_seed(); return p ? *p : 0; }

/* State "before frame f". */
static void state_save(uint32_t f)
{
    int slot = (int)(f % (uint32_t)NSLOTS), i;
    uint8_t *d = s_states[slot];
    for (i = 0; i < s_nranges; i++) {
        size_t n = s_ranges[i].hi - s_ranges[i].lo;
        memcpy(d, GP(s_ranges[i].lo), n);
        d += n;
    }
    s_state_frame[slot] = f;
    s_state_hash[slot] = 0;
    s_rng[slot] = rng_get();
}

static uint64_t state_hash(uint32_t f)
{
    int slot = (int)(f % (uint32_t)NSLOTS);
    if (s_state_frame[slot] != f) return 0;
    if (!s_state_hash[slot])
        s_state_hash[slot] = (hash_packed_np(s_states[slot]) ^ s_rng[slot]) | 1;
    return s_state_hash[slot];
}

static int state_load(uint32_t f)
{
    int slot = (int)(f % (uint32_t)NSLOTS), i;
    const uint8_t *s = s_states[slot];
    if (s_state_frame[slot] != f) return 0;
    for (i = 0; i < s_nranges; i++) {
        size_t n = s_ranges[i].hi - s_ranges[i].lo;
        memcpy(GP(s_ranges[i].lo), s, n);
        s += n;
    }
    { uint32_t *r = rng_seed(); if (r) *r = s_rng[slot]; }
    return 1;
}

/* Log the 4 KB pages where a saved state and the live memory differ (sync test diagnosis). */
static void state_diff_live(uint32_t f, const uint8_t *saved)
{
    int i, shown = 0;
    const uint8_t *s = saved;
    for (i = 0; i < s_nranges; i++) {
        uint32_t a;
        for (a = s_ranges[i].lo; a < s_ranges[i].hi; ) {
            uint32_t end = (a | 0xFFFu) + 1;
            uint32_t k, n;
            if (end > s_ranges[i].hi) end = s_ranges[i].hi;
            n = end - a;
            if (memcmp(s, GP(a), n)) {
                /* every differing dword of the page (up to 8): address, value before, value after the replay */
                char line[512];
                int len = snprintf(line, sizeof line, "  frame %u page %08X:", f, a & ~0xFFFu), m = 0;
                for (k = 0; k + 4 <= n; k += 4) {
                    uint32_t x, y;
                    memcpy(&x, s + k, 4); memcpy(&y, GP(a + k), 4);
                    if (x != y && m++ < 8 && len < (int)sizeof line - 40)
                        len += snprintf(line + len, sizeof line - len, " %08X:%08X>%08X", a + k, x, y);
                }
                if (m > 8) snprintf(line + len, sizeof line - len, " (+%d)", m - 8);
                if (shown++ < 40) logf_("%s", line);
            }
            s += n;
            a = end;
        }
    }
    if (shown > 40) logf_("  ... %d differing pages in all", shown);
}

/* ---- inputs --------------------------------------------------------------------------------- */
static uint32_t s_in[2][RING];               /* by player */
static uint8_t  s_known[2][RING];            /* 1 = real input for that frame */
static uint32_t s_used[RING];                /* the remote input a frame actually ran with */
static uint32_t s_in_frame[2][RING];         /* which frame a ring slot holds */

static void in_set(int p, uint32_t f, uint32_t v)
{
    s_in[p][f % RING] = v;
    s_in_frame[p][f % RING] = f;
    s_known[p][f % RING] = 1;
}

static int in_has(int p, uint32_t f) { return s_in_frame[p][f % RING] == f && s_known[p][f % RING]; }

/* ---- the pad hook: called by the game's pad poll after the raw entries are filled ----------- */
static int s_probe_nexp;                     /* the probe's experiment count (below): no bot while probing */
static int s_bot_net;                        /* MVC2_BOT_NET=1: the bot plays this PC's player (tests) */
static int mvc2_net_local_side(void);         /* below: 0 host, 1 joiner */
/* Why the game takes nothing from the pads just now (0: it does): the room's chat has them, or another window is in
 * front (main.c, port/src/window.c). In the log and in what the room's server is told: a player only sees dead buttons. */
volatile int mvc2_pad_behind;
static volatile int s_pad_off;
int mvc2_net_pad_off(void) { return s_pad_off; }
static void pad_note(void)
{
    extern int mvc2_panel_typing(void);
    int off = mvc2_panel_typing() ? 1 : mvc2_pad_behind ? 2 : 0;
    if (off == s_pad_off) return;
    s_pad_off = off;
    logf_(off == 1 ? "the chat has the pads" : off == 2 ? "another window is in front: the pads do nothing in the game" : "the game has the pads again");
}
static int s_row_ok;                         /* a replay still has recorded inputs (below) */
void mvc2_net_pad_hook(void)
{
    int i;
    extern void mvc2_bot_pad_hook(int may_play);    /* the bot (mvc2_bot.c): offline, or a replay past its end */
    extern void mvc2_bot_team_hook(void);           /* MVC2_BOT_TEAM: the teams, set while a match loads */
    mvc2_bot_team_hook();
    { extern void mvc2_buttons_frame(void); mvc2_buttons_frame(); }   /* a room's match: each seat's Button Config */
    {   /* typing into the room's chat (mvc2_panel.c), on the keyboard or the pad's letter dial: the pads do nothing
         * in the game meanwhile */
        extern int mvc2_panel_typing(void);
        extern int mvc2_panel_pad(uint32_t b, int playing);
        uint32_t real = 0;
        for (i = 0; i < 4 && i < RAW_COUNT; i++)
            if (GP(RAW_PADS + RAW_STRIDE * (uint32_t)i)[0] == 1) real |= G32(RAW_PADS + RAW_STRIDE * (uint32_t)i + 8);
        mvc2_panel_pad(real, s_mode == M_NET);
        if (mvc2_panel_typing())
            for (i = 0; i < RAW_COUNT; i++) G32(RAW_PADS + RAW_STRIDE * (uint32_t)i + 8) = 0;
    }
    if (s_mode == M_NET) pad_note();
    if (s_mode == M_OFF) { mvc2_bot_pad_hook(1); return; }
    if (!s_have_tmpl && GP(RAW_PADS)[0] == 1) {
        memcpy(s_tmpl, GP(RAW_PADS), 4);
        s_have_tmpl = 1;
        logf_("pad header %02X %02X %02X %02X", s_tmpl[0], s_tmpl[1], s_tmpl[2], s_tmpl[3]);
    }
    if (s_capture) {
        extern void mvc2_net_local_input(uint32_t p0, uint32_t p1);
        uint32_t p0 = GP(RAW_PADS)[0] == 1 ? G32(RAW_PADS + 8) : 0;
        uint32_t p1 = GP(RAW_PADS + RAW_STRIDE)[0] == 1 ? G32(RAW_PADS + RAW_STRIDE + 8) : 0;
        s_capture = 0;
        if (s_bot_net && s_mode == M_NET) {            /* tests: the bot is this PC's player in a match */
            extern int mvc2_bot_net_input(int side, uint32_t *in);
            uint32_t b;
            if (mvc2_bot_net_input(mvc2_net_local_side(), &b)) p0 = b;
        }
        mvc2_net_local_input(p0, p1);
    }
    for (i = 0; i < RAW_COUNT; i++) {
        uint8_t *e = GP(RAW_PADS + RAW_STRIDE * (uint32_t)i);
        memset(e, 0, RAW_STRIDE);
        if (i < 2 && s_have_tmpl) {
            memcpy(e, s_tmpl, 4);
            *(uint32_t *)(e + 4) = s_run_frame;
            *(uint32_t *)(e + 8) = s_cur_in[i];
        }
    }
    {   /* the bot in a replay: once its inputs run out, or (MVC2_BOT_REPLAY=1, tests) beside them */
        static int beside = -1;
        if (beside < 0) beside = getenv("MVC2_BOT_REPLAY") && atoi(getenv("MVC2_BOT_REPLAY"));
        mvc2_bot_pad_hook(s_mode == M_PLAY && (!s_row_ok || beside) && !s_probe_nexp);
    }
}

/* ---- running frames --------------------------------------------------------------------------- */
static DWORD s_main_tid;
extern volatile unsigned long xbox_file_watch_tid;   /* runtime patch 0037 */
extern volatile long xbox_file_watch_ops;
extern volatile long xbox_file_ops_all;
extern const wchar_t *xbox_file_watch_stream;
static uint8_t  s_loaded[RING];                /* a file was opened or read (any thread) while the frame ran */
static uint32_t s_last_load = 0;               /* last frame that loaded (boot counts as loading) */
static uint32_t s_loads_seen;
#define LOAD_QUIET 30                          /* frames without loading before rollback is allowed again */
#define GAME_MODE 0x005E9184u                  /* the music track: 0 menus and character select (mvc2_fighters.h) */
#define FIGHT_ON 0x005FA260u                   /* u8: 1 while a fight is on, any stage */
static int match_mode(void) { return GP(FIGHT_ON)[0] != 0; }
static uint8_t  s_safe[RING];                  /* the frame may be predicted and rolled back over */

/* Rollback is limited to matches. Menus, character select and loading run in lockstep: there the game hands work
 * to its loader thread and to the sound driver, whose state is not part of the rollback state, so a rewound frame
 * could ask for a load twice or wait for one that has already finished. */
static int s_menu_rb;                         /* MVC2_NET_MENURB=1: menus may roll back too (not boot, not loading) */
static int safe_now(uint32_t f)
{
    uint32_t m = G32(GAME_MODE);
    if (f - s_last_load < LOAD_QUIET) return 0;
    return match_mode() || (s_menu_rb && m != 0);
}
static int all_safe(uint32_t a, uint32_t b)    /* every frame in [a, b) */
{
    for (; a < b; a++) if (!s_safe[a % RING]) return 0;
    return 1;
}
static int   s_draw_resim;                    /* MVC2_NET_DRAWRESIM=1: re-simulated frames are drawn (diagnostic) */
extern volatile int xbox_nv2a_skip_draws;     /* runtime patch 0036 */
extern int mvc2_gpu_drain(unsigned ms);       /* recomp_manual.c */

/* The walk from the boot to the character select (auto_versus) faster than real time: both players' inputs are known in
 * advance and the room's screen covers the game. MVC2_NET_WALK: the speed (1: real time); MVC2_NET_WALK_QUIET: frames
 * without loading before it is fast. walk_now, below. */
#define WALK_FAST_END 3180u                   /* real time again before the character select opens */
static int s_walk, s_walk_speed = 8, s_walk_quiet = 30;

int mvc2_net_fast(void)
{
    return s_fast || ((s_turbo || s_walk) && GetCurrentThreadId() == s_main_tid);
}

static void pause_close(uint32_t f);
static double s_drain_ms, s_fast_ms;            /* time spent waiting for the GPU / running re-run frames */
static uint32_t s_fast_frames;
static double now_ms(void)
{
    static LARGE_INTEGER qf;
    LARGE_INTEGER t;
    if (!qf.QuadPart) QueryPerformanceFrequency(&qf);
    QueryPerformanceCounter(&t);
    return (double)t.QuadPart * 1000.0 / (double)qf.QuadPart;
}

/* ---- sound in re-simulated frames ---------------------------------------------------------------------------------
 * The game's sound layer (sub_0009A350..sub_0009B840) queues 16-byte commands (play, stop, volume) at 0x38EE00 through
 * sub_001F03E0, and the sound engine's thread (sub_001F2280) plays them. The queue and the engine are not in the
 * rollback state, so a frame run again would queue its sounds a second time. Each frame keeps the commands its runs
 * sent; a re-run drops a command that an earlier run of the same frame already sent (once per copy), and sends the
 * rest: the sounds of the corrected inputs, a few frames late. A sound that the corrected run no longer makes still
 * plays (it was already started). */
#define SND_MAX 48
typedef struct { uint32_t frame, n; uint32_t cmd[SND_MAX][4]; uint32_t pass[SND_MAX]; } SndFrame;
static SndFrame s_snd[RING];
static uint32_t s_snd_pass;                  /* one per run of a frame */
static uint32_t s_snd_sent, s_snd_dropped;

static int s_probing;                        /* probe experiments running (probe_run): no sound at all */
int mvc2_net_snd_push(uint32_t cmd)
{
    SndFrame *q;
    uint32_t c[4], i;
    if (s_probing) return 1;                 /* thousands of unwatched frames would flood the sound thread */
    if ((s_mode != M_NET && s_mode != M_SYNCTEST) || GetCurrentThreadId() != s_main_tid) return 0;
    memcpy(c, GP(cmd), sizeof c);
    q = &s_snd[s_run_frame % RING];
    if (q->frame != s_run_frame) { q->frame = s_run_frame; q->n = 0; }
    if (s_fast)
        for (i = 0; i < q->n; i++)
            if (q->pass[i] != s_snd_pass && !memcmp(q->cmd[i], c, sizeof c)) {
                q->pass[i] = s_snd_pass;           /* this copy is used up for this run */
                s_snd_dropped++;
                return 1;
            }
    if (q->n < SND_MAX) { memcpy(q->cmd[q->n], c, sizeof c); q->pass[q->n] = s_snd_pass; q->n++; }
    s_snd_sent++;
    return 0;
}

static int sim_slow(void);                   /* below: MVC2_NET_SIMSLOW */
static void run_one(int fast, uint32_t f)
{
    double t0 = now_ms();
    int was = s_fast;
    long ops;
    if (!s_main_tid) {
        s_main_tid = GetCurrentThreadId();
        xbox_file_watch_tid = s_main_tid;
        xbox_file_watch_stream = L"\\AFS00.AFS";  /* the music, streamed all through a match: not loading */
    }
    ops = xbox_file_ops_all;
    if (!fast) s_safe[f % RING] = (uint8_t)safe_now(f);
    if ((fast && !s_draw_resim) || s_walk) {
        if (!xbox_nv2a_skip_draws) { mvc2_gpu_drain(100); xbox_nv2a_skip_draws = 1; s_drain_ms += now_ms() - t0; t0 = now_ms(); }
    } else
        xbox_nv2a_skip_draws = 0;
    s_fast = fast;
    s_run_frame = f;
    s_snd_pass++;
    if (!fast && s_snd[f % RING].frame != f) { s_snd[f % RING].frame = f; s_snd[f % RING].n = 0; }
    pause_close(f);
    {   /* MVC2_NET_BREAK=<frame> (tests): this game goes out of step there, for the server's check to find */
        static int at = -1;
        if (at < 0) { const char *v = getenv("MVC2_NET_BREAK"); at = v ? atoi(v) : 0; }
        if (at && f == (uint32_t)at && rng_seed()) *rng_seed() ^= 0x5A5Au;
    }
    if (sim_slow()) { double e = now_ms() + sim_slow(); while (now_ms() < e) { } }
    g_esp -= 4;
    G32(g_esp) = FRAME_RET;
    sub_0004A9E0();
    s_fast = was;
    if (fast) { s_fast_ms += now_ms() - t0; s_fast_frames++; }
    s_loaded[f % RING] = xbox_file_ops_all != ops;
    if (s_loaded[f % RING]) { s_loads_seen++; if (f >= s_last_load) s_last_load = f; }
}

static void wait_vblank(void)
{
    g_esp -= 4;
    G32(g_esp) = 0;
    sub_00285ED0();
}

/* ---- record / play ----------------------------------------------------------------------------- */
static FILE *s_rec;
typedef struct { uint32_t frame, in0, in1, pad; uint64_t hash; } RecRow;
static RecRow s_row;
static int    s_play_mismatch;
static FILE  *s_play_out;                    /* MVC2_NET_PLAY_OUT: the same rows with this PC's hashes */

/* ---- netplay ------------------------------------------------------------------------------------ */
static SOCKET   s_sock = INVALID_SOCKET;
static struct sockaddr_in s_peer;
static int      s_have_peer, s_is_host, s_local_p, s_connected;
static int mvc2_net_local_side(void) { return s_local_p; }
static uint32_t s_remote_confirmed;          /* all remote inputs < this are known */
static uint32_t s_remote_acked;              /* remote has all our inputs < this */
static uint32_t s_remote_frame;              /* remote's s_frame when it last sent */
static int32_t  s_remote_adv;
static uint32_t s_next_hash = 60;
static uint32_t s_rollback_from = 0xFFFFFFFFu;
static uint32_t s_stats_rb, s_stats_rbframes, s_stats_stall, s_desync;
static uint32_t s_hash_frame[8];
static uint64_t s_hash_val[8];
static DWORD    s_last_rx;
static uint32_t s_local_next;                /* the next frame this PC's input goes to */
static uint32_t s_local_last_in;
static uint32_t s_rtt;                       /* round trip, ms, smoothed */
static uint32_t s_peer_ts;
static int      s_late_said = 127, s_can_redo = 5;       /* told to the other player: what their automatic delay goes by */
static int      s_peer_delay = 2, s_peer_late = 127, s_peer_can_redo = 5;  /* and what they say */
static DWORD    s_peer_ts_rx;

#define MAGIC 0x324E564Du                    /* "MVN2" */
enum { P_HELLO = 1, P_WELCOME, P_INPUT };
typedef struct {
    uint32_t magic, type, build, delay;
    uint8_t  tmpl[4];
    uint32_t frame;                          /* sender's next frame */
    uint32_t ack;                            /* sender has all our inputs < ack */
    uint32_t first, count;                   /* inputs [first, first+count) of the sender's player */
    uint32_t hash_frame; uint64_t hash;      /* state hash before hash_frame (desync check) */
    int32_t  adv;                            /* sender's frame minus the last frame it heard from us */
    uint32_t flags;                          /* game settings both PCs must share (FLAG_*) */
    uint32_t ts, ts_echo, echo_hold;         /* sender's clock, the peer's last clock it got and how long it held it (ms) */
    uint32_t match;                          /* the room's match the sender was started for (0: none) */
    int32_t  late;                           /* how late our inputs come to the sender, in frames (LATE_NONE: not known) */
    int32_t  delay_now;                      /* the sender's input delay just now (delay: what the match started with) */
    uint32_t can_redo;                       /* the frames the sender's PC can run again in one frame's time */
    uint32_t seq;                            /* counts the sender's packets: the missing ones were lost */
    uint32_t in[64];
} Pkt;

#define LATE_NONE 127
#define FLAG_UNLOCKS 1u                      /* "Unlock everything" (mvc2_unlocks.c) */
#define FLAG_RULES   6u                      /* "Fight rules" (mvc2_rules.c): 0 Xbox, 1 arcade, 2 US Dreamcast, two bits */
#define FLAG_MUST    0xFFu                   /* the settings that must be the same, or the host refuses */
/* Bits 8-15: the match's stage + 1 (0: none), the room's --stage (mvc2_bot.c holds it). The two games settle on one:
 * the host's, or the joiner's when the host has none. A game started without the stage (it happened once, on a room
 * that rejoined while a match was on) then still fights where the other does, instead of a desync from the start. */
static uint32_t game_flags(void)
{
    extern int mvc2_unlocks_active(void), mvc2_fight_rules(void);
    extern int mvc2_stage_get(void);
    int st = mvc2_stage_get();
    return (mvc2_unlocks_active() ? FLAG_UNLOCKS : 0u) | ((uint32_t)mvc2_fight_rules() << 1) | ((uint32_t)(st >= 0 && st < 255 ? st + 1 : 0) << 8);
}
static void stage_take(uint32_t flags, int always)   /* the peer's stage, if it has one (and this game has none) */
{
    extern int mvc2_stage_get(void);
    extern void mvc2_stage_set(int st);
    int theirs = (int)((flags >> 8) & 0xFFu) - 1, mine = mvc2_stage_get();
    if (theirs < 0 || theirs == mine || (!always && mine >= 0)) return;
    logf_("the stage: %d, the other game's (this game had %d)", theirs, mine);
    mvc2_stage_set(theirs);
}

/* Which build this is: from the exe's own header (link time, image size, checksum), which a copy to another PC keeps.
 * (The file's write time, used before, changes when the file is copied, so two PCs with the same game refused each
 * other.) mvc2_room.c's room check uses the same. */
uint32_t mvc2_net_build_id(void)
{
#ifdef MVC2_SYNC_ID                       /* the same for Windows, Linux and Android: cmake/sync_id.cmake */
    return MVC2_SYNC_ID;
#else
    const IMAGE_DOS_HEADER *d = (const IMAGE_DOS_HEADER *)GetModuleHandleA(NULL);
    const IMAGE_NT_HEADERS *nt = (const IMAGE_NT_HEADERS *)((const char *)d + d->e_lfanew);
    return nt->FileHeader.TimeDateStamp ^ (nt->OptionalHeader.SizeOfImage * 2654435761u) ^ nt->OptionalHeader.CheckSum;
#endif
}
static uint32_t build_id(void) { return mvc2_net_build_id(); }

/* MVC2_NET_SIMLAG=<ms>[:<jitter ms>], MVC2_NET_SIMLOSS=<percent>: a bad connection, for testing on one PC.
 * MVC2_NET_SIMSLOW=<ms>: a slow PC, that much more work in every frame it runs (those run again too). */
static int s_simlag, s_simjit, s_simloss, s_simslow;
typedef struct { DWORD due; Pkt k; struct sockaddr_in to; } Delayed;
static Delayed s_dq[256];
static int s_dq_n;
static uint32_t s_simrand = 12345;
static int sim_slow(void) { return s_simslow; }
static uint32_t simrand(void) { s_simrand = s_simrand * 1103515245u + 12345u; return s_simrand >> 8; }
static void net_flush(void)
{
    int i = 0;
    DWORD now = GetTickCount();
    while (i < s_dq_n) {
        if ((int32_t)(now - s_dq[i].due) >= 0) {
            sendto(s_sock, (const char *)&s_dq[i].k, (int)sizeof s_dq[i].k, 0, (struct sockaddr *)&s_dq[i].to, sizeof s_dq[i].to);
            s_dq[i] = s_dq[--s_dq_n];
        } else i++;
    }
}

/* The state shown after the window title (runtime patch 0038). */
extern volatile const wchar_t *xbox_fb_title_note;
static wchar_t s_note[128];
static char s_note_a[128];                   /* the same, for the F1 menu (mvc2_net_status) */
static void note(const char *fmt, ...)
{
    char b[128];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(b, sizeof b, fmt, ap);
    va_end(ap);
    memcpy(s_note_a, b, sizeof s_note_a);
    MultiByteToWideChar(CP_UTF8, 0, b, -1, s_note, 127);
    xbox_fb_title_note = s_note;
}

/* The room's state, after the window title while no session shows its own (mvc2_room.c). */
void mvc2_net_title(const char *s) { note("%s", s); }

/* For the F1 menu (mvc2_overlay.c). A session is on from the start until the connection is lost. */
int mvc2_net_session(void) { return s_mode == M_NET; }
/* For the rumble (mvc2_vibrate.c): -1 not an online match, 0 or 1 this PC's player in it, 2 a spectator. For good, once
 * it was one: the match decided, the game goes on by itself, but is still that match's. */
int mvc2_net_seat(void)
{
    static int seat = -1;
    if (s_mode == M_NET) seat = s_local_p; else if (s_mode == M_WATCH) seat = 2;
    return seat;
}
int mvc2_net_offline(void) { return s_mode == M_OFF; }
/* A session still waiting for the other player (the game does not advance meanwhile): 1 hosting, 2 joining, else 0. */
static volatile int s_lost;                  /* the other game went silent in a match (a room's server is told) */
int mvc2_net_lost(void) { return s_lost; }
int mvc2_net_waiting(void) { return s_mode == M_NET && !s_connected ? (s_is_host ? 1 : 2) : 0; }
/* The frame now, and the frame below which both players' inputs are final (what the host streams to spectators). */
uint32_t mvc2_net_frame_now(void) { return s_frame; }
uint32_t mvc2_net_frame_seen(void) { return *(volatile uint32_t *)&s_frame; }   /* any thread (the freeze watch) */
/* For the freeze watch: counts while a session's main loop turns, whether a frame runs or it waits for the other player
 * (who may have left) or for the host's inputs. A game that is really frozen does not get here. */
static volatile uint32_t s_turns;
uint32_t mvc2_net_turns(void) { return s_turns; }

/* The game's GetLocalTime (sub_001EC420 calls it in place of sub_0020D465, scripts/patch_gen.ps1): the Clock tower
 * stages set their clock's hands from it. Two PCs' clocks differ by a second or so, and the hands then differed in the
 * state the two compare (a desync on those stages only). In a session, and for its spectators, the time is 10:10 at
 * the session's first frame plus the frames run since, the same on every PC and when a rollback runs a frame again.
 * The argument is on the stack (stdcall, no return address pushed). */
void mvc2_net_local_time(void)
{
    extern void sub_0020D465(void);
    uint32_t st = G32(g_esp);
    if (s_mode == M_NET || s_mode == M_WATCH || s_mode == M_SYNCTEST) {
        uint32_t t = (10u * 60u + 10u) * 60u + s_run_frame / 60u;
        uint16_t v[8] = { 2000, 1, 6, 1, 0, 0, 0, 0 };          /* Saturday 1 January 2000 */
        int i;
        static int said;
        if (!said++) logf_("the clock: %02u:%02u:%02u from frame %u (the same on both PCs)", t / 3600u % 24u, t / 60u % 60u, t % 60u, s_run_frame);
        v[4] = (uint16_t)(t / 3600u % 24u);
        v[5] = (uint16_t)(t / 60u % 60u);
        v[6] = (uint16_t)(t % 60u);
        v[7] = (uint16_t)(s_run_frame % 60u * 1000u / 60u);
        for (i = 0; i < 8; i++) *(volatile uint16_t *)GP(st + 2u * (uint32_t)i) = v[i];
        g_esp += 4;
        return;
    }
    g_esp -= 4;
    G32(g_esp) = 0x001EC42Du;
    sub_0020D465();
}
uint32_t mvc2_net_confirmed(void)
{
    uint32_t c = s_frame < s_remote_confirmed ? s_frame : s_remote_confirmed;
    return c < s_local_next ? c : s_local_next;
}
void mvc2_net_status(char *out, size_t n)
{
    const char *s = s_note_a;
    if (!strncmp(s, "Netplay: ", 9)) s += 9;
    snprintf(out, n, "%s", s);
}
int  mvc2_net_delay(void) { return s_delay; }
/* The input delay in a match, changed in the F1 menu during a session: the code that takes the local input
 * (mvc2_net_local_input) already lets each PC change its own delay at any frame. */
void mvc2_net_set_delay(int d)
{
    if (d < 0) d = 0;
    if (d > 8) d = 8;
    if (d != s_delay || s_delay_auto) logf_("input delay %d -> %d (F1 menu) at frame %u", s_delay, d, s_frame);
    s_delay = d;
    s_delay_auto = 0;
}
int  mvc2_net_delay_is_auto(void) { return s_delay_auto; }
int  mvc2_net_ping(void) { return (int)s_rtt; }
void mvc2_net_set_delay_auto(void)
{
    if (!s_delay_auto) logf_("input delay: auto, from the ping (F1 menu) at frame %u", s_frame);
    s_delay_auto = 1;
}

/* The usual ping: the middle one of the last 31, one every 100 ms. One late packet does not move it. */
/* Packets lost on the way here, of those sent since the last look (loss_take: in 1000). Late ones, out of order, count
 * as they come. */
static uint32_t s_seq_top, s_seq_from, s_seq_got, s_ping_top;
static void seq_note(uint32_t q)
{
    if (!s_seq_top) s_seq_from = q - 1;
    if ((int32_t)(q - s_seq_top) > 0 || !s_seq_top) s_seq_top = q;
    s_seq_got++;
}
static int loss_take(void)
{
    uint32_t sent = s_seq_top - s_seq_from, got = s_seq_got;
    s_seq_from = s_seq_top; s_seq_got = 0;
    return !sent || got >= sent ? 0 : (int)((sent - got) * 1000 / sent);
}
static uint32_t s_pings[31], s_pings_n, s_ping_usual;
static void ping_take(uint32_t r)
{
    static DWORD last;
    uint32_t v[31], i, j, n;
    if (GetTickCount() - last < 100) return;
    last = GetTickCount();
    s_pings[s_pings_n++ % 31] = r;
    n = s_pings_n < 31 ? s_pings_n : 31;
    memcpy(v, s_pings, sizeof v);
    for (i = 1; i < n; i++) { uint32_t x = v[i]; for (j = i; j && v[j - 1] > x; j--) v[j] = v[j - 1]; v[j] = x; }
    s_ping_usual = v[n / 2];
}

/* ---- how a fight goes --------------------------------------------------------------------------------------------
 * Counted in fights only (rollback is on), for the log ("fight:", every 5 s), the room's
 * server (mvc2_net_quality, mvc2_room.c) and the automatic delay. late: how many
 * frames after it ran the other player's input for a frame came; 0 in time, below 0 with frames to spare. */
static struct { uint32_t frames, held, rb, rbf, again, slow_again, plain, slow_plain; int late_n, late_sum, late_max, delay_sum; double ms; } s_q;
static volatile MvC2NetQuality s_quality;    /* the last 5 s */
int mvc2_net_quality(MvC2NetQuality *q) { *q = s_quality; return (int)q->n; }
static double s_q_last;                      /* when the last frame of a fight ran; 0: something else came between */
static int    s_q_again;                     /* and it ran frames again first */
#define REDO_MOST  5                         /* of the 7 the rollback window has: the rest is for late packets */
#define REDO_LEAST 3                         /* a slow PC is spared this much, no more: the other player's buttons count too */
/* How late the other player's inputs come: what eight of ten frames of the last second stay within. */
static void late_note(int late)
{
    static int8_t v[60];
    static uint32_t n, last;
    int c[16] = { 0 }, i, k, sum = 0;
    if (s_frame - last > 30) { n = 0; s_late_said = LATE_NONE; }      /* a new fight */
    last = s_frame;
    v[n++ % 60] = (int8_t)(late < -7 ? -7 : late > 8 ? 8 : late);
    if (n < 60 || n % 15) return;
    for (i = 0; i < 60; i++) c[v[i] + 7]++;
    for (k = 0; k < 15 && (sum += c[k]) < 48; k++) { }
    s_late_said = k - 7;
}
/* Does this PC keep up with the frames it runs again? Looked at every 40 frames that came after a rollback: more of them
 * slow than of the others, by a fifth: one frame less for it; none to speak of three times in a row: one more. */
static void redo_look(int again, int slow)
{
    static int a, as, p, ps, good;
    if (again) { a++; as += slow; } else { p++; ps += slow; }
    if (a < 40) return;
    if (100 * as / a > (p ? 100 * ps / p : 0) + 20) {
        good = 0;
        if (s_can_redo > REDO_LEAST) logf_("this PC is late after rollbacks (%d of %d): asking for %d frames at most", as, a, --s_can_redo);
    } else if (100 * as / a <= 5) {
        if (++good >= 3 && s_can_redo < REDO_MOST) { s_can_redo++; good = 0; }
    } else good = 0;
    a = as = p = ps = 0;
}
static int    s_q_held;                      /* a wait since then: not this PC's own time */
static void quality_held(void) { if (safe_now(s_frame)) { s_q.held++; s_q_held = 1; } }
static void quality_frame(int again, uint32_t rbf)
{
    double t = now_ms();
    int late = (int)(s_frame + 1 - s_remote_confirmed);
    if (!safe_now(s_frame)) { s_q_last = 0; return; }
    if (s_q_last > 0 && t - s_q_last < 1000) {
        int slow = t - s_q_last > 22.0;           /* longer than a frame's 16.7 ms: a picture was missed */
        s_q.ms += t - s_q_last;
        s_q.frames++;
        if (s_q_held) { }
        else if (s_q_again) { s_q.again++; s_q.slow_again += slow; redo_look(1, slow); } else { s_q.plain++; s_q.slow_plain += slow; redo_look(0, slow); }
    }
    s_q_last = t; s_q_again = again; s_q_held = 0;
    if (again) { s_q.rb++; s_q.rbf += rbf; }
    late_note(late);
    s_q.late_n++; s_q.late_sum += late; s_q.delay_sum += s_delay;
    if (late > s_q.late_max) s_q.late_max = late;
    if (s_q.frames >= 300) {
        MvC2NetQuality q;
        static uint32_t n;
        memset(&q, 0, sizeof q);
        q.ping = (int)s_ping_usual; q.ping_top = (int)s_ping_top; q.loss = loss_take();
        q.delay10 = s_q.delay_sum * 10 / s_q.late_n; q.is_auto = s_delay_auto;
        q.late10 = s_q.late_sum * 10 / s_q.late_n; q.late_top = s_q.late_max;
        q.rollbacks = (int)s_q.rb; q.redone = (int)s_q.rbf; q.held = (int)s_q.held; q.frames = (int)s_q.frames;
        q.fps10 = (int)(s_q.frames * 10000.0 / s_q.ms);
        q.slow = s_q.plain ? (int)(100 * s_q.slow_plain / s_q.plain) : 0;
        q.slow_redo = s_q.again ? (int)(100 * s_q.slow_again / s_q.again) : 0;
        q.can_redo = s_can_redo;
        s_ping_top = 0;
        q.n = ++n;
        s_quality = q;
        logf_("fight: %.1f fps, ping %d ms (most %d), lost %.1f%%, delay %.1f, their input %.1f frames late (most %d), %d rollbacks (%.1f frames), held %d, slow %d%% (after a rollback %d%%), can redo %d",
              q.fps10 / 10.0, q.ping, q.ping_top, q.loss / 10.0, q.delay10 / 10.0, q.late10 / 10.0, q.late_top, q.rollbacks,
              q.rollbacks ? (double)q.redone / q.rollbacks : 0.0, q.held, q.slow, q.slow_redo, q.can_redo);
        memset(&s_q, 0, sizeof s_q);
    }
}

/* ---- the automatic delay -----------------------------------------------------------------------------------------
 * A button pressed here takes the trip to the other PC. The delay (this player feels it) covers a part of the trip; for
 * the rest the other PC guesses, and runs those frames again when the input comes (they see it). Each PC sets its own.
 * trip: the frames it takes, from how late this PC's inputs really come to the other one (it says so in every packet),
 * so an unsteady connection, a PC that is ahead and each direction by itself are all in it. Before the fight there is
 * only the ping to go by, and the delay is there at once, not a step at a time.
 * Half the trip each, at most DELAY_FEEL frames of delay. More only for what the other PC cannot run again in time: past
 * can_redo frames, 5 unless it is too slow for that (redo_look), it would stop and wait, and this one with it. */
#define DELAY_FEEL 4
static int auto_delay_for(int trip, int can_redo)
{
    int d = (trip + 1) / 2;
    if (can_redo < REDO_LEAST || can_redo > REDO_MOST) can_redo = REDO_MOST;
    if (d > DELAY_FEEL) d = DELAY_FEEL;
    if (d < trip - can_redo) d = trip - can_redo;
    return d < 1 ? 1 : d > 8 ? 8 : d;
}

/* Once a frame. */
static void auto_delay_tick(void)
{
    static uint32_t changed, lower_since;
    static int in_fight;
    int fight = safe_now(s_frame), trip, want;
    if (!s_delay_auto || !s_rtt) return;
    if (!fight || !in_fight || s_peer_late == LATE_NONE) {
        if (fight && in_fight) return;                    /* the first second of a fight: nothing known yet */
        in_fight = fight;
        trip = (int)((s_ping_usual / 2 + 8) / 17) + 1;
        want = auto_delay_for(trip, s_peer_can_redo);
        if (want != s_delay && (fight || s_pings_n >= 10)) {
            if (fight || want > s_delay + 1 || want < s_delay - 1)
                logf_("input delay %d -> %d (auto, ping %u ms) at frame %u", s_delay, want, s_ping_usual, s_frame);
            s_delay = want;
        }
        changed = s_frame; lower_since = 0;
        return;
    }
    /* What they say is about the last second, and about the delay as it was a trip ago. */
    if (s_frame - changed < 75 + s_ping_usual / 17) return;
    trip = s_delay + s_peer_late;
    /* A game a little ahead of the other finds its inputs that much later, and the other that much earlier: with both
     * directions taken together it is out. Without it the player behind paid with their buttons for the one ahead. */
    if (s_late_said != LATE_NONE) {
        int back = s_peer_delay + s_late_said;
        trip = (trip + back + 1) / 2;
    }
    want = auto_delay_for(trip, s_peer_can_redo);
    if (want < s_delay) {                                 /* down: only when it has been so for 3 s, one at a time */
        if (!lower_since) lower_since = s_frame;
        if (s_frame - lower_since < 180) return;
        want = s_delay - 1;
    } else lower_since = 0;
    if (want == s_delay) return;
    logf_("input delay %d -> %d (auto, ping %u ms, a trip of %d frames, inputs %d late there and %d here, it can redo %d) at frame %u",
          s_delay, want, s_ping_usual, trip, s_peer_late, s_late_said, s_peer_can_redo, s_frame);
    s_delay = want; changed = s_frame; lower_since = 0;
}

/* ---- getting connected through a lobby room (mvc2_room.c; the server: lobby/mvc2_lobby.c, "UDP") ------------------
 * A match game registers its netplay socket with the room's server (UDP, the server's game port): "MVP1", its token,
 * the match. The server answers "MVPE" with the other player's address and port as it sees them, which is the
 * address their router shows the internet. The host sends small "MVPP" packets there, which opens its own router for
 * the joiner's hellos (hole punching); the joiner says hello both to the address the server gave first (the host's
 * own port, which works on a network or with a port forward) and to that one. Not connected 2.5 s after the server
 * gave the host's address (the host is up): the joiner also says hello to the server, which then relays the two
 * players' packets to each other (only theirs, for that match). MVC2_NET_RELAY=1 (tests): the relay only. */
static void net_send(int type);
static struct sockaddr_in s_lob, s_pub;
static int      s_lob_on, s_pub_on, s_lob_relay_only, s_lob_relay_told;
static char     s_lob_token[33];
static uint32_t s_lob_match;
static DWORD    s_lob_t0;
static int same_addr(const struct sockaddr_in *a, const struct sockaddr_in *b)
{
    return a->sin_addr.s_addr == b->sin_addr.s_addr && a->sin_port == b->sin_port;
}
static void lob_init(void)
{
    extern int mvc2_room_match_info(char *server, size_t n, char *token, size_t tn, uint32_t *match);
    extern void mvc2_public_resolve(const char *addr, char *out, size_t n);
    char typed[256], srv[256], host[256], port[16] = "7400";
    const char *c;
    struct addrinfo hints, *res = NULL;
    if (!mvc2_room_match_info(typed, sizeof typed, s_lob_token, sizeof s_lob_token, &s_lob_match)) return;
    mvc2_public_resolve(typed, srv, sizeof srv);   /* "public": the public server (never logged) */
    c = strrchr(srv, ':');
    if (c && !strchr(c + 1, ']')) {
        snprintf(host, sizeof host, "%.*s", (int)(c - srv), srv);
        snprintf(port, sizeof port, "%s", c + 1);
    } else snprintf(host, sizeof host, "%s", srv);
    memset(&hints, 0, sizeof hints);
    hints.ai_family = AF_INET; hints.ai_socktype = SOCK_DGRAM;
    if (getaddrinfo(host, port, &hints, &res) || !res) { logf_("lobby: cannot resolve %s for the UDP help", typed); return; }
    memcpy(&s_lob, res->ai_addr, sizeof s_lob);
    freeaddrinfo(res);
    s_lob_on = 1;
    s_lob_t0 = GetTickCount();
    s_lob_relay_only = getenv("MVC2_NET_RELAY") && atoi(getenv("MVC2_NET_RELAY"));
}
static void lob_tick(void)
{
    DWORD now = GetTickCount();
    if (!s_lob_on) return;
    {
        char b[40];
        memcpy(b, "MVP1", 4); memcpy(b + 4, s_lob_token, 32); memcpy(b + 36, &s_lob_match, 4);
        sendto(s_sock, b, (int)sizeof b, 0, (struct sockaddr *)&s_lob, sizeof s_lob);
    }
    if (s_is_host) {
        if (s_pub_on && !s_lob_relay_only) sendto(s_sock, "MVPP", 4, 0, (struct sockaddr *)&s_pub, sizeof s_pub);
        return;
    }
    if (s_pub_on && !s_lob_relay_only && !same_addr(&s_pub, &s_peer)) {
        struct sockaddr_in keep = s_peer;
        s_peer = s_pub; net_send(P_HELLO); s_peer = keep;
    }
    if (s_lob_relay_only || (s_pub_on && now - s_lob_t0 > 2500)) {        /* the host is up: 2.5 s to connect directly */
        struct sockaddr_in keep = s_peer;
        if (!s_lob_relay_told++) logf_("no direct connection yet: also through the lobby server (relay)");
        s_peer = s_lob; net_send(P_HELLO); s_peer = keep;
    }
}

/* The frames whose inputs are neutral on both sides from the start: the delay's, and the first one at least. With a delay
 * of 0 there was none, and in lockstep each game waited for the other's input of frame 0 for good. */
static int s_first_delay = 2;                /* what both PCs started with: the host's (its welcome says it), whatever the delays do since */
static uint32_t first_frames(void) { return s_first_delay > 0 ? (uint32_t)s_first_delay : 1u; }

static void net_send(int type)
{
    Pkt k;
    uint32_t last = s_local_next, f;
    memset(&k, 0, sizeof k);
    k.magic = MAGIC; k.type = (uint32_t)type; k.build = build_id(); k.delay = (uint32_t)s_first_delay; k.flags = game_flags(); k.match = s_lob_match;
    memcpy(k.tmpl, s_tmpl, 4);
    k.frame = s_frame; k.ack = s_remote_confirmed;
    k.first = s_remote_acked;
    if (last > k.first + 64) k.first = last - 64;
    for (f = k.first; f < last && in_has(s_local_p, f); f++) k.in[f - k.first] = s_in[s_local_p][f % RING];
    k.count = f - k.first;
    k.hash_frame = s_hash_frame[0]; k.hash = s_hash_val[0];
    k.adv = (int32_t)(s_frame - s_remote_frame);
    k.ts = GetTickCount();
    k.ts_echo = s_peer_ts;
    k.echo_hold = s_peer_ts ? k.ts - s_peer_ts_rx : 0;
    { static uint32_t seq; k.seq = ++seq; }
    k.late = s_late_said; k.delay_now = s_delay; k.can_redo = (uint32_t)s_can_redo;
    if (!s_have_peer) return;
    if (s_simloss && (int)(simrand() % 100u) < s_simloss) return;
    if (s_simlag && s_dq_n < 256) {
        s_dq[s_dq_n].due = GetTickCount() + (DWORD)s_simlag + (s_simjit ? simrand() % (uint32_t)s_simjit : 0u);
        s_dq[s_dq_n].to = s_peer;                                 /* the relay or the peer: s_peer may change by then */
        s_dq[s_dq_n++].k = k;
        net_flush();
        return;
    }
    sendto(s_sock, (const char *)&k, (int)sizeof k, 0, (struct sockaddr *)&s_peer, sizeof s_peer);
}

static void net_poll(void)
{
    for (;;) {
        Pkt k;
        struct sockaddr_in from;
        int fl = sizeof from, n = recvfrom(s_sock, (char *)&k, (int)sizeof k, 0, (struct sockaddr *)&from, &fl);
        uint32_t f, rp = (uint32_t)(1 - s_local_p);
        if (n < 0) break;
        if (n >= 10 && !memcmp(&k, "MVPE", 4) && s_lob_on && same_addr(&from, &s_lob)) {   /* the other player's address */
            uint8_t *b = (uint8_t *)&k;
            struct sockaddr_in a;
            memset(&a, 0, sizeof a);
            a.sin_family = AF_INET;
            memcpy(&a.sin_addr, b + 4, 4);
            memcpy(&a.sin_port, b + 8, 2);
            if (a.sin_addr.s_addr && a.sin_port && (!s_pub_on || !same_addr(&a, &s_pub))) {
                if (!s_pub_on) s_lob_t0 = GetTickCount();
                s_pub = a; s_pub_on = 1;
                logf_("lobby: the other player is at %s:%u for the internet", inet_ntoa(a.sin_addr), ntohs(a.sin_port));
            }
            continue;
        }
        if (n != (int)sizeof k || k.magic != MAGIC) continue;
        s_last_rx = GetTickCount();
        if (k.ts_echo) {
            uint32_t r = s_last_rx - k.ts_echo - k.echo_hold;
            if (r < 5000) { s_rtt = s_rtt ? (s_rtt * 7 + r) / 8 : r; ping_take(r); if (r > s_ping_top) s_ping_top = r; }
        }
        if ((int32_t)(k.ts - s_peer_ts) > 0 || !s_peer_ts) { s_peer_ts = k.ts; s_peer_ts_rx = s_last_rx; }
        if (k.type == P_HELLO && s_is_host) {
            if (k.build != build_id()) {
                static int told;
                if (!told++) { logf_("peer has a different build of the game: refused"); note("Netplay: the other player has a different version of the game"); }
                continue;
            }
            /* A game for another match: the room's last game, still waiting for the peer of a match that ended (a
             * forfeit), on the same address. Taken, it played this match's first frames; then the right game came, from
             * frame 0, and the two waited for each other until the match was void. */
            if (k.match != s_lob_match) {
                static int told;
                if (!told++) logf_("a game for match %u (this is %u): refused", k.match, s_lob_match);
                continue;
            }
            if ((k.flags & FLAG_MUST) != (game_flags() & FLAG_MUST)) {
                static int told;
                if (!told++) {
                    logf_("peer has other game settings (flags %X here, %X there): refused", game_flags() & FLAG_MUST, k.flags & FLAG_MUST);
                    note("Netplay: \"%s\" must be the same on both PCs", (k.flags ^ game_flags()) & FLAG_RULES ? "Fight rules" : "Unlock everything");
                }
                continue;
            }
            s_peer = from; s_have_peer = 1;
            stage_take(k.flags, 0);                       /* before the welcome, which carries the stage settled on */
            if (!s_connected) { logf_("peer %s joined", s_lob_on && same_addr(&from, &s_lob) ? "(through the lobby server's relay)" : inet_ntoa(from.sin_addr)); note("Netplay: player 1, connected (input delay %d)", s_delay); }
            s_connected = 1;
            net_send(P_WELCOME);
            continue;
        }
        if (k.type == P_WELCOME && !s_is_host) {
            if (k.match != s_lob_match) {                 /* a host for another match (as above) */
                static int told;
                if (!told++) logf_("a host for match %u (this is %u): not this one", k.match, s_lob_match);
                continue;
            }
            if (!s_connected) {
                uint32_t g;
                if (!same_addr(&from, &s_peer)) {
                    if (s_lob_on && same_addr(&from, &s_lob)) logf_("connected through the lobby server (it relays)");
                    else logf_("connected through %s:%u", inet_ntoa(from.sin_addr), ntohs(from.sin_port));
                }
                s_peer = from;
                logf_("connected to host, its first delay %u", k.delay);
                note("Netplay: player 2, connected (input delay %d)", s_delay);
                if (k.delay <= 10 && (int)k.delay != s_first_delay) {   /* the host's delay: neutral first frames again */
                    s_first_delay = (int)k.delay;       /* (this player's own delay stays) */
                    for (g = 0; g < 16; g++) s_known[0][g] = s_known[1][g] = 0;
                    for (g = 0; g < first_frames(); g++) { in_set(0, g, 0); in_set(1, g, 0); }
                    s_remote_confirmed = first_frames();
                    s_local_next = first_frames();
                }
                memcpy(s_tmpl, k.tmpl, 4);
                s_have_tmpl = 1;
                stage_take(k.flags, 1);                   /* the host's stage wins */
            }
            s_connected = 1;
            continue;
        }
        if (k.type != P_INPUT || !s_connected) continue;
        seq_note(k.seq);
        if (k.frame > s_remote_frame) s_remote_frame = k.frame;
        s_remote_adv = k.adv;
        s_peer_late = k.late; s_peer_delay = k.delay_now; s_peer_can_redo = (int)k.can_redo;
        if (k.ack > s_remote_acked) s_remote_acked = k.ack;
        for (f = k.first; f < k.first + k.count && k.count <= 64; f++) {
            if (f < s_remote_confirmed || in_has((int)rp, f)) continue;
            if (f != s_remote_confirmed) break;               /* keep them contiguous */
            in_set((int)rp, f, k.in[f - k.first]);
            s_remote_confirmed = f + 1;
            if (f < s_frame && s_used[f % RING] != k.in[f - k.first] && f < s_rollback_from) s_rollback_from = f;
        }
        if (k.hash_frame && k.hash) {
            extern void mvc2_net_hash_check(uint32_t f, uint64_t h, int remote);
            mvc2_net_hash_check(k.hash_frame, k.hash, 1);
        }
    }
}

static uint32_t remote_input(uint32_t f)
{
    int rp = 1 - s_local_p;
    if (in_has(rp, f)) return s_in[rp][f % RING];
    if (s_remote_confirmed && in_has(rp, s_remote_confirmed - 1)) return s_in[rp][(s_remote_confirmed - 1) % RING];
    return 0;
}

/* ---- a pause in a match ------------------------------------------------------------------------------------------
 * Start in a fight opens the game's pause menu (0x5FA280: the player who paused, 1 or 2; 0 none), for as long as that
 * player likes. In a session it is theirs alone (the other player's buttons do nothing), for at most s_pause_secs (the
 * room's pause_secs), and has two items, CONTINUE and BUTTON CONFIG (mvc2_net_no_mode_menu). Continue, or Start, does not close it at once: the game's own close (sub_001DBE80, scripts/patch_gen.ps1) only asks for it here
 * (mvc2_net_pause_close); then, as when the time is up, there are 3 seconds, counted on both screens, and it is closed
 * from whatever page it is on (pause_close). All of it follows from the match's state and the inputs, by frame, so every
 * PC does the same, the spectators too; a rollback works it out again. */
#define PAUSE_BLOCK 0x005FA280u              /* +0 the player; +2.. the menu's page, cursor and animation */
#define PAUSE_COUNT 180u                     /* frames from "resume" to play */
typedef struct { uint32_t frame, since; uint8_t phase, by, ask; } PauseRow;      /* phase: 0 play, 1 paused, 2 counting down */
static PauseRow s_pz[RING];
static int s_pause_secs = 30, s_pause_closing;
void mvc2_net_pause_limit(int secs) { s_pause_secs = secs < 5 ? 5 : secs > 300 ? 300 : secs; }
static void pause_hold(uint32_t f)           /* the buttons that do nothing in frame f, by its row (pause_rule) */
{
    const PauseRow *r = &s_pz[f % RING];
    if (r->frame != f || !r->phase) return;
    s_cur_in[2 - r->by] = 0;                 /* the other player */
    if (r->phase == 2) s_cur_in[r->by - 1] = 0;
}
static void pause_rule(uint32_t f)           /* before frame f runs, its inputs in s_cur_in: once a run (the menu may close in it) */
{
    PauseRow *r = &s_pz[f % RING], p = s_pz[(f + RING - 1) % RING];
    uint8_t by = GP(PAUSE_BLOCK)[0] & 3u;
    if (p.frame + 1 != f) memset(&p, 0, sizeof p);
    memset(r, 0, sizeof *r);
    r->frame = f; r->since = f;
    if (by < 1 || by > 2 || !match_mode()) return;
    r->by = by;
    if (p.phase && p.by == by) { r->phase = p.phase; r->since = p.since; }
    else r->phase = 1;
    if (r->phase == 1 && (p.ask || f - r->since >= (uint32_t)s_pause_secs * 60u)) { r->phase = 2; r->since = f; }
    pause_hold(f);
}
int mvc2_net_pause_close(void)               /* the game is about to close its pause menu: 1, not now */
{
    PauseRow *r = &s_pz[s_run_frame % RING];
    if ((s_mode != M_NET && s_mode != M_WATCH) || s_pause_closing || r->frame != s_run_frame || !r->phase) return 0;
    r->ask = 1;
    return 1;
}
/* COMMAND LIST and MODE MENU, the way out of the match, are not in the pause menu of a session. */
int mvc2_net_no_mode_menu(void) { return s_mode == M_NET || s_mode == M_WATCH; }
static void pause_close(uint32_t f)          /* in run_one, before the frame: the 3 seconds are over */
{
    extern void sub_001DBE80(void);
    const PauseRow *r = &s_pz[f % RING];
    static const uint8_t page[] = { 2, 3, 0x0C, 0x0D, 0x0E, 0x0F, 0x18, 0x19, 0x1A, 0x22, 0x23 };   /* as when it opens (sub_001DBDC0) */
    size_t i;
    uint32_t keep = g_eax;
    if ((s_mode != M_NET && s_mode != M_WATCH) || r->frame != f || r->phase != 2 || f - r->since < PAUSE_COUNT) return;
    for (i = 0; i < sizeof page; i++) GP(PAUSE_BLOCK + page[i])[0] = 0;
    s_pause_closing = 1;
    g_eax = PAUSE_BLOCK;
    g_esp -= 4;
    G32(g_esp) = FRAME_RET;
    sub_001DBE80();
    g_eax = keep;
    s_pause_closing = 0;
}
/* For the pause box: 0 not paused, 1 paused, 2 play is about to go on; by whom (0, 1) and the seconds left. */
int mvc2_net_pause(int *by, int *secs)
{
    const PauseRow *r = &s_pz[(s_frame + RING - 1) % RING];
    uint32_t past, all;
    if ((s_mode != M_NET && s_mode != M_WATCH) || !s_frame || r->frame + 1 != s_frame || !r->phase) return 0;
    past = r->frame - r->since;
    all = r->phase == 1 ? (uint32_t)s_pause_secs * 60u : PAUSE_COUNT;
    *by = r->by - 1;
    *secs = past >= all ? 0 : (int)((all - past + 59) / 60);
    return r->phase == 2 && !*secs ? 0 : r->phase;
}

static void pause_log(void)                  /* once a real frame: when a pause begins and ends */
{
    extern void mvc2_buttons_keep(int side);
    static int was, who;
    int by = 0, secs = 0, now = mvc2_net_pause(&by, &secs);
    if (now) who = by;
    if (now == was) return;
    if (!now && s_mode == M_NET && who == s_local_p) mvc2_buttons_keep(who);   /* Button Config, changed in the pause */
    if (now == 1) logf_("pause: player %d paused at frame %u (at most %d s)", by + 1, s_frame, s_pause_secs);
    else logf_(now ? "pause: play goes on in 3 s, frame %u" : "pause: over at frame %u", s_frame);
    was = now;
}
int mvc2_net_pause_mine(int by) { return s_mode == M_NET && by == s_local_p; }

static void set_frame_inputs(uint32_t f)
{
    uint32_t r = remote_input(f), l = in_has(s_local_p, f) ? s_in[s_local_p][f % RING] : 0;
    s_cur_in[s_local_p] = l;
    s_cur_in[1 - s_local_p] = r;
    s_used[f % RING] = r;
    pause_rule(f);
}

/* The local pad of a real frame: player 1 of this PC plays as the netplay player of this PC. */
/* Test inputs, by frame (not wall clock, so a session follows the same path through the menus whatever the frame
 * rate): MVC2_NET_FEED=<recording> plays this PC's player from an MVC2_NET_RECORD file, MVC2_NET_FUZZ=<seed> presses
 * random buttons during matches. */
static uint32_t *s_feed, *s_feed1;
static uint32_t  s_feed_n;
static uint32_t  s_fuzz, s_fuzz_in, s_fuzz_until;
static uint32_t test_input(uint32_t f, uint32_t p0)
{
    if (s_feed && (f < s_feed_n || !s_bot_net)) p0 = f < s_feed_n ? s_feed[f] : 0;   /* with the bot: it, after the feed */
    if (s_fuzz && match_mode()) {
        if (f >= s_fuzz_until) {
            static const uint32_t pick[] = { 0x1, 0x2, 0x4, 0x8, 0x5, 0x9, 0x6, 0xA, 0 };
            s_fuzz = s_fuzz * 1103515245u + 12345u;
            s_fuzz_in = pick[(s_fuzz >> 16) % 9] | ((s_fuzz >> 8) & 0x0F00u);   /* a direction, maybe buttons */
            s_fuzz_until = f + 3 + (s_fuzz >> 24) % 25;
        }
        p0 = s_fuzz_in;
    }
    return p0;
}

/* Lobby matches (mvc2_room.c, [lobby] auto_versus): player 1 walks the menus from the boot to Versus' character
 * select, by frame, as recorded in a session (both games start from the same fresh save and follow the same frames);
 * player 2 waits meanwhile; at the end both press A, which opens the character select. Then the players' own pads. Taken from a recording of the menus: Start and A through the
 * title and the mode menu, Versus, then the select screen. */
static const struct { uint16_t frame, in; } AUTO_VS[] = {
    {0, 0x0}, {1789, 0x8000}, {1791, 0x0}, {1855, 0x10}, {1864, 0x0}, {1950, 0x8000}, {1952, 0x0}, {2029, 0x10},
    {2038, 0x0}, {2124, 0x8000}, {2128, 0x0}, {2209, 0x10}, {2218, 0x0}, {2779, 0x8}, {2791, 0x0}, {2959, 0x10},
    {2971, 0x0}, {3180, 0x8}, {3188, 0x0}, {3242, 0x10}, {3254, 0x0},
    {3312, 0x10}, {3320, 0x0},               /* closes the record card (WIN / LOSE / DRAW / HANDICAP), which has no timer */
};
#define AUTO_VS_END 3360u
#define AUTO_VS_BOTH 3242u                   /* from here both players press: A opens the character select */
static int s_auto_vs;
void mvc2_net_auto_versus(int on) { s_auto_vs = on != 0; }
int mvc2_net_auto_versus_busy(void) { return s_auto_vs && s_mode == M_NET && s_frame < AUTO_VS_END; }
static uint32_t auto_vs_in(int player, uint32_t f)
{
    uint32_t in = 0;
    size_t i;
    if (player != 0 && f < AUTO_VS_BOTH) return 0;
    for (i = 0; i < sizeof AUTO_VS / sizeof AUTO_VS[0] && AUTO_VS[i].frame <= f; i++) in = AUTO_VS[i].in;
    return in;
}
static uint32_t auto_vs_input(uint32_t f) { return auto_vs_in(s_local_p, f); }

static int walk_now(void)
{
    return s_auto_vs && s_mode == M_NET && s_connected && s_walk_speed > 1 && s_frame < WALK_FAST_END &&
           s_frame - s_last_load >= (uint32_t)s_walk_quiet;
}
/* Holds the walk to its speed: loader and sound threads keep running in real time beside it. */
static void walk_pace(void)
{
    static double next;
    double t = now_ms(), step = 1000.0 / (60.0 * s_walk_speed);
    if (next < t - 20.0 || next > t + 100.0) next = t;
    while (now_ms() < next) Sleep(next - now_ms() > 2.0 ? 1 : 0);
    next += step;
}

#define WALK_AHEAD 24                         /* the walk's inputs are known: sent this many frames ahead */
static void pause_rule(uint32_t f);
static void pause_hold(uint32_t f);
static int net_delay_now(void)
{
    int d = s_delay;
    if (s_auto_vs && s_walk_speed > 1 && s_frame + WALK_AHEAD < AUTO_VS_BOTH) return WALK_AHEAD;
    if (!safe_now(s_frame) && s_rtt) {
        int need = (int)((s_rtt / 2 + 16) / 17) + 1;      /* one way, in frames, and one to spare */
        if (need > d) d = need > 8 ? 8 : need;
    }
    if (d < 1 && !safe_now(s_frame)) d = 1;       /* lockstep: the next frame's input must be on its way */
    return d;
}

void mvc2_net_local_input(uint32_t p0, uint32_t p1)
{
    uint32_t f;
    if (s_mode == M_RECORD) { s_cur_in[0] = p0; s_cur_in[1] = p1; return; }
    if (s_mode == M_SYNCTEST && s_feed) {         /* both players from a recording (MVC2_NET_FEED) */
        p0 = s_frame < s_feed_n ? s_feed[s_frame] : 0;
        p1 = s_frame < s_feed_n ? s_feed1[s_frame] : 0;
    }
    if (s_mode == M_SYNCTEST) { in_set(0, s_frame, p0); in_set(1, s_frame, p1); s_cur_in[0] = p0; s_cur_in[1] = p1; return; }
    if (s_mode != M_NET) return;
    /* In lockstep (menus, loading) the input goes further ahead, to cover the trip to the other PC: it then arrives
     * before that frame and the game does not wait. In a match it is s_delay, and rollback covers the rest. The
     * receiver takes inputs by frame number, so each PC may change its own delay at any frame. */
    f = s_frame + (uint32_t)net_delay_now();
    if (s_feed || s_fuzz) p0 = test_input(s_local_next <= f ? f : s_local_next, p0);
    {   /* MVC2_PAUSETEST=<side>:<frames into the fight>:<frames after>=<buttons, hex>,... (tests): that player pauses,
         * then presses those, 4 frames each; nothing else from them for 1200 frames */
        static uint32_t on;
        static const char *pt;
        static int read, sd, at, at_n;
        if (!read++ && (pt = getenv("MVC2_PAUSETEST")) != NULL && sscanf(pt, "%d:%d:%n", &sd, &at, &at_n) < 2) pt = NULL;
        if (pt && match_mode() && sd == s_local_p) {
            uint32_t k;
            if (!on) on = s_frame;
            k = s_frame - on;
            if (k >= (uint32_t)at && k < (uint32_t)at + 1200u) {
                const char *q = pt + at_n;
                p0 = k < (uint32_t)at + 4u ? 0x8000u : 0;
                while (q && *q) {
                    char *e;
                    uint32_t w = (uint32_t)strtoul(q, &e, 10), b = *e == '=' ? (uint32_t)strtoul(e + 1, NULL, 16) : 0;
                    if (k >= (uint32_t)at + w && k < (uint32_t)at + w + 4u) p0 = b;
                    q = strchr(q, ',');
                    if (q) q++;
                }
            }
        }
    }
    if (s_auto_vs) {                          /* the walk to the character select wins over a test feed meanwhile */
        uint32_t af = s_local_next <= f ? f : s_local_next;
        if (af < AUTO_VS_END) p0 = auto_vs_input(af);
    }
    if (s_local_next <= f) {
        while (s_local_next < f) {                /* delay grew */
            in_set(s_local_p, s_local_next, s_auto_vs && s_local_next < AUTO_VS_END ? auto_vs_input(s_local_next) : s_local_last_in);
            s_local_next++;
        }
        in_set(s_local_p, f, p0);
        s_local_next = f + 1;
        s_local_last_in = p0;
    } else if (p0 != s_local_last_in) {
        /* the delay is shrinking: frames already promised keep their input, and a change goes to the next free frame
         * (an unchanged input is simply dropped, one frame of delay less) */
        in_set(s_local_p, s_local_next, p0);
        s_local_next++;
        s_local_last_in = p0;
    }
    if (in_has(s_local_p, s_frame)) {         /* with no input delay this frame's own input is only known now */
        s_cur_in[s_local_p] = s_in[s_local_p][s_frame % RING];
        s_cur_in[1 - s_local_p] = s_used[s_frame % RING];
        /* A pause holds this player's buttons too: as pause_rule settled it before the frame, not worked out again. In the
         * frame that ends the 3 seconds the menu has closed by now, and a button held just then went through here, but not
         * in a spectator's game, nor when a rollback ran the frame again. */
        pause_hold(s_frame);
    }
    (void)p1;
}

static uint32_t s_rhash_frame[8];
static uint64_t s_rhash_val[8];
static uint32_t s_hash_checked;

/* A state hash from this side (remote 0) or the peer (1): compare with the other side's recent ones. */
/* The states that were hashed last, kept so a difference can be written out (netplay_desync_<frame>.bin, the same
 * layout as MVC2_NET_DUMP: compare the files of the two PCs with a byte diff). */
static uint8_t *s_hcopy[4];
static uint32_t s_hcopy_frame[4];
static int      s_hcopy_i;
static void hcopy_keep(uint32_t f)
{
    int slot = (int)(f % (uint32_t)NSLOTS);
    if (!s_hcopy[s_hcopy_i]) s_hcopy[s_hcopy_i] = (uint8_t *)malloc(s_state_size);
    if (!s_hcopy[s_hcopy_i]) return;
    memcpy(s_hcopy[s_hcopy_i], s_states[slot], s_state_size);
    s_hcopy_frame[s_hcopy_i] = f;
    s_hcopy_i = (s_hcopy_i + 1) % 4;
}
static void hcopy_write(uint32_t f)
{
    extern const char *mvc2_data_dir(void);
    char path[MAX_PATH];
    int i, k;
    FILE *o;
    for (i = 0; i < 4 && !(s_hcopy[i] && s_hcopy_frame[i] == f); i++) {}
    if (i == 4) return;
    snprintf(path, sizeof path, "%s\\netplay_desync_%06u.bin", mvc2_data_dir(), f);
    if (!(o = fopen(path, "wb"))) return;
    {
        const uint8_t *q = s_hcopy[i];
        for (k = 0; k < s_nranges; k++) {
            uint32_t n = s_ranges[k].hi - s_ranges[k].lo;
            fwrite(&s_ranges[k], sizeof s_ranges[k], 1, o);
            fwrite(q, 1, n, o);
            q += n;
        }
    }
    fclose(o);
    logf_("  this PC's state before frame %u: %s", f, path);
}

static uint32_t s_cmp_last_frame, s_cmp_last_bad, s_cmp_prev_bad, s_diffs;

void mvc2_net_hash_check(uint32_t f, uint64_t h, int remote)
{
    uint32_t *of = remote ? s_hash_frame : s_rhash_frame;
    uint64_t *ov = remote ? s_hash_val : s_rhash_val;
    int i;
    if (remote) {
        if (s_rhash_frame[0] == f) return;
        memmove(s_rhash_frame + 1, s_rhash_frame, sizeof s_rhash_frame[0] * 7);
        memmove(s_rhash_val + 1, s_rhash_val, sizeof s_rhash_val[0] * 7);
        s_rhash_frame[0] = f; s_rhash_val[0] = h;
    }
    for (i = 0; i < 8; i++) {
        if (of[i] != f || !ov[i]) continue;
        if (f > s_cmp_last_frame) {
            s_cmp_prev_bad = s_cmp_last_bad;
            s_cmp_last_frame = f;
            s_cmp_last_bad = ov[i] != h;
        }
        if (ov[i] != h) {
            /* One check that differs can be a load in flight (the PCs finish it at different times); a desync is two
             * checks in a row. */
            if (s_diffs++ < 20) {
                logf_("state before frame %u differs (this PC %016llX, peer %016llX)", f,
                      (unsigned long long)(remote ? ov[i] : h), (unsigned long long)(remote ? h : ov[i]));
                hcopy_write(f);
                desync_ring_write();
            }
            if (!s_desync && s_cmp_last_bad && s_cmp_prev_bad) {
                s_desync = f;
                note("Netplay: out of sync at frame %u (see netplay.log)", f);
                logf_("DESYNC: the states differ at two checks in a row, the last before frame %u", f);
            }
        } else if (f > s_hash_checked) {
            s_hash_checked = f;
            if (f % 600 == 0) logf_("state before frame %u matches the peer (%016llX)", f, (unsigned long long)h);
        }
    }
}

static void hash_note(uint32_t f, uint64_t h)
{
    memmove(s_hash_frame + 1, s_hash_frame, sizeof s_hash_frame[0] * 7);
    memmove(s_hash_val + 1, s_hash_val, sizeof s_hash_val[0] * 7);
    s_hash_frame[0] = f;
    s_hash_val[0] = h;
    { extern void mvc2_room_hash(uint32_t f, uint64_t h); mvc2_room_hash(f, h); }   /* a room's server compares them all */
    mvc2_net_hash_check(f, h, 0);
}

/* Online the state before frame f is wanted again only if the other player's input for it is a guess (a rollback starts at such
 * a frame, never at another), or for the checksum both games compare every 60 frames. Copying it takes a phone about 3 ms. */
static uint32_t s_stats_saved;
static void state_keep(uint32_t f)
{
    if (in_has(1 - s_local_p, f) && f % 60 != s_next_hash % 60) return;
    state_save(f);
    s_stats_saved++;
}

static double s_walk_t0;                      /* when the two games connected */
static void net_frame(void)
{
    uint32_t f;
    DWORD t0;
    static double frame_start;                /* when the last frame ran, if nothing held this one since */
    double prev = frame_start;
    int again = 0;
    uint32_t rbf = 0;
    frame_start = 0;
    net_flush();
    net_poll();
    if (!s_connected) {                       /* waiting for the other player: the game does not advance */
        static DWORD last;
        if (GetTickCount() - last > 250) {
            last = GetTickCount();
            if (!s_is_host && !s_lob_relay_only) net_send(P_HELLO);
            lob_tick();
        }
        wait_vblank();
        return;
    }
    if (!s_walk_t0) s_walk_t0 = now_ms();
    /* The match is decided and reported (mvc2_room.c): nothing depends on the other game any more. When the room covers
     * this one, or the other has been silent for half a second (it closed, or the server's relay ended with the match),
     * this game goes on by itself. It used to wait here 15 s for the other: the finish stood still, and no frame ran, so
     * the pads were not read and X on the winner's screen did nothing. */
    {
        extern int mvc2_room_match_done(void);        /* 1 the result is sent, 2 the room covers this game */
        int over = mvc2_room_match_done();
        if (over == 2 || (over && s_last_rx && GetTickCount() - s_last_rx > 500)) {
            logf_("the match is over: this game goes on by itself from frame %u", s_frame);
            s_mode = M_OFF;
            run_one(0, s_frame);
            return;
        }
    }
    /* The other player is gone: the game goes on offline, with this PC's pads as they are. */
    if (s_last_rx && GetTickCount() - s_last_rx > 15000) {
        logf_("no packets from the peer for 15 s at frame %u: netplay ended, playing offline", s_frame);
        note("Netplay: connection lost, playing offline");
        s_lost = 1;
        s_mode = M_OFF;
        run_one(0, s_frame);
        return;
    }
    s_walk = walk_now();
    if (s_walk) {                             /* the walk, fast: only the peer's inputs hold it back */
        static DWORD sent;
        if (!in_has(1 - s_local_p, s_frame)) {
            s_stats_stall++;
            if (GetTickCount() - sent >= 8) { sent = GetTickCount(); net_send(P_INPUT); }
            Sleep(1);
            return;
        }
        walk_pace();
    } else
    /* Too far ahead of the peer: hold this frame. Also slow down a little when ahead on average. */
    if (s_frame >= s_remote_confirmed + (uint32_t)s_maxrb ||
        ((int32_t)(s_frame - s_remote_frame) - s_remote_adv >= 2 && (s_frame % 6) == 0)) {
        s_stats_stall++;
        quality_held();
        net_send(P_INPUT);
        wait_vblank();
        return;
    }
    /* Around loading the game runs in lockstep: a frame waits for the peer's real input instead of a prediction. */
    if (!safe_now(s_frame) && !in_has(1 - s_local_p, s_frame) && s_rollback_from >= s_frame) {
        s_stats_stall++;
        net_send(P_INPUT);
        wait_vblank();
        return;
    }
    t0 = GetTickCount();
    if (s_rollback_from < s_frame) {
        uint32_t from = s_rollback_from;
        if (s_frame - from > (uint32_t)s_maxrb || !state_load(from)) {
            logf_("cannot roll back to frame %u from %u", from, s_frame);
        } else {
            static uint32_t across;
            if (loads_between(from, s_frame) && across++ < 20)
                logf_("rollback from %u to %u crosses a frame that loaded a file", s_frame, from);
            s_stats_rb++;
            again = 1;
            s_stats_rbframes += rbf = s_frame - from;
            for (f = from; f < s_frame; f++) {
                if (f != from) state_keep(f);
                set_frame_inputs(f);
                run_one(1, f);
            }
        }
    }
    s_rollback_from = 0xFFFFFFFFu;
    /* Desync check: the state before a frame whose earlier inputs are all known on both sides. */
    while (s_remote_confirmed >= s_next_hash && s_frame > s_next_hash) {
        f = s_next_hash;
        s_next_hash += 60;
        if (s_frame - f < (uint32_t)NSLOTS) {
            uint64_t h = state_hash(f);
            if (h) { hcopy_keep(f); hash_note(f, h); }
        }
    }
    state_keep(s_frame);
    {
        static DWORD last_note;
        if (GetTickCount() - last_note > 2000 && !s_desync) {
            last_note = GetTickCount();
            note("Netplay: player %d, ping %u ms, delay %d%s", s_local_p + 1, s_rtt, net_delay_now(), s_delay_auto ? " (auto)" : "");
        }
    }
    if (!s_walk) {   /* this PC's own speed, for the picture (mvc2_overlay.c): not a wait, a load or frames run again */
        extern void mvc2_auto_frame(double ms);
        double t = now_ms();
        if (prev > 0 && !again && s_frame - s_last_load >= LOAD_QUIET && s_frame > AUTO_VS_END) mvc2_auto_frame(t - prev);
        frame_start = again ? 0 : t;
    }
    quality_frame(again, rbf);
    auto_delay_tick();
    s_capture = 1;
    set_frame_inputs(s_frame);                /* local input of this frame was captured s_delay frames ago */
    run_one(0, s_frame);
    s_capture = 0;
    s_frame++;
    if (s_frame > s_delay && in_has(1 - s_local_p, s_frame - 1) && s_used[(s_frame - 1) % RING] == s_in[1 - s_local_p][(s_frame - 1) % RING])
        dump_state(s_frame - 1);            /* only frames that ran with the real remote input */
    if (!s_walk || s_frame % 4 == 0) net_send(P_INPUT);
    if (s_auto_vs && (s_frame == WALK_FAST_END || s_frame == AUTO_VS_END))
        logf_("walk: frame %u %.1f s after connecting", s_frame, (now_ms() - s_walk_t0) / 1000.0);
    if (s_frame % 600 == 0)
        logf_("frame %u: remote confirmed %u, states saved %u, rollbacks %u (%u frames), stalls %u, last frame %lu ms, read waits %u (%u ms, %u too long)",
              s_frame, s_remote_confirmed, s_stats_saved, s_stats_rb, s_stats_rbframes, s_stats_stall, GetTickCount() - t0, s_lw_waits, s_lw_ms,
              s_lw_timeouts);
    if (s_frame % 600 == 0 && s_snd_dropped)
        logf_("  sound commands: %u sent, %u repeats of re-run frames dropped", s_snd_sent, s_snd_dropped);
}

static uint32_t s_st_checked, s_st_skipped, s_st_bad, s_st_badnp;
static double   s_st_ms_sum, s_st_ms_max;  /* time to load and re-run the n frames */
/* The game's loader channels (sub_000196F0, stepped once a frame by sub_0001A010) start an asynchronous read and then
 * poll its status (sub_001FEBE0: the request's byte +1, 2 while the read is in flight) once a frame. The loader thread
 * sets that byte in real time, so two PCs could see a read finish on different frames: in bot vs bot netplay tests the
 * load after a match then ran a frame apart on the two PCs and the sessions desynced. In a netplay session a poll that
 * finds the read in flight now waits for it (bounded), so every PC sees it finish at its first poll
 * (MVC2_NET_READWAIT=0: not). Only the game's thread waits. Called from the top of the generated sub_001FEBE0
 * (scripts/patch_gen.ps1). The same byte read through sub_001FF5D0 (sound layer, file library) is not waited for: the
 * game thread polls a request there that stays in flight for seconds (a stream), so waiting stalled every frame. */
static int s_readwait = 1;
void mvc2_net_read_poll(uint32_t req)
{
    DWORD t0;
    if (!s_readwait || (s_mode != M_NET && s_mode != M_WATCH) || !req || (int8_t)GP(req + 1)[0] != 2 || GetCurrentThreadId() != s_main_tid) return;
    t0 = GetTickCount();
    while ((int8_t)GP(req + 1)[0] == 2 && GetTickCount() - t0 < 3000) Sleep(1);
    s_lw_waits++;
    s_lw_ms += GetTickCount() - t0;
    if ((int8_t)GP(req + 1)[0] == 2 && s_lw_timeouts++ < 10) logf_("frame %u: a read was still in flight after 3 s", s_frame);
}

/* Before it reads a sound bank, the game waits until its music player (ADX, 0x5C9B1C) is not preparing a track
 * (sub_001E7540: the status is not 1 or 2), for the disc drive's sake: once a frame in the loader's sound channel
 * (sub_000196F0), in a loop in the loads the game waits for (sub_00019480). The player prepares on its own thread, in real
 * time, so the bank's load, and all that is queued behind it, fell on another frame from PC to PC: 1 to 14 frames in the
 * boot and at the character select. No test game went out of step by it, but nothing should run by the clock here. In a
 * session it is always ready: the game reads banks while music plays anyway. Called from the top of the generated sub_001E7540 (scripts/patch_gen.ps1); -1: the game's own check.
 * MVC2_NET_MUSICWAIT (tests): 0 the game's own check, late:<n> the same with up to n polls more. */
int mvc2_net_music_ready(void)
{
    static int mode = -1;
    static uint32_t late, left, rnd;
    if ((s_mode != M_NET && s_mode != M_WATCH) || GetCurrentThreadId() != s_main_tid) return -1;
    if (mode < 0) {
        const char *v = getenv("MVC2_NET_MUSICWAIT");
        mode = !v ? 1 : 0;
        if (v && !strncmp(v, "late:", 5)) late = (uint32_t)atoi(v + 5);
        rnd = GetCurrentProcessId() * 2654435761u | 1u;
    }
    if (mode) return 1;
    if (late) {
        if (!left) { rnd = rnd * 1664525u + 1013904223u; left = 1 + (rnd >> 8) % late; }
        if (--left) return 0;
    }
    return -1;
}

/* MODE SELECT (Normal or Easy), a player's last step on the select screen: not asked in a session, both are Normal. From
 * the step before it (sub_00170B10, scripts/patch_gen.ps1), which then ends the player's selection as it does in the
 * modes without the question. The choice is in the match settings, 0x6555E0 + 0x10A, u16 per player: 1 Normal, 0 Easy. */
int mvc2_net_mode_normal(uint32_t sel)
{
    if (s_mode != M_NET && s_mode != M_WATCH) return 0;
    *(uint16_t *)GP(0x006556EAu + 2u * (GP(sel + 0x540u)[0] & 1u)) = 1;
    return 1;
}

/* A team of three different characters: the game's own rule, which it drops once everything is unlocked (sub_0016E2B0,
 * sub_0016FD40, scripts/patch_gen.ps1). Kept in a session, for each player's own team; both may have the same one. */
int mvc2_net_no_repeats(void)               /* MVC2_NET_REPEATS=1 (tests): repeats allowed */
{
    return (s_mode == M_NET || s_mode == M_WATCH) && !getenv("MVC2_NET_REPEATS");
}

/* The save screens' timer (sub_001EC470, scripts/patch_gen.ps1): in a session the time is the frame's, 60 a second. By
 * the clock, the boot's 3.2 s save message ended on another frame on a PC that ran slower or faster than real time, and
 * the presses of the walk to the character select then landed in another menu. */
int mvc2_net_ticks(uint32_t *ms)
{
    if ((s_mode != M_NET && s_mode != M_WATCH) || GetCurrentThreadId() != s_main_tid) return 0;
    *ms = (uint32_t)((uint64_t)s_run_frame * 1000u / 60u) + 1000u;
    return 1;
}

static int loads_between(uint32_t a, uint32_t b)   /* any loading frame in [a, b) */
{
    for (; a < b; a++) if (s_loaded[a % RING]) return 1;
    return 0;
}

static void synctest_frame(void)
{
    uint32_t n = (uint32_t)s_synctest_n, f, target;
    state_save(s_frame);
    s_capture = 1;
    run_one(0, s_frame);                       /* the pad hook records this frame's inputs */
    s_capture = 0;
    s_frame++;
    if (s_frame <= n + 1) return;
    /* Remember the state the frame produced, go back n frames, run them again, compare. */
    state_save(s_frame);
    target = s_frame;
    if (!all_safe(target - n, target) || loads_between(target - n, target)) {
        s_st_skipped++;
        if (s_frame % 600 == 0)
            logf_("synctest frame %u: checked %u, skipped %u (not in a match or loading), mismatches %u exact / %u ignoring pointers",
                  s_frame, s_st_checked, s_st_skipped, s_st_bad, s_st_badnp);
        return;
    }
    s_st_checked++;
    {
        uint64_t want = state_hash(target);
        uint8_t *keep = s_states[target % (uint32_t)NSLOTS];
        static uint8_t *copy;
        if (!copy) copy = (uint8_t *)VirtualAlloc(NULL, s_state_size, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
        memcpy(copy, keep, s_state_size);
        LARGE_INTEGER t0, t1, qf;
        double ms;
        QueryPerformanceCounter(&t0);
        if (!state_load(target - n)) { logf_("synctest: no state for frame %u", target - n); return; }
        for (f = target - n; f < target; f++) {
            s_cur_in[0] = s_in[0][f % RING];
            s_cur_in[1] = s_in[1][f % RING];
            if (f != target - n) state_save(f);
            run_one(1, f);
        }
        QueryPerformanceCounter(&t1);
        QueryPerformanceFrequency(&qf);
        ms = (double)(t1.QuadPart - t0.QuadPart) * 1000.0 / (double)qf.QuadPart;
        s_st_ms_sum += ms;
        if (ms > s_st_ms_max) s_st_ms_max = ms;
        if (!state_equal_live(copy) || rng_get() != s_rng[target % (uint32_t)NSLOTS]) {
            if (rng_get() != s_rng[target % (uint32_t)NSLOTS])
                logf_("  rand seed differs: was %08X now %08X", s_rng[target % (uint32_t)NSLOTS], rng_get());
            static int reported;
            uint64_t h1 = hash_live_np(), h2 = hash_packed_np(copy) ^ s_rng[target % (uint32_t)NSLOTS];
            s_st_bad++;
            if (h1 != h2) s_st_badnp++;
            if (reported++ < 12 || (h1 != h2 && reported < 40)) {
                logf_("SYNCTEST mismatch after re-running frames %u..%u (game frame counter %u)", target - n, target - 1,
                      G32(GAME_FRAMES));
                state_diff_live(target, copy);
            }
        }
        (void)want;
        state_save(target);
    }
    if (s_frame % 600 == 0) {
        logf_("synctest frame %u: checked %u, skipped %u (not in a match or loading), mismatches %u exact / %u ignoring pointers",
              s_frame, s_st_checked, s_st_skipped, s_st_bad, s_st_badnp);
        logf_("  sound commands: %u sent, %u repeats of re-run frames dropped", s_snd_sent, s_snd_dropped);
        if (s_st_checked)
            logf_("  rollback of %u frames: %.2f ms on average, %.2f ms at most; per rollback %.2f ms GPU drain, "
                  "%.2f ms per re-run frame", n, s_st_ms_sum / s_st_checked, s_st_ms_max, s_drain_ms / s_st_checked,
                  s_fast_frames ? s_fast_ms / s_fast_frames : 0.0);
    }
}

/* MVC2_NET_DUMP=<dir>, MVC2_NET_DUMP_EVERY=<n>: the live state after every n-th frame, for comparing two runs. */
static const char *s_dump_dir;
static uint32_t    s_dump_every = 600;
/* MVC2_NET_DESYNC_RING=<n> with MVC2_NET_DUMP: the states of the last n frames that ran with the real remote input
 * are kept in memory and written to the dump folder when the first check against the peer differs (desync_ring_write),
 * so the two PCs' files show the first frame that differs. Tests only: n * the state size of memory. */
static uint32_t  s_ring_n, *s_ring_frame;
static uint8_t **s_ring_buf;
static size_t    s_ring_size;
static void desync_ring_keep(uint32_t f)
{
    uint8_t *d;
    int i;
    if (!s_ring_n) return;
    if (!s_ring_size) {
        for (i = 0; i < s_nranges; i++) s_ring_size += sizeof s_ranges[i] + (s_ranges[i].hi - s_ranges[i].lo);
        s_ring_buf = (uint8_t **)calloc(s_ring_n, sizeof *s_ring_buf);
        s_ring_frame = (uint32_t *)calloc(s_ring_n, sizeof *s_ring_frame);
        if (!s_ring_buf || !s_ring_frame) { s_ring_n = 0; return; }
    }
    if (!s_ring_buf[f % s_ring_n] && (s_ring_buf[f % s_ring_n] = (uint8_t *)malloc(s_ring_size)) == NULL) return;
    d = s_ring_buf[f % s_ring_n];
    for (i = 0; i < s_nranges; i++) {
        memcpy(d, &s_ranges[i], sizeof s_ranges[i]); d += sizeof s_ranges[i];
        memcpy(d, GP(s_ranges[i].lo), s_ranges[i].hi - s_ranges[i].lo); d += s_ranges[i].hi - s_ranges[i].lo;
    }
    s_ring_frame[f % s_ring_n] = f + 1;       /* +1: 0 is an empty slot */
}
static void desync_ring_write(void)
{
    static int done;
    char path[MAX_PATH];
    uint32_t k;
    if (!s_ring_n || done || !s_dump_dir) return;
    done = 1;
    for (k = 0; k < s_ring_n; k++) {
        FILE *o;
        if (!s_ring_frame[k] || !s_ring_buf[k]) continue;
        snprintf(path, sizeof path, "%s\\state_%06u.bin", s_dump_dir, s_ring_frame[k] - 1);
        if ((o = fopen(path, "wb")) == NULL) continue;
        fwrite(s_ring_buf[k], 1, s_ring_size, o);
        fclose(o);
    }
    logf_("desync ring: the states of the last %u confirmed frames are in %s", s_ring_n, s_dump_dir);
}

/* MVC2_NET_TRACE=<file>: every dword of the state that changed, frame by frame (only frames that ran with both real
 * inputs), so two runs of a match can be compared to the first frame and address that differ. Tests only. The file:
 * "MVTR", then per frame: frame, in0, in1, rand seed, file operations so far, read waits so far, n, n * (address, value). */
static void trace_state(uint32_t f)
{
    static FILE *o;
    static int tried;
    static uint8_t *old;
    static uint32_t *out;
    uint32_t n = 0, head[7];
    size_t off = 0;
    int i;
    if (!tried) {
        const char *v = getenv("MVC2_NET_TRACE");
        tried = 1;
        if (v && (old = (uint8_t *)calloc(1, s_state_size)) != NULL && (out = (uint32_t *)malloc(s_state_size * 2)) != NULL &&
            (o = fopen(v, "wb")) != NULL) { setvbuf(o, NULL, _IOFBF, 1 << 20); fwrite("MVTR", 1, 4, o); }
    }
    if (!o) return;
    for (i = 0; i < s_nranges; i++) {
        uint32_t a = s_ranges[i].lo, k, m;
        for (; a < s_ranges[i].hi; a += m, off += m) {
            m = s_ranges[i].hi - a > 256 ? 256 : s_ranges[i].hi - a;
            if (!memcmp(old + off, GP(a), m)) continue;
            for (k = 0; k < m; k += 4)
                if (memcmp(old + off + k, GP(a + k), 4)) { out[n * 2] = a + k; out[n * 2 + 1] = G32(a + k); n++; }
            memcpy(old + off, GP(a), m);
        }
    }
    head[0] = f; head[1] = s_cur_in[0]; head[2] = s_cur_in[1]; head[3] = rng_get();
    head[4] = (uint32_t)xbox_file_ops_all; head[5] = s_lw_waits; head[6] = n;
    fwrite(head, 4, 7, o);
    fwrite(out, 8, n, o);
    if (f % 60 == 0) fflush(o);
}

static void dump_state(uint32_t f)
{
    char path[MAX_PATH];
    FILE *o;
    int i;
    trace_state(f);
    desync_ring_keep(f);
    if (!s_dump_dir || f % s_dump_every || s_ring_n) return;
    snprintf(path, sizeof path, "%s\\state_%06u.bin", s_dump_dir, f);
    if ((o = fopen(path, "wb")) == NULL) return;
    for (i = 0; i < s_nranges; i++) {
        fwrite(&s_ranges[i], sizeof s_ranges[i], 1, o);
        fwrite(GP(s_ranges[i].lo), 1, s_ranges[i].hi - s_ranges[i].lo, o);
    }
    fclose(o);
}

/* ---- probe: experiments from one moment of a replay (MVC2_PROBE=<file>, with MVC2_NET_PLAY) -------------------------
 * When the replay reaches the frame named by "at", the state is kept; each "exp" line then starts from it, plays its
 * inputs for its frames without drawing, and appends what the "watch" ranges hold after every frame to the "out" file.
 * The game's own CPU player does the same in every experiment, so a difference between two comes from their inputs.
 * The process ends after the last one. File:
 *   at 5150
 *   out C:\path\probe.bin
 *   watch 5FA2C0 2280            (guest address and length, hex; up to 8)
 *   exp 60 0-6:10                (frames, then segments a-b:HEX of player 1's input; p2:a-b:HEX for player 2;
 *                                 @ADDR=HEX writes bytes when the experiment starts, e.g. a fighter's position)
 *   atmatch 300                  (instead of "at": that many frames after a match starts, game mode 7)
 *   poke 4440 5FA808 0C          (before replay frame 4440 runs, write bytes (hex) at a guest address; up to 64)
 * With no "exp" the replay just carries on (pokes only). While replaying, the window title shows the frame.
 * probe.bin: "MVPB", watch count, (address, length) per watch, then per frame: experiment, frame, the watched bytes. */
typedef struct {
    uint32_t len; int nseg, nset;
    struct { int p; uint32_t a, b, v; } seg[128];
    struct { uint32_t addr, n; uint8_t b[8]; } set[8];   /* "@ADDR=HEX" tokens: written when the experiment starts */
} ProbeExp;
static uint32_t s_probe_at = 0xFFFFFFFFu;
static char     s_probe_out[MAX_PATH];
static uint32_t s_probe_wlo[8], s_probe_wn[8];
static int      s_probe_nw;
static ProbeExp *s_probe_exp;
static int      s_probe_atmatch = -1, s_probe_npoke;
static struct { uint32_t frame, addr, n; uint8_t b[16]; } s_probe_poke[64];

static void probe_load_file(const char *path)
{
    FILE *fi = fopen(path, "r");
    char line[4096];
    if (!fi) { logf_("probe: cannot read %s", path); return; }
    s_probe_exp = (ProbeExp *)calloc(4096, sizeof *s_probe_exp);
    while (fgets(line, sizeof line, fi)) {
        char *t = strtok(line, " \t\r\n");
        if (!t || t[0] == '#') continue;
        if (!strcmp(t, "at")) s_probe_at = (uint32_t)strtoul(strtok(NULL, " \t\r\n"), NULL, 10);
        else if (!strcmp(t, "atmatch")) s_probe_atmatch = atoi(strtok(NULL, " \t\r\n"));
        else if (!strcmp(t, "poke") && s_probe_npoke < 64) {
            char *h;
            s_probe_poke[s_probe_npoke].frame = (uint32_t)strtoul(strtok(NULL, " \t\r\n"), NULL, 10);
            s_probe_poke[s_probe_npoke].addr = strtoul(strtok(NULL, " \t\r\n"), NULL, 16);
            h = strtok(NULL, " \t\r\n");
            while (h && h[0] && h[1] && s_probe_poke[s_probe_npoke].n < 16) {
                char two[3] = { h[0], h[1], 0 };
                s_probe_poke[s_probe_npoke].b[s_probe_poke[s_probe_npoke].n++] = (uint8_t)strtoul(two, NULL, 16);
                h += 2;
            }
            s_probe_npoke++;
        }
        else if (!strcmp(t, "out")) snprintf(s_probe_out, sizeof s_probe_out, "%s", strtok(NULL, "\r\n"));
        else if (!strcmp(t, "watch") && s_probe_nw < 8) {
            s_probe_wlo[s_probe_nw] = strtoul(strtok(NULL, " \t\r\n"), NULL, 16);
            s_probe_wn[s_probe_nw] = strtoul(strtok(NULL, " \t\r\n"), NULL, 16);
            s_probe_nw++;
        } else if (!strcmp(t, "exp") && s_probe_exp && s_probe_nexp < 4096) {
            ProbeExp *e = &s_probe_exp[s_probe_nexp++];
            e->len = (uint32_t)strtoul(strtok(NULL, " \t\r\n"), NULL, 10);
            while ((t = strtok(NULL, " \t\r\n")) != NULL && e->nseg < 128) {
                int pl = 0;
                if (t[0] == '@') {
                    char *h = strchr(t, '=');
                    if (h && e->nset < 8) {
                        e->set[e->nset].addr = strtoul(t + 1, NULL, 16);
                        for (h++; h[0] && h[1] && e->set[e->nset].n < 8; h += 2) {
                            char two[3] = { h[0], h[1], 0 };
                            e->set[e->nset].b[e->set[e->nset].n++] = (uint8_t)strtoul(two, NULL, 16);
                        }
                        e->nset++;
                    }
                    continue;
                }
                if (!strncmp(t, "p2:", 3)) { pl = 1; t += 3; }
                e->seg[e->nseg].p = pl;
                e->seg[e->nseg].a = (uint32_t)strtoul(t, &t, 10);
                e->seg[e->nseg].b = (uint32_t)strtoul(t + 1, &t, 10);
                e->seg[e->nseg].v = (uint32_t)strtoul(t + 1, NULL, 16);
                e->nseg++;
            }
        }
    }
    fclose(fi);
    logf_("probe: at frame %u / %d into the match, %d experiments, %d watches, %d pokes -> %s", s_probe_at, s_probe_atmatch,
          s_probe_nexp, s_probe_nw, s_probe_npoke, s_probe_out);
}

/* Each replay frame (M_PLAY): pokes due, the title, and the start of the experiments. */
static void probe_frame(void)
{
    static uint32_t match_frames;
    int i;
    for (i = 0; i < s_probe_npoke; i++)
        if (s_probe_poke[i].frame == s_frame) {
            memcpy(GP(s_probe_poke[i].addr), s_probe_poke[i].b, s_probe_poke[i].n);
            logf_("probe: poke %08X (%u bytes) at frame %u", s_probe_poke[i].addr, s_probe_poke[i].n, s_frame);
        }
    match_frames = GP(FIGHT_ON)[0] ? match_frames + 1 : 0;   /* a fight is on */
    if (s_probe_atmatch >= 0 && match_frames == (uint32_t)s_probe_atmatch + 1) s_probe_at = s_frame;
    if (s_frame % 10 == 0) note("Replay frame %u, mode %u", s_frame, G32(0x005E9184u));
}

static void probe_run(void)
{
    uint8_t *keep = (uint8_t *)malloc(s_state_size), *d;
    uint32_t rng = rng_get(), hdr[2], e, k;
    FILE *o = fopen(s_probe_out, "wb");
    int i, j;
    double t0 = now_ms();
    if (!keep || !o) { logf_("probe: cannot start (out %s)", s_probe_out); return; }
    for (d = keep, i = 0; i < s_nranges; i++) { size_t n = s_ranges[i].hi - s_ranges[i].lo; memcpy(d, GP(s_ranges[i].lo), n); d += n; }
    s_probing = 1;
    fwrite("MVPB", 1, 4, o);
    fwrite(&s_probe_nw, 4, 1, o);
    for (i = 0; i < s_probe_nw; i++) { fwrite(&s_probe_wlo[i], 4, 1, o); fwrite(&s_probe_wn[i], 4, 1, o); }
    for (e = 0; e < (uint32_t)s_probe_nexp; e++) {
        const ProbeExp *x = &s_probe_exp[e];
        for (d = keep, i = 0; i < s_nranges; i++) { size_t n = s_ranges[i].hi - s_ranges[i].lo; memcpy(GP(s_ranges[i].lo), d, n); d += n; }
        { uint32_t *r = rng_seed(); if (r) *r = rng; }
        for (j = 0; j < x->nset; j++) memcpy(GP(x->set[j].addr), x->set[j].b, x->set[j].n);
        for (k = 0; k < x->len; k++) {
            s_cur_in[0] = s_cur_in[1] = 0;
            for (j = 0; j < x->nseg; j++)
                if (k >= x->seg[j].a && k < x->seg[j].b) s_cur_in[x->seg[j].p] |= x->seg[j].v;
            run_one(1, s_frame + k);
            hdr[0] = e; hdr[1] = k;
            fwrite(hdr, 4, 2, o);
            for (i = 0; i < s_probe_nw; i++) fwrite(GP(s_probe_wlo[i]), 1, s_probe_wn[i], o);
        }
    }
    fclose(o);
    logf_("probe: %d experiments in %.0f ms", s_probe_nexp, now_ms() - t0);
    { extern void mvc2_diag_flush(void); mvc2_diag_flush(); }
    TerminateProcess(GetCurrentProcess(), 0);
}

/* Replaces the main loop's call of the frame function. */
/* ---- lobby: spectators, and the host's inputs for them -------------------------------------------------------- */
/* A spectator's game (M_WATCH) runs the match from the session's first frame with both players' inputs as the host's
 * game confirmed them, about 2 s behind the players: the inputs come in batches through the server, at uneven times,
 * so the game keeps a buffer and plays a little slower when it runs low and a little faster when it has too much
 * (like a video player), instead of stopping each time a batch is late. Far behind (joined mid-match): it catches up
 * fast, without drawing. */
static uint32_t *s_watch;                    /* in0, in1 per frame */
static uint32_t  s_watch_n, s_watch_cap;     /* frames received (all of [0, s_watch_n)) */
static int       s_watch_buffering = 1;
#define WATCH_BUFFER 120                     /* frames held before playing, and the amount it aims to keep */

int mvc2_net_watching(void) { return s_mode == M_WATCH; }
void mvc2_net_watch_info(uint32_t *frame, uint32_t *have) { *frame = s_frame; *have = s_watch_n; }

void mvc2_net_watch_feed(uint32_t first, uint32_t count, const uint8_t *d)
{
    uint32_t i;
    if (first > s_watch_n || first + count <= s_watch_n) return;          /* a gap, or frames it has */
    if (first + count > s_watch_cap) {
        uint32_t cap = s_watch_cap ? s_watch_cap : 65536;
        uint32_t *n;
        while (cap < first + count) cap *= 2;
        if (!(n = (uint32_t *)realloc(s_watch, (size_t)cap * 8))) return;
        s_watch = n;
        s_watch_cap = cap;
    }
    for (i = s_watch_n - first; i < count; i++) memcpy(&s_watch[(size_t)(first + i) * 2], d + (size_t)i * 8, 8);
    s_watch_n = first + count;
}

static void watch_frame(void)
{
    uint32_t behind = s_watch_n - s_frame, runs, r;
    static int walked = 1;                    /* the inputs so far are the walk's: a room with auto_versus */
    s_walk = 0;
    if (s_watch_n <= s_frame) { s_watch_buffering = 1; wait_vblank(); return; }
    if (s_watch_buffering) {
        if (behind < WATCH_BUFFER) { wait_vblank(); return; }
        s_watch_buffering = 0;
    }
    {
        static uint32_t tick;
        tick++;
        static uint32_t most;
        if (!most) { const char *v = getenv("MVC2_NET_WATCH_MAX"); most = v && atoi(v) > 1 ? (uint32_t)atoi(v) : 8; }   /* tests: a slow PC */
        /* Faster than real time only in a fight, away from loading, where the players' games re-run frames too: the
         * menus and loading wait on things that run in real time (the loader, the sound driver), so a spectator that
         * caught up through them at 8 frames a tick came out of the menus differently (another team, or stuck at the
         * title) and played the inputs into a different game. */
        int fast_ok = match_mode() && s_frame - s_last_load >= LOAD_QUIET;
        /* Catching up goes on until it has caught up: the room shows the fight from 400 frames behind on (its ready
         * check). Stopped at 600, a slow tablet, 660 behind after the menus, took most of a match for the rest. */
        static int catching = 1;
        if (behind > 600) catching = 1;
        else if (behind <= 2 * WATCH_BUFFER) catching = 0;
        if (catching && fast_ok) runs = most;                                /* far behind: catch up */
        else if (behind > 600) runs = 1;
        else if (behind < WATCH_BUFFER / 4) runs = tick % 4 ? 1 : 0;         /* running low: 75% speed */
        else if (behind < WATCH_BUFFER / 2) runs = tick % 10 ? 1 : 0;        /* 90% */
        else if (!fast_ok) runs = 1;
        else if (behind > 3 * WATCH_BUFFER) runs = tick % 4 ? 1 : 2;         /* too much: 125% */
        else if (behind > 3 * WATCH_BUFFER / 2) runs = tick % 10 ? 1 : 2;    /* 110% */
        else runs = 1;
    }
    /* The walk to the character select, as fast as the players' games did it (walk_now): one frame at a time, the
     * loader waited for (mvc2_net_read_poll), so it comes out the same. */
    if (walked && s_frame < WALK_FAST_END) {
        walked = s_watch[(size_t)s_frame * 2] == auto_vs_in(0, s_frame) && s_watch[(size_t)s_frame * 2 + 1] == auto_vs_in(1, s_frame);
        if (walked && s_walk_speed > 1 && behind > WATCH_BUFFER / 4 && s_frame - s_last_load >= (uint32_t)s_walk_quiet) {
            s_walk = 1;
            runs = 1;
            walk_pace();
        }
    }
    if (!runs) { wait_vblank(); return; }
    for (r = 0; r < runs && s_frame < s_watch_n; r++) {
        if (s_frame && (s_frame % 60 == 0 || s_frame % s_dump_every == 0)) {
            extern void mvc2_room_hash(uint32_t f, uint64_t h);
            uint64_t h = hash_live_np() | 1;
            if (s_frame % 60 == 0) mvc2_room_hash(s_frame, h);             /* the players send the same at their checks */
            if (s_frame % s_dump_every == 0) logf_("watch: state before frame %u %016llX", s_frame, (unsigned long long)h);
        }
        s_cur_in[0] = s_watch[(size_t)s_frame * 2];
        s_cur_in[1] = s_watch[(size_t)s_frame * 2 + 1];
        pause_rule(s_frame);
        run_one(r + 1 < runs, s_frame);                                    /* the extra ones: not drawn */
        dump_state(s_frame);                                               /* MVC2_NET_DUMP: compare two spectators */
        s_frame++;
    }
    if (s_frame % 600 == 0) logf_("watch frame %u, %u received", s_frame, s_watch_n);
}

/* The host of a lobby match sends every frame whose inputs are final, both players', to the lobby server
 * (mvc2_room.c batches them): never waits for it. */
static uint32_t s_up_next;
static void upload_inputs(void)
{
    extern int mvc2_room_streaming(void);
    extern void mvc2_room_upload(uint32_t first, const uint32_t *in01, uint32_t count);
    uint32_t upto = s_frame < s_remote_confirmed ? s_frame : s_remote_confirmed, f;
    uint32_t buf[2 * 64];
    if (!s_is_host || !mvc2_room_streaming()) return;
    if (upto > s_local_next) upto = s_local_next;
    while (s_up_next < upto) {
        uint32_t n = 0;
        for (f = s_up_next; f < upto && n < 64; f++, n++) {
            if (!in_has(0, f) || !in_has(1, f)) { logf_("upload: frame %u's inputs are gone from the ring", f); s_up_next = upto; return; }
            buf[n * 2] = s_in[0][f % RING];
            buf[n * 2 + 1] = s_in[1][f % RING];
        }
        mvc2_room_upload(s_up_next, buf, n);
        s_up_next += n;
    }
}

void mvc2_net_upload_now(void) { upload_inputs(); }

void mvc2_net_run_frame(void)
{
    {   /* the lobby (mvc2_room.c): messages, the match's start and result; once per real frame */
        extern void mvc2_room_frame(void);
        extern void mvc2_music_frame(void);
        mvc2_room_frame();
        mvc2_music_frame();                                 /* the effects level; the music's voice (mvc2_music.c) */
    }
    pause_log();
    if (s_mode == M_NET || s_mode == M_WATCH) s_turns++;
    switch (s_mode) {
    case M_OFF:
        run_one(0, s_frame);
        return;
    case M_RECORD:
        s_capture = 1;
        run_one(0, s_frame);
        s_capture = 0;
        s_row.frame = s_frame; s_row.in0 = s_cur_in[0]; s_row.in1 = s_cur_in[1]; s_row.hash = hash_live_np();
        dump_state(s_frame);
        fwrite(&s_row, sizeof s_row, 1, s_rec);
        if (s_frame % 60 == 0) fflush(s_rec);
        s_frame++;
        return;
    case M_PLAY:
        probe_frame();
        if (s_frame == s_probe_at && s_probe_nexp) probe_run();
        if (s_row_ok) {
            s_cur_in[0] = s_row.in0; s_cur_in[1] = s_row.in1;
            run_one(0, s_frame);
            dump_state(s_frame);
            {
                uint64_t h = hash_live_np();
                if (s_play_out) {
                    RecRow o = s_row;
                    o.hash = h; o.pad = rng_get();
                    fwrite(&o, sizeof o, 1, s_play_out);
                    if (s_frame % 60 == 0) fflush(s_play_out);
                }
                if (h != s_row.hash && !s_play_mismatch++)
                    logf_("PLAY: first state mismatch after frame %u (game frame counter %u)", s_frame, G32(GAME_FRAMES));
                if (s_frame % 600 == 0) logf_("play frame %u, mismatching frames so far %d", s_frame, s_play_mismatch);
            }
            s_frame++;
            s_row_ok = fread(&s_row, sizeof s_row, 1, s_rec) == 1;
            if (!s_row_ok) {
                logf_("PLAY: end of recording at frame %u, %d mismatching frames", s_frame, s_play_mismatch);
                if (s_play_out) { fclose(s_play_out); s_play_out = NULL; fflush(stderr); _exit(0); }     /* a test run ends here */
            }
        } else {
            s_cur_in[0] = s_cur_in[1] = 0;
            run_one(0, s_frame);
            s_frame++;                              /* past the end: no input, but pokes and probes still count frames */
        }
        return;
    case M_SYNCTEST:
        synctest_frame();
        return;
    case M_NET:
        net_frame();
        upload_inputs();
        return;
    case M_WATCH:
        watch_frame();
        return;
    }
}

/* Command line, for players: --host [port], --join <address>[:port], --delay <frames>, --menu-rollback. Each sets the
 * MVC2_NET* variable it stands for (an explicit variable wins). */
static int  s_env_args;                         /* 1: MVC2_NET came from --host/--join, 2: MVC2_NET_DELAY from --delay */
static char s_save_env[MAX_PATH];               /* RECOMP_SAVE_DIR as this game started ("-" for none): fresh_save moves it */
static int  s_save_env_kept;

static void net_args(void)
{
    int i;
    char buf[300];
    for (i = 1; i < __argc; i++) {
        const char *a = __argv[i], *n = i + 1 < __argc ? __argv[i + 1] : NULL;
        if (!_stricmp(a, "--host")) {
            snprintf(buf, sizeof buf, "host:%s", n && isdigit((unsigned char)n[0]) ? n : "7000");
            if (n && isdigit((unsigned char)n[0])) i++;
            if (!getenv("MVC2_NET")) { _putenv_s("MVC2_NET", buf); s_env_args |= 1; }
        } else if (!_stricmp(a, "--join") && n) {
            snprintf(buf, sizeof buf, "join:%s%s", n, strchr(n, ':') ? "" : ":7000");
            i++;
            if (!getenv("MVC2_NET")) { _putenv_s("MVC2_NET", buf); s_env_args |= 1; }
        } else if (!_stricmp(a, "--delay") && n) {
            i++;
            if (!getenv("MVC2_NET_DELAY")) { _putenv_s("MVC2_NET_DELAY", n); s_env_args |= 2; }
        } else if (!_stricmp(a, "--menu-rollback")) {
            if (!getenv("MVC2_NET_MENURB")) _putenv_s("MVC2_NET_MENURB", "1");
        }
    }
}

/* Before this game starts another (the F1 menu's DIRECT): what this one set for itself from its own switches must not
 * reach the next one. MVC2_NET would win over the new game's switches, and RECOMP_SAVE_DIR would keep it on the session's
 * empty save instead of the player's own. */
void mvc2_net_env_reset(void)
{
    if (s_env_args & 1) SetEnvironmentVariableA("MVC2_NET", NULL);
    if (s_env_args & 2) SetEnvironmentVariableA("MVC2_NET_DELAY", NULL);
    if (s_save_env_kept) SetEnvironmentVariableA("RECOMP_SAVE_DIR", strcmp(s_save_env, "-") ? s_save_env : NULL);
}

/* Every PC of a session, spectators too, starts from the same, empty save: options and progress come from the save, and a
 * difference would put the games out of step from the first menu. The player's own save is not touched. */
static void fresh_save(void)
{
    extern const char *mvc2_data_dir(void);
    char sd[MAX_PATH + 2];
#ifdef _WIN32
    SHFILEOPSTRUCTA op;
#endif
    if (!s_save_env_kept) {
        const char *v = getenv("RECOMP_SAVE_DIR");
        snprintf(s_save_env, sizeof s_save_env, "%s", v ? v : "-");
        s_save_env_kept = 1;
    }
    memset(sd, 0, sizeof sd);
    snprintf(sd, MAX_PATH, "%s\\netplay_save", mvc2_data_dir());
#ifdef _WIN32
    memset(&op, 0, sizeof op);
    op.wFunc = FO_DELETE; op.pFrom = sd; op.fFlags = FOF_NO_UI;
    if (GetFileAttributesA(sd) != INVALID_FILE_ATTRIBUTES) SHFileOperationA(&op);
#else
    port_rmtree(sd);
#endif
    CreateDirectoryA(sd, NULL);
    _putenv_s("RECOMP_SAVE_DIR", sd);
}

void mvc2_net_init(void)
{
    const char *v;
    char path[MAX_PATH];
    extern const char *mvc2_data_dir(void);
    net_args();
    {   /* the player's choice in config.exe or the F1 menu, [netplay] delay: frames, or auto (the default: from the
           ping, starting at 2); --delay wins */
        char ini[MAX_PATH], d[16];
        snprintf(ini, sizeof ini, "%s\\settings.ini", mvc2_data_dir());
        GetPrivateProfileStringA("netplay", "delay", "auto", d, sizeof d, ini);
        s_delay_auto = !(d[0] >= '0' && d[0] <= '9');
        s_delay = s_delay_auto ? 2 : atoi(d);
    }
    if ((v = getenv("MVC2_NET_DELAY")) != NULL) { s_delay = atoi(v); s_delay_auto = 0; }
    if ((v = getenv("MVC2_NET_MAXRB")) != NULL) s_maxrb = atoi(v);
    if (s_delay < 0) s_delay = 0;
    if (s_delay > 10) s_delay = 10;
    s_first_delay = s_delay;
    if (s_maxrb < 1) s_maxrb = 1;
    if (s_maxrb > MAX_RB) s_maxrb = MAX_RB;
    s_turbo = getenv("MVC2_NET_TURBO") != NULL;
    if ((v = getenv("MVC2_NET_WALK")) != NULL) s_walk_speed = atoi(v);
    if (getenv("MVC2_NET_AUTOVS")) s_auto_vs = 1;          /* tests: a direct match walks to the character select too */
    if ((v = getenv("MVC2_NET_WALK_QUIET")) != NULL) s_walk_quiet = atoi(v);
    s_menu_rb = getenv("MVC2_NET_MENURB") != NULL;
    s_bot_net = getenv("MVC2_BOT_NET") && atoi(getenv("MVC2_BOT_NET"));
    if (getenv("MVC2_NET_READWAIT")) s_readwait = atoi(getenv("MVC2_NET_READWAIT"));
    if ((v = getenv("MVC2_NET_FUZZ")) != NULL) s_fuzz = (uint32_t)atoi(v) | 1u;
    if ((v = getenv("MVC2_NET_FEED")) != NULL) {
        FILE *fi = fopen(v, "rb");
        RecRow r;
        if (fi) {
            s_feed = (uint32_t *)calloc(1u << 20, sizeof *s_feed);
            s_feed1 = (uint32_t *)calloc(1u << 20, sizeof *s_feed1);
            while (s_feed && s_feed1 && fread(&r, sizeof r, 1, fi) == 1 && r.frame < (1u << 20)) {
                s_feed1[r.frame] = r.in1;
                s_feed[r.frame] = getenv("MVC2_NET") && !strncmp(getenv("MVC2_NET"), "join", 4) ? r.in1 : r.in0;
                if (r.frame + 1 > s_feed_n) s_feed_n = r.frame + 1;
            }
            fclose(fi);
        }
    }
    if ((v = getenv("MVC2_NET_SIMLAG")) != NULL) { s_simlag = atoi(v); if (strchr(v, ':')) s_simjit = atoi(strchr(v, ':') + 1); }
    if ((v = getenv("MVC2_NET_SIMSLOW")) != NULL) s_simslow = atoi(v);
    if ((v = getenv("MVC2_NET_SIMLOSS")) != NULL) s_simloss = atoi(v);
    s_draw_resim = getenv("MVC2_NET_DRAWRESIM") != NULL;
    s_dump_dir = getenv("MVC2_NET_DUMP");
    if ((v = getenv("MVC2_NET_DUMP_EVERY")) != NULL && atoi(v) > 0) s_dump_every = (uint32_t)atoi(v);
    if ((v = getenv("MVC2_NET_DESYNC_RING")) != NULL && atoi(v) > 0) s_ring_n = (uint32_t)atoi(v);
    if (s_dump_dir) {                         /* the folder and any missing parents */
        char d[MAX_PATH], *q;
        snprintf(d, sizeof d, "%s", s_dump_dir);
        for (q = d + 3; *q; q++) if (*q == '\\' || *q == '/') { char c = *q; *q = 0; CreateDirectoryA(d, NULL); *q = c; }
        CreateDirectoryA(d, NULL);
    }
    if ((v = getenv("MVC2_NET_RECORD")) != NULL) {
        s_mode = M_RECORD;
        s_rec = fopen(v, "wb");
        if (!s_rec) { fprintf(stderr, "[NET] cannot write %s\n", v); s_mode = M_OFF; }
    } else if ((v = getenv("MVC2_NET_PLAY")) != NULL) {
        s_mode = M_PLAY;
        if (getenv("MVC2_PROBE")) probe_load_file(getenv("MVC2_PROBE"));
        s_rec = fopen(v, "rb");
        if (!s_rec) { fprintf(stderr, "[NET] cannot read %s\n", v); s_mode = M_OFF; }
        else s_row_ok = fread(&s_row, sizeof s_row, 1, s_rec) == 1;
        if ((v = getenv("MVC2_NET_PLAY_OUT")) != NULL && (s_play_out = fopen(v, "wb")) == NULL) fprintf(stderr, "[NET] cannot write %s\n", v);
    } else if ((v = getenv("MVC2_NET_SYNCTEST")) != NULL) {
        s_mode = M_SYNCTEST;
        s_synctest_n = atoi(v);
        if (s_synctest_n < 1) s_synctest_n = 1;
        if (s_synctest_n > MAX_RB) s_synctest_n = MAX_RB;
        if (s_maxrb < s_synctest_n) s_maxrb = s_synctest_n;
    } else if (getenv("MVC2_NET_WATCH")) {
        s_mode = M_WATCH;
        fresh_save();
        note("Watching");
    } else if ((v = getenv("MVC2_NET")) != NULL) {
        WSADATA w;
        u_long nb = 1;
        struct sockaddr_in me;
        unsigned port = 7000;
        char host[256] = "";
        if (!strncmp(v, "host", 4)) { s_is_host = 1; s_local_p = 0; if (v[4] == ':') port = (unsigned)atoi(v + 5); }
        else if (!strncmp(v, "join:", 5)) {
            const char *c = strrchr(v + 5, ':');
            s_is_host = 0; s_local_p = 1;
            if (c) { size_t n = (size_t)(c - (v + 5)); if (n >= sizeof host) n = sizeof host - 1; memcpy(host, v + 5, n); port = (unsigned)atoi(c + 1); }
            else snprintf(host, sizeof host, "%s", v + 5);
        } else { fprintf(stderr, "[NET] MVC2_NET must be host[:port] or join:<address>:<port>\n"); return; }
        WSAStartup(MAKEWORD(2, 2), &w);
        s_sock = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
        ioctlsocket(s_sock, FIONBIO, &nb);
        memset(&me, 0, sizeof me);
        me.sin_family = AF_INET;
        me.sin_port = htons((u_short)(s_is_host ? port : 0));
        if (bind(s_sock, (struct sockaddr *)&me, sizeof me)) {
            /* Another program has the port. In a room any other will do: the server tells the joiner the one it sees.
             * (Without this the match's game started alone and the other player waited until the match was void.) */
            extern int mvc2_room_match_info(char *server, size_t n, char *token, size_t tn, uint32_t *match);
            char sv[256], tk[40];
            uint32_t mt;
            me.sin_port = 0;
            if (!mvc2_room_match_info(sv, sizeof sv, tk, sizeof tk, &mt) || bind(s_sock, (struct sockaddr *)&me, sizeof me)) {
                fprintf(stderr, "[NET] cannot use UDP port %u\n", port);
                return;
            }
            fprintf(stderr, "[NET] UDP port %u is taken by another program: using a free one\n", port);
        }
        if (!s_is_host) {
            struct addrinfo hints, *res = NULL;
            char ps[16];
            memset(&hints, 0, sizeof hints);
            hints.ai_family = AF_INET; hints.ai_socktype = SOCK_DGRAM;
            snprintf(ps, sizeof ps, "%u", port);
            if (getaddrinfo(host, ps, &hints, &res) || !res) { fprintf(stderr, "[NET] cannot resolve %s\n", host); return; }
            memcpy(&s_peer, res->ai_addr, sizeof s_peer);
            freeaddrinfo(res);
            s_have_peer = 1;
        }
        lob_init();
        s_mode = M_NET;
        fresh_save();
        if (s_is_host) note("Netplay: waiting for player 2 (UDP port %u)", port);
        else note("Netplay: connecting to %s:%u", host, port);
        /* The first s_delay frames of each player are neutral. */
        {
            uint32_t f;
            for (f = 0; f < first_frames(); f++) { in_set(0, f, 0); in_set(1, f, 0); }
        }
        s_remote_confirmed = first_frames();
        s_local_next = first_frames();
    }
    if (s_mode == M_OFF) return;
    snprintf(path, sizeof path, "%s\\netplay.log", mvc2_data_dir());
    s_log = fopen(path, "w");
    if (s_mode == M_SYNCTEST || s_mode == M_NET) state_init();
    else {
        state_init();                          /* the record/play hash covers the same ranges */
    }
    logf_("mode %d, delay %d%s, rollback window %d%s", s_mode, s_delay, s_delay_auto ? " (auto)" : "", s_maxrb, s_turbo ? ", turbo" : "");
}
