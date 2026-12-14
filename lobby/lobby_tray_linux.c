/* lobby_tray_linux.c -- the Linux server's console and tray icon (included by mvc2_lobby.c on Linux), after the
 * Halo 2 server's linux-server/tray_linux.c.
 *
 *   mvc2_lobby                    the server; on a desktop also an icon in the panel's tray: the room's state, Console,
 *                                 Open the web page, Copy the join address, Start at login, Quit
 *   mvc2_lobby -cli               the server in its terminal only, no icon
 *   mvc2_lobby console [command]  the running server's console (no command: interactive), whatever started it: the
 *                                 tray, a terminal, systemd (as root) or Docker (docker exec)
 *
 * The console: the server listens on console.sock in its data folder (owner only; root may connect too). Everything
 * the server prints goes through a pipe here: on to the real stdout (the terminal, journald, docker logs), into the
 * last 64 KB a console is shown when it connects, to every console connected, and, with the tray icon, to lobby.log
 * in the data folder. The socket also makes one server per data folder: a second one finds the first and stops.
 *
 * The icon is an AppIndicator (StatusNotifierItem: KDE, GNOME with the AppIndicator extension, Ubuntu, Cinnamon,
 * XFCE, MATE...). GTK 3 and libayatana-appindicator3 (or libappindicator3) are loaded when the server starts, so it
 * needs neither to build or to run: without them, or with no desktop (no DISPLAY or WAYLAND_DISPLAY: systemd,
 * Docker, ssh), the server runs as before. GTK runs on its own thread, started once the server is up; every GTK
 * call is made there, except the error box when the server cannot start (on the main thread, before that thread). */
#include <dlfcn.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <pwd.h>

/* ---- the program and its data folder ---------------------------------------------------------------------------- */

static int  lx_tray_mode;               /* the icon is wanted and its libraries are here */
static char lx_sock_path[108];
static int  lx_sock = -1;

/* The program to start again (Console, Start at login): the AppImage itself when it runs as one. */
static void lx_exe(char *out, size_t n)
{
    const char *ai = getenv("APPIMAGE");
    ssize_t k;
    if (ai && *ai) { snprintf(out, n, "%s", ai); return; }
    k = readlink("/proc/self/exe", out, n - 1);
    out[k > 0 ? k : 0] = 0;
}

static int lx_on_path(const char *prog)
{
    const char *path = getenv("PATH");
    char buf[4096];
    if (strchr(prog, '/')) return access(prog, X_OK) == 0;
    while (path && *path) {
        const char *c = strchr(path, ':');
        size_t n = c ? (size_t)(c - path) : strlen(path);
        snprintf(buf, sizeof buf, "%.*s/%s", (int)n, path, prog);
        if (n && access(buf, X_OK) == 0) return 1;
        path = c ? c + 1 : NULL;
    }
    return 0;
}

/* Starts a program on its own: no inherited files or sockets (the ports stay the server's), output to /dev/null,
 * not waited for (a double fork). */
static void lx_spawn(char *const argv[])
{
    pid_t p = fork();
    if (p == 0) {
        if (fork() == 0) {
            int fd = open("/dev/null", O_RDWR), i;
            if (fd >= 0) { dup2(fd, 0); dup2(fd, 1); dup2(fd, 2); }
            for (i = 3; i < 1024; i++) close(i);
            setsid();
            execvp(argv[0], argv);
            _exit(127);
        }
        _exit(0);
    }
    if (p > 0) waitpid(p, NULL, 0);
}

/* ---- what the server prints: a pipe in place of stdout and stderr ----------------------------------------------- */

#define LX_CONS 8
#define LX_HIST (64 * 1024)
static pthread_mutex_t lx_olock = PTHREAD_MUTEX_INITIALIZER;
static int  lx_out = -1;                /* the real stdout */
static int  lx_logfd = -1;              /* lobby.log, with the icon */
static char lx_hist[LX_HIST];           /* the last output, for a console that connects */
static size_t lx_nhist;
static struct { int fd, once; unsigned id; } lx_con[LX_CONS];
static unsigned lx_next_id = 1;
static volatile int lx_reader_done;

static void lx_send_all(int fd, const char *p, size_t n)
{
    while (n) {
        ssize_t w = send(fd, p, n, MSG_NOSIGNAL | MSG_DONTWAIT);
        if (w <= 0) return;                 /* a console that does not read loses what it missed */
        p += w; n -= (size_t)w;
    }
}

static void lx_write_all(int fd, const char *p, size_t n)
{
    while (n) {
        ssize_t w = write(fd, p, n);
        if (w <= 0) { if (w < 0 && errno == EINTR) continue; return; }
        p += w; n -= (size_t)w;
    }
}

/* One line of output (with its \n). A line "\x1d<id>" is the end of a one-command console's command. */
static void lx_line(const char *p, size_t n)
{
    int i;
    if (n && p[0] == 0x1d) {
        unsigned id = (unsigned)strtoul(p + 1, NULL, 10);
        pthread_mutex_lock(&lx_olock);
        for (i = 0; i < LX_CONS; i++) if (lx_con[i].fd >= 0 && lx_con[i].id == id) shutdown(lx_con[i].fd, SHUT_WR);
        pthread_mutex_unlock(&lx_olock);
        return;
    }
    if (lx_out >= 0) lx_write_all(lx_out, p, n);
    if (lx_logfd >= 0) lx_write_all(lx_logfd, p, n);
    pthread_mutex_lock(&lx_olock);
    if (n >= LX_HIST) { p += n - LX_HIST / 2; n = LX_HIST / 2; }
    if (lx_nhist + n > LX_HIST) {           /* keep the newer half */
        size_t drop = lx_nhist + n - LX_HIST / 2;
        if (drop > lx_nhist) drop = lx_nhist;
        memmove(lx_hist, lx_hist + drop, lx_nhist - drop);
        lx_nhist -= drop;
    }
    memcpy(lx_hist + lx_nhist, p, n);
    lx_nhist += n;
    for (i = 0; i < LX_CONS; i++) if (lx_con[i].fd >= 0) lx_send_all(lx_con[i].fd, p, n);
    pthread_mutex_unlock(&lx_olock);
}

static void *lx_reader(void *a)
{
    int rd = (int)(intptr_t)a;
    static char buf[8192];
    size_t have = 0;
    for (;;) {
        ssize_t got = read(rd, buf + have, sizeof buf - have);
        char *s, *nl;
        if (got < 0 && errno == EINTR) continue;
        if (got <= 0) break;
        have += (size_t)got;
        s = buf;
        while ((nl = memchr(s, '\n', have - (size_t)(s - buf))) != NULL) { lx_line(s, (size_t)(nl - s) + 1); s = nl + 1; }
        have -= (size_t)(s - buf);
        memmove(buf, s, have);
        if (have == sizeof buf) { lx_line(buf, have); have = 0; }   /* a very long line: in parts */
    }
    if (have) lx_line(buf, have);
    lx_reader_done = 1;
    return NULL;
}

static int lx_capture(void)
{
    int p[2];
    pthread_t th;
    if (pipe2(p, O_CLOEXEC) != 0) return 0;
    fflush(stdout); fflush(stderr);
    lx_out = fcntl(1, F_DUPFD_CLOEXEC, 3);
    if (lx_out < 0 || dup2(p[1], 1) < 0 || dup2(p[1], 2) < 0) return 0;
    close(p[1]);
    setvbuf(stdout, NULL, _IOLBF, 0);
    if (pthread_create(&th, NULL, lx_reader, (void *)(intptr_t)p[0]) != 0) return 0;
    pthread_detach(th);
    return 1;
}

static void lx_log_open(void)
{
    char p[600], old[620];
    struct stat st;
    path_of(p, sizeof p, "lobby.log");
    if (stat(p, &st) == 0 && st.st_size > 8 * 1024 * 1024) { snprintf(old, sizeof old, "%s.1", p); rename(p, old); }
    lx_logfd = open(p, O_WRONLY | O_CREAT | O_APPEND | O_CLOEXEC, 0644);
}

/* ---- the console socket ------------------------------------------------------------------------------------------ */

/* The server's loop sleeps up to 2 s with nobody in the room: a byte here wakes it for a command. */
static int lx_wake[2] = { -1, -1 };
static void lx_poke(void);

static void lx_cmd_push(const char *line)
{
    CMD_LOCK();
    if ((g_cmd_head + 1) % 16 != g_cmd_tail) { snprintf(g_cmd[g_cmd_head], sizeof g_cmd[0], "%s", line); g_cmd_head = (g_cmd_head + 1) % 16; }
    CMD_UNLOCK();
    lx_poke();
}

static void lx_poke(void)
{
    if (lx_wake[1] >= 0) { char b = 1; if (write(lx_wake[1], &b, 1) < 0) { /* full: it is awake already */ } }
}

/* The loop's poll: the wake pipe's read end (-1: none), and emptying it. */
static int lx_wake_fd(void) { return lx_wake[0]; }
static void lx_wake_drain(void)
{
    char b[64];
    while (read(lx_wake[0], b, sizeof b) > 0) { }
}

/* The main loop's command list met the end of a one-command console's command: after what it printed. */
static void lx_cmd_mark(const char *line)
{
    fflush(stdout);
    lx_write_all(1, line, strlen(line));
    lx_write_all(1, "\n", 1);
}

static void *lx_con_thread(void *a)
{
    int fd = (int)(intptr_t)a, slot = -1, once = 0, i;
    unsigned id = 0;
    char buf[1024], line[600];
    size_t have = 0;
    struct { pid_t pid; uid_t uid; gid_t gid; } cr;
    socklen_t cl = sizeof cr;
    if (getsockopt(fd, SOL_SOCKET, SO_PEERCRED, &cr, &cl) != 0 || (cr.uid != geteuid() && cr.uid != 0)) {
        close(fd);
        return NULL;
    }
    for (;;) {                                          /* lines: "MVC2CON [once]", then commands */
        ssize_t got = recv(fd, buf + have, sizeof buf - 1 - have, 0);
        char *s, *nl;
        if (got < 0 && errno == EINTR) continue;
        if (got <= 0) break;
        have += (size_t)got;
        s = buf;
        while ((nl = memchr(s, '\n', have - (size_t)(s - buf))) != NULL) {
            size_t n = (size_t)(nl - s);
            if (n > 0 && s[n - 1] == '\r') n--;
            snprintf(line, sizeof line, "%.*s", (int)(n < 500 ? n : 500), s);
            s = nl + 1;
            if (slot < 0) {                             /* the greeting */
                if (strncmp(line, "MVC2CON", 7)) goto done;
                once = strstr(line, "once") != NULL;
                pthread_mutex_lock(&lx_olock);
                for (i = 0; i < LX_CONS && slot < 0; i++) if (lx_con[i].fd < 0) slot = i;
                if (slot < 0) { pthread_mutex_unlock(&lx_olock); lx_send_all(fd, "too many consoles open\n", 23); goto done; }
                id = lx_next_id++;
                if (!once) lx_send_all(fd, lx_hist, lx_nhist);   /* what it printed so far, then what comes */
                lx_con[slot].fd = fd; lx_con[slot].once = once; lx_con[slot].id = id;
                pthread_mutex_unlock(&lx_olock);
                continue;
            }
            if (!line[0]) continue;
            if (!once) { printf("> %s\n", line); fflush(stdout); }   /* in the log and the other consoles */
            lx_cmd_push(line);
            if (once) { char m[24]; snprintf(m, sizeof m, "\x1d%u", id); lx_cmd_push(m); }
        }
        have -= (size_t)(s - buf);
        memmove(buf, s, have);
        if (have >= sizeof buf - 1) have = 0;          /* an overlong line: dropped */
    }
done:
    pthread_mutex_lock(&lx_olock);
    if (slot >= 0) lx_con[slot].fd = -1;
    pthread_mutex_unlock(&lx_olock);
    close(fd);
    return NULL;
}

static void *lx_accept_thread(void *a)
{
    (void)a;
    for (;;) {
        int fd = accept4(lx_sock, NULL, NULL, SOCK_CLOEXEC);
        pthread_t th;
        if (fd < 0) { if (errno == EINTR || errno == ECONNABORTED) continue; usleep(200000); continue; }
        if (pthread_create(&th, NULL, lx_con_thread, (void *)(intptr_t)fd) != 0) close(fd);
        else pthread_detach(th);
    }
    return NULL;
}

static int lx_sock_addr(struct sockaddr_un *a, const char *data)
{
    memset(a, 0, sizeof *a);
    a->sun_family = AF_UNIX;
    if (strlen(data) + sizeof "/console.sock" > sizeof a->sun_path) return 0;
    snprintf(a->sun_path, sizeof a->sun_path, "%s/console.sock", data);
    return 1;
}

/* 1: a server already answers on this data folder's console. 0: the console is listening (or off: the log says
 * why). */
static int lx_sock_open(void)
{
    struct sockaddr_un a;
    int s;
    pthread_t th;
    if (!lx_sock_addr(&a, g_data)) { logf_("console: off (the data folder's path is too long for console.sock)"); return 0; }
    snprintf(lx_sock_path, sizeof lx_sock_path, "%s", a.sun_path);
    s = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (s >= 0 && connect(s, (struct sockaddr *)&a, sizeof a) == 0) { close(s); return 1; }
    if (s >= 0) close(s);
    unlink(a.sun_path);                                 /* left by a server that did not stop cleanly */
    s = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (s < 0 || bind(s, (struct sockaddr *)&a, sizeof a) != 0 || chmod(a.sun_path, 0600) != 0 || listen(s, 4) != 0) {
        logf_("console: off (console.sock in %s: %s)", g_data, strerror(errno));
        if (s >= 0) close(s);
        lx_sock_path[0] = 0;
        return 0;
    }
    lx_sock = s;
    if (pthread_create(&th, NULL, lx_accept_thread, NULL) == 0) pthread_detach(th);
    return 0;
}

/* ---- "mvc2_lobby console [command]" ------------------------------------------------------------------------------ */

static int lx_console_client(int argc, char **argv)
{
    struct sockaddr_un a;
    char cmd[512] = "", buf[4096];
    const char *data = NULL;
    int i, s, once;
    for (i = 2; i < argc; i++) {
        if (!strcmp(argv[i], "--data") && i + 1 < argc) { data = argv[++i]; continue; }
        if (strlen(cmd) + strlen(argv[i]) + 2 < sizeof cmd) { if (cmd[0]) strcat(cmd, " "); strcat(cmd, argv[i]); }
    }
    if (data) snprintf(g_data, sizeof g_data, "%s", data);
    else default_data_dir(argv[0]);
    once = cmd[0] != 0;
    if (!lx_sock_addr(&a, g_data)) { fprintf(stderr, "the data folder's path is too long: %s\n", g_data); return 1; }
    s = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (s < 0 || connect(s, (struct sockaddr *)&a, sizeof a) != 0) {
        int e = errno;
        fprintf(stderr, "no server answers in %s (%s)\n", g_data, strerror(e));
        if (e == EACCES || e == EPERM)
            fprintf(stderr, "it runs as another user: run this as that user, or with sudo\n");
        else if (!data && access("/var/lib/mvc2-lobby", F_OK) == 0 && strcmp(g_data, "/var/lib/mvc2-lobby"))
            fprintf(stderr, "for the systemd service: sudo %s console --data /var/lib/mvc2-lobby\n", argv[0]);
        return 1;
    }
    {
        const char *hello = once ? "MVC2CON once\n" : "MVC2CON\n";
        send(s, hello, strlen(hello), MSG_NOSIGNAL);
    }
    if (once) {
        ssize_t got;
        strcat(cmd, "\n");
        send(s, cmd, strlen(cmd), MSG_NOSIGNAL);
        while ((got = recv(s, buf, sizeof buf, 0)) > 0) {
            fwrite(buf, 1, (size_t)got, stdout);
            fflush(stdout);
        }
        close(s);
        return 0;
    }
    fprintf(stderr, "the server's console (%s): type help for its commands; quit stops the server, Ctrl+D leaves\n", g_data);
    for (;;) {
        struct pollfd pf[2];
        pf[0].fd = 0; pf[0].events = POLLIN; pf[0].revents = 0;
        pf[1].fd = s; pf[1].events = POLLIN; pf[1].revents = 0;
        if (poll(pf, 2, -1) < 0) { if (errno == EINTR) continue; break; }
        if (pf[1].revents) {
            ssize_t got = recv(s, buf, sizeof buf, 0);
            if (got <= 0) { fprintf(stderr, "the server stopped\n"); break; }
            fwrite(buf, 1, (size_t)got, stdout);
            fflush(stdout);
        }
        if (pf[0].revents) {
            ssize_t got = read(0, buf, sizeof buf);
            if (got <= 0) break;
            send(s, buf, (size_t)got, MSG_NOSIGNAL);
        }
    }
    close(s);
    return 0;
}

/* ---- the tray icon ------------------------------------------------------------------------------------------------ */

typedef void *Obj;
static int  (*p_gtk_init_check)(int *, char ***);
static Obj  (*p_gtk_menu_new)(void);
static Obj  (*p_gtk_menu_item_new_with_label)(const char *);
static Obj  (*p_gtk_check_menu_item_new_with_label)(const char *);
static void (*p_gtk_check_menu_item_set_active)(Obj, int);
static int  (*p_gtk_check_menu_item_get_active)(Obj);
static Obj  (*p_gtk_separator_menu_item_new)(void);
static void (*p_gtk_menu_shell_append)(Obj, Obj);
static void (*p_gtk_widget_show_all)(Obj);
static void (*p_gtk_widget_set_sensitive)(Obj, int);
static void (*p_gtk_menu_item_set_label)(Obj, const char *);
static void (*p_gtk_main)(void);
static Obj  (*p_gtk_message_dialog_new)(Obj, int, int, int, const char *, ...);
static void (*p_gtk_window_set_title)(Obj, const char *);
static void (*p_gtk_window_set_keep_above)(Obj, int);
static int  (*p_gtk_dialog_run)(Obj);
static void (*p_gtk_widget_destroy)(Obj);
static Obj  (*p_gtk_clipboard_get)(void *);
static void (*p_gtk_clipboard_set_text)(Obj, const char *, int);
static void (*p_gtk_clipboard_store)(Obj);
static void *(*p_gdk_atom_intern)(const char *, int);
static unsigned long (*p_g_signal_connect_data)(Obj, const char *, void (*)(void), void *, void *, int);
static unsigned (*p_g_timeout_add)(unsigned, int (*)(void *), void *);
static Obj  (*p_app_indicator_new)(const char *, const char *, int);
static void (*p_app_indicator_set_status)(Obj, int);
static void (*p_app_indicator_set_menu)(Obj, Obj);
static void (*p_app_indicator_set_title)(Obj, const char *);
static void (*p_app_indicator_set_icon_theme_path)(Obj, const char *);

#define LX_SYM(lib, name) (*(void **)&p_##name = dlsym(lib, #name))

static Obj lx_ind, lx_state_item, lx_addr_item;
static pthread_mutex_t lx_tlock = PTHREAD_MUTEX_INITIALIZER;
static char lx_tip[160] = "starting";
static volatile int lx_people, lx_tray_started;
static char lx_icon_dir[4096];

/* "Copy the join address": this PC's address on the way out (no packet is sent), and the room's port */
static void lx_join_address(char *out, size_t n)
{
    int s = socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC, 0);
    struct sockaddr_in a, me;
    socklen_t ml = sizeof me;
    char ip[64] = "127.0.0.1";
    memset(&a, 0, sizeof a);
    a.sin_family = AF_INET;
    a.sin_port = htons(9);
    inet_pton(AF_INET, "192.0.2.1", &a.sin_addr);
    if (s >= 0 && connect(s, (struct sockaddr *)&a, sizeof a) == 0 && getsockname(s, (struct sockaddr *)&me, &ml) == 0)
        inet_ntop(AF_INET, &me.sin_addr, ip, sizeof ip);
    if (s >= 0) close(s);
    snprintf(out, n, "%s:%d", ip, S.port);
}

static void lx_autostart_path(char *out, size_t n)
{
    const char *x = getenv("XDG_CONFIG_HOME"), *h = getenv("HOME");
    if (x && *x) snprintf(out, n, "%s/autostart/mvc2-server.desktop", x);
    else snprintf(out, n, "%s/.config/autostart/mvc2-server.desktop", h ? h : "");
}

static void lx_autostart_set(int on)
{
    char p[4200], exe[4096], dir[4200], *sl;
    FILE *f;
    lx_autostart_path(p, sizeof p);
    if (!on) { unlink(p); return; }
    snprintf(dir, sizeof dir, "%s", p);
    if ((sl = strrchr(dir, '/')) != NULL) { *sl = 0; mkdir(dir, 0755); }
    lx_exe(exe, sizeof exe);
    if (!(f = fopen(p, "w"))) return;
    fprintf(f, "[Desktop Entry]\nType=Application\nName=MvC2 Server\nComment=The MvC2 Recomp room server, in the tray\n"
               "Exec=\"%s\" --data \"%s\"\nIcon=mvc2-server\nTerminal=false\nX-GNOME-Autostart-enabled=true\n", exe, g_data);
    fclose(f);
}

static void lx_on_console(void *item, void *data)
{
    static const char *const terms[][2] = {
        { "x-terminal-emulator", "-e" }, { "gnome-terminal", "--" }, { "konsole", "-e" }, { "xfce4-terminal", "-x" },
        { "mate-terminal", "-x" }, { "kgx", "--" }, { "ptyxis", "--" }, { "tilix", "-e" }, { "kitty", NULL },
        { "alacritty", "-e" }, { "foot", NULL }, { "wezterm", "start" }, { "xterm", "-e" },
    };
    const char *t = getenv("TERMINAL");
    char exe[4096];
    size_t i;
    (void)item; (void)data;
    lx_exe(exe, sizeof exe);
    if (t && *t && lx_on_path(t)) {
        char *argv[] = { (char *)t, "-e", exe, "console", "--data", g_data, NULL };
        lx_spawn(argv);
        return;
    }
    for (i = 0; i < sizeof terms / sizeof terms[0]; i++) {
        if (!lx_on_path(terms[i][0])) continue;
        if (terms[i][1]) { char *argv[] = { (char *)terms[i][0], (char *)terms[i][1], exe, "console", "--data", g_data, NULL }; lx_spawn(argv); }
        else { char *argv[] = { (char *)terms[i][0], exe, "console", "--data", g_data, NULL }; lx_spawn(argv); }
        return;
    }
    logf_("tray: no terminal program found (set TERMINAL); the console: %s console --data %s", exe, g_data);
}

static void lx_on_web(void *item, void *data)
{
    char url[64];
    char *argv[] = { "xdg-open", url, NULL };
    (void)item; (void)data;
    snprintf(url, sizeof url, "http://localhost:%d/", S.web_port);
    lx_spawn(argv);
}

static void lx_on_copy(void *item, void *data)
{
    char addr[96];
    Obj cb;
    (void)item; (void)data;
    lx_join_address(addr, sizeof addr);
    cb = p_gtk_clipboard_get(p_gdk_atom_intern("CLIPBOARD", 0));
    p_gtk_clipboard_set_text(cb, addr, -1);
    p_gtk_clipboard_store(cb);
}

static void lx_on_autostart(void *item, void *data)
{
    (void)data;
    lx_autostart_set(p_gtk_check_menu_item_get_active(item));
}

static void lx_on_quit(void *item, void *data)
{
    (void)item; (void)data;
    if (lx_people > 0) {
        char q[160];
        Obj d;
        int r;
        snprintf(q, sizeof q, "%d %s in the room. Stop the server anyway?", lx_people, lx_people == 1 ? "person is" : "people are");
        d = p_gtk_message_dialog_new(NULL, 1 /* MODAL */, 2 /* QUESTION */, 4 /* YES_NO */, "%s", q);
        p_gtk_window_set_title(d, "MvC2 server");
        p_gtk_window_set_keep_above(d, 1);
        r = p_gtk_dialog_run(d);
        p_gtk_widget_destroy(d);
        if (r != -8 /* YES */) return;
    }
    g_quit = 1;                                         /* the server's clean stop, as Ctrl+C */
}

static int lx_on_timer(void *data)
{
    char tip[160], line[300], addr[96];
    (void)data;
    pthread_mutex_lock(&lx_tlock);
    snprintf(tip, sizeof tip, "%s", lx_tip);
    pthread_mutex_unlock(&lx_tlock);
    snprintf(line, sizeof line, "MvC2 server \"%s\": %s", S.name, tip);
    p_gtk_menu_item_set_label(lx_state_item, line);
    p_app_indicator_set_title(lx_ind, line);
    lx_join_address(addr, sizeof addr);
    snprintf(line, sizeof line, "Copy the join address (%s)", addr);
    p_gtk_menu_item_set_label(lx_addr_item, line);
    return 1;                                           /* keep the timer */
}

static Obj lx_add(Obj menu, Obj it, void (*cb)(void *, void *), const char *sig)
{
    if (cb) p_g_signal_connect_data(it, sig, (void (*)(void))cb, NULL, NULL, 0);
    p_gtk_menu_shell_append(menu, it);
    return it;
}

static void *lx_tray_thread(void *a)
{
    Obj menu, auto_item;
    char p[4200];
    (void)a;
    if (!p_gtk_init_check(NULL, NULL)) { logf_("tray: GTK could not open the display: the server runs without its icon"); return NULL; }
    if (lx_icon_dir[0]) {
        lx_ind = p_app_indicator_new("mvc2-server", "mvc2-server", 0 /* APPLICATION_STATUS */);
        p_app_indicator_set_icon_theme_path(lx_ind, lx_icon_dir);
    } else lx_ind = p_app_indicator_new("mvc2-server", "network-server", 0);
    menu = p_gtk_menu_new();
    lx_state_item = lx_add(menu, p_gtk_menu_item_new_with_label("MvC2 server: starting"), NULL, NULL);
    p_gtk_widget_set_sensitive(lx_state_item, 0);
    p_gtk_menu_shell_append(menu, p_gtk_separator_menu_item_new());
    lx_add(menu, p_gtk_menu_item_new_with_label("Console"), lx_on_console, "activate");
    lx_add(menu, p_gtk_menu_item_new_with_label("Open the web page"), lx_on_web, "activate");
    lx_addr_item = lx_add(menu, p_gtk_menu_item_new_with_label("Copy the join address"), lx_on_copy, "activate");
    p_gtk_menu_shell_append(menu, p_gtk_separator_menu_item_new());
    auto_item = p_gtk_check_menu_item_new_with_label("Start at login");
    lx_autostart_path(p, sizeof p);
    p_gtk_check_menu_item_set_active(auto_item, access(p, F_OK) == 0);   /* before its handler: no write now */
    lx_add(menu, auto_item, lx_on_autostart, "toggled");
    p_gtk_menu_shell_append(menu, p_gtk_separator_menu_item_new());
    lx_add(menu, p_gtk_menu_item_new_with_label("Quit"), lx_on_quit, "activate");
    p_gtk_widget_show_all(menu);
    p_app_indicator_set_menu(lx_ind, menu);
    p_app_indicator_set_title(lx_ind, "MvC2 server");
    p_app_indicator_set_status(lx_ind, 1 /* ACTIVE */);
    lx_on_timer(NULL);
    p_g_timeout_add(2000, lx_on_timer, NULL);
    logf_("tray: the icon is up (Console, Open the web page, Copy the join address, Quit); -cli runs without it");
    if (lx_on_path("notify-send")) {
        char icon[4200], *argv[] = { "notify-send", "-a", "MvC2 server", "-i", icon, "MvC2 server is running",
                                     "Its icon is in the panel's tray: Console, the web page and Quit are there.", NULL };
        if (lx_icon_dir[0]) snprintf(icon, sizeof icon, "%s/mvc2-server.png", lx_icon_dir);
        else snprintf(icon, sizeof icon, "network-server");
        lx_spawn(argv);
    }
    p_gtk_main();
    return NULL;
}

/* The libraries, or why not (then the server runs without the icon). */
static int lx_tray_load(char *why, size_t whyn)
{
    static const char *const ind_libs[] = { "libayatana-appindicator3.so.1", "libappindicator3.so.1" };
    void *gtk, *ind = NULL;
    size_t i;
    if (!(gtk = dlopen("libgtk-3.so.0", RTLD_NOW | RTLD_GLOBAL))) { snprintf(why, whyn, "GTK 3 is not installed (libgtk-3.so.0)"); return 0; }
    for (i = 0; i < sizeof ind_libs / sizeof ind_libs[0] && !ind; i++) ind = dlopen(ind_libs[i], RTLD_NOW | RTLD_GLOBAL);
    if (!ind) { snprintf(why, whyn, "no AppIndicator library: install libayatana-appindicator3-1"); return 0; }
    LX_SYM(gtk, gtk_init_check); LX_SYM(gtk, gtk_menu_new); LX_SYM(gtk, gtk_menu_item_new_with_label);
    LX_SYM(gtk, gtk_check_menu_item_new_with_label); LX_SYM(gtk, gtk_check_menu_item_set_active);
    LX_SYM(gtk, gtk_check_menu_item_get_active); LX_SYM(gtk, gtk_separator_menu_item_new);
    LX_SYM(gtk, gtk_menu_shell_append); LX_SYM(gtk, gtk_widget_show_all); LX_SYM(gtk, gtk_widget_set_sensitive);
    LX_SYM(gtk, gtk_menu_item_set_label); LX_SYM(gtk, gtk_main); LX_SYM(gtk, gtk_message_dialog_new);
    LX_SYM(gtk, gtk_window_set_title); LX_SYM(gtk, gtk_window_set_keep_above); LX_SYM(gtk, gtk_dialog_run);
    LX_SYM(gtk, gtk_widget_destroy); LX_SYM(gtk, gtk_clipboard_get); LX_SYM(gtk, gtk_clipboard_set_text);
    LX_SYM(gtk, gtk_clipboard_store);
    LX_SYM(RTLD_DEFAULT, gdk_atom_intern); LX_SYM(RTLD_DEFAULT, g_signal_connect_data); LX_SYM(RTLD_DEFAULT, g_timeout_add);
    LX_SYM(ind, app_indicator_new); LX_SYM(ind, app_indicator_set_status); LX_SYM(ind, app_indicator_set_menu);
    LX_SYM(ind, app_indicator_set_title); LX_SYM(ind, app_indicator_set_icon_theme_path);
    if (!p_gtk_init_check || !p_gtk_menu_new || !p_gtk_menu_item_new_with_label || !p_gtk_check_menu_item_new_with_label ||
        !p_gtk_check_menu_item_set_active || !p_gtk_check_menu_item_get_active || !p_gtk_separator_menu_item_new ||
        !p_gtk_menu_shell_append || !p_gtk_widget_show_all || !p_gtk_widget_set_sensitive || !p_gtk_menu_item_set_label ||
        !p_gtk_main || !p_gtk_message_dialog_new || !p_gtk_window_set_title || !p_gtk_window_set_keep_above ||
        !p_gtk_dialog_run || !p_gtk_widget_destroy || !p_gtk_clipboard_get || !p_gtk_clipboard_set_text ||
        !p_gtk_clipboard_store || !p_gdk_atom_intern || !p_g_signal_connect_data || !p_g_timeout_add ||
        !p_app_indicator_new || !p_app_indicator_set_status || !p_app_indicator_set_menu || !p_app_indicator_set_title ||
        !p_app_indicator_set_icon_theme_path) {
        snprintf(why, whyn, "the GTK or AppIndicator library lacks a function this program uses");
        return 0;
    }
    {   /* the icon: mvc2-server.png beside the program (the AppImage keeps it there), else the theme's server icon */
        char exe[4096], *sl, png[4200];
        ssize_t k = readlink("/proc/self/exe", exe, sizeof exe - 1);
        exe[k > 0 ? k : 0] = 0;
        if ((sl = strrchr(exe, '/')) != NULL) *sl = 0;
        snprintf(png, sizeof png, "%s/mvc2-server.png", exe);
        if (access(png, R_OK) == 0) snprintf(lx_icon_dir, sizeof lx_icon_dir, "%s", exe);
    }
    return 1;
}

/* ---- from the server ---------------------------------------------------------------------------------------------- */

static int lx_has_arg(int argc, char **argv, const char *a)
{
    int i;
    for (i = 1; i < argc; i++) if (!strcmp(argv[i], a)) return 1;
    return 0;
}

/* After the data folder is made, before anything is printed: 1 = stop (a server already runs from this folder). */
static int lx_start(int argc, char **argv)
{
    const char *x = getenv("DISPLAY"), *w = getenv("WAYLAND_DISPLAY");
    int cli = lx_has_arg(argc, argv, "-cli") || lx_has_arg(argc, argv, "--cli");
    char why[160];
    if (!cli && ((x && *x) || (w && *w))) {
        if (lx_tray_load(why, sizeof why)) lx_tray_mode = 1;
        else fprintf(stderr, "no tray icon (%s): the server runs in this terminal\n", why);
    }
    {
        struct sockaddr_un a;
        int s = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
        if (s >= 0 && lx_sock_addr(&a, g_data) && connect(s, (struct sockaddr *)&a, sizeof a) == 0) {
            close(s);
            fprintf(stderr, "an MvC2 server already runs from %s (its console: %s console --data %s)\n", g_data, argv[0], g_data);
            if (lx_tray_mode && lx_on_path("notify-send")) {
                char *nargv[] = { "notify-send", "-a", "MvC2 server", "MvC2 server",
                                  "The server is already running: its icon is in the panel's tray.", NULL };
                lx_spawn(nargv);
            }
            return 1;
        }
        if (s >= 0) close(s);
    }
    if (lx_tray_mode) lx_log_open();
    if (pipe2(lx_wake, O_CLOEXEC | O_NONBLOCK) != 0) lx_wake[0] = lx_wake[1] = -1;
    for (int i = 0; i < LX_CONS; i++) lx_con[i].fd = -1;
    if (!lx_capture()) fprintf(stderr, "console: the server's output could not be captured; mvc2_lobby console shows only what comes next\n");
    if (lx_sock_open()) { fprintf(stderr, "an MvC2 server already runs from %s\n", g_data); return 1; }
    return 0;
}

/* Every pass of the server's loop: the icon's state line, once a second; the icon itself once the server is up. */
static void lx_tick(void)
{
    static long long last;
    long long t = now_ms();
    char tip[160];
    int people;
    if (!lx_tray_mode) return;
    if (!lx_tray_started) {
        pthread_t th;
        lx_tray_started = 1;
        if (pthread_create(&th, NULL, lx_tray_thread, NULL) == 0) pthread_detach(th);
    }
    if (t - last < 1000) return;
    last = t;
    people = room_count();
    lx_people = people;
    if (g_m.state == MS_RUNNING) snprintf(tip, sizeof tip, "%d in the room, %s vs %s", people, g_m.name[0], g_m.name[1]);
    else snprintf(tip, sizeof tip, "%d in the room%s", people, S.paused ? ", line paused" : "");
    pthread_mutex_lock(&lx_tlock);
    snprintf(lx_tip, sizeof lx_tip, "%s", tip);
    pthread_mutex_unlock(&lx_tlock);
}

/* The server returned: its last output written out; with the icon, a server that never got up says why in a box
 * (started from the app menu, it has no terminal). */
static void lx_end(int rc)
{
    int i, nul;
    if (lx_out >= 0) {
        fflush(stdout); fflush(stderr);
        nul = open("/dev/null", O_WRONLY);
        if (nul >= 0) { dup2(nul, 1); dup2(nul, 2); close(nul); }     /* the pipe's last writers: the reader ends */
        for (i = 0; i < 100 && !lx_reader_done; i++) usleep(10000);
    }
    if (lx_sock_path[0]) unlink(lx_sock_path);
    if (lx_tray_mode && !lx_tray_started && rc != 0 && p_gtk_init_check(NULL, NULL)) {
        char text[1400];
        size_t k, from;
        int lines = 0;
        pthread_mutex_lock(&lx_olock);
        for (from = lx_nhist; from > 0 && lines < 7; from--) if (lx_hist[from - 1] == '\n') lines++;
        k = lx_nhist - from;
        if (k > 1200) { from = lx_nhist - 1200; k = 1200; }
        snprintf(text, sizeof text, "The MvC2 server could not start.\n\n%.*s", (int)k, lx_hist + from);
        pthread_mutex_unlock(&lx_olock);
        {
            Obj d = p_gtk_message_dialog_new(NULL, 1, 3 /* ERROR */, 1 /* OK */, "%s", text);
            p_gtk_window_set_title(d, "MvC2 server");
            p_gtk_dialog_run(d);
            p_gtk_widget_destroy(d);
        }
    }
}
