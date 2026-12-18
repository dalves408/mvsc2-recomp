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
#include <ctype.h>
#include <sys/statvfs.h>
#include <grp.h>
#include <dirent.h>

#include "lobby_qr.c"                   /* the tray's QR code */

/* ---- the program and its data folder ---------------------------------------------------------------------------- */

static void lx_lcd_tick(void);                /* lcd_mvc2.c, included at the end */
static char lx_hub_groups[40];                /* the screen's groups (spi gpio) for the hub's service */
static int lx_hub_install(int kind, const char *self, const char *groups);
static void lx_hub_unregister(void);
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
/* the password and QR windows */
static Obj  (*p_gtk_window_new)(int);
static void (*p_gtk_window_set_position)(Obj, int);
static void (*p_gtk_window_set_resizable)(Obj, int);
static void (*p_gtk_window_present)(Obj);
static Obj  (*p_gtk_box_new)(int, int);
static void (*p_gtk_box_pack_start)(Obj, Obj, int, int, unsigned);
static void (*p_gtk_container_add)(Obj, Obj);
static void (*p_gtk_container_set_border_width)(Obj, unsigned);
static Obj  (*p_gtk_label_new)(const char *);
static void (*p_gtk_label_set_text)(Obj, const char *);
static void (*p_gtk_label_set_line_wrap)(Obj, int);
static void (*p_gtk_label_set_max_width_chars)(Obj, int);
static void (*p_gtk_label_set_xalign)(Obj, float);
static void (*p_gtk_label_set_justify)(Obj, int);
static Obj  (*p_gtk_entry_new)(void);
static void (*p_gtk_entry_set_visibility)(Obj, int);
static const char *(*p_gtk_entry_get_text)(Obj);
static void (*p_gtk_entry_set_text)(Obj, const char *);
static Obj  (*p_gtk_button_new_with_label)(const char *);
static void (*p_gtk_widget_set_halign)(Obj, int);
static void (*p_gtk_widget_set_visible)(Obj, int);
static void (*p_gtk_widget_grab_focus)(Obj);
static void (*p_gtk_widget_set_can_focus)(Obj, int);
static Obj  (*p_gtk_image_new)(void);
static void (*p_gtk_image_set_from_pixbuf)(Obj, Obj);
static Obj  (*p_gtk_widget_get_style_context)(Obj);
static void (*p_gtk_style_context_add_class)(Obj, const char *);
static Obj  (*p_gtk_css_provider_new)(void);
static int  (*p_gtk_css_provider_load_from_data)(Obj, const char *, long, void **);
static void (*p_gtk_style_context_add_provider_for_screen)(Obj, Obj, unsigned);
static Obj  (*p_gdk_screen_get_default)(void);
static Obj  (*p_gdk_pixbuf_new_from_data)(const unsigned char *, int, int, int, int, int, int, void (*)(unsigned char *, void *), void *);
static void (*p_g_object_unref)(Obj);

#define LX_SYM(lib, name) (*(void **)&p_##name = dlsym(lib, #name))

static Obj lx_ind, lx_state_item, lx_addr_item, lx_web_item;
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

/* ---- the windows: the game's look (src/mvc2_ui.c's palette) in GTK's CSS ---- */

/* two palettes, one layout: the desktop's light or dark setting picks one when a window opens */
static const char LX_CSS_DARK[] =
    "window.mvc2 { background-image: linear-gradient(to bottom, #142060, #090f34 55%, #030410); }\n"
    ".mvc2 label { color: #d6def6; }\n"
    ".mvc2 .strip { background-color: #f4f4f8; color: #de1e24; }\n"
    ".mvc2 .title { color: #fce420; text-shadow: 3px 3px #de1e24, -1px -1px #000000, 1px 1px #000000; }\n"
    ".mvc2 .note { background-color: #07091a; border: 1px solid #9cacf0; }\n"
    ".mvc2 .head { color: #d6def6; }\n"
    ".mvc2 entry { background-color: #07091a; color: #f6f6fc; border: 1px solid #6070c8; caret-color: #f6f6fc; }\n"
    ".mvc2 entry:focus { border: 2px solid #9cacf0; }\n"
    ".mvc2 .err { color: #fa4040; }\n.mvc2 .ok { color: #78e68c; }\n.mvc2 .warn { color: #fce420; }\n"
    ".mvc2 .dim { color: #808ec6; }\n.mvc2 .addr { color: #f6f6fc; }\n";

static const char LX_CSS_LIGHT[] =
    "window.mvc2 { background-image: linear-gradient(to bottom, #ffffff, #e6eafa 55%, #cdd5f4); }\n"
    ".mvc2 label { color: #1a2350; }\n"
    ".mvc2 .strip { background-color: #142060; color: #fce420; }\n"
    ".mvc2 .title { color: #de1e24; text-shadow: 3px 3px #fce420, -1px -1px #142060, 1px 1px #142060; }\n"
    ".mvc2 .note { background-color: #ffffff; border: 1px solid #6070c8; }\n"
    ".mvc2 .head { color: #142060; }\n"
    ".mvc2 entry { background-color: #ffffff; color: #101838; border: 1px solid #8090d0; caret-color: #101838; }\n"
    ".mvc2 entry:focus { border: 2px solid #2840b2; }\n"
    ".mvc2 .err { color: #c01018; }\n.mvc2 .ok { color: #157a34; }\n.mvc2 .warn { color: #8a5a00; }\n"
    ".mvc2 .dim { color: #4a5890; }\n.mvc2 .addr { color: #101838; }\n";

static const char LX_CSS_BOTH[] =
    ".mvc2 .strip { font-weight: bold; font-style: italic; letter-spacing: 3px; padding: 3px 12px; }\n"
    ".mvc2 .title { font-family: Impact, 'Anton', 'Arial Black', sans-serif; font-size: 26pt; font-weight: 900; font-style: italic; }\n"
    ".mvc2 .note { border-radius: 10px; padding: 10px 12px; }\n"
    ".mvc2 .head { font-weight: bold; }\n"
    ".mvc2 entry { background-image: none; border-radius: 8px; padding: 6px 10px; box-shadow: none; }\n"
    ".mvc2 button { background-image: none; background-color: #2840b2; color: #ffffff; border: 2px solid #9cacf0;"
    " border-radius: 10px; font-weight: bold; letter-spacing: 2px; padding: 6px 22px; box-shadow: none; text-shadow: none; }\n"
    ".mvc2 button label { color: #ffffff; }\n"
    ".mvc2 button:hover { background-color: #3a5ad6; }\n"
    ".mvc2 button.primary { background-color: #de1e24; border-color: #ffb0b0; }\n"
    ".mvc2 button.primary:hover { background-color: #fa4040; }\n"
    ".mvc2 button:disabled { opacity: 0.6; }\n"
    ".mvc2 .dim { font-size: smaller; }\n.mvc2 .addr { font-weight: bold; }\n";

/* GLib and GIO's: optional, for the desktop's light or dark setting */
static void *(*p_g_settings_schema_source_get_default)(void);
static void *(*p_g_settings_schema_source_lookup)(void *, const char *, int);
static int   (*p_g_settings_schema_has_key)(void *, const char *);
static void  (*p_g_settings_schema_unref)(void *);
static Obj   (*p_g_settings_new)(const char *);
static char *(*p_g_settings_get_string)(Obj, const char *);
static void  (*p_g_free)(void *);
static Obj   (*p_gtk_settings_get_default)(void);
static void  (*p_g_object_get)(Obj, const char *, ...);

static int lx_has_dark(const char *s)
{
    char low[256];
    size_t k;
    if (!s) return 0;
    for (k = 0; s[k] && k < sizeof low - 1; k++) low[k] = (char)tolower((unsigned char)s[k]);
    low[k] = 0;
    return strstr(low, "dark") != NULL;
}

/* 1 when the desktop asks for dark: GNOME's (and the portal's) color-scheme, then GTK's own dark
   preference, then a theme whose name says dark (Adwaita-dark, Yaru-dark, Mint-Y-Dark, Breeze-Dark ...) */
static int lx_desktop_dark(void)
{
    const char *env = getenv("GTK_THEME");
    void *src, *sch;
    if (env && *env) return lx_has_dark(env);           /* GTK_THEME wins in GTK too */
    if (p_g_settings_schema_source_get_default && (src = p_g_settings_schema_source_get_default()) != NULL &&
        (sch = p_g_settings_schema_source_lookup(src, "org.gnome.desktop.interface", 1)) != NULL) {
        int has = p_g_settings_schema_has_key(sch, "color-scheme"), r = -1;
        p_g_settings_schema_unref(sch);
        if (has) {                                       /* a missing schema or key would abort GLib: checked first */
            Obj gs = p_g_settings_new("org.gnome.desktop.interface");
            char *v = gs ? p_g_settings_get_string(gs, "color-scheme") : NULL;
            if (v) { r = !strcmp(v, "prefer-dark") ? 1 : !strcmp(v, "prefer-light") ? 0 : -1; p_g_free(v); }
            if (gs) p_g_object_unref(gs);
            if (r >= 0) return r;
        }
    }
    if (p_gtk_settings_get_default && p_g_object_get) {
        Obj st = p_gtk_settings_get_default();
        int pref = 0;
        char *name = NULL;
        if (st) {
            p_g_object_get(st, "gtk-application-prefer-dark-theme", &pref, NULL);
            p_g_object_get(st, "gtk-theme-name", &name, NULL);
            pref = pref || lx_has_dark(name);
            if (name) p_g_free(name);
            return pref;
        }
    }
    return 0;
}

static void lx_css_apply(void)
{
    static Obj prov;
    static int was = -1;
    int dark = lx_desktop_dark();
    char css[8192];
    if (prov && dark == was) return;
    if (!prov) {
        prov = p_gtk_css_provider_new();
        p_gtk_style_context_add_provider_for_screen(p_gdk_screen_get_default(), prov, 800 /* APPLICATION */);
    }
    snprintf(css, sizeof css, "%s%s", LX_CSS_BOTH, dark ? LX_CSS_DARK : LX_CSS_LIGHT);
    p_gtk_css_provider_load_from_data(prov, css, -1, NULL);   /* replaces the old one: open windows change too */
    was = dark;
}

static void lx_class(Obj w, const char *c) { p_gtk_style_context_add_class(p_gtk_widget_get_style_context(w), c); }

static Obj lx_label(Obj box, const char *text, const char *cls, int wrap)
{
    Obj l = p_gtk_label_new(text);
    if (cls) lx_class(l, cls);
    if (wrap) { p_gtk_label_set_line_wrap(l, 1); p_gtk_label_set_max_width_chars(l, 52); }
    p_gtk_label_set_xalign(l, 0.0f);
    p_gtk_box_pack_start(box, l, 0, 0, 0);
    return l;
}

/* a window in the game's look: the white strip, the yellow title; its contents go in the box returned */
static Obj lx_window(const char *title, const char *heading, Obj *win)
{
    Obj w = p_gtk_window_new(0 /* TOPLEVEL */), box = p_gtk_box_new(1 /* VERTICAL */, 10), s, h;
    lx_css_apply();
    p_gtk_window_set_title(w, title);
    p_gtk_window_set_position(w, 1 /* CENTER */);
    p_gtk_window_set_resizable(w, 0);
    lx_class(w, "mvc2");
    p_gtk_container_set_border_width(box, 22);
    s = p_gtk_label_new("MVC2 RECOMP SERVER");
    lx_class(s, "strip");
    p_gtk_label_set_xalign(s, 1.0f);
    p_gtk_box_pack_start(box, s, 0, 0, 0);
    h = p_gtk_label_new(heading);
    lx_class(h, "title");
    p_gtk_label_set_xalign(h, 0.0f);
    p_gtk_box_pack_start(box, h, 0, 0, 0);
    p_gtk_container_add(w, box);
    *win = w;
    return box;
}

static Obj lx_button(Obj row, const char *text, int primary, void (*cb)(void *, void *))
{
    Obj b = p_gtk_button_new_with_label(text);
    if (primary) lx_class(b, "primary");
    p_g_signal_connect_data(b, "clicked", (void (*)(void))cb, NULL, NULL, 0);
    p_gtk_box_pack_start(row, b, 0, 0, 0);
    return b;
}

static void lx_qr_show(void);

static void lx_web_open(void)
{
    char url[96], code[25];
    char *argv[] = { "xdg-open", url, NULL };
    web_code_new(code);
    snprintf(url, sizeof url, "http://localhost:%d/k/%s", S.web_port, code);   /* signed in, once */
    lx_spawn(argv);
}

/* "Open the web page (create a password to enable)": two password boxes; OK gives it to the server */
static Obj lx_pw_win, lx_pw1, lx_pw2, lx_pw_err;
static int lx_pw_after, lx_pw_wait;               /* then: 1 open the web page, 2 the QR window */

static int lx_pw_wait_tick(void *d)
{
    (void)d;
    if (g_web_has_pw) { if (lx_pw_after == 2) lx_qr_show(); else lx_web_open(); return 0; }
    if (++lx_pw_wait > 80) { logf_("tray: the server did not take the password"); return 0; }
    return 1;
}

static void lx_pw_destroyed(void *w, void *d) { (void)w; (void)d; lx_pw_win = NULL; }
static void lx_pw_cancel(void *w, void *d) { (void)w; (void)d; if (lx_pw_win) p_gtk_widget_destroy(lx_pw_win); }

static void lx_pw_ok(void *w, void *d)
{
    char pw[400], cmd[420];
    const char *a = p_gtk_entry_get_text(lx_pw1), *b = p_gtk_entry_get_text(lx_pw2), *err = NULL;
    (void)w; (void)d;
    snprintf(pw, sizeof pw, "%s", a);
    if (strcmp(a, b)) err = "The two passwords are not the same. Try again.";
    else if (strlen(pw) < 8) err = "A password needs at least 8 characters.";
    else if (strlen(pw) > 127) err = "That password is too long (127 characters at most).";
    if (err) p_gtk_label_set_text(lx_pw_err, err);
    else {
        snprintf(cmd, sizeof cmd, "\x1e" "PW %s", pw);
        lx_cmd_push(cmd);
        p_gtk_entry_set_text(lx_pw1, "");
        p_gtk_entry_set_text(lx_pw2, "");
        lx_pw_wait = 0;
        p_g_timeout_add(100, lx_pw_wait_tick, NULL);
        p_gtk_widget_destroy(lx_pw_win);
    }
    memset(pw, 0, sizeof pw); memset(cmd, 0, sizeof cmd);
}

static void lx_pw_show(int after)
{
    Obj box, row;
    lx_pw_after = after;
    if (!lx_pw_win) {
        box = lx_window("MvC2 server: the web page's password", "WEB PAGE PASSWORD", &lx_pw_win);
        lx_label(box, "Create a password for the server's web page, where you run the room. You sign in with it from a "
                 "browser on this PC or another one. The QR code in the tray's menu signs your phone in without it.", "note", 1);
        lx_label(box, "PASSWORD (8 CHARACTERS OR MORE)", "head", 0);
        lx_pw1 = p_gtk_entry_new();
        p_gtk_entry_set_visibility(lx_pw1, 0);
        p_gtk_box_pack_start(box, lx_pw1, 0, 0, 0);
        lx_label(box, "THE SAME AGAIN", "head", 0);
        lx_pw2 = p_gtk_entry_new();
        p_gtk_entry_set_visibility(lx_pw2, 0);
        p_gtk_box_pack_start(box, lx_pw2, 0, 0, 0);
        lx_pw_err = lx_label(box, "", "err", 0);
        row = p_gtk_box_new(0 /* HORIZONTAL */, 10);
        p_gtk_widget_set_halign(row, 2 /* END */);
        lx_button(row, "OK", 1, lx_pw_ok);
        lx_button(row, "CANCEL", 0, lx_pw_cancel);
        p_gtk_box_pack_start(box, row, 0, 0, 0);
        p_g_signal_connect_data(lx_pw1, "activate", (void (*)(void))lx_pw_ok, NULL, NULL, 0);
        p_g_signal_connect_data(lx_pw2, "activate", (void (*)(void))lx_pw_ok, NULL, NULL, 0);
        p_g_signal_connect_data(lx_pw_win, "destroy", (void (*)(void))lx_pw_destroyed, NULL, NULL, 0);
        p_gtk_window_set_keep_above(lx_pw_win, 1);
        p_gtk_widget_show_all(lx_pw_win);
        p_gtk_widget_grab_focus(lx_pw1);
    }
    p_gtk_window_present(lx_pw_win);
}

/* ---- the QR code: a one-time sign-in link for a phone on this PC's network ---- */

static Obj lx_qr_win, lx_qr_img, lx_qr_addr, lx_qr_last, lx_qr_warn, lx_qr_lan;
static char lx_qkey[25];
static uint64_t lx_qt;
static int lx_qlan_was = -1;

static void lx_lan_ip(char *ip, size_t n)
{
    char a[96], *c;
    lx_join_address(a, sizeof a);
    if ((c = strrchr(a, ':')) != NULL) *c = 0;
    snprintf(ip, n, "%s", a);
}

static void lx_pix_free(unsigned char *p, void *d) { (void)d; free(p); }

static void lx_qr_new(void)
{
    char ip[64], url[160], shown[96];
    QrCode q;
    lx_lan_ip(ip, sizeof ip);
    web_code_new(lx_qkey);
    lx_qt = now_ms();
    snprintf(url, sizeof url, "http://%s:%d/k/%s", ip, S.web_port, lx_qkey);
    snprintf(shown, sizeof shown, "http://%s:%d/", ip, S.web_port);
    p_gtk_label_set_text(lx_qr_addr, shown);
    if (qr_encode(url, &q)) {   /* black modules on white, 4 modules of white around, 8 pixels a module */
        int sc = 8, n = q.size + 8, w = n * sc, x, y;
        unsigned char *px = malloc((size_t)w * w * 3);
        Obj pb;
        if (!px) return;
        memset(px, 255, (size_t)w * w * 3);
        for (y = 0; y < w; y++)
            for (x = 0; x < w; x++) {
                int mx = x / sc - 4, my = y / sc - 4;
                if (mx >= 0 && my >= 0 && mx < q.size && my < q.size && q.m[my][mx]) memset(px + ((size_t)y * w + x) * 3, 0, 3);
            }
        pb = p_gdk_pixbuf_new_from_data(px, 0 /* RGB */, 0, 8, w, w, w * 3, lx_pix_free, NULL);
        p_gtk_image_set_from_pixbuf(lx_qr_img, pb);
        p_g_object_unref(pb);
    }
}

static int lx_qr_tick(void *d)
{
    char who[64], line[120];
    int st;
    (void)d;
    if (!lx_qr_win) return 0;
    st = web_code_state(lx_qkey, who, sizeof who);
    if (st == 1) { snprintf(line, sizeof line, "Signed in: the browser at %s", who); p_gtk_label_set_text(lx_qr_last, line); lx_qr_new(); }
    else if (st < 0 || now_ms() - lx_qt > 120000) lx_qr_new();
    if (lx_qlan_was != g_web_lan) {
        lx_qlan_was = g_web_lan;
        p_gtk_label_set_text(lx_qr_warn, g_web_lan
            ? "The phone must be on this PC's network (its Wi-Fi). If the page does not open, let the server's port through the firewall."
            : "The web page answers this PC only, so a phone cannot open it yet.");
        p_gtk_widget_set_visible(lx_qr_lan, !g_web_lan);
        p_gtk_widget_set_sensitive(lx_qr_lan, 1);
    }
    return 1;
}

static void lx_qr_destroyed(void *w, void *d) { (void)w; (void)d; lx_qr_win = NULL; lx_qlan_was = -1; }
static void lx_qr_lan_click(void *w, void *d) { (void)w; (void)d; p_gtk_widget_set_sensitive(lx_qr_lan, 0); lx_cmd_push("\x1e" "LAN"); }

static void lx_qr_show(void)
{
    if (!lx_qr_win) {
        Obj box = lx_window("MvC2 server: sign in on your phone", "PHONE SIGN-IN", &lx_qr_win), row;
        lx_label(box, "Scan this with your phone's camera. It opens the server's web page signed in as the operator, with no "
                 "password. The code works once and changes every 2 minutes.", "note", 1);
        lx_qr_img = p_gtk_image_new();
        p_gtk_box_pack_start(box, lx_qr_img, 0, 0, 4);
        lx_qr_addr = lx_label(box, "", "addr", 0);
        p_gtk_label_set_xalign(lx_qr_addr, 0.5f);
        lx_qr_last = lx_label(box, "", "ok", 0);
        p_gtk_label_set_xalign(lx_qr_last, 0.5f);
        lx_qr_warn = lx_label(box, "", "warn", 1);
        p_gtk_label_set_xalign(lx_qr_warn, 0.5f);
        p_gtk_label_set_justify(lx_qr_warn, 2 /* CENTER */);
        row = p_gtk_box_new(0, 0);
        p_gtk_widget_set_halign(row, 3 /* CENTER */);
        lx_qr_lan = lx_button(row, "LET THE LOCAL NETWORK IN", 1, lx_qr_lan_click);
        p_gtk_widget_set_can_focus(lx_qr_lan, 0);       /* a click only: an Enter left over from the password must not press it */
        p_gtk_box_pack_start(box, row, 0, 0, 0);
        p_g_signal_connect_data(lx_qr_win, "destroy", (void (*)(void))lx_qr_destroyed, NULL, NULL, 0);
        p_gtk_widget_show_all(lx_qr_win);
        lx_qr_new();
        lx_qr_tick(NULL);
        p_g_timeout_add(1000, lx_qr_tick, NULL);
    }
    p_gtk_window_present(lx_qr_win);
}

static void lx_on_web(void *item, void *data)
{
    (void)item; (void)data;
    if (!g_web_has_pw) lx_pw_show(1); else lx_web_open();
}

static void lx_on_qr(void *item, void *data)
{
    (void)item; (void)data;
    if (!g_web_has_pw) lx_pw_show(2); else lx_qr_show();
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
    if (lx_pw_win || lx_qr_win) lx_css_apply();         /* the desktop went light or dark: the open windows follow */
    p_gtk_menu_item_set_label(lx_web_item, g_web_has_pw ? "Open the web page" : "Open the web page (create a password to enable)");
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
    lx_web_item = lx_add(menu, p_gtk_menu_item_new_with_label("Open the web page"), lx_on_web, "activate");
    lx_add(menu, p_gtk_menu_item_new_with_label("QR code: sign in on your phone"), lx_on_qr, "activate");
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
    {   /* the windows' functions */
        static const struct { void **p; const char *n; } w[] = {
#define W_(f) { (void **)&p_##f, #f }
            W_(gtk_window_new), W_(gtk_window_set_position), W_(gtk_window_set_resizable), W_(gtk_window_present),
            W_(gtk_box_new), W_(gtk_box_pack_start), W_(gtk_container_add), W_(gtk_container_set_border_width),
            W_(gtk_label_new), W_(gtk_label_set_text), W_(gtk_label_set_line_wrap), W_(gtk_label_set_max_width_chars),
            W_(gtk_label_set_xalign), W_(gtk_label_set_justify), W_(gtk_entry_new), W_(gtk_entry_set_visibility),
            W_(gtk_entry_get_text), W_(gtk_entry_set_text), W_(gtk_button_new_with_label), W_(gtk_widget_set_halign),
            W_(gtk_widget_set_visible), W_(gtk_widget_grab_focus), W_(gtk_widget_set_can_focus), W_(gtk_image_new), W_(gtk_image_set_from_pixbuf),
            W_(gtk_widget_get_style_context), W_(gtk_style_context_add_class), W_(gtk_css_provider_new),
            W_(gtk_css_provider_load_from_data), W_(gtk_style_context_add_provider_for_screen), W_(gdk_screen_get_default),
            W_(gdk_pixbuf_new_from_data), W_(g_object_unref),
#undef W_
        };
        size_t k;
        for (k = 0; k < sizeof w / sizeof w[0]; k++)
            if (!(*w[k].p = dlsym(RTLD_DEFAULT, w[k].n))) { snprintf(why, whyn, "GTK lacks %s", w[k].n); return 0; }
    }
    {   /* the desktop's light or dark: without these, light */
        static const struct { void **p; const char *n; } o[] = {
#define O_(f) { (void **)&p_##f, #f }
            O_(g_settings_schema_source_get_default), O_(g_settings_schema_source_lookup), O_(g_settings_schema_has_key),
            O_(g_settings_schema_unref), O_(g_settings_new), O_(g_settings_get_string), O_(g_free),
            O_(gtk_settings_get_default), O_(g_object_get),
#undef O_
        };
        size_t k;
        for (k = 0; k < sizeof o / sizeof o[0]; k++) *o[k].p = dlsym(RTLD_DEFAULT, o[k].n);
        if (!p_g_settings_schema_source_get_default || !p_g_settings_schema_source_lookup || !p_g_settings_schema_has_key ||
            !p_g_settings_schema_unref || !p_g_settings_new || !p_g_settings_get_string || !p_g_free)
            p_g_settings_schema_source_get_default = NULL;
        if (!p_g_free) p_gtk_settings_get_default = NULL;
    }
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
    int cli = lx_has_arg(argc, argv, "-cli") || lx_has_arg(argc, argv, "--cli") || lx_has_arg(argc, argv, "--headless");
    char why[160];
    if (!cli && ((x && *x) || (w && *w))) {
        if (lx_tray_load(why, sizeof why)) lx_tray_mode = g_web_tray = 1;   /* the first password: the tray's */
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
    lx_lcd_tick();                                  /* the Pi's LCD HAT, when it is on (lcd_mvc2.c) */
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

/* ---- headless: the server as a system service (systemd or SysVinit) ------------------------------------------------
 *
 *   sudo mvc2_lobby --install-service [--data <folder>] [--port <n>] [--web-access <who>] [--init systemd|sysv]
 *                                     [--lcd | --no-lcd]
 *   sudo mvc2_lobby --uninstall-service
 *
 * The program goes to /usr/local/bin/mvc2_lobby (from the AppImage too: the program inside it, which needs no desktop
 * libraries), runs as the system user mvc2-lobby with its data in /var/lib/mvc2-lobby, and starts now and at boot.
 * systemd when it is the running init (/run/systemd/system), otherwise SysVinit (/etc/init.d); --init picks one.
 * With no desktop on the server, its web page is opened from another computer: on a first run it answers the local
 * network and VPNs (lan+vpn, as the Docker image), unless --web-access says local, lan, vpn or lan+vpn.
 * --lcd: a Raspberry Pi's Waveshare 1.3inch LCD HAT shows the room and its menus (lcd_mvc2.c), shared through the hub
 * with the other servers there (lcd_hub.c): SPI on, the user in the spi and gpio groups, MVC2_LCD=1, and a polkit rule
 * that lets its menu reboot and power off the Pi. Installing again keeps it; --no-lcd turns it off. */

#define LX_SVC_BIN   "/usr/local/bin/mvc2_lobby"
#define LX_SVC_USER  "mvc2-lobby"
#define LX_SVC_UNIT  "/etc/systemd/system/mvc2-lobby.service"
#define LX_SVC_LOG   "/var/log/mvc2-lobby.log"

static int lx_svc_run(const char *cmd)     /* a shell command; its exit code */
{
    int rc = system(cmd);
    return rc == -1 ? -1 : (WIFEXITED(rc) ? WEXITSTATUS(rc) : -1);
}

static int lx_svc_have(const char *prog)
{
    char c[160];
    snprintf(c, sizeof c, "command -v %s >/dev/null 2>&1", prog);
    return lx_svc_run(c) == 0;
}

static const char *lx_svc_initd(void)      /* where the init scripts go, or NULL */
{
    struct stat st;
    if (stat("/etc/init.d", &st) == 0 && S_ISDIR(st.st_mode)) return "/etc/init.d";
    if (stat("/etc/rc.d/init.d", &st) == 0 && S_ISDIR(st.st_mode)) return "/etc/rc.d/init.d";
    return NULL;
}

static int lx_svc_copy(const char *from, const char *to, mode_t mode)
{
    char tmp[300], buf[65536];
    int in, out, ok = 1;
    ssize_t n;
    if ((in = open(from, O_RDONLY | O_CLOEXEC)) < 0) return 0;
    snprintf(tmp, sizeof tmp, "%s.new", to);
    if ((out = open(tmp, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, mode)) < 0) { close(in); return 0; }
    while ((n = read(in, buf, sizeof buf)) > 0) if (write(out, buf, (size_t)n) != n) { ok = 0; break; }
    if (n < 0) ok = 0;
    close(in);
    if (close(out) != 0) ok = 0;
    if (ok && (chmod(tmp, mode) != 0 || rename(tmp, to) != 0)) ok = 0;   /* rename: a running copy keeps its file */
    if (!ok) unlink(tmp);
    return ok;
}

static int lx_svc_write(const char *path, const char *text, mode_t mode)
{
    FILE *f = fopen(path, "w");
    if (!f) return 0;
    fputs(text, f);
    if (fclose(f) != 0) return 0;
    return chmod(path, mode) == 0;
}

/* 'quoted' for sh: the data folder may hold spaces */
static void lx_svc_quote(char *out, size_t cap, const char *s)
{
    size_t o = 0;
    if (cap < 3) { if (cap) *out = 0; return; }
    out[o++] = '\'';
    for (; *s && o + 5 < cap; s++) {
        if (*s == '\'') { memcpy(out + o, "'\\''", 4); o += 4; }
        else out[o++] = *s;
    }
    out[o++] = '\''; out[o] = 0;
}

static int lx_svc_init_kind(int argc, char **argv, const char **why)   /* 1 systemd, 2 SysVinit, 0 neither */
{
    struct stat st;
    int i;
    for (i = 1; i + 1 < argc; i++)
        if (!strcmp(argv[i], "--init")) {
            if (!strcmp(argv[i + 1], "systemd")) return 1;
            if (!strcmp(argv[i + 1], "sysv") || !strcmp(argv[i + 1], "sysvinit")) return 2;
            *why = "--init takes systemd or sysv";
            return 0;
        }
    if (stat("/run/systemd/system", &st) == 0 && S_ISDIR(st.st_mode)) return 1;
    if (lx_svc_initd()) return 2;
    *why = "neither systemd nor SysVinit was found (--init systemd|sysv picks one)";
    return 0;
}

static int lx_service_install(int argc, char **argv)
{
    const char *why = NULL, *initd;
    const char *web = "lan+vpn";
    char data[512] = "/var/lib/mvc2-lobby", qd[1100], args[1200], self[512], cmd[1600], path[300];
    char *text;
    int i, port = 0, kind, lcd = 0;
    char lcd_unit[160] = "", lcd_init[40] = "";
    ssize_t n;
    struct passwd *pw;
    {   /* the screen stays as it was on an install again */
        char l[200];
        FILE *f = fopen(LX_SVC_UNIT, "r");
        if (!f) { const char *d = lx_svc_initd(); snprintf(l, sizeof l, "%s/mvc2-lobby", d ? d : "/etc/init.d"); f = fopen(l, "r"); }
        if (f) { while (fgets(l, sizeof l, f)) if (strstr(l, "MVC2_LCD=1")) lcd = 1; fclose(f); }
    }
    for (i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--lcd")) lcd = 1;
        if (!strcmp(argv[i], "--no-lcd")) lcd = 0;
    }
    for (i = 1; i + 1 < argc; i++) {
        if (!strcmp(argv[i], "--data")) {
            if (argv[i + 1][0] != '/') { fprintf(stderr, "--data: give the whole path, from /\n"); return 2; }
            snprintf(data, sizeof data, "%s", argv[i + 1]);
        }
        if (!strcmp(argv[i], "--port")) port = atoi(argv[i + 1]);
        if (!strcmp(argv[i], "--web-access")) web = argv[i + 1];
    }
    if (strcmp(web, "local") && strcmp(web, "lan") && strcmp(web, "vpn") && strcmp(web, "lan+vpn")) {
        fprintf(stderr, "--web-access: local, lan, vpn or lan+vpn\n");
        return 2;
    }
    if (geteuid() != 0) { fprintf(stderr, "installing the service needs root: sudo %s --install-service\n", argv[0]); return 1; }
    if (!(kind = lx_svc_init_kind(argc, argv, &why))) { fprintf(stderr, "%s\n", why); return 1; }

    /* the program */
    n = readlink("/proc/self/exe", self, sizeof self - 1);
    if (n <= 0) { fprintf(stderr, "this program's own path could not be read\n"); return 1; }
    self[n] = 0;
    if (strcmp(self, LX_SVC_BIN)) {
        if (!lx_svc_copy(self, LX_SVC_BIN, 0755)) { fprintf(stderr, "could not copy the program to %s: %s\n", LX_SVC_BIN, strerror(errno)); return 1; }
        printf("program: %s\n", LX_SVC_BIN);
    }

    /* its user and data folder */
    if (!getpwnam(LX_SVC_USER)) {
        const char *nologin = access("/usr/sbin/nologin", X_OK) == 0 ? "/usr/sbin/nologin" : "/sbin/nologin";
        if (lx_svc_have("useradd"))
            snprintf(cmd, sizeof cmd, "useradd --system --no-create-home --home-dir / --shell %s " LX_SVC_USER, nologin);
        else snprintf(cmd, sizeof cmd, "adduser -S -D -H -h / -s %s " LX_SVC_USER, nologin);   /* BusyBox */
        if (lx_svc_run(cmd) != 0 || !getpwnam(LX_SVC_USER)) { fprintf(stderr, "could not make the user " LX_SVC_USER "\n"); return 1; }
        printf("user: " LX_SVC_USER "\n");
    }
    pw = getpwnam(LX_SVC_USER);
    lx_svc_quote(qd, sizeof qd, data);
    snprintf(cmd, sizeof cmd, "mkdir -p %s && chown -R %u:%u %s && chmod 750 %s", qd, (unsigned)pw->pw_uid, (unsigned)pw->pw_gid, qd, qd);
    if (lx_svc_run(cmd) != 0) { fprintf(stderr, "could not make the data folder %s\n", data); return 1; }
    printf("data: %s\n", data);

    if (lcd) {
        const char *cfg = access("/boot/firmware/config.txt", F_OK) == 0 ? "/boot/firmware/config.txt" : "/boot/config.txt";
        char *groups = lx_hub_groups;
        if (access(cfg, F_OK) == 0) {
            snprintf(cmd, sizeof cmd, "grep -q '^dtparam=spi=on' %s || printf '\n[all]\ndtparam=spi=on\n' >> %s", cfg, cfg);
            if (lx_svc_run("test -e /dev/spidev0.0") != 0) { lx_svc_run(cmd); printf("screen: SPI turned on in %s: reboot once for the screen\n", cfg); }
        }
        if (getgrnam("spi")) { snprintf(cmd, sizeof cmd, "usermod -aG spi " LX_SVC_USER " 2>/dev/null"); lx_svc_run(cmd); strcat(groups, "spi"); }
        if (getgrnam("gpio")) { snprintf(cmd, sizeof cmd, "usermod -aG gpio " LX_SVC_USER " 2>/dev/null"); lx_svc_run(cmd); strcat(groups, groups[0] ? " gpio" : "gpio"); }
        snprintf(lcd_unit, sizeof lcd_unit, "# the Pi's LCD HAT, shared with the other servers here (--lcd)\nEnvironment=MVC2_LCD=1\n%s%s%s",
                 groups[0] ? "SupplementaryGroups=" : "", groups, groups[0] ? "\n" : "");
        snprintf(lcd_init, sizeof lcd_init, "export MVC2_LCD=1\n");
        if (access("/etc/polkit-1", F_OK) == 0) {   /* the screen's menu may reboot and power off the Pi, nothing else */
            lx_svc_run("mkdir -p /etc/polkit-1/rules.d");
            if (lx_svc_write("/etc/polkit-1/rules.d/50-mvc2-lobby-power.rules",
                "// MvC2 room server (mvc2_lobby --install-service --lcd): its LCD HAT menu may reboot and power off this machine.\n"
                "polkit.addRule(function(action, subject) {\n"
                "    if (subject.user == \"" LX_SVC_USER "\" &&\n"
                "        (action.id == \"org.freedesktop.login1.reboot\" || action.id == \"org.freedesktop.login1.reboot-multiple-sessions\" ||\n"
                "         action.id == \"org.freedesktop.login1.power-off\" || action.id == \"org.freedesktop.login1.power-off-multiple-sessions\"))\n"
                "        return polkit.Result.YES;\n"
                "});\n", 0644))
                printf("screen: its menu may reboot and shut down the Pi (/etc/polkit-1/rules.d/50-mvc2-lobby-power.rules)\n");
        }
    } else unlink("/etc/polkit-1/rules.d/50-mvc2-lobby-power.rules");
    snprintf(args, sizeof args, "--data %s", qd);
    if (port > 0) snprintf(args + strlen(args), sizeof args - strlen(args), " --port %d", port);
    text = malloc(8192);
    if (!text) return 1;

    if (kind == 1) {
        snprintf(text, 8192,
            "# The MvC2 room server, headless (mvc2_lobby --install-service; --uninstall-service removes it).\n"
            "#   journalctl -u mvc2-lobby            its log (the web page's first password is in it)\n"
            "#   sudo mvc2_lobby console --data %s   its console\n"
            "[Unit]\n"
            "Description=MvC2 room server\n"
            "After=network-online.target\n"
            "Wants=network-online.target\n\n"
            "[Service]\n"
            "User=" LX_SVC_USER "\n"
            "# who may open the web page, on the first run only (then in its settings)\n"
            "Environment=MVC2_LOBBY_WEB_ACCESS=%s\n"
            "%s"
            "ExecStart=" LX_SVC_BIN " -cli %s\n"
            "Restart=on-failure\n"
            "RestartSec=5\n"
            "StandardInput=null\n"
            "NoNewPrivileges=yes\n"
            "ProtectSystem=strict\n"
            "ProtectHome=yes\n"
            "PrivateTmp=yes\n"
            "ReadWritePaths=%s\n\n"
            "[Install]\n"
            "WantedBy=multi-user.target\n",
            qd, web, lcd_unit, args, qd);
        if (!lx_svc_write(LX_SVC_UNIT, text, 0644)) { fprintf(stderr, "could not write %s\n", LX_SVC_UNIT); free(text); return 1; }
        free(text);
        if (lx_svc_run("systemctl daemon-reload && systemctl enable mvc2-lobby >/dev/null 2>&1 && systemctl restart mvc2-lobby") != 0) {
            fprintf(stderr, "systemd could not start mvc2-lobby: systemctl status mvc2-lobby says why\n");
            return 1;
        }
        printf("service: %s, started and enabled at boot\n"
               "log: journalctl -u mvc2-lobby (the web page's first password is in it)\n", LX_SVC_UNIT);
    } else {
        initd = lx_svc_initd();
        if (!initd) { fprintf(stderr, "there is no /etc/init.d\n"); free(text); return 1; }
        snprintf(text, 8192,
            "#!/bin/sh\n"
            "# The MvC2 room server, headless (mvc2_lobby --install-service; --uninstall-service removes it).\n"
            "### BEGIN INIT INFO\n"
            "# Provides:          mvc2-lobby\n"
            "# Required-Start:    $network $remote_fs $syslog\n"
            "# Required-Stop:     $network $remote_fs $syslog\n"
            "# Default-Start:     2 3 4 5\n"
            "# Default-Stop:      0 1 6\n"
            "# Short-Description: MvC2 room server\n"
            "### END INIT INFO\n"
            "# chkconfig: 2345 90 10\n"
            "# description: MvC2 room server\n\n"
            "BIN=" LX_SVC_BIN "\n"
            "USER=" LX_SVC_USER "\n"
            "DATA=%s\n"
            "ARGS=\"-cli %s\"\n"
            "LOG=" LX_SVC_LOG "\n"
            "PIDFILE=\"$DATA/server.pid\"\n"
            "# who may open the web page, on the first run only (then in its settings)\n"
            "export MVC2_LOBBY_WEB_ACCESS=%s\n%s\n"
            "running() { [ -s \"$PIDFILE\" ] && kill -0 \"$(cat \"$PIDFILE\")\" 2>/dev/null; }\n\n"
            "start() {\n"
            "    if running; then echo \"mvc2-lobby is already running\"; return 0; fi\n"
            "    touch \"$LOG\" && chown \"$USER\" \"$LOG\"\n"
            "    printf 'Starting mvc2-lobby: '\n"
            "    # the server writes its own pid file, so either way of starting it stops the same way\n"
            "    # in its own session, nothing of this terminal kept open: it outlives the shell that started it\n"
            "    SETSID=; command -v setsid >/dev/null 2>&1 && SETSID=setsid\n"
            "    $SETSID su -s /bin/sh \"$USER\" -c \"echo \\$\\$ > '$PIDFILE'; exec $BIN $ARGS >> '$LOG' 2>&1\" < /dev/null > /dev/null 2>&1 &\n"
            "    i=0; while [ $i -lt 20 ] && ! running; do sleep 0.2 2>/dev/null || sleep 1; i=$((i + 1)); done\n"
            "    if running; then echo ok; else echo \"failed (see $LOG)\"; return 1; fi\n"
            "}\n\n"
            "stop() {\n"
            "    printf 'Stopping mvc2-lobby: '\n"
            "    if ! running; then echo \"not running\"; rm -f \"$PIDFILE\"; return 0; fi\n"
            "    pid=$(cat \"$PIDFILE\"); kill -TERM \"$pid\"\n"
            "    i=0; while [ $i -lt 50 ] && kill -0 \"$pid\" 2>/dev/null; do sleep 0.2 2>/dev/null || sleep 1; i=$((i + 1)); done\n"
            "    kill -0 \"$pid\" 2>/dev/null && kill -KILL \"$pid\"\n"
            "    rm -f \"$PIDFILE\"; echo ok\n"
            "}\n\n"
            "case \"$1\" in\n"
            "    start) start ;;\n"
            "    stop) stop ;;\n"
            "    restart|force-reload) stop; start ;;\n"
            "    status) if running; then echo \"mvc2-lobby is running (pid $(cat \"$PIDFILE\"))\"; else echo \"mvc2-lobby is not running\"; exit 3; fi ;;\n"
            "    *) echo \"usage: $0 start|stop|restart|status\"; exit 2 ;;\n"
            "esac\n",
            qd, args, web, lcd_init);
        snprintf(path, sizeof path, "%s/mvc2-lobby", initd);
        if (!lx_svc_write(path, text, 0755)) { fprintf(stderr, "could not write %s\n", path); free(text); return 1; }
        free(text);
        /* at boot: the distribution's own tool, otherwise the rc?.d links by hand */
        if (lx_svc_have("update-rc.d")) lx_svc_run("update-rc.d mvc2-lobby defaults >/dev/null 2>&1");
        else if (lx_svc_have("chkconfig")) lx_svc_run("chkconfig --add mvc2-lobby >/dev/null 2>&1");
        else if (lx_svc_have("insserv")) lx_svc_run("insserv mvc2-lobby >/dev/null 2>&1");
        else {
            const char *rc = !strcmp(initd, "/etc/init.d") ? "/etc" : "/etc/rc.d";
            snprintf(cmd, sizeof cmd,
                     "for r in 2 3 4 5; do [ -d %s/rc$r.d ] && ln -sf %s %s/rc$r.d/S90mvc2-lobby; done; "
                     "for r in 0 1 6; do [ -d %s/rc$r.d ] && ln -sf %s %s/rc$r.d/K10mvc2-lobby; done; true",
                     rc, path, rc, rc, path, rc);
            lx_svc_run(cmd);
        }
        snprintf(cmd, sizeof cmd, "%s restart", path);
        if (lx_svc_run(cmd) != 0) { fprintf(stderr, "the service did not start: see %s\n", LX_SVC_LOG); return 1; }
        printf("service: %s, started and run at boot\n"
               "log: %s (the web page's first password is in it)\n", path, LX_SVC_LOG);
    }
    if (lcd) {
        if (lx_hub_install(kind, LX_SVC_BIN, lx_hub_groups))
            printf("screen: the Pi boots into the hub; pick \"MvC2 room\" there (KEY1), \"Back to the hub\" in its menu\n");
    } else lx_hub_unregister();
    printf("web page: http://<this server's address>:7401/ from the %s (the first password is in the log)\n"
           "console: sudo mvc2_lobby console --data %s\n",
           !strcmp(web, "local") ? "server itself" : !strcmp(web, "lan") ? "local network" : !strcmp(web, "vpn") ? "VPN" : "local network or a VPN", qd);
    return 0;
}

/* ---- the LCD HAT's hub (lcd_hub_main.c): its own service, on the screen from boot, listing the game servers here;
 * each server registers in /etc/lcd-hub.d. The same program, installed as /usr/local/bin/lcd-hub. ---- */
#define LX_HUB_BIN  "/usr/local/bin/lcd-hub"
#define LX_HUB_UNIT "/etc/systemd/system/lcd-hub.service"
#define LX_HUB_REG  "/etc/lcd-hub.d/mvc2.conf"
static int lx_hub_install(int kind, const char *self, const char *groups)
{
    char text[4096], path[300], cmd[400];
    if (!lx_svc_copy(self, LX_HUB_BIN, 0755)) { fprintf(stderr, "could not copy the hub to " LX_HUB_BIN ": %s\n", strerror(errno)); return 0; }
    lx_svc_run("mkdir -p /etc/lcd-hub.d");
    if (!lx_svc_write(LX_HUB_REG,
            "# The MvC2 room server on the LCD HAT's hub (mvc2_lobby --install-service --lcd); see lcd_hub.h\n"
            "id=mvc2\nname=MvC2 room\nservice=mvc2-lobby\naccent=FCE420\n", 0644)) return 0;
    if (kind == 1) {
        snprintf(text, sizeof text,
            "# The LCD HAT's hub: the game servers on this Pi's screen, from boot (installed by a game server with --lcd;\n"
            "# the servers register in /etc/lcd-hub.d). /etc/lcd-hub.conf: rotate=180, timeout=<seconds>.\n"
            "[Unit]\n"
            "Description=LCD HAT hub (the game servers on this Pi's screen)\n"
            "Before=mvc2-lobby.service h2server.service\n\n"
            "[Service]\n"
            "ExecStart=" LX_HUB_BIN "\n"
            "DynamicUser=yes\n"
            "%s%s%s"
            "RuntimeDirectory=lcd-hub\n"
            "Restart=always\n"
            "RestartSec=2\n"
            "StandardInput=null\n"
            "NoNewPrivileges=yes\n"
            "ProtectSystem=strict\n"
            "ProtectHome=yes\n"
            "PrivateTmp=yes\n\n"
            "[Install]\n"
            "WantedBy=multi-user.target\n",
            groups[0] ? "SupplementaryGroups=" : "", groups, groups[0] ? "\n" : "");
        if (!lx_svc_write(LX_HUB_UNIT, text, 0644)) return 0;
        if (lx_svc_run("systemctl daemon-reload && systemctl enable lcd-hub >/dev/null 2>&1 && systemctl restart lcd-hub") != 0) {
            fprintf(stderr, "systemd could not start lcd-hub: systemctl status lcd-hub says why\n");
            return 0;
        }
        printf("hub: " LX_HUB_UNIT ", on the screen from boot\n");
    } else {
        const char *initd = lx_svc_initd();
        if (!initd) return 0;
        snprintf(text, sizeof text,
            "#!/bin/sh\n"
            "# The LCD HAT's hub: the game servers on this Pi's screen, from boot (installed by a game server with --lcd).\n"
            "### BEGIN INIT INFO\n"
            "# Provides:          lcd-hub\n"
            "# Required-Start:    $remote_fs $syslog\n"
            "# Required-Stop:     $remote_fs $syslog\n"
            "# X-Start-Before:    mvc2-lobby h2server\n"
            "# Default-Start:     2 3 4 5\n"
            "# Default-Stop:      0 1 6\n"
            "# Short-Description: LCD HAT hub\n"
            "### END INIT INFO\n"
            "# chkconfig: 2345 85 15\n\n"
            "BIN=" LX_HUB_BIN "\nUSER=" LX_SVC_USER "\nRUN=/run/lcd-hub\nPIDFILE=$RUN/hub.pid\nLOG=/var/log/lcd-hub.log\n"
            "running() { [ -s \"$PIDFILE\" ] && kill -0 \"$(cat \"$PIDFILE\")\" 2>/dev/null; }\n"
            "start() {\n"
            "    if running; then echo \"lcd-hub is already running\"; return 0; fi\n"
            "    mkdir -p \"$RUN\" && chown \"$USER\" \"$RUN\"; touch \"$LOG\" && chown \"$USER\" \"$LOG\"\n"
            "    SETSID=; command -v setsid >/dev/null 2>&1 && SETSID=setsid\n"
            "    $SETSID su -s /bin/sh \"$USER\" -c \"echo \\$\\$ > '$PIDFILE'; exec $BIN >> '$LOG' 2>&1\" < /dev/null > /dev/null 2>&1 &\n"
            "    i=0; while [ $i -lt 20 ] && ! running; do sleep 0.2 2>/dev/null || sleep 1; i=$((i + 1)); done\n"
            "    running && echo \"lcd-hub started\"\n"
            "}\n"
            "stop() { if running; then kill -TERM \"$(cat \"$PIDFILE\")\"; sleep 1; fi; rm -f \"$PIDFILE\"; }\n"
            "case \"$1\" in\n"
            "    start) start ;; stop) stop ;; restart|force-reload) stop; start ;;\n"
            "    status) if running; then echo \"lcd-hub is running\"; else echo \"lcd-hub is not running\"; exit 3; fi ;;\n"
            "    *) echo \"usage: $0 start|stop|restart|status\"; exit 2 ;;\n"
            "esac\n");
        snprintf(path, sizeof path, "%s/lcd-hub", initd);
        if (!lx_svc_write(path, text, 0755)) return 0;
        if (lx_svc_have("update-rc.d")) lx_svc_run("update-rc.d lcd-hub defaults >/dev/null 2>&1");
        else if (lx_svc_have("chkconfig")) lx_svc_run("chkconfig --add lcd-hub >/dev/null 2>&1");
        else if (lx_svc_have("insserv")) lx_svc_run("insserv lcd-hub >/dev/null 2>&1");
        else {
            const char *rc = !strcmp(initd, "/etc/init.d") ? "/etc" : "/etc/rc.d";
            snprintf(cmd, sizeof cmd,
                     "for r in 2 3 4 5; do [ -d %s/rc$r.d ] && ln -sf %s %s/rc$r.d/S85lcd-hub; done; "
                     "for r in 0 1 6; do [ -d %s/rc$r.d ] && ln -sf %s %s/rc$r.d/K15lcd-hub; done; true",
                     rc, path, rc, rc, path, rc);
            lx_svc_run(cmd);
        }
        snprintf(cmd, sizeof cmd, "%s restart >/dev/null", path);
        lx_svc_run(cmd);
        printf("hub: %s, on the screen from boot\n", path);
    }
    return 1;
}
/* MvC2 leaves the hub; the hub goes too when no other server is registered or installed here */
static void lx_hub_unregister(void)
{
    struct stat st;
    DIR *d;
    struct dirent *e;
    int others = stat("/etc/systemd/system/h2server.service", &st) == 0 || stat("/etc/init.d/h2server", &st) == 0;
    const char *initd = lx_svc_initd();
    char path[300], cmd[400];
    if (unlink(LX_HUB_REG) == 0) printf("removed: " LX_HUB_REG "\n");
    if ((d = opendir("/etc/lcd-hub.d")) != NULL) {
        while ((e = readdir(d)) != NULL) if (strstr(e->d_name, ".conf")) others = 1;
        closedir(d);
    }
    if (others) return;
    if (stat(LX_HUB_UNIT, &st) == 0) {
        lx_svc_run("systemctl disable --now lcd-hub >/dev/null 2>&1");
        unlink(LX_HUB_UNIT);
        lx_svc_run("systemctl daemon-reload");
        printf("removed: " LX_HUB_UNIT "\n");
    }
    snprintf(path, sizeof path, "%s/lcd-hub", initd ? initd : "/etc/init.d");
    if (stat(path, &st) == 0) {
        snprintf(cmd, sizeof cmd, "%s stop >/dev/null 2>&1", path);
        lx_svc_run(cmd);
        if (lx_svc_have("update-rc.d")) lx_svc_run("update-rc.d -f lcd-hub remove >/dev/null 2>&1");
        else if (lx_svc_have("chkconfig")) lx_svc_run("chkconfig --del lcd-hub >/dev/null 2>&1");
        else if (lx_svc_have("insserv")) lx_svc_run("insserv -r lcd-hub >/dev/null 2>&1");
        lx_svc_run("rm -f /etc/rc[0-6].d/[SK][0-9][0-9]lcd-hub /etc/rc.d/rc[0-6].d/[SK][0-9][0-9]lcd-hub");
        unlink(path);
        printf("removed: %s\n", path);
    }
    if (unlink(LX_HUB_BIN) == 0) printf("removed: " LX_HUB_BIN "\n");
    rmdir("/etc/lcd-hub.d");
}

static int lx_service_uninstall(void)
{
    struct stat st;
    const char *initd = lx_svc_initd();
    char path[300], cmd[400];
    int found = 0;
    if (geteuid() != 0) { fprintf(stderr, "removing the service needs root: sudo mvc2_lobby --uninstall-service\n"); return 1; }
    if (stat(LX_SVC_UNIT, &st) == 0) {
        lx_svc_run("systemctl disable --now mvc2-lobby >/dev/null 2>&1");
        unlink(LX_SVC_UNIT);
        lx_svc_run("systemctl daemon-reload");
        printf("removed: %s\n", LX_SVC_UNIT);
        found = 1;
    }
    if (initd) {
        snprintf(path, sizeof path, "%s/mvc2-lobby", initd);
        if (stat(path, &st) == 0) {
            snprintf(cmd, sizeof cmd, "%s stop", path);
            lx_svc_run(cmd);
            if (lx_svc_have("update-rc.d")) lx_svc_run("update-rc.d -f mvc2-lobby remove >/dev/null 2>&1");
            else if (lx_svc_have("chkconfig")) lx_svc_run("chkconfig --del mvc2-lobby >/dev/null 2>&1");
            else if (lx_svc_have("insserv")) lx_svc_run("insserv -r mvc2-lobby >/dev/null 2>&1");
            lx_svc_run("rm -f /etc/rc[0-6].d/[SK][0-9][0-9]mvc2-lobby /etc/rc.d/rc[0-6].d/[SK][0-9][0-9]mvc2-lobby");
            unlink(path);
            printf("removed: %s\n", path);
            found = 1;
        }
    }
    if (!found) { printf("no mvc2-lobby service is installed\n"); return 0; }
    if (unlink("/etc/polkit-1/rules.d/50-mvc2-lobby-power.rules") == 0) printf("removed: the LCD menu's reboot rule\n");
    lx_hub_unregister();
    printf("kept: the data folder, the user " LX_SVC_USER ", " LX_SVC_BIN "%s\n", stat(LX_SVC_LOG, &st) == 0 ? " and " LX_SVC_LOG : "");
    return 0;
}

/* ---- the Raspberry Pi's LCD HAT, shared with the other servers there through the hub (lcd_hub.c) ---- */
#include "lcd_mvc2.c"
