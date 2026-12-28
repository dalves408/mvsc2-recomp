/* touch.h - the controls on a touch screen (touch.c); window.c gives it the fingers and draws its pictures. */
#ifndef MVC2_TOUCH_H
#define MVC2_TOUCH_H
#include <stdint.h>
#define TOUCH_PICS 40
typedef struct { int id, x, y, w, h, dw, dh; float a; uint32_t version; const uint32_t *px; } TouchPic;
int port_touch_finger(uint64_t id, int x, int y, int what);     /* what: 1 down, 0 moved, -1 up. 0: not on a control, 2: MENU, 3: ROOM */
int port_menu_open(void);                                       /* the F1 menu: here or in the room's game */
int port_touch_tick(void);                                      /* 1: draw again */
int port_touch_pics(TouchPic *o, int x, int y, int w, int h, int strip, int W, int H);     /* dw, dh: drawn as large as that, if not 0; for the game's place in the window; strip: that is port_touch_strip's */
int port_touch_shown(void);                                     /* the player uses the touch screen */
int port_touch_controls(void);                                  /* and has all the controls on it */
int port_touch_setting(void);                                   /* the menu's: on or off */
void port_touch_set(int on);
void port_touch_edit(void);              /* the player arranges the controls; the menu hides meanwhile */
void port_touch_edit_done(void);
int port_touch_editing(void);
int port_touch_strip(int W, int H);     /* a window taller than wide: how much of its foot the controls take */
#endif
