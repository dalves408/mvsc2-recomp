/* mvc2_firstrun.c: the player build sets up its own game files on the first start.
 *
 * With no game_files\default.xbe beside the exe (the portable ZIP, unpacked by hand or by Decomp Buddy), the game
 * looks for the player's disc image in the "Game Files" folder beside it (where Decomp Buddy puts the file it was
 * given) and then beside the exe itself. With none there it asks for one with a file picker: a disc image (.iso,
 * .xiso) or the default.xbe of an extracted copy. mvc2_import.exe --prepare (the same step RecompLauncher runs)
 * copies and checks the files, with a progress window; a failure says why and offers to pick another file.
 * The Setup and RecompLauncher have already put the files in place, so they never see any of this. */
#ifdef MVC2_RELEASE
#define COBJMACROS
#include <windows.h>
#include <shlobj.h>
#include <shobjidl.h>
#include <stdio.h>
#include <wchar.h>

#define TITLE L"Marvel vs. Capcom 2"

/* IProgressDialog, declared here: the SDK's C declaration of it leaves out the IUnknown methods, so its vtable is
 * off by three slots. */
typedef struct ProgressDlg ProgressDlg;
typedef struct {
    HRESULT (STDMETHODCALLTYPE *QueryInterface)(ProgressDlg *, REFIID, void **);
    ULONG (STDMETHODCALLTYPE *AddRef)(ProgressDlg *);
    ULONG (STDMETHODCALLTYPE *Release)(ProgressDlg *);
    HRESULT (STDMETHODCALLTYPE *StartProgressDialog)(ProgressDlg *, HWND, IUnknown *, DWORD, LPCVOID);
    HRESULT (STDMETHODCALLTYPE *StopProgressDialog)(ProgressDlg *);
    HRESULT (STDMETHODCALLTYPE *SetTitle)(ProgressDlg *, PCWSTR);
    HRESULT (STDMETHODCALLTYPE *SetAnimation)(ProgressDlg *, HINSTANCE, UINT);
    BOOL (STDMETHODCALLTYPE *HasUserCancelled)(ProgressDlg *);
    HRESULT (STDMETHODCALLTYPE *SetProgress)(ProgressDlg *, DWORD, DWORD);
    HRESULT (STDMETHODCALLTYPE *SetProgress64)(ProgressDlg *, ULONGLONG, ULONGLONG);
    HRESULT (STDMETHODCALLTYPE *SetLine)(ProgressDlg *, DWORD, PCWSTR, BOOL, LPCVOID);
    HRESULT (STDMETHODCALLTYPE *SetCancelMsg)(ProgressDlg *, PCWSTR, LPCVOID);
    HRESULT (STDMETHODCALLTYPE *Timer)(ProgressDlg *, DWORD, LPCVOID);
} ProgressDlgVtbl;
struct ProgressDlg { const ProgressDlgVtbl *lpVtbl; };

static int is_image(const wchar_t *name)
{
    const wchar_t *dot = wcsrchr(name, L'.');
    return dot && (!_wcsicmp(dot, L".iso") || !_wcsicmp(dot, L".xiso"));
}

/* The largest .iso/.xiso in dir (a full Redump image beats a stray small one), or a folder there holding default.xbe. */
static int find_in(const wchar_t *dir, wchar_t *out)
{
    wchar_t pat[MAX_PATH], t[MAX_PATH];
    WIN32_FIND_DATAW fd;
    unsigned long long best = 0;
    HANDLE h;
    int found = 0;

    swprintf_s(t, MAX_PATH, L"%s\\default.xbe", dir);
    if (GetFileAttributesW(t) != INVALID_FILE_ATTRIBUTES) { wcscpy_s(out, MAX_PATH, dir); return 1; }
    swprintf_s(pat, MAX_PATH, L"%s\\*", dir);
    h = FindFirstFileW(pat, &fd);
    if (h == INVALID_HANDLE_VALUE) return 0;
    do {
        unsigned long long size = ((unsigned long long)fd.nFileSizeHigh << 32) | fd.nFileSizeLow;
        if (fd.cFileName[0] == L'.') continue;
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
            if (!found && !_wcsicmp(dir, L"Game Files")) {     /* an extracted copy dropped in Game Files */
                swprintf_s(t, MAX_PATH, L"%s\\%s\\default.xbe", dir, fd.cFileName);
                if (GetFileAttributesW(t) != INVALID_FILE_ATTRIBUTES) {
                    swprintf_s(out, MAX_PATH, L"%s\\%s", dir, fd.cFileName); found = 1;
                }
            }
        } else if (is_image(fd.cFileName) && size > best) {
            best = size; swprintf_s(out, MAX_PATH, L"%s\\%s", dir, fd.cFileName); found = 1;
        }
    } while (FindNextFileW(h, &fd));
    FindClose(h);
    if (found) { wchar_t full[MAX_PATH]; if (GetFullPathNameW(out, MAX_PATH, full, NULL)) wcscpy_s(out, MAX_PATH, full); }
    return found;
}

/* The file picker: a disc image, or default.xbe (its folder is used). 0 when cancelled. */
static int pick(wchar_t *out)
{
    static const COMDLG_FILTERSPEC types[] = {
        { L"Disc image or default.xbe", L"*.iso;*.xiso;default.xbe" },
        { L"All files", L"*.*" },
    };
    IFileOpenDialog *dlg = NULL;
    IShellItem *item = NULL;
    wchar_t *path = NULL;
    int ok = 0;

    if (FAILED(CoCreateInstance(&CLSID_FileOpenDialog, NULL, CLSCTX_INPROC_SERVER, &IID_IFileOpenDialog, (void **)&dlg)))
        return 0;
    IFileOpenDialog_SetTitle(dlg, L"Choose your Marvel vs. Capcom 2 disc image (.iso) or its default.xbe");
    IFileOpenDialog_SetFileTypes(dlg, 2, types);
    IFileOpenDialog_SetOptions(dlg, FOS_FILEMUSTEXIST | FOS_PATHMUSTEXIST | FOS_FORCEFILESYSTEM);
    if (SUCCEEDED(IFileOpenDialog_Show(dlg, NULL)) && SUCCEEDED(IFileOpenDialog_GetResult(dlg, &item))
        && SUCCEEDED(IShellItem_GetDisplayName(item, SIGDN_FILESYSPATH, &path))) {
        wcscpy_s(out, MAX_PATH, path);
        if (!_wcsicmp(wcsrchr(out, L'\\') ? wcsrchr(out, L'\\') + 1 : out, L"default.xbe"))
            *wcsrchr(out, L'\\') = 0;
        ok = 1;
        CoTaskMemFree(path);
    }
    if (item) IShellItem_Release(item);
    IFileOpenDialog_Release(dlg);
    return ok;
}

/* Runs mvc2_import --prepare with a progress window. 1 done, 0 cancelled, -1 failed (err says why). */
static int import(const wchar_t *src, wchar_t *err, size_t errn)
{
    wchar_t cmd[3 * MAX_PATH + 64], dest[MAX_PATH];
    SECURITY_ATTRIBUTES sa = { sizeof sa, NULL, TRUE };
    STARTUPINFOW si;
    PROCESS_INFORMATION pi;
    ProgressDlg *pd = NULL;
    HANDLE rd, wr;
    char line[512], buf[4096];
    size_t ln = 0;
    DWORD got, code = 1;
    int cancelled = 0;

    err[0] = 0;
    if (!GetFullPathNameW(L"game_files", MAX_PATH, dest, NULL)) { wcscpy_s(err, errn, L"The game folder path is not usable."); return -1; }
    swprintf_s(cmd, sizeof cmd / sizeof cmd[0], L"\"mvc2_import.exe\" --prepare \"%s\" \"%s\"", src, dest);
    if (!CreatePipe(&rd, &wr, &sa, 0)) { wcscpy_s(err, errn, L"Could not start mvc2_import.exe."); return -1; }
    SetHandleInformation(rd, HANDLE_FLAG_INHERIT, 0);
    ZeroMemory(&si, sizeof si); si.cb = sizeof si;
    si.dwFlags = STARTF_USESTDHANDLES; si.hStdOutput = wr; si.hStdError = wr; si.hStdInput = NULL;
    if (!CreateProcessW(NULL, cmd, NULL, NULL, TRUE, CREATE_NO_WINDOW, NULL, NULL, &si, &pi)) {
        CloseHandle(rd); CloseHandle(wr);
        wcscpy_s(err, errn, L"mvc2_import.exe is missing from the game folder. Download the game again.");
        return -1;
    }
    CloseHandle(wr);
    if (SUCCEEDED(CoCreateInstance(&CLSID_ProgressDialog, NULL, CLSCTX_INPROC_SERVER, &IID_IProgressDialog, (void **)&pd))) {
        pd->lpVtbl->SetTitle(pd, TITLE);
        pd->lpVtbl->SetLine(pd, 1, L"Copying the game files from your disc (first start only)", FALSE, NULL);
        pd->lpVtbl->SetLine(pd, 2, src, TRUE, NULL);
        pd->lpVtbl->StartProgressDialog(pd, NULL, NULL, PROGDLG_NORMAL | PROGDLG_AUTOTIME, NULL);
        pd->lpVtbl->SetProgress(pd, 0, 1000);
    }
    for (;;) {      /* lines: "progress <0..1> <text>", "ERROR <why>", "OK <n> files" */
        DWORD avail = 0, i;
        if (pd && pd->lpVtbl->HasUserCancelled(pd)) { cancelled = 1; TerminateProcess(pi.hProcess, 1); break; }
        if (!PeekNamedPipe(rd, NULL, 0, NULL, &avail, NULL)) break;      /* the importer has exited */
        if (!avail) { Sleep(50); continue; }
        if (!ReadFile(rd, buf, avail < sizeof buf ? avail : sizeof buf, &got, NULL) || !got) break;
        for (i = 0; i < got; i++) {
            if (buf[i] != '\n') { if (ln < sizeof line - 1) line[ln++] = buf[i]; continue; }
            line[ln] = 0; ln = 0;
            if (ln < sizeof line && line[0] && line[strlen(line) - 1] == '\r') line[strlen(line) - 1] = 0;
            if (!strncmp(line, "progress ", 9) && pd) pd->lpVtbl->SetProgress(pd, (DWORD)(atof(line + 9) * 1000), 1000);
            else if (!strncmp(line, "ERROR ", 6)) MultiByteToWideChar(CP_UTF8, 0, line + 6, -1, err, (int)errn);
        }
    }
    WaitForSingleObject(pi.hProcess, INFINITE);
    GetExitCodeProcess(pi.hProcess, &code);
    CloseHandle(pi.hProcess); CloseHandle(pi.hThread); CloseHandle(rd);
    if (pd) { pd->lpVtbl->StopProgressDialog(pd); pd->lpVtbl->Release(pd); }
    if (cancelled) return 0;
    if (code == 0 && GetFileAttributesW(L"game_files\\default.xbe") != INVALID_FILE_ATTRIBUTES) return 1;
    if (!err[0]) swprintf_s(err, errn, L"Copying the game files failed (code %lu).", code);
    return -1;
}

/* On a thread of its own: the shell's dialogs need a single-threaded COM apartment, and the main thread may already
 * have COM set up another way. */
static DWORD WINAPI first_run_thread(void *arg)
{
    wchar_t src[MAX_PATH], err[512], msg[1024];
    int have, r, ok = 0;

    (void)arg;
    if (FAILED(CoInitializeEx(NULL, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE))) return 0;
    have = find_in(L"Game Files", src) || find_in(L".", src);
    if (have) printf("[SETUP] game files from %ls\n", src);
    else if (MessageBoxW(NULL, L"Welcome! Marvel vs. Capcom 2 needs the game files from your own copy of the Xbox game "
                         L"(NTSC-U, CC-007).\n\nChoose your disc image (.iso or .xiso), or the default.xbe in a folder "
                         L"with the game's files. This happens only once.", TITLE, MB_OKCANCEL | MB_ICONINFORMATION) != IDOK)
        goto done;
    for (;;) {
        if (!have && !pick(src)) break;
        r = import(src, err, sizeof err / sizeof err[0]);
        if (r > 0) { ok = 1; printf("[SETUP] game files copied from %ls\n", src); break; }
        if (r == 0) break;
        printf("[SETUP] %ls: %ls\n", src, err);
        swprintf_s(msg, sizeof msg / sizeof msg[0], L"%s\n\n%s\n\nChoose another file?", err, src);
        if (MessageBoxW(NULL, msg, TITLE, MB_YESNO | MB_ICONWARNING) != IDYES) break;
        have = 0;
    }
done:
    CoUninitialize();
    return ok;
}

/* 1: the game files are in place (now or already); 0: the player gave up, so the game closes. */
int mvc2_first_run(void)
{
    DWORD ok = 0;
    HANDLE t;

    if (GetFileAttributesW(L"game_files\\default.xbe") != INVALID_FILE_ATTRIBUTES)
        return 1;
    t = CreateThread(NULL, 0, first_run_thread, NULL, 0, NULL);
    if (!t) return 0;
    WaitForSingleObject(t, INFINITE);
    GetExitCodeThread(t, &ok);
    CloseHandle(t);
    return ok == 1;
}
#endif
