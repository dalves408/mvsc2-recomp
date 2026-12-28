/* share.h - a room's game is a process of its own, and on Linux and Android one program cannot put its window inside
 * another's: the game has none. Its finished frames and the pictures of its own menus go through shared memory to the
 * room's window, which draws them where the game's window would be; keys, the mouse and the size come back the same way. */
#ifndef MVC2_SHARE_H
#define MVC2_SHARE_H
#include <stdint.h>
#include <stdatomic.h>
#include <sys/types.h>
#include "input/sdl3_pad.h"
#define SH_FW 2560                                              /* the largest frame, and the largest menu picture */
#define SH_FH 1920
#define SH_LW 3840
#define SH_LH 2160
#define SH_LAYERS 8
enum { SE_KEY = 1, SE_MOUSE, SE_CLOSE, SE_CLEAR, SE_FULL };
typedef struct { uint32_t type, a, b, c; char text[8]; } ShEvent;
typedef struct { _Atomic uint32_t rd, wr; ShEvent e[256]; } ShRing;
typedef struct { int32_t x, y, w, h, opaque; uint32_t id, version, buf; } ShLayer;
typedef struct {
    _Atomic uint32_t hello, wake;                               /* the game is up; counts what it changed (a futex) */
    _Atomic uint32_t w, h, full, visible;                       /* the game's place in the room's window */
    _Atomic uint32_t stretch, upscale, border;                  /* its picture settings; the border's id in the layers, or 0 */
    _Atomic uint32_t menu;                                      /* its F1 menu is open */
    _Atomic uint32_t controls;                                  /* its menu's on-screen controls: 1 off, 2 on; 0 not told yet */
    _Atomic uint32_t edit, turn;                                /* the player arranges them (the room ends it); the screen's rotation: 1 sideways only, 2 any; 0 not told yet */
    _Atomic uint32_t latest, reading, frames;                   /* frame slots: the newest, the one being read */
    struct { uint32_t w, h; } f[3];
    _Atomic uint32_t lseq; uint32_t nl; ShLayer l[SH_LAYERS];   /* odd while written */
    ShRing to_game, to_room;
    /* Android: the game shows its pictures itself, on a layer under the room's window, and the room leaves a hole there. */
    _Atomic uint32_t surf, hold, busy, direct;                  /* the layer's surface now (0: none), do not touch it; the game is at it, the one it shows on */
    _Atomic int32_t x, y;                                       /* where on the layer */
    SdlPadShare pads;                                           /* Android: only the app with the window gets the pads */
    char title[200];                                            /* the game's window title */
} Share;
#define SH_HEAD  65536u
#define SH_FRAME(s, i) ((uint32_t *)((uint8_t *)(s) + SH_HEAD + (size_t)(i) * SH_FW * SH_FH * 4))
#define SH_LAYER(s, i, b) ((uint32_t *)((uint8_t *)(s) + SH_HEAD + (size_t)3 * SH_FW * SH_FH * 4 + (size_t)((i) * 2 + (b)) * SH_LW * SH_LH * 4))
#define SH_SIZE  (SH_HEAD + (size_t)3 * SH_FW * SH_FH * 4 + (size_t)SH_LAYERS * 2 * SH_LW * SH_LH * 4)

/* the room */
int    port_share_new(void);                                    /* a new game's: its file descriptor, or -1 */
void   port_share_pid(pid_t pid);
void   port_share_over(pid_t pid);                              /* that game has ended (0: it did not start) */
Share *port_share_room(void);                                   /* the running game's, or NULL */
/* the game */
Share *port_share_game(void);                                   /* NULL when this is not a game in a room */
void   port_share_wake(Share *s);
/* either: 0 when full or empty */
int    port_share_put(ShRing *r, const ShEvent *e);
int    port_share_get(ShRing *r, ShEvent *e);
#endif
