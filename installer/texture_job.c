/* texture_job.c - download and install the hi-res texture pack or the Spanish mod from config.exe or the game's F1 menu.
 *
 * Runs mvc2_texture_download.exe --install <this program's folder> --pack <which> (installer/texture_download.c: download
 * into data\Downloads, resumable; SHA-256 check; unpack; manifest check; swap into its place; the download deleted) with
 * its output on a pipe, and keeps what its PROGRESS / DONE / ERROR lines say for the caller to show. The helper gets
 * this process's id (--parent) and stops if it exits; a stop asked for here is a flag file it polls (--cancel). Either
 * way the download made so far is kept and the next run resumes it. */
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "texture_job.h"
#include "texture_payload.h"
#include "mod_payload.h"

static CRITICAL_SECTION s_cs;
static LONG s_cs_ready;
typedef struct {
    volatile LONG state;         /* TJ_IDLE at first */
    char phase[16], err[256];
    unsigned long long done, total, rate_done;
    DWORD rate_t;
    double rate;                 /* bytes per second while downloading */
    wchar_t flag[MAX_PATH];
    HANDLE out, proc;
} Job;
static Job s_job[TJ_PACKS];
static const struct { const wchar_t *arg; const char *readme, *rev; unsigned long long bytes; } PACK[TJ_PACKS] = {
    { L"textures", "texture_pack\\README.txt", TP_REVISION, TP_DOWNLOAD_BYTES },
    { L"mod", "mods\\" MP_FOLDER "\\README.txt", MP_REVISION, MP_DOWNLOAD_BYTES } };

static void lock(void)
{
    if (InterlockedCompareExchange(&s_cs_ready, 1, 0) == 0) {
        InitializeCriticalSection(&s_cs);
        InterlockedExchange(&s_cs_ready, 2);
    }
    while (s_cs_ready != 2) Sleep(0);
    EnterCriticalSection(&s_cs);
}
static void unlock(void) { LeaveCriticalSection(&s_cs); }

static void line(Job *j, const char *l)
{
    lock();
    if (!strncmp(l, "PROGRESS ", 9)) {
        unsigned long long d = 0, t = 0;
        char ph[16] = "";
        if (sscanf(l + 9, "%llu %llu %15s", &d, &t, ph) == 3) {
            DWORD now = GetTickCount();
            if (strcmp(ph, j->phase) || d < j->rate_done) { j->rate_t = now; j->rate_done = d; j->rate = 0; }
            else if (now - j->rate_t >= 1000) {
                double r = (double)(d - j->rate_done) * 1000.0 / (double)(now - j->rate_t);
                j->rate = j->rate ? j->rate * 0.6 + r * 0.4 : r;
                j->rate_t = now;
                j->rate_done = d;
            }
            j->done = d;
            j->total = t;
            strcpy(j->phase, ph);
        }
    } else if (!strncmp(l, "DONE", 4)) {
        InterlockedExchange(&j->state, TJ_DONE);
    } else if (!strncmp(l, "ERROR ", 6)) {
        snprintf(j->err, sizeof j->err, "%s", l + 6);
    }
    unlock();
}

static DWORD WINAPI reader(LPVOID arg)
{
    Job *j = (Job *)arg;
    char buf[4096], acc[1024];
    size_t n = 0;
    DWORD got, code = 1;
    while (ReadFile(j->out, buf, sizeof buf, &got, NULL) && got) {
        DWORD i;
        for (i = 0; i < got; i++) {
            char c = buf[i];
            if (c == '\r') continue;
            if (c == '\n') { acc[n] = 0; line(j, acc); n = 0; }
            else if (n + 1 < sizeof acc) acc[n++] = c;
        }
    }
    WaitForSingleObject(j->proc, INFINITE);
    GetExitCodeProcess(j->proc, &code);
    CloseHandle(j->out);
    CloseHandle(j->proc);
    if (j->state != TJ_DONE) {
        lock();
        if (!j->err[0]) snprintf(j->err, sizeof j->err, "The download helper stopped (code %lu).", (unsigned long)code);
        unlock();
        InterlockedExchange(&j->state, code == 2 ? TJ_STOPPED : TJ_FAILED);
    }
    DeleteFileW(j->flag);
    return 0;
}

static void fail(Job *j, const char *why)
{
    lock();
    snprintf(j->err, sizeof j->err, "%s", why);
    unlock();
    InterlockedExchange(&j->state, TJ_FAILED);
}

void tj_start(int pack)
{
    wchar_t dir[MAX_PATH], exe[MAX_PATH + 40], cmd[MAX_PATH * 3 + 120], *sl;
    SECURITY_ATTRIBUTES sa = { sizeof sa, NULL, TRUE };
    STARTUPINFOW si;
    PROCESS_INFORMATION pi;
    HANDLE rd = NULL, wr = NULL, th;
    Job *j = &s_job[pack];

    if (InterlockedCompareExchange(&j->state, TJ_RUNNING, TJ_RUNNING) == TJ_RUNNING) return;
    lock();
    j->err[0] = 0; j->phase[0] = 0; j->done = j->total = 0; j->rate = 0;
    unlock();
    if (!GetModuleFileNameW(NULL, dir, MAX_PATH) || (sl = wcsrchr(dir, L'\\')) == NULL) { fail(j, "The game folder was not found."); return; }
    *sl = 0;
    _snwprintf_s(exe, sizeof exe / sizeof *exe, _TRUNCATE, L"%s\\mvc2_texture_download.exe", dir);
    if (GetFileAttributesW(exe) == INVALID_FILE_ATTRIBUTES) {
        fail(j, "mvc2_texture_download.exe is missing from the game folder. Reinstall the game.");
        return;
    }
    _snwprintf_s(j->flag, MAX_PATH - 24, _TRUNCATE, L"%s\\recompdata", dir);         /* RecompLauncher's data folder, where there is one */
    if (GetFileAttributesW(j->flag) == INVALID_FILE_ATTRIBUTES) {
        _snwprintf_s(j->flag, MAX_PATH - 24, _TRUNCATE, L"%s\\data", dir);
        CreateDirectoryW(j->flag, NULL);
    }
    wcscat_s(j->flag, MAX_PATH, pack ? L"\\stop-mod-install" : L"\\stop-texture-install");
    DeleteFileW(j->flag);
    _snwprintf_s(cmd, sizeof cmd / sizeof *cmd, _TRUNCATE, L"\"%s\" --install \"%s\" --pack %s --parent %lu --cancel \"%s\"",
                 exe, dir, PACK[pack].arg, GetCurrentProcessId(), j->flag);
    if (!CreatePipe(&rd, &wr, &sa, 0)) { fail(j, "The download helper could not be started."); return; }
    SetHandleInformation(rd, HANDLE_FLAG_INHERIT, 0);
    memset(&si, 0, sizeof si);
    si.cb = sizeof si;
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdOutput = wr;
    si.hStdError = wr;
    si.hStdInput = NULL;
    if (!CreateProcessW(exe, cmd, NULL, NULL, TRUE, CREATE_NO_WINDOW | BELOW_NORMAL_PRIORITY_CLASS, NULL, dir, &si, &pi)) {
        CloseHandle(rd); CloseHandle(wr);
        fail(j, "The download helper could not be started.");
        return;
    }
    CloseHandle(wr);
    CloseHandle(pi.hThread);
    j->out = rd;
    j->proc = pi.hProcess;
    InterlockedExchange(&j->state, TJ_RUNNING);
    th = CreateThread(NULL, 0, reader, j, 0, NULL);
    if (th) CloseHandle(th);
    else { TerminateProcess(pi.hProcess, 2); CloseHandle(rd); CloseHandle(pi.hProcess); fail(j, "The download helper could not be started."); }
}

void tj_stop(int pack)
{
    Job *j = &s_job[pack];
    HANDLE f;
    if (j->state != TJ_RUNNING || !j->flag[0]) return;
    f = CreateFileW(j->flag, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (f != INVALID_HANDLE_VALUE) CloseHandle(f);
}

int tj_state(int pack) { return (int)s_job[pack].state; }
/* The revision installed beside this program; asked for at every picture the menus draw, so read again only now and then. */
static int installed(int pack)
{
    static int rev[TJ_PACKS];
    static DWORD at[TJ_PACKS];
    char p[MAX_PATH + 60], *q;
    DWORD n;
    if (at[pack] && GetTickCount() - at[pack] < 2000) return rev[pack];
    at[pack] = GetTickCount() | 1;
    rev[pack] = 0;
    n = GetModuleFileNameA(NULL, p, MAX_PATH);
    if (n && n < MAX_PATH && (q = strrchr(p, '\\')) != NULL) { strcpy(q + 1, PACK[pack].readme); rev[pack] = tj_revision(p); }
    return rev[pack];
}
int tj_there(int pack) { return s_job[pack].state == TJ_DONE || installed(pack) > 0; }
int tj_update(int pack) { return s_job[pack].state != TJ_DONE && installed(pack) > 0 && installed(pack) < atoi(PACK[pack].rev); }
int tj_mb(int pack) { return (int)((PACK[pack].bytes + 500000) / 1000000); }

int tj_permille(int pack)
{
    Job *j = &s_job[pack];
    int r = -1;
    lock();
    if (j->state == TJ_RUNNING && j->total && strcmp(j->phase, "WAITING") && strcmp(j->phase, "CHECKING")
        && strcmp(j->phase, "INSTALLING"))
        r = (int)(j->done >= j->total ? 1000 : j->done * 1000 / j->total);
    unlock();
    return r;
}

void tj_short(int pack, char *out, size_t n)
{
    Job *j = &s_job[pack];
    const char *what = "Downloading";
    int pm = tj_permille(pack);
    lock();
    if (!strcmp(j->phase, "VERIFYING")) what = "Checking";
    else if (!strcmp(j->phase, "EXTRACTING")) what = "Unpacking";
    else if (!strcmp(j->phase, "INSTALLING")) what = "Installing";
    unlock();
    if (pm >= 0) snprintf(out, n, "%s %d%%", what, pm / 10);
    else snprintf(out, n, "%s", what);
}

void tj_text(int pack, char *out, size_t n)
{
    Job *j = &s_job[pack];
    int st = (int)j->state;
    lock();
    if (st == TJ_IDLE) snprintf(out, n, "Not installed");
    else if (st == TJ_DONE) snprintf(out, n, "Installed");
    else if (st == TJ_STOPPED) snprintf(out, n, "Stopped. Start it again to resume the download.");
    else if (st == TJ_FAILED) snprintf(out, n, "Failed: %s", j->err[0] ? j->err : "unknown error");
    else {
        double pct = j->total ? (double)(j->done > j->total ? j->total : j->done) * 100.0 / (double)j->total : 0.0;
        if (!strcmp(j->phase, "DOWNLOADING") || !strcmp(j->phase, "RESUMING")) {
            if (j->rate > 0)
                snprintf(out, n, "Downloading %.0f%% (%.0f / %.0f MB, %.1f MB/s)", pct, j->done / 1e6, j->total / 1e6, j->rate / 1e6);
            else
                snprintf(out, n, "Downloading %.0f%% (%.0f / %.0f MB)", pct, j->done / 1e6, j->total / 1e6);
        } else if (!strcmp(j->phase, "VERIFYING")) snprintf(out, n, "Checking the download %.0f%%", pct);
        else if (!strcmp(j->phase, "EXTRACTING")) snprintf(out, n, "Unpacking %.0f%%", pct);
        else if (!strcmp(j->phase, "INSTALLING")) snprintf(out, n, "Installing");
        else if (!strcmp(j->phase, "RESTARTING")) snprintf(out, n, "Restarting the download");
        else if (!strcmp(j->phase, "WAITING")) snprintf(out, n, "Waiting for another download");
        else snprintf(out, n, "Starting");
    }
    unlock();
}
