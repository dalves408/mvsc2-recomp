/* proc.c - other processes, pipes, networks (port_proc.h). A process's HANDLE is an event set when it has ended, so the
 * toolkit's waits work on it; a table keeps its number and how it ended. */
#include <windows.h>
#include <pthread.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdarg.h>
#include <ifaddrs.h>
#include <net/if.h>
#include <sys/ioctl.h>
#include <sys/wait.h>
#include <sys/prctl.h>
#include <sys/syscall.h>
#include "share.h"
#undef fprintf
#undef setsockopt

extern char **environ;
extern HANDLE w32_open_handle(int fd, const char *host_path);
extern int w32_handle_fd(HANDLE h);

/* ---- pipes ---- */
BOOL CreatePipe(HANDLE *rd, HANDLE *wr, SECURITY_ATTRIBUTES *sa, DWORD size)
{
    int p[2];
    (void)sa; (void)size;
    if (pipe2(p, O_CLOEXEC)) return FALSE;
    *rd = w32_open_handle(p[0], "pipe"); *wr = w32_open_handle(p[1], "pipe");
    return TRUE;
}
BOOL PeekNamedPipe(HANDLE h, void *buf, DWORD n, DWORD *got, DWORD *avail, DWORD *left)
{
    int fd = w32_handle_fd(h), k = 0;
    struct pollfd p = { fd, POLLIN, 0 };
    (void)buf; (void)n; (void)got; (void)left;
    if (fd < 0) return FALSE;
    ioctl(fd, FIONREAD, &k);
    if (avail) *avail = (DWORD)k;
    if (k) return TRUE;
    return poll(&p, 1, 0) <= 0 || !(p.revents & (POLLHUP | POLLERR | POLLNVAL));
}

/* ---- processes ---- */
typedef struct { HANDLE h; pid_t pid; DWORD code; int child, over, st; } Proc;       /* st: a pipe that tells its end (Android's services) */
static Proc s_p[16];
static pthread_mutex_t s_pl = PTHREAD_MUTEX_INITIALIZER;
static int zombie_or_gone(pid_t pid)
{
    char p[64], b[256], *q; FILE *f; size_t n;
    if (kill(pid, 0) && errno == ESRCH) return 1;
    snprintf(p, sizeof p, "/proc/%d/stat", (int)pid);
    if (!(f = (fopen)(p, "r"))) return 0;         /* there, but hidden (Android's player builds) */
    n = fread(b, 1, sizeof b - 1, f); fclose(f); b[n] = 0;
    return (q = strrchr(b, ')')) != NULL && q[1] && q[2] == 'Z';
}
static void *reaper(void *u)
{
    Proc *p = (Proc *)u; int st = 0; DWORD code = 0; HANDLE h;
    if (p->st > 0) {
        int c = 0;
        code = read(p->st, &c, 4) == 4 ? (DWORD)c : 0xC0000000u | SIGKILL;
        close(p->st);
        while (!zombie_or_gone(p->pid)) usleep(5000);
    } else if (p->child) {
        while (waitpid(p->pid, &st, 0) < 0 && errno == EINTR) {}
        code = WIFEXITED(st) ? (DWORD)WEXITSTATUS(st) : 0xC0000000u | (DWORD)WTERMSIG(st);
    } else while (!zombie_or_gone(p->pid)) usleep(20000);
    pthread_mutex_lock(&s_pl);
    p->code = code; p->over = 1; h = p->h;
    pthread_mutex_unlock(&s_pl);
    if (p->child) port_share_over(p->pid);
    SetEvent(h); CloseHandle(h);                                /* this thread's own hold on it */
    return NULL;
}
static HANDLE proc_add(pid_t pid, int child, int st)
{
    HANDLE cur = GetCurrentProcess(), h = CreateEventA(NULL, TRUE, FALSE, NULL), own = NULL; int i; pthread_t t;
    if (!h) return NULL;
    DuplicateHandle(cur, h, cur, &own, 0, FALSE, DUPLICATE_SAME_ACCESS);
    pthread_mutex_lock(&s_pl);
    for (i = 0; i < 16; i++) if (s_p[i].h == h) s_p[i].h = NULL;          /* an old one's place in memory, used again */
    for (i = 0; i < 16; i++) if (!s_p[i].h || s_p[i].over) break;
    if (i == 16) i = 15;
    s_p[i].h = h; s_p[i].pid = pid; s_p[i].code = 259; s_p[i].child = child; s_p[i].over = 0; s_p[i].st = st;
    pthread_mutex_unlock(&s_pl);
    if (!pthread_create(&t, NULL, reaper, &s_p[i])) pthread_detach(t);
    return h;
}
static Proc *proc_of(HANDLE h) { int i; for (i = 0; i < 16; i++) if (s_p[i].h == h) return &s_p[i]; return NULL; }
BOOL GetExitCodeProcess(HANDLE h, DWORD *code)
{
    Proc *p; int ok;
    pthread_mutex_lock(&s_pl); p = proc_of(h); ok = p != NULL; if (p) *code = p->code; pthread_mutex_unlock(&s_pl);
    return ok;
}
#undef TerminateProcess
BOOL port_terminate_process(HANDLE h, UINT code)
{
    Proc *p;
    if (h == GetCurrentProcess()) {
        fflush(stderr); fflush(stdout);
#ifdef __ANDROID__
        { extern int port_status_fd; int c = (int)code; if (port_status_fd >= 0 && write(port_status_fd, &c, 4) < 0) {} }
#endif
        _exit((int)code);
    }
    pthread_mutex_lock(&s_pl); p = proc_of(h); if (p && !p->over) kill(p->pid, SIGKILL); pthread_mutex_unlock(&s_pl);
    return p != NULL;
}
HANDLE OpenProcess(DWORD a, BOOL i, DWORD pid) { (void)a; (void)i; if ((pid_t)pid <= 1 || zombie_or_gone((pid_t)pid)) return NULL; return proc_add((pid_t)pid, 0, 0); }
HANDLE CreateJobObjectA(void *sa, LPCSTR name) { (void)sa; (void)name; return CreateEventA(NULL, TRUE, FALSE, NULL); }
BOOL TerminateJobObject(HANDLE job, UINT code)
{
    int i; (void)job; (void)code;
    pthread_mutex_lock(&s_pl); for (i = 0; i < 16; i++) if (s_p[i].h && s_p[i].child && !s_p[i].over) kill(s_p[i].pid, SIGKILL); pthread_mutex_unlock(&s_pl);
    return TRUE;
}
/* A command line in Windows' form into words (UTF-8). */
static char **words(const char *c, int *n)
{
    size_t l = strlen(c); char **v = (char **)calloc(1, sizeof(char *) * (l / 2 + 3) + l + 2), *o; int k = 0;
    if (!v) return NULL;
    o = (char *)(v + l / 2 + 3);
    for (;;) {
        int q = 0;
        while (*c == ' ' || *c == '\t') c++;
        if (!*c) break;
        v[k++] = o;
        while (*c && (q || (*c != ' ' && *c != '\t'))) {
            size_t b = 0, i;
            while (c[b] == '\\') b++;
            if (b && c[b] == '"') { for (i = 0; i < b / 2; i++) *o++ = '\\'; c += b; if (b & 1) *o++ = *c++; continue; }
            if (b) { memcpy(o, c, b); o += b; c += b; continue; }
            if (*c == '"') { q = !q; c++; continue; }
            *o++ = *c++;
        }
        *o++ = 0;
    }
    v[k] = NULL; *n = k;
    return v;
}
static int spawn(const char *exe, const char *cmd, int out, int err, int suspended, PROCESS_INFORMATION *pi)
{
    int n = 0, i, k, keep[4], nk = 0, sh = -1, max; char **v = words(cmd, &n), arg[64], path[1100]; const char *run = exe; pid_t pid; sigset_t none;
    char **env; char shv[40]; int ne = 0;
    if (!v || !n) { free(v); return 0; }
    if (exe) run = port_path(exe, path, sizeof path);
#if defined(__linux__) && !defined(__ANDROID__)
    if (access(run, X_OK)) {                             /* the game again, whose program is not in the folder it keeps things in */
        static char self[1100];
        ssize_t l;
        if (getenv("APPIMAGE")) run = getenv("APPIMAGE");
        else if ((l = readlink("/proc/self/exe", self, sizeof self - 1)) > 0) { self[l] = 0; run = self; }
    }
#endif
    for (i = 1; i + 1 < n; i++) if (!strcmp(v[i], "--lobby-child")) {       /* a game in this room's window: its pipes by number, and its pictures */
        unsigned long long a = 0, b = 0, w = 0;
        sscanf(v[i + 1], "%llu,%llu,%llu", &a, &b, &w);
        keep[nk++] = w32_handle_fd((HANDLE)(ULONG_PTR)a); keep[nk++] = w32_handle_fd((HANDLE)(ULONG_PTR)b);
        if ((sh = port_share_new()) >= 0) keep[nk++] = sh;
        snprintf(arg, sizeof arg, "%d,%d,1", keep[0], keep[1]);
        v[i + 1] = arg;
    }
#ifdef __ANDROID__
    if (nk || !exe || !strcmp(run, path)) {                    /* an app is no program to run: a service's process, or the app again */
        extern int port_android_game(char *const *, int, int, int, int, int *), port_android_again(char *const *, int);
        int st = 0;
        pid = 0;
        if (!nk) { k = port_android_again(v, n); free(v); pi->hProcess = pi->hThread = NULL; return k; }
        if (sh >= 0) pid = port_android_game(v, n, keep[0], keep[1], sh, &st);
        free(v);
        if (!pid) { if (sh >= 0) port_share_over(0); return 0; }
        port_share_pid(pid);
        pi->hProcess = proc_add(pid, 1, st); pi->hThread = NULL; pi->dwProcessId = (DWORD)pid; pi->dwThreadId = 0;
        return pi->hProcess != NULL;
    }
#endif
    for (k = 0; environ[k]; k++) {}
    env = (char **)calloc((size_t)k + 2, sizeof *env);
    for (k = 0; environ[k]; k++) if (strncmp(environ[k], "MVC2_SHARE=", 11) && (sh < 0 || strncmp(environ[k], "MVC2_SHOT=", 10))) env[ne++] = environ[k];
    if (sh >= 0) { snprintf(shv, sizeof shv, "MVC2_SHARE=%d", sh); env[ne++] = shv; }
    max = (int)sysconf(_SC_OPEN_MAX); if (max > 4096 || max < 0) max = 4096;
    sigemptyset(&none);
    pid = fork();
    if (!pid) {
        sigprocmask(SIG_SETMASK, &none, NULL);
        if (out >= 0) dup2(out, 1);
        if (err >= 0) dup2(err, 2);
        if (suspended) prctl(PR_SET_PDEATHSIG, SIGKILL);       /* the game ends with the room's window */
        for (i = 3; i < max; i++) { for (k = 0; k < nk; k++) if (keep[k] == i) break; if (k == nk) close(i); else fcntl(i, F_SETFD, 0); }
        execve(run, v, env);
        _exit(127);
    }
    free(env); free(v);
    if (pid < 0) { if (sh >= 0) port_share_over(0); return 0; }
    if (sh >= 0) port_share_pid(pid);
    pi->hProcess = proc_add(pid, 1, 0); pi->hThread = NULL; pi->dwProcessId = (DWORD)pid; pi->dwThreadId = 0;
    return pi->hProcess != NULL;
}
BOOL CreateProcessA(LPCSTR exe, LPSTR cmd, void *a, void *b, BOOL inherit, DWORD flags, void *env, LPCSTR dir, STARTUPINFOA *si, PROCESS_INFORMATION *pi)
{
    int out = -1, err = -1;
    (void)a; (void)b; (void)inherit; (void)env; (void)dir;
    if (si && si->dwFlags & STARTF_USESTDHANDLES) { if (si->hStdOutput) out = w32_handle_fd(si->hStdOutput); if (si->hStdError) err = w32_handle_fd(si->hStdError); }
    return spawn(exe, cmd, out, err, (flags & CREATE_SUSPENDED) != 0, pi);
}
BOOL CreateProcessW(LPCWSTR exe, LPWSTR cmd, void *a, void *b, BOOL inherit, DWORD flags, void *env, LPCWSTR dir, STARTUPINFOW *si, PROCESS_INFORMATION *pi)
{
    char e[1100], c[8192];
    (void)dir;
    if (exe) port_w2a(exe, e, sizeof e);
    port_w2a(cmd, c, sizeof c);
    return CreateProcessA(exe ? e : NULL, c, a, b, inherit, flags, env, NULL, si, pi);
}
HANDLE GetStdHandle(DWORD w)
{
    static HANDLE h[2]; int i = w == STD_ERROR_HANDLE;
    if (w == STD_INPUT_HANDLE) return NULL;
    if (!h[i]) h[i] = w32_open_handle(i ? 2 : 1, "std");
    return h[i];
}
void port_child_args(int argc, char **argv)
{
    static char t[80]; int i, a = -1, b = -1, w = 0;
    for (i = 1; i + 1 < argc; i++) if (!strcmp(argv[i], "--lobby-child") && sscanf(argv[i + 1], "%d,%d,%d", &a, &b, &w) == 3) {
        fcntl(a, F_SETFD, FD_CLOEXEC); fcntl(b, F_SETFD, FD_CLOEXEC);
        snprintf(t, sizeof t, "%llu,%llu,1", (unsigned long long)(ULONG_PTR)w32_open_handle(a, "pipe"), (unsigned long long)(ULONG_PTR)w32_open_handle(b, "pipe"));
        argv[i + 1] = t;
    }
}
LPSTR GetCommandLineA(void)
{
    static char c[4096]; size_t o = 0; int i;
    if (!c[0]) for (i = 0; i < __argc && o < sizeof c - 8; i++) {
        const char *s = __argv[i];
        if (i) c[o++] = ' ';
        c[o++] = '"';
        for (; *s && o < sizeof c - 4; s++) { if (*s == '"') c[o++] = '\\'; c[o++] = *s; }
        c[o++] = '"'; c[o] = 0;
    }
    return c;
}
LPWSTR GetCommandLineW(void) { static WCHAR w[4096]; if (!w[0]) port_a2w(GetCommandLineA(), w, 4096); return w; }
LPWSTR *CommandLineToArgvW(LPCWSTR cmd, int *argc)
{
    char c[8192], **v; int n = 0, i; size_t tot = 0; LPWSTR *o; WCHAR *p;
    port_w2a(cmd, c, sizeof c);
    if (!(v = words(c, &n))) return NULL;
    for (i = 0; i < n; i++) tot += strlen(v[i]) + 1;
    if ((o = (LPWSTR *)calloc(1, sizeof(LPWSTR) * (size_t)(n + 1) + tot * sizeof(WCHAR))) != NULL) {
        p = (WCHAR *)(o + n + 1);
        for (i = 0; i < n; i++) { size_t l = strlen(v[i]) + 1; o[i] = p; port_a2w(v[i], p, l); p += l; }
        *argc = n;
    }
    free(v);
    return o;
}

/* ---- text ---- */
size_t port_wcslen(const WCHAR *s) { size_t n = 0; while (s[n]) n++; return n; }
WCHAR *port_wcsncat(WCHAR *d, const WCHAR *s, size_t n) { WCHAR *p = d + port_wcslen(d); while (n-- && *s) *p++ = *s++; *p = 0; return d; }
WCHAR *port_wcsrchr(const WCHAR *s, WCHAR c) { const WCHAR *r = NULL; for (; *s; s++) if (*s == c) r = s; return (WCHAR *)r; }
int port_fprintf(FILE *f, const char *fmt, ...)
{
    va_list ap; int r;
    va_start(ap, fmt);
    if (!strstr(fmt, "%ls")) r = vfprintf(f, fmt, ap);
    else {      /* a plain walk: %ls, %s, %d, %u, %x, %c, %lu and their widths are what those lines have */
        const char *p = fmt; r = 0;
        while (*p) {
            char spec[24]; size_t k = 0; int l = 0;
            if (*p != '%') { fputc(*p++, f); continue; }
            if (p[1] == '%') { fputc('%', f); p += 2; continue; }
            spec[k++] = *p++;
            while (*p && strchr("-+ #0123456789.", *p) && k < 18) spec[k++] = *p++;
            while (*p == 'l') { l++; p++; }
            if (*p == 's' && l) { char t[8192]; const WCHAR *w = va_arg(ap, const WCHAR *); if (w) port_w2a(w, t, sizeof t); else strcpy(t, "(null)"); fputs(t, f); }
            else { spec[k++] = *p; spec[k] = 0;
                if (*p == 's') fprintf(f, spec, va_arg(ap, const char *));
                else if (l == 2) { spec[k - 1] = 'l'; spec[k++] = 'l'; spec[k++] = *p; spec[k] = 0; fprintf(f, spec, va_arg(ap, long long)); }
                else if (*p && strchr("fgeE", *p)) fprintf(f, spec, va_arg(ap, double));
                else fprintf(f, spec, va_arg(ap, int)); }
            if (*p) p++;
        }
    }
    va_end(ap);
    return r;
}
BOOL port_random(void *p, size_t n) { FILE *f = (fopen)("/dev/urandom", "rb"); size_t g = f ? fread(p, 1, n, f) : 0; if (f) fclose(f); return g == n; }

/* ---- networks ---- */
ULONG GetAdaptersAddresses(ULONG fam, ULONG flags, void *r, IP_ADAPTER_ADDRESSES *out, ULONG *size)
{
    struct ifaddrs *a, *i; ULONG n = 0, cap = *size / (ULONG)sizeof *out;
    (void)fam; (void)flags; (void)r;
    memset(out, 0, *size);
    if (getifaddrs(&a)) return 1;
    for (i = a; i && n < cap; i = i->ifa_next) {
        IP_ADAPTER_ADDRESSES *o = &out[n];
        if (!i->ifa_addr || i->ifa_addr->sa_family != AF_INET) continue;
        port_a2w(i->ifa_name, o->name, 24); o->FriendlyName = o->name;
        o->OperStatus = i->ifa_flags & IFF_UP ? IfOperStatusUp : 2; o->IfType = i->ifa_flags & IFF_LOOPBACK ? IF_TYPE_SOFTWARE_LOOPBACK : 6;
        o->one.in = *(struct sockaddr_in *)i->ifa_addr; o->one.Address.lpSockaddr = (struct sockaddr *)&o->one.in;
        o->one.OnLinkPrefixLength = i->ifa_netmask ? (BYTE)__builtin_popcount(((struct sockaddr_in *)i->ifa_netmask)->sin_addr.s_addr) : 32;
        o->FirstUnicastAddress = &o->one;
        if (n) out[n - 1].Next = o;
        n++;
    }
    freeifaddrs(a);
    return n ? NO_ERROR : 232;
}
ULONG GetIpNetTable2(int fam, MIB_IPNET_TABLE2 **out)
{
    MIB_IPNET_TABLE2 *t = (MIB_IPNET_TABLE2 *)calloc(1, sizeof *t + 256 * sizeof t->Table[0]); FILE *f = (fopen)("/proc/net/arp", "r"); char l[256], ip[64]; unsigned fl;
    (void)fam;
    if (!t) { if (f) fclose(f); return 1; }
    while (f && fgets(l, sizeof l, f) && t->NumEntries < 256) if (sscanf(l, "%63s %*s 0x%x", ip, &fl) == 2 && inet_pton(AF_INET, ip, &t->Table[t->NumEntries].Address.Ipv4.sin_addr) == 1) t->Table[t->NumEntries++].State = fl & 2 ? NlnsReachable : NlnsIncomplete;
    if (f) fclose(f);
    *out = t;
    return NO_ERROR;
}
int port_setsockopt(int s, int level, int opt, const void *v, socklen_t n)
{
    if (level == SOL_SOCKET && opt == SO_EXCLUSIVEADDRUSE) return 0;
    if (level == SOL_SOCKET && (opt == SO_RCVTIMEO || opt == SO_SNDTIMEO) && n == 4) { int ms = *(const int *)v; struct timeval t = { ms / 1000, (ms % 1000) * 1000 }; return setsockopt(s, level, opt, &t, sizeof t); }
    return setsockopt(s, level, opt, v, n);
}
