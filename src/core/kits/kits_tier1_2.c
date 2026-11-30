/* src/core/kits/kits_tier1_2.c — Complete 1:1 Pure-C23 Port of All 39 Tier 1 & Tier 2 Operator Kits
 *
 * Tier 1 (20 operators): chess_char_1_01..chess_char_1_20 (including hidden 1_15 pithst & 1_16 tinman)
 * Tier 2 (19 operators): chess_char_2_01..chess_char_2_19
 *
 * Zero-per-tick-malloc, thread-safe (all state lives in ShKitRuntime / ShOpKitState),
 * deterministic IEEE-754 implementation using sh_kits_shared.h APIs. */

#include "stronghold/sh_kits_shared.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* =========================================================================
 * Shared File-Local Helpers (Zero Malloc, Thread-Safe)
 * ========================================================================= */

static inline bool k_valid(const ShBattle *b, int32_t slot) {
    return b != NULL && slot >= 0 && slot < b->unit_count;
}

static inline ShAttackProfile *k_prof_mut(ShBattle *b, ShUnit *u) {
    if (!b || !u || u->ally_idx < 0 || !b->ally_ranges) return NULL;
    return &b->ally_ranges[u->ally_idx].profile;
}

static inline ShUnitBase *k_base_mut(ShBattle *b, ShUnit *u) {
    if (!b || !u || u->ally_idx < 0 || !b->ally_ranges) return NULL;
    return &b->ally_ranges[u->ally_idx].base;
}

static inline double k_unit_bat(const ShBattle *b, const ShUnit *u) {
    const ShUnitBase *base = sh_unit_base_ro(b, u);
    return (base && base->bat > 0.0) ? base->bat : 1.0;
}

static inline double k_hp_ratio(const ShBattle *b, ShUnit *u) {
    if (!b || !u) return 1.0;
    const ShUnitStats *s = sh_unit_stats_fast(b, u);
    return s->max_hp > 0.0 ? (u->hp / s->max_hp) : 1.0;
}

static uint32_t k_on(ShOpKitCtx *ctx, ShHookEvent ev, ShHookFn fn, int32_t prio) {
    if (!ctx || !ctx->bus || !ctx->rt || !ctx->u || !ctx->st) return 0u;
    uint32_t h = sh_hooks_on(ctx->bus, ev, fn, ctx->st, prio, ctx->u->slot, false);
    ShAllyKitData *ad = sh_kit_ally_data(ctx->rt, ctx->u->slot);
    if (ad && ad->hook_count < SH_OPKIT_MAX_HOOKS && h != 0u) {
        ad->hook_handles[ad->hook_count++] = h;
    }
    return h;
}

static inline double k_sp_cost(const ShUnit *u, double def) {
    double v = sh_kit_bb(u, "sp_cost", def);
    return v > 0.0 ? v : def;
}

static inline double k_init_sp(const ShUnit *u, double def) {
    return sh_kit_bb(u, "init_sp", def);
}

static inline double k_dur(const ShUnit *u, double def) {
    double v = sh_kit_bb(u, "duration", def);
    return v > 0.0 ? v : def;
}

static inline bool k_is_skill(const ShOpKitCtx *ctx, const char *id) {
    return ctx && ctx->skill_id && id && strcmp(ctx->skill_id, id) == 0;
}

static inline bool k_is_default(const ShOpKitCtx *ctx, const char *def_id) {
    if (!ctx || !ctx->skill_id || !ctx->skill_id[0]) return true;
    return def_id && strcmp(ctx->skill_id, def_id) == 0;
}

static void k_set_skill_range(ShSkillRuntime *sk, const int32_t *rc, int32_t cnt) {
    if (!sk || !rc || cnt <= 0) return;
    int32_t n = cnt > SH_MAX_RANGE_CELLS ? SH_MAX_RANGE_CELLS : cnt;
    sk->has_range_override = true;
    sk->range_override_count = n;
    for (int32_t i = 0; i < n * 2; i++) {
        sk->range_override_rc[i] = (int8_t)rc[i];
    }
}

typedef struct K12RangeBk {
    bool active;
    const ShBattle *battle;
    int32_t unit_slot;
    int32_t unit_id;
    int32_t last_tick;
    int8_t rel_range_rc[SH_MAX_RANGE_CELLS * 2];
    int16_t rel_range_count;
} K12RangeBk;

#define K12_RANGE_BK_CAP 32
static K12RangeBk g_k12_range_bk[K12_RANGE_BK_CAP];

static void k12_range_push(ShBattle *b, ShUnit *u, const int32_t *rc, int32_t cnt) {
    if (!b || !u || !rc || cnt <= 0 || u->ally_idx < 0 || !b->ally_ranges) return;
    ShAllyRange *ar = &b->ally_ranges[u->ally_idx];
    K12RangeBk *bk = NULL;
    int32_t free_idx = -1;
    for (int32_t i = 0; i < K12_RANGE_BK_CAP; i++) {
        K12RangeBk *e = &g_k12_range_bk[i];
        if (e->active) {
            bool stale = (e->battle != b) || (b->tick_count < e->last_tick) ||
                         (e->unit_slot == u->slot && e->unit_id != u->id);
            if (stale && e->battle == b && e->unit_slot == u->slot) {
                e->active = false;
                if (free_idx < 0) free_idx = i;
                continue;
            }
            if (!stale && e->battle == b && e->unit_slot == u->slot && e->unit_id == u->id) {
                bk = e;
                break;
            }
        } else if (free_idx < 0) {
            free_idx = i;
        }
    }
    if (!bk) {
        int32_t idx = free_idx >= 0 ? free_idx : (u->slot % K12_RANGE_BK_CAP);
        bk = &g_k12_range_bk[idx];
        bk->active = true;
        bk->battle = b;
        bk->unit_slot = u->slot;
        bk->unit_id = u->id;
        bk->last_tick = b->tick_count;
        bk->rel_range_count = ar->rel_range_count;
        memcpy(bk->rel_range_rc, ar->rel_range_rc, sizeof(bk->rel_range_rc));
    } else {
        bk->last_tick = b->tick_count;
    }
    int32_t n = cnt > SH_MAX_RANGE_CELLS ? SH_MAX_RANGE_CELLS : cnt;
    ar->rel_range_count = (int16_t)n;
    for (int32_t i = 0; i < n * 2; i++) ar->rel_range_rc[i] = (int8_t)rc[i];
    sh_unit_refresh_range(b, u);
}

static void k12_range_pop(ShBattle *b, ShUnit *u) {
    if (!b || !u || u->ally_idx < 0 || !b->ally_ranges) return;
    for (int32_t i = 0; i < K12_RANGE_BK_CAP; i++) {
        K12RangeBk *e = &g_k12_range_bk[i];
        if (e->active && e->battle == b && e->unit_slot == u->slot &&
            e->unit_id == u->id && b->tick_count >= e->last_tick) {
            ShAllyRange *ar = &b->ally_ranges[u->ally_idx];
            ar->rel_range_count = e->rel_range_count;
            memcpy(ar->rel_range_rc, e->rel_range_rc, sizeof(ar->rel_range_rc));
            e->active = false;
            sh_unit_refresh_range(b, u);
            return;
        }
    }
}

static void k_release_blocked(ShBattle *b, ShUnit *u) {
    if (!b || !u) return;
    if (u->blocking_count > 0) {
        b->block_zone_dirty = true;
        b->block_gen++;
    }
    if (u->ally_idx >= 0 && b->ally_ranges) {
        int16_t *blk = b->ally_ranges[u->ally_idx].blocking;
        while (u->blocking_count > 0) {
            int32_t eslot = blk[--u->blocking_count];
            if (k_valid(b, eslot) && b->units[eslot].blocked_by == u->slot) {
                b->units[eslot].blocked_by = -1;
            }
        }
    } else {
        u->blocking_count = 0;
    }
    u->block_used = 0;
}

/* Activate-on-deploy helper: casts skill once per deploy_seq (used by Utage S2, Wild Mane S1, Gravel S1/S2). */
static void k_try_deploy_cast(ShBattle *b, ShUnit *u, ShOpKitState *st) {
    if (!b || !u || !st || !sh_kit_unit_up(u)) return;
    ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
    if (!rt) return;
    ShSkillRuntime *sk = sh_kit_skill_rt(rt, u->slot);
    if (!sk || sk->active) return;
    if (st->i[15] == u->deploy_seq) return;
    st->i[15] = u->deploy_seq;
    sk->charges = 1;
    sh_skill_rt_cast(sk, b, u);
}

static void k_on_deploy_autocast(ShBattle *b, ShHookCtx *hc, void *ud) {
    ShOpKitState *st = (ShOpKitState *)ud;
    if (!b || !st || !k_valid(b, st->unit_slot)) return;
    if (hc && hc->unit_slot >= 0 && hc->unit_slot != st->unit_slot) return;
    k_try_deploy_cast(b, &b->units[st->unit_slot], st);
}

/* Highest-max-HP ally in unit's current range (tiebreak: lower deploy_seq). */
static int32_t k_highest_hp_ally_in_range(const ShBattle *b, int32_t unit_slot, bool exclude_self, bool healable_only) {
    int32_t allies[SH_MAX_ALLIES];
    int32_t n = sh_kit_allies_in_range(b, unit_slot, NULL, 0, exclude_self, false, allies, SH_MAX_ALLIES);
    int32_t best = -1;
    double best_hp = -1.0;
    int32_t best_seq = INT32_MAX;
    for (int32_t i = 0; i < n; i++) {
        const ShUnit *a = &b->units[allies[i]];
        const ShUnitStats *as = sh_unit_stats_fast(b, (ShUnit *)a);
        if (healable_only && (as->flags & (SH_FLAG_NO_HEAL | SH_FLAG_HEAL_FREE))) continue;
        if (as->max_hp > best_hp + 1e-9 || (fabs(as->max_hp - best_hp) <= 1e-9 && a->deploy_seq < best_seq)) {
            best_hp = as->max_hp;
            best_seq = a->deploy_seq;
            best = allies[i];
        }
    }
    return best;
}

/* =========================================================================
 * TIER 1 OPERATORS (20 Kits: chess_char_1_01 .. chess_char_1_20)
 * ========================================================================= */

/* -------------------------------------------------------------------------
 * 1_01 隐现 (char_498_inside) — Ammo skill + delayed self/ally ammo boost
 * ------------------------------------------------------------------------- */
static void inside_s2_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *ud) {
    ShOpKitState *st = (ShOpKitState *)ud;
    ShAttackProfile *p = k_prof_mut(b, u);
    if (p && st) {
        st->i[0] = (int32_t)p->priority;
        p->priority = SH_PRIO_RANGED;
    }
    if (sk && st && st->i[4] > 0) {
        sk->ammo_max = st->i[4];
        sk->ammo_left = st->i[4];
    }
    double dur = sh_kit_talent_bb(u, 0, "duration", 20.0);
    int32_t self_ammo = (int32_t)floor(sh_kit_talent_bb(u, 0, "self_ammo", 2.0));
    if (sk && sk->active && sk->kind == SH_SK_AMMO && self_ammo > 0 && sh_kit_unit_up(u) && b->time - u->deployed_at + 1e-9 >= dur) {
        sk->ammo_left += self_ammo;
    }
}

static void inside_s2_end(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, ShSkillEndReason reason, void *ud) {
    (void)reason;
    ShOpKitState *st = (ShOpKitState *)ud;
    if (sk && st && st->i[4] > 0) sk->ammo_max = st->i[4];
    ShAttackProfile *p = k_prof_mut(b, u);
    if (p && st) p->priority = (uint8_t)st->i[0];
}

static void inside_s1_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *ud) {
    ShOpKitState *st = (ShOpKitState *)ud;
    if (sk && st && st->i[4] > 0) {
        sk->ammo_max = st->i[4];
        sk->ammo_left = st->i[4];
    }
    double dur = sh_kit_talent_bb(u, 0, "duration", 20.0);
    int32_t self_ammo = (int32_t)floor(sh_kit_talent_bb(u, 0, "self_ammo", 2.0));
    if (sk && sk->active && sk->kind == SH_SK_AMMO && self_ammo > 0 && sh_kit_unit_up(u) && b->time - u->deployed_at + 1e-9 >= dur) {
        sk->ammo_left += self_ammo;
    }
}

static void inside_tick(ShBattle *b, ShHookCtx *hc, void *ud) {
    (void)hc;
    ShOpKitState *st = (ShOpKitState *)ud;
    if (!b || !st || !k_valid(b, st->unit_slot)) return;
    ShUnit *u = &b->units[st->unit_slot];
    if (!sh_kit_unit_up(u)) return;
    double ally_ammo = st->f[1];
    if (!(ally_ammo > 0.0)) return;
    if (st->i[1] == u->deploy_seq) return; /* already granted on this deploy */
    double dur = st->f[0];
    if (b->time - u->deployed_at + 1e-9 < dur) return;
    st->i[1] = u->deploy_seq;

    /* Pick a random other ammo-skill ally operator of same player */
    ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
    if (!rt) return;
    int32_t pool[SH_MAX_ALLIES];
    int32_t pn = 0;
    for (int32_t i = 0; i < b->ally_count; i++) {
        int32_t s = b->ally_slots[i];
        if (s == u->slot) continue;
        const ShUnit *a = &b->units[s];
        if (!a->alive || a->kind != SH_KIND_OP || a->player_idx != u->player_idx) continue;
        ShSkillRuntime *ask = sh_kit_skill_rt(rt, s);
        if (ask && ask->kind == SH_SK_AMMO) pool[pn++] = s;
    }
    int32_t pick = sh_kit_pick_random_target(b, pool, pn);
    if (pick >= 0) {
        st->i[2] = pick;
        st->i[3] = b->units[pick].id;
    }
}

static void inside_skill_start_hook(ShBattle *b, ShHookCtx *hc, void *ud) {
    ShOpKitState *st = (ShOpKitState *)ud;
    if (!b || !hc || !st || !k_valid(b, st->unit_slot)) return;
    int32_t bonus = (int32_t)floor(st->f[1]);
    if (bonus <= 0 || st->i[2] < 0 || hc->unit_slot != st->i[2]) return;
    ShUnit *u = &b->units[st->unit_slot];
    if (!sh_kit_unit_up(u) || st->i[1] != u->deploy_seq) return;
    if (!k_valid(b, st->i[2]) || b->units[st->i[2]].id != st->i[3]) return;
    ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
    if (!rt) return;
    ShSkillRuntime *ask = sh_kit_skill_rt(rt, st->i[2]);
    if (ask && ask->active && ask->kind == SH_SK_AMMO) {
        ask->ammo_left += bonus;
    }
}

static bool kit_1_01_inside(ShBattle *b, ShUnit *u, ShOpKitCtx *ctx) {
    ShOpKitState *st = ctx->st;
    st->f[0] = sh_kit_talent_bb(u, 0, "duration", 20.0);
    st->f[1] = sh_kit_talent_bb(u, 0, "ally_ammo", 0.0);
    st->i[1] = -1;
    st->i[2] = -1;
    st->i[3] = -1;

    if (k_is_skill(ctx, "skchr_inside_1")) {
        ShKitBuffSpec bs;
        memset(&bs, 0, sizeof(bs));
        bs.atk_scale_mul = sh_kit_bb(u, "attack@atk_scale", 1.85);
        int32_t ammo = (int32_t)floor(sh_kit_bb(u, "attack@trigger_time", 4.0));
        if (ammo < 1) ammo = 1;
        st->i[4] = ammo;
        sh_kit_setup_skill_ammo(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_ATTACK,
                                k_sp_cost(u, 14.0), k_init_sp(u, 0.0), ammo,
                                &bs, inside_s1_start, NULL, NULL, st);
    } else {
        ShKitBuffSpec bs;
        memset(&bs, 0, sizeof(bs));
        bs.atk_pct = sh_kit_bb(u, "atk", 0.8);
        bs.bat_pct = sh_kit_bat_mod(sh_kit_bb(u, "base_attack_time", -0.3), k_unit_bat(b, u), false);
        bs.taunt = -1.0;
        int32_t ammo = (int32_t)floor(sh_kit_bb(u, "attack@trigger_time", 14.0));
        if (ammo < 1) ammo = 1;
        st->i[4] = ammo;
        ShSkillRuntime *sk = sh_kit_setup_skill_ammo(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_TIME,
                                k_sp_cost(u, 24.0), k_init_sp(u, 8.0), ammo,
                                &bs, inside_s2_start, inside_s2_end, NULL, st);
        if (sk) sk->manual = true;
    }
    if (st->f[1] > 0.0) {
        k_on(ctx, SH_HOOK_TICK, inside_tick, 0);
        k_on(ctx, SH_HOOK_SKILL_START, inside_skill_start_hook, 0);
    }
    return true;
}

/* -------------------------------------------------------------------------
 * 1_02 角峰 (char_199_yak) — HP/DEF/RES duration buff + flat RES talent
 * ------------------------------------------------------------------------- */
static bool kit_1_02_yak(ShBattle *b, ShUnit *u, ShOpKitCtx *ctx) {
    ShKitBuffSpec sb;
    memset(&sb, 0, sizeof(sb));
    if (k_is_skill(ctx, "skchr_yak_1")) {
        sb.hp_pct = sh_kit_bb(u, "max_hp", 0.3);
        sb.hp_regen = sh_kit_bb(u, "hp_recovery_per_sec", 25.0);
        sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_TAKE_DAMAGE, SH_SP_TIME,
                                    k_sp_cost(u, 42.0), k_init_sp(u, 5.0), k_dur(u, 27.0),
                                    &sb, NULL, NULL, NULL, ctx->st);
    } else {
        sb.hp_pct = sh_kit_bb(u, "max_hp", 0.3);
        sb.def_pct = sh_kit_bb(u, "def", 0.1);
        sb.res_mul = 1.0 + sh_kit_bb(u, "magic_resistance", 0.6);
        sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_TAKE_DAMAGE, SH_SP_TIME,
                                    k_sp_cost(u, 47.0), k_init_sp(u, 0.0), k_dur(u, 27.0),
                                    &sb, NULL, NULL, NULL, ctx->st);
    }
    double t_res = sh_kit_talent_bb(u, 0, "magic_resistance", 7.0);
    if (t_res != 0.0) {
        ShKitBuffSpec tb;
        memset(&tb, 0, sizeof(tb));
        tb.res_flat = t_res;
        tb.persist = true;
        sh_kit_add_buff(b, u->slot, u->slot, "talent:yak", &tb);
    }
    return true;
}

/* -------------------------------------------------------------------------
 * 1_03 惊蛰 (char_306_leizi) — Chain caster no-falloff S2 + unblocked bonus
 * ------------------------------------------------------------------------- */
static void leizi_on_hit(ShBattle *b, ShHookCtx *hc, void *ud) {
    ShOpKitState *st = (ShOpKitState *)ud;
    if (!b || !hc || !st || hc->source_slot != st->unit_slot || !k_valid(b, hc->target_slot)) return;
    ShUnit *e = &b->units[hc->target_slot];
    if (e->side != SH_SIDE_ENEMY) return;
    double scale = st->f[0];
    if (scale != 1.0 && e->blocked_by < 0) {
        hc->amount *= scale;
    }
}

static void leizi_on_damaged(ShBattle *b, ShHookCtx *hc, void *ud) {
    ShOpKitState *st = (ShOpKitState *)ud;
    if (!b || !hc || !st || st->i[0]) return;
    if (hc->source_slot != st->unit_slot || !k_valid(b, hc->target_slot)) return;
    ShUnit *e = &b->units[hc->target_slot];
    if (e->side != SH_SIDE_ENEMY) return;
    ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
    bool no_falloff = (st->i[1] == 0) && rt && sh_kit_skill_active(rt, st->unit_slot);
    double bmul = no_falloff ? 1.0 : (st->f[2] > 0.0 ? st->f[2] : 0.85);
    int32_t max_t = st->i[2] > 1 ? st->i[2] : 3;
    double slug = st->f[1];
    ShUnit *u = &b->units[st->unit_slot];
    const ShUnitStats *us = sh_unit_stats_fast(b, u);

    if (slug > 0.0 && e->alive) {
        sh_kit_apply_status(b, hc->target_slot, st->unit_slot, SH_STATUS_SLUGGISH, slug, 0.0);
    }

    /* Apply chain bounces ONLY to secondary targets (primary was already hit by attack) */
    st->i[0] = 1;
    bool visited[SH_MAX_UNITS];
    memset(visited, 0, sizeof(visited));
    visited[hc->target_slot] = true;
    double prev_x = e->x;
    double prev_y = e->y;
    double hop_amt = us->atk;

    for (int32_t k = 1; k < max_t; k++) {
        int32_t best = -1;
        double best_dist = INFINITY;
        for (int32_t i = 0; i < b->enemy_count; i++) {
            int32_t es = b->enemy_slots[i];
            if (visited[es]) continue;
            const ShUnit *cand = &b->units[es];
            if (!sh_kit_can_target_enemy(b, u, cand, true, false, false)) continue;
            double d = sh_hypot_fast(cand->x - prev_x, cand->y - prev_y);
            if (d > SH_CHAIN_RADIUS + 1e-9) continue;
            if (best < 0 || d < best_dist - 1e-9 ||
                (fabs(d - best_dist) <= 1e-9 && cand->spawn_seq < b->units[best].spawn_seq)) {
                best_dist = d;
                best = es;
            }
        }
        if (best < 0) break;
        visited[best] = true;
        hop_amt *= bmul;
        ShKitDmgOpts o;
        sh_kit_dmg_opts_default(&o, SH_DMG_ARTS, 0.0);
        o.flat_amount = hop_amt;
        o.is_attack = true;
        sh_kit_deal_damage(b, st->unit_slot, best, &o);
        if (slug > 0.0 && b->units[best].alive) {
            sh_kit_apply_status(b, best, st->unit_slot, SH_STATUS_SLUGGISH, slug, 0.0);
        }
        prev_x = b->units[best].x;
        prev_y = b->units[best].y;
    }
    st->i[0] = 0;
}

static bool kit_1_03_leizi(ShBattle *b, ShUnit *u, ShOpKitCtx *ctx) {
    (void)b;
    ShOpKitState *st = ctx->st;
    bool cha_x = (ctx->golden && ctx->module_id != NULL);
    st->f[0] = sh_kit_talent_bb(u, 0, "atk_scale", 1.13);
    st->f[1] = sh_kit_trait_bb(u, "attack@sluggish", cha_x ? 0.8 : 0.5);
    st->f[2] = cha_x ? 0.90 : 0.85;
    st->i[2] = (int32_t)floor(sh_kit_trait_bb(u, "attack@max_target", cha_x ? 4.0 : 3.0));
    st->i[1] = k_is_skill(ctx, "skcom_atk_up[3]") ? 1 : 0;

    ShKitBuffSpec sb;
    memset(&sb, 0, sizeof(sb));
    if (st->i[1]) {
        sb.atk_pct = sh_kit_bb(u, "atk", 0.45);
        sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_TIME,
                                    k_sp_cost(u, 37.0), k_init_sp(u, 5.0), k_dur(u, 30.0),
                                    &sb, NULL, NULL, NULL, st);
    } else {
        sb.atk_pct = sh_kit_bb(u, "atk", 0.8);
        sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_TIME,
                                    k_sp_cost(u, 80.0), k_init_sp(u, 43.0), k_dur(u, 31.0),
                                    &sb, NULL, NULL, NULL, st);
    }
    if (st->f[0] != 1.0) k_on(ctx, SH_HOOK_HIT, leizi_on_hit, 0);
    k_on(ctx, SH_HOOK_DAMAGED, leizi_on_damaged, 0);
    return true;
}

/* -------------------------------------------------------------------------
 * 1_04 深巡 (char_4137_udflow) — Pierce sluggish S2 + arts DoT + SPT-X reveal
 * ------------------------------------------------------------------------- */
static const int32_t k_udflow_s2_grid[8] = { 0, 0,  0, 1,  0, 2,  0, 3 };

static void udflow_s2_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *ud) {
    (void)sk;
    ShOpKitState *st = (ShOpKitState *)ud;
    k12_range_push(b, u, k_udflow_s2_grid, 4);
    ShAttackProfile *p = k_prof_mut(b, u);
    if (p && st) {
        st->i[0] = p->max_targets;
        int32_t mt = (int32_t)floor(sh_kit_bb(u, "attack@max_target", 3.0));
        p->max_targets = mt > 1 ? mt : 1;
    }
}

static void udflow_s2_end(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, ShSkillEndReason reason, void *ud) {
    (void)sk; (void)reason;
    ShOpKitState *st = (ShOpKitState *)ud;
    k12_range_pop(b, u);
    ShAttackProfile *p = k_prof_mut(b, u);
    if (p && st && st->i[0] > 0) p->max_targets = st->i[0];
}

static void udflow_on_damaged(ShBattle *b, ShHookCtx *hc, void *ud) {
    ShOpKitState *st = (ShOpKitState *)ud;
    if (!b || !hc || !st || st->i[1]) return;
    if (hc->source_slot != st->unit_slot || !k_valid(b, hc->target_slot)) return;
    ShUnit *e = &b->units[hc->target_slot];
    if (e->side != SH_SIDE_ENEMY || !e->alive) return;
    ShUnit *u = &b->units[st->unit_slot];
    ShKitRuntime *rt = sh_kit_runtime_for_battle(b);

    /* S2 on-hit sluggish */
    if (st->i[8] == 0 && rt && sh_kit_skill_active(rt, st->unit_slot)) {
        double slug = sh_kit_bb(u, "attack@sluggish", 1.0);
        if (slug > 0.0) sh_kit_apply_status(b, hc->target_slot, st->unit_slot, SH_STATUS_SLUGGISH, slug, 0.0);
    }

    /* Talent 0: refresh/register arts DoT in st->i[2..7], st->f[2..7] (rem), st->f[8..13] (acc) */
    double dur = st->f[14];
    double dmg = st->f[0];
    if (!(dur > 0.0) || !(dmg > 0.0)) return;
    int32_t slot_idx = -1;
    for (int32_t k = 0; k < 6; k++) {
        if (st->i[2 + k] == hc->target_slot) { slot_idx = k; break; }
        if (slot_idx < 0 && (st->i[2 + k] < 0 || st->f[2 + k] <= 0.0)) slot_idx = k;
    }
    if (slot_idx >= 0) {
        bool is_new = (st->i[2 + slot_idx] != hc->target_slot || st->f[2 + slot_idx] <= 0.0);
        st->i[2 + slot_idx] = hc->target_slot;
        st->f[2 + slot_idx] = dur;
        if (is_new) st->f[8 + slot_idx] = 0.0;
    }
}

static void udflow_tick(ShBattle *b, ShHookCtx *hc, void *ud) {
    ShOpKitState *st = (ShOpKitState *)ud;
    if (!b || !st || !(st->f[0] > 0.0)) return;
    double dt = (hc && hc->dt > 0.0) ? hc->dt : SH_TICK;
    double iv = st->f[15] > 0.0 ? st->f[15] : 1.0;
    for (int32_t k = 0; k < 6; k++) {
        int32_t eslot = st->i[2 + k];
        if (eslot < 0 || st->f[2 + k] <= 0.0) continue;
        if (!k_valid(b, eslot) || !b->units[eslot].alive) {
            st->i[2 + k] = -1;
            st->f[2 + k] = 0.0;
            continue;
        }
        st->f[2 + k] -= dt;
        st->f[8 + k] += dt;
        if (st->f[8 + k] + 1e-9 >= iv) {
            st->f[8 + k] -= iv;
            ShKitDmgOpts o;
            sh_kit_dmg_opts_default(&o, SH_DMG_ARTS, 0.0);
            o.flat_amount = st->f[0];
            o.bypass_dodge = true;
            o.is_dot = true;
            st->i[1] = 1;
            sh_kit_deal_damage(b, st->unit_slot, eslot, &o);
            st->i[1] = 0;
        }
        if (st->f[2 + k] <= 0.0) st->i[2 + k] = -1;
    }
}

static bool kit_1_04_udflow(ShBattle *b, ShUnit *u, ShOpKitCtx *ctx) {
    (void)b;
    ShOpKitState *st = ctx->st;
    for (int32_t k = 0; k < 6; k++) { st->i[2 + k] = -1; st->f[2 + k] = 0.0; st->f[8 + k] = 0.0; }
    st->f[0] = sh_kit_talent_bb(u, 0, "damage", 50.0);
    st->f[1] = sh_kit_talent_bb(u, 0, "damage_seamonster", st->f[0] * 2.0);
    st->f[14] = sh_kit_talent_bb(u, 0, "duration", 3.0);
    st->f[15] = sh_kit_talent_bb(u, 0, "interval", 1.0);
    st->i[8] = k_is_skill(ctx, "skchr_udflow_1") ? 1 : 0;

    ShKitBuffSpec sb;
    memset(&sb, 0, sizeof(sb));
    if (st->i[8]) {
        sb.atk_pct = sh_kit_bb(u, "atk", 0.32);
        sb.def_pct = sh_kit_bb(u, "def", 0.32);
        sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_TAKE_DAMAGE, SH_SP_TIME,
                                    k_sp_cost(u, 37.0), k_init_sp(u, 5.0), k_dur(u, 30.0),
                                    &sb, NULL, NULL, NULL, st);
    } else {
        sb.atk_pct = sh_kit_bb(u, "atk", 0.3);
        sb.aspd = sh_kit_bb(u, "attack_speed", 25.0);
        ShSkillRuntime *sk = sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_ACTIVE_RANGE, SH_SP_TIME,
                                                         k_sp_cost(u, 39.0), k_init_sp(u, 21.0), k_dur(u, 15.0),
                                                         &sb, udflow_s2_start, udflow_s2_end, NULL, st);
        k_set_skill_range(sk, k_udflow_s2_grid, 4);
    }
    k_on(ctx, SH_HOOK_DAMAGED, udflow_on_damaged, 0);
    k_on(ctx, SH_HOOK_TICK, udflow_tick, 0);
    if (ctx->golden && ctx->module_id != NULL) {
        sh_kit_register_reveal_aura(ctx->rt, u->slot, 0.2);
    }
    return true;
}

/* -------------------------------------------------------------------------
 * 1_05 红豆 (char_290_vigna) — ATK/BAT S2 + crit proc talent + CHG-Y low-HP
 * ------------------------------------------------------------------------- */
static void vigna_before_attack(ShBattle *b, ShHookCtx *hc, void *ud) {
    ShOpKitState *st = (ShOpKitState *)ud;
    if (!b || !hc || !st || hc->source_slot != st->unit_slot) return;
    ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
    bool active = rt && sh_kit_skill_active(rt, st->unit_slot);
    double p = active ? st->f[1] : st->f[0];
    if (p > 0.0 && sh_rng_chance(&b->rng, p)) {
        ShKitBuffSpec bs;
        memset(&bs, 0, sizeof(bs));
        bs.atk_pct = st->f[2];
        sh_kit_add_timed_buff(b, st->unit_slot, st->unit_slot, "vigna:proc", 0.1, &bs);
        st->i[0] = 1;
    }
}

static void vigna_on_attack(ShBattle *b, ShHookCtx *hc, void *ud) {
    ShOpKitState *st = (ShOpKitState *)ud;
    if (!b || !hc || !st || hc->source_slot != st->unit_slot) return;
    if (st->i[0]) {
        sh_kit_remove_buff_tag(b, st->unit_slot, "vigna:proc");
        st->i[0] = 0;
    }
}

static void vigna_on_hit(ShBattle *b, ShHookCtx *hc, void *ud) {
    ShOpKitState *st = (ShOpKitState *)ud;
    if (!b || !hc || !st || hc->source_slot != st->unit_slot || !k_valid(b, hc->target_slot)) return;
    ShUnit *e = &b->units[hc->target_slot];
    if (e->side != SH_SIDE_ENEMY) return;
    /* If direct sh_kit_deal_damage bypassed beforeAttack, roll crit proc here */
    if (!st->i[0]) {
        ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
        bool active = rt && sh_kit_skill_active(rt, st->unit_slot);
        double p = active ? st->f[1] : st->f[0];
        if (p > 0.0 && sh_rng_chance(&b->rng, p)) {
            hc->amount *= (1.0 + st->f[2]);
        }
    }
    /* Elite module CHG-Y: vs enemies below hp_ratio HP, ATK * atk_scale */
    if (st->f[3] > 0.0 && st->f[4] != 1.0 && k_hp_ratio(b, e) < st->f[3]) {
        hc->amount *= st->f[4];
    }
}

static bool kit_1_05_vigna(ShBattle *b, ShUnit *u, ShOpKitCtx *ctx) {
    ShOpKitState *st = ctx->st;
    st->f[0] = sh_kit_talent_bb(u, 0, "prob1", 0.1);
    st->f[1] = sh_kit_talent_bb(u, 0, "prob2", 0.3);
    st->f[2] = sh_kit_talent_bb(u, 0, "atk", 0.6);
    st->f[3] = sh_kit_trait_bb(u, "hp_ratio", 0.0);
    st->f[4] = sh_kit_trait_bb(u, "atk_scale", 1.0);

    ShKitBuffSpec sb;
    memset(&sb, 0, sizeof(sb));
    if (k_is_skill(ctx, "skchr_vigna_1")) {
        sb.atk_pct = sh_kit_bb(u, "atk", 0.35);
        sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_TIME,
                                    k_sp_cost(u, 37.0), k_init_sp(u, 0.0), k_dur(u, 25.0),
                                    &sb, NULL, NULL, NULL, st);
    } else {
        sb.atk_pct = sh_kit_bb(u, "atk", 1.2);
        sb.bat_pct = sh_kit_bat_mod(sh_kit_bb(u, "base_attack_time", 0.5), k_unit_bat(b, u), false);
        sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_TIME,
                                    k_sp_cost(u, 32.0), k_init_sp(u, 0.0), k_dur(u, 22.0),
                                    &sb, NULL, NULL, NULL, st);
    }
    k_on(ctx, SH_HOOK_BEFORE_ATTACK, vigna_before_attack, 0);
    k_on(ctx, SH_HOOK_ATTACK, vigna_on_attack, 0);
    k_on(ctx, SH_HOOK_HIT, vigna_on_hit, 0);

    double dp_kill = sh_kit_trait_bb(u, "cost", 1.0);
    if (dp_kill > 0.0) {
        ShTraitModSpec tm;
        memset(&tm, 0, sizeof(tm));
        tm.kind = SH_TRAIT_MOD_DP_ON_KILL;
        tm.value = dp_kill;
        sh_kit_install_trait_mod(ctx->rt, u->slot, &tm);
    }
    return true;
}

/* -------------------------------------------------------------------------
 * 1_06 刺玫 (char_494_vendla) — Protege taunt/counter + heal boost talent
 * ------------------------------------------------------------------------- */
static void vendla_s2_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *ud) {
    ShOpKitState *st = (ShOpKitState *)ud;
    int32_t p = k_highest_hp_ally_in_range(b, u->slot, false, false);
    st->i[0] = p;
    st->i[1] = (p >= 0) ? b->units[p].id : -1;
    if (p < 0) return;
    ShKitBuffSpec tb;
    memset(&tb, 0, sizeof(tb));
    tb.taunt = sh_kit_bb(u, "taunt_level", 1.0);
    tb.visible = true;
    sh_kit_add_timed_buff(b, p, u->slot, "vendla:taunt", sk->duration + 0.1, &tb);
}

static void vendla_s2_end(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, ShSkillEndReason reason, void *ud) {
    (void)sk; (void)u; (void)reason;
    ShOpKitState *st = (ShOpKitState *)ud;
    if (st->i[0] >= 0 && k_valid(b, st->i[0]) && b->units[st->i[0]].id == st->i[1]) {
        sh_kit_remove_buff_tag(b, st->i[0], "vendla:taunt");
    }
    st->i[0] = -1;
    st->i[1] = -1;
}

static void vendla_on_damaged(ShBattle *b, ShHookCtx *hc, void *ud) {
    ShOpKitState *st = (ShOpKitState *)ud;
    if (!b || !hc || !st || st->i[2] || !k_valid(b, st->unit_slot)) return;
    ShUnit *u = &b->units[st->unit_slot];
    if (!sh_kit_unit_up(u)) return;
    ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
    double trait_scale = st->f[1];

    /* Counter when protege is injured by an enemy while S2 active */
    if (st->i[0] >= 0 && hc->target_slot == st->i[0] && k_valid(b, hc->source_slot) &&
        b->units[hc->source_slot].side == SH_SIDE_ENEMY && b->units[hc->source_slot].alive &&
        rt && sh_kit_skill_active(rt, u->slot) && b->units[st->i[0]].id == st->i[1] &&
        sh_kit_unit_up(&b->units[st->i[0]])) {
        double c_scale = sh_kit_bb(u, "atk_scale", 0.2);
        ShKitDmgOpts o;
        sh_kit_dmg_opts_default(&o, SH_DMG_ARTS, c_scale);
        o.is_skill = true;
        o.ignore_select = true;
        st->i[2] = 1;
        double dealt = sh_kit_deal_damage(b, u->slot, hc->source_slot, &o);
        /* kits_shared.c already applies base 0.50 incantation heal; add only module surplus if any */
        if (dealt > 0.0 && trait_scale > 0.5 + 1e-9) {
            sh_kit_heal(b, u->slot, st->i[0], dealt * (trait_scale - 0.5), false, 0.0, false);
        }
        st->i[2] = 0;
        return;
    }

    /* kits_shared.c applies 0.50 incantation heal to OTHER injured allies in range (exclude_self=true).
     * Handle two gaps cleanly without double-healing:
     * 1) If another injured ally is in range, add only the elite module surplus (trait_scale - 0.5).
     * 2) If NO other injured ally is in range but Vendla herself is injured, heal Vendla for full trait_scale. */
    if (hc->source_slot == u->slot && hc->amount > 0.0 && trait_scale > 0.0 &&
        k_valid(b, hc->target_slot) && b->units[hc->target_slot].side == SH_SIDE_ENEMY) {
        int32_t others[SH_MAX_ALLIES];
        int32_t on = sh_kit_allies_in_range(b, u->slot, NULL, 0, true, false, others, SH_MAX_ALLIES);
        bool other_injured = false;
        for (int32_t i = 0; i < on; i++) {
            ShUnit *au = &b->units[others[i]];
            const ShUnitStats *aus = sh_unit_stats_fast(b, au);
            if ((aus->flags & (SH_FLAG_HEAL_FREE | SH_FLAG_NO_HEAL)) != 0u) continue;
            if (au->hp < aus->max_hp - 1e-9) { other_injured = true; break; }
        }
        st->i[2] = 1;
        if (other_injured) {
            if (trait_scale > 0.5 + 1e-9) {
                sh_kit_heal_lowest(b, u->slot, 0.0, false, 1, hc->amount * (trait_scale - 0.5), false, 0.0, false, 1.0, NULL, NULL);
            }
        } else {
            const ShUnitStats *us = sh_unit_stats_fast(b, u);
            if (!(us->flags & SH_FLAG_HEAL_FREE) && u->hp < us->max_hp - 1e-9) {
                sh_kit_heal(b, u->slot, u->slot, hc->amount * trait_scale, false, 0.0, false);
            }
        }
        st->i[2] = 0;
    }
}

static void vendla_on_heal(ShBattle *b, ShHookCtx *hc, void *ud) {
    ShOpKitState *st = (ShOpKitState *)ud;
    if (!b || !hc || !st || !k_valid(b, st->unit_slot)) return;
    ShUnit *u = &b->units[st->unit_slot];
    if (!sh_kit_unit_up(u) || st->f[0] == 1.0) return;
    int32_t top = k_highest_hp_ally_in_range(b, u->slot, false, false);
    if (top >= 0 && hc->target_slot == top) {
        hc->amount *= st->f[0];
    }
}

static bool kit_1_06_vendla(ShBattle *b, ShUnit *u, ShOpKitCtx *ctx) {
    (void)b;
    ShOpKitState *st = ctx->st;
    st->i[0] = -1;
    st->i[1] = -1;
    st->f[0] = sh_kit_talent_bb(u, 0, "heal_scale", 1.11);
    st->f[1] = sh_kit_trait_bb(u, "scale", 0.5);

    ShKitBuffSpec sb;
    memset(&sb, 0, sizeof(sb));
    if (k_is_skill(ctx, "skcom_magic_rage[3]")) {
        sb.aspd = sh_kit_bb(u, "attack_speed", 45.0);
        sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_TIME,
                                    k_sp_cost(u, 35.0), k_init_sp(u, 5.0), k_dur(u, 30.0),
                                    &sb, NULL, NULL, NULL, st);
    } else {
        sb.atk_pct = sh_kit_bb(u, "atk", 0.55);
        sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_TIME,
                                    k_sp_cost(u, 36.0), k_init_sp(u, 10.0), k_dur(u, 15.0),
                                    &sb, vendla_s2_start, vendla_s2_end, NULL, st);
    }
    k_on(ctx, SH_HOOK_DAMAGED, vendla_on_damaged, 0);
    if (st->f[0] != 1.0) k_on(ctx, SH_HOOK_HEAL, vendla_on_heal, 0);
    return true;
}

/* -------------------------------------------------------------------------
 * 1_07 普罗旺斯 (char_145_prove) — Wolf Eye passive + front-tile crit + S2 <=80%
 * ------------------------------------------------------------------------- */
static void prove_on_hit(ShBattle *b, ShHookCtx *hc, void *ud) {
    ShOpKitState *st = (ShOpKitState *)ud;
    if (!b || !hc || !st || hc->source_slot != st->unit_slot || !k_valid(b, hc->target_slot)) return;
    ShUnit *u = &b->units[st->unit_slot];
    ShUnit *e = &b->units[hc->target_slot];
    if (e->side != SH_SIDE_ENEMY) return;

    /* S1 passive Wolf Eye: continuous scaling by target missing HP */
    if (st->i[0] == 0 && st->f[0] > 0.0 && st->f[1] > 0.0) {
        double lost = 1.0 - k_hp_ratio(b, e);
        if (lost < 0.0) lost = 0.0;
        if (lost > 1.0) lost = 1.0;
        if (lost > 0.0) hc->amount *= 1.0 + (lost / st->f[0]) * st->f[1];
    }

    /* Talent 0: Hunting Arrow (higher crit prob on front tile) */
    int32_t dr = 0, dc = 0;
    sh_dir_vec((ShDir)u->dir, &dr, &dc);
    bool front = sh_body_on_tile(e, u->tile_r + dr, u->tile_c + dc);
    double p = front ? st->f[3] : st->f[2];
    if (p > 0.0 && sh_rng_chance(&b->rng, p)) {
        hc->amount *= st->f[4];
    }
}

static void prove_s2_tick(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, double dt, void *ud) {
    (void)sk; (void)dt; (void)ud;
    int32_t foes[SH_MAX_ENEMIES];
    int32_t n = sh_kit_enemies_in_range(b, u->slot, NULL, 0, true, false, false, foes, SH_MAX_ENEMIES);
    bool has_huntable = false;
    for (int32_t i = 0; i < n; i++) {
        if (k_hp_ratio(b, &b->units[foes[i]]) <= 0.8 + 1e-9) {
            has_huntable = true;
            break;
        }
    }
    ShKitBuffSpec dis;
    memset(&dis, 0, sizeof(dis));
    dis.flags = SH_FLAG_DISARM;
    sh_kit_hold_buff(b, u->slot, u->slot, "prove:holdFire", !has_huntable, &dis);
}

static void prove_s2_end(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, ShSkillEndReason reason, void *ud) {
    (void)sk; (void)reason; (void)ud;
    sh_kit_remove_buff_tag(b, u->slot, "prove:holdFire");
}

static bool kit_1_07_prove(ShBattle *b, ShUnit *u, ShOpKitCtx *ctx) {
    (void)b;
    ShOpKitState *st = ctx->st;
    st->f[0] = sh_kit_bb(u, "hp_ratio_drop", 0.2);
    st->f[1] = sh_kit_bb(u, "atk_scale_up", 0.12);
    st->f[2] = sh_kit_talent_bb(u, 0, "prob", 0.2);
    st->f[3] = sh_kit_talent_bb(u, 0, "prob2", 0.5);
    st->f[4] = sh_kit_talent_bb(u, 0, "atk_scale", 1.5);
    st->i[0] = k_is_skill(ctx, "skchr_prove_2") ? 1 : 0;

    if (st->i[0]) {
        ShKitBuffSpec sb;
        memset(&sb, 0, sizeof(sb));
        sb.atk_pct = sh_kit_bb(u, "atk", 1.45);
        sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_TIME,
                                    k_sp_cost(u, 30.0), k_init_sp(u, 0.0), k_dur(u, 25.0),
                                    &sb, NULL, prove_s2_end, prove_s2_tick, st);
    } else {
        sh_kit_setup_skill_passive(ctx->rt, u->slot, NULL, NULL, NULL, st);
    }
    k_on(ctx, SH_HOOK_HIT, prove_on_hit, 0);
    return true;
}

/* -------------------------------------------------------------------------
 * 1_08 德克萨斯 (char_102_texas) — Sword Rain DP + 2x Arts AoE + Stun + init DP
 * ------------------------------------------------------------------------- */
static const int32_t k_texas_s2_grid[26] = {
     2,  0,
     1, -1,  1, 0,  1, 1,
     0, -2,  0, -1, 0, 0,  0, 1,  0, 2,
    -1, -1, -1, 0, -1, 1,
    -2,  0
};

static void texas_s2_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *ud) {
    (void)sk; (void)ud;
    double dp = sh_kit_bb(u, "cost", 10.0);
    if (dp > 0.0) sh_kit_add_dp(b, u->slot, dp);

    int32_t foes[SH_MAX_ENEMIES];
    int32_t fn = sh_kit_enemies_in_range(b, u->slot, k_texas_s2_grid, 13, true, false, false, foes, SH_MAX_ENEMIES);
    double scale = sh_kit_bb(u, "atk_scale", 1.2);
    double stun = sh_kit_bb(u, "stun", 2.0);
    ShKitDmgOpts o;
    sh_kit_dmg_opts_default(&o, SH_DMG_ARTS, scale);
    o.is_skill = true;

    for (int32_t i = 0; i < fn; i++) {
        int32_t eslot = foes[i];
        for (int32_t hit = 0; hit < 2 && b->units[eslot].alive; hit++) {
            sh_kit_deal_damage(b, u->slot, eslot, &o);
        }
        if (b->units[eslot].alive && stun > 0.0) {
            sh_kit_apply_status(b, eslot, u->slot, SH_STATUS_STUN, stun, 0.0);
        }
    }
}

static void texas_s1_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *ud) {
    (void)sk; (void)ud;
    double dp = sh_kit_bb(u, "cost", 12.0);
    if (dp > 0.0) sh_kit_add_dp(b, u->slot, dp);
}

static void texas_battle_start(ShBattle *b, ShHookCtx *hc, void *ud) {
    (void)hc;
    ShOpKitState *st = (ShOpKitState *)ud;
    if (!b || !st || (st->flags & SH_KIT_ST_FLAG_TRIGGERED)) return;
    if (st->f[0] > 0.0) {
        st->flags |= SH_KIT_ST_FLAG_TRIGGERED;
        sh_kit_add_dp(b, st->unit_slot, st->f[0]);
    }
}

static bool kit_1_08_texas(ShBattle *b, ShUnit *u, ShOpKitCtx *ctx) {
    ShOpKitState *st = ctx->st;
    st->f[0] = sh_kit_talent_bb(u, 0, "cost", 1.0);

    if (k_is_skill(ctx, "skcom_charge_cost[3]")) {
        sh_kit_setup_skill_instant(ctx->rt, u->slot, SH_TRIG_SP_FULL, SH_SP_TIME,
                                   k_sp_cost(u, 41.0), k_init_sp(u, 12.0), false,
                                   texas_s1_start, NULL, st);
    } else {
        ShSkillRuntime *sk = sh_kit_setup_skill_instant(ctx->rt, u->slot, SH_TRIG_CUSTOM_RANGE, SH_SP_TIME,
                                                        k_sp_cost(u, 40.0), k_init_sp(u, 23.0), false,
                                                        texas_s2_start, NULL, st);
        if (sk) sk->manual = true;
        k_set_skill_range(sk, k_texas_s2_grid, 13);
    }
    if (st->f[0] > 0.0) {
        k_on(ctx, SH_HOOK_BATTLE_START, texas_battle_start, 0);
        if (b->started && !(st->flags & SH_KIT_ST_FLAG_TRIGGERED)) {
            st->flags |= SH_KIT_ST_FLAG_TRIGGERED;
            sh_kit_add_dp(b, u->slot, st->f[0]);
        }
    }
    return true;
}

/* -------------------------------------------------------------------------
 * 1_09 跃跃 (char_4100_caper) — Multi-boomerang S2 + crit talent + LPS-X near
 * ------------------------------------------------------------------------- */
static void caper_s2_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *ud) {
    (void)sk;
    ShOpKitState *st = (ShOpKitState *)ud;
    ShAttackProfile *p = k_prof_mut(b, u);
    if (p && st) {
        st->i[0] = p->multi_hit;
        int32_t cnt = (int32_t)floor(sh_kit_bb(u, "cnt", 2.0));
        p->multi_hit = cnt > 1 ? cnt : 1;
    }
}

static void caper_s2_end(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, ShSkillEndReason reason, void *ud) {
    (void)sk; (void)reason;
    ShOpKitState *st = (ShOpKitState *)ud;
    ShAttackProfile *p = k_prof_mut(b, u);
    if (p && st && st->i[0] > 0) p->multi_hit = st->i[0];
}

static void caper_s1_attack(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, bool *io_no_ammo, void *ud) {
    (void)sk; (void)io_no_ammo;
    ShOpKitState *st = (ShOpKitState *)ud;
    if (st) st->i[1] = 1;
    double scale = sh_kit_bb(u, "atk_scale", 1.85);
    if (scale > 1.0) {
        int32_t foes[1];
        if (sh_kit_pick_n_targets(b, u->slot, NULL, 0, SH_SORT_NEAREST_GOAL, 1, true, false, foes) == 1) {
            ShKitDmgOpts o;
            sh_kit_dmg_opts_default(&o, SH_DMG_PHYS, scale - 1.0);
            o.is_skill = true;
            sh_kit_deal_damage(b, u->slot, foes[0], &o);
        }
    }
}

static void caper_on_hit(ShBattle *b, ShHookCtx *hc, void *ud) {
    ShOpKitState *st = (ShOpKitState *)ud;
    if (!b || !hc || !st || hc->source_slot != st->unit_slot || !k_valid(b, hc->target_slot)) return;
    ShUnit *u = &b->units[st->unit_slot];
    ShUnit *e = &b->units[hc->target_slot];
    if (e->side != SH_SIDE_ENEMY) return;
    /* Elite module LPS-X: vs enemies on 8 surrounding tiles */
    if (st->f[0] != 1.0 && sh_kit_cheb_dist(u, e) <= 1) {
        hc->amount *= st->f[0];
    }
    /* Talent 0: per-hit crit */
    if (st->f[1] > 0.0 && sh_rng_chance(&b->rng, st->f[1])) {
        hc->amount *= st->f[2];
    }
}

static bool kit_1_09_caper(ShBattle *b, ShUnit *u, ShOpKitCtx *ctx) {
    (void)b;
    ShOpKitState *st = ctx->st;
    st->f[0] = sh_kit_trait_bb(u, "atk_scale", 1.0);
    st->f[1] = sh_kit_talent_bb(u, 0, "prob", 0.25);
    st->f[2] = sh_kit_talent_bb(u, 0, "atk_scale", 1.4);

    if (k_is_skill(ctx, "skchr_caper_1")) {
        sh_kit_setup_skill_instant(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_ATTACK,
                                   k_sp_cost(u, 4.0), k_init_sp(u, 0.0), true,
                                   NULL, caper_s1_attack, st);
    } else {
        ShKitBuffSpec sb;
        memset(&sb, 0, sizeof(sb));
        sb.atk_pct = sh_kit_bb(u, "atk", 0.25);
        sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_ATTACK,
                                    k_sp_cost(u, 32.0), k_init_sp(u, 11.0), k_dur(u, 16.0),
                                    &sb, caper_s2_start, caper_s2_end, NULL, st);
    }
    k_on(ctx, SH_HOOK_HIT, caper_on_hit, 0);
    return true;
}

/* -------------------------------------------------------------------------
 * 1_10 古米 (char_196_sunbr) — Heal charge S1 / Cook S2 + Pan stun + GUA-X
 * ------------------------------------------------------------------------- */
static void sunbr_s1_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *ud) {
    (void)sk; (void)ud;
    const ShUnitStats *us = sh_unit_stats_fast(b, u);
    double hs = sh_kit_bb(u, "heal_scale", 1.15);
    int32_t allies[SH_MAX_ALLIES];
    int32_t n = sh_kit_allies_in_range(b, u->slot, SH_KIT_GRID_NINE, 9, false, false, allies, SH_MAX_ALLIES);
    if (n > 0) {
        sh_kit_sort_targets(b, u->slot, allies, n, SH_SORT_LOWEST_HP_RATIO);
        for (int32_t i = 0; i < n; i++) {
            ShUnit *a = &b->units[allies[i]];
            const ShUnitStats *as = sh_unit_stats_fast(b, a);
            if (a->hp < as->max_hp - 1e-9 && !(as->flags & (SH_FLAG_NO_HEAL | SH_FLAG_HEAL_FREE))) {
                sh_kit_heal(b, u->slot, allies[i], us->atk * hs, false, 0.0, false);
                break;
            }
        }
    }
}

static void sunbr_s2_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *ud) {
    (void)sk;
    ShOpKitState *st = (ShOpKitState *)ud;
    double cook = sh_kit_bb(u, "disarm", 10.0);
    if (cook < 0.0) cook = 0.0;
    ShKitBuffSpec cb;
    memset(&cb, 0, sizeof(cb));
    cb.def_pct = sh_kit_bb(u, "def", 0.6);
    cb.flags = SH_FLAG_DISARM;
    cb.visible = true;
    sh_kit_add_timed_buff(b, u->slot, u->slot, "sunbr:cook", cook, &cb);
    ShAttackProfile *p = k_prof_mut(b, u);
    if (p && st) {
        st->i[0] = (int32_t)p->dmg_type;
        st->i[1] = p->is_heal ? 1 : 0;
        p->dmg_type = SH_DMG_HEAL;
        p->is_heal = true;
    }
    k12_range_push(b, u, SH_KIT_GRID_NINE, 9);
}

static void sunbr_s2_tick(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, double dt, void *ud) {
    (void)sk; (void)dt; (void)ud;
    if (!sh_kit_has_buff(b, u->slot, "sunbr:cook") && !sh_kit_has_buff(b, u->slot, "sunbr:serve")) {
        ShKitBuffSpec sb;
        memset(&sb, 0, sizeof(sb));
        sb.atk_pct = sh_kit_bb(u, "atk", 0.4);
        sh_kit_add_buff(b, u->slot, u->slot, "sunbr:serve", &sb);
    }
}

static void sunbr_s2_end(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, ShSkillEndReason reason, void *ud) {
    (void)sk; (void)reason;
    ShOpKitState *st = (ShOpKitState *)ud;
    sh_kit_remove_buff_tag(b, u->slot, "sunbr:cook");
    sh_kit_remove_buff_tag(b, u->slot, "sunbr:serve");
    ShAttackProfile *p = k_prof_mut(b, u);
    if (p && st) {
        p->dmg_type = (uint8_t)st->i[0];
        p->is_heal = (st->i[1] != 0);
    }
    k12_range_pop(b, u);
}

static void sunbr_on_hit(ShBattle *b, ShHookCtx *hc, void *ud) {
    ShOpKitState *st = (ShOpKitState *)ud;
    if (!b || !hc || !st || hc->source_slot != st->unit_slot || !k_valid(b, hc->target_slot)) return;
    if (b->units[hc->target_slot].side != SH_SIDE_ENEMY) return;
    if (st->f[0] > 0.0 && sh_rng_chance(&b->rng, st->f[0])) {
        hc->amount *= st->f[1];
        st->i[4] = hc->target_slot;
    }
}

static void sunbr_on_damaged(ShBattle *b, ShHookCtx *hc, void *ud) {
    ShOpKitState *st = (ShOpKitState *)ud;
    if (!b || !hc || !st || hc->source_slot != st->unit_slot) return;
    if (st->i[4] >= 0 && hc->target_slot == st->i[4]) {
        st->i[4] = -1;
        if (k_valid(b, hc->target_slot) && b->units[hc->target_slot].alive && st->f[2] > 0.0) {
            sh_kit_apply_status(b, hc->target_slot, st->unit_slot, SH_STATUS_STUN, st->f[2], 0.0);
        }
    }
}

static void sunbr_on_heal(ShBattle *b, ShHookCtx *hc, void *ud) {
    ShOpKitState *st = (ShOpKitState *)ud;
    if (!b || !hc || !st || hc->source_slot != st->unit_slot || !k_valid(b, hc->target_slot)) return;
    ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
    if (!rt || !sh_kit_skill_active(rt, st->unit_slot)) return;
    /* If S2 cook disarm just expired on this tick before skill tick ran, grant serve ATK now */
    ShUnit *u = &b->units[st->unit_slot];
    if (st->i[2] == 2 && !sh_kit_has_buff(b, u->slot, "sunbr:cook") && !sh_kit_has_buff(b, u->slot, "sunbr:serve")) {
        double old_atk = sh_unit_stats_fast(b, u)->atk;
        ShKitBuffSpec sb;
        memset(&sb, 0, sizeof(sb));
        sb.atk_pct = sh_kit_bb(u, "atk", 0.4);
        sh_kit_add_buff(b, u->slot, u->slot, "sunbr:serve", &sb);
        double new_atk = sh_unit_stats_fast(b, u)->atk;
        if (old_atk > 1e-9 && new_atk > old_atk) {
            hc->amount *= (new_atk / old_atk);
        }
    }
    if (st->f[3] > 0.0 && st->f[4] != 1.0 && k_hp_ratio(b, &b->units[hc->target_slot]) < st->f[3]) {
        hc->amount *= st->f[4];
    }
}

static bool kit_1_10_sunbr(ShBattle *b, ShUnit *u, ShOpKitCtx *ctx) {
    (void)b;
    ShOpKitState *st = ctx->st;
    st->i[4] = -1;
    st->f[0] = sh_kit_talent_bb(u, 0, "prob", 0.13);
    st->f[1] = sh_kit_talent_bb(u, 0, "atk_scale", 1.5);
    st->f[2] = sh_kit_talent_bb(u, 0, "stun", 0.5);
    st->f[3] = sh_kit_trait_bb(u, "hp_ratio", 0.0);
    st->f[4] = sh_kit_trait_bb(u, "heal_scale", 1.0);

    if (k_is_skill(ctx, "skchr_sunbr_2")) {
        st->i[2] = 2;
        ShKitBuffSpec sb;
        memset(&sb, 0, sizeof(sb));
        double bat_add = sh_kit_bb(u, "base_attack_time", 1.3);
        double cook = sh_kit_bb(u, "disarm", 10.0);
        if (cook < 0.0) cook = 0.0;
        sb.bat_pct = bat_add > 0.0 ? bat_add : 0.0;
        sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_TAKE_DAMAGE, SH_SP_TIME,
                                    k_sp_cost(u, 37.0), k_init_sp(u, 12.0), cook + k_dur(u, 30.0),
                                    &sb, sunbr_s2_start, sunbr_s2_end, sunbr_s2_tick, st);
    } else {
        st->i[2] = 1;
        int32_t charges = (int32_t)floor(sh_kit_bb(u, "ct", 1.0));
        ShSkillRuntime *sk = NULL;
        if (charges > 1) {
            sk = sh_kit_setup_skill_charges(ctx->rt, u->slot, SH_TRIG_ALLY_LOW_HP, SH_SP_TIME,
                                       k_sp_cost(u, 6.0), k_init_sp(u, 0.0), charges, false,
                                       sunbr_s1_start, NULL, NULL, st);
        } else {
            sk = sh_kit_setup_skill_instant(ctx->rt, u->slot, SH_TRIG_ALLY_LOW_HP, SH_SP_TIME,
                                       k_sp_cost(u, 6.0), k_init_sp(u, 0.0), false,
                                       sunbr_s1_start, NULL, st);
        }
        k_set_skill_range(sk, SH_KIT_GRID_NINE, 9);
    }
    k_on(ctx, SH_HOOK_HIT, sunbr_on_hit, 0);
    k_on(ctx, SH_HOOK_DAMAGED, sunbr_on_damaged, 0);
    if ((st->f[3] > 0.0 && st->f[4] != 1.0) || st->i[2] == 2) k_on(ctx, SH_HOOK_HEAL, sunbr_on_heal, 0);
    return true;
}

/* -------------------------------------------------------------------------
 * 1_11 地灵 (char_183_skgoat) — ATK up S1 + extended trait sluggish talent
 * ------------------------------------------------------------------------- */
static void skgoat_on_damaged(ShBattle *b, ShHookCtx *hc, void *ud) {
    ShOpKitState *st = (ShOpKitState *)ud;
    if (!b || !hc || !st || hc->source_slot != st->unit_slot || !k_valid(b, hc->target_slot)) return;
    ShUnit *e = &b->units[hc->target_slot];
    if (e->side == SH_SIDE_ENEMY && e->alive && st->f[0] > 0.0) {
        sh_kit_apply_status(b, hc->target_slot, st->unit_slot, SH_STATUS_SLUGGISH, st->f[0], 0.0);
    }
}

static void skgoat_s2_tick(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, double dt, void *ud) {
    (void)sk;
    ShOpKitState *st = (ShOpKitState *)ud;
    double iv = sh_kit_bb(u, "interval", 1.7);
    if (iv < SH_TICK) iv = SH_TICK;
    st->f[1] += dt;
    if (st->f[1] + 1e-9 >= iv) {
        st->f[1] -= iv;
        int32_t foes[SH_MAX_ENEMIES];
        int32_t fn = sh_kit_enemies_in_range(b, u->slot, NULL, 0, true, false, false, foes, SH_MAX_ENEMIES);
        double slug = sh_kit_bb(u, "sluggish", 0.8) + sh_kit_talent_bb(u, 0, "sluggish", 0.0);
        for (int32_t i = 0; i < fn; i++) {
            sh_kit_apply_status(b, foes[i], u->slot, SH_STATUS_SLUGGISH, slug, 0.0);
        }
    }
}

static bool kit_1_11_skgoat(ShBattle *b, ShUnit *u, ShOpKitCtx *ctx) {
    (void)b;
    ShOpKitState *st = ctx->st;
    st->f[0] = sh_kit_trait_bb(u, "sluggish", 0.8) + sh_kit_talent_bb(u, 0, "sluggish", 0.0);

    ShKitBuffSpec sb;
    memset(&sb, 0, sizeof(sb));
    if (k_is_skill(ctx, "skchr_skgoat_2")) {
        sb.flags = SH_FLAG_DISARM;
        sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_TIME,
                                    k_sp_cost(u, 54.0), k_init_sp(u, 5.0), k_dur(u, 25.0),
                                    &sb, NULL, NULL, skgoat_s2_tick, st);
    } else {
        sb.atk_pct = sh_kit_bb(u, "atk", 0.35);
        sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_TIME,
                                    k_sp_cost(u, 37.0), k_init_sp(u, 0.0), k_dur(u, 25.0),
                                    &sb, NULL, NULL, NULL, st);
    }
    k_on(ctx, SH_HOOK_DAMAGED, skgoat_on_damaged, 0);
    return true;
}

/* -------------------------------------------------------------------------
 * 1_12 艾丝黛尔 (char_127_estell) — No-heal ATK rush + nearby-death heal + CEN-Y
 * ------------------------------------------------------------------------- */
static void estell_on_death(ShBattle *b, ShHookCtx *hc, void *ud) {
    ShOpKitState *st = (ShOpKitState *)ud;
    if (!b || !hc || !st || !k_valid(b, st->unit_slot) || !k_valid(b, hc->unit_slot)) return;
    ShUnit *u = &b->units[st->unit_slot];
    ShUnit *e = &b->units[hc->unit_slot];
    if (!sh_kit_unit_up(u) || e->side != SH_SIDE_ENEMY) return;
    if (st->f[0] > 0.0 && sh_kit_cheb_dist(u, e) <= 1) {
        const ShUnitStats *us = sh_unit_stats_fast(b, u);
        sh_kit_heal(b, u->slot, u->slot, us->max_hp * st->f[0], false, 0.0, true);
    }
}

static void estell_on_hit(ShBattle *b, ShHookCtx *hc, void *ud) {
    ShOpKitState *st = (ShOpKitState *)ud;
    if (!b || !hc || !st || hc->target_slot != st->unit_slot || !k_valid(b, st->unit_slot)) return;
    if (hc->dmg_type == SH_DMG_PHYS && st->f[1] > 0.0 && k_hp_ratio(b, &b->units[st->unit_slot]) > st->f[2]) {
        hc->mul *= (1.0 - st->f[1]);
    }
}

static bool kit_1_12_estell(ShBattle *b, ShUnit *u, ShOpKitCtx *ctx) {
    (void)b;
    ShOpKitState *st = ctx->st;
    st->f[0] = sh_kit_talent_bb(u, 0, "hp_ratio", 0.09);
    st->f[1] = sh_kit_trait_bb(u, "damage_resistance", 0.0);
    st->f[2] = sh_kit_trait_bb(u, "hp_ratio", 0.0);

    ShKitBuffSpec sb;
    memset(&sb, 0, sizeof(sb));
    if (k_is_skill(ctx, "skcom_atk_up[2]")) {
        sb.atk_pct = sh_kit_bb(u, "atk", 0.35);
        sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_TIME,
                                    k_sp_cost(u, 37.0), k_init_sp(u, 0.0), k_dur(u, 25.0),
                                    &sb, NULL, NULL, NULL, st);
    } else {
        sb.atk_pct = sh_kit_bb(u, "atk", 1.0);
        sb.flags = SH_FLAG_NO_HEAL;
        sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_HIT,
                                    k_sp_cost(u, 24.0), k_init_sp(u, 10.0), k_dur(u, 15.0),
                                    &sb, NULL, NULL, NULL, st);
    }
    k_on(ctx, SH_HOOK_DEATH, estell_on_death, 0);
    if (st->f[1] > 0.0) k_on(ctx, SH_HOOK_HIT, estell_on_hit, 0);
    return true;
}

/* -------------------------------------------------------------------------
 * 1_13 波登可 (char_258_podego) — Lingering Spore Zone + Support Aura + DEC-X
 * ------------------------------------------------------------------------- */
#define PODEGO_SPORE_RADIUS 0.9

static void podego_zone_pulse(ShBattle *b, int32_t caster_slot, double x, double y,
                              double radius, int32_t pulse_idx, void *ud) {
    (void)pulse_idx;
    ShOpKitState *st = (ShOpKitState *)ud;
    if (!b || !st) return;
    double amt = st->f[0] * st->f[1];
    int32_t foes[SH_MAX_ENEMIES];
    int32_t fn = sh_kit_enemies_in_radius(b, caster_slot, x, y, radius, true, false, false, foes, SH_MAX_ENEMIES);
    ShKitDmgOpts o;
    sh_kit_dmg_opts_default(&o, SH_DMG_ARTS, 0.0);
    o.flat_amount = amt;
    o.is_skill = true;
    o.is_dot = true;
    o.bypass_dodge = true;
    for (int32_t i = 0; i < fn; i++) {
        sh_kit_apply_status(b, foes[i], caster_slot, SH_STATUS_SLUGGISH, 1.05, 0.0);
        sh_kit_apply_status(b, foes[i], caster_slot, SH_STATUS_SILENCE, 1.05, 0.0);
        if (amt > 0.0) sh_kit_deal_damage(b, caster_slot, foes[i], &o);
    }
}

static void podego_s2_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *ud) {
    (void)sk;
    ShOpKitState *st = (ShOpKitState *)ud;
    ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
    if (!rt || !st) return;

    int32_t tgt[1];
    double x = u->x, y = u->y;
    if (sh_kit_pick_n_targets(b, u->slot, NULL, 0, SH_SORT_NEAREST_GOAL, 1, true, false, tgt) == 1) {
        x = b->units[tgt[0]].x;
        y = b->units[tgt[0]].y;
    } else {
        int32_t dr = 0, dc = 0;
        sh_dir_vec((ShDir)u->dir, &dr, &dc);
        x += (double)dc;
        y += (double)dr;
    }
    const ShUnitStats *us = sh_unit_stats_fast(b, u);
    st->f[0] = us->atk;
    st->f[1] = sh_kit_bb(u, "atk_scale", 0.5);

    ShKitZoneCfg zc;
    memset(&zc, 0, sizeof(zc));
    zc.x = x;
    zc.y = y;
    zc.radius = PODEGO_SPORE_RADIUS;
    zc.duration = sh_kit_bb(u, "projectile_delay_time", 5.0);
    zc.interval = 1.0;
    zc.stop_on_caster_death = false;
    zc.on_pulse = podego_zone_pulse;
    zc.user_ctx = st;
    sh_kit_register_zone(rt, u->slot, &zc);
}

static void podego_s1_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *ud) {
    (void)sk;
    ShOpKitState *st = (ShOpKitState *)ud;
    ShAttackProfile *p = k_prof_mut(b, u);
    if (p && st) {
        st->i[0] = (int32_t)p->dmg_type;
        st->i[1] = p->is_heal ? 1 : 0;
        p->dmg_type = SH_DMG_HEAL;
        p->is_heal = true;
    }
}

static void podego_s1_end(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, ShSkillEndReason reason, void *ud) {
    (void)sk; (void)reason;
    ShOpKitState *st = (ShOpKitState *)ud;
    ShAttackProfile *p = k_prof_mut(b, u);
    if (p && st) {
        p->dmg_type = (uint8_t)st->i[0];
        p->is_heal = (st->i[1] != 0);
    }
}

static void podego_decx_tick(ShBattle *b, ShHookCtx *hc, void *ud) {
    (void)hc;
    ShOpKitState *st = (ShOpKitState *)ud;
    if (!b || !st || !(st->f[2] > 0.0) || !k_valid(b, st->unit_slot)) return;
    ShUnit *u = &b->units[st->unit_slot];
    int32_t foes[1];
    bool has_foe = sh_kit_unit_up(u) && sh_kit_enemies_in_range(b, u->slot, NULL, 0, true, false, false, foes, 1) > 0;
    ShKitBuffSpec spb;
    memset(&spb, 0, sizeof(spb));
    spb.sp_recovery_flat = st->f[2];
    sh_kit_hold_buff(b, u->slot, u->slot, "decx:sp", has_foe, &spb);
}

static bool podego_supporter_filter(const ShBattle *b, const ShUnit *src,
                                    const ShUnit *target, void *user_ctx) {
    (void)b; (void)src; (void)user_ctx;
    if (!target || target->kind != SH_KIND_OP) return false;
    const ShOpKitState *ts = sh_kit_state_unit(target);
    if (!ts) return false;
    if (ts->subprof == SH_SUBPROF_BARD) return true;
    static const char *const k_sup[] = {
        "char_258_podego", "char_183_skgoat", "char_4151_tinman", "char_4122_grabds",
        "char_4040_rockr", "char_4079_haini", "char_4162_cathy", "char_4054_malist",
        "char_174_slbell", "char_254_vodfox", "char_206_gnosis", "char_4134_cetsyr",
        "char_358_lisa", "char_291_aglina", "char_1012_skadi2", "char_245_cello",
        "char_1046_sbell2", "char_4056_titi", "char_4045_heidi", "char_449_glider",
        "char_484_robrta", "char_492_quercu", "char_195_glassb", "char_4047_pianst",
        "char_4245_alga", "char_4244_tocka", "char_606_csuppo", "char_614_acsupo",
        "char_2023_ling", "char_4072_ironmn", "char_1039_thorn2", "char_4136_phonor"
    };
    for (int32_t i = 0; i < (int32_t)(sizeof(k_sup) / sizeof(k_sup[0])); i++) {
        if (strcmp(ts->char_id, k_sup[i]) == 0) return true;
    }
    return false;
}

static bool kit_1_13_podego(ShBattle *b, ShUnit *u, ShOpKitCtx *ctx) {
    (void)b;
    ShOpKitState *st = ctx->st;
    st->f[2] = sh_kit_module_bb(u, "sp_recovery_per_sec", 0.0);

    if (k_is_skill(ctx, "skchr_podego_1")) {
        ShKitBuffSpec sb;
        memset(&sb, 0, sizeof(sb));
        sb.atk_pct = sh_kit_bb(u, "atk", 0.2);
        sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_ALLY_LOW_HP, SH_SP_TIME,
                                    k_sp_cost(u, 32.0), k_init_sp(u, 3.0), k_dur(u, 21.0),
                                    &sb, podego_s1_start, podego_s1_end, NULL, st);
    } else {
        sh_kit_setup_skill_instant(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_TIME,
                                   k_sp_cost(u, 32.0), k_init_sp(u, 10.0), false,
                                   podego_s2_start, NULL, st);
    }

    double atk_aura = sh_kit_talent_bb(u, 0, "atk", 0.07);
    if (atk_aura > 0.0) {
        ShKitAuraCfg ac;
        memset(&ac, 0, sizeof(ac));
        ac.key = "talent:podego";
        ac.target_side = SH_SIDE_ALLY;
        ac.area = SH_AURA_AREA_GLOBAL;
        ac.interval = 0.5;
        ac.buff_duration = 0.6;
        ac.include_self = true;
        ac.ops_only = true;
        ac.strongest_only = true;
        ac.filter_fn = podego_supporter_filter;
        ac.spec.atk_pct = atk_aura;
        ac.spec.value = atk_aura;
        sh_kit_register_aura(ctx->rt, u->slot, &ac);
    }
    if (st->f[2] > 0.0) k_on(ctx, SH_HOOK_TICK, podego_decx_tick, 0);
    return true;
}

/* -------------------------------------------------------------------------
 * 1_14 格雷伊 (char_253_greyy) — ASPD + amplified sluggish talent
 * ------------------------------------------------------------------------- */
static void greyy_on_damaged(ShBattle *b, ShHookCtx *hc, void *ud) {
    ShOpKitState *st = (ShOpKitState *)ud;
    if (!b || !hc || !st || hc->source_slot != st->unit_slot || !k_valid(b, hc->target_slot)) return;
    ShUnit *e = &b->units[hc->target_slot];
    if (e->side != SH_SIDE_ENEMY || !e->alive || !(st->f[0] > 0.0)) return;
    ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
    double dur = st->f[0];
    if (st->i[0] == 0 && rt && sh_kit_skill_active(rt, st->unit_slot)) {
        dur *= st->f[1];
    }
    sh_kit_apply_status(b, hc->target_slot, st->unit_slot, SH_STATUS_SLUGGISH, dur, 0.0);
}

static bool kit_1_14_greyy(ShBattle *b, ShUnit *u, ShOpKitCtx *ctx) {
    (void)b;
    ShOpKitState *st = ctx->st;
    st->f[0] = sh_kit_talent_bb(u, 0, "sluggish", 0.4);
    st->f[1] = sh_kit_bb(u, "talent_scale", 1.6);
    st->i[0] = k_is_skill(ctx, "skcom_magic_rage[2]") ? 1 : 0;

    ShKitBuffSpec sb;
    memset(&sb, 0, sizeof(sb));
    if (st->i[0]) {
        sb.aspd = sh_kit_bb(u, "attack_speed", 30.0);
        sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_TIME,
                                    k_sp_cost(u, 40.0), k_init_sp(u, 0.0), k_dur(u, 25.0),
                                    &sb, NULL, NULL, NULL, st);
    } else {
        sb.aspd = sh_kit_bb(u, "attack_speed", 50.0);
        sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_TIME,
                                    k_sp_cost(u, 60.0), k_init_sp(u, 0.0), k_dur(u, 23.0),
                                    &sb, NULL, NULL, NULL, st);
    }
    k_on(ctx, SH_HOOK_DAMAGED, greyy_on_damaged, 0);
    return true;
}

/* -------------------------------------------------------------------------
 * 1_15 盟约·辅助干员 (char_616_pithst) — Multi-target ASPD + 3-element talent
 * ------------------------------------------------------------------------- */
static void pithst_s1_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *ud) {
    (void)sk;
    ShOpKitState *st = (ShOpKitState *)ud;
    ShAttackProfile *p = k_prof_mut(b, u);
    if (p && st) {
        st->i[1] = p->max_targets;
        int32_t mt = (int32_t)floor(sh_kit_bb(u, "attack@max_target", 2.0));
        p->max_targets = mt > 1 ? mt : 1;
    }
}

static void pithst_s1_end(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, ShSkillEndReason reason, void *ud) {
    (void)sk; (void)reason;
    ShOpKitState *st = (ShOpKitState *)ud;
    ShAttackProfile *p = k_prof_mut(b, u);
    if (p && st && st->i[1] > 0) p->max_targets = st->i[1];
}

static void pithst_on_damaged(ShBattle *b, ShHookCtx *hc, void *ud) {
    ShOpKitState *st = (ShOpKitState *)ud;
    if (!b || !hc || !st || st->i[0]) return;
    if (hc->source_slot != st->unit_slot || !k_valid(b, hc->target_slot)) return;
    if (!(hc->amount > 0.0) || hc->dmg_type == SH_DMG_ELEMENTAL) return;
    ShUnit *e = &b->units[hc->target_slot];
    if (e->side != SH_SIDE_ENEMY || !e->alive || !(e->hp > 0.0)) return;
    ShUnit *u = &b->units[st->unit_slot];
    double ratio = sh_kit_is_elite_or_boss(b, e) ? st->f[1] : st->f[0];
    if (!(ratio > 0.0)) return;
    double amt = sh_unit_stats_fast(b, u)->atk * ratio;
    static const ShElemId k_elems[3] = { SH_ELEM_NEURAL, SH_ELEM_BURN, SH_ELEM_APOPTOSIS };
    st->i[0] = 1;
    for (int32_t i = 0; i < 3 && e->alive && e->hp > 0.0; i++) {
        sh_kit_deal_elem(b, u->slot, e->slot, k_elems[i], amt, 0.0, SH_DMG_ELEMENTAL, NULL);
    }
    st->i[0] = 0;
}

static bool kit_1_15_pithst(ShBattle *b, ShUnit *u, ShOpKitCtx *ctx) {
    ShOpKitState *st = ctx->st;
    st->f[0] = sh_kit_talent_bb(u, 0, "ep_damage_ratio", 0.18);
    st->f[1] = sh_kit_talent_bb(u, 0, "ep_damage_ratio_boss", st->f[0]);
    ShAttackProfile *p = k_prof_mut(b, u);
    if (p) p->priority = SH_PRIO_NOT_BURST;

    ShKitBuffSpec sb;
    memset(&sb, 0, sizeof(sb));
    sb.aspd = sh_kit_bb(u, "attack_speed", 70.0);
    sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_ATTACK,
                                k_sp_cost(u, 20.0), k_init_sp(u, 9.0), k_dur(u, 30.0),
                                &sb, pithst_s1_start, pithst_s1_end, NULL, st);
    if (st->f[0] > 0.0) k_on(ctx, SH_HOOK_DAMAGED, pithst_on_damaged, 0);
    return true;
}

/* -------------------------------------------------------------------------
 * 1_16 & 2_19 锡人 (char_4151_tinman) — Alchemy Zone S2 (DoT + hpRegen) & S1
 * ------------------------------------------------------------------------- */
static void tinman_s2_pulse(ShBattle *b, int32_t caster_slot, double x, double y,
                            double radius, int32_t pulse_idx, void *ud) {
    (void)pulse_idx;
    ShOpKitState *st = (ShOpKitState *)ud;
    if (!b || !st) return;
    double atk = st->f[0];
    double dmg_scale = st->f[1];
    double heal_ratio = st->f[2];
    double wither = st->f[3] > 1.0 ? st->f[3] : 1.0;

    /* Ground enemies take arts DoT (amplified by Wither talent) */
    if (atk * dmg_scale > 0.0) {
        int32_t foes[SH_MAX_ENEMIES];
        int32_t fn = sh_kit_enemies_in_radius(b, caster_slot, x, y, radius, false, true, false, foes, SH_MAX_ENEMIES);
        ShKitDmgOpts o;
        sh_kit_dmg_opts_default(&o, SH_DMG_ARTS, 0.0);
        o.flat_amount = atk * dmg_scale * wither;
        o.is_skill = true;
        o.is_dot = true;
        o.bypass_dodge = true;
        for (int32_t i = 0; i < fn; i++) {
            sh_kit_deal_damage(b, caster_slot, foes[i], &o);
        }
    }

    /* Allies receive hp_regen attribute buff (works under no-heal) */
    if (atk * heal_ratio > 0.0) {
        int32_t allies[SH_MAX_ALLIES];
        int32_t an = sh_kit_allies_in_radius(b, caster_slot, x, y, radius, false, false, allies, SH_MAX_ALLIES);
        ShKitBuffSpec rb;
        memset(&rb, 0, sizeof(rb));
        rb.hp_regen = atk * heal_ratio;
        char zkey[40];
        snprintf(zkey, sizeof(zkey), "tinman:zone:%d:%d", caster_slot, st->i[1]);
        for (int32_t i = 0; i < an; i++) {
            sh_kit_add_timed_buff(b, allies[i], caster_slot, zkey, 1.05, &rb);
        }
    }
}

static void tinman_zone_end(ShBattle *b, int32_t caster_slot, double x, double y, double radius, void *ud) {
    (void)b; (void)caster_slot; (void)x; (void)y; (void)radius;
    ShOpKitState *st = (ShOpKitState *)ud;
    if (st && st->i[0] > 0) st->i[0]--;
}

static void tinman_s2_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *ud) {
    (void)sk;
    ShOpKitState *st = (ShOpKitState *)ud;
    ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
    if (!rt || !st) return;

    int32_t tgt[1];
    double x = u->x, y = u->y;
    if (sh_kit_pick_n_targets(b, u->slot, NULL, 0, SH_SORT_NEAREST_GOAL, 1, false, true, tgt) == 1 ||
        sh_kit_pick_n_targets(b, u->slot, NULL, 0, SH_SORT_NEAREST_GOAL, 1, true, false, tgt) == 1) {
        x = b->units[tgt[0]].x;
        y = b->units[tgt[0]].y;
    } else {
        int32_t dr = 0, dc = 0;
        sh_dir_vec((ShDir)u->dir, &dr, &dc);
        x += (double)dc;
        y += (double)dr;
    }

    st->f[0] = sh_unit_stats_fast(b, u)->atk;
    st->f[1] = sh_kit_bb(u, "atk_scale", 0.65);
    st->f[2] = sh_kit_bb(u, "hp_recovery_per_sec_ratio", 0.15);
    st->f[3] = sh_kit_talent_bb(u, 1, "skill@damage_scale", 1.0);
    st->i[0]++;
    st->i[1]++;

    ShKitZoneCfg zc;
    memset(&zc, 0, sizeof(zc));
    zc.x = x;
    zc.y = y;
    zc.radius = sh_kit_bb(u, "projectile_range", 2.0);
    zc.duration = sh_kit_bb(u, "projectile_delay_time", 11.0);
    zc.interval = 1.0;
    zc.stop_on_caster_death = false;
    zc.on_pulse = tinman_s2_pulse;
    zc.on_end = tinman_zone_end;
    zc.user_ctx = st;
    sh_kit_register_zone(rt, u->slot, &zc);
}

static void tinman_s1_pulse(ShBattle *b, int32_t caster_slot, double x, double y,
                            double radius, int32_t pulse_idx, void *ud) {
    ShOpKitState *st = (ShOpKitState *)ud;
    if (!b || !st) return;
    double atk = st->f[0];
    double dmg_scale = st->f[1];
    double wither = st->f[3] > 1.0 ? st->f[3] : 1.0;
    double weak = st->f[4];
    bool do_dmg = (pulse_idx % 4 == 0) && (atk * dmg_scale > 0.0);

    int32_t foes[SH_MAX_ENEMIES];
    int32_t fn = sh_kit_enemies_in_radius(b, caster_slot, x, y, radius, false, true, false, foes, SH_MAX_ENEMIES);
    ShKitDmgOpts o;
    sh_kit_dmg_opts_default(&o, SH_DMG_ARTS, 0.0);
    o.flat_amount = atk * dmg_scale * wither;
    o.is_skill = true;
    o.is_dot = true;
    o.bypass_dodge = true;
    for (int32_t i = 0; i < fn; i++) {
        if (weak > 0.0) sh_kit_apply_status(b, foes[i], caster_slot, SH_STATUS_WEAKEN, 0.30, weak);
        if (do_dmg) sh_kit_deal_damage(b, caster_slot, foes[i], &o);
    }
}

static void tinman_s1_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *ud) {
    (void)sk;
    ShOpKitState *st = (ShOpKitState *)ud;
    ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
    if (!rt || !st) return;

    int32_t tgt[1];
    double x = u->x, y = u->y;
    if (sh_kit_pick_n_targets(b, u->slot, NULL, 0, SH_SORT_NEAREST_GOAL, 1, false, true, tgt) == 1 ||
        sh_kit_pick_n_targets(b, u->slot, NULL, 0, SH_SORT_NEAREST_GOAL, 1, true, false, tgt) == 1) {
        x = b->units[tgt[0]].x;
        y = b->units[tgt[0]].y;
    } else {
        int32_t dr = 0, dc = 0;
        sh_dir_vec((ShDir)u->dir, &dr, &dc);
        x += (double)dc;
        y += (double)dr;
    }

    st->f[0] = sh_unit_stats_fast(b, u)->atk;
    st->f[1] = sh_kit_bb(u, "atk_scale", 0.45);
    st->f[3] = sh_kit_talent_bb(u, 1, "skill@damage_scale", 1.0);
    double w = -sh_kit_bb(u, "atk", -0.2);
    if (w < 0.0) w = 0.0;
    if (w > 1.0) w = 1.0;
    st->f[4] = w;
    st->i[0]++;
    st->i[1]++;

    ShKitZoneCfg zc;
    memset(&zc, 0, sizeof(zc));
    zc.x = x;
    zc.y = y;
    zc.radius = sh_kit_bb(u, "projectile_range", 1.0);
    zc.duration = sh_kit_bb(u, "projectile_delay_time", 8.0);
    zc.interval = 0.25;
    zc.stop_on_caster_death = false;
    zc.on_pulse = tinman_s1_pulse;
    zc.on_end = tinman_zone_end;
    zc.user_ctx = st;
    sh_kit_register_zone(rt, u->slot, &zc);
}

static void tinman_sp_tick(ShBattle *b, ShHookCtx *hc, void *ud) {
    (void)hc;
    ShOpKitState *st = (ShOpKitState *)ud;
    if (!b || !st || !(st->f[5] > 0.0) || !k_valid(b, st->unit_slot)) return;
    ShKitBuffSpec spb;
    memset(&spb, 0, sizeof(spb));
    spb.sp_recovery_flat = st->f[5];
    sh_kit_hold_buff(b, st->unit_slot, st->unit_slot, "tinman:modSp", st->i[0] > 0, &spb);
}

static bool kit_1_16_tinman(ShBattle *b, ShUnit *u, ShOpKitCtx *ctx) {
    (void)b;
    ShOpKitState *st = ctx->st;
    st->f[5] = sh_kit_module_bb(u, "sp_recovery_per_sec", 0.0);
    sh_kit_setup_skill_instant(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_TIME,
                               k_sp_cost(u, 30.0), k_init_sp(u, 12.0), false,
                               tinman_s2_start, NULL, st);
    if (st->f[5] > 0.0) k_on(ctx, SH_HOOK_TICK, tinman_sp_tick, 0);
    return true;
}

static bool kit_2_19_tinman(ShBattle *b, ShUnit *u, ShOpKitCtx *ctx) {
    (void)b;
    ShOpKitState *st = ctx->st;
    st->f[5] = sh_kit_module_bb(u, "sp_recovery_per_sec", 0.0);
    if (k_is_skill(ctx, "skchr_tinman_1")) {
        sh_kit_setup_skill_instant(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_ATTACK,
                                   k_sp_cost(u, 7.0), k_init_sp(u, 0.0), false,
                                   tinman_s1_start, NULL, st);
    } else {
        sh_kit_setup_skill_instant(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_TIME,
                                   k_sp_cost(u, 30.0), k_init_sp(u, 12.0), false,
                                   tinman_s2_start, NULL, st);
    }
    if (st->f[5] > 0.0) k_on(ctx, SH_HOOK_TICK, tinman_sp_tick, 0);
    return true;
}

/* -------------------------------------------------------------------------
 * 1_17 深靛 (char_469_indigo) — Bind chance + bound DoT S2 + skip bound targets
 * ------------------------------------------------------------------------- */
static void indigo_s2_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *ud) {
    (void)sk; (void)b; (void)u;
    ShOpKitState *st = (ShOpKitState *)ud;
    if (st) st->f[0] = 0.0;
}

static void indigo_s2_tick(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, double dt, void *ud) {
    (void)sk;
    ShOpKitState *st = (ShOpKitState *)ud;
    if (!st) return;
    double d_scale = sh_kit_bb(u, "indigo_s_2[damage].atk_scale", 0.12);
    double d_iv = sh_kit_bb(u, "indigo_s_2[damage].interval", 0.5);
    if (d_iv < SH_TICK) d_iv = SH_TICK;
    if (!(d_scale > 0.0)) return;

    st->f[0] += dt;
    int32_t guard = 0;
    while (st->f[0] + 1e-9 >= d_iv && guard++ < 8) {
        st->f[0] -= d_iv;
        int32_t foes[SH_MAX_ENEMIES];
        int32_t fn = sh_kit_enemies_in_range(b, u->slot, NULL, 0, true, false, false, foes, SH_MAX_ENEMIES);
        ShKitDmgOpts o;
        sh_kit_dmg_opts_default(&o, SH_DMG_ARTS, d_scale);
        o.is_skill = true;
        o.is_dot = true;
        o.bypass_dodge = true;
        for (int32_t i = 0; i < fn; i++) {
            if (sh_unit_stats_fast(b, &b->units[foes[i]])->flags & SH_FLAG_BIND) {
                sh_kit_deal_damage(b, u->slot, foes[i], &o);
            }
        }
    }
}

static void indigo_on_damaged(ShBattle *b, ShHookCtx *hc, void *ud) {
    ShOpKitState *st = (ShOpKitState *)ud;
    if (!b || !hc || !st || hc->source_slot != st->unit_slot || !k_valid(b, hc->target_slot)) return;
    ShUnit *e = &b->units[hc->target_slot];
    if (e->side != SH_SIDE_ENEMY || !e->alive) return;
    ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
    double p = st->f[1] * ((st->i[0] == 0 && rt && sh_kit_skill_active(rt, st->unit_slot)) ? st->f[3] : 1.0);
    if (p > 1.0) p = 1.0;
    if (p > 0.0 && sh_rng_chance(&b->rng, p)) {
        sh_kit_apply_status(b, hc->target_slot, st->unit_slot, SH_STATUS_BIND, st->f[2], 0.0);
    }
}

static void indigo_tick_hold_bound(ShBattle *b, ShHookCtx *hc, void *ud) {
    (void)hc;
    ShOpKitState *st = (ShOpKitState *)ud;
    if (!b || !st || !k_valid(b, st->unit_slot)) return;
    ShUnit *u = &b->units[st->unit_slot];
    if (!sh_kit_unit_up(u)) return;
    int32_t foes[SH_MAX_ENEMIES];
    int32_t fn = sh_kit_enemies_in_range(b, u->slot, NULL, 0, true, false, false, foes, SH_MAX_ENEMIES);
    bool all_bound = (fn > 0);
    for (int32_t i = 0; i < fn; i++) {
        if (!(sh_unit_stats_fast(b, &b->units[foes[i]])->flags & SH_FLAG_BIND)) {
            all_bound = false;
            break;
        }
    }
    ShKitBuffSpec dis;
    memset(&dis, 0, sizeof(dis));
    dis.flags = SH_FLAG_DISARM;
    sh_kit_hold_buff(b, u->slot, u->slot, "indigo:allBound", all_bound, &dis);
}

static bool kit_1_17_indigo(ShBattle *b, ShUnit *u, ShOpKitCtx *ctx) {
    (void)b;
    ShOpKitState *st = ctx->st;
    st->f[1] = sh_kit_talent_bb(u, 0, "prob", 0.14);
    st->f[2] = sh_kit_talent_bb(u, 0, "duration", 4.0);
    st->f[3] = sh_kit_bb(u, "talent_scale", 2.0);
    st->i[0] = k_is_skill(ctx, "skchr_indigo_1") ? 1 : 0;

    ShKitBuffSpec sb;
    memset(&sb, 0, sizeof(sb));
    if (st->i[0]) {
        double bat_val = sh_kit_bb(u, "base_attack_time", -0.8);
        if (bat_val < -0.95) bat_val = -0.95;
        if (bat_val > 0.0) bat_val = 0.0;
        sb.bat_pct = bat_val;
        sb.atk_scale_mul = sh_kit_bb(u, "attack@atk_scale", 0.35);
        sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_TIME,
                                    k_sp_cost(u, 22.0), k_init_sp(u, 5.0), k_dur(u, 4.0),
                                    &sb, NULL, NULL, NULL, st);
    } else {
        sb.bat_pct = sh_kit_bat_mod(sh_kit_bb(u, "base_attack_time", 0.7), k_unit_bat(b, u), true);
        sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_TIME,
                                    k_sp_cost(u, 47.0), k_init_sp(u, 10.0), k_dur(u, 20.0),
                                    &sb, indigo_s2_start, NULL, indigo_s2_tick, st);
    }
    k_on(ctx, SH_HOOK_DAMAGED, indigo_on_damaged, 0);
    k_on(ctx, SH_HOOK_TICK, indigo_tick_hold_bound, 0);
    return true;
}

/* -------------------------------------------------------------------------
 * 1_18 宴 (char_337_utage) — Deploy arts slash + Serious ASPD + Protect + S1
 * ------------------------------------------------------------------------- */
static void utage_s2_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *ud) {
    (void)sk;
    ShOpKitState *st = (ShOpKitState *)ud;
    double loss = u->hp * sh_kit_bb(u, "hp_ratio", 0.5);
    if (loss > 0.0 && u->hp - loss >= 1.0) {
        sh_deal_hp_lose(b, u->slot, u->slot, loss);
    }
    ShAttackProfile *p = k_prof_mut(b, u);
    if (p && st) {
        st->i[0] = (int32_t)p->dmg_type;
        p->dmg_type = SH_DMG_ARTS;
    }
}

static void utage_s2_end(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, ShSkillEndReason reason, void *ud) {
    (void)sk; (void)reason;
    ShOpKitState *st = (ShOpKitState *)ud;
    ShAttackProfile *p = k_prof_mut(b, u);
    if (p && st) p->dmg_type = (uint8_t)st->i[0];
}

static void utage_s1_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *ud) {
    (void)sk; (void)ud;
    k_release_blocked(b, u);
}

static void utage_on_hit(ShBattle *b, ShHookCtx *hc, void *ud) {
    ShOpKitState *st = (ShOpKitState *)ud;
    if (!b || !hc || !st || !k_valid(b, st->unit_slot)) return;
    ShUnit *u = &b->units[st->unit_slot];
    if (hc->source_slot == st->unit_slot && hc->dmg_type == SH_DMG_PHYS && st->i[1] == 0) {
        ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
        if (rt && sh_kit_skill_active(rt, st->unit_slot)) hc->dmg_type = SH_DMG_ARTS;
    }
    if (hc->target_slot == st->unit_slot && st->f[2] > 0.0 && st->f[3] > 0.0) {
        if (sh_kit_unit_up(u) && k_hp_ratio(b, u) < st->f[3]) {
            sh_kit_apply_protect(b, u->slot, st->f[2], SH_KIT_PROTECT_TICK_HOLD, u->slot);
        }
    }
}

static void utage_on_damaged(ShBattle *b, ShHookCtx *hc, void *ud) {
    ShOpKitState *st = (ShOpKitState *)ud;
    if (!b || !hc || !st || hc->source_slot != st->unit_slot || !(st->f[4] > 0.0)) return;
    if (k_valid(b, hc->target_slot) && b->units[hc->target_slot].side == SH_SIDE_ENEMY) {
        sh_prof_musha_on_hit(b, st->unit_slot, st->f[4]);
    }
}

static void utage_tick(ShBattle *b, ShHookCtx *hc, void *ud) {
    (void)hc;
    ShOpKitState *st = (ShOpKitState *)ud;
    if (!b || !st || !k_valid(b, st->unit_slot)) return;
    ShUnit *u = &b->units[st->unit_slot];
    if (!sh_kit_unit_up(u)) return;

    double max_as = st->f[0], min_hp = st->f[1];
    if (max_as > 0.0 && min_hp < 1.0) {
        double r = (1.0 - k_hp_ratio(b, u)) / (1.0 - min_hp);
        if (r < 0.0) r = 0.0;
        if (r > 1.0) r = 1.0;
        double v = max_as * r;
        if (fabs(v - st->f[5]) >= 0.5) {
            st->f[5] = v;
            if (v < 0.5) {
                sh_kit_remove_buff_tag(b, u->slot, "utage:serious");
            } else {
                ShKitBuffSpec asb;
                memset(&asb, 0, sizeof(asb));
                asb.aspd = v;
                sh_kit_add_buff(b, u->slot, u->slot, "utage:serious", &asb);
            }
        }
    }
    if (st->f[2] > 0.0 && st->f[3] > 0.0 && k_hp_ratio(b, u) < st->f[3]) {
        sh_kit_apply_protect(b, u->slot, st->f[2], SH_KIT_PROTECT_TICK_HOLD, u->slot);
    }
}

static bool kit_1_18_utage(ShBattle *b, ShUnit *u, ShOpKitCtx *ctx) {
    ShOpKitState *st = ctx->st;
    st->f[0] = sh_kit_talent_bb(u, 0, "min_attack_speed", 75.0);
    st->f[1] = sh_kit_talent_bb(u, 0, "min_hp_ratio", 0.4);
    st->f[2] = sh_kit_talent_bb(u, 0, "damage_resistance", 0.0);
    st->f[3] = sh_kit_talent_bb(u, 0, "hp_ratio", 0.0);
    st->f[4] = sh_kit_trait_bb(u, "value", 50.0);
    st->f[5] = -1.0;
    st->i[15] = -1;
    st->i[1] = k_is_skill(ctx, "skchr_utage_1") ? 1 : 0;

    ShKitBuffSpec sb;
    memset(&sb, 0, sizeof(sb));
    if (st->i[1]) {
        sb.def_pct = sh_kit_bb(u, "def", 1.3);
        sb.hp_regen_ratio = sh_kit_bb(u, "hp_recovery_per_sec_by_max_hp_ratio", 0.07);
        sb.block_cnt = -99.0;
        sb.flags = SH_FLAG_DISARM;
        sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_TIME,
                                    k_sp_cost(u, 15.0), k_init_sp(u, 3.0), k_dur(u, 8.0),
                                    &sb, utage_s1_start, NULL, NULL, st);
    } else {
        sb.atk_pct = sh_kit_bb(u, "atk", 0.65);
        sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_NEVER, SH_SP_NONE,
                                    0.0, 0.0, k_dur(u, 14.0),
                                    &sb, utage_s2_start, utage_s2_end, NULL, st);
        k_on(ctx, SH_HOOK_DEPLOY, k_on_deploy_autocast, 0);
        k_on(ctx, SH_HOOK_BATTLE_START, k_on_deploy_autocast, 0);
        if (sh_kit_unit_up(u)) k_try_deploy_cast(b, u, st);
    }
    k_on(ctx, SH_HOOK_HIT, utage_on_hit, 0);
    k_on(ctx, SH_HOOK_DAMAGED, utage_on_damaged, 0);
    k_on(ctx, SH_HOOK_TICK, utage_tick, 0);
    return true;
}

/* -------------------------------------------------------------------------
 * 1_19 野鬃 (char_496_wildmn) — Directional push S2 + deploy cost cut + CHG-X
 * ------------------------------------------------------------------------- */
static const int32_t k_wildmn_s2_grid[6] = { 0, 0,  0, 1,  0, 2 };

static void wildmn_on_damaged(ShBattle *b, ShHookCtx *hc, void *ud) {
    ShOpKitState *st = (ShOpKitState *)ud;
    if (!b || !hc || !st || st->i[0] != 0 || hc->source_slot != st->unit_slot) return;
    if (!k_valid(b, hc->target_slot)) return;
    ShUnit *e = &b->units[hc->target_slot];
    if (e->side != SH_SIDE_ENEMY || !e->alive) return;
    ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
    if (!rt || !sh_kit_skill_active(rt, st->unit_slot)) return;
    ShUnit *u = &b->units[st->unit_slot];
    int32_t dr = 0, dc = 0;
    sh_dir_vec((ShDir)u->dir, &dr, &dc);
    bool behind = ((e->x - u->x) * (double)dc + (e->y - u->y) * (double)dr) < 0.0;
    int32_t force = (int32_t)floor(sh_kit_bb(u, "attack@force", 1.0));
    sh_kit_push_from(b, u->slot, e->slot, u->x, u->y, force, true, behind);
}

static void wildmn_on_deploy(ShBattle *b, ShHookCtx *hc, void *ud) {
    ShOpKitState *st = (ShOpKitState *)ud;
    if (!b || !hc || !st || !k_valid(b, st->unit_slot)) return;
    ShUnit *u = &b->units[st->unit_slot];
    if (hc->unit_slot == st->unit_slot) {
        st->i[1]++;
        if (st->i[2] == 0 && st->i[1] > 1) return;
        double cut = st->f[0];
        if (!(cut > 0.0)) return;
        for (int32_t i = 0; i < b->ally_count; i++) {
            int32_t s = b->ally_slots[i];
            if (s == u->slot) continue;
            ShUnit *a = &b->units[s];
            if (a->kind != SH_KIND_OP || a->player_idx != u->player_idx || a->alive || a->removed) continue;
            ShUnitBase *ab = k_base_mut(b, a);
            if (ab && ab->cost > 0.0) {
                double d = cut < ab->cost ? cut : ab->cost;
                ab->cost -= d;
            }
        }
    }
}

static bool kit_1_19_wildmn(ShBattle *b, ShUnit *u, ShOpKitCtx *ctx) {
    ShOpKitState *st = ctx->st;
    st->f[0] = fabs(sh_kit_talent_bb(u, 0, "value", -1.0));
    st->i[2] = (int32_t)floor(sh_kit_talent_bb(u, 0, "flag", 0.0));
    st->i[15] = -1;
    st->i[0] = k_is_skill(ctx, "skchr_wildmn_1") ? 1 : 0;

    ShKitBuffSpec sb;
    memset(&sb, 0, sizeof(sb));
    if (st->i[0]) {
        sb.aspd = sh_kit_bb(u, "attack_speed", 80.0);
        sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_NEVER, SH_SP_NONE,
                                    0.0, 0.0, k_dur(u, 20.0),
                                    &sb, NULL, NULL, NULL, st);
        k_on(ctx, SH_HOOK_DEPLOY, k_on_deploy_autocast, 0);
        k_on(ctx, SH_HOOK_BATTLE_START, k_on_deploy_autocast, 0);
        if (sh_kit_unit_up(u)) k_try_deploy_cast(b, u, st);
    } else {
        sb.atk_pct = sh_kit_bb(u, "atk", 0.45);
        ShSkillRuntime *sk = sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_ACTIVE_RANGE, SH_SP_TIME,
                                                         k_sp_cost(u, 40.0), k_init_sp(u, 20.0), k_dur(u, 20.0),
                                                         &sb, NULL, NULL, NULL, st);
        k_set_skill_range(sk, k_wildmn_s2_grid, 3);
        k_on(ctx, SH_HOOK_DAMAGED, wildmn_on_damaged, 0);
    }
    k_on(ctx, SH_HOOK_DEPLOY, wildmn_on_deploy, 0);

    double dp_kill = sh_kit_trait_bb(u, "cost", 1.0);
    if (dp_kill > 0.0) {
        ShTraitModSpec tm;
        memset(&tm, 0, sizeof(tm));
        tm.kind = SH_TRAIT_MOD_DP_ON_KILL;
        tm.value = dp_kill;
        sh_kit_install_trait_mod(ctx->rt, u->slot, &tm);
    }
    return true;
}

/* -------------------------------------------------------------------------
 * 1_20 雷蛇 (char_107_liskam) — Multi-target Arts+Stun S2 + SP battery + Barrier S1
 * ------------------------------------------------------------------------- */
static void liskam_s2_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *ud) {
    (void)sk;
    ShOpKitState *st = (ShOpKitState *)ud;
    ShAttackProfile *p = k_prof_mut(b, u);
    if (p && st) {
        st->i[0] = (int32_t)p->dmg_type;
        st->i[1] = p->max_targets;
        p->dmg_type = SH_DMG_ARTS;
        int32_t mt = (int32_t)floor(sh_kit_bb(u, "attack@max_target", 3.0));
        p->max_targets = mt > 1 ? mt : 1;
    }
}

static void liskam_s2_end(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, ShSkillEndReason reason, void *ud) {
    (void)sk;
    ShOpKitState *st = (ShOpKitState *)ud;
    ShAttackProfile *p = k_prof_mut(b, u);
    if (p && st) {
        p->dmg_type = (uint8_t)st->i[0];
        if (st->i[1] > 0) p->max_targets = st->i[1];
    }
    double self_stun = sh_kit_bb(u, "stun", 5.0);
    if (reason == SH_SK_END_DURATION && u->alive && self_stun > 0.0) {
        sh_kit_apply_status(b, u->slot, u->slot, SH_STATUS_STUN, self_stun, 0.0);
    }
}

static void liskam_s1_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *ud) {
    (void)ud;
    sh_kit_add_barrier(b, u->slot, u->slot, "liskam:block", 1, sk->duration + 0.05, 0);
}

static void liskam_s1_end(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, ShSkillEndReason reason, void *ud) {
    (void)sk; (void)reason; (void)ud;
    sh_kit_remove_buff_tag(b, u->slot, "liskam:block");
}

static void liskam_on_damaged(ShBattle *b, ShHookCtx *hc, void *ud) {
    ShOpKitState *st = (ShOpKitState *)ud;
    if (!b || !hc || !st || !k_valid(b, st->unit_slot)) return;
    ShUnit *u = &b->units[st->unit_slot];
    ShKitRuntime *rt = sh_kit_runtime_for_battle(b);

    /* S2 on-hit stun chance */
    if (st->i[2] == 0 && hc->source_slot == st->unit_slot && k_valid(b, hc->target_slot) &&
        b->units[hc->target_slot].side == SH_SIDE_ENEMY && b->units[hc->target_slot].alive &&
        rt && sh_kit_skill_active(rt, st->unit_slot)) {
        double p = sh_kit_bb(u, "attack@buff_prob", 0.15);
        double stun = sh_kit_bb(u, "attack@stun", 1.0);
        if (p > 0.0 && stun > 0.0 && sh_rng_chance(&b->rng, p)) {
            sh_kit_apply_status(b, hc->target_slot, u->slot, SH_STATUS_STUN, stun, 0.0);
        }
    }

    /* Talent 0: Tactical Defense — when hurt, +SP to self and 1 random adjacent ally */
    if (hc->target_slot == st->unit_slot && hc->amount > 0.0 && hc->dmg_type != SH_DMG_ELEMENTAL &&
        sh_kit_unit_up(u) && st->f[0] > 0.0 && rt) {
        sh_kit_grant_sp(rt, u->slot, st->f[0], SH_SP_REASON_GRANT);
        int32_t mates[SH_MAX_ALLIES];
        int32_t mn = sh_kit_allies_in_range(b, u->slot, SH_KIT_GRID_N4, 4, true, false, mates, SH_MAX_ALLIES);
        int32_t elig[SH_MAX_ALLIES];
        int32_t en = 0;
        for (int32_t i = 0; i < mn; i++) {
            int32_t as = mates[i];
            if (sh_kit_skill_rt(rt, as) != NULL || b->units[as].has_skill) elig[en++] = as;
        }
        int32_t pick = sh_kit_pick_random_target(b, elig, en);
        if (pick >= 0) sh_kit_grant_sp(rt, pick, st->f[0], SH_SP_REASON_GRANT);
    }
}

static bool kit_1_20_liskam(ShBattle *b, ShUnit *u, ShOpKitCtx *ctx) {
    ShOpKitState *st = ctx->st;
    st->f[0] = sh_kit_talent_bb(u, 0, "sp", 1.0);
    st->i[2] = k_is_skill(ctx, "skchr_liskam_1") ? 1 : 0;

    ShKitBuffSpec sb;
    memset(&sb, 0, sizeof(sb));
    if (st->i[2]) {
        sb.def_pct = sh_kit_bb(u, "def", 0.6);
        sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_SP_FULL, SH_SP_HIT,
                                    k_sp_cost(u, 22.0), k_init_sp(u, 0.0), k_dur(u, 8.0),
                                    &sb, liskam_s1_start, liskam_s1_end, NULL, st);
    } else {
        sb.atk_pct = sh_kit_bb(u, "atk", 1.05);
        double bat_val = sh_kit_bb(u, "base_attack_time", 0.7);
        sb.bat_pct = bat_val > 0.0 ? bat_val : 0.0;
        ShSkillRuntime *sk = sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_HIT,
                                    k_sp_cost(u, 41.0), k_init_sp(u, 0.0), k_dur(u, 20.0),
                                    &sb, liskam_s2_start, liskam_s2_end, NULL, st);
        if (sk) sk->manual = true;
    }
    k_on(ctx, SH_HOOK_DAMAGED, liskam_on_damaged, 0);

    double t1_res = sh_kit_talent_bb(u, 1, "magic_resistance", 0.0);
    if (t1_res != 0.0) {
        ShKitBuffSpec rb;
        memset(&rb, 0, sizeof(rb));
        rb.res_flat = t1_res;
        rb.persist = true;
        sh_kit_add_buff(b, u->slot, u->slot, "talent:liskam", &rb);
    }
    if (ctx->golden && ctx->module_id != NULL) {
        sh_kit_register_reveal_aura(ctx->rt, u->slot, 0.2);
    }
    return true;
}

/* =========================================================================
 * TIER 2 OPERATORS (19 Kits: chess_char_2_01 .. chess_char_2_19)
 * ========================================================================= */

/* -------------------------------------------------------------------------
 * 2_01 送葬人 (char_279_excu) — Double-shot S2 + flat DEF ignore talent
 * ------------------------------------------------------------------------- */
static void excu_s2_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *ud) {
    (void)sk;
    ShOpKitState *st = (ShOpKitState *)ud;
    ShAttackProfile *p = k_prof_mut(b, u);
    if (p && st) { st->i[0] = p->multi_hit; p->multi_hit = 2; }
}

static void excu_s2_end(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, ShSkillEndReason reason, void *ud) {
    (void)sk; (void)reason;
    ShOpKitState *st = (ShOpKitState *)ud;
    ShAttackProfile *p = k_prof_mut(b, u);
    if (p && st && st->i[0] > 0) p->multi_hit = st->i[0];
}

static void excu_s1_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *ud) {
    (void)sk;
    ShOpKitState *st = (ShOpKitState *)ud;
    ShAttackProfile *p = k_prof_mut(b, u);
    if (p && st) {
        st->f[0] = p->dmg_mul;
        p->dmg_mul = sh_kit_trait_bb(u, "atk_scale", 1.5);
    }
}

static void excu_s1_end(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, ShSkillEndReason reason, void *ud) {
    (void)sk; (void)reason;
    ShOpKitState *st = (ShOpKitState *)ud;
    ShAttackProfile *p = k_prof_mut(b, u);
    if (p && st && st->f[0] > 0.0) p->dmg_mul = st->f[0];
}

static bool kit_2_01_excu(ShBattle *b, ShUnit *u, ShOpKitCtx *ctx) {
    ShOpKitState *st = ctx->st;
    ShKitBuffSpec sb;
    memset(&sb, 0, sizeof(sb));
    if (k_is_skill(ctx, "skchr_excu_1")) {
        sb.atk_pct = sh_kit_bb(u, "atk", 0.35);
        sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_TIME,
                                    k_sp_cost(u, 45.0), k_init_sp(u, 15.0), k_dur(u, 28.0),
                                    &sb, excu_s1_start, excu_s1_end, NULL, st);
    } else {
        sb.bat_pct = sh_kit_bat_mod(sh_kit_bb(u, "base_attack_time", -0.5), k_unit_bat(b, u), false);
        sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_TIME,
                                    k_sp_cost(u, 77.0), k_init_sp(u, 25.0), k_dur(u, 16.0),
                                    &sb, excu_s2_start, excu_s2_end, NULL, st);
    }
    double def_ign = sh_kit_talent_bb(u, 0, "def_penetrate_fixed", 95.0);
    if (def_ign > 0.0) {
        ShKitBuffSpec tb;
        memset(&tb, 0, sizeof(tb));
        tb.def_ignore_flat = def_ign;
        tb.persist = true;
        sh_kit_add_buff(b, u->slot, u->slot, "talent:excu", &tb);
    }
    return true;
}

/* -------------------------------------------------------------------------
 * 2_02 赫默 (char_108_silent) — Heal Drone summon + Medic ASPD aura + PHY-Y
 * ------------------------------------------------------------------------- */
static void silent_s2_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *ud) {
    (void)sk;
    ShOpKitState *st = (ShOpKitState *)ud;
    ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
    if (!rt || !st) return;
    int32_t cap = st->i[0] > 0 ? st->i[0] : 1;
    if (sh_kit_count_tokens(rt, u->slot, SH_TOK_HEAL_DRONE) >= cap) return;

    int32_t tr = u->tile_r, tc = u->tile_c;
    (void)sh_kit_free_tile_around(b, u, false, false, &tr, &tc);
    double heal_amt = sh_unit_stats_fast(b, u)->atk;
    int32_t dslot = sh_kit_spawn_drone(rt, u->slot, tr, tc, true, 10.0, heal_amt, 1.5, 0.5);
    if (dslot >= 0) sh_kit_link_unit(st, dslot);
}

static void silent_tick(ShBattle *b, ShHookCtx *hc, void *ud) {
    (void)hc;
    ShOpKitState *st = (ShOpKitState *)ud;
    if (!b || !st || st->i[1] != 0 || !k_valid(b, st->unit_slot)) return;
    ShUnit *u = &b->units[st->unit_slot];
    if (!sh_kit_unit_up(u)) return;
    ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
    if (!rt) return;
    int32_t cap = st->i[0] > 0 ? st->i[0] : 1;
    bool full = sh_kit_count_tokens(rt, u->slot, SH_TOK_HEAL_DRONE) >= cap;
    ShKitBuffSpec nsp;
    memset(&nsp, 0, sizeof(nsp));
    nsp.flags = SH_FLAG_NO_SP;
    sh_kit_hold_buff(b, u->slot, u->slot, "silent:stockFull", full, &nsp);
}

static void silent_on_heal(ShBattle *b, ShHookCtx *hc, void *ud) {
    ShOpKitState *st = (ShOpKitState *)ud;
    if (!b || !hc || !st || hc->source_slot != st->unit_slot || !k_valid(b, hc->target_slot)) return;
    if (st->f[0] != 1.0 && b->units[hc->target_slot].ground) {
        hc->amount *= st->f[0];
    }
}

static bool kit_2_02_silent(ShBattle *b, ShUnit *u, ShOpKitCtx *ctx) {
    (void)b;
    ShOpKitState *st = ctx->st;
    st->i[0] = (int32_t)floor(sh_kit_bb(u, "cnt", 1.0));
    if (st->i[0] < 1) st->i[0] = 1;
    st->f[0] = sh_kit_trait_bb(u, "heal_scale", 1.0);
    st->i[1] = k_is_skill(ctx, "skcom_heal_up[3]") ? 1 : 0;

    if (st->i[1]) {
        ShKitBuffSpec sb;
        memset(&sb, 0, sizeof(sb));
        sb.atk_pct = sh_kit_bb(u, "atk", 0.55);
        sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_ALLY_LOW_HP, SH_SP_TIME,
                                    k_sp_cost(u, 35.0), k_init_sp(u, 20.0), k_dur(u, 30.0),
                                    &sb, NULL, NULL, NULL, st);
    } else {
        sh_kit_setup_skill_instant(ctx->rt, u->slot, SH_TRIG_SP_FULL, SH_SP_TIME,
                                   k_sp_cost(u, 26.0), k_init_sp(u, 0.0), false,
                                   silent_s2_start, NULL, st);
        k_on(ctx, SH_HOOK_TICK, silent_tick, 0);
    }

    double aspd_aura = sh_kit_talent_bb(u, 0, "attack_speed", 8.0);
    if (aspd_aura > 0.0) {
        ShKitAuraCfg ac;
        memset(&ac, 0, sizeof(ac));
        ac.key = "talent:silent";
        ac.target_side = SH_SIDE_ALLY;
        ac.area = SH_AURA_AREA_GLOBAL;
        ac.interval = 0.5;
        ac.buff_duration = 0.6;
        ac.include_self = true;
        ac.ops_only = true;
        ac.strongest_only = true;
        ac.spec.aspd = aspd_aura;
        ac.spec.value = aspd_aura;
        sh_kit_register_aura(ctx->rt, u->slot, &ac);
    }
    if (st->f[0] != 1.0) k_on(ctx, SH_HOOK_HEAL, silent_on_heal, 0);
    return true;
}

/* -------------------------------------------------------------------------
 * 2_03 崖心 (char_173_slchan) — Pull + True Dmg + Stun + Unblocked buff + HOK-X
 * ------------------------------------------------------------------------- */
static const int32_t k_slchan_s2_grid[20] = {
     1, 1,  1, 2,  1, 3,
     0, 0,  0, 1,  0, 2,  0, 3,
    -1, 1, -1, 2, -1, 3
};

static void slchan_s2_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *ud) {
    (void)sk; (void)ud;
    int32_t max_t = (int32_t)floor(sh_kit_bb(u, "max_target", 2.0));
    if (max_t < 1) max_t = 1;
    int32_t force = (int32_t)floor(sh_kit_bb(u, "force", 1.0));
    double scale = sh_kit_bb(u, "atk_scale", 1.5);
    double stun = sh_kit_bb(u, "stun", 1.5);
    double hok_val = sh_kit_trait_bb(u, "value", 0.0);
    double hok_dist = sh_kit_trait_bb(u, "dist", 1.0);
    if (hok_dist < 0.01) hok_dist = 0.01;

    int32_t foes[16];
    int32_t fn = sh_kit_pick_n_targets(b, u->slot, k_slchan_s2_grid, 10, SH_SORT_NEAREST_GOAL,
                                       max_t < 16 ? max_t : 16, true, false, foes);
    for (int32_t i = 0; i < fn; i++) {
        int32_t es = foes[i];
        double moved = sh_kit_pull_to_front(b, u->slot, es, force);
        if (moved > 0.0 && hok_val > 0.0 && b->units[es].alive) {
            ShKitDmgOpts ho;
            sh_kit_dmg_opts_default(&ho, SH_DMG_ARTS, 0.0);
            ho.flat_amount = hok_val * moved / hok_dist;
            ho.is_skill = true;
            ho.bypass_dodge = true;
            sh_kit_deal_damage(b, u->slot, es, &ho);
        }
        if (!b->units[es].alive) continue;
        ShKitDmgOpts o;
        sh_kit_dmg_opts_default(&o, SH_DMG_TRUE, scale);
        o.is_skill = true;
        sh_kit_deal_damage(b, u->slot, es, &o);
        if (b->units[es].alive && stun > 0.0) {
            sh_kit_apply_status(b, es, u->slot, SH_STATUS_STUN, stun, 0.0);
        }
    }
}

static void slchan_s1_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *ud) {
    (void)sk; (void)ud;
    int32_t force = (int32_t)floor(sh_kit_bb(u, "force", 1.0));
    double scale = sh_kit_bb(u, "atk_scale", 1.25);
    int32_t foes[1];
    if (sh_kit_pick_n_targets(b, u->slot, NULL, 0, SH_SORT_NEAREST_GOAL, 1, true, false, foes) == 1) {
        sh_kit_pull_to_front(b, u->slot, foes[0], force);
        if (b->units[foes[0]].alive) {
            ShKitDmgOpts o;
            sh_kit_dmg_opts_default(&o, SH_DMG_ARTS, scale);
            o.is_skill = true;
            sh_kit_deal_damage(b, u->slot, foes[0], &o);
        }
    }
}

static void slchan_tick(ShBattle *b, ShHookCtx *hc, void *ud) {
    (void)hc;
    ShOpKitState *st = (ShOpKitState *)ud;
    if (!b || !st || !k_valid(b, st->unit_slot)) return;
    ShUnit *u = &b->units[st->unit_slot];
    bool want = sh_kit_unit_up(u) && u->blocking_count == 0;
    ShKitBuffSpec hb;
    memset(&hb, 0, sizeof(hb));
    hb.atk_pct = st->f[0];
    hb.def_pct = st->f[1];
    sh_kit_hold_buff(b, u->slot, u->slot, "slchan:hunter", want, &hb);
}

static bool kit_2_03_slchan(ShBattle *b, ShUnit *u, ShOpKitCtx *ctx) {
    (void)b;
    ShOpKitState *st = ctx->st;
    st->f[0] = sh_kit_talent_bb(u, 0, "atk", 0.08);
    st->f[1] = sh_kit_talent_bb(u, 0, "def", 0.08);

    if (k_is_skill(ctx, "skchr_slchan_1")) {
        sh_kit_setup_skill_instant(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_TIME,
                                   k_sp_cost(u, 6.0), k_init_sp(u, 0.0), false,
                                   slchan_s1_start, NULL, st);
    } else {
        ShSkillRuntime *sk = sh_kit_setup_skill_instant(ctx->rt, u->slot, SH_TRIG_SKILL_RANGE, SH_SP_TIME,
                                                        k_sp_cost(u, 22.0), k_init_sp(u, 10.0), false,
                                                        slchan_s2_start, NULL, st);
        k_set_skill_range(sk, k_slchan_s2_grid, 10);
    }
    if (st->f[0] != 0.0 || st->f[1] != 0.0) k_on(ctx, SH_HOOK_TICK, slchan_tick, 0);
    return true;
}

/* -------------------------------------------------------------------------
 * 2_04 小满 (char_4122_grabds) — Sleep+Multi-target S2 + ASPD/Sluggish + DEC-X
 * ------------------------------------------------------------------------- */
static const int32_t k_grabds_s2_grid[24] = {
     1, -1,  1, 0,  1, 1,  1, 2,
     0, -1,  0, 0,  0, 1,  0, 2,
    -1, -1, -1, 0, -1, 1, -1, 2
};

static void grabds_s2_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *ud) {
    (void)sk;
    ShOpKitState *st = (ShOpKitState *)ud;
    int32_t n = (int32_t)floor(sh_kit_bb(u, "max_target", 3.0));
    if (n < 1) n = 1;
    double sleep_dur = sh_kit_bb(u, "sleep", 4.0);

    ShAttackProfile *p = k_prof_mut(b, u);
    if (p && st) { st->i[0] = p->max_targets; p->max_targets = n; }

    if (sleep_dur > 0.0) {
        ShKitBuffSpec dis;
        memset(&dis, 0, sizeof(dis));
        dis.flags = SH_FLAG_DISARM;
        sh_kit_add_timed_buff(b, u->slot, u->slot, "grabds:quiet", sleep_dur, &dis);

        int32_t foes[16];
        int32_t fn = sh_kit_pick_n_targets(b, u->slot, k_grabds_s2_grid, 12, SH_SORT_NEAREST_GOAL,
                                           n < 16 ? n : 16, true, false, foes);
        for (int32_t i = 0; i < fn; i++) {
            sh_kit_apply_status(b, foes[i], u->slot, SH_STATUS_SLEEP, sleep_dur, 0.0);
        }
    }
}

static void grabds_s2_end(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, ShSkillEndReason reason, void *ud) {
    (void)sk; (void)reason;
    ShOpKitState *st = (ShOpKitState *)ud;
    sh_kit_remove_buff_tag(b, u->slot, "grabds:quiet");
    ShAttackProfile *p = k_prof_mut(b, u);
    if (p && st && st->i[0] > 0) p->max_targets = st->i[0];
}

static void grabds_s1_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *ud) {
    (void)sk; (void)ud;
    double scale = sh_kit_bb(u, "atk_scale", 1.4);
    int32_t foes[2];
    int32_t fn = sh_kit_pick_n_targets(b, u->slot, NULL, 0, SH_SORT_NEAREST_GOAL, 2, true, false, foes);
    ShKitDmgOpts o;
    sh_kit_dmg_opts_default(&o, SH_DMG_ARTS, scale);
    o.is_skill = true;
    for (int32_t i = 0; i < fn; i++) {
        sh_kit_deal_damage(b, u->slot, foes[i], &o);
    }
}

static void grabds_on_damaged(ShBattle *b, ShHookCtx *hc, void *ud) {
    ShOpKitState *st = (ShOpKitState *)ud;
    if (!b || !hc || !st || hc->source_slot != st->unit_slot || !k_valid(b, hc->target_slot)) return;
    ShUnit *e = &b->units[hc->target_slot];
    if (e->side == SH_SIDE_ENEMY && e->alive && st->f[0] > 0.0) {
        sh_kit_apply_status(b, hc->target_slot, st->unit_slot, SH_STATUS_SLUGGISH, st->f[0], 0.0);
    }
}

static bool kit_2_04_grabds(ShBattle *b, ShUnit *u, ShOpKitCtx *ctx) {
    ShOpKitState *st = ctx->st;
    st->f[0] = sh_kit_trait_bb(u, "sluggish", 0.8);
    st->f[2] = sh_kit_module_bb(u, "sp_recovery_per_sec", 0.0);

    if (k_is_skill(ctx, "skchr_grabds_1")) {
        int32_t ch = (int32_t)floor(sh_kit_bb(u, "ct", 2.0));
        sh_kit_setup_skill_charges(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_TIME,
                                   k_sp_cost(u, 7.0), k_init_sp(u, 0.0), ch > 1 ? ch : 2, false,
                                   grabds_s1_start, NULL, NULL, st);
    } else {
        ShKitBuffSpec sb;
        memset(&sb, 0, sizeof(sb));
        sb.aspd = sh_kit_bb(u, "attack_speed", 45.0);
        ShSkillRuntime *sk = sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_SKILL_RANGE, SH_SP_TIME,
                                                         k_sp_cost(u, 30.0), k_init_sp(u, 5.0), k_dur(u, 14.0),
                                                         &sb, grabds_s2_start, grabds_s2_end, NULL, st);
        k_set_skill_range(sk, k_grabds_s2_grid, 12);
    }

    double t_aspd = sh_kit_talent_bb(u, 0, "attack_speed", 8.0);
    if (t_aspd != 0.0) {
        ShKitBuffSpec tb;
        memset(&tb, 0, sizeof(tb));
        tb.aspd = t_aspd;
        tb.persist = true;
        sh_kit_add_buff(b, u->slot, u->slot, "talent:grabds", &tb);
    }
    k_on(ctx, SH_HOOK_DAMAGED, grabds_on_damaged, 0);
    if (st->f[2] > 0.0) k_on(ctx, SH_HOOK_TICK, podego_decx_tick, 0);
    return true;
}

/* -------------------------------------------------------------------------
 * 2_05 哈洛德 (char_4114_harold) — Wandering medic elem heal + elem resistance
 * ------------------------------------------------------------------------- */
static void harold_on_heal(ShBattle *b, ShHookCtx *hc, void *ud) {
    ShOpKitState *st = (ShOpKitState *)ud;
    if (!b || !hc || !st || hc->source_slot != st->unit_slot || !k_valid(b, hc->target_slot)) return;
    ShUnit *u = &b->units[st->unit_slot];
    ShUnit *a = &b->units[hc->target_slot];
    if (a->side != SH_SIDE_ALLY || !a->alive) return;
    double ep_ratio = st->f[1];
    if (!(ep_ratio > 0.0)) return;
    ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
    double mul = 1.0;
    if (st->i[0] == 0 && rt && sh_kit_skill_active(rt, u->slot) &&
        sh_kit_elem_load(a) > SH_ELEMENT_GAUGE_MAX * 0.5) {
        mul = st->f[2] > 1.0 ? st->f[2] : 1.0;
    }
    sh_kit_heal_elem(b, a->slot, SH_ELEM_COUNT, sh_unit_stats_fast(b, u)->atk * ep_ratio * mul);
}

static void harold_on_elem_hit(ShBattle *b, ShHookCtx *hc, void *ud) {
    ShOpKitState *st = (ShOpKitState *)ud;
    if (!b || !hc || !st || !k_valid(b, st->unit_slot) || !k_valid(b, hc->target_slot)) return;
    ShUnit *u = &b->units[st->unit_slot];
    ShUnit *a = &b->units[hc->target_slot];
    double r = st->f[0];
    if (!(r > 0.0) || !sh_kit_unit_up(u) || a->side != SH_SIDE_ALLY) return;
    if (!(sh_kit_elem_load(a) > SH_ELEMENT_GAUGE_MAX * 0.5)) return;

    /* Check ally is inside Harold's range */
    int32_t allies[SH_MAX_ALLIES];
    int32_t an = sh_kit_allies_in_range(b, u->slot, NULL, 0, false, false, allies, SH_MAX_ALLIES);
    bool in_rng = false;
    for (int32_t i = 0; i < an; i++) {
        if (allies[i] == a->slot) { in_rng = true; break; }
    }
    if (!in_rng) return;

    /* Strongest Harold cut only via hc->value */
    double prev = hc->value;
    if (r <= prev) return;
    hc->mul *= (1.0 - r) / (1.0 - prev);
    hc->value = r;
}

static bool kit_2_05_harold(ShBattle *b, ShUnit *u, ShOpKitCtx *ctx) {
    (void)b;
    ShOpKitState *st = ctx->st;
    double r = sh_kit_talent_bb(u, 0, "ep_damage_resistance", 0.15);
    if (r < 0.0) r = 0.0;
    if (r > 1.0) r = 1.0;
    st->f[0] = r;
    st->f[1] = sh_kit_trait_bb(u, "ep_heal_ratio", 0.5);
    st->f[2] = sh_kit_bb(u, "trait_scale", 1.6);
    st->i[0] = k_is_skill(ctx, "skcom_heal_up[3]") ? 1 : 0;

    ShKitBuffSpec sb;
    memset(&sb, 0, sizeof(sb));
    if (st->i[0]) {
        sb.atk_pct = sh_kit_bb(u, "atk", 0.55);
        sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_ALLY_LOW_HP, SH_SP_TIME,
                                    k_sp_cost(u, 35.0), k_init_sp(u, 20.0), k_dur(u, 30.0),
                                    &sb, NULL, NULL, NULL, st);
    } else {
        sb.aspd = sh_kit_bb(u, "attack_speed", 55.0);
        sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_ALLY_LOW_HP, SH_SP_TIME,
                                    k_sp_cost(u, 37.0), k_init_sp(u, 13.0), k_dur(u, 25.0),
                                    &sb, NULL, NULL, NULL, st);
    }
    k_on(ctx, SH_HOOK_HEAL, harold_on_heal, 0);
    if (st->f[0] > 0.0) k_on(ctx, SH_HOOK_ELEMENT_HIT, harold_on_elem_hit, 20);
    return true;
}

/* -------------------------------------------------------------------------
 * 2_06 莎草 (char_4139_papyrs) — Chain heal + Shield talent + S2 lock-ally
 * ------------------------------------------------------------------------- */
static void papyrs_s1_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *ud) {
    (void)sk;
    ShOpKitState *st = (ShOpKitState *)ud;
    double hs = sh_kit_bb(u, "heal_scale", 1.6);
    double amt = sh_unit_stats_fast(b, u)->atk * hs;
    st->i[2] = 1; /* signal boosted shield */
    sh_kit_heal_lowest(b, u->slot, 0.0, true, 3, amt, false, 0.0, false, 1.0, NULL, NULL);
    st->i[2] = 0;
}

static void papyrs_s2_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *ud) {
    ShOpKitState *st = (ShOpKitState *)ud;
    int32_t lock = k_highest_hp_ally_in_range(b, u->slot, true, true);
    if (lock < 0) {
        st->i[0] = -1;
        sh_skill_rt_end(sk, b, u, SH_SK_END_MANUAL);
        sh_skill_rt_add_charge(sk, b, u, 1);
        return;
    }
    st->i[0] = lock;
    st->i[1] = b->units[lock].id;
}

static void papyrs_s2_tick(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, double dt, void *ud) {
    (void)dt;
    ShOpKitState *st = (ShOpKitState *)ud;
    if (st->i[0] < 0 || !k_valid(b, st->i[0]) || b->units[st->i[0]].id != st->i[1] ||
        !sh_kit_unit_up(&b->units[st->i[0]])) {
        sh_skill_rt_end(sk, b, u, SH_SK_END_MANUAL);
    }
}

static void papyrs_s2_end(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, ShSkillEndReason reason, void *ud) {
    (void)sk; (void)b; (void)u; (void)reason;
    ShOpKitState *st = (ShOpKitState *)ud;
    st->i[0] = -1;
    st->i[1] = -1;
}

static void papyrs_on_heal(ShBattle *b, ShHookCtx *hc, void *ud) {
    ShOpKitState *st = (ShOpKitState *)ud;
    if (!b || !hc || !st || hc->source_slot != st->unit_slot || !(hc->amount > 0.0)) return;
    if (!k_valid(b, hc->target_slot) || !(st->f[0] > 0.0)) return;
    ShUnit *u = &b->units[st->unit_slot];
    double boost = (st->i[2] != 0) ? st->f[2] : 1.0;
    double sh = sh_unit_stats_fast(b, u)->atk * st->f[0] * boost;
    sh_kit_add_shield(b, hc->target_slot, u->slot, "papyrs:shield", sh, st->f[1], 0);
}

static bool kit_2_06_papyrs(ShBattle *b, ShUnit *u, ShOpKitCtx *ctx) {
    ShOpKitState *st = ctx->st;
    st->i[0] = -1;
    st->i[1] = -1;
    st->f[0] = sh_kit_talent_bb(u, 0, "attack@scale", 0.12);
    st->f[1] = sh_kit_talent_bb(u, 0, "attack@shield_duration", 8.0);
    st->f[2] = sh_kit_bb(u, "shield_scale_skill", 1.5);

    if (k_is_skill(ctx, "skchr_papyrs_2")) {
        ShKitBuffSpec sb;
        memset(&sb, 0, sizeof(sb));
        sb.atk_pct = sh_kit_bb(u, "atk", 0.2);
        sb.bat_pct = sh_kit_bat_mod(sh_kit_bb(u, "base_attack_time", -1.1), k_unit_bat(b, u), false);
        ShSkillRuntime *sk = sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_TIME,
                                    k_sp_cost(u, 37.0), k_init_sp(u, 15.0), k_dur(u, 15.0),
                                    &sb, papyrs_s2_start, papyrs_s2_end, papyrs_s2_tick, st);
        if (sk) sk->manual = true;
    } else {
        sh_kit_setup_skill_charges(ctx->rt, u->slot, SH_TRIG_ALLY_LOW_HP, SH_SP_TIME,
                                   k_sp_cost(u, 9.0), k_init_sp(u, 0.0), 2, false,
                                   papyrs_s1_start, NULL, NULL, st);
    }
    if (st->f[0] > 0.0) k_on(ctx, SH_HOOK_HEAL, papyrs_on_heal, -10);
    return true;
}

/* -------------------------------------------------------------------------
 * 2_07 幽灵鲨 (char_143_ghost) — Undying S2 + self-stun + HP/regen + CEN-X
 * ------------------------------------------------------------------------- */
static void ghost_s2_end(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, ShSkillEndReason reason, void *ud) {
    (void)sk; (void)ud;
    double stun = sh_kit_bb(u, "stun", 10.0);
    if (reason != SH_SK_END_DEATH && u->alive && stun > 0.0) {
        sh_kit_apply_status(b, u->slot, u->slot, SH_STATUS_STUN, stun, 0.0);
    }
}

static void ghost_on_fatal(ShBattle *b, ShHookCtx *hc, void *ud) {
    ShOpKitState *st = (ShOpKitState *)ud;
    if (!b || !hc || !st || st->i[0] != 0) return;
    int32_t slot = hc->unit_slot >= 0 ? hc->unit_slot : hc->target_slot;
    if (slot != st->unit_slot) return;
    ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
    if (rt && sh_kit_skill_active(rt, st->unit_slot)) {
        hc->prevented = true;
        if (b->units[st->unit_slot].hp < 1.0) b->units[st->unit_slot].hp = 1.0;
    }
}

static void ghost_on_hit(ShBattle *b, ShHookCtx *hc, void *ud) {
    ShOpKitState *st = (ShOpKitState *)ud;
    if (!b || !hc || !st || hc->source_slot != st->unit_slot || !k_valid(b, hc->target_slot)) return;
    if (st->f[0] != 1.0 && b->units[hc->target_slot].side == SH_SIDE_ENEMY &&
        b->units[hc->target_slot].blocked_by >= 0) {
        hc->amount *= st->f[0];
    }
}

static bool kit_2_07_ghost(ShBattle *b, ShUnit *u, ShOpKitCtx *ctx) {
    ShOpKitState *st = ctx->st;
    st->f[0] = sh_kit_trait_bb(u, "atk_scale", 1.0);
    st->i[0] = k_is_skill(ctx, "skcom_atk_up[3]") ? 1 : 0;

    ShKitBuffSpec sb;
    memset(&sb, 0, sizeof(sb));
    if (st->i[0]) {
        sb.atk_pct = sh_kit_bb(u, "atk", 0.45);
        sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_TIME,
                                    k_sp_cost(u, 37.0), k_init_sp(u, 5.0), k_dur(u, 30.0),
                                    &sb, NULL, NULL, NULL, st);
    } else {
        sb.atk_pct = sh_kit_bb(u, "atk", 0.7);
        sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_TIME,
                                    k_sp_cost(u, 45.0), k_init_sp(u, 25.0), k_dur(u, 11.0),
                                    &sb, NULL, ghost_s2_end, NULL, st);
        k_on(ctx, SH_HOOK_FATAL, ghost_on_fatal, 10);
    }

    ShKitBuffSpec tb;
    memset(&tb, 0, sizeof(tb));
    tb.hp_pct = sh_kit_talent_bb(u, 0, "max_hp", 0.12);
    tb.hp_regen_ratio = sh_kit_talent_bb(u, 0, "hp_recovery_per_sec_by_max_hp_ratio", 0.0);
    tb.persist = true;
    sh_kit_add_buff(b, u->slot, u->slot, "talent:ghost", &tb);

    if (st->f[0] != 1.0) k_on(ctx, SH_HOOK_HIT, ghost_on_hit, 0);
    return true;
}

/* -------------------------------------------------------------------------
 * 2_08 泡泡 (char_381_bubble) — Taunt/DEF/Counter S2 + Spike debuff + PRO-X
 * ------------------------------------------------------------------------- */
static void bubble_on_damaged(ShBattle *b, ShHookCtx *hc, void *ud) {
    ShOpKitState *st = (ShOpKitState *)ud;
    if (!b || !hc || !st || st->i[1]) return;
    if (hc->target_slot != st->unit_slot || !k_valid(b, hc->source_slot)) return;
    if (hc->dmg_type == SH_DMG_ELEMENTAL) return;
    ShUnit *u = &b->units[st->unit_slot];
    ShUnit *src = &b->units[hc->source_slot];
    if (!u->alive || src->side != SH_SIDE_ENEMY || !src->alive) return;

    /* Talent 0: Spike Shield ATK debuff on attacker */
    if (st->f[0] < 0.0) {
        ShKitBuffSpec db;
        memset(&db, 0, sizeof(db));
        db.atk_pct = st->f[0];
        db.refresh = SH_REFRESH_EXTEND;
        sh_kit_add_timed_buff(b, src->slot, u->slot, "bubble:spike", st->f[1], &db);
    }

    /* S2 counter: atk_scale * DEF phys damage back to enemy */
    ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
    if (st->i[0] == 0 && rt && sh_kit_skill_active(rt, u->slot)) {
        double scale = sh_kit_bb(u, "atk_scale", 0.4);
        double amt = sh_unit_stats_fast(b, u)->def * scale;
        if (amt > 0.0) {
            ShKitDmgOpts o;
            sh_kit_dmg_opts_default(&o, SH_DMG_PHYS, 0.0);
            o.flat_amount = amt;
            o.is_skill = true;
            o.bypass_dodge = true;
            o.ignore_select = true;
            st->i[1] = 1;
            sh_kit_deal_damage(b, u->slot, src->slot, &o);
            st->i[1] = 0;
        }
    }
}

static void bubble_tick(ShBattle *b, ShHookCtx *hc, void *ud) {
    (void)hc;
    ShOpKitState *st = (ShOpKitState *)ud;
    if (!b || !st || !(st->f[2] > 0.0) || !k_valid(b, st->unit_slot)) return;
    ShUnit *u = &b->units[st->unit_slot];
    ShKitBuffSpec gb;
    memset(&gb, 0, sizeof(gb));
    gb.def_pct = st->f[2];
    sh_kit_hold_buff(b, u->slot, u->slot, "bubble:guard", sh_kit_unit_up(u) && u->blocking_count > 0, &gb);
}

static bool kit_2_08_bubble(ShBattle *b, ShUnit *u, ShOpKitCtx *ctx) {
    (void)b;
    ShOpKitState *st = ctx->st;
    st->f[0] = sh_kit_talent_bb(u, 0, "atk", -0.05);
    st->f[1] = sh_kit_talent_bb(u, 0, "duration", 5.0);
    st->f[2] = sh_kit_trait_bb(u, "def", 0.0);
    st->i[0] = k_is_skill(ctx, "skcom_def_up[2]") ? 1 : 0;

    ShKitBuffSpec sb;
    memset(&sb, 0, sizeof(sb));
    if (st->i[0]) {
        sb.def_pct = sh_kit_bb(u, "def", 0.35);
        sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_TAKE_DAMAGE, SH_SP_TIME,
                                    k_sp_cost(u, 40.0), k_init_sp(u, 5.0), k_dur(u, 35.0),
                                    &sb, NULL, NULL, NULL, st);
    } else {
        sb.def_pct = sh_kit_bb(u, "def", 0.65);
        sb.taunt = sh_kit_bb(u, "taunt_level", 1.0);
        sb.flags = SH_FLAG_DISARM;
        sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_TAKE_DAMAGE, SH_SP_TIME,
                                    k_sp_cost(u, 50.0), k_init_sp(u, 0.0), k_dur(u, 25.0),
                                    &sb, NULL, NULL, NULL, st);
    }
    k_on(ctx, SH_HOOK_DAMAGED, bubble_on_damaged, 0);
    if (st->f[2] > 0.0) k_on(ctx, SH_HOOK_TICK, bubble_tick, 0);
    return true;
}

/* -------------------------------------------------------------------------
 * 2_09 休谟斯 (char_491_humus) — Peak performance ATK S2 + Overheal barrier
 * ------------------------------------------------------------------------- */
static void humus_sync_peak(ShBattle *b, ShUnit *u, ShOpKitState *st) {
    double hr = k_hp_ratio(b, u);
    double p2_hp = sh_kit_bb(u, "humus_s_2[peak_2].peak_performance.hp_ratio", 0.8);
    double p2_atk = sh_kit_bb(u, "humus_s_2[peak_2].peak_performance.atk", 0.5);
    double p1_hp = sh_kit_bb(u, "humus_s_2[peak_1].peak_performance.hp_ratio", 0.5);
    double p1_atk = sh_kit_bb(u, "humus_s_2[peak_1].peak_performance.atk", 0.25);

    double lvl = 0.0;
    if (hr > p2_hp) lvl = p2_atk;
    else if (hr > p1_hp) lvl = p1_atk;
    if (fabs(lvl - st->f[2]) < 1e-9) return;
    st->f[2] = lvl;
    if (lvl > 0.0) {
        ShKitBuffSpec pb;
        memset(&pb, 0, sizeof(pb));
        pb.atk_pct = lvl;
        pb.visible = true;
        sh_kit_add_buff(b, u->slot, u->slot, "humus:peak", &pb);
    } else {
        sh_kit_remove_buff_tag(b, u->slot, "humus:peak");
    }
}

static void humus_s2_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *ud) {
    (void)sk;
    ShOpKitState *st = (ShOpKitState *)ud;
    st->f[2] = -1.0;
    humus_sync_peak(b, u, st);
}

static void humus_s2_tick(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, double dt, void *ud) {
    (void)sk; (void)dt;
    humus_sync_peak(b, u, (ShOpKitState *)ud);
}

static void humus_s2_end(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, ShSkillEndReason reason, void *ud) {
    (void)sk; (void)reason;
    ShOpKitState *st = (ShOpKitState *)ud;
    st->f[2] = 0.0;
    sh_kit_remove_buff_tag(b, u->slot, "humus:peak");
}

static void humus_s1_attack(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, bool *io_no_ammo, void *ud) {
    (void)sk; (void)io_no_ammo; (void)ud;
    double scale = sh_kit_bb(u, "atk_scale", 1.9);
    if (scale > 1.0) {
        int32_t foes[1];
        if (sh_kit_pick_n_targets(b, u->slot, NULL, 0, SH_SORT_NEAREST_GOAL, 1, false, true, foes) == 1) {
            ShKitDmgOpts o;
            sh_kit_dmg_opts_default(&o, SH_DMG_PHYS, scale - 1.0);
            o.is_skill = true;
            sh_kit_deal_damage(b, u->slot, foes[0], &o);
        }
    }
    double val = sh_kit_bb(u, "value", 60.0);
    if (val > 0.0 && u->alive) sh_kit_heal(b, u->slot, u->slot, val, false, 0.0, true);
}

static void humus_on_heal(ShBattle *b, ShHookCtx *hc, void *ud) {
    ShOpKitState *st = (ShOpKitState *)ud;
    if (!b || !hc || !st || hc->target_slot != st->unit_slot || !(hc->amount > 0.0)) return;
    double ratio = st->f[0];
    if (!(ratio > 0.0)) return;
    ShUnit *u = &b->units[st->unit_slot];
    const ShUnitStats *us = sh_unit_stats_fast(b, u);
    double over = hc->amount - (us->max_hp - u->hp);
    if (!(over > 0.0)) return;
    uint32_t kh = sh_key_hash("humus:recycle");
    int32_t idx = sh_unit_find_buff(b, u, kh);
    double have = (idx >= 0 && b->buff_pool) ? b->buff_pool[u->buff_ids[idx]].shield : 0.0;
    double cap = us->max_hp * ratio;
    double val = have + over;
    if (val > cap) val = cap;
    if (val > have + 1e-6) {
        sh_kit_add_shield(b, u->slot, u->slot, "humus:recycle", val, INFINITY, 0);
    }
}

static void humus_on_damaged(ShBattle *b, ShHookCtx *hc, void *ud) {
    ShOpKitState *st = (ShOpKitState *)ud;
    if (!b || !hc || !st || hc->source_slot != st->unit_slot || !(st->f[1] > 0.0)) return;
    if (k_valid(b, hc->target_slot) && b->units[hc->target_slot].side == SH_SIDE_ENEMY) {
        sh_kit_heal(b, st->unit_slot, st->unit_slot, st->f[1], false, 0.0, true);
    }
}

static bool kit_2_09_humus(ShBattle *b, ShUnit *u, ShOpKitCtx *ctx) {
    (void)b;
    ShOpKitState *st = ctx->st;
    st->f[0] = sh_kit_talent_bb(u, 0, "max_hp_ratio", 0.64);
    st->f[1] = sh_kit_trait_bb(u, "value", 50.0);

    if (k_is_skill(ctx, "skchr_humus_1")) {
        sh_kit_setup_skill_instant(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_ATTACK,
                                   k_sp_cost(u, 4.0), k_init_sp(u, 0.0), true,
                                   NULL, humus_s1_attack, st);
    } else {
        ShKitBuffSpec sb;
        memset(&sb, 0, sizeof(sb));
        sb.block_cnt = sh_kit_bb(u, "block_cnt", 1.0);
        sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_TIME,
                                    k_sp_cost(u, 50.0), k_init_sp(u, 20.0), k_dur(u, 20.0),
                                    &sb, humus_s2_start, humus_s2_end, humus_s2_tick, st);
    }
    if (st->f[0] > 0.0) k_on(ctx, SH_HOOK_HEAL, humus_on_heal, -50);
    k_on(ctx, SH_HOOK_DAMAGED, humus_on_damaged, 0);
    return true;
}

/* -------------------------------------------------------------------------
 * 2_10 洛洛 (char_4040_rockr) — Overdrive Funnel Drone S2 + stacking ATK talent
 * ------------------------------------------------------------------------- */
static void rockr_s2_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *ud) {
    (void)sk;
    ShOpKitState *st = (ShOpKitState *)ud;
    int32_t lock[1];
    st->i[0] = (sh_kit_pick_n_targets(b, u->slot, NULL, 0, SH_SORT_NEAREST_GOAL, 1, true, false, lock) == 1)
             ? lock[0] : -1;
    st->i[1] = 0; /* overdrive flag */
    st->f[0] = 0.0; /* drone cd */
    st->f[1] = 0.0; /* overdrive start time */
}

static void rockr_s2_overdrive(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *ud) {
    (void)sk;
    ShOpKitState *st = (ShOpKitState *)ud;
    st->i[1] = 1;
    st->f[1] = b->time;
    ShKitBuffSpec ob;
    memset(&ob, 0, sizeof(ob));
    ob.atk_pct = sh_kit_bb(u, "atk", 0.4);
    ob.visible = true;
    sh_kit_add_buff(b, u->slot, u->slot, "rockr:overload", &ob);
}

static void rockr_s2_tick(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, double dt, void *ud) {
    (void)sk;
    ShOpKitState *st = (ShOpKitState *)ud;
    if (!u->alive) return;
    st->f[0] -= dt;
    if (st->f[0] < 0.0) st->f[0] = 0.0;

    if (st->i[0] >= 0) {
        if (!k_valid(b, st->i[0]) || !sh_kit_can_target_enemy(b, u, &b->units[st->i[0]], true, false, false)) {
            st->i[0] = -1;
        }
    }
    if (st->i[0] < 0) {
        int32_t lock[1];
        if (sh_kit_pick_n_targets(b, u->slot, NULL, 0, SH_SORT_NEAREST_GOAL, 1, true, false, lock) == 1) {
            st->i[0] = lock[0];
        }
    }
    if (st->i[0] < 0 || st->f[0] > 1e-9) return;

    const ShUnitStats *us = sh_unit_stats_fast(b, u);
    st->f[0] = us->interval > 0.05 ? us->interval : 0.05;
    ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
    double init_s = sh_kit_trait_bb(u, "init_atk_scale", SH_FUNNEL_INIT_DEFAULT);
    double delta_s = sh_kit_trait_bb(u, "delta_atk_scale", SH_FUNNEL_DELTA_DEFAULT);
    double max_s = sh_kit_trait_bb(u, "max_atk_scale", SH_FUNNEL_MAX_DEFAULT);
    if (st->i[1]) max_s *= sh_kit_bb(u, "scale", 1.6);

    double fscale = rt ? sh_kit_funnel_step(rt, b, u->slot, b->units[st->i[0]].id, init_s, delta_s, max_s) : init_s;
    ShKitDmgOpts o;
    sh_kit_dmg_opts_default(&o, SH_DMG_ARTS, 0.0);
    o.flat_amount = us->atk * us->atk_scale_mul * fscale;
    o.is_skill = true;
    sh_kit_deal_damage(b, u->slot, st->i[0], &o);
}

static void rockr_s2_end(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, ShSkillEndReason reason, void *ud) {
    (void)sk;
    ShOpKitState *st = (ShOpKitState *)ud;
    double over_dur = st->i[1] ? (b->time - st->f[1]) : 0.0;
    sh_kit_remove_buff_tag(b, u->slot, "rockr:overload");
    st->i[0] = -1;
    st->i[1] = 0;
    if (over_dur > 0.0 && reason != SH_SK_END_DEATH && u->alive) {
        sh_kit_apply_status(b, u->slot, u->slot, SH_STATUS_STUN, over_dur, 0.0);
    }
}

static void rockr_talent_tick(ShBattle *b, ShHookCtx *hc, void *ud) {
    (void)hc;
    ShOpKitState *st = (ShOpKitState *)ud;
    if (!b || !st || !k_valid(b, st->unit_slot)) return;
    ShUnit *u = &b->units[st->unit_slot];
    if (!sh_kit_unit_up(u)) return;
    double iv = st->f[2], v = st->f[3];
    int32_t max_st = st->i[2];
    if (!(iv > 0.0) || max_st <= 0 || v == 0.0) return;

    int32_t n = (int32_t)floor((b->time - u->deployed_at + 1e-9) / iv);
    if (n > max_st) n = max_st;
    if (n == st->i[3]) return;
    st->i[3] = n;
    if (n > 0) {
        ShKitBuffSpec rb;
        memset(&rb, 0, sizeof(rb));
        rb.atk_pct = v;
        rb.stacks = n;
        rb.max_stacks = max_st;
        rb.refresh = SH_REFRESH_REPLACE;
        sh_kit_add_buff(b, u->slot, u->slot, "rockr:rock", &rb);
    } else {
        sh_kit_remove_buff_tag(b, u->slot, "rockr:rock");
    }
}

static bool kit_2_10_rockr(ShBattle *b, ShUnit *u, ShOpKitCtx *ctx) {
    (void)b;
    ShOpKitState *st = ctx->st;
    st->i[0] = -1;
    st->f[2] = sh_kit_talent_bb(u, 0, "interval", 15.0);
    st->f[3] = sh_kit_talent_bb(u, 0, "atk", 0.03);
    st->i[2] = (int32_t)floor(sh_kit_talent_bb(u, 0, "max_stack_cnt", 3.0));
    st->i[3] = 0;

    ShKitBuffSpec sb;
    memset(&sb, 0, sizeof(sb));
    sb.aspd = sh_kit_bb(u, "attack_speed", 45.0);
    if (k_is_skill(ctx, "skcom_magic_rage[3]")) {
        sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_TIME,
                                    k_sp_cost(u, 35.0), k_init_sp(u, 5.0), k_dur(u, 30.0),
                                    &sb, NULL, NULL, NULL, st);
    } else {
        sh_kit_setup_skill_overdrive(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_TIME,
                                     k_sp_cost(u, 45.0), k_init_sp(u, 15.0), k_dur(u, 40.0),
                                     &sb, rockr_s2_start, rockr_s2_overdrive, rockr_s2_end, rockr_s2_tick, st);
    }
    if (st->f[2] > 0.0 && st->i[2] > 0) k_on(ctx, SH_HOOK_TICK, rockr_talent_tick, 0);
    return true;
}

/* -------------------------------------------------------------------------
 * 2_11 风丸 (char_4016_kazema) — Doll summon + Origami AoE + Dollkeeper swap
 * ------------------------------------------------------------------------- */
static void kazema_origami(ShBattle *b, int32_t src_slot, double atk, double ds) {
    if (!b || !k_valid(b, src_slot) || !(ds > 0.0)) return;
    const ShUnit *src = &b->units[src_slot];
    ShKitDmgOpts o;
    sh_kit_dmg_opts_default(&o, SH_DMG_ARTS, 0.0);
    o.flat_amount = atk * ds;
    o.is_skill = true;
    o.bypass_dodge = true;
    for (int32_t i = 0; i < b->enemy_count; i++) {
        int32_t es = b->enemy_slots[i];
        const ShUnit *e = &b->units[es];
        if (!e->alive || e->hidden) continue;
        if (sh_unit_stats_fast(b, (ShUnit *)e)->flags & SH_FLAG_UNTARGETABLE) continue;
        if (sh_kit_cheb_dist(src, e) <= 1) {
            sh_kit_deal_damage(b, src_slot, es, &o);
        }
    }
}

static void kazema_s2_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *ud) {
    (void)sk;
    ShOpKitState *st = (ShOpKitState *)ud;
    double loss = u->hp * sh_kit_bb(u, "hp_ratio", 0.5);
    if (loss > 0.0 && u->hp - loss >= 1.0) {
        sh_deal_hp_lose(b, u->slot, u->slot, loss);
    }
    ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
    if (!rt) return;
    int32_t tr = u->tile_r, tc = u->tile_c;
    (void)sh_kit_free_tile_around(b, u, false, true, &tr, &tc);
    int32_t dslot = sh_kit_spawn_token(rt, u->slot, "token_10022_kazema_shadow", tr, tc, (ShDir)u->dir, NULL);
    st->i[0] = dslot;
    if (dslot >= 0 && k_valid(b, dslot)) {
        sh_kit_link_unit(st, dslot);
        kazema_origami(b, dslot, sh_unit_stats_fast(b, &b->units[dslot])->atk, st->f[0]);
    }
}

static void kazema_s2_end(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, ShSkillEndReason reason, void *ud) {
    (void)sk; (void)u; (void)reason;
    ShOpKitState *st = (ShOpKitState *)ud;
    ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
    if (rt && st->i[0] >= 0 && k_valid(b, st->i[0]) && b->units[st->i[0]].alive) {
        sh_token_retreat(&rt->tokens, b, st->i[0], true);
    }
    st->i[0] = -1;
}

static void kazema_s1_attack(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, bool *io_no_ammo, void *ud) {
    (void)sk; (void)io_no_ammo; (void)ud;
    double scale = sh_kit_bb(u, "atk_scale", 2.35);
    if (scale > 1.0) {
        int32_t foes[1];
        if (sh_kit_pick_n_targets(b, u->slot, NULL, 0, SH_SORT_NEAREST_GOAL, 1, false, false, foes) == 1) {
            ShKitDmgOpts o;
            sh_kit_dmg_opts_default(&o, SH_DMG_PHYS, scale - 1.0);
            o.is_skill = true;
            sh_kit_deal_damage(b, u->slot, foes[0], &o);
        }
    }
    double loss = sh_unit_stats_fast(b, u)->max_hp * sh_kit_bb(u, "hp_ratio", 0.1);
    if (loss > 0.0 && u->alive) sh_deal_hp_lose(b, u->slot, u->slot, loss);
}

static void kazema_on_fatal(ShBattle *b, ShHookCtx *hc, void *ud) {
    ShOpKitState *st = (ShOpKitState *)ud;
    if (!b || !hc || !st) return;
    int32_t slot = hc->unit_slot >= 0 ? hc->unit_slot : hc->target_slot;
    if (slot != st->unit_slot || st->i[1]) return; /* already substituted */
    ShUnit *u = &b->units[st->unit_slot];
    hc->prevented = true;
    st->i[1] = 1;
    double sub_dur = sh_kit_trait_bb(u, "duration", 20.0);
    ShKitBuffSpec db;
    memset(&db, 0, sizeof(db));
    db.atk_pct = st->f[1];
    sh_kit_add_timed_buff(b, u->slot, u->slot, "trait:substitute", sub_dur, &db);
    u->hp = sh_unit_stats(b, u)->max_hp;
    ShAttackProfile *p = k_prof_mut(b, u);
    if (p) { st->i[2] = p->can_hit_fly ? 1 : 0; p->can_hit_fly = true; }
    kazema_origami(b, u->slot, sh_unit_stats_fast(b, u)->atk, st->f[0]);
}

static void kazema_sub_tick(ShBattle *b, ShHookCtx *hc, void *ud) {
    (void)hc;
    ShOpKitState *st = (ShOpKitState *)ud;
    if (!b || !st || !st->i[1] || !k_valid(b, st->unit_slot)) return;
    ShUnit *u = &b->units[st->unit_slot];
    if (!sh_kit_has_buff(b, u->slot, "trait:substitute")) {
        st->i[1] = 0;
        ShAttackProfile *p = k_prof_mut(b, u);
        if (p) p->can_hit_fly = (st->i[2] != 0);
        if (u->alive) u->hp = sh_unit_stats(b, u)->max_hp;
    }
}

static bool kit_2_11_kazema(ShBattle *b, ShUnit *u, ShOpKitCtx *ctx) {
    (void)b;
    ShOpKitState *st = ctx->st;
    st->i[0] = -1;
    st->f[0] = sh_kit_talent_bb(u, 0, "damage_scale", 2.3);
    st->f[1] = sh_kit_trait_bb(u, "atk", 0.0);

    if (k_is_skill(ctx, "skchr_kazema_1")) {
        sh_kit_setup_skill_instant(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_ATTACK,
                                   k_sp_cost(u, 3.0), k_init_sp(u, 0.0), true,
                                   NULL, kazema_s1_attack, st);
    } else {
        ShKitBuffSpec sb;
        memset(&sb, 0, sizeof(sb));
        sb.atk_pct = sh_kit_bb(u, "atk", 0.7);
        sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_TIME,
                                    k_sp_cost(u, 25.0), k_init_sp(u, 5.0), k_dur(u, 20.0),
                                    &sb, kazema_s2_start, kazema_s2_end, NULL, st);
    }
    k_on(ctx, SH_HOOK_FATAL, kazema_on_fatal, 50);
    k_on(ctx, SH_HOOK_TICK, kazema_sub_tick, 0);
    return true;
}

/* -------------------------------------------------------------------------
 * 2_12 砾 (char_237_gravel) — 2x50% hits + Decaying shield S2 / DEF S1 + cost aura
 * ------------------------------------------------------------------------- */
static void gravel_s2_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *ud) {
    ShOpKitState *st = (ShOpKitState *)ud;
    double dur = sk->duration > 0.0 ? sk->duration : 10.0;
    double total = sh_unit_stats_fast(b, u)->max_hp * sh_kit_bb(u, "hp_ratio", 1.4);
    if (!(total > 0.0)) return;
    st->f[0] = dur;
    st->f[1] = 0.0; /* step acc */
    st->i[0] = 0;   /* steps done */
    sh_kit_add_shield(b, u->slot, u->slot, "gravel:rats", total, dur, 0);
}

static void gravel_s2_tick(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, double dt, void *ud) {
    (void)sk;
    ShOpKitState *st = (ShOpKitState *)ud;
    st->f[1] += dt;
    if (st->f[1] + 1e-9 < 1.0) return;
    st->f[1] -= 1.0;
    double dur = st->f[0];
    double prev = (dur - (double)st->i[0]) / dur;
    st->i[0]++;
    double next = (dur - (double)st->i[0]) / dur;
    if (next < 0.0) next = 0.0;
    uint32_t kh = sh_key_hash("gravel:rats");
    int32_t idx = sh_unit_find_buff(b, u, kh);
    if (idx >= 0 && b->buff_pool && prev > 0.0 && b->buff_pool[u->buff_ids[idx]].shield > 0.0) {
        b->buff_pool[u->buff_ids[idx]].shield *= (next / prev);
        sh_unit_mark_dirty(u);
    }
}

static void gravel_s2_end(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, ShSkillEndReason reason, void *ud) {
    (void)sk; (void)reason; (void)ud;
    sh_kit_remove_buff_tag(b, u->slot, "gravel:rats");
}

static void gravel_s1_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *ud) {
    ShOpKitState *st = (ShOpKitState *)ud;
    double dur = sk->duration > 0.0 ? sk->duration : 7.0;
    double def_v = sh_kit_bb(u, "def", 2.7);
    st->f[0] = dur;
    st->f[1] = 0.0;
    st->f[2] = def_v;
    st->i[0] = 0;
    ShKitBuffSpec db;
    memset(&db, 0, sizeof(db));
    db.def_pct = def_v;
    db.visible = true;
    sh_kit_add_timed_buff(b, u->slot, u->slot, "gravel:shadow", dur, &db);
}

static void gravel_s1_tick(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, double dt, void *ud) {
    (void)sk;
    ShOpKitState *st = (ShOpKitState *)ud;
    st->f[1] += dt;
    if (st->f[1] + 1e-9 < 1.0) return;
    st->f[1] -= 1.0;
    st->i[0]++;
    double rem = (st->f[0] - (double)st->i[0]) / st->f[0];
    if (rem < 0.0) rem = 0.0;
    ShKitBuffSpec db;
    memset(&db, 0, sizeof(db));
    db.def_pct = st->f[2] * rem;
    db.visible = true;
    sh_kit_add_timed_buff(b, u->slot, u->slot, "gravel:shadow", st->f[0] - (double)st->i[0] + 0.1, &db);
}

static void gravel_s1_end(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, ShSkillEndReason reason, void *ud) {
    (void)sk; (void)reason; (void)ud;
    sh_kit_remove_buff_tag(b, u->slot, "gravel:shadow");
}

static bool gravel_cost_filter(const ShBattle *b, const ShUnit *src, const ShUnit *target, void *ud) {
    (void)src;
    const ShOpKitState *st = (const ShOpKitState *)ud;
    const ShUnitBase *tb = sh_unit_base_ro(b, target);
    return tb && st && tb->cost <= st->f[3] + 1e-9;
}

static void gravel_on_hit(ShBattle *b, ShHookCtx *hc, void *ud) {
    ShOpKitState *st = (ShOpKitState *)ud;
    if (!b || !hc || !st || hc->source_slot != st->unit_slot) return;
    if (hc->dmg_type == SH_DMG_PHYS) {
        hc->mul *= 0.5;
    }
}

static bool kit_2_12_gravel(ShBattle *b, ShUnit *u, ShOpKitCtx *ctx) {
    ShOpKitState *st = ctx->st;
    st->i[15] = -1;
    ShAttackProfile *p = k_prof_mut(b, u);
    if (p) { p->multi_hit = 2; p->dmg_mul = 1.0; }
    k_on(ctx, SH_HOOK_HIT, gravel_on_hit, -50);

    if (k_is_skill(ctx, "skchr_gravel_1")) {
        sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_NEVER, SH_SP_NONE,
                                    0.0, 0.0, k_dur(u, 7.0),
                                    NULL, gravel_s1_start, gravel_s1_end, gravel_s1_tick, st);
    } else {
        sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_NEVER, SH_SP_NONE,
                                    0.0, 0.0, k_dur(u, 10.0),
                                    NULL, gravel_s2_start, gravel_s2_end, gravel_s2_tick, st);
    }
    k_on(ctx, SH_HOOK_DEPLOY, k_on_deploy_autocast, 0);
    k_on(ctx, SH_HOOK_BATTLE_START, k_on_deploy_autocast, 0);
    if (sh_kit_unit_up(u)) k_try_deploy_cast(b, u, st);

    double cost_delta = sh_kit_talent_bb(u, 0, "cost", -1.0);
    ShUnitBase *ub = k_base_mut(b, u);
    if (ub && cost_delta != 0.0) {
        ub->cost += cost_delta;
        if (ub->cost < 0.0) ub->cost = 0.0;
    }
    double aura_def = sh_kit_talent_bb(u, 0, "def", 0.0);
    double cost_lim = sh_kit_talent_bb(u, 0, "cond.cost", -1.0);
    if (aura_def > 0.0 && cost_lim >= 0.0) {
        st->f[3] = cost_lim;
        ShKitAuraCfg ac;
        memset(&ac, 0, sizeof(ac));
        ac.key = "talent:gravel";
        ac.target_side = SH_SIDE_ALLY;
        ac.area = SH_AURA_AREA_GLOBAL;
        ac.interval = 0.5;
        ac.buff_duration = 0.6;
        ac.include_self = true;
        ac.strongest_only = true;
        ac.spec.def_pct = aura_def;
        ac.spec.value = aura_def;
        ac.filter_fn = gravel_cost_filter;
        ac.user_ctx = st;
        sh_kit_register_aura(ctx->rt, u->slot, &ac);
    }
    return true;
}

/* -------------------------------------------------------------------------
 * 2_13 蒂比 (char_4191_tippi) — Liftoff 3-shot S2 + pre-damage evade + timer evade
 * ------------------------------------------------------------------------- */
static void tippi_s2_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *ud) {
    (void)sk;
    ShOpKitState *st = (ShOpKitState *)ud;
    k_release_blocked(b, u);
    ShAttackProfile *p = k_prof_mut(b, u);
    if (p && st) { st->i[2] = p->multi_hit; p->multi_hit = 3; }
}

static void tippi_s2_end(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, ShSkillEndReason reason, void *ud) {
    (void)sk; (void)reason;
    ShOpKitState *st = (ShOpKitState *)ud;
    k_release_blocked(b, u);
    ShAttackProfile *p = k_prof_mut(b, u);
    if (p && st && st->i[2] > 0) p->multi_hit = st->i[2];
}

static void tippi_s1_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *ud) {
    (void)sk; (void)ud;
    k_release_blocked(b, u);
}

static void tippi_s1_end(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, ShSkillEndReason reason, void *ud) {
    (void)sk; (void)reason; (void)ud;
    k_release_blocked(b, u);
}

static void tippi_tick(ShBattle *b, ShHookCtx *hc, void *ud) {
    ShOpKitState *st = (ShOpKitState *)ud;
    if (!b || !st || !k_valid(b, st->unit_slot)) return;
    ShUnit *u = &b->units[st->unit_slot];
    if (!sh_kit_unit_up(u) || st->i[0] || !(st->f[1] > 0.0)) return;
    double dt = (hc && hc->dt > 0.0) ? hc->dt : SH_TICK;
    st->f[0] += dt;
    if (st->f[0] + 1e-9 >= ceil(st->f[1])) {
        st->i[0] = 1; /* 1-use evade ready */
        st->f[0] = 0.0;
    }
}

static void tippi_on_hit(ShBattle *b, ShHookCtx *hc, void *ud) {
    ShOpKitState *st = (ShOpKitState *)ud;
    if (!b || !hc || !st || hc->target_slot != st->unit_slot || hc->cancel) return;
    ShUnit *u = &b->units[st->unit_slot];
    if (!sh_kit_unit_up(u)) return;
    bool dodgeable = (hc->dmg_type == SH_DMG_PHYS || hc->dmg_type == SH_DMG_ARTS);

    /* S2 pre-damage auto-cast + early dodge (skips talent evade) */
    if (st->i[1] == 0) {
        ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
        ShSkillRuntime *sk = rt ? sh_kit_skill_rt(rt, u->slot) : NULL;
        if (sk && !sk->active && sk->charges >= 1 &&
            !(sh_unit_stats_fast(b, u)->flags & (SH_FLAG_STUN | SH_FLAG_FREEZE | SH_FLAG_SLEEP | SH_FLAG_SILENCE))) {
            if (sh_skill_rt_cast(sk, b, u) && dodgeable) {
                hc->cancel = true;
                return;
            }
        }
    }

    /* Talent 0: 1-use evade when charged */
    if (st->i[0] && dodgeable) {
        double p = st->f[2];
        if (p >= 1.0 || sh_rng_chance(&b->rng, p)) {
            st->i[0] = 0;
            st->f[0] = 0.0;
            hc->cancel = true;
        }
    }
}

static void tippi_on_damaged(ShBattle *b, ShHookCtx *hc, void *ud) {
    ShOpKitState *st = (ShOpKitState *)ud;
    if (!b || !hc || !st || hc->target_slot != st->unit_slot) return;
    if (!st->i[0]) st->f[0] = 0.0; /* restart quiet timer on injury */
}

static bool kit_2_13_tippi(ShBattle *b, ShUnit *u, ShOpKitCtx *ctx) {
    (void)b;
    ShOpKitState *st = ctx->st;
    st->f[0] = 0.0;
    st->f[1] = sh_kit_talent_bb(u, 0, "stack_time", 12.0);
    st->f[2] = sh_kit_talent_bb(u, 0, "prob", 1.0);
    st->i[0] = 0;
    st->i[1] = k_is_skill(ctx, "skchr_tippi_1") ? 1 : 0;

    ShKitBuffSpec sb;
    memset(&sb, 0, sizeof(sb));
    sb.flags = SH_FLAG_BLOCK_FLY | SH_FLAG_LIFTOFF;
    if (st->i[1]) {
        sb.atk_pct = sh_kit_bb(u, "atk", 0.45);
        sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_TIME,
                                    k_sp_cost(u, 20.0), k_init_sp(u, 3.0), k_dur(u, 32.0),
                                    &sb, tippi_s1_start, tippi_s1_end, NULL, st);
    } else {
        sb.atk_pct = sh_kit_bb(u, "atk", 0.2);
        sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_TAKE_DAMAGE, SH_SP_TIME,
                                    k_sp_cost(u, 16.0), k_init_sp(u, 1.0), k_dur(u, 15.0),
                                    &sb, tippi_s2_start, tippi_s2_end, NULL, st);
    }
    k_on(ctx, SH_HOOK_TICK, tippi_tick, 0);
    k_on(ctx, SH_HOOK_HIT, tippi_on_hit, 20);
    k_on(ctx, SH_HOOK_DAMAGED, tippi_on_damaged, 0);
    return true;
}

/* -------------------------------------------------------------------------
 * 2_14 调香师 (char_181_flower) — ATK/-ASPD S2 + Lavender global hpRegen aura
 * ------------------------------------------------------------------------- */
static bool flower_lavender_mods(const ShBattle *b, const ShUnit *src, const ShUnit *target,
                                 ShKitBuffSpec *out, void *ud) {
    (void)target;
    const ShOpKitState *st = (const ShOpKitState *)ud;
    if (!st || !(st->f[0] > 0.0)) return false;
    out->hp_regen = sh_unit_stats_fast(b, (ShUnit *)src)->atk * st->f[0];
    return out->hp_regen > 0.0;
}

static bool kit_2_14_flower(ShBattle *b, ShUnit *u, ShOpKitCtx *ctx) {
    ShOpKitState *st = ctx->st;
    st->f[0] = sh_kit_talent_bb(u, 0, "atk_to_hp_recovery_ratio", 0.035);

    int32_t mod_cnt = (int32_t)floor(sh_kit_module_bb(u, "attack@max_target", 0.0));
    ShAttackProfile *p = k_prof_mut(b, u);
    if (p && mod_cnt > 0) p->max_targets = mod_cnt;

    ShKitBuffSpec sb;
    memset(&sb, 0, sizeof(sb));
    if (k_is_skill(ctx, "skcom_heal_up[2]")) {
        sb.atk_pct = sh_kit_bb(u, "atk", 0.3);
        sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_ALLY_LOW_HP, SH_SP_TIME,
                                    k_sp_cost(u, 35.0), k_init_sp(u, 10.0), k_dur(u, 25.0),
                                    &sb, NULL, NULL, NULL, st);
    } else {
        sb.atk_pct = sh_kit_bb(u, "atk", 1.8);
        sb.aspd = sh_kit_bb(u, "attack_speed", -50.0);
        sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_ALLY_LOW_HP, SH_SP_TIME,
                                    k_sp_cost(u, 60.0), k_init_sp(u, 20.0), k_dur(u, 30.0),
                                    &sb, NULL, NULL, NULL, st);
    }

    if (st->f[0] > 0.0) {
        char akey[40];
        snprintf(akey, sizeof(akey), "flower:lavender:%d", u->id);
        ShKitAuraCfg ac;
        memset(&ac, 0, sizeof(ac));
        ac.key = akey;
        ac.target_side = SH_SIDE_ALLY;
        ac.area = SH_AURA_AREA_GLOBAL;
        ac.interval = 0.25;
        ac.buff_duration = 0.5;
        ac.include_self = true;
        ac.mods_fn = flower_lavender_mods;
        ac.user_ctx = st;
        sh_kit_register_aura(ctx->rt, u->slot, &ac);
    }
    return true;
}

/* -------------------------------------------------------------------------
 * 2_15 协律 (char_4051_akkord) — Sonic boom around allies in range + Sync + BLA-X
 * ------------------------------------------------------------------------- */
static void akkord_fire_sonic(ShBattle *b, ShUnit *u, ShOpKitState *st) {
    double sc = sh_kit_bb(u, "attack@aoe_atk_scale", 0.15);
    double rad = sh_kit_bb(u, "attack@range_radius", 0.9);
    if (!(sc > 0.0) || st->i[1]) return;

    int32_t allies[SH_MAX_ALLIES];
    int32_t an = sh_kit_allies_in_range(b, u->slot, NULL, 0, true, true, allies, SH_MAX_ALLIES);
    ShKitDmgOpts o;
    sh_kit_dmg_opts_default(&o, SH_DMG_ARTS, sc);
    o.is_skill = true;
    o.is_splash = true;
    st->i[1] = 1;
    for (int32_t i = 0; i < an; i++) {
        const ShUnit *a = &b->units[allies[i]];
        sh_kit_deal_splash(b, u->slot, a->x, a->y, rad, &o, true, false, 0, NULL);
    }
    st->i[1] = 0;
}

static void akkord_s2_tick(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, double dt, void *ud) {
    (void)sk; (void)dt;
    ShOpKitState *st = (ShOpKitState *)ud;
    if (u->stat_attacks > st->i[0]) {
        int32_t delta = u->stat_attacks - st->i[0];
        st->i[0] = u->stat_attacks;
        for (int32_t k = 0; k < delta; k++) akkord_fire_sonic(b, u, st);
    }
}

static void akkord_s2_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *ud) {
    (void)sk; (void)b;
    ShOpKitState *st = (ShOpKitState *)ud;
    st->i[0] = u->stat_attacks;
}

static void akkord_s1_attack(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, bool *io_no_ammo, void *ud) {
    (void)sk; (void)io_no_ammo; (void)ud;
    double scale = sh_kit_bb(u, "atk_scale", 1.45);
    if (scale > 1.0) {
        int32_t foes[1];
        if (sh_kit_pick_n_targets(b, u->slot, NULL, 0, SH_SORT_NEAREST_GOAL, 1, true, false, foes) == 1) {
            ShKitDmgOpts o;
            sh_kit_dmg_opts_default(&o, SH_DMG_ARTS, scale - 1.0);
            o.is_skill = true;
            sh_kit_deal_damage(b, u->slot, foes[0], &o);
        }
    }
}

static void akkord_tick(ShBattle *b, ShHookCtx *hc, void *ud) {
    (void)hc;
    ShOpKitState *st = (ShOpKitState *)ud;
    if (!b || !st || !(st->f[0] > 0.0) || !k_valid(b, st->unit_slot)) return;
    ShUnit *u = &b->units[st->unit_slot];
    int32_t allies[1];
    bool has_mate = sh_kit_unit_up(u) && sh_kit_allies_in_range(b, u->slot, NULL, 0, true, true, allies, 1) > 0;
    ShKitBuffSpec sb;
    memset(&sb, 0, sizeof(sb));
    sb.atk_pct = st->f[0];
    sh_kit_hold_buff(b, u->slot, u->slot, "akkord:sync", has_mate, &sb);
}

static void akkord_on_hit(ShBattle *b, ShHookCtx *hc, void *ud) {
    ShOpKitState *st = (ShOpKitState *)ud;
    if (!b || !hc || !st || hc->source_slot != st->unit_slot || !k_valid(b, hc->target_slot)) return;
    if (!(st->f[1] > 0.0) || b->units[hc->target_slot].side != SH_SIDE_ENEMY) return;
    double d = sh_kit_euclid_dist(&b->units[st->unit_slot], &b->units[hc->target_slot]);
    double mn = st->f[2], mx = st->f[3];
    double frac = (mx > mn) ? ((d - mn) / (mx - mn)) : 1.0;
    if (frac < 0.0) frac = 0.0;
    if (frac > 1.0) frac = 1.0;
    hc->amount *= (1.0 + st->f[1] * frac);
}

static bool kit_2_15_akkord(ShBattle *b, ShUnit *u, ShOpKitCtx *ctx) {
    (void)b;
    ShOpKitState *st = ctx->st;
    st->f[0] = sh_kit_talent_bb(u, 0, "atk", 0.1);
    st->f[1] = sh_kit_trait_bb(u, "damage_scale", 0.0);
    st->f[2] = sh_kit_trait_bb(u, "min_dist", 0.0);
    st->f[3] = sh_kit_trait_bb(u, "max_dist", 4.0);

    if (k_is_skill(ctx, "skchr_akkord_1")) {
        sh_kit_setup_skill_instant(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_TIME,
                                   k_sp_cost(u, 11.0), k_init_sp(u, 0.0), true,
                                   NULL, akkord_s1_attack, st);
    } else {
        ShKitBuffSpec sb;
        memset(&sb, 0, sizeof(sb));
        sb.atk_pct = sh_kit_bb(u, "atk", 0.35);
        sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_TIME,
                                    k_sp_cost(u, 60.0), k_init_sp(u, 20.0), k_dur(u, 32.0),
                                    &sb, akkord_s2_start, NULL, akkord_s2_tick, st);
    }
    if (st->f[0] > 0.0) k_on(ctx, SH_HOOK_TICK, akkord_tick, 0);
    if (st->f[1] > 0.0) k_on(ctx, SH_HOOK_HIT, akkord_on_hit, 0);
    return true;
}

/* -------------------------------------------------------------------------
 * 2_16 拉普兰德 (char_140_whitew) — 2-target Arts Wolf Spirit + Silence + LOR-X
 * ------------------------------------------------------------------------- */
static void whitew_s2_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *ud) {
    (void)sk;
    ShOpKitState *st = (ShOpKitState *)ud;
    ShAttackProfile *p = k_prof_mut(b, u);
    if (p && st) {
        st->i[0] = (int32_t)p->dmg_type;
        st->i[1] = p->max_targets;
        st->f[1] = p->dmg_mul;
        p->dmg_type = SH_DMG_ARTS;
        p->max_targets = 2;
        p->dmg_mul = 1.0;
    }
}

static void whitew_s2_end(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, ShSkillEndReason reason, void *ud) {
    (void)sk; (void)reason;
    ShOpKitState *st = (ShOpKitState *)ud;
    ShAttackProfile *p = k_prof_mut(b, u);
    if (p && st) {
        p->dmg_type = (uint8_t)st->i[0];
        if (st->i[1] > 0) p->max_targets = st->i[1];
        if (st->f[1] > 0.0) p->dmg_mul = st->f[1];
    }
}

static void whitew_on_damaged(ShBattle *b, ShHookCtx *hc, void *ud) {
    ShOpKitState *st = (ShOpKitState *)ud;
    if (!b || !hc || !st || hc->source_slot != st->unit_slot || !k_valid(b, hc->target_slot)) return;
    ShUnit *e = &b->units[hc->target_slot];
    if (e->side == SH_SIDE_ENEMY && e->alive && st->f[0] > 0.0) {
        sh_kit_apply_status(b, e->slot, st->unit_slot, SH_STATUS_SILENCE, st->f[0], 0.0);
    }
}

static bool kit_2_16_whitew(ShBattle *b, ShUnit *u, ShOpKitCtx *ctx) {
    (void)b;
    ShOpKitState *st = ctx->st;
    st->f[0] = sh_kit_talent_bb(u, 0, "duration", 2.0);

    ShKitBuffSpec sb;
    memset(&sb, 0, sizeof(sb));
    if (k_is_skill(ctx, "skchr_whitew_1")) {
        sb.atk_pct = sh_kit_bb(u, "atk", 0.43);
        sb.dodge_phys = sh_kit_bb(u, "prob", 0.25);
        sh_kit_setup_skill_toggle(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_ATTACK,
                                  k_sp_cost(u, 37.0), k_init_sp(u, 0.0), 0.0,
                                  &sb, NULL, NULL, NULL, st);
    } else {
        sb.atk_pct = sh_kit_bb(u, "atk", 0.75);
        sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_ATTACK,
                                    k_sp_cost(u, 27.0), k_init_sp(u, 0.0), k_dur(u, 15.0),
                                    &sb, whitew_s2_start, whitew_s2_end, NULL, st);
    }
    if (st->f[0] > 0.0) k_on(ctx, SH_HOOK_DAMAGED, whitew_on_damaged, 0);
    double lor_scale = sh_kit_trait_bb(u, "atk_scale_m", 0.0);
    if (lor_scale > 0.0) sh_kit_install_lord_arts_addition(ctx->rt, u->slot, lor_scale);
    return true;
}

/* -------------------------------------------------------------------------
 * 2_17 折桠 (char_4207_branch) — Tremble S2 + Resist S1 + Skill-End Heal + UNY-X
 * ------------------------------------------------------------------------- */
static void branch_s2_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *ud) {
    (void)sk;
    ShOpKitState *st = (ShOpKitState *)ud;
    double tr_dur = sh_kit_bb(u, "not_combat", 5.0);
    if (tr_dur > 0.0) {
        int32_t foes[SH_MAX_ENEMIES];
        int32_t fn = sh_kit_enemies_in_radius(b, u->slot, u->x, u->y, 1.5, false, true, false, foes, SH_MAX_ENEMIES);
        for (int32_t i = 0; i < fn; i++) {
            sh_kit_apply_status(b, foes[i], u->slot, SH_STATUS_TREMBLE, tr_dur, 0.0);
        }
    }
    ShAttackProfile *p = k_prof_mut(b, u);
    if (p && st) {
        st->i[0] = p->max_targets;
        int32_t bc = sh_unit_stats_fast(b, u)->block_cnt;
        if (bc > p->max_targets) p->max_targets = bc;
    }
}

static void branch_s2_end(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, ShSkillEndReason reason, void *ud) {
    (void)sk; (void)reason;
    ShOpKitState *st = (ShOpKitState *)ud;
    ShAttackProfile *p = k_prof_mut(b, u);
    if (p && st && st->i[0] > 0) p->max_targets = st->i[0];
}

static void branch_s1_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *ud) {
    (void)ud;
    double v = sh_kit_resist_value(sh_kit_bb(u, "one_minus_status_resistance", -0.5));
    if (v > 0.0) {
        sh_kit_apply_status(b, u->slot, u->slot, SH_STATUS_RESIST, sk->time_left > 0.0 ? sk->time_left : 12.0, v);
    }
}

static void branch_on_skill_end(ShBattle *b, ShHookCtx *hc, void *ud) {
    ShOpKitState *st = (ShOpKitState *)ud;
    if (!b || !hc || !st || hc->unit_slot != st->unit_slot || !k_valid(b, st->unit_slot)) return;
    ShUnit *u = &b->units[st->unit_slot];
    if (u->alive && st->f[0] > 0.0) {
        sh_kit_heal(b, u->slot, u->slot, sh_unit_stats_fast(b, u)->max_hp * st->f[0], false, 0.0, true);
    }
}

static void branch_on_hit(ShBattle *b, ShHookCtx *hc, void *ud) {
    ShOpKitState *st = (ShOpKitState *)ud;
    if (!b || !hc || !st || hc->target_slot != st->unit_slot || !k_valid(b, hc->source_slot)) return;
    if (st->f[1] != 1.0 && b->units[hc->source_slot].blocked_by == st->unit_slot) {
        hc->mul *= st->f[1];
    }
}

static bool kit_2_17_branch(ShBattle *b, ShUnit *u, ShOpKitCtx *ctx) {
    (void)b;
    ShOpKitState *st = ctx->st;
    st->f[0] = sh_kit_talent_bb(u, 0, "hp_ratio", 0.5);
    st->f[1] = sh_kit_trait_bb(u, "damage_scale", 1.0);

    ShKitBuffSpec sb;
    memset(&sb, 0, sizeof(sb));
    if (k_is_skill(ctx, "skchr_branch_1")) {
        sb.def_pct = sh_kit_bb(u, "def", 0.75);
        sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_TAKE_DAMAGE, SH_SP_HIT,
                                    k_sp_cost(u, 20.0), k_init_sp(u, 4.0), k_dur(u, 12.0),
                                    &sb, branch_s1_start, NULL, NULL, st);
    } else {
        sb.atk_pct = sh_kit_bb(u, "atk", 1.0);
        sb.def_pct = sh_kit_bb(u, "def", 0.3);
        sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_TAKE_DAMAGE, SH_SP_TIME,
                                    k_sp_cost(u, 24.0), k_init_sp(u, 0.0), k_dur(u, 15.0),
                                    &sb, branch_s2_start, branch_s2_end, NULL, st);
    }
    if (st->f[0] > 0.0) k_on(ctx, SH_HOOK_SKILL_END, branch_on_skill_end, 0);
    if (st->f[1] != 1.0) k_on(ctx, SH_HOOK_HIT, branch_on_hit, 0);
    return true;
}

/* -------------------------------------------------------------------------
 * 2_18 灰毫 (char_431_ashlok) — Fortress ATK S1 / No-block S2 + Low-tile talent
 * ------------------------------------------------------------------------- */
static void ashlok_apply_talent(ShBattle *b, ShUnit *u, ShOpKitState *st) {
    const ShGrid *g = sh_battle_grid_ro(b);
    int32_t low = 0;
    if (g) {
        for (int32_t k = 0; k < 4; k++) {
            int32_t nr = u->tile_r + SH_KIT_GRID_N4[k * 2];
            int32_t nc = u->tile_c + SH_KIT_GRID_N4[k * 2 + 1];
            if (sh_grid_in_bounds(nr, nc) && g->tiles[nr * SH_COLS + nc].height == SH_HEIGHT_LOW) {
                low++;
            }
        }
    }
    double v = (low >= st->i[0]) ? st->f[1] : st->f[0];
    if (v != 0.0) {
        ShKitBuffSpec tb;
        memset(&tb, 0, sizeof(tb));
        tb.atk_pct = v;
        sh_kit_add_buff(b, u->slot, u->slot, "talent:ashlok", &tb);
    }
}

static void ashlok_on_deploy(ShBattle *b, ShHookCtx *hc, void *ud) {
    ShOpKitState *st = (ShOpKitState *)ud;
    if (!b || !hc || !st || hc->unit_slot != st->unit_slot || !k_valid(b, st->unit_slot)) return;
    ashlok_apply_talent(b, &b->units[st->unit_slot], st);
}

static void ashlok_s2_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *ud) {
    (void)sk; (void)ud;
    k_release_blocked(b, u);
}

static void ashlok_on_hit(ShBattle *b, ShHookCtx *hc, void *ud) {
    ShOpKitState *st = (ShOpKitState *)ud;
    if (!b || !hc || !st || hc->source_slot != st->unit_slot || !k_valid(b, hc->target_slot)) return;
    if (st->f[2] != 1.0 && b->units[hc->target_slot].side == SH_SIDE_ENEMY &&
        b->units[hc->target_slot].blocked_by >= 0) {
        hc->amount *= st->f[2];
    }
}

static bool kit_2_18_ashlok(ShBattle *b, ShUnit *u, ShOpKitCtx *ctx) {
    ShOpKitState *st = ctx->st;
    st->f[0] = sh_kit_talent_bb(u, 0, "atk", 0.06);
    st->f[1] = sh_kit_talent_bb(u, 0, "ashlok_t_1.atk", 0.1);
    st->i[0] = (int32_t)floor(sh_kit_talent_bb(u, 0, "cnt", 4.0));
    st->f[2] = sh_kit_trait_bb(u, "atk_scale", 1.0);

    ShKitBuffSpec sb;
    memset(&sb, 0, sizeof(sb));
    if (k_is_skill(ctx, "skchr_ashlok_2")) {
        sb.atk_pct = sh_kit_bb(u, "atk", 0.25);
        sb.bat_pct = sh_kit_bat_mod(sh_kit_bb(u, "base_attack_time", -0.4), k_unit_bat(b, u), false);
        sb.flags = SH_FLAG_NO_BLOCK;
        sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_TIME,
                                    k_sp_cost(u, 23.0), k_init_sp(u, 5.0), k_dur(u, 10.0),
                                    &sb, ashlok_s2_start, NULL, NULL, st);
    } else {
        sb.atk_pct = sh_kit_bb(u, "atk", 0.45);
        sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_TIME,
                                    k_sp_cost(u, 37.0), k_init_sp(u, 5.0), k_dur(u, 30.0),
                                    &sb, NULL, NULL, NULL, st);
    }
    k_on(ctx, SH_HOOK_DEPLOY, ashlok_on_deploy, 0);
    if (sh_kit_unit_up(u)) ashlok_apply_talent(b, u, st);
    if (st->f[2] != 1.0) k_on(ctx, SH_HOOK_HIT, ashlok_on_hit, 0);
    return true;
}

/* =========================================================================
 * Registration Table (All 39 Tier 1 & Tier 2 Operators: Both chess_id & char_id)
 * ========================================================================= */

static const ShOpKitEntry k_tier1_2_entries[39] = {
    /* Tier 1 (20 operators) */
    { "char_498_inside",  "chess_char_1_01_a", 1, kit_1_01_inside, "skchr_inside_2"    },
    { "char_199_yak",     "chess_char_1_02_a", 1, kit_1_02_yak,    "skchr_yak_2"       },
    { "char_306_leizi",   "chess_char_1_03_a", 1, kit_1_03_leizi,  "skchr_leizi_2"     },
    { "char_4137_udflow", "chess_char_1_04_a", 1, kit_1_04_udflow, "skchr_udflow_2"    },
    { "char_290_vigna",   "chess_char_1_05_a", 1, kit_1_05_vigna,  "skchr_vigna_2"     },
    { "char_494_vendla",  "chess_char_1_06_a", 1, kit_1_06_vendla, "skchr_vendla_2"    },
    { "char_145_prove",   "chess_char_1_07_a", 1, kit_1_07_prove,  "skchr_prove_1"     },
    { "char_102_texas",   "chess_char_1_08_a", 1, kit_1_08_texas,  "skchr_texas_2"     },
    { "char_4100_caper",  "chess_char_1_09_a", 1, kit_1_09_caper,  "skchr_caper_2"     },
    { "char_196_sunbr",   "chess_char_1_10_a", 1, kit_1_10_sunbr,  "skchr_sunbr_1"     },
    { "char_183_skgoat",  "chess_char_1_11_a", 1, kit_1_11_skgoat, "skcom_atk_up[2]"   },
    { "char_127_estell",  "chess_char_1_12_a", 1, kit_1_12_estell, "skchr_estell_2"    },
    { "char_258_podego",  "chess_char_1_13_a", 1, kit_1_13_podego, "skchr_podego_2"    },
    { "char_253_greyy",   "chess_char_1_14_a", 1, kit_1_14_greyy,  "skchr_greyy_2"     },
    { "char_616_pithst",  "chess_char_1_15_a", 1, kit_1_15_pithst, "skchr_pithst_1"    },
    { "char_4151_tinman", "chess_char_1_16_a", 1, kit_1_16_tinman, "skchr_tinman_2"    },
    { "char_469_indigo",  "chess_char_1_17_a", 1, kit_1_17_indigo, "skchr_indigo_2"    },
    { "char_337_utage",   "chess_char_1_18_a", 1, kit_1_18_utage,  "skchr_utage_2"     },
    { "char_496_wildmn",  "chess_char_1_19_a", 1, kit_1_19_wildmn, "skchr_wildmn_2"    },
    { "char_107_liskam",  "chess_char_1_20_a", 1, kit_1_20_liskam, "skchr_liskam_2"    },

    /* Tier 2 (19 operators) */
    { "char_279_excu",    "chess_char_2_01_a", 2, kit_2_01_excu,   "skchr_excu_2"      },
    { "char_108_silent",  "chess_char_2_02_a", 2, kit_2_02_silent, "skchr_silent_2"    },
    { "char_173_slchan",  "chess_char_2_03_a", 2, kit_2_03_slchan, "skchr_slchan_2"    },
    { "char_4122_grabds", "chess_char_2_04_a", 2, kit_2_04_grabds, "skchr_grabds_2"    },
    { "char_4114_harold", "chess_char_2_05_a", 2, kit_2_05_harold, "skchr_harold_2"    },
    { "char_4139_papyrs", "chess_char_2_06_a", 2, kit_2_06_papyrs, "skchr_papyrs_1"    },
    { "char_143_ghost",   "chess_char_2_07_a", 2, kit_2_07_ghost,  "skchr_ghost_2"     },
    { "char_381_bubble",  "chess_char_2_08_a", 2, kit_2_08_bubble, "skchr_bubble_2"    },
    { "char_491_humus",   "chess_char_2_09_a", 2, kit_2_09_humus,  "skchr_humus_2"     },
    { "char_4040_rockr",  "chess_char_2_10_a", 2, kit_2_10_rockr,  "skchr_rockr_2"     },
    { "char_4016_kazema", "chess_char_2_11_a", 2, kit_2_11_kazema, "skchr_kazema_2"    },
    { "char_237_gravel",  "chess_char_2_12_a", 2, kit_2_12_gravel, "skchr_gravel_2"    },
    { "char_4191_tippi",  "chess_char_2_13_a", 2, kit_2_13_tippi,  "skchr_tippi_2"     },
    { "char_181_flower",  "chess_char_2_14_a", 2, kit_2_14_flower, "skchr_flower_2"    },
    { "char_4051_akkord", "chess_char_2_15_a", 2, kit_2_15_akkord, "skchr_akkord_2"    },
    { "char_140_whitew",  "chess_char_2_16_a", 2, kit_2_16_whitew, "skchr_whitew_2"    },
    { "char_4207_branch", "chess_char_2_17_a", 2, kit_2_17_branch, "skchr_branch_2"    },
    { "char_431_ashlok",  "chess_char_2_18_a", 2, kit_2_18_ashlok, "skcom_atk_up[3]"   },
    { "char_4151_tinman", "chess_char_2_19_a", 2, kit_2_19_tinman, "skchr_tinman_2"    },
};

static void k12_reset_battle(const ShBattle *b, const ShKitRuntime *rt) {
    (void)rt;
    if (!b) return;
    for (int32_t i = 0; i < K12_RANGE_BK_CAP; i++) {
        if (g_k12_range_bk[i].active && g_k12_range_bk[i].battle == b) {
            g_k12_range_bk[i].active = false;
        }
    }
}

SH_API void sh_opkits_register_tier1_2(ShOpKitRegistry *reg) {
    sh_kit_register_reset_cb(k12_reset_battle);
    if (!reg) reg = sh_opkit_registry_default();
    sh_opkit_register_batch(reg, k_tier1_2_entries, 39);
}
