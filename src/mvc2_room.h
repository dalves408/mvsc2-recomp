/* mvc2_room.h -- the game's side of a lobby room (mvc2_room.c), as the room panel reads it. */
#ifndef MVC2_ROOM_H
#define MVC2_ROOM_H

#include <stdint.h>

#define ROOM_PEOPLE 32
#define ROOM_CHAT   200

typedef struct { int num; char name[40]; int ping, streak; char flags[8]; } RoomPerson;   /* flags: P playing, W winner, M muted, A away */
typedef struct { uint32_t id; int from; char name[40]; char text[320]; int deleted, admin; } RoomChat;   /* admin: the operator's */

typedef struct {
    int connected;
    char refused[200];             /* refused or kicked: why */
    char room[64];
    int you;                       /* this game's number in the room */
    char you_name[40];
    int max, paused, people_total;
    uint32_t match_id;             /* the match on, 0 if none */
    int match_p[2], match_running;
    struct { int ping, loss, delay[2]; } net;      /* the match's connection as the two games say (ping 0: not known yet) */
    int choosing;                  /* the winner is deciding whether to stay on, until choose_t (GetTickCount) */
    uint32_t choose_t;
    int line[ROOM_PEOPLE], nline;
    RoomPerson people[ROOM_PEOPLE];
    int npeople;
    RoomChat chat[ROOM_CHAT];      /* a ring: the newest at chat_pos - 1 */
    int chat_pos, nchat;
    uint32_t last_match;
    char last_result[300];
    uint32_t seq, chat_seq;        /* change counters: the panel redraws when they move */
} RoomView;

void mvc2_room_init(void);
void mvc2_room_frame(void);
int  mvc2_room_active(void);
const RoomView *mvc2_room_view(void);          /* NULL when not in a room; the main thread's */
int  mvc2_room_view_copy(RoomView *out);        /* a copy, any thread; 0 when not in a room */
const char *mvc2_room_name_of(int num);
int  mvc2_room_trouble(const RoomPerson *p);   /* a weak connection or a slow PC: the signs beside the name (ui_trouble_icons) */
int  mvc2_room_line_pos(void);                 /* 1-based, 0 when not in line */
void mvc2_room_ready(int on);
int  mvc2_room_game_fight(void);   /* the room's game is in a fight (solo, or an attract demo) */
int  mvc2_room_game_playing(void); /* it is in a match, up to the end of its finish: the pads are the game's */
int  mvc2_room_solo(void);         /* the player's own game is on screen, in no match: its buttons are the game's */
void mvc2_room_chat(const char *text);
uint32_t mvc2_room_build(void);

#endif
