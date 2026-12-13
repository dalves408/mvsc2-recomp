/*
 * mvc2_bot_moves.h -- the bot's move library: every character's moves as measured by the move lab (scripts/bot,
 * MVC2_PROBE in mvc2_netplay.c) against an idle opponent. The table itself is generated: src/mvc2_bot_moves.inc.
 */
#ifndef MVC2_BOT_MOVES_H
#define MVC2_BOT_MOVES_H

#include <stdint.h>

enum { MK_NORMAL, MK_AIR, MK_SPECIAL, MK_HYPER, MK_THROW, MK_MOVE };
enum { GUARD_UNKNOWN, GUARD_BLOCK, GUARD_HIT, GUARD_MISS };   /* what a guard (standing or crouching) does to it */
#define ADV_NONE (-128)                                       /* not measured */

typedef struct {
    uint8_t character;
    const char *name;          /* the input as the lab names it: "st LP", "cr HK", "jf HP", "qcf LP", "dp HP", "qcf PP" */
    uint8_t kind;              /* MK_* */
    uint8_t nseg;
    struct { uint8_t from, to; uint16_t bits; } seg[6];   /* input bits held over frames [from, to), facing right */
    int16_t startup;           /* frames from the first input to the hit; -1 never hit */
    int16_t reach_min, reach;  /* the distances (between the fighters' positions) it hit from */
    int16_t damage;            /* health taken by one use on an idle opponent (144 is a full bar) */
    int16_t duration;          /* frames from the first input until the attacker can act again, on a whiff */
    int16_t dx;                /* how far it carries the attacker forward */
    uint8_t air;               /* leaves the ground */
    uint8_t stand, crouch;     /* GUARD_*: a standing guard / a crouching guard against it */
    int16_t adv_block, adv_hit;/* frames the attacker is free before the opponent, when blocked / when it hits */
    int16_t chip;              /* health a blocked use still takes */
    uint32_t anim;             /* MVC2_F_ANIM one frame into the move, as the lab loaded the character */
    uint32_t idle_action;      /* MVC2_F_ACTION standing, the same load: in a match, anim moves by the same amount */
} Mvc2Move;

/* The move a fighter is doing: anim is its MVC2_F_ANIM one frame after its state became an attack, idle_action its
 * MVC2_F_ACTION when it last stood. NULL when the library does not know it. */
const Mvc2Move *mvc2_move_seen(int character, uint32_t idle_action, uint32_t anim);

/* The moves of one character (MVC2_F_CHAR); *n gets the count (0 for one the lab has not measured). */
const Mvc2Move *mvc2_moves_of(int character, int *n);

#endif
