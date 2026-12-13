/*
 * mvc2_bot_moves.c -- the move library table (mvc2_bot_moves.h). The rows come from scripts/bot/movelib.py.
 */
#include <stddef.h>
#include "mvc2_bot_moves.h"

static const Mvc2Move MOVES[] = {
#include "mvc2_bot_moves.inc"
};

const Mvc2Move *mvc2_moves_of(int character, int *n)
{
    size_t i, first = 0, count = 0;
    for (i = 0; i < sizeof MOVES / sizeof MOVES[0]; i++)
        if (MOVES[i].character == character) { if (!count) first = i; count++; }
    *n = (int)count;
    return count ? &MOVES[first] : NULL;
}

const Mvc2Move *mvc2_move_seen(int character, uint32_t idle_action, uint32_t anim)
{
    int n, i;
    const Mvc2Move *m = mvc2_moves_of(character, &n);
    for (i = 0; i < n; i++)
        if (m[i].anim && m[i].anim + (idle_action - m[i].idle_action) == anim) return &m[i];
    return NULL;
}
