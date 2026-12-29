/* mvc2_netquality.h -- how an online fight went in the last 5 seconds (mvc2_netplay.c), for the room's server. */
#ifndef MVC2_NETQUALITY_H
#define MVC2_NETQUALITY_H
typedef struct {
    int n;                          /* counts them; 0: no fight yet */
    int ping, ping_top, loss;       /* ms: usual and most; packets lost on the way here, in 1000 */
    int delay10, is_auto;           /* this player's input delay, tenths of a frame */
    int late10, late_top;           /* how late the other's inputs came: tenths of a frame, frames */
    int rollbacks, redone;          /* and the frames run again for them */
    int held, frames, fps10;        /* frames spent waiting for the other game; frames run; their speed, tenths */
    int slow, slow_redo, can_redo;  /* % of frames this PC was late with: plain, after a rollback; what it asks for */
} MvC2NetQuality;
int mvc2_net_quality(MvC2NetQuality *q);
int mvc2_net_pad_off(void);         /* 0, 1 the chat has the pads, 2 another window is in front */
#endif
