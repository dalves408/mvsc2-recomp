/*
 * mvc2_fighters.h -- the six fighters as the game keeps them, for the bot and the F9 debug panel (mvc2_fighters.c).
 *
 * Six structures of 0x5C0 bytes from 0x5FA2C0, in the order P1 first character, P2 first, P1 second, P2 second, P1 third,
 * P2 third (the Dreamcast version's layout, 0x5A4 bytes there). Found from state dumps and save-state experiments
 * (MVC2_PROBE in mvc2_netplay.c); docs/FIGHTER_MEMORY.md (local notes) has how each field was found.
 */
#ifndef MVC2_FIGHTERS_H
#define MVC2_FIGHTERS_H

#include <stdint.h>

#define MVC2_FIGHTER_BASE    0x005FA2C0u
#define MVC2_FIGHTER_STRIDE  0x5C0u
#define MVC2_FIGHTER_SLOT(player, member) ((member) * 2 + (player))   /* player 0/1, member 0-2 of the team */

/* Fields (offsets into a structure). */
#define MVC2_F_POINT     0x000   /* u8: 1 for the fighter on screen (point) */
#define MVC2_F_CHAR      0x001   /* u8: character, MVC2_CHAR_* below */
#define MVC2_F_SIDE      0x002   /* u8: 0 player 1, 1 player 2 */
#define MVC2_F_X         0x034   /* float: stage position, grows to the right */
#define MVC2_F_Y         0x038   /* float: height above the ground (0 standing) */
#define MVC2_F_FACING    0x120   /* u8: 1 facing right, 0 facing left */
#define MVC2_F_ANIM      0x164   /* u32: animation frame pointer (0x14 bytes a frame; each move its own run) */
#define MVC2_F_ACTION    0x1D4   /* u32: the move's script pointer */
#define MVC2_F_STATE     0x1E4   /* u8: what it is doing, MVC2_ST_* below */
#define MVC2_F_PREV      0x1E5   /* u8: the state before */
#define MVC2_F_STUN      0x1F6   /* u8: frames left of being hit or knocked down (counts down in MVC2_ST_HIT) */
#define MVC2_F_HEALTH    0x434   /* s32: 0-144 */
#define MVC2_F_RED       0x438   /* s32: red (recoverable) health, 0-144 */

#define MVC2_HEALTH_MAX  144

/* MVC2_F_STATE values seen so far. */
enum {
    MVC2_ST_STAND = 0, MVC2_ST_WALK = 1, MVC2_ST_JUMP_START = 2, MVC2_ST_AIR = 3, MVC2_ST_LAND = 4,
    MVC2_ST_CROUCH_DOWN = 5, MVC2_ST_CROUCH = 6, MVC2_ST_CROUCH_UP = 7, MVC2_ST_DASH = 10, MVC2_ST_BLOCK = 18,
    MVC2_ST_NORMAL = 20, MVC2_ST_SPECIAL = 21, MVC2_ST_HYPER = 29, MVC2_ST_BACKDASH = 11, MVC2_ST_HIT = 32
};

/* The game's input bits as the pad hook writes them (mvc2_netplay.c, the raw entry +8): the d-pad, the buttons as the
 * Xbox pad has them (X Y A B White Black, the triggers) and the stick again in the high bits. With the default Button
 * Config the buttons do what the names say (checked with Ryu: quarter circle forward + a punch throws a fireball...). */
#define MVC2_IN_UP      0x0001u
#define MVC2_IN_DOWN    0x0002u
#define MVC2_IN_LEFT    0x0004u
#define MVC2_IN_RIGHT   0x0008u
#define MVC2_IN_LK      0x0010u   /* A */
#define MVC2_IN_HK      0x0020u   /* B */
#define MVC2_IN_KK      0x0040u   /* Black: both kicks */
#define MVC2_IN_A1      0x0080u   /* left trigger: partner A */
#define MVC2_IN_LP      0x0100u   /* X */
#define MVC2_IN_HP      0x0200u   /* Y */
#define MVC2_IN_PP      0x0400u   /* White: both punches (dash) */
#define MVC2_IN_A2      0x0800u   /* right trigger: partner B */
#define MVC2_IN_TAUNT   0x4000u   /* Back */
#define MVC2_IN_START   0x8000u

/* u32: the music track the game asked for: 0 menus and character select, 15 and 91 title, 42 loading, then the
 * stage's own track (0x311168 + stage * 12; 128 on stage 4, 64 on 5 and 14, 7 on 1 and 10). Not the game's mode: a
 * fight is MVC2_FIGHT_ON. */
#define MVC2_GAME_MODE   0x005E9184u
#define MVC2_FIGHT_ON    0x005FA260u   /* u8: 1 from a fight's start (intro included) to its end, on every stage */
#define MVC2_TIMER       0x005F8F00u   /* u8: the round timer as shown (99 down; one step every 96 frames) */

typedef struct {
    int point, character, side, facing, state, prev_state, stun, health, red;
    float x, y;
    uint32_t anim, action;
} Mvc2Fighter;

int mvc2_match_on(void);   /* a fight is on (Arcade or Versus) */
/* Reads a fighter (slot 0-5) from guest memory. Returns 0 when no match is on. */
int mvc2_fighter_read(int slot, Mvc2Fighter *out);
const char *mvc2_char_name(int id);
const char *mvc2_state_name(int state);

#endif
