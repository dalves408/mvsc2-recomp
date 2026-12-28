/*
 * mvc2_bot.c -- a bot that plays one side of an offline match (bot stage 3).
 *
 * It replaces the Arcade CPU (or plays player 2 in Versus) by clearing the computer-control flag of its team's
 * fighters (+0x541) and pressing pad buttons, the same inputs a player would make: the pad entry is written after the
 * game polls the controllers (mvc2_net_pad_hook). It sees only what a player could see -- positions, what each
 * fighter is doing, health -- and that with a reaction delay; it knows its own character's moves from the move library
 * (mvc2_bot_moves.c, measured by the move lab).
 *
 * Each frame, unless it is carrying out a move it started: it guards when the opponent attacks within reach (crouching,
 * standing against jump-ins), punishes an opponent left recovering close by, follows up a hit with another fast move,
 * and otherwise picks from its moves by distance (scored by damage, speed, safety and whether a guard stops it) or
 * moves in (walk, dash, jump) or holds back.
 *
 * Off by default. F10 toggles it; MVC2_BOT=1 turns it on from the start, MVC2_BOT_LEVEL=1..10 (default 6) is its
 * skill, MVC2_BOT_SIDE=0|1 picks the side (default: the CPU's side in Arcade, player 2 in Versus). Never in netplay;
 * in a replay only once the recording's inputs run out (tests). Decisions use a fixed seed per match.
 */
#include <windows.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include "mvc2_fighters.h"
#include "mvc2_bot_moves.h"

extern ptrdiff_t g_xbox_mem_offset;
#define GP(a)   ((uint8_t *)g_xbox_mem_offset + (uint32_t)(a))

#define RAW_PADS   0x590380u
#define RAW_STRIDE 0x34u
#define F_CPU      0x541         /* u8 in a fighter: 1 while the game's CPU controls it */

#define BACKF(face)  ((face) ? MVC2_IN_LEFT : MVC2_IN_RIGHT)
#define FWDF(face)   ((face) ? MVC2_IN_RIGHT : MVC2_IN_LEFT)

/* settings */
static int s_on, s_level = 6, s_side_want = -1;
static int s_exp;                  /* MVC2_BOT_EXP: bits switching changes on for tests (think) */
static uint32_t s_seed;

/* this match */
static int s_side = -1;            /* side the bot plays, -1 none yet */
static uint32_t s_frame, s_rng = 1;
static char s_status[96];

/* what it saw, s_react frames late */
#define HIST 64
static Mvc2Fighter s_hist[HIST];
static uint32_t s_nhist;

/* the input plan it is carrying out */
typedef struct {
    const char *name;
    int nseg, t, len, absolute, hit_seen, is_attack, guard;   /* absolute: bits already left/right as pressed */
    struct { int from, to; uint32_t bits; } seg[8];
} Plan;
static Plan s_plan;
static int s_combo, s_assist_cool, s_threat, s_will_guard, s_air_done;
static int s_tag_cool, s_tag_btn, s_tag_from = -1;   /* tags: wait, which button next (0 LP+LK, 1 HP+HK), point before */

/* the opponent's move, recognised from its animation (mvc2_move_seen) */
static uint32_t s_opp_idle;        /* its MVC2_F_ACTION when it last stood */
static int s_opp_busy;             /* it was busy last frame */
static uint32_t s_opp_t0;          /* frame its move began */
static const Mvc2Move *s_opp_move; /* NULL: not known (or none) */
static int s_opp_known_ok;         /* tried to recognise this one */

static void watch_opponent(const Mvc2Fighter *o)
{
    int busy = !(o->state == MVC2_ST_STAND || o->state == MVC2_ST_WALK || o->state == MVC2_ST_CROUCH_DOWN ||
                 o->state == MVC2_ST_CROUCH || o->state == MVC2_ST_CROUCH_UP);
    if (o->state == MVC2_ST_STAND) s_opp_idle = o->action;
    if (busy && !s_opp_busy) { s_opp_t0 = s_frame; s_opp_move = NULL; s_opp_known_ok = 0; }
    if (busy && !s_opp_known_ok && s_frame == s_opp_t0 + 1) {     /* the lab keys moves by the animation one frame in */
        s_opp_known_ok = 1;
        if (s_opp_idle && o->state != MVC2_ST_HIT && o->state != MVC2_ST_BLOCK) s_opp_move = mvc2_move_seen(o->character, s_opp_idle, o->anim);
    }
    if (!busy) s_opp_move = NULL;
    s_opp_busy = busy;
}


static int react_frames(void);

/* The opponent's move once the bot has had time to notice it, else NULL. */
static const Mvc2Move *opp_move_noticed(void)
{
    return s_opp_move && s_frame >= s_opp_t0 + 1 + (uint32_t)react_frames() ? s_opp_move : NULL;
}

static FILE *s_log;               /* MVC2_BOT_LOG=<file>: each decision, for tests */

#include "mvc2_bot_learn.inc"

static uint32_t rnd(void) { s_rng = s_rng * 1103515245u + 12345u; return s_rng >> 8; }
static int chance(int percent) { return (int)(rnd() % 100) < percent; }

static int react_frames(void) { int r = 28 - s_level * 2 + s_set[SET_REACT].v; return r < 6 ? 6 : r > 50 ? 50 : r; }   /* level 6: 16 frames */

static int is_free(int st) { return st == MVC2_ST_STAND || st == MVC2_ST_WALK || st == MVC2_ST_CROUCH_DOWN || st == MVC2_ST_CROUCH || st == MVC2_ST_CROUCH_UP; }
static int is_attack(int st) { return st == MVC2_ST_NORMAL || st == MVC2_ST_SPECIAL || st == MVC2_ST_HYPER || st == 30; }

static uint32_t mirror(uint32_t b, int facing)
{
    if (facing) return b;
    return (b & ~(uint32_t)(MVC2_IN_LEFT | MVC2_IN_RIGHT)) | ((b & MVC2_IN_LEFT) ? MVC2_IN_RIGHT : 0) | ((b & MVC2_IN_RIGHT) ? MVC2_IN_LEFT : 0);
}

static void plan_hold(const char *name, uint32_t bits, int frames)
{
    memset(&s_plan, 0, sizeof s_plan);
    s_plan.name = name; s_plan.nseg = 1; s_plan.len = frames; s_plan.absolute = 1;
    s_plan.seg[0].from = 0; s_plan.seg[0].to = frames; s_plan.seg[0].bits = bits;
}

static void plan_move(const Mvc2Move *m)
{
    int i;
    memset(&s_plan, 0, sizeof s_plan);
    s_plan.name = m->name; s_plan.is_attack = m->kind != MK_MOVE;
    for (i = 0; i < m->nseg && i < 8; i++) {
        s_plan.seg[i].from = m->seg[i].from; s_plan.seg[i].to = m->seg[i].to; s_plan.seg[i].bits = m->seg[i].bits;
        if (m->seg[i].to > s_plan.len) s_plan.len = m->seg[i].to;
    }
    s_plan.nseg = i;
}

static int point_slot(int side)
{
    int m;
    for (m = 0; m < 3; m++) if (GP(MVC2_FIGHTER_BASE + MVC2_FIGHTER_STRIDE * (uint32_t)MVC2_FIGHTER_SLOT(side, m))[MVC2_F_POINT]) return MVC2_FIGHTER_SLOT(side, m);
    return MVC2_FIGHTER_SLOT(side, 0);
}

/* The best move from here, or NULL. dist: between the fighters now. */
#define REACH_MARGIN 25            /* reach was measured against Zangief, about the widest target */
enum { PICK_HYPER = 1, PICK_NO_THROW = 2 };
static const Mvc2Move *pick(const Mvc2Move *mv, int n, int dist, int want_fast, int opp_air, int flags)
{
    const Mvc2Move *best = NULL;
    int i, bs = -1000000, pts[LN_MOVES];
    ln_points(dist, n, pts);
    for (i = 0; i < n; i++) {
        const Mvc2Move *m = &mv[i];
        int s;
        if (m->startup < 0 || m->kind == MK_MOVE) continue;
        if (m->kind == MK_HYPER && !(flags & PICK_HYPER)) continue;
        if (m->kind == MK_THROW && ((flags & PICK_NO_THROW) || dist > 140 || opp_air)) continue;
        if (dist > m->reach - REACH_MARGIN || dist < m->reach_min - 40) continue;
        if (want_fast && m->startup > want_fast) continue;
        if (opp_air && m->air) continue;
        s = m->damage * 40 - m->startup * 6 - m->duration * 2;
        if (m->adv_block != ADV_NONE) s += m->adv_block * 8;            /* safe when blocked */
        else if (m->stand == GUARD_HIT && m->crouch == GUARD_HIT) s += 60; /* throws: no guard */
        if (m->stand == GUARD_HIT || m->crouch == GUARD_HIT) s += 40;   /* a low or an overhead */
        if (m->kind == MK_AIR && !opp_air) s += 20;
        if (m->kind == MK_HYPER) s += 150;
        if (i < LN_MOVES) s += pts[i];                                  /* what its fights taught it */
        s += (int)(rnd() % (unsigned)(400 - s_level * 25));            /* variety; less at higher levels */
        if (s > bs) { bs = s; best = m; }
    }
    if (best) ln_move(dist, (int)(best - mv));
    return best;
}

static void think(const Mvc2Fighter *me, const Mvc2Fighter *opp_now)
{
    const Mvc2Fighter *opp = &s_hist[(s_nhist - 1 - (uint32_t)react_frames()) % HIST];   /* what it has noticed */
    const Mvc2Move *mv;
    int n, dist = (int)(opp->x > me->x ? opp->x - me->x : me->x - opp->x), face = me->facing;
    int threat;

    if (s_nhist <= (uint32_t)react_frames()) return;
    mv = mvc2_moves_of(me->character, &n);
    s_ln_char = me->character;
    s_ln_ctx = LC_ATTACK;

    {
        const Mvc2Move *om = opp_move_noticed();
        if (om && om->startup >= 0)                 /* a move it knows: does it reach? */
            threat = dist <= om->reach + 40 && (int)(s_frame - s_opp_t0) < om->startup + 30;
        else
            threat = (is_attack(opp->state) && (dist < 300 || opp->state == MVC2_ST_SPECIAL || opp->state == MVC2_ST_HYPER)) ||
                     (opp->y > 30 && dist < 260);
    }
    if (threat && !s_threat) {
        s_will_guard = chance(45 + s_level * 5 + s_set[SET_GUARD].v + ln_guard_adj(dist));
        ln_guard(dist, s_will_guard);
    }
      /* decided once per attack it notices */
    s_threat = threat;
    threat = threat && s_will_guard;
    /* a move under way: follow it, noting whether it hit; walking and waiting give way to a guard */
    if (s_plan.name && s_plan.t < s_plan.len) {
        if (opp_now->state == MVC2_ST_HIT) s_plan.hit_seen = 1;
        if (!(s_plan.absolute && !s_plan.guard && threat && is_free(me->state))) return;
        s_plan.name = NULL;
    }
    /* it hit: keep going with something fast (a chain or a special) */
    if (s_plan.name && s_plan.is_attack && (s_plan.hit_seen || opp_now->state == MVC2_ST_HIT) && s_combo < 4 && mv &&
        chance(40 + s_level * 6)) {
        const Mvc2Move *m;
        s_ln_ctx = LC_COMBO;
        m = pick(mv, n, dist, s_combo >= 1 ? 70 : 14, 0, PICK_NO_THROW | (s_combo >= 1 && chance(25 + s_level * 4) ? PICK_HYPER : 0));
        if (m) { s_combo++; plan_move(m); snprintf(s_status, sizeof s_status, "combo %d: %s", s_combo, m->name); return; }
    }
    s_plan.name = NULL;
    if ((s_exp & 4) && me->state == MVC2_ST_AIR && mv && dist < 170 && me->y < 160 && !s_air_done) {   /* coming down near it: attack */
        int i; const Mvc2Move *best = NULL;
        for (i = 0; i < n; i++)
            if (mv[i].kind == MK_AIR && mv[i].startup >= 0 && mv[i].nseg && (!best || mv[i].damage * 4 - mv[i].startup > best->damage * 4 - best->startup))
                best = &mv[i];
        if (best) {
            plan_hold("air attack", mirror(best->seg[best->nseg - 1].bits & ~0xFu, me->facing), 3);
            s_plan.is_attack = 1; s_air_done = 1;
            snprintf(s_status, sizeof s_status, "air attack: %s", best->name);
            return;
        }
    }
    if (me->state != MVC2_ST_AIR) s_air_done = 0;
    if (!is_free(me->state) && me->state != MVC2_ST_BLOCK) {
        s_combo = 0;
        if (me->state == MVC2_ST_HIT) snprintf(s_status, sizeof s_status, "hit");
        return;
    }

    /* guard: the opponent attacks within reach, or is coming down on it */
    if (threat) {
        const Mvc2Move *om = opp_move_noticed();
        int high = opp->y > 0 || (om && om->crouch == GUARD_HIT && om->stand != GUARD_HIT);
        if (high) plan_hold("guard high", BACKF(face), 10);
        else plan_hold("guard low", BACKF(face) | MVC2_IN_DOWN, 10);
        snprintf(s_status, sizeof s_status, "guard %s%s%s", high ? "high" : "low", om ? " vs " : "", om ? om->name : "");
        s_plan.guard = 1;
        s_combo = 0;
        return;
    }
    if (me->state == MVC2_ST_BLOCK) { plan_hold("guard", BACKF(face) | MVC2_IN_DOWN, 4); return; }
    s_combo = 0;
    if (!mv) { plan_hold("no moves", FWDF(face), 20); snprintf(s_status, sizeof s_status, "no move library for this character"); return; }

    s_ln_ctx = LC_PUNISH;
    /* punish: a move it knows leaves the opponent open longer than one of its own takes to land */
    {
        const Mvc2Move *om = opp_move_noticed();
        if (om && om->duration < 255 && opp_now->y == 0 && chance(30 + s_level * 6 + s_set[SET_PUNISH].v)) {
            int left = om->duration - (int)(s_frame - s_opp_t0);
            const Mvc2Move *m = left > 3 ? pick(mv, n, dist, left - 1, 0, PICK_NO_THROW) : NULL;
            if (m) { plan_move(m); snprintf(s_status, sizeof s_status, "punish %s: %s", om->name, m->name); return; }
        }
    }
    /* punish: the opponent is stuck in an attack's recovery close by */
    if (is_attack(opp_now->state) && is_attack(s_hist[(s_nhist - 8) % HIST].state) && opp_now->y == 0 && dist < 260 &&
        chance(20 + s_level * 6 + s_set[SET_PUNISH].v)) {
        const Mvc2Move *m = pick(mv, n, dist, 8, 0, PICK_NO_THROW);
        if (m) { plan_move(m); snprintf(s_status, sizeof s_status, "punish: %s", m->name); return; }
    }
    /* anti-air */
    if (opp->y > 60 && dist < 240 && chance(30 + s_level * 5 + s_set[SET_ANTIAIR].v)) {
        const Mvc2Move *m = pick(mv, n, dist, 10, 1, PICK_NO_THROW);
        if (m) { plan_move(m); snprintf(s_status, sizeof s_status, "anti-air: %s", m->name); return; }
    }
    s_ln_ctx = LC_ATTACK;
    /* tag a partner in: LP+LK brings the first partner, HP+HK the second (probe, from a standing point character).
     * When the point character is hurt and a partner is fitter, with room to do it; now and then anyway. Which
     * partner a button brings after earlier tags is not known, so a tag that changed nothing tries the other one. */
    if (s_tag_from >= 0 && s_tag_cool < 840) {
        if (point_slot(s_side) == s_tag_from) s_tag_btn ^= 1;
        s_tag_from = -1;
    }
    if (s_tag_cool <= 0 && dist > 260 && is_free(me->state) && me->y == 0 && !is_attack(opp_now->state)) {
        int m, fit = 0;
        Mvc2Fighter q;
        for (m = 0; m < 3; m++) {
            int sl = MVC2_FIGHTER_SLOT(s_side, m);
            if (sl != point_slot(s_side) && mvc2_fighter_read(sl, &q) && q.health > fit) fit = q.health;
        }
        if (fit > 0 && ((me->health < 70 && fit > me->health + 30 && chance(15 + s_level * 2)) || chance(1))) {
            plan_hold("tag", s_tag_btn ? (MVC2_IN_HP | MVC2_IN_HK) : (MVC2_IN_LP | MVC2_IN_LK), 5);
            s_tag_from = point_slot(s_side);
            s_tag_cool = 900;
            snprintf(s_status, sizeof s_status, "tags a partner in (%s)", s_tag_btn ? "HP+HK" : "LP+LK");
            return;
        }
    }
    /* an assist now and then */
    if (s_assist_cool <= 0 && dist > 200 && chance(2 + (s_set[SET_ASSIST].v + ln_adj(dist, LA_ASSIST)) / 10)) {
        ln_act(dist, LA_ASSIST);
        plan_hold("assist", rnd() & 1 ? MVC2_IN_A1 : MVC2_IN_A2, 4);
        s_assist_cool = 600;
        snprintf(s_status, sizeof s_status, "calls a partner");
        return;
    }
    /* attack when something reaches, else close in or wait */
    if (chance(25 + s_level * 4 + s_set[SET_ATTACK].v + ln_adj(dist, LA_ATTACK))) {
        const Mvc2Move *m = pick(mv, n, dist, 0, opp->y > 0, 0);
        if (m) { ln_act(dist, LA_ATTACK); plan_move(m); snprintf(s_status, sizeof s_status, "attack: %s (%d dmg, %d frames)", m->name, m->damage, m->startup); return; }
    }
    if (dist > 160 && (is_attack(opp->state) || is_attack(opp_now->state))) {
        /* it is still attacking (a projectile or a beam reaches further than the move's reach): don't walk or dash
         * into it, guard until it ends. Against the level 8 CPU, 48 seeds: mean 29.0 (33 won, 15 lost) against
         * 15.9 (29, 19) walking in */
        plan_hold("wait", BACKF(face) | MVC2_IN_DOWN, 6);
        snprintf(s_status, sizeof s_status, "wait out its attack");
        return;
    }
    if (dist > 380 && chance(30 + ln_adj(dist, LA_DASH))) {
        int i;
        for (i = 0; i < n; i++) if (mv[i].kind == MK_MOVE && mv[i].dx > 100) { ln_act(dist, LA_DASH); plan_move(&mv[i]); snprintf(s_status, sizeof s_status, "dash in"); return; }
    }
    if (dist > 160 && chance(75 + ln_adj(dist, LA_WALK))) {
        int i, best = 0, frames, on = 0, oreach = 0;
        const Mvc2Move *om = mvc2_moves_of(opp_now->character, &on);
        for (i = 0; i < n; i++)                      /* the reach of its usual ground attacks */
            if (mv[i].kind == MK_NORMAL && mv[i].startup >= 0 && mv[i].reach > best && mv[i].startup <= 12) best = mv[i].reach;
        for (i = 0; om && i < on; i++)               /* and of the opponent's: walking into those is how it gets hit */
            if (om[i].kind == MK_NORMAL && om[i].startup >= 0 && om[i].startup <= 8 && om[i].reach > oreach)
                oreach = om[i].reach;
        frames = (dist - (best ? best - REACH_MARGIN : 180)) / 4;   /* walking covers about 4-6 a frame */
        if (frames < 4) frames = 4;
        if (frames > 12) frames = 12;                /* look again soon: attack once in reach, guard if it moves */
        if (oreach && dist - frames * 5 < oreach && best && best - REACH_MARGIN < oreach && chance(50 + s_level * 4)) {
            /* the next steps enter its reach before ours: wait at the edge for it to commit, or jump in */
            /* a jump from 300-499 lands on it; from closer it is hit on the way up, from further it lands short */
            if ((!(s_exp & 16) || (dist >= 300 && dist < 500)) && chance((s_exp & 8 ? 12 : 25) + s_set[SET_JUMP].v + ln_adj(dist, LA_JUMP))) { ln_act(dist, LA_JUMP); plan_hold("jump in", FWDF(face) | MVC2_IN_UP, 4); snprintf(s_status, sizeof s_status, "jump in"); return; }
            ln_act(dist, LA_WAIT);
            plan_hold("wait", BACKF(face), 6 + (int)(rnd() % 10));
            snprintf(s_status, sizeof s_status, "wait at its reach");
            return;
        }
        ln_act(dist, LA_WALK);
        plan_hold("walk in", FWDF(face), frames);
        snprintf(s_status, sizeof s_status, "walk in");
        return;
    }
    ln_act(dist, LA_WAIT);
    plan_hold("wait", BACKF(face) | (chance(50) ? MVC2_IN_DOWN : 0), 4 + (int)(rnd() % 10));
    snprintf(s_status, sizeof s_status, "wait (guarding)");
}

/* From the pad hook (mvc2_netplay.c), once a frame after the controllers are read and before the game uses them.
 * may_play: 0 in netplay and while a replay feeds recorded inputs. */
/* One frame of the bot. force_side >= 0: that side (netplay tests); write: it may change game memory (the CPU flag)
 * and write its pad entry. Returns 1 with *out set when it played this frame. */
static int bot_step(int may_play, int force_side, int write, uint32_t *out)
{
    Mvc2Fighter me, opp;
    uint8_t *e;
    uint32_t in = 0;
    int m, i, ms, os;

    if (!s_on || !may_play || !mvc2_match_on()) {
        if (s_side >= 0 && !mvc2_match_on()) { { s_side = -1; s_nhist = 0; s_plan.name = NULL; ln_flush(); } }
        return 0;
    }
    if (s_side < 0) {                                   /* a new match: the CPU's side, else the wanted side, else 2 */
        s_side = force_side >= 0 ? force_side : s_side_want >= 0 ? s_side_want : 1;
        if (force_side < 0 && s_side_want < 0)
            for (i = 0; i < 2; i++) if (GP(MVC2_FIGHTER_BASE + MVC2_FIGHTER_STRIDE * (uint32_t)point_slot(i))[F_CPU]) s_side = i;
        s_rng = 0x9E3779B9u ^ (uint32_t)s_side * 7919u ^ s_seed * 2654435761u;
        s_nhist = 0; s_combo = 0; s_assist_cool = 300; s_tag_cool = 600; s_tag_from = -1; memset(&s_plan, 0, sizeof s_plan);
        s_opp_idle = 0; s_opp_busy = 0; s_opp_move = NULL; s_nlw = 0;
        {
            Mvc2Fighter a, b;
            int ok = mvc2_fighter_read(point_slot(s_side), &a) && mvc2_fighter_read(point_slot(1 - s_side), &b);
            snprintf(s_status, sizeof s_status, "plays side %d: %s vs %s", s_side + 1, ok ? mvc2_char_name(a.character) : "?",
                     ok ? mvc2_char_name(b.character) : "?");
        }
    }
    if (write)
        for (m = 0; m < 3; m++) GP(MVC2_FIGHTER_BASE + MVC2_FIGHTER_STRIDE * (uint32_t)MVC2_FIGHTER_SLOT(s_side, m))[F_CPU] = 0;
    ms = point_slot(s_side); os = point_slot(1 - s_side);
    if (!mvc2_fighter_read(ms, &me) || !mvc2_fighter_read(os, &opp)) return 0;
    s_hist[s_nhist++ % HIST] = opp;
    s_frame++;
    watch_opponent(&opp);
    if (s_ln_on) {
        Mvc2Fighter q;
        int sd;
        for (sd = 0; sd < 2; sd++)
            for (s_tot[sd] = 0, m = 0; m < 3; m++)
                if (mvc2_fighter_read(MVC2_FIGHTER_SLOT(sd ? 1 - s_side : s_side, m), &q) && q.health > 0) s_tot[sd] += q.health;
        ln_settle(0);
    }
    if (s_assist_cool > 0) s_assist_cool--;
    if (s_tag_cool > 0) s_tag_cool--;

    {
        static char last[96];
        think(&me, &opp);
        if (s_log && s_frame % 300 == 0) {           /* both teams' health, for scoring tests */
            int t[2] = { 0, 0 }, sd;
            Mvc2Fighter q;
            for (sd = 0; sd < 2; sd++)
                for (m = 0; m < 3; m++)
                    if (mvc2_fighter_read(MVC2_FIGHTER_SLOT(sd, m), &q) && q.health > 0) t[sd] += q.health;
            fprintf(s_log, "%6u  TEAMS bot %d opponent %d\n", s_frame, t[s_side], t[1 - s_side]);
        }
        if (s_log && strcmp(last, s_status)) {
            memcpy(last, s_status, sizeof last);
            fprintf(s_log, "%6u  me %3d %-10s x%5.0f  opp %3d %-10s x%5.0f  %s\n", s_frame, me.health, mvc2_state_name(me.state), me.x,
                    opp.health, mvc2_state_name(opp.state), opp.x, s_status);
            fflush(s_log);
        }
    }
    if (s_plan.name && s_plan.t < s_plan.len) {
        for (i = 0; i < s_plan.nseg; i++)
            if (s_plan.t >= s_plan.seg[i].from && s_plan.t < s_plan.seg[i].to) in |= s_plan.seg[i].bits;
        if (!s_plan.absolute) in = mirror(in, me.facing);   /* the library's inputs are written facing right */
        s_plan.t++;
    }

    *out = in;
    if (!write) return 1;
    e = GP(RAW_PADS + RAW_STRIDE * (uint32_t)s_side);
    if (e[0] != 1) { static const uint8_t hdr[4] = { 0x01, 0x63, 0x01, 0x00 }; memcpy(e, hdr, 4); }
    *(uint32_t *)(e + 8) = in;
    return 1;
}

static int pick_step(int sd, uint32_t *in);
void mvc2_bot_pad_hook(int may_play) { uint32_t in; bot_step(may_play, -1, 1, &in); }

/* Netplay tests (MVC2_BOT_NET=1, mvc2_netplay.c): the bot plays this PC's player. Called once per new frame (never
 * while frames are re-run), from what that frame shows; it changes nothing in the game's memory, so both PCs stay
 * the same and the input goes through rollback like a person's. Returns 1 with *in set during a match. */
int mvc2_bot_net_input(int side, uint32_t *in) { return pick_step(side, in) || bot_step(1, side, 0, in); }

/* Teams (MVC2_BOT_TEAM): "13,14,15/17,10,01" sets player 1's and player 2's three characters (hex IDs, the Dreamcast
 * list; a side left out or "-" keeps what the player picks), "random" picks both sides from the characters the move
 * library knows, a new draw each match (MVC2_BOT_TEAMSEED changes the draws). On the character select screen each
 * member's character (+0x001, and +0x548 that loading uses) holds the one under the cursor, set when the screen opens
 * (the cursor starts on a different cell for each member: column 3/4, rows 3, 2, 1 of the grid at 0x2E3FC8) and when
 * the cursor moves; a pick keeps it. So until a member is picked (0x5C9DC2 + player: bits 0-2, sub_00170810) its
 * character is set to the wanted one, and the game picks, names and loads it itself. (Writing the character while the
 * match loads instead crashed the game for some teams: by then it is set up for the characters picked.) Called from
 * the pad hook every frame, offline and in netplay; it only depends on the game's memory and the settings, so two
 * netplay PCs with the same settings write the same bytes on the same frame (menus run in lockstep). */
#define MODE_LOADING 42u
#define SEL_COL      0x005C9DC4u
#define SEL_ROW      0x005C9DC6u
#define SEL_GRID     0x002E3FC8u
#define SEL_PICKS    0x005C9DC2u   /* + player: bits 0-2 a member picked, 4-6 its assist chosen (sub_00170810) */
#define F_LOADCHAR   0x548
static int s_team[2][3] = { { -1, -1, -1 }, { -1, -1, -1 } }, s_team_random, s_team_drawn, s_team_loading;
static uint32_t s_team_seed = 1, s_team_match;
static int team_known(int id) { int n = 0; return id >= 0 && id < 64 && mvc2_moves_of(id, &n) && n > 0; }
static int grid_cell(int id)                       /* row * 8 + column of a character on the select grid, or -1 */
{
    int c;
    for (c = 0; c < 64; c++) if (GP(SEL_GRID)[c] == (uint8_t)id) return c;
    return -1;
}
/* The Arcade CPU's difficulty (MVC2_GAME_DIFFICULTY=0-7 or "max"; Game Option > DIFFICULTY, 1-8 bars, the game's
 * default 2): the saved option at 0x6538A0, copied into the match settings (0x6555E0 + 0x4F) when a game starts from
 * the menus (sub_0001A590, from sub_000155E0). Kept at the wanted value on every menu frame, like the teams. */
#define OPT_DIFFICULTY 0x006538A0u
static int s_difficulty = -1;
/* The speed: every online match is Turbo. Game Option > SPEED (0x6538A3; 0: the players choose on a screen after the
 * teams, 1: always Turbo, without that screen) is copied into the match settings (0x6555E0 + 0x49) when a game starts,
 * and from there the fight's speed (+ 0x8E: 0 Normal, 1 Turbo) is set. Held on the menus of a session, on every PC of
 * it, players and spectators, the same bytes on the same frames. */
#define OPT_SPEED   0x006538A3u
#define FIGHT_SPEED (0x006555E0u + 0x8Eu)
/* The handicap (the record card before the select screen, left and right: 0-4, 2 the default) stays even online. In a
 * room the walk closes that card by itself; this holds it for a direct match, where the card is shown. */
#define HANDICAP(sd)  (0x005FA81Fu + 0x5C0u * (uint32_t)(sd))
#define HANDICAP_EVEN 2
extern int mvc2_net_session(void);
extern int mvc2_net_watching(void);

/* The stage (a room's stages setting: mvc2_room.c --stage; MVC2_STAGE=0-16 for tests). The game keeps the next fight's
 * stage at 0x5FC914, set on the select screens from its stage menu (sub_0016E59F: the cursor at 0x5C9E0F, through the
 * table at 0x2D25A8 / 0x2D25BC; the first entry, 17, a random draw) and copied into the fight when it starts
 * (sub_001E1F50 -> 0x5F8F08). A room's games never see that menu, and each match is a newly started game, so the game's
 * own pick came out the same every match. Here it is held at the wanted stage outside the fights: on every PC, players and
 * spectators, the same bytes on the same frames, like the teams below. */
#define STAGE_NEXT 0x005FC914u
#define MVC2_NSTAGE 17
static int s_stage = -1;
void mvc2_stage_set(int st) { s_stage = st >= 0 && st < MVC2_NSTAGE ? st : -1; }
static void stage_env(void)                           /* MVC2_STAGE=<0-16> (tests): the room's --stage wins */
{
    static int done;
    const char *e;
    if (done) return;
    done = 1;
    if ((e = getenv("MVC2_STAGE")) != NULL && s_stage < 0) mvc2_stage_set(atoi(e));
}
int mvc2_stage_get(void) { stage_env(); return s_stage; }   /* the netplay handshake settles the stage with it */

/* The music track (MVC2_GAME_MODE) is 0 on the menus and the character select, but some stages keep 0 (or loading's
 * 42) through the fight too: so a fight, whatever the track, reads as MODE_FIGHT. */
#define MODE_FIGHT 0x10000u
static uint32_t game_mode(void)
{
    return mvc2_match_on() ? MODE_FIGHT : *(volatile uint32_t *)GP(MVC2_GAME_MODE);
}

void mvc2_bot_team_hook(void)
{
    int sd, m, want;
    uint32_t mode = game_mode();
    {
        stage_env();
        if (getenv("MVC2_STAGEDBG")) {                    /* TEST: the game's mode and stage when they change */
            static uint32_t lm = ~0u; static int ls = -1;
            static int lf = -1;
            if (mode != lm || GP(STAGE_NEXT)[0] != ls || GP(MVC2_FIGHT_ON)[0] != lf) {
                fprintf(stderr, "[STAGE] t=%lu music %u fight %u stage %u fight stage %u\n", GetTickCount(), mode, GP(MVC2_FIGHT_ON)[0],
                        GP(STAGE_NEXT)[0], GP(0x005F8F08u)[0]);
                lm = mode; ls = GP(STAGE_NEXT)[0]; lf = GP(MVC2_FIGHT_ON)[0];
            }
        }
        if (s_stage >= 0 && mode == 0 && GP(STAGE_NEXT)[0] != (uint8_t)s_stage) {
            static int said;
            if (!said++) fprintf(stderr, "[STAGE] the stage is held at %d (the game had %u, mode %u)\n", s_stage, GP(STAGE_NEXT)[0], mode);
            GP(STAGE_NEXT)[0] = (uint8_t)s_stage;
        }
    }
    if (s_difficulty >= 0 && mode == 0 && GP(OPT_DIFFICULTY)[0] != (uint8_t)s_difficulty) GP(OPT_DIFFICULTY)[0] = (uint8_t)s_difficulty;
    if (mode == 0 && (mvc2_net_session() || mvc2_net_watching())) {
        if (GP(OPT_SPEED)[0] != 1) GP(OPT_SPEED)[0] = 1;
        for (sd = 0; sd < 2; sd++)                    /* the select screen is up: each side's third slot has a character */
            if (GP(MVC2_FIGHTER_BASE + MVC2_FIGHTER_STRIDE * (uint32_t)MVC2_FIGHTER_SLOT(sd, 2))[1] && GP(HANDICAP(sd))[0] != HANDICAP_EVEN)
                GP(HANDICAP(sd))[0] = HANDICAP_EVEN;
    }
    {
        static int last_fight;
        int fight = mvc2_match_on();
        if (fight && !last_fight)                     /* a fight starts (the CPU's level matters in Arcade) */
            fprintf(stderr, "[BOT] a fight starts, difficulty %d of 8, speed %s\n", GP(0x006555E0u + 0x4Fu)[0] + 1,
                    GP(FIGHT_SPEED)[0] == 1 ? "Turbo" : GP(FIGHT_SPEED)[0] ? "Turbo 2" : "Normal");
        if (fight != last_fight) {                    /* TEST: MVC2_FIGHT_HZ=<n>: the fights uncapped, to compare stages */
            extern void xbox_set_vblank_hz(unsigned hz);
            const char *hz = getenv("MVC2_FIGHT_HZ");
            if (hz && atoi(hz) > 0) { xbox_set_vblank_hz(fight ? (unsigned)atoi(hz) : 60u); fprintf(stderr, "[STAGE] %d fight %s\n", s_stage, fight ? "starts" : "ends"); }
        }
        last_fight = fight;
    }
    if (mode == MODE_LOADING) { s_team_loading = 1; return; }
    if (s_team_loading) { s_team_loading = 0; s_team_drawn = 0; s_team_match++; }     /* a match was loaded: draw again */
    if (mode != 0) return;                                /* menus and character select */
    if (s_team_random && !s_team_drawn) {                 /* a new draw for the next match: the same on every PC */
        uint32_t r = s_team_seed * 2654435761u ^ (s_team_match + 1) * 40503u;
        for (sd = 0; sd < 2; sd++)
            for (m = 0; m < 3; m++) {
                do { r = r * 1103515245u + 12345u; want = (int)((r >> 16) % 64u); } while (!team_known(want) || grid_cell(want) < 0);
                s_team[sd][m] = want;
            }
    }
    if (!s_team_drawn && (s_team_random || s_team[0][0] >= 0 || s_team[1][0] >= 0))
        fprintf(stderr, "[BOT] teams for match %u: P1 %02X %02X %02X, P2 %02X %02X %02X (FF: the player's own pick)\n", s_team_match + 1,
                s_team[0][0] & 0xFF, s_team[0][1] & 0xFF, s_team[0][2] & 0xFF, s_team[1][0] & 0xFF, s_team[1][1] & 0xFF, s_team[1][2] & 0xFF);
    s_team_drawn = 1;
    if (getenv("MVC2_BOT_TEAMDBG")) {                     /* tests: the select screen's state when it changes */
        static char last[160]; char now[160];
        snprintf(now, sizeof now, "picked %u %u pick %08X col %u %u row %u %u chars %02X %02X %02X / %02X %02X %02X",
                 GP(SEL_PICKS)[0], GP(SEL_PICKS)[1], *(volatile uint32_t *)GP(0x00338C14u), GP(SEL_COL)[0], GP(SEL_COL)[1], GP(SEL_ROW)[0], GP(SEL_ROW)[1],
                 GP(MVC2_FIGHTER_BASE)[1], GP(MVC2_FIGHTER_BASE + MVC2_FIGHTER_STRIDE * 2)[1], GP(MVC2_FIGHTER_BASE + MVC2_FIGHTER_STRIDE * 4)[1],
                 GP(MVC2_FIGHTER_BASE + MVC2_FIGHTER_STRIDE)[1], GP(MVC2_FIGHTER_BASE + MVC2_FIGHTER_STRIDE * 3)[1], GP(MVC2_FIGHTER_BASE + MVC2_FIGHTER_STRIDE * 5)[1]);
        static unsigned calls; calls++;
        if (strcmp(now, last)) { fprintf(stderr, "[BOT] select at call %u: %s\n", calls, now); memcpy(last, now, sizeof last); }
    }
    for (sd = 0; sd < 2; sd++) {
        for (m = 0; m < 3; m++) {
            uint8_t *f = GP(MVC2_FIGHTER_BASE + MVC2_FIGHTER_STRIDE * (uint32_t)MVC2_FIGHTER_SLOT(sd, m));
            if (GP(SEL_PICKS + (uint32_t)sd)[0] >> m & 1) continue;             /* picked already */
            if (!f[1] || (want = s_team[sd][m]) < 0 || grid_cell(want) < 0) continue;   /* not on the select screen */
            if (f[1] != (uint8_t)want) { f[1] = (uint8_t)want; f[F_LOADCHAR] = (uint8_t)want; }
        }
    }
}
static void team_parse(const char *v)
{
    int sd = 0, m = 0;
    if (!strncmp(v, "random", 6)) { s_team_random = 1; return; }
    for (; *v && sd < 2; ) {
        if (*v == '/') { sd++; m = 0; v++; continue; }
        if (*v == ',' || *v == ' ') { v++; continue; }
        if (*v == '-') { m++; v++; continue; }
        { char *e; long id = strtol(v, &e, 16); if (e == v) break; if (m < 3 && team_known((int)id)) s_team[sd][m] = (int)id; m++; v = e; }
    }
}

/* ---- picking a team on the select screen (netplay: MVC2_BOT_NET) ---------------------------------------------------
 * The bot picks like a player, with the cursor and A (inputs, which go through netplay, so every PC and spectator
 * sees the same), never by writing the game's memory. It has a wish list of its own (a per-bot draw, weighted toward
 * the stronger characters), and each pick is scored on the team rather than on strength alone: a point character
 * that builds meter, a strong assist behind it, an anchor that uses meter, a mix of styles, an anti-air or beam assist
 * when the team has none. It waits a moment for the other side's pick in the same slot and answers it: rushdown and
 * teleports against zoners, zoning and flight against grapplers, anti-air and beams against flyers and rushdown. */
enum { T_ZONE = 1, T_RUSH = 2, T_GRAB = 4, T_FLY = 8, T_TELE = 16, T_AA = 32, T_BEAM = 64, T_AST = 128, T_POINT = 256,
       T_ANCHOR = 512 };
static const struct { uint8_t id, tier; uint16_t t; } TRAITS[] = {
    {0x00,2,T_ZONE|T_AST},           {0x01,1,T_GRAB},                  {0x02,2,T_ZONE|T_AA|T_AST},
    {0x03,3,T_ZONE|T_FLY|T_AST},     {0x04,1,T_ZONE},                  {0x05,4,T_RUSH|T_TELE|T_ANCHOR},
    {0x06,4,T_ZONE|T_BEAM|T_AA|T_AST|T_POINT}, {0x07,3,T_RUSH},        {0x08,3,T_RUSH|T_TELE|T_AA|T_AST},
    {0x09,3,T_ZONE|T_BEAM|T_AST},    {0x0A,2,T_RUSH},                  {0x0B,4,T_RUSH|T_AST|T_POINT},
    {0x0C,3,T_RUSH|T_AST},           {0x0D,3,T_GRAB|T_AA|T_AST},       {0x0E,2,T_RUSH},
    {0x0F,4,T_ZONE|T_FLY|T_AST|T_POINT}, {0x10,3,T_ZONE|T_AST},        {0x11,2,T_RUSH},
    {0x12,2,T_RUSH},                 {0x13,3,T_ZONE},                  {0x14,3,T_ZONE|T_AST},
    {0x15,1,0},                      {0x16,2,T_RUSH},                  {0x17,5,T_ZONE|T_BEAM|T_AA|T_AST|T_ANCHOR},
    {0x1B,2,T_RUSH},                 {0x1C,2,T_ZONE},                  {0x1D,1,0},
    {0x1E,3,T_RUSH|T_TELE|T_AA|T_AST}, {0x1F,3,T_ZONE},                {0x20,2,T_RUSH},
    {0x21,2,T_ZONE|T_AA},            {0x22,2,T_RUSH},                  {0x23,1,0},
    {0x24,3,T_RUSH|T_AST},           {0x25,2,T_ZONE|T_TELE},           {0x26,3,T_RUSH|T_TELE},
    {0x27,2,T_RUSH},                 {0x28,2,T_ZONE},                  {0x29,3,T_GRAB|T_AST},
    {0x2A,5,T_ZONE|T_BEAM|T_FLY|T_RUSH|T_AST|T_POINT|T_ANCHOR}, {0x2B,3,T_RUSH|T_AST},
    {0x2C,5,T_RUSH|T_FLY|T_BEAM|T_POINT|T_ANCHOR}, {0x2D,2,T_AST},     {0x2E,3,T_ZONE|T_BEAM|T_FLY|T_AST},
    {0x2F,3,T_ZONE|T_ANCHOR},        {0x30,2,T_GRAB},                  {0x31,3,T_ZONE|T_TELE},
    {0x32,3,T_GRAB|T_AST},           {0x33,3,T_ZONE|T_BEAM|T_FLY|T_AST}, {0x34,5,T_ZONE|T_FLY|T_AST|T_POINT|T_ANCHOR},
    {0x35,3,T_ZONE|T_AST},           {0x36,3,T_ZONE|T_GRAB},           {0x37,2,T_GRAB},
    {0x38,4,T_ZONE|T_AA|T_AST|T_ANCHOR}, {0x39,2,T_RUSH},              {0x3A,1,0},
};
static int trait_of(int id, int *tier)
{
    size_t i;
    for (i = 0; i < sizeof TRAITS / sizeof TRAITS[0]; i++) if (TRAITS[i].id == id) { if (tier) *tier = TRAITS[i].tier; return TRAITS[i].t; }
    if (tier) *tier = 2;
    return 0;
}
static int s_pk_side = -1, s_pk_want[3] = { -1, -1, -1 }, s_pk_hold, s_pk_wait, s_pk_tries, s_pk_listed, s_pk_still, s_pk_seen;
static uint32_t s_pk_frame, s_pk_rng, s_pk_last;
static uint8_t s_pk_aff[64];
static uint32_t pk_rnd(void) { s_pk_rng = s_pk_rng * 1103515245u + 12345u; return s_pk_rng >> 16; }
static uint8_t *member(int sd, int m) { return GP(MVC2_FIGHTER_BASE + MVC2_FIGHTER_STRIDE * (uint32_t)MVC2_FIGHTER_SLOT(sd, m)); }
static int roles(int t) { return t & (T_ZONE | T_RUSH | T_GRAB); }
static int bits(int v) { int n = 0; for (; v; v &= v - 1) n++; return n; }

/* ---- assist types, learned per character ------------------------------------------------------------------------
 * After each pick the game lists the character's three assist types (alpha, beta, gamma) with the cursor on the first:
 * down moves it, A takes it, and the member keeps it at +0x4DD (0-2; found by logging the bytes the choice changed).
 * Each bot keeps a record per character and type of the fights it played with that type on its team and the fights it
 * won (MVC2_BOT_MEMORY, default bot_assists.txt next to the exe), and picks by it: the type with the best record, with
 * an allowance for types it has played less, so every type gets tried and a type that loses drops away. A bot with no
 * record starts from its own taste (from its name), so two new bots do not choose alike. A fight is won when the other
 * team's three members are all at 0 health while this side has some left, or at time over on more health. */
#define F_ASSIST 0x4DD
static int s_pk_type[3] = { -1, -1, -1 }, s_pk_down;
static uint16_t s_as_games[64][3], s_as_wins[64][3];
static int s_as_loaded, s_as_fight, s_as_done, s_as_seen[2], s_as_side = -1, s_as_char[3], s_as_typ[3];
static int s_as_hp[2];
static char s_as_path[MAX_PATH];
static void assist_load(void)
{
    FILE *f; int c, t, g, w;
    const char *v = getenv("MVC2_BOT_MEMORY");
    if (s_as_loaded) return;
    s_as_loaded = 1;
    if (s_ln_on)                                                       /* the brain has them */
        for (c = 0; c < 64; c++) for (t = 0; t < 3; t++) {
            float k = s_ln.as[c][t].n > 1000 ? 1000 / s_ln.as[c][t].n : 1;
            s_as_games[c][t] = (uint16_t)(s_ln.as[c][t].n * k); s_as_wins[c][t] = (uint16_t)(s_ln.as[c][t].s * k);
        }
    if (v && *v) snprintf(s_as_path, sizeof s_as_path, "%s", v);
    else {
        char *e;
        GetModuleFileNameA(NULL, s_as_path, sizeof s_as_path);
        e = strrchr(s_as_path, '\\');
        snprintf(e ? e + 1 : s_as_path, sizeof s_as_path - (size_t)(e ? e + 1 - s_as_path : 0), "bot_assists.txt");
    }
    if (s_ln_on || (f = fopen(s_as_path, "r")) == NULL) return;
    {
        char line[96];
        while (fgets(line, sizeof line, f))                            /* "# ..." lines are notes */
            if (line[0] != '#' && sscanf(line, "%x %d %d %d", &c, &t, &g, &w) == 4
                && c >= 0 && c < 64 && t >= 0 && t < 3 && g >= 0 && g <= 60000 && w >= 0 && w <= g) {
                s_as_games[c][t] = (uint16_t)g; s_as_wins[c][t] = (uint16_t)w;
            }
    }
    fclose(f);
}
static void assist_save(void)
{
    char tmp[MAX_PATH + 8]; FILE *f; int c, t;
    if (s_ln_on) return;
    snprintf(tmp, sizeof tmp, "%s.new", s_as_path);
    if ((f = fopen(tmp, "w")) == NULL) return;
    fprintf(f, "# character (hex) assist type (0 alpha, 1 beta, 2 gamma) fights wins\n");
    for (c = 0; c < 64; c++) for (t = 0; t < 3; t++)
        if (s_as_games[c][t]) fprintf(f, "%02X %d %d %d\n", c, t, s_as_games[c][t], s_as_wins[c][t]);
    fclose(f);
    MoveFileExA(tmp, s_as_path, MOVEFILE_REPLACE_EXISTING);
}
static int assist_choose(int sd, int m)
{
    int c = member(sd, m)[1], t, best = 0, n = 0;
    double score[3], top = -1e9;
    static const char *const NAME[3] = { "alpha", "beta", "gamma" };
    char why[120];
    if (getenv("MVC2_BOT_ASSISTDBG")) return m;
    assist_load();
    if (c < 0 || c >= 64) return (int)(pk_rnd() % 3);
    for (t = 0; t < 3; t++) n += s_as_games[c][t];
    for (t = 0; t < 3; t++) {
        double g = s_as_games[c][t], w = s_as_wins[c][t];
        double taste = (double)((s_pk_aff[(c * 3 + t) & 63] + t * 5) % 9) / 9.0;   /* the bot's own lean, 0-1 */
        score[t] = (w + 1.0 + taste) / (g + 2.0 + 1.0)                            /* the record, with the lean as a start */
                 + 0.45 * sqrt(log((double)n + 2.0) / (g + 1.0))                   /* types played less get a try */
                 + (double)(pk_rnd() % 100) / 1000.0;                              /* a little variety */
        if (score[t] > top) { top = score[t]; best = t; }
    }
    if (s_as_games[c][best]) snprintf(why, sizeof why, "won %d of %d with it", s_as_wins[c][best], s_as_games[c][best]);
    else snprintf(why, sizeof why, "not tried yet");
    fprintf(stderr, "[BOT] assist for %s: %s (%s; %d fights with %s on the team)\n", mvc2_char_name(c), NAME[best], why, n, mvc2_char_name(c));
    return best;
}
/* ---- rotation: the characters it played lately -----------------------------------------------------------------
 * Each bot keeps the teams of its last ROT_KEEP fights (bot_picks.txt beside its assist record, newest last), so its
 * line-up turns over: a character on the team in ROT_MAX of the last ROT_WINDOW fights rests (is not picked) until it
 * has sat some out; each fight among the last 10 costs it 3 points, and one it has not played for a while gains half a
 * point a fight since, 8 at most. The strong characters still come up most, with the others in between.
 * MVC2_BOT_ROTATE=0 turns it off. */
#define ROT_KEEP   20
#define ROT_WINDOW 5
#define ROT_MAX    3
static int s_rot[ROT_KEEP][3], s_rot_n, s_rot_loaded;
static char s_rot_path[MAX_PATH];
static void assist_load(void);
static int rot_on(void) { const char *v = getenv("MVC2_BOT_ROTATE"); return !(v && v[0] == '0'); }
static void rot_load(void)
{
    FILE *f; char line[64], *e; int a, b, c;
    if (s_rot_loaded) return;
    s_rot_loaded = 1;
    assist_load();                                                     /* its path: the folder of the assist record */
    snprintf(s_rot_path, sizeof s_rot_path, "%s", s_as_path);
    e = strrchr(s_rot_path, '\\');
    if (!e) e = strrchr(s_rot_path, '/');
    snprintf(e ? e + 1 : s_rot_path, sizeof s_rot_path - (size_t)(e ? e + 1 - s_rot_path : 0), "bot_picks.txt");
    if ((f = fopen(s_rot_path, "r")) == NULL) return;
    while (fgets(line, sizeof line, f))
        if (line[0] != '#' && sscanf(line, "%x %x %x", &a, &b, &c) == 3) {
            if (s_rot_n == ROT_KEEP) { memmove(s_rot[0], s_rot[1], sizeof s_rot[0] * (ROT_KEEP - 1)); s_rot_n--; }
            s_rot[s_rot_n][0] = a & 63; s_rot[s_rot_n][1] = b & 63; s_rot[s_rot_n][2] = c & 63; s_rot_n++;
        }
    fclose(f);
}
static void rot_add(const int *team)
{
    char tmp[MAX_PATH + 8]; FILE *f; int i;
    rot_load();
    if (s_rot_n == ROT_KEEP) { memmove(s_rot[0], s_rot[1], sizeof s_rot[0] * (ROT_KEEP - 1)); s_rot_n--; }
    for (i = 0; i < 3; i++) s_rot[s_rot_n][i] = team[i] & 63;
    s_rot_n++;
    snprintf(tmp, sizeof tmp, "%s.new", s_rot_path);
    if ((f = fopen(tmp, "w")) == NULL) return;
    fprintf(f, "# the bot's teams, its last %d fights, newest last (characters in hex)\n", ROT_KEEP);
    for (i = 0; i < s_rot_n; i++) fprintf(f, "%02X %02X %02X\n", s_rot[i][0], s_rot[i][1], s_rot[i][2]);
    fclose(f);
    MoveFileExA(tmp, s_rot_path, MOVEFILE_REPLACE_EXISTING);
}
static int rot_in(int k, int c) { return s_rot[k][0] == c || s_rot[k][1] == c || s_rot[k][2] == c; }
/* How many of the last n fights c played in. */
static int rot_count(int c, int n)
{
    int k, u = 0;
    for (k = s_rot_n - 1; k >= 0 && k >= s_rot_n - n; k--) u += rot_in(k, c);
    return u;
}
/* c rests: not picked. */
static int rot_rests(int c) { return rot_on() && rot_count(c, ROT_WINDOW) >= ROT_MAX; }
/* Points for c: played lately costs, not played for a while gains. why: what it says, if anything. */
static int rot_points(int c, char *why, size_t wn)
{
    int k, since = ROT_KEEP, used;
    why[0] = 0;
    if (!rot_on() || !s_rot_n) return 0;
    for (k = s_rot_n - 1; k >= 0; k--) if (rot_in(k, c)) { since = s_rot_n - 1 - k; break; }
    used = rot_count(c, 10);
    if (used) snprintf(why, wn, "played %d of the last 10", used);
    else if (since >= 4) snprintf(why, wn, "not played for %s%d fights", since >= ROT_KEEP ? "over " : "", since >= ROT_KEEP ? ROT_KEEP : since);
    return (since < 16 ? since : 16) / 2 - 3 * used;
}

/* Every frame on this side: the fight's result, once, into the record. */
static void assist_learn(int sd)
{
    uint32_t mode = game_mode();
    int p, m, hp[2] = { 0, 0 }, won = -1;
    if (mode == 0) { s_as_fight = 0; s_as_done = 0; s_as_seen[0] = s_as_seen[1] = 0; return; }   /* menus, select */
    if (!mvc2_match_on()) {
        if (s_as_fight && !s_as_done && s_as_side >= 0 && s_as_hp[0] != s_as_hp[1])   /* left the fight undecided by KO */
            won = s_as_hp[s_as_side] > s_as_hp[1 - s_as_side];
        s_as_fight = 0;
        if (won < 0) return;
    } else {
        for (p = 0; p < 2; p++)
            for (m = 0; m < 3; m++) {
                int h = *(volatile int32_t *)GP(MVC2_FIGHTER_BASE + MVC2_FIGHTER_STRIDE * (uint32_t)MVC2_FIGHTER_SLOT(p, m) + MVC2_F_HEALTH);
                if (h > 0) hp[p] += h;
            }
        if (!s_as_fight) {                                             /* a fight starts: whom and with what */
            s_as_fight = 1; s_as_done = 0; s_as_seen[0] = s_as_seen[1] = 0; s_as_side = sd;
            for (m = 0; m < 3; m++) { s_as_char[m] = member(sd, m)[1]; s_as_typ[m] = member(sd, m)[F_ASSIST]; }
            rot_add(s_as_char);                                        /* the rotation: this team played */
        }
        s_as_fight = 2;
        for (p = 0; p < 2; p++) if (hp[p] > 0) s_as_seen[p] = 1;
        s_as_hp[0] = hp[0]; s_as_hp[1] = hp[1];
        if (s_as_done || !s_as_seen[0] || !s_as_seen[1]) return;
        if (hp[1 - sd] == 0 && hp[sd] > 0) won = 1;
        else if (hp[sd] == 0 && hp[1 - sd] > 0) won = 0;
        else {                                                          /* time over: the timer at 0 */
            if (GP(MVC2_TIMER)[0] != 0 || hp[0] == hp[1]) return;
            won = hp[sd] > hp[1 - sd];
        }
    }
    if (s_as_done) return;
    s_as_done = 1;
    assist_load();
    for (m = 0; m < 3; m++) {
        int c = s_as_char[m], t = s_as_typ[m];
        if (c < 0 || c >= 64 || t < 0 || t > 2 || s_as_games[c][t] >= 60000) continue;
        s_as_games[c][t]++;
        if (won) s_as_wins[c][t]++;
        if (ln_counts()) { s_ln_added = 1; s_ln.as[c][t].n++; s_lnew.as[c][t].n++; if (won) { s_ln.as[c][t].s++; s_lnew.as[c][t].s++; } }
    }
    ln_flush();                                                        /* a game may be ended before the menus come back */
    assist_save();
    fprintf(stderr, "[BOT] fight %s: assists %s %d, %s %d, %s %d recorded\n", won ? "won" : "lost",
            mvc2_char_name(s_as_char[0]), s_as_typ[0], mvc2_char_name(s_as_char[1]), s_as_typ[1], mvc2_char_name(s_as_char[2]), s_as_typ[2]);
}

/* The score of character c for slot m, with this side's earlier picks (mine) and the other side's (theirs). */
static int pick_score(int c, int m, const int *mine, int nmine, const int *theirs, int ntheirs, char *why, size_t wn)
{
    int tier, t = trait_of(c, &tier), score = tier * 4 + s_pk_aff[c], have = 0, i, oz = 0, orr = 0, og = 0, of = 0;
    why[0] = 0;
#define WHY(txt) do { size_t l_ = strlen(why); snprintf(why + l_, wn - l_, "%s%s", l_ ? ", " : "", txt); } while (0)
    for (i = 0; i < nmine; i++) have |= trait_of(mine[i], NULL);
    for (i = 0; i < ntheirs; i++) {
        int o = trait_of(theirs[i], NULL);
        oz += !!(o & (T_ZONE | T_BEAM)); orr += !!(o & T_RUSH); og += !!(o & T_GRAB); of += !!(o & T_FLY);
    }
    if (m == 0 && (t & T_POINT)) { score += 4; WHY("point, builds meter"); }
    if (m == 1 && (t & T_AST)) { score += 4; WHY("strong assist"); }
    if (m == 2 && (t & T_ANCHOR)) { score += 4; WHY("anchor, uses meter"); }
    if (m == 2 && (t & T_AST) && !(have & T_AST)) { score += 3; WHY("the team's assist"); }
    if (m > 0 && (t & (T_AA | T_BEAM)) && !(have & (T_AA | T_BEAM))) { score += 2; WHY("anti-air/beam cover"); }
    if (m > 0 && roles(t) && !(roles(t) & roles(have))) { score += 2; WHY("a different style"); }
    score -= 2 * bits(roles(t) & roles(have));
    if (oz && (t & (T_RUSH | T_TELE | T_FLY))) { score += 2 * oz; WHY("gets in on their zoners"); }
    if (og && (t & (T_ZONE | T_FLY))) { score += 2 * og; WHY("keeps their grapplers out"); }
    if (of && (t & (T_AA | T_BEAM))) { score += 2 * of; WHY("anti-air for their flyers"); }
    if (orr && (t & (T_AA | T_ZONE))) { score += orr; WHY("walls their rushdown"); }
    if (oz && (t & T_GRAB) && !(t & (T_FLY | T_TELE))) score -= 2 * oz;
    if (!why[0]) WHY(tier >= 4 ? "strong" : "a favourite");
#undef WHY
    return score * 8 + (int)(pk_rnd() % 6);                    /* a little variety between close choices */
}

/* MVC2_BOT_CHARS="0,4,7" (a room's bots_chars setting): the characters to pick from, by number; empty: any. */
static int chars_listed(int c)                                 /* c < 0: whether there is a list */
{
    const char *v = getenv("MVC2_BOT_CHARS");
    char *e;
    if (!v || !*v) return c >= 0;
    if (c < 0) return 1;
    for (; *v; v = e) {
        long k = strtol(v, &e, 10);
        if (e == v) e++;
        else if (k == c) return 1;
    }
    return 0;
}

static int pick_choose(int sd, int m)
{
    int pass;                                                  /* with a list: from it, then without the rests, then any */
    int mine[3], theirs[3], nm = 0, nt = 0, i, best = -1, bs = -1000000, c;
    char why[160], bwhy[160] = "";
    for (i = 0; i < 3; i++) {
        if (GP(SEL_PICKS + (uint32_t)sd)[0] >> i & 1) mine[nm++] = member(sd, i)[1];
        if (GP(SEL_PICKS + (uint32_t)(1 - sd))[0] >> i & 1) theirs[nt++] = member(1 - sd, i)[1];
    }
    rot_load();
    for (pass = 0; pass < (chars_listed(-1) ? 3 : 1) && best < 0; pass++)
    for (c = 0; c < 64; c++) {
        int s, dup = 0, rp;
        char rw[48];
        if (!team_known(c) || grid_cell(c) < 0) continue;
        for (i = 0; i < nm; i++) if (mine[i] == c) dup = 1;
        if (pass < 2 && !chars_listed(c)) continue;
        if (dup || (pass != 1 && rot_rests(c))) continue;                       /* on the team too often lately: it rests */
        s = pick_score(c, m, mine, nm, theirs, nt, why, sizeof why);
        rp = rot_points(c, rw, sizeof rw);
        s += rp * 8;
        if (s > bs) {
            bs = s; best = c;
            snprintf(bwhy, sizeof bwhy, "%s%s%s", why, rw[0] ? "; " : "", rw);
        }
    }
    if (best >= 0) {
        char seen[64] = "", rest[200] = "";
        for (c = 0; c < 64; c++)
            if (team_known(c) && rot_rests(c)) { size_t l = strlen(rest); snprintf(rest + l, sizeof rest - l, "%s%s", l ? ", " : "", mvc2_char_name(c)); }
        if (m == 0 && rest[0]) fprintf(stderr, "[BOT] resting (on the team in %d of the last %d fights): %s\n", ROT_MAX, ROT_WINDOW, rest);
        for (i = 0; i < nt; i++) { size_t l = strlen(seen); snprintf(seen + l, sizeof seen - l, "%s%s", i ? ", " : "", mvc2_char_name(theirs[i])); }
        fprintf(stderr, "[BOT] pick %d: %s (%s)%s%s\n", m + 1, mvc2_char_name(best), bwhy, nt ? "; they have " : "", seen);
    }
    return best;
}

/* One frame of picking: 1 with *in set while the select screen is up for this side. */
static int pick_step(int sd, uint32_t *in)
{
    uint8_t picks;
    int m, a, want, cell, row, col;
    *in = 0;
    {
        static uint32_t lm = ~0u; static uint8_t lp = 0xFF, lc = 0xFF;
        uint32_t md = game_mode();
        if (getenv("MVC2_BOT_TEAMDBG") && (md != lm || GP(SEL_PICKS + (uint32_t)sd)[0] != lp || member(sd, 0)[1] != lc)) {
            lm = md; lp = GP(SEL_PICKS + (uint32_t)sd)[0]; lc = member(sd, 0)[1];
            fprintf(stderr, "[BOT] select check: mode %u, picks %02X, member 1 %02X, cursor %u,%u\n", md, lp, lc,
                    GP(SEL_COL + (uint32_t)sd)[0], GP(SEL_ROW + (uint32_t)sd)[0]);
        }
    }
    if (s_on) assist_learn(sd);
    if (!s_on || game_mode() != 0) { s_pk_side = -1; return 0; }
    picks = GP(SEL_PICKS + (uint32_t)sd)[0];
    if (!member(sd, 0)[1] && !member(sd, 2)[1] && !picks) return 0;    /* not on the select screen (00 alone is Ryu) */
    if (s_pk_side != sd) {                                             /* a new select screen */
        const char *who = getenv("MVC2_LOBBY_NAME");
        uint32_t h = 2166136261u;
        int c, i, list[64], n = 0;
        if (!who) who = getenv("COMPUTERNAME");
        for (; who && *who; who++) h = (h ^ (uint8_t)*who) * 16777619u;
        s_pk_rng = h ^ s_seed * 2654435761u ^ (uint32_t)sd * 7919u;
        for (c = 0; c < 64; c++) s_pk_aff[c] = (uint8_t)(pk_rnd() % 9);   /* the bot's own taste: its wish list */
        s_pk_rng ^= GetTickCount();                                    /* this match's small variety */
        s_pk_side = sd; s_pk_want[0] = s_pk_want[1] = s_pk_want[2] = -1; s_pk_hold = 0; s_pk_frame = 0; s_pk_tries = 0;
        s_pk_type[0] = s_pk_type[1] = s_pk_type[2] = -1; s_pk_down = 0;
        s_pk_still = 0; s_pk_seen = -1;
        s_pk_wait = 40 + (int)(pk_rnd() % 60); s_pk_last = 0;
        if (!s_pk_listed++) {
            for (c = 0; c < 64; c++) if (team_known(c) && grid_cell(c) >= 0) list[n++] = c;
            for (i = 1; i < n; i++) {                                  /* by tier and taste */
                int k = list[i], j = i, tk, tj; trait_of(k, &tk);
                while (j > 0 && (trait_of(list[j - 1], &tj), tj * 4 + s_pk_aff[list[j - 1]] < tk * 4 + s_pk_aff[k])) { list[j] = list[j - 1]; j--; }
                list[j] = k;
            }
            {
                char b[200] = ""; size_t l;
                for (i = 0; i < n && i < 8; i++) { l = strlen(b); snprintf(b + l, sizeof b - l, "%s%s", i ? ", " : "", mvc2_char_name(list[i])); }
                fprintf(stderr, "[BOT] wish list: %s\n", b);
            }
        }
    }
    s_pk_frame++;
    if (s_pk_hold > 0) { s_pk_hold--; *in = s_pk_last; return 1; }    /* a press is held for a few frames */
    if (!picks && !GP(SEL_PICKS + (uint32_t)(1 - sd))[0]) {
        /* The record card (WIN / LOSE / DRAW / HANDICAP) comes before the grid, in the same mode, with each team showing
         * the placeholders 00 02 04 / 01 03 05. Left and right there change the handicap, up and down the profile: only
         * A, which closes the card. */
        int card = 1;
        for (m = 0; m < 3; m++) if (member(0, m)[1] != 2 * m || member(1, m)[1] != 2 * m + 1) card = 0;
        if (card) {
            s_pk_frame = 0; s_pk_still = 0; s_pk_seen = -1;
            if (s_pk_wait > 0) { s_pk_wait--; return 1; }
            s_pk_last = MVC2_IN_LK; s_pk_hold = 3; s_pk_wait = 60; *in = s_pk_last; return 1;
        }
    }
    if (s_pk_wait > 0) { s_pk_wait--; return 1; }                      /* thinking, or letting the screen react */
    for (m = 0; m < 3 && (picks >> m & 1); m++) {}
    for (a = 0; a < 3 && (picks >> (4 + a) & 1); a++) {}
    if (a < m) {                                                       /* member a picked, its assist type not yet */
        if (s_pk_type[a] < 0) {                                        /* the list has opened: which type */
            s_pk_type[a] = assist_choose(sd, a);
            s_pk_down = s_pk_type[a];
            s_pk_wait = 20;
            return 1;
        }
        if (s_pk_down > 0) { s_pk_down--; s_pk_last = MVC2_IN_DOWN; s_pk_hold = 2; s_pk_wait = 14; *in = s_pk_last; return 1; }
        s_pk_last = MVC2_IN_LK; s_pk_hold = 3; s_pk_wait = 25; *in = s_pk_last; return 1;
    }
    if (m == 3) {                                                      /* all picked: A now and then until it loads */
        s_pk_last = MVC2_IN_LK; s_pk_hold = 3; s_pk_wait = 110; *in = s_pk_last; return 1;
    }
    if (s_pk_want[m] < 0) {
        int theirs = 0, i;
        for (i = 0; i < 3; i++) theirs += GP(SEL_PICKS + (uint32_t)(1 - sd))[0] >> i & 1;
        if (theirs <= m && s_pk_frame < 150u * (uint32_t)(m + 1)) return 1;   /* give them a moment to show their pick */
        s_pk_want[m] = pick_choose(sd, m);
        if (getenv("MVC2_BOT_SAME")) s_pk_want[m] = (int)strtol(getenv("MVC2_BOT_SAME"), NULL, 16);   /* tests: this one, three times */
        s_pk_tries = 0;
        if (s_pk_want[m] < 0) s_pk_want[m] = member(sd, m)[1];
    }
    want = s_pk_want[m];
    if (s_pk_frame < 120) return 1;                                    /* the screen opening: it takes no cursor yet */
    if (member(sd, m)[1] != (uint8_t)s_pk_seen) { s_pk_seen = member(sd, m)[1]; s_pk_still = 0; }
    else if (s_pk_still >= 6) {        /* steps that move nothing: this side has not joined the screen yet (player 2
                                        * presses A to come in), so A, which joins and picks nothing */
        s_pk_still = 0; s_pk_tries = 0;
        fprintf(stderr, "[BOT] the cursor does not move: A to join the select screen\n");
        s_pk_last = MVC2_IN_LK; s_pk_hold = 3; s_pk_wait = 40; *in = s_pk_last; return 1;
    }
    if (member(sd, m)[1] == (uint8_t)want || ++s_pk_tries > 60) {      /* on it (or lost: take what is there) */
        if (member(sd, m)[1] != (uint8_t)want) fprintf(stderr, "[BOT] could not reach %s: picking %s\n", mvc2_char_name(want), mvc2_char_name(member(sd, m)[1]));
        s_pk_last = MVC2_IN_LK; s_pk_hold = 3; s_pk_wait = 30 + (int)(pk_rnd() % 30); *in = s_pk_last; return 1;
    }
    cell = grid_cell(want); row = cell / 8; col = cell % 8;
    {   /* the cursor's cell (it reads 0,0 until the cursor first moves: then one step anywhere sets it) */
        int r = GP(SEL_ROW + (uint32_t)sd)[0], c = GP(SEL_COL + (uint32_t)sd)[0];
        if (r >= 8 || c >= 8 || GP(SEL_GRID)[r * 8 + c] != member(sd, m)[1]) s_pk_last = MVC2_IN_RIGHT;
        else s_pk_last = c < col ? MVC2_IN_RIGHT : c > col ? MVC2_IN_LEFT : r < row ? MVC2_IN_DOWN : r > row ? MVC2_IN_UP : MVC2_IN_RIGHT;
    }
    s_pk_hold = 2; s_pk_wait = 8; *in = s_pk_last; s_pk_still++;
    return 1;
}

int mvc2_bot_on(void) { return s_on; }

void mvc2_bot_status(char *out, size_t n)
{
    if (!s_on) snprintf(out, n, "bot off (F10)");
    else if (s_side < 0) snprintf(out, n, "bot on, level %d: waiting for a match", s_level);
    else snprintf(out, n, "bot P%d level %d: %s", s_side + 1, s_level, s_status);
}

void mvc2_bot_toggle(void)
{
    s_on = !s_on;
    s_side = -1;
}

void mvc2_bot_init(void)
{
    if (getenv("MVC2_BOT_EXP")) s_exp = atoi(getenv("MVC2_BOT_EXP"));
    const char *v;
    if ((v = getenv("MVC2_BOT")) != NULL && atoi(v)) s_on = 1;
    if ((v = getenv("MVC2_BOT_LEVEL")) != NULL) { s_level = atoi(v); if (s_level < 1) s_level = 1; if (s_level > 10) s_level = 10; }
    if ((v = getenv("MVC2_BOT_SIDE")) != NULL) s_side_want = atoi(v) ? 1 : 0;
    if ((v = getenv("MVC2_BOT_LOG")) != NULL) s_log = fopen(v, "w");
    if ((v = getenv("MVC2_BOT_SEED")) != NULL) s_seed = (uint32_t)strtoul(v, NULL, 10);
    else if (getenv("MVC2_BOT_KEY")) s_seed = GetTickCount();   /* a server's bot: not the same choices every match */
    ln_load();
    if ((v = getenv("MVC2_BOT_TEAM")) != NULL) team_parse(v);
    if ((v = getenv("MVC2_GAME_DIFFICULTY")) != NULL) {
        s_difficulty = !strcmp(v, "max") ? 7 : atoi(v);
        if (s_difficulty < 0) s_difficulty = 0;
        if (s_difficulty > 7) s_difficulty = 7;
    }
    if ((v = getenv("MVC2_BOT_TEAMSEED")) != NULL) s_team_seed = (uint32_t)strtoul(v, NULL, 10);
}
