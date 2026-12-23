/* mvc2_diag.c - what a player's problem report needs, in every build, at no cost while the game plays.
 *
 *   log file      the player build copies everything it prints to data\logs\mvc2-<date>-<time>.log beside the game
 *                 and passes it on to the original stdout/stderr, which RecompLauncher captures for its crash report.
 *                 The last 20 runs are kept (60 MB at most), a log stops taking routine lines at 20 MB, the long per-texture and
 *                 per-method tables are left out, and the Windows user name is replaced by %USERPROFILE%/%USERNAME%.
 *   [BUILD]       one line at start: version, symbol-file id, Windows, CPU, GPU, memory.
 *   [PERF]        every 10 s: frame rate, the game's and the whole PC's CPU load, the load on the game's core and the
 *                 driver time (DPC, interrupts) there, the busiest threads. [POWER] once: power plan, battery or not.
 *   [VIDEO]       every video setting in effect, the window size and the monitor's refresh rate: once when the game
 *                 is up, when a setting changes during play (the settings menu closing with something changed, F11 or
 *                 Alt+Enter: mvc2_overlay.c), and in every freeze or crash report. Nothing polls for it.
 *   [FREEZE]      no frame for 10 s while no menu is open: every thread's call stack as module+offset (and symbol, when
 *                 a .pdb is beside the exe), the streaming worker's state and the resume tokens; again 20 s later; a
 *                 line when frames move again. scripts/symbolize_log.py turns the offsets into function names with the
 *                 release's kept .pdb (out\symbols\<version>), and every generated function is named after its guest
 *                 address (sub_XXXXXXXX), so a stack is the guest call chain.
 *   [CRASH]       a fatal exception nothing handled: code, where, call stack (main.c's VEH prints access violations).
 *
 * The thread stacks are taken by suspending one thread at a time, reading its registers and unwinding with ntdll's
 * RtlVirtualUnwind (no heap, no dbghelp while it is suspended), then resuming it before anything is printed. Output goes
 * through WriteFile, never the C runtime's stream lock, which a stuck thread may hold. */
#include <windows.h>
#include <dbghelp.h>
#include <io.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <tlhelp32.h>
#include "mvc2_diag.h"

extern uint32_t mvc2_gpu_flips(void);
extern int mvc2_overlay_active(void);
extern void xbox_rt_dump(void);
extern void mvc2_overlay_video_line(char *out, size_t n);
extern void mvc2_overlay_log_video(const char *why);
extern ptrdiff_t g_xbox_mem_offset;

#define LOG_KEEP 20                 /* runs kept, this one included: in a room every match is a run of its own */
#define LOG_ALL  (60u << 20)        /* and together at most this much, besides this one */
#define LOG_CAP  (20u << 20)        /* after this, only reports and errors */
#define MAX_FRAMES 24

/* ---- output that never takes the C runtime's lock ------------------------------------------------------------------ */
static void put(const char *s) { DWORD n; WriteFile(GetStdHandle(STD_ERROR_HANDLE), s, (DWORD)strlen(s), &n, NULL); }

static void putf(const char *fmt, ...)
{
    char line[1024];
    va_list a;
    va_start(a, fmt);
    vsnprintf(line, sizeof line, fmt, a);
    va_end(a);
    put(line);
}

/* ---- where an address is ------------------------------------------------------------------------------------------ */
static int s_have_pdb = -1;

static int have_pdb(void)
{
    if (s_have_pdb < 0) {
        IMAGEHLP_MODULE64 m;
        char buf[sizeof(SYMBOL_INFO) + 64];
        SYMBOL_INFO *sym = (SYMBOL_INFO *)buf;
        DWORD64 d = 0, base = (DWORD64)(uintptr_t)GetModuleHandleA(NULL);
        /* Symbols load on first use (SYMOPT_DEFERRED_LOADS), so look one up before asking what kind they are. Only
         * a .pdb counts: without one dbghelp falls back on the exe's exports (the two GPU-preference names in
         * main.c) and would name every address after them. */
        memset(buf, 0, sizeof buf);
        sym->SizeOfStruct = sizeof(SYMBOL_INFO);
        sym->MaxNameLen = 63;
        SymFromAddr(GetCurrentProcess(), base + 0x1000, &d, sym);
        memset(&m, 0, sizeof m);
        m.SizeOfStruct = sizeof m;
        s_have_pdb = SymGetModuleInfo64(GetCurrentProcess(), base, &m) && (m.SymType == SymPdb);
    }
    return s_have_pdb;
}

void mvc2_diag_where(const void *addr, char *out, size_t n)
{
    HMODULE mod = NULL;
    char path[MAX_PATH], *name;
    size_t len;

    if (!GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                            (LPCSTR)addr, &mod) || !GetModuleFileNameA(mod, path, sizeof path)) {
        snprintf(out, n, "0x%llX", (unsigned long long)(uintptr_t)addr);
        return;
    }
    name = strrchr(path, '\\');
    name = name ? name + 1 : path;
    if (strchr(name, '.')) *strrchr(name, '.') = 0;
    snprintf(out, n, "%s+0x%llX", name, (unsigned long long)((uintptr_t)addr - (uintptr_t)mod));
    len = strlen(out);
    if (mod == GetModuleHandleA(NULL) && have_pdb() && len + 8 < n) {
        char buf[sizeof(SYMBOL_INFO) + 128];
        SYMBOL_INFO *sym = (SYMBOL_INFO *)buf;
        DWORD64 d = 0;
        memset(buf, 0, sizeof buf);
        sym->SizeOfStruct = sizeof(SYMBOL_INFO);
        sym->MaxNameLen = 127;
        if (SymFromAddr(GetCurrentProcess(), (DWORD64)(uintptr_t)addr, &d, sym))
            snprintf(out + len, n - len, " (%s+0x%llX)", sym->Name, (unsigned long long)d);
    }
}

/* Unwind a captured context. Reads the other thread's stack only; no locks beyond ntdll's function-table lookup. */
static int unwind(CONTEXT *ctx, DWORD64 *pcs, int max)
{
    int d = 0;
    while (d < max && ctx->Rip) {
        DWORD64 base = 0;
        PRUNTIME_FUNCTION f;
        pcs[d++] = ctx->Rip;
        f = RtlLookupFunctionEntry(ctx->Rip, &base, NULL);
        if (!f) {                                   /* a leaf: the return address is on top of the stack */
            __try { ctx->Rip = *(const DWORD64 *)ctx->Rsp; } __except (EXCEPTION_EXECUTE_HANDLER) { break; }
            ctx->Rsp += 8;
        } else {
            PVOID hd = NULL;
            DWORD64 ef = 0;
            __try { RtlVirtualUnwind(UNW_FLAG_NHANDLER, base, ctx->Rip, f, ctx, &hd, &ef, NULL); }
            __except (EXCEPTION_EXECUTE_HANDLER) { break; }
        }
    }
    return d;
}

static void put_stack(const char *tag, DWORD tid, const DWORD64 *pcs, int n)
{
    char line[4096], where[200];
    int len = snprintf(line, sizeof line, "%s thread %lu:", tag, (unsigned long)tid), i;
    for (i = 0; i < n && len < (int)sizeof line - 220; i++) {
        mvc2_diag_where((const void *)(uintptr_t)pcs[i], where, sizeof where);
        len += snprintf(line + len, sizeof line - len, "%s %s", i ? " <" : "", where);
    }
    snprintf(line + len, sizeof line - len, "\n");
    put(line);
}

/* ---- the log file -------------------------------------------------------------------------------------------------- */
static HANDLE s_file = INVALID_HANDLE_VALUE;    /* this run's log */
static HANDLE s_orig;                           /* where stderr went before (a launcher's pipe, or nothing) */
static HANDLE s_rd, s_wr;                       /* the pipe stdout and stderr now write into */
static DWORD  s_tee_tid, s_watch_tid;
static volatile LONG s_tee_busy;
static unsigned long long s_file_bytes;
static int s_capped;
static char s_profile[MAX_PATH], s_user[128];
static size_t s_profile_len, s_user_len;

static int starts(const char *s, size_t n, const char *p)
{
    size_t k = strlen(p);
    return n >= k && !memcmp(s, p, k);
}

static int important(const char *s, size_t n)
{
    static const char *const keys[] = { "[CRASH]", "[FREEZE]", "[BUILD]", "ERROR", "[FATAL]", "[LOG]" };
    size_t i, k;
    for (i = 0; i < sizeof keys / sizeof keys[0]; i++)
        for (k = 0; k + strlen(keys[i]) <= n; k++)
            if (!memcmp(s + k, keys[i], strlen(keys[i]))) return 1;
    return 0;
}

/* Copy a line, putting %USERPROFILE% for the profile folder and %USERNAME% for the name between path separators. */
static size_t scrub(const char *in, size_t n, char *out, size_t cap)
{
    size_t i = 0, o = 0;
    while (i < n && o + 16 < cap) {
        if (s_profile_len && i + s_profile_len <= n && !_strnicmp(in + i, s_profile, s_profile_len)) {
            memcpy(out + o, "%USERPROFILE%", 13); o += 13; i += s_profile_len; continue;
        }
        if (s_user_len && (in[i] == '\\' || in[i] == '/') && i + 1 + s_user_len < n &&
            !_strnicmp(in + i + 1, s_user, s_user_len) && (in[i + 1 + s_user_len] == '\\' || in[i + 1 + s_user_len] == '/')) {
            out[o++] = in[i];
            memcpy(out + o, "%USERNAME%", 10); o += 10; i += 1 + s_user_len; continue;
        }
        out[o++] = in[i++];
    }
    return o;
}

static void emit(const char *line, size_t n)
{
    static char clean[8192 + 64];
    DWORD w;
    size_t m;

    /* The long per-texture and per-method tables say nothing a report needs and are most of the bytes. */
    if (starts(line, n, "  [TEXUSE]") || starts(line, n, "  [GPU]   0x"))
        return;
    m = scrub(line, n, clean, sizeof clean);
    if (s_orig && !WriteFile(s_orig, clean, (DWORD)m, &w, NULL))
        s_orig = NULL;                              /* the reader went away; keep the file going */
    if (s_file == INVALID_HANDLE_VALUE)
        return;
    if (s_file_bytes > LOG_CAP && !important(clean, m)) {
        if (!s_capped) {
            static const char note[] = "[LOG] this log reached 20 MB: from here on only reports and errors are kept\n";
            s_capped = 1;
            WriteFile(s_file, note, sizeof note - 1, &w, NULL);
        }
        return;
    }
    if (WriteFile(s_file, clean, (DWORD)m, &w, NULL))
        s_file_bytes += w;
}

static DWORD WINAPI tee_thread(LPVOID p)
{
    static char buf[65536], line[8192];
    size_t ln = 0;
    DWORD idle = 0;
    (void)p;
    for (;;) {
        DWORD avail = 0, got = 0, i;
        if (!PeekNamedPipe(s_rd, NULL, 0, NULL, &avail, NULL))
            return 0;
        if (!avail) {
            /* A line with no end yet goes out once nothing more has come for a moment, so the last words before a
             * crash are not held back. */
            if (ln && ++idle >= 10) { emit(line, ln); ln = 0; }
            if (!ln) InterlockedExchange(&s_tee_busy, 0);
            Sleep(20);
            continue;
        }
        idle = 0;
        InterlockedExchange(&s_tee_busy, 1);
        if (!ReadFile(s_rd, buf, avail < sizeof buf ? avail : sizeof buf, &got, NULL))
            return 0;
        for (i = 0; i < got; i++) {
            line[ln++] = buf[i];
            if (buf[i] == '\n' || ln == sizeof line) { emit(line, ln); ln = 0; }
        }
    }
}

static int by_name(const void *a, const void *b) { return strcmp((const char *)a, (const char *)b); }

static void prune_logs(const char *dir)
{
    static char names[256][MAX_PATH];
    uint64_t all = 0;
    char pat[MAX_PATH], path[MAX_PATH];
    WIN32_FIND_DATAA fd;
    HANDLE h;
    int n = 0, i;

    snprintf(pat, sizeof pat, "%s\\mvc2-*.log", dir);
    h = FindFirstFileA(pat, &fd);
    if (h == INVALID_HANDLE_VALUE)
        return;
    do {
        if (n < 256) snprintf(names[n++], MAX_PATH, "%s", fd.cFileName);
    } while (FindNextFileA(h, &fd));
    FindClose(h);
    qsort(names, n, MAX_PATH, by_name);             /* the names are dates, so this is oldest first */
    for (i = n - 1; i >= 0; i--) {                  /* from the newest: what is past the number or the size goes */
        WIN32_FILE_ATTRIBUTE_DATA fa;
        snprintf(path, sizeof path, "%s\\%s", dir, names[i]);
        if (GetFileAttributesExA(path, GetFileExInfoStandard, &fa)) all += fa.nFileSizeLow;
        if (n - i <= LOG_KEEP - 1 && all <= LOG_ALL) continue;
        /* Not one still being written: the room's own log is older than its matches' games'. */
        h = CreateFileA(path, GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_DELETE, NULL, OPEN_EXISTING, 0, NULL);
        if (h == INVALID_HANDLE_VALUE) continue;
        CloseHandle(h);
        DeleteFileA(path);
    }
}

void mvc2_diag_log_start(const char *data_dir)
{
    char dir[MAX_PATH], path[MAX_PATH];
    SYSTEMTIME st;
    int fd;

    if (!GetEnvironmentVariableA("USERPROFILE", s_profile, sizeof s_profile)) s_profile[0] = 0;
    if (!GetEnvironmentVariableA("USERNAME", s_user, sizeof s_user)) s_user[0] = 0;
    s_profile_len = strlen(s_profile);
    s_user_len = strlen(s_user);
    if (s_profile_len < 4) s_profile_len = 0;       /* never blank out something as short as "C:\" */
    if (s_user_len < 2) s_user_len = 0;

    snprintf(dir, sizeof dir, "%s\\logs", data_dir);
    CreateDirectoryA(dir, NULL);
    prune_logs(dir);
    GetLocalTime(&st);
    snprintf(path, sizeof path, "%s\\mvc2-%04d%02d%02d-%02d%02d%02d.log", dir, st.wYear, st.wMonth, st.wDay, st.wHour,
             st.wMinute, st.wSecond);
    {   /* the room's window and its game can start in the same second */
        int k;
        for (k = 2; ; k++) {
            s_file = CreateFileA(path, GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_DELETE, NULL, CREATE_NEW,
                                 FILE_ATTRIBUTE_NORMAL, NULL);
            if (s_file != INVALID_HANDLE_VALUE || GetLastError() != ERROR_FILE_EXISTS || k > 9) break;
            snprintf(path, sizeof path, "%s\\mvc2-%04d%02d%02d-%02d%02d%02d-%d.log", dir, st.wYear, st.wMonth, st.wDay,
                     st.wHour, st.wMinute, st.wSecond, k);
        }
    }

    /* stdout and stderr both into one pipe; the tee thread writes each line to the file and to the old stderr (or the
     * old stdout, when only that was connected). */
    s_orig = GetStdHandle(STD_ERROR_HANDLE);
    if (s_orig == INVALID_HANDLE_VALUE || !s_orig || GetFileType(s_orig) == FILE_TYPE_UNKNOWN)
        s_orig = GetStdHandle(STD_OUTPUT_HANDLE);
    if (s_orig == INVALID_HANDLE_VALUE || !s_orig || GetFileType(s_orig) == FILE_TYPE_UNKNOWN)
        s_orig = NULL;
    /* Our own copy: _dup2 below closes the handle behind fd 1 and 2, which is this one. */
    if (s_orig && !DuplicateHandle(GetCurrentProcess(), s_orig, GetCurrentProcess(), &s_orig, 0, FALSE,
                                   DUPLICATE_SAME_ACCESS))
        s_orig = NULL;
    if (!CreatePipe(&s_rd, &s_wr, NULL, 1 << 20))
        return;                                     /* no pipe: output goes where it always did, no file */
    if (_fileno(stdout) < 0) freopen("NUL", "w", stdout);
    if (_fileno(stderr) < 0) freopen("NUL", "w", stderr);
    fd = _open_osfhandle((intptr_t)s_wr, _O_WRONLY | _O_BINARY);
    if (fd < 0)
        return;
    _dup2(fd, _fileno(stdout));
    _dup2(fd, _fileno(stderr));
    SetStdHandle(STD_OUTPUT_HANDLE, s_wr);
    SetStdHandle(STD_ERROR_HANDLE, s_wr);
    CloseHandle(CreateThread(NULL, 0, tee_thread, NULL, 0, &s_tee_tid));
    atexit(mvc2_diag_flush);
}

void mvc2_diag_flush(void)
{
    int i;
    fflush(stdout);
    fflush(stderr);
    if (!s_rd)
        return;
    for (i = 0; i < 100; i++) {                     /* up to a second for the tee to catch up */
        DWORD avail = 0;
        if (!PeekNamedPipe(s_rd, NULL, 0, NULL, &avail, NULL) || (!avail && !s_tee_busy))
            break;
        Sleep(10);
    }
    if (s_file != INVALID_HANDLE_VALUE)
        FlushFileBuffers(s_file);
}

/* ---- [BUILD] ------------------------------------------------------------------------------------------------------- */
void mvc2_diag_build_line(void)
{
    char ver[32] = "dev", pdb[64] = "none", cpu[96] = "?", gpu[128] = "?", os[64] = "?", disp[16] = "";
    BYTE *base = (BYTE *)GetModuleHandleA(NULL);
    IMAGE_NT_HEADERS *nt = (IMAGE_NT_HEADERS *)(base + ((IMAGE_DOS_HEADER *)base)->e_lfanew);
    IMAGE_DATA_DIRECTORY dd = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_DEBUG];
    MEMORYSTATUSEX ms;
    DISPLAY_DEVICEA dev;
    HRSRC r;
    DWORD i, sz;

    /* version: the exe's own version resource (resources/mvc2.rc, set by build_installer.py) */
    if ((r = FindResourceA(NULL, MAKEINTRESOURCEA(1), RT_VERSION)) != NULL) {
        const BYTE *v = (const BYTE *)LockResource(LoadResource(NULL, r));
        DWORD n = SizeofResource(NULL, r), k;
        for (k = 0; v && k + 52 <= n; k += 4)       /* VS_FIXEDFILEINFO starts with 0xFEEF04BD */
            if (*(const DWORD *)(v + k) == 0xFEEF04BDu) {
                const VS_FIXEDFILEINFO *f = (const VS_FIXEDFILEINFO *)(v + k);
                snprintf(ver, sizeof ver, "%u.%u.%u", HIWORD(f->dwFileVersionMS), LOWORD(f->dwFileVersionMS),
                         HIWORD(f->dwFileVersionLS));
                break;
            }
    }
    /* the .pdb this exe was linked with: what scripts/symbolize_log.py matches */
    for (i = 0; dd.VirtualAddress && i < dd.Size / sizeof(IMAGE_DEBUG_DIRECTORY); i++) {
        const IMAGE_DEBUG_DIRECTORY *d = (const IMAGE_DEBUG_DIRECTORY *)(base + dd.VirtualAddress) + i;
        if (d->Type == IMAGE_DEBUG_TYPE_CODEVIEW && d->AddressOfRawData) {
            const BYTE *cv = base + d->AddressOfRawData;
            if (*(const DWORD *)cv == 0x53445352u) {        /* "RSDS" */
                const GUID *g = (const GUID *)(cv + 4);
                snprintf(pdb, sizeof pdb, "%08lX%04X%04X%02X%02X%02X%02X%02X%02X%02X%02X%lX", g->Data1, g->Data2,
                         g->Data3, g->Data4[0], g->Data4[1], g->Data4[2], g->Data4[3], g->Data4[4], g->Data4[5],
                         g->Data4[6], g->Data4[7], *(const DWORD *)(cv + 20));
            }
        }
    }
    { HKEY k;
      if (!RegOpenKeyExA(HKEY_LOCAL_MACHINE, "HARDWARE\\DESCRIPTION\\System\\CentralProcessor\\0", 0, KEY_READ, &k)) {
          sz = sizeof cpu; RegQueryValueExA(k, "ProcessorNameString", NULL, NULL, (BYTE *)cpu, &sz); RegCloseKey(k);
          for (sz = (DWORD)strlen(cpu); sz && cpu[sz - 1] == ' '; ) cpu[--sz] = 0; }
      if (!RegOpenKeyExA(HKEY_LOCAL_MACHINE, "SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion", 0, KEY_READ, &k)) {
          char build[16] = "?", name[64] = "Windows"; DWORD ubr = 0;
          sz = sizeof build; RegQueryValueExA(k, "CurrentBuild", NULL, NULL, (BYTE *)build, &sz);
          sz = sizeof name; RegQueryValueExA(k, "ProductName", NULL, NULL, (BYTE *)name, &sz);
          sz = sizeof disp; RegQueryValueExA(k, "DisplayVersion", NULL, NULL, (BYTE *)disp, &sz);
          sz = sizeof ubr; RegQueryValueExA(k, "UBR", NULL, NULL, (BYTE *)&ubr, &sz);
          /* ProductName says "Windows 10" on Windows 11 too; build 22000 and later is 11 */
          if (atoi(build) >= 22000 && !strncmp(name, "Windows 10", 10)) name[9] = '1';
          snprintf(os, sizeof os, "%s %s (%s.%lu)", name, disp, build, (unsigned long)ubr);
          RegCloseKey(k); } }
    memset(&dev, 0, sizeof dev);
    dev.cb = sizeof dev;
    for (i = 0; EnumDisplayDevicesA(NULL, i, &dev, 0); i++)
        if (dev.StateFlags & DISPLAY_DEVICE_PRIMARY_DEVICE) { snprintf(gpu, sizeof gpu, "%s", dev.DeviceString); break; }
    ms.dwLength = sizeof ms;
    GlobalMemoryStatusEx(&ms);
    { SYSTEM_INFO si; GetSystemInfo(&si);
      putf("[BUILD] mvc2_recomp %s, symbols %s | %s | %s, %lu logical CPUs | display %s | %llu GB\n", ver, pdb, os, cpu,
           (unsigned long)si.dwNumberOfProcessors, gpu, (unsigned long long)((ms.ullTotalPhys + (1ull << 29)) >> 30)); }
}

/* ---- [VIDEO] ------------------------------------------------------------------------------------------------------- */
static void video_line(const char *why)
{
    char line[600];
    SYSTEMTIME st;
    GetLocalTime(&st);
    mvc2_overlay_video_line(line, sizeof line);
    putf("[VIDEO] %02d:%02d:%02d %s: %s\n", st.wHour, st.wMinute, st.wSecond, why, line);
}

/* ---- for the room's server ------------------------------------------------------------------------------------------
 * A crash or a freeze in one line, added to <data>\\problem.txt: the room's window sends it to the server's log, at once
 * when it is up, else when this player next joins one (mvc2_room.c, problem_send). What, where in the program, which
 * match and frame; nothing about the PC or the player. Safe in a crash: no C runtime files. */
static void problem_note(const char *what)
{
    extern const char *mvc2_data_dir(void);
    extern uint32_t mvc2_room_build(void), mvc2_room_match_now(void), mvc2_net_frame_now(void);
    char path[MAX_PATH], line[400];
    uint32_t m = mvc2_room_match_now();
    LARGE_INTEGER sz;
    SYSTEMTIME st;
    DWORD w;
    HANDLE h;
    int n;
    GetSystemTime(&st);
    n = snprintf(line, sizeof line, "%04d-%02d-%02d %02d:%02d UTC, build %08x, ", st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute,
                 mvc2_room_build());
    if (m) n += snprintf(line + n, sizeof line - n, "match %u, frame %u: ", m, mvc2_net_frame_now());
    snprintf(line + n, sizeof line - n, "%.250s\r\n", what);
    snprintf(path, sizeof path, "%s\\problem.txt", mvc2_data_dir());
    h = CreateFileA(path, FILE_APPEND_DATA, FILE_SHARE_READ, NULL, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) return;
    if (GetFileSizeEx(h, &sz) && sz.QuadPart < 2000) WriteFile(h, line, (DWORD)strlen(line), &w, NULL);
    CloseHandle(h);
}

/* ---- [FREEZE] ------------------------------------------------------------------------------------------------------ */
static ULONGLONG s_t0;

static void guest_state(int verbose)
{
    const uint8_t *gm = (const uint8_t *)g_xbox_mem_offset;
    uint32_t a[14];
    int k;

    if (!gm) return;
    /* The streaming worker (sub_002000A0) and its handshake with the main thread (sub_001FFF80): 593BAC is the "pass
     * wanted" flag the worker clears, 593BB8 its pass counter, 593BD8 the stop request. */
    __try { for (k = 0; k < 14; k++) a[k] = *(const volatile uint32_t *)(gm + 0x593BA8u + 4u * k); }
    __except (EXCEPTION_EXECUTE_HANDLER) { memset(a, 0xEE, sizeof a); }
    putf("[FREEZE] streaming 593BA8..593BDC: %08X %08X %08X %08X %08X %08X %08X %08X %08X %08X %08X %08X %08X %08X\n",
         a[0], a[1], a[2], a[3], a[4], a[5], a[6], a[7], a[8], a[9], a[10], a[11], a[12], a[13]);
    { extern const char *mvc2_ring_error_line(void); const char *e = mvc2_ring_error_line(); if (e) putf("%s\n", e); }
    if (!verbose) return;
    { /* [STALLD3D]: the D3D pushbuffer-space wait (sub_002895C0: KeWait on device+0x1964) */
        extern volatile uint32_t *xbox_Nv2aRegPtr(uint32_t offset);
        char line[512];
        uint32_t dev = 0, a17 = 0, a4 = 0, g1 = 0, g2 = 0, ev[6] = {0}, df[11] = {0};
        __try {
            dev = *(const volatile uint32_t *)(gm + 0x2930F8u);
            if (dev > 0x10000u && dev < 0x04000000u) {
                a17 = *(const volatile uint32_t *)(gm + dev + 0x17BCu);
                if (a17 >= 0xFD000000u) { volatile uint32_t *p = xbox_Nv2aRegPtr(a17 - 0xFD000000u + 0x44u); if (p) g1 = *p; }
                else if (a17 > 0x10000u && a17 < 0x04000000u) g1 = *(const volatile uint32_t *)(gm + a17 + 0x44u);
                a4 = *(const volatile uint32_t *)(gm + dev + 0x4F8u);
                if (a4 >= 0xFD000000u) { volatile uint32_t *p = xbox_Nv2aRegPtr(a4 - 0xFD000000u + 0x324Cu); if (p) g2 = *p; }
                else if (a4 > 0x10000u && a4 < 0x04000000u) g2 = *(const volatile uint32_t *)(gm + a4 + 0x324Cu);
                for (k = 0; k < 6; k++) ev[k] = *(const volatile uint32_t *)(gm + 0x294A64u + 4u * k);
                { static const uint32_t o[11] = {0x00,0x24,0x28,0x2C,0x30,0x40,0x15AC,0x1DF8,0x1960,0x1FD8,0x1964};
                  for (k = 0; k < 11; k++) df[k] = *(const volatile uint32_t *)(gm + dev + o[k]); }
            }
        } __except (EXCEPTION_EXECUTE_HANDLER) { dev = 0xEEEEEEEEu; }
        putf("[STALLD3D] dev=%08X dev+17BC=%08X dev+4F8=%08X GET(usr)=%08X GET(324C)=%08X\n", dev, a17, a4, g1, g2);
        putf("[STALLD3D] KEVENT@294A64: %08X %08X %08X %08X %08X %08X\n", ev[0], ev[1], ev[2], ev[3], ev[4], ev[5]);
        putf("[STALLD3D] dev+00/24/28/2C/30/40/15AC/1DF8/1960/1FD8/1964: %08X %08X %08X %08X %08X %08X %08X %08X %08X %08X %08X\n",
             df[0], df[1], df[2], df[3], df[4], df[5], df[6], df[7], df[8], df[9], df[10]);
        { static const uint32_t r[] = {0x100,0x140,0x400100,0x400140,0x400B10,0x100410,0x3240,0x3244,0x800040,0x800044,0x600100,0x600140};
          int n = snprintf(line, sizeof line, "[STALLD3D] NV2A");
          for (k = 0; k < (int)(sizeof r / sizeof r[0]); k++) { volatile uint32_t *p = xbox_Nv2aRegPtr(r[k]);
              n += p ? snprintf(line + n, sizeof line - n, " %X=%08X", (unsigned)r[k], (unsigned)*p)
                     : snprintf(line + n, sizeof line - n, " %X=n/a", (unsigned)r[k]); }
          snprintf(line + n, sizeof line - n, "\n"); put(line); }
    }
}

static void dump_threads(void)
{
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
    THREADENTRY32 te;
    DWORD me = GetCurrentThreadId(), pid = GetCurrentProcessId();
    BOOL ok;

    if (snap == INVALID_HANDLE_VALUE) return;
    te.dwSize = sizeof te;
    for (ok = Thread32First(snap, &te); ok; ok = Thread32Next(snap, &te)) {
        DWORD64 pcs[MAX_FRAMES];
        CONTEXT ctx;
        HANDLE th;
        int n = 0;
        if (te.th32OwnerProcessID != pid || te.th32ThreadID == me || te.th32ThreadID == s_tee_tid) continue;
        th = OpenThread(THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT | THREAD_QUERY_INFORMATION, FALSE, te.th32ThreadID);
        if (!th) continue;
        if (SuspendThread(th) != (DWORD)-1) {
            memset(&ctx, 0, sizeof ctx);
            ctx.ContextFlags = CONTEXT_FULL;
            if (GetThreadContext(th, &ctx))
                n = unwind(&ctx, pcs, MAX_FRAMES);
            ResumeThread(th);
        }
        CloseHandle(th);
        if (n) put_stack("[FREEZE]", te.th32ThreadID, pcs, n);
    }
    CloseHandle(snap);
}

static void freeze_report(unsigned secs, uint32_t frames, int verbose)
{
    putf("[FREEZE] no new frame for %u s (frames so far %u, %lu s since start)\n", secs, frames,
         (unsigned long)((GetTickCount64() - s_t0) / 1000));
    mvc2_diag_build_line();
    video_line("at the freeze");
    guest_state(verbose);
    dump_threads();
    if (verbose) { extern void xbox_SwMethodDump(FILE *f); xbox_SwMethodDump(stderr); fflush(stderr); }
    xbox_rt_dump();                                 /* fprintf: last, in case a stuck thread holds the stream lock */
    fflush(stderr);
    put("[FREEZE] end of report\n");
    mvc2_diag_flush();
}

static unsigned s_freeze_secs;
static int s_verbose;

/* ---- [PERF] -------------------------------------------------------------------------------------------------------
 * Every 10 s: the frame rate, how much of the PC the game uses and how busy the whole PC is, the load on the core the
 * game's own threads run on (they share one, as on the console) including the time Windows spends there on drivers
 * (DPC and interrupt time), and the game's busiest threads. When the frame rate drops, this says whether the game is
 * short of CPU time (its core busy with other work), one of its own threads is saturated, or neither. Thread start
 * addresses are module+offset like the stacks (scripts/symbolize_log.py names them). Costs one thread walk per 10 s. */
typedef struct { LARGE_INTEGER idle, kernel, user, dpc, isr; ULONG isr_count; } CorePerf;   /* SYSTEM_PROCESSOR_PERFORMANCE_INFORMATION */
typedef LONG (WINAPI *NtQSI)(ULONG, PVOID, ULONG, PULONG);
typedef LONG (WINAPI *NtQIT)(HANDLE, ULONG, PVOID, ULONG, PULONG);
extern DWORD_PTR xbox_GuestCpuMask(void);

#define PERF_MAX_THREADS 128
static struct { DWORD tid; ULONGLONG cpu; } s_thr[PERF_MAX_THREADS];
static int s_nthr;

static ULONGLONG ft64(FILETIME f) { return ((ULONGLONG)f.dwHighDateTime << 32) | f.dwLowDateTime; }

static void perf_line(double secs, uint32_t frames)
{
    static NtQSI qsi;
    static NtQIT qit;
    static CorePerf prev_core[64];
    static ULONGLONG prev_proc, prev_sys_busy, prev_sys_total;
    static int primed;
    struct { DWORD tid; ULONGLONG d; void *start; } top[5];
    CorePerf core[64];
    FILETIME c, e, k, u, si, sk, su;
    ULONGLONG proc, sys_busy, sys_total, wall = (ULONGLONG)(secs * 1e7);
    DWORD_PTR gmask = xbox_GuestCpuMask();
    int ncpu, gcore = -1, i, j, n = 0, newn = 0;
    char line[1600], where[160];
    HANDLE snap;
    THREADENTRY32 te;
    static DWORD newtid[PERF_MAX_THREADS];
    static ULONGLONG newcpu[PERF_MAX_THREADS];
    SYSTEM_INFO sinfo;

    if (!qsi) {
        HMODULE nt = GetModuleHandleA("ntdll.dll");
        qsi = (NtQSI)GetProcAddress(nt, "NtQuerySystemInformation");
        qit = (NtQIT)GetProcAddress(nt, "NtQueryInformationThread");
    }
    GetSystemInfo(&sinfo);
    ncpu = (int)sinfo.dwNumberOfProcessors;
    if (ncpu > 64) ncpu = 64;
    for (i = 0; gmask && i < 64; i++) if ((gmask >> i) & 1) { gcore = i; break; }

    GetProcessTimes(GetCurrentProcess(), &c, &e, &k, &u);
    proc = ft64(k) + ft64(u);
    GetSystemTimes(&si, &sk, &su);
    sys_total = ft64(sk) + ft64(su);                /* kernel includes idle */
    sys_busy = sys_total - ft64(si);
    memset(core, 0, sizeof core);
    if (qsi) qsi(8, core, (ULONG)(sizeof(CorePerf) * ncpu), NULL);   /* SystemProcessorPerformanceInformation */

    /* the game's threads: CPU time since the last line, busiest first */
    memset(top, 0, sizeof top);
    snap = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
    te.dwSize = sizeof te;
    if (snap != INVALID_HANDLE_VALUE) {
        BOOL ok;
        for (ok = Thread32First(snap, &te); ok; ok = Thread32Next(snap, &te)) {
            HANDLE th;
            FILETIME tc, tx, tk, tu;
            ULONGLONG cpu, d = 0;
            void *start = NULL;
            if (te.th32OwnerProcessID != GetCurrentProcessId()) continue;
            th = OpenThread(THREAD_QUERY_INFORMATION, FALSE, te.th32ThreadID);
            if (!th) continue;
            if (GetThreadTimes(th, &tc, &tx, &tk, &tu)) {
                cpu = ft64(tk) + ft64(tu);
                for (j = 0; j < s_nthr; j++) if (s_thr[j].tid == te.th32ThreadID) { d = cpu - s_thr[j].cpu; break; }
                if (j == s_nthr) d = 0;              /* new since the last line: counted from the next one */
                if (newn < PERF_MAX_THREADS) { newtid[newn] = te.th32ThreadID; newcpu[newn] = cpu; newn++; }
                if (qit) qit(th, 9, &start, sizeof start, NULL);   /* ThreadQuerySetWin32StartAddress */
                for (j = 0; j < 5; j++)
                    if (d > top[j].d) {
                        memmove(&top[j + 1], &top[j], sizeof top[0] * (4 - j));
                        top[j].tid = te.th32ThreadID; top[j].d = d; top[j].start = start;
                        break;
                    }
            }
            CloseHandle(th);
        }
        CloseHandle(snap);
    }
    for (j = 0; j < newn; j++) { s_thr[j].tid = newtid[j]; s_thr[j].cpu = newcpu[j]; }
    s_nthr = newn;

    if (primed && wall) {
        double game = 100.0 * (double)(proc - prev_proc) / (double)wall / ncpu;
        double pc = sys_total > prev_sys_total ? 100.0 * (double)(sys_busy - prev_sys_busy) / (double)(sys_total - prev_sys_total) : 0;
        n = snprintf(line, sizeof line, "[PERF] %.1f fps | game %.0f%% of the PC, whole PC %.0f%% busy (%d cores)",
                     frames / secs, game, pc, ncpu);
        if (gcore >= 0 && gcore < ncpu) {
            CorePerf *a = &core[gcore], *b = &prev_core[gcore];
            double tot = (double)((a->kernel.QuadPart + a->user.QuadPart) - (b->kernel.QuadPart + b->user.QuadPart));
            if (tot > 0)
                n += snprintf(line + n, sizeof line - n, " | game core cpu %d: %.0f%% busy, drivers %.0f%% DPC + %.0f%% interrupts",
                              gcore, 100.0 * (tot - (double)(a->idle.QuadPart - b->idle.QuadPart)) / tot,
                              100.0 * (double)(a->dpc.QuadPart - b->dpc.QuadPart) / tot,
                              100.0 * (double)(a->isr.QuadPart - b->isr.QuadPart) / tot);
        }
        {
            extern unsigned long long xbox_FilePreloadServed(void);
            n += snprintf(line + n, sizeof line - n, " | game files read from memory %llu MB", xbox_FilePreloadServed() >> 20);
        }
        n += snprintf(line + n, sizeof line - n, " | busiest threads (%% of one core):");
        for (j = 0; j < 5 && top[j].d && n < (int)sizeof line - 200; j++) {
            mvc2_diag_where(top[j].start, where, sizeof where);
            n += snprintf(line + n, sizeof line - n, " %s %.0f%%", where, 100.0 * (double)top[j].d / (double)wall);
        }
        snprintf(line + n, sizeof line - n, "\n");
        put(line);
    }
    memcpy(prev_core, core, sizeof core);
    prev_proc = proc; prev_sys_busy = sys_busy; prev_sys_total = sys_total;
    primed = 1;
}

/* Once at start: the Windows power plan and whether the PC runs on battery (a saving plan or battery caps the CPU). */
static void power_line(void)
{
    typedef DWORD (WINAPI *GetScheme)(HKEY, GUID **);
    typedef DWORD (WINAPI *ReadName)(HKEY, const GUID *, const GUID *, const GUID *, UCHAR *, DWORD *);
    HMODULE pp = LoadLibraryA("powrprof.dll");
    GetScheme gs = pp ? (GetScheme)GetProcAddress(pp, "PowerGetActiveScheme") : NULL;
    ReadName rn = pp ? (ReadName)GetProcAddress(pp, "PowerReadFriendlyName") : NULL;
    SYSTEM_POWER_STATUS ps;
    char name[128] = "?";
    GUID *g = NULL;

    if (gs && rn && !gs(NULL, &g) && g) {
        WCHAR w[128];
        DWORD sz = sizeof w;
        if (!rn(NULL, g, NULL, NULL, (UCHAR *)w, &sz))
            WideCharToMultiByte(CP_UTF8, 0, w, -1, name, sizeof name, NULL, NULL);
        LocalFree(g);
    }
    if (!GetSystemPowerStatus(&ps)) ps.ACLineStatus = 255;
    putf("[POWER] plan %s, %s\n", name,
         ps.ACLineStatus == 1 ? "plugged in" : ps.ACLineStatus == 0 ? "on battery" : "power source unknown");
}

static void freeze_what(char *out, size_t n, unsigned still, uint32_t quiet)
{
    if (quiet >= 5) snprintf(out, n, "freeze: no new frame for %u s, the other player's game silent for %u s", still, quiet);
    else snprintf(out, n, "freeze: no new frame for %u s", still);
}

static DWORD WINAPI watch_thread(LPVOID p)
{
    extern uint32_t mvc2_net_frame_seen(void);
    uint32_t last = mvc2_gpu_flips(), perf_frames = last, ran = mvc2_net_frame_seen();
    unsigned still = 0, reports = 0, total = 0, perf_tick = 0;
    ULONGLONG perf_t = GetTickCount64();
    int video_logged = 0;
    (void)p;
    power_line();
    for (;;) {
        uint32_t now;
        Sleep(1000);
        now = mvc2_gpu_flips();
        if (++perf_tick % 10 == 0) {
            ULONGLONG t = GetTickCount64();
            perf_line((double)(t - perf_t) / 1000.0, now - perf_frames);
            perf_t = t; perf_frames = now;
        }
        if (now && !video_logged) {             /* once: the settings in use when the game is up */
            mvc2_overlay_log_video("start");
            video_logged = 1;
        }
        /* A match's walk through the menus, and a spectator catching up, run frames without drawing them. */
        if (now != last || now == 0 || mvc2_overlay_active() || mvc2_net_frame_seen() != ran) {
            ran = mvc2_net_frame_seen();
            if (reports && now != last)
                putf("[FREEZE] frames are moving again after %u s\n", still);
            last = now; still = 0; reports = 0;
            continue;
        }
        still++;
        if (s_verbose) {                            /* developer builds: RECOMP_STALL_DUMP, every N seconds */
            if (still % s_freeze_secs == 0) freeze_report(still, now, 1);
        } else if ((still == s_freeze_secs || still == s_freeze_secs + 20) && total < 6) {
            freeze_report(still, now, 0);
            if (!reports) {
                extern uint32_t mvc2_net_silent_ms(void);
                char what[120];
                uint32_t q = mvc2_net_silent_ms() / 1000u;
                freeze_what(what, sizeof what, still, q);
                problem_note(what);
            }
            reports++; total++;
        }
    }
}

void mvc2_diag_start(unsigned freeze_secs, int verbose)
{
    s_t0 = GetTickCount64();
    if (!freeze_secs) return;
    s_freeze_secs = freeze_secs;
    s_verbose = verbose;
    CloseHandle(CreateThread(NULL, 0, watch_thread, NULL, 0, &s_watch_tid));
}

/* ---- [CRASH] ------------------------------------------------------------------------------------------------------- */
static LONG WINAPI crash_filter(EXCEPTION_POINTERS *ep)
{
    static volatile LONG once;
    DWORD64 pcs[MAX_FRAMES];
    CONTEXT ctx;
    char where[200];
    int n;

    if (InterlockedExchange(&once, 1))
        return EXCEPTION_CONTINUE_SEARCH;
    mvc2_diag_where(ep->ExceptionRecord->ExceptionAddress, where, sizeof where);
    putf("[CRASH] unhandled exception 0x%08lX at %s\n", (unsigned long)ep->ExceptionRecord->ExceptionCode, where);
    {
        char what[260];
        snprintf(what, sizeof what, "crash: exception 0x%08lX at %s", (unsigned long)ep->ExceptionRecord->ExceptionCode, where);
        problem_note(what);
    }
    ctx = *ep->ContextRecord;
    n = unwind(&ctx, pcs, MAX_FRAMES);
    put_stack("[CRASH]", GetCurrentThreadId(), pcs, n);
    mvc2_diag_build_line();
    video_line("at the crash");
    mvc2_diag_flush();
    return EXCEPTION_CONTINUE_SEARCH;
}

void mvc2_diag_install_crash_filter(void)
{
    SetUnhandledExceptionFilter(crash_filter);
}
