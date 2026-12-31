/**
 * Manual function overrides and ICALL diagnostics
 *
 * This file provides:
 *   - recomp_lookup_manual()  : intercept specific Xbox VAs with hand-written code
 *   - recomp_icall_fail_log() : log when an indirect call target can't be resolved
 *   - ICALL trace ring buffer  : globals used by the RECOMP_ICALL macro
 *
 * The recomp pipeline generates an auto-dispatch table (recomp_lookup) that
 * resolves most function addresses. recomp_lookup_manual() is called FIRST,
 * giving you a chance to override any function with a custom implementation.
 *
 * Common reasons to add manual overrides:
 *   - Trace a function to understand call flow (wrap the generated version)
 *   - Fix a function the lifter translated incorrectly
 *   - Stub out a function that crashes (return early, set eax to a safe value)
 *   - Redirect a function to a native implementation (e.g., skip CRT init)
 *   - Intercept D3D/audio calls for custom rendering or sound
 */

#include <stdio.h>
#include <stdint.h>
#include <stddef.h>   /* ptrdiff_t */
#include <stdlib.h>
#include <windows.h>

/* ?????? ICALL trace ring buffer ??????????????????????????????????????????????????????????????????????????????????????????????????? */

/*
 * These globals are written by the RECOMP_ICALL macro (defined in
 * recomp_types.h) every time an indirect call is dispatched. When a
 * crash occurs, the VEH handler or recomp_icall_fail_log() can dump
 * the last 16 call targets to help you trace what happened.
 *
 * The runtime owns them: xbox_kernel defines all three in
 * src/kernel/xbox_memory_layout.c, and recomp_types.h declares them extern.
 * Declare, do not define -- a definition here as well is a duplicate symbol,
 * and a project copied from this template failed to link on all three:
 *
 *   xbox_memory_layout.obj : error LNK2005: g_icall_count already defined
 *                            in recomp_manual.obj
 */
extern volatile uint32_t g_icall_trace[16];
extern volatile uint32_t g_icall_trace_idx;
extern volatile uint64_t g_icall_count;

typedef void (*recomp_func_t)(void);

/* ?????? Register state (defined in xbox_memory_layout.c) ???????????????????????? */

#ifndef RECOMP_REGS_SLOT   /* Android: port/include/recomp_regs.h */
extern __declspec(thread) uint32_t g_eax, g_ecx, g_edx, g_esp, g_esi;
#endif
extern ptrdiff_t g_xbox_mem_offset;

/* ?????? Manual function overrides ????????????????????????????????????????????????????????????????????????????????????????????? */

/*
 * Return a function pointer to override the given Xbox VA, or NULL
 * to fall through to the auto-generated dispatch table.
 *
 * This is called on every indirect call (RECOMP_ICALL) and every
 * direct call through the dispatch table, so keep it fast. A chain
 * of if-statements on uint32_t compiles to a simple comparison
 * sequence; for large override tables, consider a sorted array
 * with binary search.
 *
 * Examples of common override patterns:
 *
 *   // Trace wrapper: log entry/exit around the generated function
 *   extern void sub_00012345(void);
 *   static void traced_sub_00012345(void) {
 *       fprintf(stderr, "[TRACE] sub_00012345 entered, eax=0x%08X\n", g_eax);
 *       sub_00012345();
 *       fprintf(stderr, "[TRACE] sub_00012345 returned, eax=0x%08X\n", g_eax);
 *   }
 *
 *   // Stub: skip a function entirely (return 0 in eax)
 *   static void stub_00067890(void) {
 *       g_eax = 0;
 *   }
 *
 *   // Fix: replace a broken lifted function with correct C
 *   static void fixed_sub_000ABCDE(void) {
 *       // Read arguments from stack/registers per calling convention
 *       uint32_t arg1 = g_ecx;
 *       uint32_t arg2 = MEM32(g_esp + 4);
 *       // ... correct implementation ...
 *       g_eax = result;
 *   }
 */
extern void sub_001FFFF0(void);
static void idle_thread_nospin(void)
{
    volatile uint32_t *flag = (volatile uint32_t *)((uintptr_t)g_xbox_mem_offset + 0x593BC8u);
    while (*flag == 0) Sleep(20);      /* set once, as the game ends */
    sub_001FFFF0();
}

/* ---- D3D KickOff (sub_002893C0): no spin on the one guest core ------------
 *
 * The XDK's KickOff sets bit 16 of NV2A 0x100410 (PFB flush) and spins until
 * it clears, THEN writes DMA_PUT. The generated code spins on the guest core
 * until the toolkit's pushbuffer thread notices; with every guest thread
 * pinned to one host core (RECOMP_GUEST_CPUS=one) that spin was 65% of the
 * guest main thread, ~14 kickoffs per fight frame, each waiting on the pushbuffer
 * thread's polling latency. Here the flush is acknowledged at once by the same
 * routine the pushbuffer thread uses (xbox_Nv2aAckBusyBits), and the pushbuffer
 * thread is woken by an event after DMA_PUT is written.
 * Same memory writes in the same order as the generated function otherwise.
 * OPT-IN via RECOMP_KICK_FAST=1 (60 FPS through menus, but deadlocks at fight load). */
extern void sub_00286960(void);
extern void xbox_Nv2aAckBusyBits(void);
extern void *g_nv2a_kick_event;
extern void *g_nv2a_flush_event;   /* set as the pushbuffer thread clears the PFB flush bit */
#define KM32(a) (*(volatile uint32_t *)((uintptr_t)(uint32_t)(a) + g_xbox_mem_offset))
static void kickoff_fast(void)
{
    uint32_t self = g_ecx;
    uint32_t flags = KM32(self + 8);
    uint32_t put = (flags & 4u) ? KM32(self + 0x358) : KM32(self);
    g_esp -= 4; KM32(g_esp) = self;          /* the original pushes ecx; callees run above it */

    if (!(flags & 0x2000u)) {
        uint32_t regs = KM32(KM32(0x2930F8u) + 0x17C0u);
        volatile uint32_t *fl = &KM32(regs + 0x100410u);
        unsigned n = 0;
        *fl = *fl | 0x10000u;
        /* Clear just the flush bit. Calling xbox_Nv2aAckBusyBits() from a guest
         * thread also clears PCRTC/PMC vblank-pending bits the vblank DPC has not
         * consumed yet, which loses a vblank and stalls the title. */
        InterlockedAnd((volatile LONG *)fl, (LONG)~0x10000u);
        while (*fl & 0x10000u) {
            if (++n > 1000u) SwitchToThread();
            if (n % 200000u == 0) { fprintf(stderr, "[KICK] flush wait stuck n=%u self=%08X regs=%08X flag=%08X\n", n, self, regs, *fl); fflush(stderr); }
        }
        put &= 0xFFFFFFFu;
        KM32(KM32(self + 0x17BC) + 0x40u) = put;
        { extern void mvc2_kick_put(uint32_t, uint32_t); mvc2_kick_put(KM32(self + 0x17BC), put); }
        g_ecx = self; g_edx = put;
        if (g_nv2a_kick_event) SetEvent((HANDLE)g_nv2a_kick_event);
        g_eax = KM32(0x292C50u);
        if (g_eax != 0) {
            do {
                g_esp -= 4; KM32(g_esp) = 0x0028942Du;
                sub_00286960();
            } while (g_eax != 0);
            g_eax = self;
            KM32(self + 8) = KM32(self + 8) | 0x2000u;   /* only when the call loop ran (orig jumps to the ret otherwise) */
        }
    } else {
        uint32_t d = 0x292C40u - 0x40u;
        uint32_t v;
        KM32(self + 0x17BC) = d;
        v = KM32(self) & 0xFFFFFFFu;
        KM32(d + 0x40u) = v;
        KM32(KM32(self + 0x17BC) + 0x44u) = v;
        KM32(KM32(self + 0x30)) = KM32(self + 0x2C) - 2u;
        KM32(self + 0x197C) = KM32(self + 0x2010);
        KM32(self + 0x1FD8) = KM32(self + 0x3C);
        g_edx = KM32(self + 0x3C);
        g_eax = self;
    }
    g_ecx = self;
    g_esp += 8;   /* pop the saved ecx, then ret */
}

/* ---- KickOff's flush wait without a tight spin (sub_002893C0, loc_00289400) ----
 *
 * The generated KickOff sets the PFB flush bit and re-reads it in a bare loop until the pushbuffer thread clears
 * it, which it does when it is done with the previous segment, or when a held flip's vblank has passed (up to a
 * frame). That loop never yields: on a 2-core/4-thread laptop it took the core the guest threads are pinned to
 * (so the title's other threads, audio among them, waited for its quantum to end) and slowed the pushbuffer thread
 * on the other half of the same physical core. Same wait here, called just before the loop (patch_gen.ps1
 * 'mvc2_kick_flush_wait'), so the generated test then finds the bit clear: a few pauses for the usual short
 * acknowledgement, then a yield per pass, so whatever else is ready on this core runs. */
unsigned long long g_kick_wait_ticks;   /* QPC ticks the title spent in this wait (RECOMP_GPU_STATS) */
unsigned g_kick_waits, g_kick_long_waits, g_kick_self_acks;
static volatile uint32_t s_kick_blk, s_kick_put;     /* the last kick */
static void kick_flush_wait(uint32_t regs)
{
    volatile uint32_t *fl = &KM32(regs + 0x100410u);
    unsigned n = 0;
    LARGE_INTEGER a, b;
    static int spin = -1;
    static int yield = -1;
    if (spin < 0) spin = getenv("RECOMP_KICK_SPIN") != NULL;   /* the old bare loop, to compare */
    if (yield < 0) yield = getenv("MVC2_KICK_YIELD") != NULL;  /* the yielding loop before 1.1.0, to compare */
    if (spin || !(*fl & 0x10000u)) return;
    /* Not waited for at all on Linux and Android: on the console the flush never waits for the drawing either, and D3D has
     * its own fences for memory it uses again. Waking the pushbuffer thread and being woken by it is half a millisecond on
     * a phone, a dozen times a frame: a fight ran at 40 frames a second with the wait and at 57 without. The pictures drawn
     * are the same (MVC2_DRAW_HASH in port/src/render_gpu.c, against a run with RECOMP_FLIP_DRAIN=2).
     * It needs RECOMP_FENCE_EXEC: without it a fence passed before its commands were kicked, and one fight frame in a
     * hundred showed a sprite page the game had already written again.
     * MVC2_KICK_ACK=0: wait (Windows, as released); 1: only while something is left to draw; 2: never. With a flip held
     * for its vblank the wait is what holds the title, so it stays. */
    {
        static int ack = -1;
        if (ack < 0) { const char *e = getenv("MVC2_KICK_ACK"); ack = e ? atoi(e) :
#ifdef _WIN32
                0;
#else
                2;
#endif
            if (getenv("RECOMP_FLIP_PACING")) ack = 0; }
        if (ack == 2 || (ack == 1 && s_kick_blk && ((KM32(s_kick_blk + 0x44u) ^ s_kick_put) & 0x0FFFFFFCu) == 0)) {
            InterlockedAnd((volatile LONG *)fl, (LONG)~0x10000);
            g_kick_self_acks++;
            return;
        }
    }
    QueryPerformanceCounter(&a);
#ifndef _WIN32
    /* A thread that blocks on a phone is back 0.1 ms later at best, and a screen of text has a kick per letter: with a
     * core of its own to do it on (port/src/main_posix.c), the usual short acknowledgement is waited for awake. */
    static long us = -1;
    if (us < 0) { const char *e = getenv("MVC2_KICK_SPIN_US"); us = e ? atol(e) : getenv("RECOMP_GPU_CPUS") ? 60 : 0; }
    if (us) {
        LARGE_INTEGER f;
        QueryPerformanceFrequency(&f);
        do { for (n = 0; n < 32u && (*fl & 0x10000u); n++) YieldProcessor(); QueryPerformanceCounter(&b); }
        while ((*fl & 0x10000u) && (b.QuadPart - a.QuadPart) * 1000000 < us * f.QuadPart);
        n = 0;
    }
#endif
    while (*fl & 0x10000u) {
        if (++n < 64u) YieldProcessor();
        else if (yield || !g_nv2a_flush_event) {
#ifdef _WIN32
            if (!SwitchToThread()) { YieldProcessor(); YieldProcessor(); }
#else
            sched_yield();
#endif
        }
        /* Blocked, not yielding: SwitchToThread gave this core to any ready thread, another program's at any
         * priority included, for a whole time slice. All the title's threads share this one core, so a busy
         * background program cost 1-2 frames each time (60 fps down to 43 with one at 50% on the core). The
         * pushbuffer thread sets the event as it clears the bit, and the wake takes the core straight back.
         * The 1 ms timeout is only a backstop: the bit is read again either way. */
        else WaitForSingleObject((HANDLE)g_nv2a_flush_event, 1);
    }
    QueryPerformanceCounter(&b);
    g_kick_wait_ticks += (unsigned long long)(b.QuadPart - a.QuadPart);
    g_kick_waits++;
    if (n >= 64u) g_kick_long_waits++;
}

void mvc2_kick_flush_wait(uint32_t regs)
{
    kick_flush_wait(regs);
#ifndef _WIN32
    /* KickOff's sfence: the commands are in memory before DMA_PUT says so. An ARM core may show the two the other way
     * round (a PC does not), and the pushbuffer thread then read what the ring held a lap ago. */
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
#endif
}

/* ---- D3D's wait for a fence (sub_002895C0, loc_002896C0, patch_gen.ps1) ----
 *
 * The generated code reads the fence word in a bare loop until the GPU has passed `want`. With RECOMP_FENCE_EXEC the word
 * moves only when the pushbuffer thread meets the title's own release. Same wait here, called just before the loop; it
 * yields after a moment, for the title's other threads share this core. If all that was kicked has been drawn and the
 * word still has not come, it never will (a room match froze so on a tablet): say so, and take it as passed. */
void mvc2_fence_wait(uint32_t dev, uint32_t want)
{
    extern int xbox_Nv2aFenceExecMode(void);
    uint32_t va = KM32(dev + 0x30u), cur = KM32(dev + 0x2Cu), age = cur - want;
    unsigned n = 0;
    DWORD t0 = 0, idle = 0, now;
    if (!xbox_Nv2aFenceExecMode() || age >= cur - KM32(va)) return;    /* Windows, as released: the generated loop */
    { extern void xbox_Nv2aKickHint(void); xbox_Nv2aKickHint(); }
    while (age < cur - KM32(va)) {
        if (++n < 200u) { YieldProcessor(); continue; }
        if (n < 400u) { SwitchToThread(); continue; }
        Sleep(1);
        now = GetTickCount();
        if (!t0) t0 = now;
        if (!s_kick_blk || ((KM32(s_kick_blk + 0x44u) ^ s_kick_put) & 0x0FFFFFFCu)) { idle = 0; continue; }
        if (!idle) { idle = now; continue; }
        if (now - idle < 100u) continue;
        {
            static volatile LONG lost;
            LONG k = InterlockedIncrement(&lost);
            if (k <= 20) fprintf(stderr, "[FENCE] fence %08X never came (the word is %08X, submitted %08X, GET = PUT = %08X, waited %u ms): taken as passed (%ld)\n",
                                 want, KM32(va), cur, s_kick_put, (unsigned)(now - t0), (long)k);
            if (k <= 2) {               /* where the title put it, and what was read of late */
                extern void nv2a_pb_seg_report(void);
                uint32_t t = KM32(dev + 0x48u), m = KM32(dev + 0x38u), i;
                for (i = 0; i <= m && i < 256u; i++) if (KM32(t + i * 12u) == want) {
                    uint32_t a = KM32(t + i * 12u + 4u);
                    fprintf(stderr, "[FENCE] its release is at %08X: %08X %08X\n", a, KM32(a), KM32(a + 4u));
                }
                nv2a_pb_seg_report();
            }
        }
        KM32(va) = want;
        break;
    }
#ifndef _WIN32
    __atomic_thread_fence(__ATOMIC_ACQUIRE);
#endif
}

/* ---- A late frame ----
 *
 * The game waits for the next vertical blank at the end of each frame (sub_00285ED0, patch_gen.ps1). On a slow phone chip
 * most frames take 5 ms and one in ten 17: that one missed its blank by a hair and slept until the next, 60 frames a
 * second down to 50. If a blank passed since the last wait, this frame does not wait, and the quick one after it
 * catches up. Each blank is used once, so there are never more than 60 frames a second.
 * On Windows only in an online match: there a frame that ran others again (a rollback) and missed its blank cost a whole
 * frame, and the other player waited for it too. Elsewhere it waits as before. */
int mvc2_vblank_missed(void)
{
#ifdef _WIN32
#define PER_THREAD __declspec(thread)
    extern int mvc2_net_session(void);
#else
#define PER_THREAD __thread
#endif
    extern uint32_t xbox_VblankCount(void);
    extern void sub_00285ED0(void);
    static PER_THREAD uint32_t seen;          /* the count when the last wait ended; the sound thread waits here too */
    static PER_THREAD int in;
    static int strict = -1;
    uint32_t c = xbox_VblankCount();
    if (strict < 0) strict = getenv("MVC2_VBLANK_STRICT") != NULL;
    if (strict || in) return 0;             /* the game's own wait */
#ifdef _WIN32
    if (!mvc2_net_session()) { seen = c; return 0; }
#endif
    if (c != seen) { seen = c; return 1; }
    in = 1;
    g_esp -= 4; KM32(g_esp) = 0;
    sub_00285ED0();
    in = 0;
    seen = xbox_VblankCount();
    return 1;
}

/* A voice's end noticed after the game let the sound go (sub_002B6FF1, patch_gen.ps1): nothing to do but say so. */
void mvc2_voice_gone(uint32_t voice)
{
    static volatile LONG n;
    LONG k = InterlockedIncrement(&n);
    if (k <= 5) fprintf(stderr, "[SOUND] voice %u ended after its sound was let go (%ld)\n", voice, (long)k);
}

/* ---- Flip drain: the frame is drawn before the title starts the next one ----
 *
 * MvC2 writes its sprite tiles with the CPU into a few shared 128x128 P8 pages and draws them
 * straight away, with no fence: on the console the GPU finishes a 2D frame within about a
 * millisecond of the Swap's kickoff, long before the next frame's tiles are written. Our
 * executor needs several ms per frame (hundreds of D3D11 calls) while the recompiled CPU runs
 * faster than the console's, so the title rewrote pages the executor had not drawn yet: Ryu's
 * Shinku Hadoken body segments came out as copies of the beam's head ("tiled chevrons").
 * Called right after KickOff writes DMA_PUT (patch_gen.ps1 'mvc2_kick_put'): when the segment
 * just submitted holds a FLIP_STALL (the end of a frame), wait until the executor has consumed
 * it, i.e. DMA_GET == PUT. The KickOffs inside a frame do not wait.
 * RESULT (10-27): did NOT change the beam (DEL capture on the drained build still shows the "D" segments),
 * so the race is not the cause. Kept OPT-IN (RECOMP_FLIP_DRAIN=1) as a diagnostic: ~3.5 ms wait per frame. */
static int seg_has_flip(uint32_t a, uint32_t b)
{
    uint32_t p = a, n = 0;
    while (p != b && n++ < 400000u) {
        uint32_t w = KM32(0x80000000u | p), q = p;
        if ((w & 0xE0000003u) == 0x20000000u) { p = w & 0x1FFFFFFCu; continue; }    /* old-style jump */
        if ((w & 3u) == 1u) { p = w & 0x0FFFFFFCu; continue; }                         /* jump */
        if ((w & 3u) == 2u || (w & 0xFFFF0003u) == 0x00020000u) { p += 4; continue; } /* call / return: not followed */
        if ((w & 0x00030003u) == 0u) {
            uint32_t count = (w >> 18) & 0x7FFu, subch = (w >> 13) & 7u, method = w & 0x1FFCu;
            int noninc = (w & 0xE0000000u) == 0x40000000u;
            if (subch == 0 && count && (noninc ? method == 0x0130u : (method <= 0x0130u && 0x0130u < method + 4u * count)))
                return 1;                                                              /* NV097_FLIP_STALL */
            p += 4u + 4u * count;
        } else
            p += 4;
        p &= 0x0FFFFFFCu;
        if (q < b && p > b) break;                                                     /* ran past PUT: lost sync */
    }
    return 0;
}

/* Last kick, for mvc2_gpu_drain (netplay: the GPU finishes a frame before re-simulated frames skip drawing). */
int mvc2_gpu_drain(unsigned ms)
{
    DWORD t0 = GetTickCount();
    uint32_t blk = s_kick_blk, put = s_kick_put;
    unsigned n = 0;
    if (!blk) return 1;
    { extern void xbox_Nv2aKickHint(void); xbox_Nv2aKickHint(); }
    while ((KM32(blk + 0x44u) & 0x0FFFFFFCu) != (put & 0x0FFFFFFCu)) {
        if (GetTickCount() - t0 > ms) return 0;
        if (++n < 2000u) SwitchToThread(); else Sleep(0);
    }
    return 1;
}

void mvc2_kick_put(uint32_t blk, uint32_t put)
{
    s_kick_blk = blk; s_kick_put = put;
    static int on = -1;
    static uint32_t prev;
    static unsigned waits, timeouts;
    static unsigned long long wait_us;
    uint32_t p0 = prev;
    LARGE_INTEGER f, t0, t1;
    if (on < 0) { const char *e = getenv("RECOMP_FLIP_DRAIN"); on = e ? atoi(e) : 0; }    /* 2: at every kick */
    prev = put;
    if (!on || !p0 || p0 == put || (on == 1 && !seg_has_flip(p0, put)))
        return;
    QueryPerformanceFrequency(&f); QueryPerformanceCounter(&t0);
    {
        extern void xbox_Nv2aKickHint(void);
        unsigned n = 0;
        xbox_Nv2aKickHint();
        while ((KM32(blk + 0x44u) & 0x0FFFFFFCu) != (put & 0x0FFFFFFCu)) {     /* DMA_GET */
            QueryPerformanceCounter(&t1);
            if ((t1.QuadPart - t0.QuadPart) * 1000 / f.QuadPart > 250) { timeouts++; break; }
            if (++n < 2000u) SwitchToThread(); else Sleep(0);
        }
    }
    QueryPerformanceCounter(&t1);
    waits++; wait_us += (unsigned long long)((t1.QuadPart - t0.QuadPart) * 1000000 / f.QuadPart);
    if (waits % 1800u == 0)
        fprintf(stderr, "[FLIPDRAIN] %u frames, avg wait %llu us, timeouts %u\n", waits, wait_us / waits, timeouts);
}

/* ---- DrawVerticesUP probe (sub_002870F0): who draws what -------------------
 * While the RECOMP_FRAME_TRACE flag file exists (scripts/capture_key.ps1: DEL), log every call's guest call chain
 * (return address, then [ebp+4] up the frame-pointer chain) and its first vertices, so a sprite seen in the frame
 * trace (e.g. Ryu's beam tiles) can be tied to the game code that built it. patch_gen.ps1 'mvc2_dvup_probe'.
 * Called at function entry: [esp] = return address, [esp+4..] = PrimitiveType, VertexCount, pVertexData, Stride. */
#ifndef RECOMP_REGS_SLOT   /* Android: port/include/recomp_regs.h */
extern __declspec(thread) uint32_t g_ebp;
#endif
void mvc2_dvup_probe(void)
{
    static const char *flag = (const char *)-1;
    static DWORD checked;
    static int on;
    static unsigned n;
    DWORD now;
    uint32_t esp = g_esp, ebp = g_ebp, prim, count, data, stride, i, k;
    if (flag == (const char *)-1) flag = getenv("RECOMP_FRAME_TRACE");
    if (!flag) return;
    now = GetTickCount();
    if (now - checked > 50) { checked = now; on = GetFileAttributesA(flag) != INVALID_FILE_ATTRIBUTES; if (on) n = 0; }
    if (!on || ++n > 4000) return;
    prim = KM32(esp + 4); count = KM32(esp + 8); data = KM32(esp + 12); stride = KM32(esp + 16);
    fprintf(stderr, "[DVUP] ret %08X chain", KM32(esp));
    (void)ebp;
    /* No frame pointers (fpo): scan the stack for return addresses -- code addresses whose preceding bytes are a CALL. */
    for (k = 1, i = 0; k < 160 && i < 10; k++) {
        uint32_t a = KM32(esp + 4 * k);
        const uint8_t *p;
        if (a < 0x00011007u || a >= 0x002C7000u) continue;
        p = (const uint8_t *)((uintptr_t)a + g_xbox_mem_offset);
        if (p[-5] == 0xE8 || (p[-2] == 0xFF && ((p[-1] >> 3) & 7) == 2) || (p[-3] == 0xFF && ((p[-2] >> 3) & 7) == 2)
                || (p[-6] == 0xFF && ((p[-5] >> 3) & 7) == 2) || (p[-7] == 0xFF && ((p[-6] >> 3) & 7) == 2)) {
            fprintf(stderr, " %08X@%X", a, 4 * k); i++;
        }
    }
    fprintf(stderr, " | prim %u n %u stride %u", prim, count, stride);
    for (i = 0; i < count && i < 4 && data; i++) {
        const uint32_t *w = (const uint32_t *)((uintptr_t)(data + i * stride) + g_xbox_mem_offset);
        float f[8]; memcpy(f, w, sizeof f);
        fprintf(stderr, " | v%u %.1f %.1f %g %g %08X %g %g", i, f[0], f[1], f[2], f[3], w[4], f[5], f[6]);
    }
    fputc('\n', stderr);
}

/* Sprite renderer probe (sub_001F6FD0, the cell layout behind every sprite tile): while the frame-trace flag exists, log its
 * first 8 stack arguments and return address, to see which sprite/frame the game asks for per beam segment.
 * patch_gen.ps1 'mvc2_spr_probe'. */
static uint32_t s_spr_frame;   /* frame argument of the sprite being laid out (for mvc2_tile_probe) */
static int s_spr_on;
void mvc2_spr_probe(void);
/* After the tile-cache lookup in sub_001F6FD0 (loc_001F7242): eax = slot (bit 31 = hit, no upload), [esp] = cell key.
 * patch_gen.ps1 'mvc2_tile_probe'. Logged while the sprite probe is active. */
void mvc2_tile_probe(uint32_t eax_)
{
    static unsigned n;
    if (!s_spr_on || ++n > 20000) return;
    fprintf(stderr, "[TILE] frame %X key %X slot %u %s\n", s_spr_frame, KM32(g_esp), eax_ & 0xFFFFu, (eax_ & 0x80000000u) ? "HIT" : "miss");
}
void mvc2_spr_probe(void)
{
    static const char *flag = (const char *)-1;
    static DWORD checked;
    static int on;
    static unsigned n;
    DWORD now;
    uint32_t esp = g_esp;
    if (flag == (const char *)-1) flag = getenv("RECOMP_FRAME_TRACE");
    if (!flag) return;
    now = GetTickCount();
    if (now - checked > 50) { checked = now; on = GetFileAttributesA(flag) != INVALID_FILE_ATTRIBUTES; if (on) n = 0; }
    {   /* RECOMP_RAM_DUMP=<prefix>: on each rising edge of the DEL flag, write the 64 MB of guest physical RAM (contiguous
         * window 0x80000000) to <prefix>_<n>.ram -- same layout as xemu's pmemsave (scripts/xemu_ramdump.ps1). */
        static const char *rd = (const char *)-1;
        static int was, nd;
        if (rd == (const char *)-1) rd = getenv("RECOMP_RAM_DUMP");
        if (rd && on && !was) {
            char path[512];
            FILE *f;
            snprintf(path, sizeof path, "%s_%d.ram", rd, ++nd);
            if ((f = fopen(path, "wb")) != NULL) {
                fwrite((const void *)((uintptr_t)0x80000000u + g_xbox_mem_offset), 1, 64u << 20, f);
                fclose(f);
                fprintf(stderr, "[RAMDUMP] %s\n", path);
            }
            snprintf(path, sizeof path, "%s_%d.va", rd, nd);   /* game image + data by VA, as xemu's memsave 0x10000 0x800000 */
            if ((f = fopen(path, "wb")) != NULL) {
                fwrite((const void *)((uintptr_t)0x10000u + g_xbox_mem_offset), 1, 0x800000u, f);
                fclose(f);
            }
        }
        was = on;
    }
    s_spr_on = on; s_spr_frame = KM32(esp + 8);
    if (!on || ++n > 3000) return;
    fprintf(stderr, "[SPR] ret %08X args %08X %08X %08X %08X %08X %08X %08X %08X\n", KM32(esp),
            KM32(esp + 4), KM32(esp + 8), KM32(esp + 12), KM32(esp + 16), KM32(esp + 20), KM32(esp + 24), KM32(esp + 28), KM32(esp + 32));
}

/* Sprite object probe (sub_0004EDE0, draws one sprite object; [esp+4] = object): while the frame-trace flag exists, log the
 * object, its position (+0xF0/+0xF4), scale (+0xFC/+0x100), angle (+0xF8), frame (+0x154) and a few flags, in draw order.
 * patch_gen.ps1 'mvc2_obj_probe'. */
void mvc2_obj_probe(void)
{
    static const char *flag = (const char *)-1;
    static DWORD checked;
    static int on;
    static unsigned n;
    DWORD now;
    uint32_t o = KM32(g_esp + 4), k, i;
    float f[5];
    if (flag == (const char *)-1) flag = getenv("RECOMP_FRAME_TRACE");
    if (!flag || !o) return;
    now = GetTickCount();
    if (now - checked > 50) { checked = now; on = GetFileAttributesA(flag) != INVALID_FILE_ATTRIBUTES; if (on) n = 0; }
    if (!on || ++n > 3000) return;
    for (i = 0; i < 5; i++) { uint32_t w = KM32(o + 0xF0 + 4 * i); memcpy(&f[i], &w, 4); }
    fprintf(stderr, "[OBJ] ret %08X obj %08X pos %.1f %.1f ang %g scale %g %g frame %08X f114 %08X f120 %08X b170 %02X pri31 %d layer24 %d",
            KM32(g_esp), o, f[0], f[1], f[2], f[3], f[4], KM32(o + 0x154), KM32(o + 0x114), KM32(o + 0x120), KM32(o + 0x170) & 0xFFu, (int)(int8_t)(KM32(o + 0x31) & 0xFF), (int)(int8_t)(KM32(o + 0x24) & 0xFF));
    for (k = 1, i = 0; k < 120 && i < 4; k++) {       /* callers: return addresses found on the stack */
        uint32_t a = KM32(g_esp + 4 * k);
        const uint8_t *p;
        if (a < 0x00011007u || a >= 0x002C7000u) continue;
        p = (const uint8_t *)((uintptr_t)a + g_xbox_mem_offset);
        if (p[-5] == 0xE8 || (p[-2] == 0xFF && ((p[-1] >> 3) & 7) == 2) || (p[-3] == 0xFF && ((p[-2] >> 3) & 7) == 2)
                || (p[-6] == 0xFF && ((p[-5] >> 3) & 7) == 2)) { fprintf(stderr, " %08X", a); i++; }
    }
    fputc('\n', stderr);
}

/* Object-list insert probe (sub_001E2830 = link at HEAD, sub_001E2890 = link at TAIL of list [esp+8]; object [esp+4]).
 * RECOMP_OBJ_SPAWNLOG=1: log every insert with the object's world position (+0x34/+0x38/+0x3C), to see in which order
 * and where the beam's segment objects are created. patch_gen.ps1 'mvc2_list_probe'. */
void mvc2_list_probe(int tail)
{
    static int on = -1;
    uint32_t o = KM32(g_esp + 4), lst = KM32(g_esp + 8) & 0xFF, w[3], i;
    float f[3];
    if (on < 0) on = getenv("RECOMP_OBJ_SPAWNLOG") != NULL;
    if (!on || !o) return;
    for (i = 0; i < 3; i++) { w[i] = KM32(o + 0x34 + 4 * i); memcpy(&f[i], &w[i], 4); }
    fprintf(stderr, "[LIST] t=%lu %s list %u obj %08X ret %08X pos %.1f %.1f %.1f layer %d id %02X%02X\n", GetTickCount(),
            tail ? "TAIL" : "HEAD", lst, o, KM32(g_esp), f[0], f[1], f[2], (int)(int8_t)(KM32(o + 0x24) & 0xFF),
            KM32(o) & 0xFF, (KM32(o) >> 8) & 0xFF);
}

/* Animation-setter probe (sub_0004F1A0(obj, anim, sub) / sub_0004F280(obj, anim, sub, start)): RECOMP_OBJ_SPAWNLOG=1 logs
 * every call with its arguments, caller and the frame it lands on. xemu shows Ryu's beam body segments on "cap frame + 1";
 * ours all stay on the cap frame. patch_gen.ps1 'mvc2_anim_probe'. */
void mvc2_anim_probe(int which)
{
    static int on = -1;
    uint32_t o = KM32(g_esp + 4);
    if (on < 0) on = getenv("RECOMP_OBJ_SPAWNLOG") != NULL;
    if (!on || !o) return;
    fprintf(stderr, "[ANIM] t=%lu %s obj %08X anim %u sub %u start %d ret %08X frame_before %08X layer %d x %.1f\n", GetTickCount(),
            which ? "set4" : "set3", o, KM32(g_esp + 8) & 0xFF, KM32(g_esp + 12) & 0xFF, which ? (int)KM32(g_esp + 16) : -1,
            KM32(g_esp), KM32(o + 0x154), (int)(int8_t)(KM32(o + 0x24) & 0xFF), *(volatile float *)((uintptr_t)(o + 0x34) + g_xbox_mem_offset));
}

/* Called from the top of the generated sub_002893C0 (direct calls bypass
 * recomp_lookup_manual, so the generated function is patched to ask here;
 * scripts/regen.ps1 re-applies that one-line patch after a regeneration). */
int recomp_kick_fast(void)
{
    static int mode = -1;
    if (mode < 0) mode = (getenv("RECOMP_KICK_FAST") && !getenv("RECOMP_KICK_ORIG") && !getenv("RECOMP_FLIP_PACING")) ? 1 : 0; /* opt-in: stalls at fight load (see HANDOFF) */
    if (!mode) { extern void xbox_Nv2aKickHint(void); xbox_Nv2aKickHint(); return 0; }
    kickoff_fast();
    return 1;
}

/* ---- jump-table dispatch thunks the disassembler never made functions ------
 *
 * `mov r,[esp+4]; movzx r2,byte [r+k]; mov [esp+..],..; jmp [r2*4+tbl]` thunks
 * right after a ret/jmp get folded into the function before them, so an
 * indirect call to one failed to resolve and was dropped. scripts/
 * scan_jt_thunks.py finds 10; config/seed_functions.json seeds 0x00022C30,
 * 0x001766E0 and 0x00197D70. The four below are written out by hand: same
 * register and stack writes, then the table target is tail-called the way
 * RECOMP_ITAIL does it. (0x000B74D0/0x000B7530/0x000B7590 have the same shape
 * but start with `pop ebx`: shared function tails, not call targets.) */
extern recomp_func_t recomp_lookup(uint32_t xbox_va);
extern recomp_func_t recomp_lookup_kernel(uint32_t xbox_va);
void recomp_icall_fail_log(uint32_t va);
recomp_func_t recomp_lookup_manual(uint32_t xbox_va);
#define KM8(a) (*(volatile uint8_t *)((uintptr_t)(uint32_t)(a) + g_xbox_mem_offset))
/* First call of each thunk, so a normal run shows whether they are ever reached ([JT] lines). */
static void jt_seen(uint32_t thunk, uint32_t target)
{
    static volatile LONG seen[4];
    int k = thunk == 0x000281A0u ? 0 : thunk == 0x00028AB0u ? 1 : thunk == 0x00065B2Bu ? 2 : 3;
    if (InterlockedExchange(&seen[k], 1) == 0)
        fprintf(stderr, "[JT] first call of thunk 0x%08X -> 0x%08X\n", thunk, target);
}
static void jt_tail(uint32_t va)
{
    recomp_func_t fn = recomp_lookup_manual(va);
    if (!fn) fn = recomp_lookup(va);
    if (!fn) fn = recomp_lookup_kernel(va);
    if (fn) fn();
    else { recomp_icall_fail_log(va); g_esp += 4; g_eax = 0; }
}
/* mov eax,[esp+4]; movzx edx,byte [eax+4]; mov [esp+4],eax; jmp [edx*4+tbl] */
#define JT_EAX4_EDX(name, va, tbl) static void name(void) { \
    uint32_t a = KM32(g_esp + 4), i = KM8(a + 4), t = KM32(i * 4u + (tbl)); \
    g_eax = a; g_edx = i; KM32(g_esp + 4) = a; jt_seen((va), t); jt_tail(t); }
JT_EAX4_EDX(jt_000281A0, 0x000281A0u, 0x002E6D84u)
JT_EAX4_EDX(jt_00028AB0, 0x00028AB0u, 0x002E6DA4u)
/* mov eax,[esp+4]; movzx edx,byte [eax+6]; mov [esp+8],ecx; mov [esp+4],eax; jmp [edx*4+0x2EFCF0] */
static void jt_00065B2B(void)
{
    uint32_t a = KM32(g_esp + 4), i = KM8(a + 6), t = KM32(i * 4u + 0x002EFCF0u);
    g_eax = a; g_edx = i; KM32(g_esp + 8) = g_ecx; KM32(g_esp + 4) = a;
    jt_seen(0x00065B2Bu, t); jt_tail(t);
}
/* mov ecx,[esp+4]; movzx edx,byte [ecx+7]; mov [esp+8],eax; mov [esp+4],ecx; jmp [edx*4+0x2F1310] */
static void jt_0007651E(void)
{
    uint32_t c = KM32(g_esp + 4), i = KM8(c + 7), t = KM32(i * 4u + 0x002F1310u);
    g_ecx = c; g_edx = i; KM32(g_esp + 8) = g_eax; KM32(g_esp + 4) = c;
    jt_seen(0x0007651Eu, t); jt_tail(t);
}

/* ---- the music volume (F1 > GAME > Music volume, mvc2_music.c) ----------------------------------------------------
 * The music is CRI ADX streams. A stream's tick (sub_00203C90) sends the volume wanted (stream +0x9C, from
 * ADXT_SetOutVol, sub_00203E40: 0 to -999 in 0.1 dB; the game gives each track its own, -71 for the title) to its sound
 * port when it differs from the volume sent (+0xA0), through the port's table: sub_00207770(port, volume), which sets
 * the DirectSound buffer's volume. Here the player's level is added on the way, and a change of level marks each stream
 * seen as not sent, so its next tick sends it again. The streams and the sound driver are outside netplay's state
 * (mvc2_netplay.c), so a level of one's own changes nothing the other PC sees. */
extern void sub_00207770(void);
extern int mvc2_music_atten(void);
extern void apu_music_begin(void), apu_music_end(void);   /* xboxrecomp apu_vp.c: not a sound effect (the effects level) */
extern size_t xbox_GetMappedSize(void);
static volatile uint32_t s_mus_obj[8];
static int mus_obj_ok(uint32_t o) { return o >= 0x10000u && o + 0x100u < xbox_GetMappedSize(); }
static void music_setvol(void)
{
    uint32_t port = KM32(g_esp + 4), obj = g_esi;
    int vol = (int)KM32(g_esp + 8), i;
    if (mus_obj_ok(obj) && KM32(obj + 0x38u) == port) {       /* the stream calling: remembered for a change of level */
        for (i = 0; i < 8 && s_mus_obj[i] && s_mus_obj[i] != obj; i++) {}
        if (i < 8 && !s_mus_obj[i]) {
            s_mus_obj[i] = obj;
            fprintf(stderr, "[MUSIC] stream %08X (port %08X), the game's volume %d\n", obj, port, vol);
        }
    }
    vol += mvc2_music_atten();
    KM32(g_esp + 8) = (uint32_t)(vol < -999 ? -999 : vol > 0 ? 0 : vol);
    apu_music_begin();                                        /* the voice whose volume this sets is the music's */
    sub_00207770();
    apu_music_end();
}
void mvc2_music_resend(void)
{
    int i;
    for (i = 0; i < 8; i++) {
        uint32_t o = s_mus_obj[i];
        if (o && mus_obj_ok(o)) KM32(o + 0xA0u) = KM32(o + 0x9Cu) + 1u;
    }
}

/* ---- the music streams' fatal error (sub_00200F20) ------------------------------------------------------------------
 * The music is CRI ADX streams fed through ring buffers. Handing a chunk back to a ring (sub_002011D0: ring, side 0 or 1,
 * chunk {address, size}) checks that the chunk is the one the ring expects next; when it is not, or the side is neither,
 * the ring's error handler is called with -3. The game leaves the library's default handler there, sub_00200F20, which
 * is `jmp $`: the thread stops for good, and the game with it at the next character change, which waits for the music
 * (players' "freezes"). On the console's one CPU it never fires: it takes two threads at one stream, which the lock
 * below now rules out. Should it fire all the same, this records what the handler was given, the ring and the chunk,
 * and returns: the chunk is dropped (a skip in the music) and the game goes on. The freeze report repeats the record
 * (mvc2_ring_error_line). */
static char s_ringerr[1024];
const char *mvc2_ring_error_line(void) { return s_ringerr[0] ? s_ringerr : NULL; }
static void ring_error_trap(void)
{
    uint32_t sp = g_esp, ring = KM32(sp + 0x1C), side = KM32(sp + 0x20), chunk = KM32(sp + 0x24);
    uint32_t r[16] = {0}, c[2] = {0}, cap, exp = 0, got = 0;
    int n, k;
    static volatile LONG times;
    if (InterlockedIncrement(&times) > 20) { g_esp += 4; return; }
    __try {
        for (k = 0; k < 16; k++) r[k] = KM32(ring + 4u * k);
        c[0] = KM32(chunk); c[1] = KM32(chunk + 4);
    } __except (EXCEPTION_EXECUTE_HANDLER) {}
    cap = r[8];                                              /* ring +0x20: its size; +0x1C its start */
    if (cap && (side == 0 || side == 1)) {
        exp = (uint32_t)(((int32_t)(cap - c[1] + r[side ? 6 : 5])) % (int32_t)cap);
        got = (uint32_t)(((int32_t)(c[0] - r[7])) % (int32_t)cap);
    }
    n = snprintf(s_ringerr, sizeof s_ringerr,
                 "[RINGERR] music stream ring %08X side %u: chunk %08X+%X (at %X, expected %X), code %d, from %08X, "
                 "host thread %lu | ring:", ring, side, c[0], c[1], got, exp, (int)KM32(sp + 8), KM32(sp + 0x18),
                 GetCurrentThreadId());
    for (k = 0; k < 16 && n > 0 && n < (int)sizeof s_ringerr - 10; k++)
        n += snprintf(s_ringerr + n, sizeof s_ringerr - n, " %08X", r[k]);
    fprintf(stderr, "%s\n", s_ringerr);
    fflush(stderr);
    g_esp += 4;                                              /* ret; the original: jmp $ */
}

/* ---- the music library's lock ----------------------------------------------------------------------------------------
 * The library (CRI ADX) runs on three threads: the game's own (starts and stops songs, and one tick a frame), the music
 * thread (a tick every vertical blank) and the file thread (starts the next part of a stream when its file is ready).
 * Its lock, the callbacks sub_001FFF10/sub_001FFF50 (called by sub_00204F00/F20 and by sub_00204FD0, sub_00205070,
 * sub_00205130 and sub_00205180 themselves), only raises the thread's priority and counts at 0x593BA8; the
 * tick, sub_001FF8C0, keeps itself out with a plain flag; and a ring's own lock, sub_00208140/sub_00208160, only counts.
 * On the console's one CPU that is enough: the higher thread runs until it is done. With several cores nothing kept a
 * song change from resetting a stream in the middle of another thread's tick: the ring then got back a chunk of the old
 * song ([RINGERR]). All of them now take this one lock (scripts/patch_gen.ps1). Every caller of the callbacks must: one
 * left out upset the count, and sub_00209870/sub_00209890 (let go of all of it round a file call, then take it back as
 * often) took it once too often, so the game froze with nobody to give it back. sub_00200EF0/sub_00200F10 take it before
 * they look at their count, 0x593C3C: they call the callbacks only at 0, so a second thread that saw the first one's 1 went
 * in without the lock, and the first one, done before it, found the count not at 0 and kept the lock for good. It can be
 * taken again by the thread that has it. Nothing under it waits for another thread. After 5 s it is taken as before, without the lock, rather than
 * stopping the game. */
static CRITICAL_SECTION s_adx_cs;
static volatile LONG s_adx_init, s_adx_waits, s_adx_holder, s_adx_holds;   /* who has it and how often, for the log */
static __declspec(thread) int s_adx_depth;                   /* this thread's holds */
static __declspec(thread) int s_adx_missed;                  /* ... and takes given up on */
/* The last takes (+) and gives (-), with the game's return addresses on the stack: who has it, when it is not free. */
static struct { DWORD tid; int depth; uint32_t at[6]; } s_adx_ev[256];
static volatile LONG s_adx_evn;
static void adx_note(int depth)
{
    unsigned i = (unsigned)InterlockedIncrement(&s_adx_evn) & 255, k, n = 0;
    s_adx_ev[i].tid = GetCurrentThreadId();
    s_adx_ev[i].depth = depth;
    for (k = 0; k < 40 && n < 6; k++) {
        uint32_t v = KM32(g_esp + k * 4);
        if (v > 0x11000u && v < 0x2C0000u) s_adx_ev[i].at[n++] = v;
    }
    while (n < 6) s_adx_ev[i].at[n++] = 0;
}
static void adx_tell(DWORD tid)
{
    static volatile LONG times;
    unsigned k, i, n = 0;
    if (InterlockedIncrement(&times) > 2) return;
    for (k = 0; k < 256 && n < 40; k++) {
        i = ((unsigned)s_adx_evn - k) & 255;
        if (!s_adx_ev[i].tid || (k > 12 && s_adx_ev[i].tid != tid)) continue;
        n++;
        fprintf(stderr, "[MUSICLOCK]  %u ago: thread %lu %s, from %08X %08X %08X %08X %08X %08X\n", k, s_adx_ev[i].tid, s_adx_ev[i].depth > 0 ? "took it" : "gave it",
                s_adx_ev[i].at[0], s_adx_ev[i].at[1], s_adx_ev[i].at[2], s_adx_ev[i].at[3], s_adx_ev[i].at[4], s_adx_ev[i].at[5]);
    }
}
void mvc2_adx_lock(void)
{
    ULONGLONG t0 = 0;
    int n = 0;
    LONG w;
    while (s_adx_init != 2) {
        if (InterlockedCompareExchange(&s_adx_init, 1, 0) == 0) { InitializeCriticalSection(&s_adx_cs); InterlockedExchange(&s_adx_init, 2); }
        else Sleep(0);
    }
    while (s_adx_missed || !TryEnterCriticalSection(&s_adx_cs)) {
        if (s_adx_missed) { s_adx_missed++; return; }        /* inside one given up on: the same way out */
        if (!t0) t0 = GetTickCount64();
        if (n++ < 200) SwitchToThread(); else Sleep(1);
        if (GetTickCount64() - t0 < 5000) continue;
        fprintf(stderr, "[MUSICLOCK] not free after 5 s, going on without it (thread %lu; thread %ld has it, %ld times)\n",
                GetCurrentThreadId(), s_adx_holder, s_adx_holds);
        adx_tell((DWORD)s_adx_holder);
        fflush(stderr);
        s_adx_missed++;
        return;
    }
    s_adx_depth++;
    s_adx_holder = (LONG)GetCurrentThreadId(); s_adx_holds = s_adx_depth;
    adx_note(s_adx_depth);
    if (!t0) return;
    w = InterlockedIncrement(&s_adx_waits);                  /* two threads were at the music at once */
    t0 = GetTickCount64() - t0;
    if (t0 >= 100 || (w & (w - 1)) == 0) {
        fprintf(stderr, "[MUSICLOCK] kept two threads apart %ld times (this one waited %llu ms)\n", w, (unsigned long long)t0);
        fflush(stderr);
    }
}
void mvc2_adx_unlock(void)
{
    if (s_adx_missed) { s_adx_missed--; return; }
    if (s_adx_depth <= 0) return;                            /* not this thread's */
    adx_note(-s_adx_depth);
    s_adx_depth--;
    s_adx_holds = s_adx_depth;
    LeaveCriticalSection(&s_adx_cs);
}

recomp_func_t recomp_lookup_manual(uint32_t xbox_va)
{
    /*
     * TODO: Add your overrides here. Examples:
     *
     * if (xbox_va == 0x00012345) return traced_sub_00012345;
     * if (xbox_va == 0x00067890) return stub_00067890;
     * if (xbox_va == 0x000ABCDE) return fixed_sub_000ABCDE;
     */

    (void)xbox_va;
    /* The idle thread (sub_001FFFF0) spins on a flag; on one pinned core that
     * spin steals ~half the core from the real guest threads. Sleep instead. */
    if (xbox_va == 0x001FFFF0u && !getenv("RECOMP_IDLE_SPIN")) return idle_thread_nospin;
    if (xbox_va == 0x00207770u) return music_setvol;
    if (xbox_va == 0x00200F20u) return ring_error_trap;
    { static int no_jt = -1; if (no_jt < 0) no_jt = getenv("RECOMP_NO_JT") != NULL; if (no_jt) return (recomp_func_t)0; }
    switch (xbox_va) {
    case 0x000281A0u: return jt_000281A0;
    case 0x00028AB0u: return jt_00028AB0;
    case 0x00065B2Bu: return jt_00065B2B;
    case 0x0007651Eu: return jt_0007651E;
    }
    return (recomp_func_t)0;
}

/* ?????? ICALL failure logging ????????????????????????????????????????????????????????????????????????????????????????????????????????? */

/*
 * Called when RECOMP_ICALL cannot resolve a target address.
 * This usually means one of:
 *   - A vtable dispatch to an address not in the dispatch table
 *   - A function pointer loaded from uninitialized or corrupt memory
 *   - A kernel thunk address that the bridge doesn't handle
 *
 * During early bring-up you will see many of these. Most are harmless
 * (the ICALL macro pops the dummy return address and continues).
 * Focus on the ones that cause crashes or incorrect behavior.
 */
void recomp_icall_fail_log(uint32_t va)
{
    fprintf(stderr, "[ICALL] Failed to resolve VA 0x%08X (total calls: %llu)\n",
            va, (unsigned long long)g_icall_count);

    /* Dump last 16 call targets from the ring buffer */
    fprintf(stderr, "  Recent ICALL targets:\n");
    for (int i = 0; i < 16; i++) {
        int idx = (g_icall_trace_idx - 16 + i) & 15;
        if (g_icall_trace[idx])
            fprintf(stderr, "    [%2d] 0x%08X\n", i, g_icall_trace[idx]);
    }
    fflush(stderr);
}

/* An indirect call whose target is not code: a null or wild function pointer.
 *
 * Skipping these is right -- calling a data address is worse -- but skipping
 * them *silently* is not. They almost always arrive inside a loop, so the
 * symptom is a hang with no output rather than a diagnosable null vtable call.
 *
 * Rate-limited per address: a spin can produce millions of these, and the
 * useful information is which addresses occur, not how often.
 */
void recomp_icall_not_code_log(uint32_t va)
{
    enum { SLOTS = 16 };
    static uint32_t seen[SLOTS];
    static uint64_t hits[SLOTS];
    static int count;
    int i;

    for (i = 0; i < count; i++)
        if (seen[i] == va)
            break;
    if (i == count) {
        if (count == SLOTS)
            return;
        seen[count] = va;
        hits[count] = 0;
        count++;
    }
    hits[i]++;
    /* Report at 1, 10, 100, 1000 ... rather than once. A single line says a
     * wild pointer was skipped; the progression says it is being skipped in a
     * loop, which is the difference between a curiosity and the reason the
     * title is hung. */
    {
        uint64_t n = hits[i];
        while (n >= 10 && n % 10 == 0)
            n /= 10;
        if (n != 1)
            return;
    }
    fprintf(stderr, "[ICALL] target 0x%08X is not code -- skipped %llu time(s) "
                    "(null or wild function pointer, at call #%llu)\n",
            va, (unsigned long long)hits[i],
            (unsigned long long)g_icall_count);
    fflush(stderr);
}

/* ?????? Untranslated instructions ?????????????????????????????????????????????????????????????????????????????????????????????????????????????????????????????????
 *
 * The lifter emits RECOMP_UNIMPL(text, va) at every instruction it has no
 * translation for, in place of the bare comment it used to leave. The
 * instruction is still a no-op; this only stops the omission being silent.
 * RECOMP_UNIMPL_TRAP=1 aborts at the first hit, at the guest address of the
 * cause rather than wherever the damage surfaces. */
#include <stdlib.h>

void recomp_unimpl(const char *text, uint32_t va)
{
    static int printed;
    static int stop = -1;               /* the title's timers come here hundreds of times a second */
    if (stop < 0) { const char *trap = getenv("RECOMP_UNIMPL_TRAP"); stop = trap && *trap && *trap != '0'; }

    if (printed < 50 || stop) {
        printed++;
        fprintf(stderr,
                "[UNIMPL] untranslated instruction REACHED: `%s` at 0x%08X"
                " (a no-op; set RECOMP_UNIMPL_TRAP=1 to stop here)\n",
                text, va);
        fflush(stderr);
    }
    if (stop) abort();
}

/* ---- ring-buffer consistency diagnostics (sub_002011D0) ---- */
#include <stdlib.h>
#ifdef _WIN32
#include <windows.h>
#endif
static uint32_t g_rl[256][14]; static unsigned g_rln; static volatile long g_rl_dumped;
void mvc2_ringlog(int tag, const uint32_t *v)
{
    unsigned k = (unsigned)InterlockedIncrement((volatile LONG*)&g_rln) - 1; uint32_t *e = g_rl[k & 255];
    e[0] = (uint32_t)tag; for (int i = 0; i < 12; i++) e[1+i] = v[i]; e[13] = GetCurrentThreadId();
    if (tag == 9 && InterlockedExchange(&g_rl_dumped, 1) == 0) {
        fprintf(stderr, "[RINGLOG] MISMATCH tag9 total=%u: cols tag obj tot14 A B base S ptr n tot12 esi esp cb tid\n", k+1);
        for (unsigned q = (k >= 40 ? k-40 : 0); q <= k; q++) { uint32_t *x = g_rl[q & 255];
            fprintf(stderr, "[RINGLOG] #%u t=%u obj=%08X tot10=%08X A=%08X B=%08X base=%08X S=%08X ptr=%08X n=%08X tot0C=%08X esi=%08X cb=%08X tid=%u ptroff=%08X\n", q, x[0], x[1], x[2], x[3], x[4], x[5], x[6], x[7], x[8], x[9], x[10], x[12], x[13], (x[7]-x[5])); }
        fflush(stderr);
    }
}

#define MVC2_G8(a) (*(volatile uint8_t *)((uint8_t *)g_xbox_mem_offset + (uint32_t)(a)))
extern ptrdiff_t g_xbox_mem_offset;
/* RECOMP_NO_CANCEL_GUARD=1 turns the P0 check off (A/B tests only). */
int mvc2_p0_off(void) { static int v = -1; if (v < 0) v = getenv("RECOMP_NO_CANCEL_GUARD") != NULL; return v; }
/* ---- P1 guards for the USB cancel DPC (sub_002C6908; see scripts/patch_gen.ps1) ---- */
void mvc2_cancel_notfound(uint32_t req, uint32_t ed)
{
    static volatile LONG n;
    LONG k = InterlockedIncrement(&n);
    if (k <= 20) {
        fprintf(stderr, "  [CANCELGUARD] req=%08X flags22=%02X ed=%08X ed_looks_real=%d: no TD for this request on the ED; cancel skipped (#%ld)\n", req, MVC2_G8(req + 0x22), ed, (ed >= 0x10000u && ed < 0x04000000u && !(ed & 15u)), (long)k);
        fflush(stderr);
    }
}
void mvc2_cancel_selflink(uint32_t req)
{
    static volatile LONG n;
    LONG k = InterlockedIncrement(&n);
    if (k <= 20) {
        fprintf(stderr, "  [CANCELGUARD] req=%08X flags22=%02X is linked to itself on the cancel list (same request queued twice); list ended (#%ld)\n", req, MVC2_G8(req + 0x22), (long)k);
        fflush(stderr);
    }
}

void mvc2_cancel_completed(uint32_t req)
{
    static volatile LONG n;
    LONG k = InterlockedIncrement(&n);
    if (k <= 20) {
        fprintf(stderr, "  [CANCELDONE] req=%08X already completed when XpCancelRequest ran; not queued on the cancel list (#%ld)\n", req, (long)k);
        fflush(stderr);
    }
}

void mvc2_cancel_seen(uint32_t req, uint32_t flags)
{
    static volatile LONG n;
    LONG k = InterlockedIncrement(&n);
    if (k <= 30) {
        fprintf(stderr, "  [XPCANCEL] #%ld req=%08X flags22=%02X\n", (long)k, req, flags);
        fflush(stderr);
    }
}

/* Diagnostic (patch_gen.ps1 -Hoplat): time from the controller publishing a done queue to the guest's completion routine (sub_002C685C) running. */
extern volatile ULONGLONG g_ohci_pub_tick;
void mvc2_done_hook(uint32_t td)
{
    static volatile LONG n;
    ULONGLONG d = GetTickCount64() - g_ohci_pub_tick;
    if (d >= 20 && InterlockedIncrement(&n) <= 40) {
        fprintf(stderr, "  [HOPLAT] td=%08X publish->guest completion %llu ms tid=%lu\n", td, (unsigned long long)d, (unsigned long)GetCurrentThreadId());
        fflush(stderr);
    }
}
