/* share.c - the memory a room's window and its game share (share.h). */
#include <windows.h>
#include <pthread.h>
#include <fcntl.h>
#include <sys/mman.h>
#include <sys/syscall.h>
#include <linux/futex.h>
#include <time.h>
#include "share.h"
extern void port_window_wake(void);

_Static_assert(sizeof(Share) < SH_HEAD, "share header");
static Share *_Atomic s_room;
static pid_t s_pid;
static int s_fd = -1;

static void *watcher(void *u)                                   /* wakes the room's window when the game has something new */
{
    Share *s = (Share *)u; uint32_t seen = 0;
    while (s_room == s) {
        struct timespec ts = { 0, 200000000 };
        uint32_t v = s->wake;
        if (v != seen) { seen = v; port_window_wake(); continue; }
        syscall(SYS_futex, &s->wake, FUTEX_WAIT, v, &ts, NULL, 0);
    }
    return NULL;
}
int port_share_new(void)
{
    Share *s; pthread_t t;
    if (s_fd >= 0) close(s_fd);
    s_fd = (int)syscall(SYS_memfd_create, "mvc2", 1u /* MFD_CLOEXEC */);
    if (s_fd < 0 || ftruncate(s_fd, (off_t)SH_SIZE)) { fprintf(stderr, "[SHARE] no shared memory: %s\n", strerror(errno)); return -1; }
    s = (Share *)mmap(NULL, SH_SIZE, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_NORESERVE, s_fd, 0);
    if (s == MAP_FAILED) { fprintf(stderr, "[SHARE] no shared memory: %s\n", strerror(errno)); return -1; }
    s->latest = s->reading = 3; s->w = 640; s->h = 480; s->visible = 1; s->upscale = 1;
    s_room = s;                                                 /* an earlier game's stays mapped: something may still be reading it */
    if (!pthread_create(&t, NULL, watcher, s)) pthread_detach(t);
    return s_fd;
}
void port_share_pid(pid_t pid) { s_pid = pid; }
void port_share_over(pid_t pid)
{
    Share *s = s_room;
    if (!s || (pid && pid != s_pid)) return;
    s_room = NULL;
    madvise((uint8_t *)s + SH_HEAD, SH_SIZE - SH_HEAD, MADV_REMOVE);   /* its pictures' memory goes back at once */
    port_window_wake();
}
Share *port_share_room(void) { return s_room; }

Share *port_share_game(void)
{
    static Share *s; static int tried;
    if (!tried) {
        const char *e = getenv("MVC2_SHARE");
        tried = 1;
        if (e && *e) {
            void *p = mmap(NULL, SH_SIZE, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_NORESERVE, atoi(e), 0);
            if (p == MAP_FAILED) fprintf(stderr, "[SHARE] the room's memory: %s\n", strerror(errno)); else s = (Share *)p;
            close(atoi(e));
        }
    }
    return s;
}
void port_share_wake(Share *s) { s->wake++; syscall(SYS_futex, &s->wake, FUTEX_WAKE, 16, NULL, NULL, 0); }
int port_share_put(ShRing *r, const ShEvent *e) { uint32_t w = r->wr; if (w - r->rd >= 256) return 0; r->e[w & 255] = *e; r->wr = w + 1; return 1; }
int port_share_get(ShRing *r, ShEvent *e) { uint32_t d = r->rd; if (d == r->wr) return 0; *e = r->e[d & 255]; r->rd = d + 1; return 1; }
