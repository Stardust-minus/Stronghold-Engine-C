/* src/core/content_systems_full.c — Complete 1:1 Pure-C23 Combat Systems:
 *   - All Core, Addon, Lethania & Regulation Bonds + Bond Timer View
 *   - All Combat Items (stat scaling, proc/trigger hooks, hammer runtime, lending)
 *   - All IN_BATTLE Garrisons (standard + regulation payloads & range grids)
 *   - All 40 Official Bands + Regulation Command Marks
 *
 * Zero per-tick malloc: all runtime state lives in fixed-size pools inside
 * ShCombatSystemsCtx. Strict IEEE-754 deterministic execution. */

#include "stronghold/sh_combat_systems_full.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* =========================================================================
 * Internal Constants & Fixed Context Pool (Zero Malloc)
 * ========================================================================= */

#define SH_CSYS_CTX_POOL_CAP 4
#define SH_CSYS_EPS          1e-9

static ShCombatSystemsCtx g_csys_pool[SH_CSYS_CTX_POOL_CAP];

static void copy_cstr(char *dst, size_t cap, const char *src) {
    if (!dst || cap == 0) return;
    if (!src) { dst[0] = '\0'; return; }
    size_t len = strlen(src);
    if (len >= cap) len = cap - 1;
    memcpy(dst, src, len);
    dst[len] = '\0';
}

static void strip_ab_suffix(const char *item_id, char *out, size_t cap) {
    copy_cstr(out, cap, item_id);
    size_t len = strlen(out);
    if (len >= 2 && out[len - 2] == '_' && (out[len - 1] == 'a' || out[len - 1] == 'b')) {
        out[len - 2] = '\0';
    }
}

static bool item_id_is_golden(const char *item_id) {
    if (!item_id) return false;
    size_t len = strlen(item_id);
    return len >= 2 && item_id[len - 2] == '_' && item_id[len - 1] == 'b';
}

static inline bool valid_slot(const ShBattle *b, int32_t slot) {
    return b != NULL && slot >= 0 && slot < b->unit_count && slot < SH_MAX_UNITS;
}

static inline bool valid_player(const ShBattle *b, int32_t pidx) {
    return b != NULL && pidx >= 0 && pidx < b->player_count && pidx < SH_MAX_PLAYERS;
}

static inline double clamp01(double v) {
    return v < 0.0 ? 0.0 : (v > 1.0 ? 1.0 : v);
}

static inline double clamp_min0(double v) {
    return v < 0.0 ? 0.0 : v;
}

static inline bool unit_is_op(const ShUnit *u) {
    return u != NULL && u->side == SH_SIDE_ALLY && u->kind == SH_KIND_OP && !u->removed;
}

static inline bool unit_on_field(const ShUnit *u) {
    return u != NULL && u->alive && u->deployed && !u->hidden && !u->removed;
}

static inline bool unit_is_ground_op(const ShCombatSystemsCtx *ctx, const ShBattle *b, int32_t slot) {
    if (!ctx || !valid_slot(b, slot)) return false;
    const ShUnit *u = &b->units[slot];
    if (!unit_is_op(u)) return false;
    if (ctx->units[slot].configured) return !ctx->units[slot].is_ranged;
    return u->ground;
}

static inline bool unit_is_ranged_op(const ShCombatSystemsCtx *ctx, const ShBattle *b, int32_t slot) {
    if (!ctx || !valid_slot(b, slot)) return false;
    const ShUnit *u = &b->units[slot];
    if (!unit_is_op(u)) return false;
    if (ctx->units[slot].configured) return ctx->units[slot].is_ranged;
    return !u->ground;
}

static inline bool unit_is_elite(const ShCombatSystemsCtx *ctx, int32_t slot) {
    return ctx != NULL && slot >= 0 && slot < SH_MAX_UNITS && ctx->units[slot].is_elite;
}

static inline int32_t unit_tier(const ShCombatSystemsCtx *ctx, int32_t slot) {
    if (!ctx || slot < 0 || slot >= SH_MAX_UNITS) return 1;
    int32_t t = ctx->units[slot].tier;
    return t > 0 ? t : 1;
}

static inline int32_t board_col(const ShBattle *b, const ShUnit *u, bool use_home) {
    int32_t c = use_home ? (int32_t)u->home_c : (int32_t)u->tile_c;
    if (b && u->player_idx >= 0 && u->player_idx < b->player_count &&
        b->players[u->player_idx].mirror) {
        return -c;
    }
    return c;
}

static uint32_t key_hash_fmt(const char *prefix, int32_t a, int32_t b_val) {
    char buf[96];
    snprintf(buf, sizeof(buf), "%s:%d:%d", prefix, (int)a, (int)b_val);
    return sh_key_hash(buf);
}

static uint32_t key_hash_fmt_str(const char *prefix, const char *mid, int32_t a) {
    char buf[128];
    snprintf(buf, sizeof(buf), "%s:%s:%d", prefix, mid ? mid : "", (int)a);
    return sh_key_hash(buf);
}

static void remove_buff_by_key(ShBattle *b, ShUnit *u, uint32_t key_hash) {
    if (!b || !u) return;
    int32_t idx = sh_unit_find_buff(b, u, key_hash);
    while (idx >= 0) {
        sh_unit_remove_buff_idx(b, u, idx);
        idx = sh_unit_find_buff(b, u, key_hash);
    }
}

static void buff_init(ShBuff *bf, uint32_t key_hash, double duration, ShRefreshMode refresh, bool persist) {
    memset(bf, 0, sizeof(*bf));
    bf->key_hash = key_hash;
    bf->source_uid = -1;
    bf->duration = duration;
    bf->time_left = duration;
    bf->stacks = 1;
    bf->max_stacks = 1;
    bf->refresh = (uint8_t)refresh;
    bf->persist = persist;
}

static inline void buff_set_add(ShBuff *bf, ShAddMod mod, double val) {
    bf->add_mask |= (UINT32_C(1) << (unsigned int)mod);
    bf->add_vals[mod] = val;
}

static inline void buff_set_mul(ShBuff *bf, ShMulMod mod, double val) {
    bf->mul_mask |= (UINT32_C(1) << (unsigned int)mod);
    bf->mul_vals[mod] = val;
}

static void add_passive_buff(ShBattle *b, ShUnit *u, uint32_t key_hash, const ShBuff *src) {
    if (!b || !u || !src) return;
    ShBuff bf = *src;
    bf.key_hash = key_hash;
    bf.duration = INFINITY;
    bf.time_left = INFINITY;
    bf.stacks = 1;
    bf.max_stacks = 1;
    bf.refresh = (uint8_t)SH_REFRESH_REPLACE;
    bf.persist = true;
    sh_unit_add_buff(b, u, &bf);
}

static double unit_hp_ratio(const ShBattle *b, ShUnit *u) {
    if (!b || !u) return 0.0;
    const ShUnitStats *s = sh_unit_stats_fast(b, u);
    return (s->max_hp > 0.0) ? (u->hp / s->max_hp) : 0.0;
}

static double unit_gain_sp_ex(ShBattle *b, ShCombatSystemsCtx *ctx, int32_t slot, double amount, bool ignore_lock) {
    if (!b || !valid_slot(b, slot) || !(amount > 0.0)) return 0.0;
    ShUnit *u = &b->units[slot];
    const ShUnitStats *s = sh_unit_stats_fast(b, u);
    if (!ignore_lock && (s->flags & SH_FLAG_NO_SP)) return 0.0;

    if (ctx && ctx->units[slot].skill_rt) {
        ShSpGainReason r = ignore_lock ? SH_SP_REASON_IGNORE_LOCK : SH_SP_REASON_GRANT;
        return sh_skill_rt_gain_sp(ctx->units[slot].skill_rt, b, u, amount, r);
    }
    if (!u->has_skill || u->ally_idx < 0 || !b->ally_ranges) return 0.0;
    ShSkill *sk = &b->ally_ranges[u->ally_idx].skill;
    if (!sk->enabled || (!ignore_lock && sk->active)) return 0.0;
    double before = sk->sp;
    sk->sp += amount;
    if (sk->sp > sk->sp_cost) sk->sp = sk->sp_cost;
    return sk->sp - before;
}

static bool unit_skill_active(const ShBattle *b, const ShCombatSystemsCtx *ctx, int32_t slot) {
    if (!valid_slot(b, slot)) return false;
    if (ctx && ctx->units[slot].skill_rt) return ctx->units[slot].skill_rt->active;
    const ShUnit *u = &b->units[slot];
    if (u->has_skill && u->ally_idx >= 0 && b->ally_ranges) {
        return b->ally_ranges[u->ally_idx].skill.active;
    }
    return false;
}

static bool unit_in_attack_range(const ShBattle *b, ShUnit *src, const ShUnit *target) {
    if (!b || !src || !target) return false;
    if (src->ally_idx < 0 || !b->ally_ranges) {
        double dx = target->x - src->x;
        double dy = target->y - src->y;
        return (dx * dx + dy * dy) <= 1.5 * 1.5 + SH_CSYS_EPS;
    }
    sh_unit_refresh_range((ShBattle *)b, src);
    const ShAllyRange *ar = &b->ally_ranges[src->ally_idx];
    int32_t keys[32];
    int32_t kc = sh_body_keys(target, keys, 32);
    for (int32_t i = 0; i < kc; i++) {
        int32_t k = keys[i];
        if (k >= 0 && k < SH_TILES &&
            ((ar->range_key_bits[k >> 6] & (UINT64_C(1) << (unsigned int)(k & 63))) != 0u)) {
            return true;
        }
    }
    return false;
}

static bool unit_has_status_buff(const ShBattle *b, const ShUnit *u, ShStatusId status) {
    if (!b || !u) return false;
    for (int32_t i = 0; i < u->buff_count; i++) {
        const ShBuff *bf = &b->buff_pool[u->buff_ids[i]];
        if ((ShStatusId)bf->status == status) return true;
    }
    return false;
}

static bool unit_is_hard_controlled(const ShBattle *b, ShUnit *t) {
    if (!b || !t) return false;
    const ShUnitStats *s = sh_unit_stats_fast(b, t);
    if (s->flags & (SH_FLAG_FREEZE | SH_FLAG_FEAR)) return true;
    return unit_has_status_buff(b, t, SH_STATUS_STUN);
}

static bool is_cc_status(ShStatusId st) {
    return st == SH_STATUS_STUN || st == SH_STATUS_FREEZE ||
           st == SH_STATUS_SLEEP || st == SH_STATUS_LEVITATE ||
           st == SH_STATUS_PALSY;
}

static bool is_riot_status(ShStatusId st) {
    return st == SH_STATUS_STUN || st == SH_STATUS_FREEZE || st == SH_STATUS_FEAR;
}

static bool unit_is_blocking_slot(const ShBattle *b, const ShUnit *u, int32_t enemy_slot) {
    if (!b || !u || u->ally_idx < 0 || !b->ally_ranges) return false;
    const ShAllyRange *ar = &b->ally_ranges[u->ally_idx];
    for (int32_t i = 0; i < u->blocking_count; i++) {
        if (ar->blocking[i] == enemy_slot) return true;
    }
    return false;
}

static int32_t ally_op_at_tile(const ShBattle *b, int32_t r, int32_t c) {
    if (!b || !sh_grid_in_bounds(r, c)) return -1;
    int32_t slot = b->occ[r * SH_COLS + c];
    if (slot >= 0 && slot < b->unit_count && unit_is_op(&b->units[slot]) && b->units[slot].alive) {
        return slot;
    }
    for (int32_t i = 0; i < b->ally_count; i++) {
        int32_t s = b->ally_slots[i];
        if (!valid_slot(b, s)) continue;
        const ShUnit *u = &b->units[s];
        if (unit_is_op(u) && unit_on_field(u) && u->tile_r == r && u->tile_c == c) return s;
    }
    return -1;
}

static int32_t ally_down_at_tile(const ShBattle *b, const ShCombatSystemsCtx *ctx, int32_t r, int32_t c) {
    if (!b || !ctx) return -1;
    for (int32_t i = 0; i < b->ally_count; i++) {
        int32_t s = b->ally_slots[i];
        if (!valid_slot(b, s)) continue;
        const ShUnit *u = &b->units[s];
        if (!unit_is_op(u) || u->alive) continue;
        if (!ctx->units[s].carry_down_at_start) continue;
        int32_t ur = sh_grid_in_bounds(u->body_r, u->body_c) ? u->body_r : u->tile_r;
        int32_t uc = sh_grid_in_bounds(u->body_r, u->body_c) ? u->body_c : u->tile_c;
        if (ur == r && uc == c) return s;
    }
    return -1;
}

static const ShCsysHookMeta *hook_meta_ro(const ShHookCtx *ctx) {
    if (!ctx || !ctx->user_data) return NULL;
    const ShCsysHookMeta *m = (const ShCsysHookMeta *)ctx->user_data;
    return (m->magic == SH_CSYS_HOOK_META_MAGIC) ? m : NULL;
}

static ShCsysHookMeta *hook_meta_mut(ShHookCtx *ctx) {
    if (!ctx || !ctx->user_data) return NULL;
    ShCsysHookMeta *m = (ShCsysHookMeta *)ctx->user_data;
    return (m->magic == SH_CSYS_HOOK_META_MAGIC) ? m : NULL;
}

static uint32_t current_dmg_flags(const ShCombatSystemsCtx *csys, const ShHookCtx *ctx) {
    uint32_t f = 0u;
    if (csys && csys->dmg_flag_depth > 0) {
        f |= csys->dmg_flag_stack[csys->dmg_flag_depth - 1];
    }
    const ShCsysHookMeta *m = hook_meta_ro(ctx);
    if (m) f |= m->dmg_flags;
    return f;
}

static void push_dmg_flags(ShCombatSystemsCtx *csys, uint32_t flags) {
    if (csys && csys->dmg_flag_depth < SH_MAX_HOOK_DEPTH) {
        csys->dmg_flag_stack[csys->dmg_flag_depth++] = flags;
    }
}

static void pop_dmg_flags(ShCombatSystemsCtx *csys) {
    if (csys && csys->dmg_flag_depth > 0) {
        csys->dmg_flag_depth--;
    }
}

static void log_revive(ShCombatSystemsCtx *ctx, ShCsysReviveSource src) {
    if (ctx && ctx->revive_log_count < SH_CSYS_EVENT_LOG_CAP) {
        ctx->revive_log[ctx->revive_log_count++] = src;
    }
}

static void log_fatal(ShCombatSystemsCtx *ctx, ShCsysFatalSaver saver) {
    if (ctx && ctx->fatal_log_count < SH_CSYS_EVENT_LOG_CAP) {
        ctx->fatal_log[ctx->fatal_log_count++] = saver;
    }
}

/* =========================================================================
 * Hook-Aware Combat Primitives (damage, status, shield, weakness, revive)
 * ========================================================================= */

ShDmgType sh_csys_weakness_retype(
    const ShBattle *b, int32_t src_slot, int32_t dst_slot,
    double amount, ShDmgType cur_type,
    double def_ign_flat, double def_ign_pct, double res_ign_flat, double res_ign_pct) {
    if (!b || (cur_type != SH_DMG_PHYS && cur_type != SH_DMG_ARTS)) return cur_type;
    if (!valid_slot(b, dst_slot)) return cur_type;
    const ShUnitStats *ts = sh_unit_stats_fast(b, (ShUnit *)&b->units[dst_slot]);
    double dif = def_ign_flat, dip = def_ign_pct;
    double rif = res_ign_flat, rip = res_ign_pct;
    if (valid_slot(b, src_slot)) {
        const ShUnitStats *ss = sh_unit_stats_fast(b, (ShUnit *)&b->units[src_slot]);
        dif += ss->def_ignore_flat;
        dip += ss->def_ignore_pct;
        rif += ss->res_ignore_flat;
        rip += ss->res_ignore_pct;
    }
    double ph = sh_mitigate(amount, SH_DMG_PHYS, ts->def, ts->res, dif, dip, rif, rip, 0.0);
    double ar = sh_mitigate(amount, SH_DMG_ARTS, ts->def, ts->res, dif, dip, rif, rip, 0.0);
    if (ar > ph + SH_CSYS_EPS) return SH_DMG_ARTS;
    if (ph > ar + SH_CSYS_EPS) return SH_DMG_PHYS;
    return cur_type;
}

bool sh_csys_add_shield_layer(ShBattle *b, ShCombatSystemsCtx *ctx, int32_t target_slot, uint32_t key_hash, int32_t cap) {
    if (!b || !valid_slot(b, target_slot) || cap <= 0) return false;
    ShUnit *t = &b->units[target_slot];
    if (!t->alive) return false;
    int32_t idx = sh_unit_find_buff(b, t, key_hash);
    int32_t have = (idx >= 0) ? b->buff_pool[t->buff_ids[idx]].shield_hits : 0;
    if (have >= cap) return false;
    ShBuff bf;
    buff_init(&bf, key_hash, INFINITY, SH_REFRESH_REPLACE, false);
    bf.shield_hits = have + 1;
    bf.visible = true;
    sh_unit_add_buff(b, t, &bf);
    if (ctx) ctx->shield_layers_added++;
    return true;
}

bool sh_csys_holds_undying(const ShBattle *b, const ShCombatSystemsCtx *ctx, int32_t unit_slot) {
    if (!b || !ctx || !valid_slot(b, unit_slot)) return false;
    const ShUnit *u = &b->units[unit_slot];
    const ShCsysUnitRuntime *ur = &ctx->units[unit_slot];
    if (ur->undying_deploy_seq > 0 && ur->undying_deploy_seq == u->deploy_seq && b->time < ur->undying_until) {
        return true;
    }
    return ur->has_undying_flag;
}

static bool csys_redeploy_unit(ShBattle *b, ShCombatSystemsCtx *ctx, int32_t unit_slot,
                               bool has_tile, int32_t new_r, int32_t new_c, bool keep_sp) {
    if (!b || !valid_slot(b, unit_slot)) return false;
    ShUnit *u = &b->units[unit_slot];
    if (u->side != SH_SIDE_ALLY || u->kind != SH_KIND_OP || u->removed || u->alive) return false;

    int32_t r = has_tile ? new_r : (sh_grid_in_bounds(u->body_r, u->body_c) ? u->body_r : u->tile_r);
    int32_t c = has_tile ? new_c : (sh_grid_in_bounds(u->body_r, u->body_c) ? u->body_c : u->tile_c);
    if (sh_grid_in_bounds(r, c)) {
        int32_t occ = b->occ[r * SH_COLS + c];
        if (occ >= 0 && occ != unit_slot) return false;
        b->occ[r * SH_COLS + c] = (int16_t)unit_slot;
        u->tile_r = (int16_t)r;
        u->tile_c = (int16_t)c;
        u->x = (double)c;
        u->y = (double)r;
    }

    double saved_sp = 0.0;
    if (keep_sp && u->has_skill && u->ally_idx >= 0 && b->ally_ranges) {
        saved_sp = b->ally_ranges[u->ally_idx].skill.sp;
    }
    double saved_rt_sp = -1.0;
    if (ctx && ctx->units[unit_slot].skill_rt) {
        ShSkillRuntime *sk_rt = ctx->units[unit_slot].skill_rt;
        if (keep_sp) saved_rt_sp = sh_skill_rt_sp_total(sk_rt, b, u);
        if (sk_rt->active && sk_rt->kind != SH_SK_PASSIVE) {
            sh_skill_rt_end(sk_rt, b, u, keep_sp ? SH_SK_END_WITHDRAWN : SH_SK_END_DEATH);
        }
    }

    u->alive = true;
    u->deployed = true;
    u->hidden = false;
    u->down_at_home = false;
    u->has_body = false;
    u->respawn_at = INFINITY;
    u->deployed_at = b->time;
    u->deploy_seq = ++b->deploy_seq;
    u->aggro_seq = u->deploy_seq;
    u->atk_cd = 0.0;
    u->swing_active = false;
    if (b->down_op_count > 0) b->down_op_count--;

    const ShUnitStats *s = sh_unit_stats(b, u);
    u->hp = s->max_hp;

    if (u->has_skill && u->ally_idx >= 0 && b->ally_ranges) {
        ShSkill *sk = &b->ally_ranges[u->ally_idx].skill;
        sk->active = false;
        sk->active_left = 0.0;
        sk->sp = keep_sp ? saved_sp : sk->init_sp;
    }
    if (ctx && ctx->units[unit_slot].skill_rt) {
        sh_skill_rt_reset(ctx->units[unit_slot].skill_rt, b, u, keep_sp ? saved_rt_sp : -1.0);
    }

    sh_unit_refresh_range(b, u);
    b->block_zone_dirty = true;
    b->block_gen++;

    if (ctx && ctx->bus && sh_hooks_has(ctx->bus, SH_HOOK_DEPLOY)) {
        ShHookCtx dctx;
        sh_hook_ctx_init(&dctx);
        dctx.unit_slot = unit_slot;
        dctx.target_slot = unit_slot;
        sh_hooks_emit(ctx->bus, b, SH_HOOK_DEPLOY, &dctx);
    }
    return true;
}

bool sh_csys_revive_now(ShBattle *b, ShCombatSystemsCtx *ctx, ShHookCtx *death_ctx, ShCsysReviveSource by) {
    if (!b || !ctx || !death_ctx) return false;
    int32_t slot = death_ctx->unit_slot >= 0 ? death_ctx->unit_slot : death_ctx->target_slot;
    if (!valid_slot(b, slot)) return false;
    ShCsysHookMeta *meta = hook_meta_mut(death_ctx);
    if (meta && meta->death_reason != SH_CSYS_DEATH_KILLED) return false;
    if (death_ctx->prevented || (meta && meta->revived_by != SH_CSYS_REVIVE_NONE)) return false;
    ShUnit *u = &b->units[slot];
    if (!unit_is_op(u) || u->alive || u->removed) return false;

    if (!csys_redeploy_unit(b, ctx, slot, false, 0, 0, false)) return false;
    death_ctx->prevented = true;
    if (meta) meta->revived_by = by;
    log_revive(ctx, by);
    return true;
}

bool sh_csys_apply_status(
    ShBattle *b, ShCombatSystemsCtx *ctx, int32_t src_slot, int32_t dst_slot,
    ShStatusId status, double duration, double value) {
    (void)ctx;
    if (!b || !valid_slot(b, dst_slot) || status == SH_STATUS_NONE) return false;
    ShUnit *t = &b->units[dst_slot];
    if (!t->alive) return false;
    return sh_unit_apply_status(b, t, status, duration, value, src_slot);
}

double sh_csys_deal_damage(
    ShBattle *b, ShCombatSystemsCtx *ctx, int32_t src_slot, int32_t dst_slot,
    double amount, ShDmgType type, uint32_t dmg_flags) {
    if (!b || !valid_slot(b, dst_slot) || !(amount > 0.0)) return 0.0;
    ShUnit *t = &b->units[dst_slot];
    if (!t->alive) return 0.0;

    push_dmg_flags(ctx, dmg_flags);
    ShCsysHookMeta meta;
    sh_csys_hook_meta_init(&meta);
    meta.dmg_flags = dmg_flags;

    ShHookCtx hctx;
    sh_hook_ctx_init(&hctx);
    hctx.source_slot = src_slot;
    hctx.target_slot = dst_slot;
    hctx.credit_slot = src_slot;
    hctx.amount = amount;
    hctx.mul = 1.0;
    hctx.dmg_type = type;
    hctx.user_data = &meta;

    if (ctx && ctx->bus && sh_hooks_has(ctx->bus, SH_HOOK_HIT)) {
        sh_hooks_emit(ctx->bus, b, SH_HOOK_HIT, &hctx);
        if (hctx.cancel || hctx.prevented) { pop_dmg_flags(ctx); return 0.0; }
    }
    if (ctx && ctx->bus && sh_hooks_has(ctx->bus, SH_HOOK_DAMAGE_CALCULATE)) {
        sh_hooks_emit(ctx->bus, b, SH_HOOK_DAMAGE_CALCULATE, &hctx);
        if (hctx.cancel || hctx.prevented) { pop_dmg_flags(ctx); return 0.0; }
    }
    if (ctx && ctx->bus && sh_hooks_has(ctx->bus, SH_HOOK_DAMAGE_BEFORE_APPLY)) {
        sh_hooks_emit(ctx->bus, b, SH_HOOK_DAMAGE_BEFORE_APPLY, &hctx);
        if (hctx.cancel || hctx.prevented) { pop_dmg_flags(ctx); return 0.0; }
    }

    double dealt = 0.0;
    if (dmg_flags & SH_CDMG_HP_LOSS) {
        double eff = hctx.amount * hctx.mul;
        if (hctx.dmg_type == SH_DMG_PHYS) {
            const ShUnitStats *ts = sh_unit_stats_fast(b, t);
            eff = sh_mitigate(eff, SH_DMG_PHYS, ts->def, ts->res, 0.0, 0.0, 0.0, 0.0, 0.0);
        }
        if (eff >= t->hp && ctx && ctx->bus && sh_hooks_has(ctx->bus, SH_HOOK_FATAL)) {
            ShHookCtx fctx;
            sh_hook_ctx_init(&fctx);
            fctx.unit_slot = dst_slot;
            fctx.target_slot = dst_slot;
            fctx.source_slot = src_slot;
            fctx.amount = eff;
            sh_hooks_emit(ctx->bus, b, SH_HOOK_FATAL, &fctx);
            if (fctx.prevented) {
                t->hp = 1.0;
                pop_dmg_flags(ctx);
                return eff;
            }
        }
        dealt = sh_deal_hp_lose(b, src_slot, dst_slot, eff);
    } else {
        if (ctx && ctx->bus && sh_hooks_has(ctx->bus, SH_HOOK_HP_DAMAGE)) {
            sh_hooks_emit(ctx->bus, b, SH_HOOK_HP_DAMAGE, &hctx);
            if (hctx.cancel || hctx.prevented) { pop_dmg_flags(ctx); return 0.0; }
        }
        /* Pre-check fatal for savers if lethal */
        const ShUnitStats *ts = sh_unit_stats_fast(b, t);
        double est = sh_mitigate(hctx.amount * hctx.mul, hctx.dmg_type, ts->def, ts->res,
                                 hctx.def_ign_flat, hctx.def_ign_pct, hctx.res_ign_flat, hctx.res_ign_pct, 0.0);
        if (est >= t->hp && t->hp > 0.0 && ctx && ctx->bus && sh_hooks_has(ctx->bus, SH_HOOK_FATAL)) {
            ShHookCtx fctx;
            sh_hook_ctx_init(&fctx);
            fctx.unit_slot = dst_slot;
            fctx.target_slot = dst_slot;
            fctx.source_slot = src_slot;
            fctx.amount = est;
            sh_hooks_emit(ctx->bus, b, SH_HOOK_FATAL, &fctx);
            if (fctx.prevented) {
                if (t->hp > 1.0) t->hp = 1.0;
                pop_dmg_flags(ctx);
                return est;
            }
        }
        dealt = sh_deal_damage(b, src_slot, dst_slot, hctx.amount, hctx.dmg_type, hctx.mul,
                               hctx.def_ign_flat, hctx.def_ign_pct, hctx.res_ign_flat, hctx.res_ign_pct, true);
    }

    if (dealt > 0.0 && ctx && ctx->bus && sh_hooks_has(ctx->bus, SH_HOOK_DAMAGED)) {
        ShHookCtx dctx = hctx;
        dctx.amount = dealt;
        sh_hooks_emit(ctx->bus, b, SH_HOOK_DAMAGED, &dctx);
    }

    pop_dmg_flags(ctx);
    return dealt;
}

/* =========================================================================
 * Part 1: Complete Bonds Registry & Engine
 * (bonds/core.js, bonds/addon/battle.js, bonds/lethania.js,
 *  bonds/regulation.js, bonds/timers.js)
 * ========================================================================= */

typedef struct ShBondMeta {
    ShFullBondId id;
    const char *bond_id;
    bool is_core;
    int32_t thresholds[3];
    int32_t threshold_count;
} ShBondMeta;

static const ShBondMeta k_bond_meta[SH_FBOND_COUNT] = {
    /* 8 Core Bonds */
    { SH_FBOND_YAN,       "yanShip",       true,  {3, 6, 9}, 3 },
    { SH_FBOND_SARGON,    "sargonShip",    true,  {3, 6, 0}, 2 },
    { SH_FBOND_VICTORIA,  "victoriaShip",  true,  {3, 6, 0}, 2 },
    { SH_FBOND_KJERAG,    "kjeragShip",    true,  {3, 6, 0}, 2 },
    { SH_FBOND_LATERANO,  "lateranoShip",  true,  {3, 6, 0}, 2 },
    { SH_FBOND_EGIR,      "egirShip",      true,  {3, 5, 0}, 2 },
    { SH_FBOND_SIRACUSA,  "siracusaShip",  true,  {3, 6, 0}, 2 },
    { SH_FBOND_KAZIMIERZ, "kazimierzShip", true,  {3, 6, 0}, 2 },
    /* 15 Addon Bonds */
    { SH_FBOND_PRECI,     "preciShip",     false, {2, 3, 0}, 2 },
    { SH_FBOND_SWIFT,     "swiftShip",     false, {2, 0, 0}, 1 },
    { SH_FBOND_SKILLFUL,  "skillfulShip",  false, {2, 0, 0}, 1 },
    { SH_FBOND_ARCANE,    "arcaneShip",    false, {2, 3, 0}, 2 },
    { SH_FBOND_STEAD,     "steadShip",     false, {2, 3, 0}, 2 },
    { SH_FBOND_DEPUT,     "deputShip",     false, {2, 3, 0}, 2 },
    { SH_FBOND_VISI,      "visiShip",      false, {2, 0, 0}, 1 },
    { SH_FBOND_MIRA,      "miraShip",      false, {2, 0, 0}, 1 },
    { SH_FBOND_INVEST,    "investShip",    false, {3, 0, 0}, 1 },
    { SH_FBOND_RAID,      "raidShip",      false, {2, 0, 0}, 1 },
    { SH_FBOND_INDOM,     "indomShip",     false, {2, 3, 0}, 2 },
    { SH_FBOND_MANI,      "maniShip",      false, {1, 0, 0}, 1 },
    { SH_FBOND_EMPTY,     "emptyShip",     false, {2, 0, 0}, 1 },
    { SH_FBOND_SOLO,      "soloShip",      false, {1, 0, 0}, 1 },
    { SH_FBOND_SUNT,      "suntShip",      false, {2, 5, 0}, 2 },
    /* 4 Regulation Extra Bonds */
    { SH_FBOND_URSUS,     "ursusShip",     true,  {3, 6, 0}, 2 },
    { SH_FBOND_IBERIA,    "iberiaShip",    true,  {3, 6, 0}, 2 },
    { SH_FBOND_LETHANIA,  "lethaniaShip",  true,  {3, 6, 0}, 2 },
    { SH_FBOND_DOC,       "docShip",       false, {2, 3, 0}, 2 },
};

int32_t sh_bonds_full_registered_count(void) {
    return (int32_t)SH_FBOND_COUNT;
}

int32_t sh_bonds_full_id_from_name(const char *bond_id) {
    if (!bond_id || !*bond_id) return -1;
    for (int32_t i = 0; i < (int32_t)SH_FBOND_COUNT; i++) {
        if (strcmp(k_bond_meta[i].bond_id, bond_id) == 0) return i;
    }
    if (strcmp(bond_id, "aegirShip") == 0) return (int32_t)SH_FBOND_EGIR;
    if (strcmp(bond_id, "precisionShip") == 0) return (int32_t)SH_FBOND_PRECI;
    if (strcmp(bond_id, "fortressShip") == 0) return (int32_t)SH_FBOND_STEAD;
    if (strcmp(bond_id, "unyielding") == 0) return (int32_t)SH_FBOND_INDOM;
    return -1;
}

const char *sh_bonds_full_name_from_id(ShFullBondId id) {
    if ((unsigned int)id >= (unsigned int)SH_FBOND_COUNT) return "";
    return k_bond_meta[id].bond_id;
}

/* Exact PRD constant C solver (bonds/core.js prdConstant) */
double sh_csys_prd_constant(double p) {
    if (!(p > 0.0)) return 0.0;
    if (p >= 1.0) return 1.0;
    double lo = 0.0, hi = p;
    for (int32_t iter = 0; iter < 50; iter++) {
        double mid = 0.5 * (lo + hi);
        double exp_n = 0.0, not_yet = 1.0;
        int32_t n_max = (int32_t)ceil(1.0 / (mid > 1e-12 ? mid : 1e-12)) + 1;
        if (n_max > 100000) n_max = 100000;
        for (int32_t n = 1; n <= n_max && not_yet > 0.0; n++) {
            double pn = fmin(1.0, (double)n * mid);
            exp_n += (double)n * not_yet * pn;
            not_yet *= (1.0 - pn);
        }
        double rate = (exp_n > 0.0) ? (1.0 / exp_n) : 1.0;
        if (rate < p) lo = mid; else hi = mid;
    }
    return 0.5 * (lo + hi);
}

bool sh_csys_bond_active(const ShCombatSystemsCtx *ctx, int32_t player_idx, ShFullBondId bond) {
    if (!ctx || player_idx < 0 || player_idx >= SH_MAX_PLAYERS || (unsigned int)bond >= (unsigned int)SH_FBOND_COUNT) {
        return false;
    }
    return ctx->players[player_idx].bonds[bond].active;
}

int32_t sh_csys_bond_layers(const ShCombatSystemsCtx *ctx, int32_t player_idx, ShFullBondId bond) {
    if (!ctx || player_idx < 0 || player_idx >= SH_MAX_PLAYERS || (unsigned int)bond >= (unsigned int)SH_FBOND_COUNT) {
        return 0;
    }
    const ShPlayerBondStateFull *st = &ctx->players[player_idx].bonds[bond];
    return st->layers + st->temp_layers;
}

int32_t sh_csys_active_bond_count(const ShCombatSystemsCtx *ctx, int32_t player_idx) {
    if (!ctx || player_idx < 0 || player_idx >= SH_MAX_PLAYERS) return 0;
    int32_t cnt = 0;
    for (int32_t i = 0; i < (int32_t)SH_FBOND_COUNT; i++) {
        if (ctx->players[player_idx].bonds[i].active) cnt++;
    }
    return cnt;
}

static uint64_t unit_effective_own_bonds(const ShCombatSystemsCtx *ctx, int32_t unit_slot) {
    if (!ctx || unit_slot < 0 || unit_slot >= SH_MAX_UNITS) return 0u;
    return ctx->units[unit_slot].bond_mask | ctx->units[unit_slot].emblem_bond_mask;
}

/* Exact membership rule (support/index.js isMember):
 * own bonds (incl. 变形同构体 emblem) OR 调和 (maniShip) enjoying every active core bond */
bool sh_csys_is_bond_member(const ShCombatSystemsCtx *ctx, int32_t unit_slot, ShFullBondId bond) {
    if (!ctx || !ctx->battle || !valid_slot(ctx->battle, unit_slot) || (unsigned int)bond >= (unsigned int)SH_FBOND_COUNT) {
        return false;
    }
    uint64_t own = unit_effective_own_bonds(ctx, unit_slot);
    if ((own & SH_FBOND_BIT(bond)) != 0u) return true;
    if (k_bond_meta[bond].is_core && (own & SH_FBOND_BIT(SH_FBOND_MANI)) != 0u) {
        int32_t pidx = ctx->battle->units[unit_slot].player_idx;
        if (pidx >= 0 && pidx < SH_MAX_PLAYERS &&
            ctx->players[pidx].bonds[SH_FBOND_MANI].active &&
            ctx->players[pidx].bonds[bond].active) {
            return true;
        }
    }
    return false;
}

static bool bond_reached(const ShCombatSystemsCtx *ctx, int32_t pidx, ShFullBondId bond, int32_t need) {
    if (!ctx || pidx < 0 || pidx >= SH_MAX_PLAYERS || (unsigned int)bond >= (unsigned int)SH_FBOND_COUNT) return false;
    const ShPlayerBondStateFull *st = &ctx->players[pidx].bonds[bond];
    if (!st->active) return false;
    if (need <= 0) return true;
    if (st->count >= need) return true;
    const ShBondMeta *m = &k_bond_meta[bond];
    for (int32_t i = 0; i < m->threshold_count; i++) {
        if (m->thresholds[i] == need && st->tier >= i + 1) return true;
    }
    return false;
}

static int32_t bond_tier_of(const ShCombatSystemsCtx *ctx, int32_t pidx, ShFullBondId bond) {
    if (!ctx || pidx < 0 || pidx >= SH_MAX_PLAYERS || (unsigned int)bond >= (unsigned int)SH_FBOND_COUNT) return 0;
    const ShPlayerBondStateFull *st = &ctx->players[pidx].bonds[bond];
    if (!st->active) return 0;
    if (st->tier > 0) return st->tier;
    const ShBondMeta *m = &k_bond_meta[bond];
    int32_t t = 0;
    for (int32_t i = 0; i < m->threshold_count; i++) {
        if (st->count >= m->thresholds[i]) t = i + 1;
    }
    return t > 0 ? t : 1;
}

static ShFullBondId top_active_bond(const ShCombatSystemsCtx *ctx, int32_t pidx) {
    if (!ctx || pidx < 0 || pidx >= SH_MAX_PLAYERS) return SH_FBOND_COUNT;
    ShFullBondId best = SH_FBOND_COUNT;
    int32_t best_l = -1;
    for (int32_t i = 0; i < (int32_t)SH_FBOND_COUNT; i++) {
        if (!ctx->players[pidx].bonds[i].active) continue;
        int32_t lv = sh_csys_bond_layers(ctx, pidx, (ShFullBondId)i);
        if (lv > best_l) { best_l = lv; best = (ShFullBondId)i; }
    }
    return best;
}

static void emit_bond_layers_changed(ShBattle *b, ShCombatSystemsCtx *ctx, int32_t pidx, ShFullBondId bond, int32_t delta) {
    if (!b || !ctx || !ctx->bus || !sh_hooks_has(ctx->bus, SH_HOOK_BOND_LAYERS_CHANGED)) return;
    ShCsysHookMeta meta;
    sh_csys_hook_meta_init(&meta);
    meta.bond_id_idx = (int32_t)bond;
    ShHookCtx cctx;
    sh_hook_ctx_init(&cctx);
    cctx.source_slot = pidx;
    cctx.target_slot = (int32_t)bond;
    cctx.n = (double)delta;
    cctx.user_data = &meta;
    sh_hooks_emit(ctx->bus, b, SH_HOOK_BOND_LAYERS_CHANGED, &cctx);
}

int32_t sh_csys_add_bond_layers(
    ShBattle *b, ShCombatSystemsCtx *ctx, int32_t player_idx, ShFullBondId bond,
    int32_t delta, int32_t source_slot, ShCsysLayerReason reason, bool require_active) {
    if (!b || !ctx || !valid_player(b, player_idx) || (unsigned int)bond >= (unsigned int)SH_FBOND_COUNT) return 0;
    if (delta <= 0) return 0;
    if (ctx->players[player_idx].spec.disable_in_battle_layers) return 0;
    ShPlayerBondStateFull *st = &ctx->players[player_idx].bonds[bond];
    if (require_active && !st->active) return 0;

    int32_t gain = delta;
    if (ctx->bus && sh_hooks_has(ctx->bus, SH_HOOK_LAYER_GAIN)) {
        ShCsysHookMeta meta;
        sh_csys_hook_meta_init(&meta);
        meta.layer_reason = reason;
        meta.bond_id_idx = (int32_t)bond;
        if (valid_slot(b, source_slot)) {
            meta.tile_r = b->units[source_slot].tile_r;
            meta.tile_c = b->units[source_slot].tile_c;
            meta.has_tile = true;
        }
        ShHookCtx lctx;
        sh_hook_ctx_init(&lctx);
        lctx.source_slot = source_slot;
        lctx.unit_slot = player_idx;
        lctx.target_slot = (int32_t)bond;
        lctx.n = (double)gain;
        lctx.user_data = &meta;
        sh_hooks_emit(ctx->bus, b, SH_HOOK_LAYER_GAIN, &lctx);
        if (lctx.cancel || lctx.prevented) return 0;
        gain = (int32_t)floor(lctx.n + SH_CSYS_EPS);
        if (gain <= 0) return 0;
    }

    st->layers += gain;
    ctx->total_layer_gains += gain;
    emit_bond_layers_changed(b, ctx, player_idx, bond, gain);
    return gain;
}

int32_t sh_csys_add_temp_layers(
    ShBattle *b, ShCombatSystemsCtx *ctx, int32_t player_idx, ShFullBondId bond, int32_t delta) {
    if (!b || !ctx || !valid_player(b, player_idx) || (unsigned int)bond >= (unsigned int)SH_FBOND_COUNT) return 0;
    if (delta <= 0) return 0;
    ShPlayerBondStateFull *st = &ctx->players[player_idx].bonds[bond];
    st->temp_layers += delta;
    ctx->total_temp_layer_gains += delta;
    emit_bond_layers_changed(b, ctx, player_idx, bond, delta);
    return delta;
}

/* Forward declarations for cross-system interactions (Sargon/Victoria lend, Ursus extra) */
static bool csys_unit_is_sargon_narant(const ShCombatSystemsCtx *ctx, int32_t pidx) {
    return ctx && pidx >= 0 && pidx < SH_MAX_PLAYERS &&
           strcmp(ctx->players[pidx].spec.band_id, "band_narant") == 0;
}

static void csys_deploy_spawned_ally(ShBattle *b, int32_t slot, bool occupy_tile) {
    if (!b || !valid_slot(b, slot)) return;
    ShUnit *u = &b->units[slot];
    u->alive = true;
    u->deployed = true;
    u->hidden = false;
    u->deployed_at = b->time;
    u->deploy_seq = ++b->deploy_seq;
    if (occupy_tile && sh_grid_in_bounds(u->tile_r, u->tile_c)) {
        b->occ[u->tile_r * SH_COLS + u->tile_c] = (int16_t)slot;
    }
    if (u->ally_idx >= 0 && b->ally_ranges) {
        ShSkill *sk = &b->ally_ranges[u->ally_idx].skill;
        if (sk->enabled && !sk->auto_cast && b->cfg.start_op_cooldown > 0.0) {
            sk->op_ready_at = b->time + b->cfg.start_op_cooldown;
        }
    }
    sh_unit_refresh_range(b, u);
}

static bool csys_bench_switch(ShBattle *b, ShCombatSystemsCtx *ctx, int32_t dead_slot,
                              ShFullBondId bond_filter, uint64_t req_bond_mask,
                              bool melee_only, bool copy_devour) {
    if (!b || !ctx || !valid_slot(b, dead_slot)) return false;
    ShUnit *dead = &b->units[dead_slot];
    int32_t pidx = dead->player_idx;
    if (!valid_player(b, pidx) || dead->alive || dead->removed) return false;

    int32_t best_bi = -1;
    int32_t best_slot_idx = -1000000;
    for (int32_t i = 0; i < ctx->bench_count; i++) {
        const ShCsysBenchPiece *bp = &ctx->bench[i];
        if (bp->player_idx != pidx) continue;
        if (ctx->players[pidx].bench_taken[i]) continue;
        if (melee_only && bp->is_ranged) continue;
        if (bond_filter < SH_FBOND_COUNT && (bp->bond_mask & SH_FBOND_BIT(bond_filter)) == 0u) continue;
        if (req_bond_mask != 0u && (bp->bond_mask & req_bond_mask) != req_bond_mask) continue;
        if (bp->slot_idx > best_slot_idx) {
            best_slot_idx = bp->slot_idx;
            best_bi = i;
        }
    }
    if (best_bi < 0) return false;

    const ShCsysBenchPiece *bp = &ctx->bench[best_bi];
    int32_t r = dead->tile_r, c = dead->tile_c;
    dead->removed = true;
    if (sh_grid_in_bounds(r, c) && b->occ[r * SH_COLS + c] == dead_slot) {
        b->occ[r * SH_COLS + c] = -1;
    }

    int32_t range_rc[] = { 0, 0, 0, 1 };
    ShUnitBase ub = bp->base;
    if (ub.max_hp < 1.0) ub.max_hp = 2000.0;
    if (ub.atk <= 0.0) ub.atk = 500.0;
    if (ub.aspd <= 0.0) ub.aspd = 100.0;
    if (ub.bat <= 0.0) ub.bat = 1.0;
    if (ub.block_cnt <= 0.0) ub.block_cnt = bp->is_ranged ? 1.0 : 2.0;
    ShAttackProfile prof = bp->profile;
    if (prof.max_targets <= 0) prof.max_targets = 1;
    if (prof.multi_hit <= 0) prof.multi_hit = 1;
    if (prof.dmg_mul <= 0.0) prof.dmg_mul = 1.0;

    int32_t spawned = sh_battle_add_ally(b, pidx, SH_KIND_OP, r, c, (ShDir)dead->dir,
                                         !bp->is_ranged, &ub, &prof, NULL, range_rc, 2);
    if (spawned < 0) {
        dead->removed = false;
        return false;
    }
    csys_deploy_spawned_ally(b, spawned, true);

    ctx->players[pidx].bench_taken[best_bi] = true;
    ctx->units[spawned].configured = true;
    ctx->units[spawned].bond_mask = bp->bond_mask;
    ctx->units[spawned].is_ranged = bp->is_ranged;
    ctx->units[spawned].is_elite = bp->is_elite;
    ctx->units[spawned].tier = bp->tier > 0 ? bp->tier : 1;
    ctx->units[spawned].inventory_uid = bp->uid;

    /* Copy Aegir devour buff if requested (bondeffect_egir_2) */
    if (copy_devour) {
        uint32_t dk = sh_key_hash("bond:egir:devour");
        int32_t bi = sh_unit_find_buff(b, dead, dk);
        if (bi >= 0) {
            ShBuff copy = b->buff_pool[dead->buff_ids[bi]];
            add_passive_buff(b, &b->units[spawned], dk, &copy);
        }
    }

    ctx->bench_switches++;
    if (ctx->bus && sh_hooks_has(ctx->bus, SH_HOOK_DEPLOY)) {
        ShHookCtx dctx;
        sh_hook_ctx_init(&dctx);
        dctx.unit_slot = spawned;
        dctx.target_slot = spawned;
        sh_hooks_emit(ctx->bus, b, SH_HOOK_DEPLOY, &dctx);
    }
    return true;
}

/* ---- Standing Bond Passives (refreshed on attach & coalesced on layer changes) ---- */

static void apply_player_bond_passives(ShBattle *b, ShCombatSystemsCtx *ctx, int32_t pidx) {
    if (!valid_player(b, pidx)) return;
    ShPlayerCombatRuntime *pr = &ctx->players[pidx];

    /* 1. Yan (炎) */
    if (pr->bonds[SH_FBOND_YAN].active) {
        int32_t L = sh_csys_bond_layers(ctx, pidx, SH_FBOND_YAN);
        double atk_pct = 0.23 + 0.009 * (double)L;
        uint32_t k = sh_key_hash("bond:yan");
        ShBuff bf;
        buff_init(&bf, k, INFINITY, SH_REFRESH_REPLACE, true);
        buff_set_add(&bf, SH_ADD_ATK_PCT, atk_pct);
        for (int32_t i = 0; i < b->ally_count; i++) {
            int32_t s = b->ally_slots[i];
            if (!valid_slot(b, s) || b->units[s].player_idx != pidx) continue;
            if (!sh_csys_is_bond_member(ctx, s, SH_FBOND_YAN)) continue;
            add_passive_buff(b, &b->units[s], k, &bf);
        }
    }

    /* 2. Victoria (维多利亚) */
    if (pr->bonds[SH_FBOND_VICTORIA].active) {
        int32_t L = sh_csys_bond_layers(ctx, pidx, SH_FBOND_VICTORIA);
        double mul = 1.25 + 0.008 * (double)L;
        bool six = bond_reached(ctx, pidx, SH_FBOND_VICTORIA, 6);
        bool reg = (pr->bonds[SH_FBOND_VICTORIA].variant == SH_BOND_VAR_REGULATION);
        uint32_t kd = sh_key_hash("bond:victoria");
        uint32_t ka = sh_key_hash("bond:victoria:atk");
        for (int32_t i = 0; i < b->ally_count; i++) {
            int32_t s = b->ally_slots[i];
            if (!valid_slot(b, s) || b->units[s].player_idx != pidx) continue;
            if (!sh_csys_is_bond_member(ctx, s, SH_FBOND_VICTORIA)) continue;
            int32_t ic = ctx->units[s].item_count;
            if (ic >= 1) {
                ShBuff bf;
                buff_init(&bf, kd, INFINITY, SH_REFRESH_REPLACE, true);
                buff_set_mul(&bf, SH_MUL_DMG_DEALT, mul);
                add_passive_buff(b, &b->units[s], kd, &bf);
                if (six && !reg) {
                    double add_atk = 0.0;
                    for (int32_t j = 0; j < ic; j++) {
                        add_atk += item_id_is_golden(ctx->units[s].item_ids[j]) ? (0.5 + 0.3) : 0.5;
                    }
                    if (add_atk > 0.0) {
                        ShBuff bfa;
                        buff_init(&bfa, ka, INFINITY, SH_REFRESH_REPLACE, true);
                        buff_set_add(&bfa, SH_ADD_ATK_PCT, add_atk);
                        add_passive_buff(b, &b->units[s], ka, &bfa);
                    }
                }
            }
        }
    }

    /* 3. Kjerag (谢拉格) */
    if (pr->bonds[SH_FBOND_KJERAG].active) {
        uint32_t k = sh_key_hash("bond:kjerag");
        ShBuff bf;
        buff_init(&bf, k, INFINITY, SH_REFRESH_REPLACE, true);
        buff_set_mul(&bf, SH_MUL_DMG_DEALT, 1.25);
        for (int32_t i = 0; i < b->ally_count; i++) {
            int32_t s = b->ally_slots[i];
            if (!valid_slot(b, s) || b->units[s].player_idx != pidx) continue;
            if (!sh_csys_is_bond_member(ctx, s, SH_FBOND_KJERAG)) continue;
            add_passive_buff(b, &b->units[s], k, &bf);
        }
    }

    /* 4. Egir (阿戈尔) */
    if (pr->bonds[SH_FBOND_EGIR].active) {
        int32_t L = sh_csys_bond_layers(ctx, pidx, SH_FBOND_EGIR);
        double hp_pct = 0.35 + 0.01 * (double)L;
        uint32_t k = sh_key_hash("bond:egir");
        ShBuff bf;
        buff_init(&bf, k, INFINITY, SH_REFRESH_REPLACE, true);
        buff_set_add(&bf, SH_ADD_HP_PCT, hp_pct);
        for (int32_t i = 0; i < b->ally_count; i++) {
            int32_t s = b->ally_slots[i];
            if (!valid_slot(b, s) || b->units[s].player_idx != pidx) continue;
            if (!sh_csys_is_bond_member(ctx, s, SH_FBOND_EGIR)) continue;
            add_passive_buff(b, &b->units[s], k, &bf);
        }
    }

    /* 5. Kazimierz (卡西米尔) deploy ramp */
    if (pr->bonds[SH_FBOND_KAZIMIERZ].active && pr->kaz_deploys > 0) {
        int32_t L = sh_csys_bond_layers(ctx, pidx, SH_FBOND_KAZIMIERZ);
        double cap = 0.5 + 0.01 * (double)L;
        double bonus = fmax(0.0, fmin(cap, (double)pr->kaz_deploys * 0.2));
        if (bonus > 0.0) {
            uint32_t k = sh_key_hash("bond:kazimierz");
            ShBuff bf;
            buff_init(&bf, k, INFINITY, SH_REFRESH_REPLACE, true);
            buff_set_add(&bf, SH_ADD_ATK_PCT, bonus);
            for (int32_t i = 0; i < b->ally_count; i++) {
                int32_t s = b->ally_slots[i];
                if (!valid_slot(b, s) || b->units[s].player_idx != pidx) continue;
                if (!sh_csys_is_bond_member(ctx, s, SH_FBOND_KAZIMIERZ)) continue;
                add_passive_buff(b, &b->units[s], k, &bf);
            }
        }
    }

    /* 6. Preci (精准) */
    if (pr->bonds[SH_FBOND_PRECI].active) {
        int32_t L = sh_csys_bond_layers(ctx, pidx, SH_FBOND_PRECI);
        bool wide = bond_tier_of(ctx, pidx, SH_FBOND_PRECI) >= 2;
        uint32_t k = sh_key_hash("bond:preciShip");
        ShBuff bf;
        buff_init(&bf, k, INFINITY, SH_REFRESH_REPLACE, true);
        buff_set_add(&bf, SH_ADD_ATK_PCT, 0.10 + 0.012 * (double)L);
        if (wide) {
            buff_set_add(&bf, SH_ADD_DEF_IGNORE_PCT, 0.30);
            buff_set_add(&bf, SH_ADD_RES_IGNORE_PCT, 0.30);
        }
        for (int32_t i = 0; i < b->ally_count; i++) {
            int32_t s = b->ally_slots[i];
            if (!valid_slot(b, s) || b->units[s].player_idx != pidx || !unit_is_op(&b->units[s])) continue;
            if (sh_csys_is_bond_member(ctx, s, SH_FBOND_PRECI) || (wide && unit_is_ranged_op(ctx, b, s))) {
                add_passive_buff(b, &b->units[s], k, &bf);
            }
        }
    }

    /* 7. Stead (坚守) */
    if (pr->bonds[SH_FBOND_STEAD].active) {
        int32_t L = sh_csys_bond_layers(ctx, pidx, SH_FBOND_STEAD);
        uint32_t k = sh_key_hash("bond:steadShip");
        ShBuff bf;
        buff_init(&bf, k, INFINITY, SH_REFRESH_REPLACE, true);
        buff_set_add(&bf, SH_ADD_HP_PCT, 0.25 + 0.012 * (double)L);
        for (int32_t i = 0; i < b->ally_count; i++) {
            int32_t s = b->ally_slots[i];
            if (!valid_slot(b, s) || b->units[s].player_idx != pidx || !unit_is_op(&b->units[s])) continue;
            add_passive_buff(b, &b->units[s], k, &bf);
        }
    }

    /* 8. Deput (助力) */
    if (pr->bonds[SH_FBOND_DEPUT].active) {
        int32_t L = sh_csys_bond_layers(ctx, pidx, SH_FBOND_DEPUT);
        uint32_t k = sh_key_hash("bond:deputShip");
        ShBuff bf;
        buff_init(&bf, k, INFINITY, SH_REFRESH_REPLACE, true);
        buff_set_add(&bf, SH_ADD_DEF_PCT, 0.15 + 0.012 * (double)L);
        buff_set_mul(&bf, SH_MUL_REDEPLOY, 0.70);
        for (int32_t i = 0; i < b->ally_count; i++) {
            int32_t s = b->ally_slots[i];
            if (!valid_slot(b, s) || b->units[s].player_idx != pidx || !unit_is_op(&b->units[s])) continue;
            add_passive_buff(b, &b->units[s], k, &bf);
        }
    }

    /* 9. Raid (突袭) milestone & active jump buff scaling */
    if (pr->bonds[SH_FBOND_RAID].active) {
        int32_t L = sh_csys_bond_layers(ctx, pidx, SH_FBOND_RAID);
        if (L >= 50) {
            uint32_t ka = sh_key_hash("bond:raidShip:aspd");
            ShBuff bfa;
            buff_init(&bfa, ka, INFINITY, SH_REFRESH_REPLACE, true);
            buff_set_add(&bfa, SH_ADD_ASPD, 50.0);
            for (int32_t i = 0; i < b->ally_count; i++) {
                int32_t s = b->ally_slots[i];
                if (!valid_slot(b, s) || b->units[s].player_idx != pidx || !unit_is_op(&b->units[s])) continue;
                add_passive_buff(b, &b->units[s], ka, &bfa);
            }
            pr->raid_milestone_done = true;
        }
        uint32_t kr = sh_key_hash("bond:raidShip");
        double v = 0.25 + 0.01 * (double)L;
        for (int32_t i = 0; i < b->ally_count; i++) {
            int32_t s = b->ally_slots[i];
            if (!valid_slot(b, s) || b->units[s].player_idx != pidx) continue;
            int32_t bi = sh_unit_find_buff(b, &b->units[s], kr);
            if (bi >= 0) {
                ShBuff *ex = &b->buff_pool[b->units[s].buff_ids[bi]];
                buff_set_add(ex, SH_ADD_ATK_PCT, v);
                buff_set_add(ex, SH_ADD_HP_PCT, v);
                sh_unit_mark_dirty(&b->units[s]);
            }
        }
    }

    /* 10. Empty (协防干员), Solo (独行), Sunt (绝技) */
    if (pr->bonds[SH_FBOND_EMPTY].active) {
        uint32_t ke = sh_key_hash("bond:emptyShip");
        uint32_t kd = sh_key_hash("bond:emptyShip:dmg");
        ShBuff bfe;
        buff_init(&bfe, ke, INFINITY, SH_REFRESH_REPLACE, true);
        buff_set_mul(&bfe, SH_MUL_PHYS_TAKEN, 0.80);
        buff_set_mul(&bfe, SH_MUL_ARTS_TAKEN, 0.80);
        for (int32_t i = 0; i < b->ally_count; i++) {
            int32_t s = b->ally_slots[i];
            if (!valid_slot(b, s) || b->units[s].player_idx != pidx || !unit_is_op(&b->units[s])) continue;
            add_passive_buff(b, &b->units[s], ke, &bfe);
            if (sh_csys_is_bond_member(ctx, s, SH_FBOND_EMPTY)) {
                ShBuff bfd;
                buff_init(&bfd, kd, INFINITY, SH_REFRESH_REPLACE, true);
                buff_set_mul(&bfd, SH_MUL_DMG_DEALT, unit_is_elite(ctx, s) ? 1.40 : 1.20);
                add_passive_buff(b, &b->units[s], kd, &bfd);
            }
        }
    }
    if (pr->bonds[SH_FBOND_SOLO].active) {
        uint32_t ks = sh_key_hash("bond:soloShip");
        ShBuff bfs;
        buff_init(&bfs, ks, INFINITY, SH_REFRESH_REPLACE, true);
        buff_set_add(&bfs, SH_ADD_ATK_PCT, 0.60);
        buff_set_add(&bfs, SH_ADD_HP_PCT, 0.60);
        for (int32_t i = 0; i < b->ally_count; i++) {
            int32_t s = b->ally_slots[i];
            if (!valid_slot(b, s) || b->units[s].player_idx != pidx) continue;
            if (sh_csys_is_bond_member(ctx, s, SH_FBOND_SOLO)) add_passive_buff(b, &b->units[s], ks, &bfs);
        }
    }
    if (pr->bonds[SH_FBOND_SUNT].active) {
        bool t2 = bond_tier_of(ctx, pidx, SH_FBOND_SUNT) >= 2;
        uint32_t ku = sh_key_hash("bond:suntShip");
        ShBuff bfu;
        buff_init(&bfu, ku, INFINITY, SH_REFRESH_REPLACE, true);
        buff_set_add(&bfu, SH_ADD_ATK_PCT, 0.30);
        for (int32_t i = 0; i < b->ally_count; i++) {
            int32_t s = b->ally_slots[i];
            if (!valid_slot(b, s) || b->units[s].player_idx != pidx || !unit_is_op(&b->units[s])) continue;
            if (!unit_is_elite(ctx, s)) continue;
            add_passive_buff(b, &b->units[s], ku, &bfu);
            if (t2 && !ctx->units[s].sunt_sp_applied) {
                ctx->units[s].sunt_sp_applied = true;
                if (ctx->units[s].skill_rt) {
                    sh_skill_rt_set_cost_mul(ctx->units[s].skill_rt, b, &b->units[s],
                                             ctx->units[s].skill_rt->sp_cost_mul * 0.70);
                } else if (b->units[s].has_skill && b->units[s].ally_idx >= 0 && b->ally_ranges) {
                    b->ally_ranges[b->units[s].ally_idx].skill.sp_cost *= 0.70;
                }
            }
        }
    }

    /* 11. Regulation Ursus (乌萨斯) */
    if (pr->bonds[SH_FBOND_URSUS].active) {
        int32_t L = sh_csys_bond_layers(ctx, pidx, SH_FBOND_URSUS);
        uint32_t k = sh_key_hash("bond:ursus");
        ShBuff bf;
        buff_init(&bf, k, INFINITY, SH_REFRESH_REPLACE, true);
        buff_set_add(&bf, SH_ADD_ATK_PCT, 0.35 + 0.0075 * (double)L);
        buff_set_add(&bf, SH_ADD_HP_PCT, 0.10 + 0.003 * (double)L);
        for (int32_t i = 0; i < b->ally_count; i++) {
            int32_t s = b->ally_slots[i];
            if (!valid_slot(b, s) || b->units[s].player_idx != pidx) continue;
            if (sh_csys_is_bond_member(ctx, s, SH_FBOND_URSUS)) add_passive_buff(b, &b->units[s], k, &bf);
        }
    }

    /* 12. Regulation Lethania (莱塔尼亚) */
    if (pr->bonds[SH_FBOND_LETHANIA].active) {
        int32_t L = sh_csys_bond_layers(ctx, pidx, SH_FBOND_LETHANIA);
        uint32_t k = sh_key_hash("bond:lethania");
        ShBuff bf;
        buff_init(&bf, k, INFINITY, SH_REFRESH_REPLACE, true);
        buff_set_add(&bf, SH_ADD_ATK_PCT, 0.30 + 0.01 * (double)L);
        int32_t chorus_cnt = 0;
        for (int32_t i = 0; i < b->ally_count; i++) {
            int32_t s = b->ally_slots[i];
            if (!valid_slot(b, s) || b->units[s].player_idx != pidx) continue;
            if (ctx->units[s].is_lethania_chorus && b->units[s].alive) chorus_cnt++;
            if (sh_csys_is_bond_member(ctx, s, SH_FBOND_LETHANIA) ||
                ctx->units[s].is_lethania_note || ctx->units[s].is_lethania_chorus) {
                add_passive_buff(b, &b->units[s], k, &bf);
            }
        }
        uint32_t ka = sh_key_hash("bond:lethania:aura");
        for (int32_t i = 0; i < b->ally_count; i++) {
            int32_t s = b->ally_slots[i];
            if (!valid_slot(b, s) || b->units[s].player_idx != pidx || !unit_is_op(&b->units[s])) continue;
            if (!sh_csys_is_bond_member(ctx, s, SH_FBOND_LETHANIA)) continue;
            if (chorus_cnt > 0) {
                ShBuff bfa;
                buff_init(&bfa, ka, INFINITY, SH_REFRESH_REPLACE, true);
                buff_set_add(&bfa, SH_ADD_ASPD, 20.0 * (double)chorus_cnt);
                add_passive_buff(b, &b->units[s], ka, &bfa);
            } else {
                remove_buff_by_key(b, &b->units[s], ka);
            }
        }
    }
}

/* ---- Skillful (灵巧) Aura Update ---- */

static void update_skillful_aura(ShBattle *b, ShCombatSystemsCtx *ctx, int32_t pidx) {
    if (!valid_player(b, pidx) || !ctx->players[pidx].bonds[SH_FBOND_SKILLFUL].active) return;
    int32_t L = sh_csys_bond_layers(ctx, pidx, SH_FBOND_SKILLFUL);
    double aspd_v = 10.0 + 1.0 * (double)L;
    bool wide = (L >= 40);
    static const int32_t N4[4][2] = { {1,0}, {-1,0}, {0,1}, {0,-1} };
    static const int32_t N8[8][2] = { {1,0}, {-1,0}, {0,1}, {0,-1}, {1,1}, {1,-1}, {-1,1}, {-1,-1} };
    int32_t n_off = wide ? 8 : 4;
    const int32_t (*offs)[2] = wide ? N8 : N4;

    bool covered[SH_MAX_ALLIES];
    memset(covered, 0, sizeof(covered));

    for (int32_t i = 0; i < b->ally_count; i++) {
        int32_t ms = b->ally_slots[i];
        if (!valid_slot(b, ms) || b->units[ms].player_idx != pidx) continue;
        if (!sh_csys_is_bond_member(ctx, ms, SH_FBOND_SKILLFUL)) continue;
        const ShUnit *m = &b->units[ms];
        bool active = unit_on_field(m) || (!b->started && m->alive && !m->removed && !m->hidden);
        bool down_body = !active && !m->removed && m->has_body;
        if (!active && !down_body) continue;
        if (active) covered[i] = true;
        int32_t mr = active ? m->tile_r : m->body_r;
        int32_t mc = active ? m->tile_c : m->body_c;
        for (int32_t o = 0; o < n_off; o++) {
            int32_t nr = mr + offs[o][0], nc = mc + offs[o][1];
            for (int32_t j = 0; j < b->ally_count; j++) {
                int32_t as = b->ally_slots[j];
                if (!valid_slot(b, as) || b->units[as].player_idx != pidx) continue;
                const ShUnit *a = &b->units[as];
                bool a_on = unit_on_field(a) || (!b->started && a->alive && !a->removed && !a->hidden);
                if (unit_is_op(a) && a_on && a->tile_r == nr && a->tile_c == nc) {
                    covered[j] = true;
                }
            }
        }
    }

    uint32_t k = sh_key_hash("bond:skillfulShip");
    for (int32_t i = 0; i < b->ally_count; i++) {
        int32_t s = b->ally_slots[i];
        if (!valid_slot(b, s) || b->units[s].player_idx != pidx) continue;
        if (covered[i]) {
            ShBuff bf;
            buff_init(&bf, k, INFINITY, SH_REFRESH_REPLACE, false);
            buff_set_add(&bf, SH_ADD_ASPD, aspd_v);
            sh_unit_add_buff(b, &b->units[s], &bf);
        } else {
            remove_buff_by_key(b, &b->units[s], k);
        }
    }
}

/* ---- Sargon 6 ATK Stack Sync ---- */

static void sync_sargon_atk(ShBattle *b, ShUnit *u) {
    if (!b || !u) return;
    uint32_t k_stack = sh_key_hash("bond:sargon");
    uint32_t k_atk = sh_key_hash("bond:sargon:atk");
    int32_t n = 0;
    for (int32_t i = 0; i < u->buff_count; i++) {
        if (b->buff_pool[u->buff_ids[i]].key_hash == k_stack) n++;
    }
    if (n > 0 && u->alive) {
        ShBuff bf;
        buff_init(&bf, k_atk, INFINITY, SH_REFRESH_REPLACE, false);
        buff_set_add(&bf, SH_ADD_ATK_PCT, 0.12 * (double)n);
        sh_unit_add_buff(b, u, &bf);
    } else {
        remove_buff_by_key(b, u, k_atk);
    }
}

/* ---- Egir Battle-Start Devour (bonds/core.js devour) ---- */

static int32_t cmp_egir_order(const ShBattle *b, int32_t sa, int32_t sb) {
    const ShUnit *a = &b->units[sa], *ub = &b->units[sb];
    int32_t ca = board_col(b, a, false), cb = board_col(b, ub, false);
    if (ca != cb) return ca - cb;
    if (ub->tile_r != a->tile_r) return ub->tile_r - a->tile_r; /* higher row first */
    return a->id - ub->id;
}

static int32_t cmp_egir_revive_scan(const ShBattle *b, int32_t sa, int32_t sb) {
    const ShUnit *a = &b->units[sa], *ub = &b->units[sb];
    int32_t ca = board_col(b, a, false), cb = board_col(b, ub, false);
    if (ca != cb) return ca - cb;
    if (a->tile_r != ub->tile_r) return a->tile_r - ub->tile_r; /* bottom-left to top-right */
    return a->id - ub->id;
}

static void run_egir_devour(ShBattle *b, ShCombatSystemsCtx *ctx, int32_t pidx) {
    int32_t order[SH_MAX_ALLIES];
    int32_t order_cnt = 0;
    for (int32_t i = 0; i < b->ally_count; i++) {
        int32_t s = b->ally_slots[i];
        if (!valid_slot(b, s) || b->units[s].player_idx != pidx) continue;
        if (!sh_csys_is_bond_member(ctx, s, SH_FBOND_EGIR)) continue;
        if (unit_on_field(&b->units[s]) || ctx->units[s].carry_down_at_start) {
            order[order_cnt++] = s;
        }
    }
    /* Insertion sort by egirOrder */
    for (int32_t i = 1; i < order_cnt; i++) {
        int32_t key = order[i], j = i - 1;
        while (j >= 0 && cmp_egir_order(b, order[j], key) > 0) {
            order[j + 1] = order[j];
            j--;
        }
        order[j + 1] = key;
    }

    int32_t mark_src[256], mark_dst[256], mark_cnt = 0;
    bool marked_matrix[SH_MAX_ALLIES][SH_MAX_ALLIES];
    memset(marked_matrix, 0, sizeof(marked_matrix));
    int32_t slot_to_ord[SH_MAX_UNITS];
    for (int32_t i = 0; i < b->unit_count; i++) slot_to_ord[i] = -1;
    for (int32_t i = 0; i < order_cnt; i++) slot_to_ord[order[i]] = i;

    static const int32_t N4[4][2] = { {1,0}, {-1,0}, {0,1}, {0,-1} };

    for (int32_t oi = 0; oi < order_cnt; oi++) {
        int32_t ms = order[oi];
        bool seen[SH_MAX_UNITS];
        memset(seen, 0, sizeof(seen));
        seen[ms] = true;
        int32_t queue[64], qh = 0, qt = 0;
        queue[qt++] = ms;
        int32_t mine[64], mine_cnt = 0;

        for (int32_t guard = 0; qh < qt && guard < 64; guard++) {
            int32_t xs = queue[qh++];
            const ShUnit *xu = &b->units[xs];
            bool has_trench = sh_csys_carries_item(ctx, xs, "chess_item_6_04_e");
            int32_t cand[4], cand_cnt = 0;
            if (has_trench) {
                for (int32_t d = 0; d < 4; d++) {
                    int32_t tr = xu->tile_r + N4[d][0], tc = xu->tile_c + N4[d][1];
                    int32_t ts = ally_op_at_tile(b, tr, tc);
                    if (ts < 0) ts = ally_down_at_tile(b, ctx, tr, tc);
                    if (ts >= 0) cand[cand_cnt++] = ts;
                }
            } else {
                int32_t dr = 0, dc = 0;
                sh_dir_vec((ShDir)xu->dir, &dr, &dc);
                int32_t tr = xu->tile_r + dr, tc = xu->tile_c + dc;
                int32_t ts = ally_op_at_tile(b, tr, tc);
                if (ts < 0) ts = ally_down_at_tile(b, ctx, tr, tc);
                if (ts >= 0) cand[cand_cnt++] = ts;
            }
            for (int32_t ci = 0; ci < cand_cnt; ci++) {
                int32_t ts = cand[ci];
                if (seen[ts]) continue;
                int32_t ti_ord = slot_to_ord[ts];
                if (ti_ord >= 0 && marked_matrix[ti_ord][oi]) continue;
                seen[ts] = true;
                if (mine_cnt < 64) mine[mine_cnt++] = ts;
                if (ti_ord >= 0) marked_matrix[oi][ti_ord] = true;
                if (sh_csys_is_bond_member(ctx, ts, SH_FBOND_EGIR) && qt < 64) {
                    queue[qt++] = ts;
                }
            }
        }

        if (mine_cnt == 0) continue;
        double sum_atk = 0.0, sum_block = 0.0, sum_hp = 0.0;
        for (int32_t k = 0; k < mine_cnt; k++) {
            int32_t ts = mine[k];
            const ShUnitBase *tb = sh_unit_base_ro(b, &b->units[ts]);
            if (tb) {
                sum_atk += tb->atk;
                sum_block += tb->block_cnt;
                sum_hp += tb->max_hp;
            }
            if (mark_cnt < 256) {
                mark_src[mark_cnt] = ms;
                mark_dst[mark_cnt] = ts;
                mark_cnt++;
            }
        }
        ShBuff bf;
        uint32_t dk = sh_key_hash("bond:egir:devour");
        buff_init(&bf, dk, INFINITY, SH_REFRESH_REPLACE, true);
        if (sum_atk > 0.0) buff_set_add(&bf, SH_ADD_ATK_FINAL, sum_atk);
        if (sum_block > 0.0) buff_set_add(&bf, SH_ADD_BLOCK_CNT, sum_block);
        if (sh_csys_carries_item(ctx, ms, "chess_item_6_04_e") &&
            sh_csys_carries_item(ctx, ms, "chess_item_3_07_e") && sum_hp > 0.0) {
            buff_set_add(&bf, SH_ADD_HP_FLAT, sum_hp);
        }
        add_passive_buff(b, &b->units[ms], dk, &bf);
    }

    int32_t dep_seq[SH_MAX_UNITS];
    bool layered[SH_MAX_UNITS];
    memset(layered, 0, sizeof(layered));
    for (int32_t i = 0; i < mark_cnt; i++) {
        dep_seq[mark_dst[i]] = b->units[mark_dst[i]].deploy_seq;
    }

    for (int32_t i = 0; i < mark_cnt; i++) {
        int32_t ms = mark_src[i], ts = mark_dst[i];
        ShUnit *tu = &b->units[ts];
        if (!tu->alive || tu->deploy_seq != dep_seq[ts]) continue;
        ctx->devour_marks_resolved++;
        if (!ctx->units[ts].carry_restored_hp) {
            sh_csys_deal_damage(b, ctx, ms, ts, 5000.0, SH_DMG_PHYS, SH_CDMG_HP_LOSS);
        }
        if (!layered[ts]) {
            layered[ts] = true;
            sh_csys_add_bond_layers(b, ctx, pidx, SH_FBOND_EGIR, unit_tier(ctx, ts), ms, SH_CSYS_LAYER_BOND, true);
        }
    }
}

static void flush_egir_devour_revives(ShBattle *b, ShCombatSystemsCtx *ctx, int32_t pidx) {
    ShPlayerCombatRuntime *pr = &ctx->players[pidx];
    if (!pr->bonds[SH_FBOND_EGIR].active || pr->bonds[SH_FBOND_EGIR].variant == SH_BOND_VAR_REGULATION) return;
    if (!bond_reached(ctx, pidx, SH_FBOND_EGIR, 5)) return;

    /* Include carried-down members in positional scan */
    for (int32_t i = 0; i < b->ally_count; i++) {
        int32_t s = b->ally_slots[i];
        if (!valid_slot(b, s) || b->units[s].player_idx != pidx) continue;
        if (!unit_is_op(&b->units[s]) || !sh_csys_is_bond_member(ctx, s, SH_FBOND_EGIR)) continue;
        if (ctx->units[s].aegir_ko_spent || !ctx->units[s].carry_down_at_start || b->units[s].alive) continue;
        ctx->units[s].aegir_ko_spent = true;
        if (pr->aegir_devour_batch_cnt < SH_MAX_ALLIES) {
            pr->aegir_devour_batch[pr->aegir_devour_batch_cnt++] = s;
        }
    }

    int32_t n = pr->aegir_devour_batch_cnt;
    for (int32_t i = 1; i < n; i++) {
        int32_t key = pr->aegir_devour_batch[i], j = i - 1;
        while (j >= 0 && cmp_egir_revive_scan(b, pr->aegir_devour_batch[j], key) > 0) {
            pr->aegir_devour_batch[j + 1] = pr->aegir_devour_batch[j];
            j--;
        }
        pr->aegir_devour_batch[j + 1] = key;
    }

    for (int32_t i = 0; i < n && pr->aegir_revives_used < 3; i++) {
        int32_t s = pr->aegir_devour_batch[i];
        if (!valid_slot(b, s) || b->units[s].alive || b->units[s].removed) continue;
        if (csys_redeploy_unit(b, ctx, s, false, 0, 0, false)) {
            pr->aegir_revives_used++;
            log_revive(ctx, SH_CSYS_REVIVE_AEGIR);
        }
    }
    pr->aegir_devour_batch_cnt = 0;
}

/* ---- Yan 6/9 Yanyou Summon Spawn ---- */

static void spawn_yan_yanyou(ShBattle *b, ShCombatSystemsCtx *ctx, int32_t pidx) {
    ShPlayerCombatRuntime *pr = &ctx->players[pidx];
    if (pr->yan_summoned) return;
    if (!bond_reached(ctx, pidx, SH_FBOND_YAN, 6)) return;
    bool ex9 = bond_reached(ctx, pidx, SH_FBOND_YAN, 9);

    double sum_atk = 0.0, sum_hp = 0.0;
    int32_t anchor_r = 10, anchor_c = 5;
    for (int32_t i = 0; i < b->ally_count; i++) {
        int32_t s = b->ally_slots[i];
        if (!valid_slot(b, s) || b->units[s].player_idx != pidx) continue;
        ShUnit *u = &b->units[s];
        if (!unit_is_op(u) || !unit_on_field(u)) continue;
        /* PRTS: count real yanShip ops only (not pure 调和) */
        if ((unit_effective_own_bonds(ctx, s) & SH_FBOND_BIT(SH_FBOND_YAN)) == 0u) continue;
        const ShUnitStats *st = sh_unit_stats(b, u);
        sum_atk += st->atk;
        sum_hp += st->max_hp;
        anchor_r = u->tile_r;
        anchor_c = u->tile_c;
    }
    if (!(sum_hp > 0.0)) return;
    pr->yan_summoned = true;

    int32_t count = ex9 ? 2 : 1;
    int32_t range_rc[] = { -1,-1,-1,0,-1,1, 0,-1,0,0,0,1, 1,-1,1,0,1,1 };
    for (int32_t k = 0; k < count; k++) {
        ShUnitBase ub;
        memset(&ub, 0, sizeof(ub));
        ub.max_hp = 3000.0 + sum_hp * 0.30;
        ub.atk = 500.0 + sum_atk * 0.30;
        ub.def = 200.0;
        ub.res = 20.0;
        ub.aspd = 100.0;
        ub.bat = 1.6;
        ub.move_speed = 1.0;
        ShAttackProfile prof;
        memset(&prof, 0, sizeof(prof));
        prof.dmg_type = SH_DMG_ARTS;
        prof.ranged = true;
        prof.can_hit_fly = true;
        prof.max_targets = 3;
        prof.multi_hit = 1;
        prof.dmg_mul = 1.0;
        prof.elem_id = (int32_t)SH_ELEM_BURN;
        prof.elem_ratio = 0.20;

        int32_t slot = sh_battle_add_ally(b, pidx, SH_KIND_TOKEN, anchor_r, anchor_c, SH_DIR_RIGHT,
                                          false, &ub, &prof, NULL, range_rc, 9);
        if (slot < 0) continue;
        csys_deploy_spawned_ally(b, slot, false);
        b->units[slot].motion = (uint8_t)SH_MOTION_FLY;
        ctx->units[slot].configured = true;
        ctx->units[slot].is_yanyou = true;
        ctx->units[slot].is_enemy_record = true;
        if (ex9) {
            ShBuff bf;
            uint32_t kk = sh_key_hash("bond:yan:ex9");
            buff_init(&bf, kk, INFINITY, SH_REFRESH_REPLACE, true);
            buff_set_mul(&bf, SH_MUL_ATK, 1.5);
            buff_set_mul(&bf, SH_MUL_DMG_TAKEN, 0.1);
            add_passive_buff(b, &b->units[slot], kk, &bf);
        }
        pr->yan_summon_count++;
        ctx->yanyou_spawned++;
    }
}

/* ---- Kjerag 6 Cold Wind Scheduler ---- */

static void kjerag_wind_cb(ShBattle *b, uint32_t sched_id, int32_t fire_count, void *user_ctx) {
    (void)sched_id; (void)fire_count;
    ShCombatSystemsCtx *ctx = (ShCombatSystemsCtx *)user_ctx;
    if (!b || !ctx || b->finished) return;
    for (int32_t pidx = 0; pidx < b->player_count && pidx < SH_MAX_PLAYERS; pidx++) {
        ShPlayerCombatRuntime *pr = &ctx->players[pidx];
        if (!pr->bonds[SH_FBOND_KJERAG].active || pr->bonds[SH_FBOND_KJERAG].variant == SH_BOND_VAR_REGULATION) continue;
        if (!bond_reached(ctx, pidx, SH_FBOND_KJERAG, 6)) continue;
        double dur = 20.0 + 0.1 * (double)sh_csys_bond_layers(ctx, pidx, SH_FBOND_KJERAG);
        for (int32_t i = 0; i < b->enemy_count; i++) {
            int32_t es = b->enemy_slots[i];
            if (!valid_slot(b, es) || !b->units[es].alive || b->units[es].hidden) continue;
            sh_csys_apply_status(b, ctx, -1, es, SH_STATUS_COLD, dur, 0.0);
        }
        pr->kjerag_gusts++;
        ctx->bonds_triggered++;
    }
}

/* ---- Lethania & Kjerag Giant Four-Way Ground Pursuit (bonds/lethania.js) ---- */

static void lethania_pursue_tick(ShBattle *b, ShCombatSystemsCtx *ctx, int32_t slot, double dt) {
    if (!valid_slot(b, slot)) return;
    ShUnit *u = &b->units[slot];
    if (!u->alive || !u->deployed) return;
    const ShUnitStats *s = sh_unit_stats_fast(b, u);
    if ((s->flags & (SH_FLAG_STUN | SH_FLAG_FREEZE | SH_FLAG_SLEEP | SH_FLAG_NO_MOVE)) ||
        u->blocking_count > 0 || s->move_speed <= 0.0) {
        u->moving = false;
        return;
    }

    int32_t best_e = -1;
    double best_d2 = INFINITY;
    for (int32_t i = 0; i < b->enemy_count; i++) {
        int32_t es = b->enemy_slots[i];
        if (!valid_slot(b, es) || !b->units[es].alive || b->units[es].hidden) continue;
        double dx = b->units[es].x - u->x, dy = b->units[es].y - u->y;
        double d2 = dx * dx + dy * dy;
        if (d2 < best_d2) { best_d2 = d2; best_e = es; }
    }
    if (best_e < 0) {
        if (!ctx->units[slot].lethania_has_idle) {
            ctx->units[slot].lethania_idle_r = u->tile_r;
            ctx->units[slot].lethania_idle_c = u->tile_c;
            ctx->units[slot].lethania_has_idle = true;
        }
        u->moving = false;
        return;
    }
    ctx->units[slot].lethania_has_idle = false;
    const ShUnitBase *ub = sh_unit_base_ro(b, u);
    double r = (ub && ub->range_radius > 0.0) ? ub->range_radius : 1.0;
    if (best_d2 <= (r + 0.1) * (r + 0.1) + SH_CSYS_EPS) {
        u->moving = false;
        return;
    }

    /* 4-way BFS step toward target tile on groundPassable grid */
    const ShGrid *g = sh_battle_grid_ro(b);
    int32_t sr = u->tile_r, sc = u->tile_c;
    int32_t er = b->units[best_e].tile_r, ec = b->units[best_e].tile_c;
    if (!sh_grid_ground_passable(g, sr, sc, false)) return;

    int16_t prev[SH_TILES];
    int16_t queue[SH_TILES];
    for (int32_t i = 0; i < SH_TILES; i++) prev[i] = -2;
    int32_t start_k = sr * SH_COLS + sc;
    int32_t goal_k = er * SH_COLS + ec;
    int32_t qh = 0, qt = 0;
    prev[start_k] = -1;
    queue[qt++] = (int16_t)start_k;
    int32_t found = -1;
    static const int32_t D4[4][2] = { {1,0}, {0,1}, {-1,0}, {0,-1} };
    while (qh < qt) {
        int32_t k = queue[qh++];
        if (k == goal_k) { found = k; break; }
        int32_t cr = k / SH_COLS, cc = k % SH_COLS;
        for (int32_t d = 0; d < 4; d++) {
            int32_t nr = cr + D4[d][0], nc = cc + D4[d][1];
            if (!sh_grid_in_rect(g, nr, nc)) continue;
            int32_t nk = nr * SH_COLS + nc;
            if (prev[nk] != -2 || !sh_grid_ground_passable(g, nr, nc, false)) continue;
            prev[nk] = (int16_t)k;
            queue[qt++] = (int16_t)nk;
        }
    }
    if (found < 0) return;
    int32_t next_k = found;
    while (prev[next_k] >= 0 && prev[next_k] != start_k) next_k = prev[next_k];
    double tx = (double)(next_k % SH_COLS);
    double ty = (double)(next_k / SH_COLS);
    double step = s->move_speed * SH_MOVE_SCALE * dt;
    double dx = tx - u->x, dy = ty - u->y;
    double dist = hypot(dx, dy);
    if (dist > SH_CSYS_EPS && step > 0.0) {
        double mv = fmin(step, dist);
        u->x += (dx / dist) * mv;
        u->y += (dy / dist) * mv;
        u->tile_r = (int16_t)llround(u->y);
        u->tile_c = (int16_t)llround(u->x);
        u->moving = true;
        sh_unit_refresh_range(b, u);
    }
}

static void spawn_lethania_summon(ShBattle *b, ShCombatSystemsCtx *ctx, int32_t pidx, int32_t anchor_slot) {
    if (!valid_player(b, pidx) || !valid_slot(b, anchor_slot)) return;
    bool power = bond_reached(ctx, pidx, SH_FBOND_LETHANIA, 6);
    int32_t cap = power ? 20 : 10;
    int32_t alive = 0;
    for (int32_t i = 0; i < b->ally_count; i++) {
        int32_t s = b->ally_slots[i];
        if (!valid_slot(b, s) || b->units[s].player_idx != pidx || !b->units[s].alive) continue;
        if (ctx->units[s].is_lethania_note || ctx->units[s].is_lethania_chorus) alive++;
    }
    if (alive >= cap) return;

    int32_t L = sh_csys_bond_layers(ctx, pidx, SH_FBOND_LETHANIA);
    bool is_chorus = false;
    if (power) {
        double big_p = fmin(1.0, 0.30 + 0.001 * (double)L);
        if (sh_rng_next(&b->rng) < big_p) is_chorus = true;
    }

    int32_t r = b->units[anchor_slot].tile_r;
    int32_t c = b->units[anchor_slot].tile_c;
    const ShGrid *g = sh_battle_grid_ro(b);
    if (!sh_grid_walkable(g, r, c, true)) {
        int32_t best_d = 999999;
        for (int32_t rr = g->rect.r0; rr <= g->rect.r1; rr++) {
            for (int32_t cc = g->rect.c0; cc <= g->rect.c1; cc++) {
                if (!sh_grid_walkable(g, rr, cc, true)) continue;
                int32_t d = abs(rr - r) + abs(cc - c);
                if (d < best_d) { best_d = d; r = rr; c = cc; }
            }
        }
    }

    ShUnitBase ub;
    memset(&ub, 0, sizeof(ub));
    ub.max_hp = is_chorus ? 4500.0 : 2000.0;
    ub.atk = is_chorus ? 650.0 : 350.0;
    ub.def = is_chorus ? 300.0 : 150.0;
    ub.res = 30.0;
    ub.aspd = 100.0;
    ub.bat = is_chorus ? 1.8 : 1.2;
    ub.block_cnt = is_chorus ? 0.0 : 1.0;
    ub.move_speed = is_chorus ? 0.8 : 1.0;
    ub.range_radius = is_chorus ? 2.2 : 0.8;

    ShAttackProfile prof;
    memset(&prof, 0, sizeof(prof));
    prof.dmg_type = SH_DMG_ARTS;
    prof.ranged = is_chorus;
    prof.can_hit_fly = is_chorus;
    prof.max_targets = 1;
    prof.multi_hit = 1;
    prof.dmg_mul = 1.0;

    int32_t range_rc[] = { 0, 0 };
    int32_t slot = sh_battle_add_ally(b, pidx, SH_KIND_TOKEN, r, c, SH_DIR_RIGHT,
                                      !is_chorus, &ub, &prof, NULL, range_rc, 1);
    if (slot < 0) return;
    csys_deploy_spawned_ally(b, slot, !is_chorus);
    ctx->units[slot].configured = true;
    ctx->units[slot].is_lethania_note = !is_chorus;
    ctx->units[slot].is_lethania_chorus = is_chorus;
    ctx->units[slot].is_enemy_record = true;
    ctx->units[slot].summon_bleed_ratio = 0.03;

    /* PRTS: both Lethania summons hold 禁疗 (noHeal + healFree) */
    ShBuff bfh;
    uint32_t kh = sh_key_hash("trait:abnormal");
    buff_init(&bfh, kh, INFINITY, SH_REFRESH_REPLACE, true);
    bfh.flags = SH_FLAG_NO_HEAL | SH_FLAG_HEAL_FREE;
    add_passive_buff(b, &b->units[slot], kh, &bfh);

    ctx->lethania_spawned++;
    apply_player_bond_passives(b, ctx, pidx);
}

static void spawn_kjerag_giant(ShBattle *b, ShCombatSystemsCtx *ctx, int32_t pidx) {
    int32_t anchor = -1;
    for (int32_t i = 0; i < b->ally_count; i++) {
        int32_t s = b->ally_slots[i];
        if (valid_slot(b, s) && b->units[s].player_idx == pidx && sh_csys_is_bond_member(ctx, s, SH_FBOND_KJERAG)) {
            anchor = s;
            break;
        }
    }
    if (anchor < 0) return;
    const ShGrid *g = sh_battle_grid_ro(b);
    int32_t ar = b->units[anchor].tile_r, ac = b->units[anchor].tile_c;
    int32_t tr = ar, tc = ac, best_d = 999999;
    for (int32_t r = g->rect.r0; r <= g->rect.r1; r++) {
        for (int32_t c = g->rect.c0; c <= g->rect.c1; c++) {
            if (abs(r - ar) > 5 || abs(c - ac) > 5) continue;
            if (!sh_grid_can_stand(g, r, c, false) || b->occ[r * SH_COLS + c] >= 0) continue;
            int32_t d = abs(r - ar) + abs(c - ac);
            if (d < best_d) { best_d = d; tr = r; tc = c; }
        }
    }

    int32_t L = sh_csys_bond_layers(ctx, pidx, SH_FBOND_KJERAG);
    int32_t steps = L / 5;
    ShUnitBase ub;
    memset(&ub, 0, sizeof(ub));
    ub.max_hp = 8000.0 * (1.0 + 0.05 * (double)steps);
    ub.atk = 900.0 * (1.0 + 0.05 * (double)steps);
    ub.def = 500.0;
    ub.res = 30.0;
    ub.aspd = 100.0;
    ub.bat = 2.0;
    ub.block_cnt = 3.0;
    ub.move_speed = 0.4;
    ub.range_radius = 2.4;

    ShAttackProfile prof;
    memset(&prof, 0, sizeof(prof));
    prof.dmg_type = SH_DMG_ARTS;
    prof.ranged = true;
    prof.can_hit_fly = true;
    prof.max_targets = 1;
    prof.multi_hit = 1;
    prof.dmg_mul = 1.0;
    prof.splash_radius = 1.5;
    prof.splash_mul = 1.0;

    int32_t range_rc[] = { 0, 0 };
    int32_t slot = sh_battle_add_ally(b, pidx, SH_KIND_TOKEN, tr, tc, SH_DIR_RIGHT,
                                      true, &ub, &prof, NULL, range_rc, 1);
    if (slot < 0) return;
    csys_deploy_spawned_ally(b, slot, true);
    ctx->units[slot].configured = true;
    ctx->units[slot].is_kjerag_giant = true;
    ctx->units[slot].giant_sitting = true;
    ctx->units[slot].giant_quiet = 0.0;
    ShBuff bf;
    uint32_t ks = sh_key_hash("kjerag:giant:sit");
    buff_init(&bf, ks, INFINITY, SH_REFRESH_REPLACE, true);
    bf.flags = SH_FLAG_NO_MOVE;
    add_passive_buff(b, &b->units[slot], ks, &bf);
    ctx->giant_spawned++;
}

static bool csys_on_own_board(const ShBattle *b, int32_t pidx, int32_t r, int32_t c) {
    if (!b || pidx < 0 || pidx >= b->player_count) return false;
    const ShPlayerState *ps = &b->players[pidx];
    bool boss_like = (b->cfg.kind == SH_BATTLE_BOSS || b->cfg.kind == SH_BATTLE_HIDDEN);
    int32_t r0 = boss_like ? (9 + SH_BOSS_ROW_OFFSET) : 9;
    int32_t r1 = boss_like ? (12 + SH_BOSS_ROW_OFFSET) : 12;
    if (r < r0 || r > r1) return false;
    int32_t c0, c1;
    if (ps->mirror) {
        c0 = (SH_COLS - 1) - 10;
        c1 = (SH_COLS - 1) - 2;
    } else {
        c0 = 2 + ps->col_offset;
        c1 = 10 + ps->col_offset;
    }
    return c >= c0 && c <= c1;
}

static bool csys_raid_board_ok(const ShBattle *b, int32_t r, int32_t c) {
    if (!b) return false;
    for (int32_t p = 0; p < b->player_count; p++) {
        if (csys_on_own_board(b, p, r, c)) return true;
    }
    return false;
}

static bool csys_is_reserved_tile(const ShBattle *b, const ShGrid *g, int32_t r, int32_t c) {
    if (!b || !g || !sh_grid_in_bounds(r, c)) return true;
    if (g->obstacle[r * SH_COLS + c] != 0u) return true;
    if (b->occ[r * SH_COLS + c] >= 0) return true;
    for (int32_t i = 0; i < b->ally_count; i++) {
        const ShUnit *a = &b->units[b->ally_slots[i]];
        if (a->removed) continue;
        if (!a->alive && a->kind == SH_KIND_OP && a->has_body &&
            a->body_r == r && a->body_c == c) {
            return true;
        }
    }
    return false;
}

static void csys_release_blocked(ShBattle *b, ShUnit *u) {
    if (!b || !u) return;
    if (u->blocking_count > 0 || u->block_used > 0) {
        b->block_zone_dirty = true;
        b->block_gen++;
    }
    if (u->ally_idx >= 0 && b->ally_ranges) {
        int16_t *blk = b->ally_ranges[u->ally_idx].blocking;
        while (u->blocking_count > 0) {
            int32_t es = blk[--u->blocking_count];
            if (valid_slot(b, es) && b->units[es].blocked_by == u->slot) {
                b->units[es].blocked_by = -1;
            }
        }
    } else {
        u->blocking_count = 0;
    }
    u->block_used = 0;
}

/* ---- Raid (突袭) 0.25s Relocation Poll ---- */

static void raid_poll_player(ShBattle *b, ShCombatSystemsCtx *ctx, int32_t pidx) {
    ShPlayerCombatRuntime *pr = &ctx->players[pidx];
    if (!pr->bonds[SH_FBOND_RAID].active) return;
    const ShGrid *g = sh_battle_grid_ro(b);
    int32_t L = sh_csys_bond_layers(ctx, pidx, SH_FBOND_RAID);
    double bonus = 0.25 + 0.01 * (double)L;

    for (int32_t i = 0; i < b->ally_count; i++) {
        int32_t s = b->ally_slots[i];
        if (!valid_slot(b, s) || b->units[s].player_idx != pidx) continue;
        if (!sh_csys_is_bond_member(ctx, s, SH_FBOND_RAID)) continue;
        ShUnit *u = &b->units[s];
        if (!unit_on_field(u)) continue;
        const ShUnitStats *st = sh_unit_stats_fast(b, u);
        if (st->flags & (SH_FLAG_STUN | SH_FLAG_FREEZE | SH_FLAG_SLEEP)) continue;

        bool revived = (ctx->units[s].raid_revive_seq == u->deploy_seq && u->deploy_seq > 0);
        if (revived) ctx->units[s].raid_revive_seq = 0;
        if (revived && u->blocking_count > 0) continue;

        double since = fmax(fmax(u->last_attack_at, u->deployed_at), ctx->units[s].raid_last_jump_at);
        bool idle_ok = (b->time - since) >= 10.0 - SH_CSYS_EPS;
        bool sk_ready = false;
        if (ctx->units[s].skill_rt) {
            ShSkillRuntime *rt = ctx->units[s].skill_rt;
            bool deploy_on = rt->active && (rt->kind == SH_SK_PASSIVE || rt->sp_type == SH_SP_NONE);
            bool normal_ready = (rt->sp_type != SH_SP_NONE && rt->kind != SH_SK_PASSIVE &&
                                 rt->charges >= 1 && !rt->active);
            sk_ready = deploy_on || normal_ready;
        } else if (u->has_skill && u->ally_idx >= 0 && b->ally_ranges) {
            const ShSkill *sk = &b->ally_ranges[u->ally_idx].skill;
            sk_ready = sk->enabled && sk->sp_cost > 0.0 && !sk->active && sk->sp >= sk->sp_cost - SH_CSYS_EPS;
        }
        if (!(revived || sk_ready || idle_ok)) continue;

        /* Check if any enemy is already in range */
        if (!revived) {
            bool any_in_range = false;
            for (int32_t ei = 0; ei < b->enemy_count; ei++) {
                int32_t es = b->enemy_slots[ei];
                if (!valid_slot(b, es) || !b->units[es].alive || b->units[es].hidden) continue;
                if (unit_in_attack_range(b, u, &b->units[es])) { any_in_range = true; break; }
            }
            if (any_in_range) continue;
        }

        /* Collect & sort ground enemy candidates (own field first, else other; distance or taunt+distance) */
        int32_t own_cands[SH_MAX_ENEMIES], other_cands[SH_MAX_ENEMIES];
        int32_t own_n = 0, other_n = 0;
        for (int32_t ei = 0; ei < b->enemy_count; ei++) {
            int32_t es = b->enemy_slots[ei];
            if (!valid_slot(b, es)) continue;
            ShUnit *e = &b->units[es];
            if (!e->alive || e->hidden || !e->deployed || sh_unit_is_flying_fast(b, e)) continue;
            const ShUnitStats *est = sh_unit_stats_fast(b, e);
            if (est->flags & (SH_FLAG_UNTARGETABLE | SH_FLAG_SLEEP)) continue;
            if (e->player_idx == pidx) own_cands[own_n++] = es;
            else other_cands[other_n++] = es;
        }
        int32_t *cands = own_n > 0 ? own_cands : other_cands;
        int32_t cand_n = own_n > 0 ? own_n : other_n;
        if (cand_n <= 0) continue;

        for (int32_t ci = 1; ci < cand_n; ci++) {
            int32_t key = cands[ci];
            ShUnit *ek = &b->units[key];
            double dk = ek->rem_dist_valid ? ek->cached_rem_dist : 0.0;
            double tk = revived ? sh_unit_stats_fast(b, ek)->taunt : 0.0;
            int32_t cj = ci - 1;
            while (cj >= 0) {
                ShUnit *ej = &b->units[cands[cj]];
                double dj = ej->rem_dist_valid ? ej->cached_rem_dist : 0.0;
                double tj = revived ? sh_unit_stats_fast(b, ej)->taunt : 0.0;
                bool before = false;
                if (revived && fabs(tk - tj) > SH_CSYS_EPS) before = (tk > tj);
                else if (fabs(dk - dj) > SH_CSYS_EPS) before = (dk < dj);
                else before = (ek->id < ej->id);
                if (!before) break;
                cands[cj + 1] = cands[cj];
                cj--;
            }
            cands[cj + 1] = key;
        }

        /* Precompute unit's relative range offsets for landing reach check */
        int32_t rel_tmp[SH_MAX_RANGE_CELLS * 2];
        int32_t rel_cnt = 0;
        if (u->ally_idx >= 0 && b->ally_ranges) {
            const ShAllyRange *ar = &b->ally_ranges[u->ally_idx];
            rel_cnt = ar->rel_range_count < SH_MAX_RANGE_CELLS ? ar->rel_range_count : SH_MAX_RANGE_CELLS;
            for (int32_t ri = 0; ri < rel_cnt * 2; ri++) rel_tmp[ri] = (int32_t)ar->rel_range_rc[ri];
        }
        if (rel_cnt <= 0) { rel_tmp[0] = 0; rel_tmp[1] = 0; rel_cnt = 1; }
        int32_t ext = st->base_range_extend;

        bool ranged = unit_is_ranged_op(ctx, b, s);
        int32_t land_r = -1, land_c = -1;
        int32_t try_n = cand_n < 8 ? cand_n : 8;
        for (int32_t ci = 0; ci < try_n && land_r < 0; ci++) {
            const ShUnit *e = &b->units[cands[ci]];
            int32_t er = sh_js_round_i32(e->y), ec = sh_js_round_i32(e->x);
            int32_t e_keys[32];
            int32_t e_kn = 0;
            if (e->hit_area.active) {
                e_kn = sh_body_keys(e, e_keys, 32);
            } else if (sh_grid_in_bounds(er, ec)) {
                e_keys[0] = er * SH_COLS + ec;
                e_kn = 1;
            }
            if (e_kn <= 0) continue;

            int32_t br0 = SH_ROWS, br1 = -1, bc0 = SH_COLS, bc1 = -1;
            for (int32_t ek_i = 0; ek_i < e_kn; ek_i++) {
                int32_t br = e_keys[ek_i] / SH_COLS;
                int32_t bc = e_keys[ek_i] - br * SH_COLS;
                if (br < br0) br0 = br;
                if (br > br1) br1 = br;
                if (bc < bc0) bc0 = bc;
                if (bc > bc1) bc1 = bc;
            }

            int32_t best_p = 2;
            double best_d = INFINITY;
            bool has_best_o = false;
            int32_t best_ol = 0, best_of = 0;
            for (int32_t r = br0 - 2; r <= br1 + 2; r++) {
                for (int32_t c = bc0 - 2; c <= bc1 + 2; c++) {
                    if (!sh_grid_in_rect(g, r, c)) continue;
                    if (!csys_raid_board_ok(b, r, c)) continue;
                    if (!sh_grid_can_stand(g, r, c, ranged)) continue;
                    if (csys_is_reserved_tile(b, g, r, c)) continue;
                    /* Verify target enemy will be inside unit's attack range from (r, c) */
                    int32_t lkeys[SH_MAX_RANGE_CELLS];
                    int32_t lkn = sh_absolute_range_keys(rel_tmp, rel_cnt, r, c, (ShDir)u->dir, ext, lkeys, SH_MAX_RANGE_CELLS);
                    bool reaches = false;
                    for (int32_t li = 0; li < lkn && !reaches; li++) {
                        for (int32_t ek_i = 0; ek_i < e_kn; ek_i++) {
                            if (lkeys[li] == e_keys[ek_i]) { reaches = true; break; }
                        }
                    }
                    if (!reaches) continue;
                    int32_t p = (!ranged && st->block_cnt > 0 && sh_grid_walkable(g, r, c, false)) ? 0 : 1;
                    int32_t dr = r - er, dc = c - ec;
                    double d = fmax((double)abs(dr), (double)abs(dc)) +
                               0.01 * (double)(abs(dr) + abs(dc));
                    int32_t ol = 0, of = 0;
                    sh_to_local(dr, dc, (ShDir)u->dir, &ol, &of);
                    bool better = (p < best_p);
                    if (!better && p == best_p) {
                        if (d < best_d - SH_CSYS_EPS) better = true;
                        else if (fabs(d - best_d) <= SH_CSYS_EPS) {
                            better = !has_best_o || ol < best_ol || (ol == best_ol && of < best_of);
                        }
                    }
                    if (better) {
                        best_p = p; best_d = d; land_r = r; land_c = c;
                        has_best_o = true; best_ol = ol; best_of = of;
                    }
                }
            }
        }
        if (land_r < 0) continue;

        /* Retreat & free redeploy keeping SP */
        csys_release_blocked(b, u);
        if (sh_grid_in_bounds(u->tile_r, u->tile_c) && b->occ[u->tile_r * SH_COLS + u->tile_c] == s) {
            b->occ[u->tile_r * SH_COLS + u->tile_c] = -1;
        }
        u->alive = false;
        u->deployed = false;
        if (csys_redeploy_unit(b, ctx, s, true, land_r, land_c, true)) {
            ctx->units[s].raid_last_jump_at = b->time;
            uint32_t kr = sh_key_hash("bond:raidShip");
            ShBuff bf;
            buff_init(&bf, kr, INFINITY, SH_REFRESH_REPLACE, false);
            buff_set_add(&bf, SH_ADD_ATK_PCT, bonus);
            buff_set_add(&bf, SH_ADD_HP_PCT, bonus);
            sh_unit_add_buff(b, u, &bf);
            ctx->raid_relocations++;
            ctx->bonds_triggered++;
        }
    }
}

/* ---- Bond Timers HUD View (bonds/timers.js & shared/bondTimers.js) ---- */

int32_t sh_bonds_full_timer_view(
    const ShBattle *b, const ShCombatSystemsCtx *ctx, int32_t unit_slot,
    ShBondTimerRow *out_rows, int32_t max_rows) {
    if (!b || !ctx || !out_rows || max_rows <= 0 || !valid_slot(b, unit_slot)) return 0;
    const ShUnit *u = &b->units[unit_slot];
    if (!u->alive || !u->deployed || u->hidden || u->side != SH_SIDE_ALLY) return 0;

    static const struct { const char *id; const char *key; } k_buff_timers[3] = {
        { "sargon",          "bond:sargon" },
        { "siracusaAspd",    "bond:siracusa" },
        { "siracusaStealth", "bond:siracusa:stealth" },
    };

    int32_t out_n = 0;
    for (int32_t ti = 0; ti < 3 && out_n < max_rows; ti++) {
        uint32_t kh = sh_key_hash(k_buff_timers[ti].key);
        int32_t count = 0;
        double rem = INFINITY;
        for (int32_t bi = 0; bi < u->buff_count; bi++) {
            const ShBuff *bf = &b->buff_pool[u->buff_ids[bi]];
            if (bf->key_hash != kh || !isfinite(bf->time_left) || bf->time_left <= SH_CSYS_EPS) continue;
            count++;
            if (bf->time_left < rem) rem = bf->time_left;
        }
        if (count > 0 && isfinite(rem)) {
            copy_cstr(out_rows[out_n].id, sizeof(out_rows[out_n].id), k_buff_timers[ti].id);
            out_rows[out_n].count = count;
            out_rows[out_n].remaining = ceil((rem - SH_CSYS_EPS) * 10.0) / 10.0;
            out_n++;
        }
    }

    if (out_n < max_rows) {
        double start = ctx->units[unit_slot].sira_stealth_end;
        if (isfinite(start)) {
            double rem = start + 10.0 - b->time; /* end_duration = 10s */
            if (rem > SH_CSYS_EPS) {
                copy_cstr(out_rows[out_n].id, sizeof(out_rows[out_n].id), "siracusaAfter");
                out_rows[out_n].count = 1;
                out_rows[out_n].remaining = ceil((rem - SH_CSYS_EPS) * 10.0) / 10.0;
                out_n++;
            }
        }
    }
    return out_n;
}

/* ---- Bond Hooks ---- */

static void bond_coalesced_refresh_cb(ShBattle *b, uint32_t sched_id, int32_t fire_count, void *user_ctx) {
    (void)sched_id; (void)fire_count;
    ShCombatSystemsCtx *ctx = (ShCombatSystemsCtx *)user_ctx;
    if (!b || !ctx) return;
    for (int32_t p = 0; p < b->player_count && p < SH_MAX_PLAYERS; p++) {
        if (ctx->players[p].layer_refresh_pending != 0u) {
            ctx->players[p].layer_refresh_pending = 0u;
            apply_player_bond_passives(b, ctx, p);
            update_skillful_aura(b, ctx, p);
        }
    }
}

static void on_bonds_layers_changed(ShBattle *b, ShHookCtx *hctx, void *user_ctx) {
    ShCombatSystemsCtx *ctx = (ShCombatSystemsCtx *)user_ctx;
    int32_t pidx = hctx->source_slot;
    int32_t bond_id = hctx->target_slot;
    if (!valid_player(b, pidx) || bond_id < 0 || bond_id >= (int32_t)SH_FBOND_COUNT) return;
    if (ctx->players[pidx].layer_refresh_pending == 0u) {
        sh_sched_after(ctx->bus, b->time, 0.0, bond_coalesced_refresh_cb, ctx, -1, false);
    }
    ctx->players[pidx].layer_refresh_pending |= SH_FBOND_BIT(bond_id);
}

static void on_bonds_battle_start(ShBattle *b, ShHookCtx *hctx, void *user_ctx) {
    (void)hctx;
    ShCombatSystemsCtx *ctx = (ShCombatSystemsCtx *)user_ctx;
    if (!b || !ctx) return;

    /* Count Egir devour passes first */
    ctx->egir_devour_passes = 0;
    for (int32_t p = 0; p < b->player_count && p < SH_MAX_PLAYERS; p++) {
        if (ctx->players[p].bonds[SH_FBOND_EGIR].active) ctx->egir_devour_passes++;
    }

    for (int32_t p = 0; p < b->player_count && p < SH_MAX_PLAYERS; p++) {
        ShPlayerCombatRuntime *pr = &ctx->players[p];
        apply_player_bond_passives(b, ctx, p);
        update_skillful_aura(b, ctx, p);

        /* Yan 6/9 Yanyou summon (default variant) */
        if (pr->bonds[SH_FBOND_YAN].active && pr->bonds[SH_FBOND_YAN].variant == SH_BOND_VAR_DEFAULT) {
            spawn_yan_yanyou(b, ctx, p);
        }

        /* Kjerag 2 giant summon (regulation variant) */
        if (pr->bonds[SH_FBOND_KJERAG].active && pr->bonds[SH_FBOND_KJERAG].variant == SH_BOND_VAR_REGULATION &&
            bond_reached(ctx, p, SH_FBOND_KJERAG, 6)) {
            spawn_kjerag_giant(b, ctx, p);
        }

        /* Kazimierz 2 initial window for on-field members */
        if (pr->bonds[SH_FBOND_KAZIMIERZ].active && pr->bonds[SH_FBOND_KAZIMIERZ].variant == SH_BOND_VAR_REGULATION &&
            bond_reached(ctx, p, SH_FBOND_KAZIMIERZ, 6)) {
            for (int32_t i = 0; i < b->ally_count; i++) {
                int32_t s = b->ally_slots[i];
                if (valid_slot(b, s) && b->units[s].player_idx == p && unit_on_field(&b->units[s]) &&
                    sh_csys_is_bond_member(ctx, s, SH_FBOND_KAZIMIERZ)) {
                    ctx->units[s].reg_kaz_window_until = b->time + 30.0;
                }
            }
        }

        /* Egir battle-start devour */
        if (pr->bonds[SH_FBOND_EGIR].active) {
            ctx->egir_devour_depth++;
            run_egir_devour(b, ctx, p);
            ctx->egir_devour_depth--;
            if (--ctx->egir_devour_passes <= 0) {
                for (int32_t q = 0; q < b->player_count && q < SH_MAX_PLAYERS; q++) {
                    flush_egir_devour_revives(b, ctx, q);
                }
            }
        }
    }
}

static void on_bonds_deploy(ShBattle *b, ShHookCtx *hctx, void *user_ctx) {
    ShCombatSystemsCtx *ctx = (ShCombatSystemsCtx *)user_ctx;
    int32_t slot = hctx->unit_slot >= 0 ? hctx->unit_slot : hctx->target_slot;
    if (!valid_slot(b, slot)) return;
    ShUnit *u = &b->units[slot];
    int32_t pidx = u->player_idx;
    if (!valid_player(b, pidx)) return;
    ShPlayerCombatRuntime *pr = &ctx->players[pidx];
    const ShCsysHookMeta *meta = hook_meta_ro(hctx);
    bool is_move = meta ? meta->is_move : false;

    /* Clear Indomitable banked free deploy on any deploy */
    if (ctx->units[slot].indom_free_deploy) ctx->units[slot].indom_free_deploy = false;

    /* Kazimierz: every op deployment increments deploys */
    if (unit_is_op(u) && pr->bonds[SH_FBOND_KAZIMIERZ].active) {
        pr->kaz_deploys++;
        apply_player_bond_passives(b, ctx, pidx);
        if (pr->bonds[SH_FBOND_KAZIMIERZ].variant == SH_BOND_VAR_REGULATION &&
            !is_move && bond_reached(ctx, pidx, SH_FBOND_KAZIMIERZ, 6) &&
            sh_csys_is_bond_member(ctx, slot, SH_FBOND_KAZIMIERZ)) {
            ctx->units[slot].reg_kaz_window_until = b->time + 30.0;
        }
        ctx->bonds_triggered++;
    }

    /* Siracusa: deploy ASPD (+ stealth in Tier 6 default) */
    if (pr->bonds[SH_FBOND_SIRACUSA].active && sh_csys_is_bond_member(ctx, slot, SH_FBOND_SIRACUSA)) {
        int32_t L = sh_csys_bond_layers(ctx, pidx, SH_FBOND_SIRACUSA);
        double dur = 32.0 + 0.4 * (double)L;
        if (dur > 0.0) {
            ShBuff bf;
            buff_init(&bf, sh_key_hash("bond:siracusa"), dur, SH_REFRESH_REPLACE, false);
            buff_set_add(&bf, SH_ADD_ASPD, 25.0 + 0.8 * (double)L);
            sh_unit_add_buff(b, u, &bf);
            if (pr->bonds[SH_FBOND_SIRACUSA].variant == SH_BOND_VAR_DEFAULT &&
                bond_reached(ctx, pidx, SH_FBOND_SIRACUSA, 6)) {
                ctx->units[slot].sira_stealth_end = INFINITY;
                ctx->units[slot].sira_stealth_was_on = true;
                ShBuff bfs;
                buff_init(&bfs, sh_key_hash("bond:siracusa:stealth"), dur, SH_REFRESH_REPLACE, false);
                bfs.flags = SH_FLAG_STEALTH;
                bfs.status = (uint8_t)SH_STATUS_STEALTH;
                sh_unit_add_buff(b, u, &bfs);
            }
            ctx->bonds_triggered++;
        }
    }

    /* Solo: +15 SP on every deploy */
    if (unit_is_op(u) && pr->bonds[SH_FBOND_SOLO].active && sh_csys_is_bond_member(ctx, slot, SH_FBOND_SOLO)) {
        unit_gain_sp_ex(b, ctx, slot, 15.0, false);
        ctx->bonds_triggered++;
    }

    /* Sunt Tier 2: tokens of elite ops also get 0.7x SP cost */
    if (u->kind == SH_KIND_TOKEN && pr->bonds[SH_FBOND_SUNT].active &&
        bond_tier_of(ctx, pidx, SH_FBOND_SUNT) >= 2 &&
        valid_slot(b, u->owner_slot) && unit_is_elite(ctx, u->owner_slot) &&
        !ctx->units[slot].sunt_sp_applied) {
        ctx->units[slot].sunt_sp_applied = true;
        if (ctx->units[slot].skill_rt) {
            sh_skill_rt_set_cost_mul(ctx->units[slot].skill_rt, b, u,
                                     ctx->units[slot].skill_rt->sp_cost_mul * 0.70);
        } else if (u->has_skill && u->ally_idx >= 0 && b->ally_ranges) {
            b->ally_ranges[u->ally_idx].skill.sp_cost *= 0.70;
        }
    }

    /* Skillful aura refresh */
    if (unit_is_op(u) && pr->bonds[SH_FBOND_SKILLFUL].active) {
        update_skillful_aura(b, ctx, pidx);
    }

    /* Raid post-revive reselect arm */
    if (unit_is_op(u) && !hctx->initial && !is_move &&
        pr->bonds[SH_FBOND_RAID].active && sh_csys_is_bond_member(ctx, slot, SH_FBOND_RAID)) {
        if (isfinite(u->respawn_at) && u->respawn_at > b->time + SH_CSYS_EPS) {
            ctx->units[slot].raid_revive_seq = u->deploy_seq;
        }
    }
}

static void on_bonds_skill_start_laterano(ShBattle *b, ShHookCtx *hctx, void *user_ctx) {
    ShCombatSystemsCtx *ctx = (ShCombatSystemsCtx *)user_ctx;
    int32_t slot = hctx->unit_slot >= 0 ? hctx->unit_slot : hctx->source_slot;
    if (!valid_slot(b, slot)) return;
    int32_t pidx = b->units[slot].player_idx;
    if (!valid_player(b, pidx) || !ctx->players[pidx].bonds[SH_FBOND_LATERANO].active) return;
    if (!sh_csys_is_bond_member(ctx, slot, SH_FBOND_LATERANO)) return;

    int32_t L = sh_csys_bond_layers(ctx, pidx, SH_FBOND_LATERANO);
    double mul = 1.0 + 0.05 + 0.015 * (double)L;
    ShCsysHookMeta *meta = hook_meta_mut(hctx);
    ShSkillRuntime *rt = (meta && meta->skill_rt) ? meta->skill_rt : ctx->units[slot].skill_rt;
    if (rt && rt->kind == SH_SK_AMMO && rt->ammo_left > 0) {
        int32_t n = (int32_t)floor((double)rt->ammo_left * mul + SH_CSYS_EPS);
        if (n > rt->ammo_left) { rt->ammo_left = n; ctx->bonds_triggered++; }
    } else if (hctx->n > 0.0) {
        double n = floor(hctx->n * mul + SH_CSYS_EPS);
        if (n > hctx->n) { hctx->n = n; ctx->bonds_triggered++; }
    }
}

static void on_bonds_skill_start(ShBattle *b, ShHookCtx *hctx, void *user_ctx) {
    ShCombatSystemsCtx *ctx = (ShCombatSystemsCtx *)user_ctx;
    int32_t slot = hctx->unit_slot >= 0 ? hctx->unit_slot : hctx->source_slot;
    if (!valid_slot(b, slot)) return;
    int32_t pidx = b->units[slot].player_idx;
    if (!valid_player(b, pidx)) return;
    ShPlayerCombatRuntime *pr = &ctx->players[pidx];

    /* Sargon (萨尔贡) */
    if (pr->bonds[SH_FBOND_SARGON].active && sh_csys_is_bond_member(ctx, slot, SH_FBOND_SARGON)) {
        int32_t L = sh_csys_bond_layers(ctx, pidx, SH_FBOND_SARGON);
        double dur = 5.0 + 0.22 * (double)L;
        bool reg = (pr->bonds[SH_FBOND_SARGON].variant == SH_BOND_VAR_REGULATION);
        bool narant = !reg && csys_unit_is_sargon_narant(ctx, pidx);
        bool six = bond_reached(ctx, pidx, SH_FBOND_SARGON, 6);
        uint32_t ks = sh_key_hash("bond:sargon");
        if (dur > 0.0) {
            for (int32_t i = 0; i < b->ally_count; i++) {
                int32_t ms = b->ally_slots[i];
                if (!valid_slot(b, ms) || b->units[ms].player_idx != pidx) continue;
                if (!unit_on_field(&b->units[ms]) || !sh_csys_is_bond_member(ctx, ms, SH_FBOND_SARGON)) continue;
                ShBuff bf;
                buff_init(&bf, ks, dur, SH_REFRESH_INDEPENDENT, false);
                bf.max_stacks = 25;
                buff_set_add(&bf, SH_ADD_ASPD, 12.0);
                sh_unit_add_buff(b, &b->units[ms], &bf);
                if (six && !narant && !reg) sync_sargon_atk(b, &b->units[ms]);
            }
            ctx->bonds_triggered++;
        }
        /* Sargon 6 + band_narant: lend items (tier <= 5, 60s) to N8 */
        if (narant && six) {
            static const int32_t N8[8][2] = { {1,0},{-1,0},{0,1},{0,-1},{1,1},{1,-1},{-1,1},{-1,-1} };
            const ShUnit *u = &b->units[slot];
            for (int32_t d = 0; d < 8; d++) {
                int32_t ts = ally_op_at_tile(b, u->tile_r + N8[d][0], u->tile_c + N8[d][1]);
                if (ts >= 0 && b->units[ts].player_idx == pidx) {
                    sh_items_full_lend_effects(b, ctx, slot, ts, 5, 60.0);
                }
            }
        }
        /* Regulation Sargon 2: lay nearest persistent sand tile in range */
        if (reg && six && pr->sand_tile_count < SH_CSYS_MAX_SAND_TILES && unit_on_field(&b->units[slot])) {
            ShUnit *u = &b->units[slot];
            sh_unit_refresh_range(b, u);
            const ShGrid *g = sh_battle_grid_ro(b);
            if (u->ally_idx >= 0 && b->ally_ranges) {
                const ShAllyRange *ar = &b->ally_ranges[u->ally_idx];
                int32_t best_k = -1, best_d2 = 999999;
                for (int32_t ki = 0; ki < ar->range_key_count; ki++) {
                    int32_t k = ar->range_keys[ki];
                    int32_t r = k / SH_COLS, c = k % SH_COLS;
                    if (!sh_grid_walkable(g, r, c, false)) continue;
                    bool already = false;
                    for (int32_t si = 0; si < pr->sand_tile_count; si++) {
                        if (pr->sand_tiles[si] == k) { already = true; break; }
                    }
                    if (already) continue;
                    int32_t dr = r - u->tile_r, dc = c - u->tile_c;
                    int32_t d2 = dr * dr + dc * dc;
                    if (d2 < best_d2 || (d2 == best_d2 && k < best_k)) { best_d2 = d2; best_k = k; }
                }
                if (best_k >= 0) pr->sand_tiles[pr->sand_tile_count++] = (int16_t)best_k;
            }
        }
    }

    /* Regulation Victoria 2: Tier 6 skillStart lends items to N8 */
    if (pr->bonds[SH_FBOND_VICTORIA].active && pr->bonds[SH_FBOND_VICTORIA].variant == SH_BOND_VAR_REGULATION &&
        bond_reached(ctx, pidx, SH_FBOND_VICTORIA, 6) && sh_csys_is_bond_member(ctx, slot, SH_FBOND_VICTORIA)) {
        static const int32_t N8[8][2] = { {1,0},{-1,0},{0,1},{0,-1},{1,1},{1,-1},{-1,1},{-1,-1} };
        const ShUnit *u = &b->units[slot];
        int32_t L = sh_csys_bond_layers(ctx, pidx, SH_FBOND_VICTORIA);
        double dur = fmin(60.0, 20.0 + 0.5 * (double)L);
        for (int32_t d = 0; d < 8; d++) {
            int32_t ts = ally_op_at_tile(b, u->tile_r + N8[d][0], u->tile_c + N8[d][1]);
            if (ts >= 0 && b->units[ts].player_idx == pidx) {
                sh_items_full_lend_effects(b, ctx, slot, ts, 6, dur);
            }
        }
    }

    /* Regulation Kazimierz 2: refresh 30s true-addition window on skillStart */
    if (pr->bonds[SH_FBOND_KAZIMIERZ].active && pr->bonds[SH_FBOND_KAZIMIERZ].variant == SH_BOND_VAR_REGULATION &&
        bond_reached(ctx, pidx, SH_FBOND_KAZIMIERZ, 6) && sh_csys_is_bond_member(ctx, slot, SH_FBOND_KAZIMIERZ)) {
        ctx->units[slot].reg_kaz_window_until = b->time + 30.0;
    }
}

static void on_bonds_ammo_used(ShBattle *b, ShHookCtx *hctx, void *user_ctx) {
    ShCombatSystemsCtx *ctx = (ShCombatSystemsCtx *)user_ctx;
    int32_t slot = hctx->unit_slot >= 0 ? hctx->unit_slot : hctx->source_slot;
    if (!valid_slot(b, slot)) return;
    int32_t pidx = b->units[slot].player_idx;
    if (!valid_player(b, pidx)) return;
    ShPlayerCombatRuntime *pr = &ctx->players[pidx];
    if (!pr->bonds[SH_FBOND_LATERANO].active || !bond_reached(ctx, pidx, SH_FBOND_LATERANO, 6)) return;
    if (!sh_csys_is_bond_member(ctx, slot, SH_FBOND_LATERANO)) return;
    if (pr->laterano_atk_bonus >= 2.0) return;

    pr->laterano_ammo_used++;
    pr->laterano_atk_bonus = fmin(2.0, (double)pr->laterano_ammo_used * 0.04);
    uint32_t k = sh_key_hash("bond:laterano:ammo");
    ShBuff bf;
    buff_init(&bf, k, INFINITY, SH_REFRESH_REPLACE, true);
    buff_set_add(&bf, SH_ADD_ATK_PCT, pr->laterano_atk_bonus);
    for (int32_t i = 0; i < b->ally_count; i++) {
        int32_t ms = b->ally_slots[i];
        if (!valid_slot(b, ms) || b->units[ms].player_idx != pidx) continue;
        if (sh_csys_is_bond_member(ctx, ms, SH_FBOND_LATERANO)) {
            add_passive_buff(b, &b->units[ms], k, &bf);
        }
    }
    ctx->bonds_triggered++;
}

static void on_bonds_skill_end(ShBattle *b, ShHookCtx *hctx, void *user_ctx) {
    ShCombatSystemsCtx *ctx = (ShCombatSystemsCtx *)user_ctx;
    int32_t slot = hctx->unit_slot >= 0 ? hctx->unit_slot : hctx->source_slot;
    if (!valid_slot(b, slot)) return;
    ShUnit *u = &b->units[slot];
    if (!unit_is_op(u) || !u->alive) return;
    int32_t pidx = u->player_idx;
    if (!valid_player(b, pidx) || !ctx->players[pidx].bonds[SH_FBOND_SWIFT].active) return;

    int32_t L = sh_csys_bond_layers(ctx, pidx, SH_FBOND_SWIFT);
    double p = clamp01(0.20 + 0.0035 * (double)L);
    double gained = 0.0;
    if (sh_csys_is_bond_member(ctx, slot, SH_FBOND_SWIFT) && sh_rng_next(&b->rng) < p) {
        gained += unit_gain_sp_ex(b, ctx, slot, 12.0, false);
    }
    if (L >= 40 && sh_rng_next(&b->rng) < p) {
        gained += unit_gain_sp_ex(b, ctx, slot, 15.0, false);
    }
    if (gained > 0.0) ctx->bonds_triggered++;
}

static void on_bonds_hit(ShBattle *b, ShHookCtx *hctx, void *user_ctx) {
    ShCombatSystemsCtx *ctx = (ShCombatSystemsCtx *)user_ctx;
    int32_t ss = hctx->source_slot, ts = hctx->target_slot;
    uint32_t flags = current_dmg_flags(ctx, hctx);

    /* Kjerag vs cold/frozen target multiplier */
    if (valid_slot(b, ss) && valid_slot(b, ts) && b->units[ts].side == SH_SIDE_ENEMY && b->units[ts].alive) {
        int32_t pidx = b->units[ss].player_idx;
        if (valid_player(b, pidx) && ctx->players[pidx].bonds[SH_FBOND_KJERAG].active &&
            sh_csys_is_bond_member(ctx, ss, SH_FBOND_KJERAG)) {
            const ShUnitStats *tst = sh_unit_stats_fast(b, &b->units[ts]);
            if (tst->flags & (SH_FLAG_COLD | SH_FLAG_FREEZE)) {
                double target_mul = 1.35 + 0.01 * (double)sh_csys_bond_layers(ctx, pidx, SH_FBOND_KJERAG);
                hctx->mul *= target_mul / 1.25;
                ctx->bonds_triggered++;
            }
        }
        /* Regulation Kjerag Giant FrozenBreak: 3.5x vs frozen while sitting + remove freeze */
        if (ctx->units[ss].is_kjerag_giant && ctx->units[ss].giant_sitting &&
            unit_has_status_buff(b, &b->units[ts], SH_STATUS_FREEZE)) {
            hctx->mul *= 3.5;
            remove_buff_by_key(b, &b->units[ts], sh_key_hash("freeze"));
            ctx->bonds_triggered++;
        }
    }

    /* Regulation Ursus incoming non-true hit damage cut + 10s bleed */
    if (valid_slot(b, ts) && b->units[ts].side == SH_SIDE_ALLY && hctx->dmg_type != SH_DMG_TRUE &&
        (flags & SH_CDMG_BOND_URSUS) == 0u) {
        int32_t pidx = b->units[ts].player_idx;
        if (valid_player(b, pidx) && ctx->players[pidx].bonds[SH_FBOND_URSUS].active &&
            sh_csys_is_bond_member(ctx, ts, SH_FBOND_URSUS)) {
            int32_t L = sh_csys_bond_layers(ctx, pidx, SH_FBOND_URSUS);
            double cut = clamp01(0.15 + 0.0005 * (double)L);
            if (cut > 0.0) {
                double before_mul = hctx->mul;
                hctx->mul = before_mul * (1.0 - cut);
                double bleed = fabs(hctx->amount * before_mul * cut) / 10.0;
                if (bleed > 0.0 && valid_slot(b, ss)) {
                    ctx->units[ts].reg_ursus_bleed_dmg = bleed;
                    ctx->units[ts].reg_ursus_bleed_ticks = 10;
                    ctx->units[ts].reg_ursus_bleed_src = ss;
                    ctx->units[ts].reg_ursus_bleed_acc = 1.0; /* immediate first tick */
                }
                ctx->bonds_triggered++;
            }
        }
    }
}

static void on_bonds_hp_damage_stead(ShBattle *b, ShHookCtx *hctx, void *user_ctx) {
    ShCombatSystemsCtx *ctx = (ShCombatSystemsCtx *)user_ctx;
    int32_t ts = hctx->target_slot;
    uint32_t flags = current_dmg_flags(ctx, hctx);
    if (!valid_slot(b, ts) || (flags & SH_CDMG_BOND_STEAD_SHARE) != 0u) return;
    ShUnit *t = &b->units[ts];
    if (!unit_is_op(t)) return;
    int32_t pidx = t->player_idx;
    if (!valid_player(b, pidx) || !ctx->players[pidx].bonds[SH_FBOND_STEAD].active) return;
    if (bond_tier_of(ctx, pidx, SH_FBOND_STEAD) < 2) return;
    if (sh_csys_is_bond_member(ctx, ts, SH_FBOND_STEAD)) return;

    int32_t members[SH_MAX_ALLIES], mcnt = 0;
    for (int32_t i = 0; i < b->ally_count; i++) {
        int32_t ms = b->ally_slots[i];
        if (valid_slot(b, ms) && b->units[ms].player_idx == pidx &&
            unit_on_field(&b->units[ms]) && sh_csys_is_bond_member(ctx, ms, SH_FBOND_STEAD)) {
            members[mcnt++] = ms;
        }
    }
    if (mcnt == 0) return;

    double ratio = 0.40;
    const ShUnitStats *tst = sh_unit_stats_fast(b, &b->units[ts]);
    const ShUnitStats *sst = valid_slot(b, hctx->source_slot)
        ? sh_unit_stats_fast(b, &b->units[hctx->source_slot]) : NULL;
    double mit = sh_mitigate(hctx->amount, hctx->dmg_type, tst->def, tst->res,
                             hctx->def_ign_flat + (sst ? sst->def_ignore_flat : 0.0),
                             hctx->def_ign_pct + (sst ? sst->def_ignore_pct : 0.0),
                             hctx->res_ign_flat + (sst ? sst->res_ignore_flat : 0.0),
                             hctx->res_ign_pct + (sst ? sst->res_ignore_pct : 0.0), 0.0);
    double m = isfinite(hctx->mul) ? hctx->mul : 1.0;
    if (sst) {
        m *= sst->dmg_dealt_mul *
             (hctx->dmg_type == SH_DMG_PHYS ? sst->phys_dealt_mul
            : hctx->dmg_type == SH_DMG_ARTS ? sst->arts_dealt_mul : 1.0);
    }
    double tmul = (hctx->dmg_type == SH_DMG_ELEMENTAL ? 1.0 : tst->dmg_taken_mul) *
                  (hctx->dmg_type == SH_DMG_PHYS ? tst->phys_taken_mul
                 : hctx->dmg_type == SH_DMG_ARTS ? tst->arts_taken_mul
                 : hctx->dmg_type == SH_DMG_ELEMENTAL ? tst->elemental_taken_mul
                 : tst->true_taken_mul);
    double post_mit = mit * m * tmul;
    double share_total = post_mit * ratio;
    hctx->mul *= (1.0 - ratio);
    double each = share_total / (double)mcnt;
    for (int32_t i = 0; i < mcnt; i++) {
        sh_csys_deal_damage(b, ctx, -1, members[i], each, SH_DMG_TRUE,
                            SH_CDMG_BOND_STEAD_SHARE | SH_CDMG_SOURCELESS);
    }
    ctx->bonds_triggered++;
}

static void on_bonds_damaged(ShBattle *b, ShHookCtx *hctx, void *user_ctx) {
    ShCombatSystemsCtx *ctx = (ShCombatSystemsCtx *)user_ctx;
    int32_t ss = hctx->source_slot, ts = hctx->target_slot;
    uint32_t flags = current_dmg_flags(ctx, hctx);

    /* Forward sourceless non-HP-loss ally damage (e.g. map periodic DoT, steadShip share)
     * to skill_rt hit-taken (kits_shared's rt_on_damaged requires valid_slot(source_slot)). */
    if (ss < 0 && hctx->amount > 0.0 && valid_slot(b, ts) &&
        b->units[ts].side == SH_SIDE_ALLY && b->units[ts].alive &&
        hctx->dmg_type != SH_DMG_ELEMENTAL && (flags & SH_CDMG_HP_LOSS) == 0u &&
        ctx->units[ts].skill_rt) {
        ShSkillRuntime *sk = ctx->units[ts].skill_rt;
        if (sh_skill_rt_on_hit_taken(sk, b, &b->units[ts]) &&
            ctx->bus && sh_hooks_has(ctx->bus, SH_HOOK_SKILL_START)) {
            ShHookCtx sc;
            sh_hook_ctx_init(&sc);
            sc.unit_slot = ts;
            sc.source_slot = ts;
            sh_hooks_emit(ctx->bus, b, SH_HOOK_SKILL_START, &sc);
        }
    }

    /* Stead Tier 2 thorns retaliation (ally member damaged) */
    if (valid_slot(b, ts) && unit_is_op(&b->units[ts]) &&
        (flags & (SH_CDMG_BOND_STEAD_SHARE | SH_CDMG_BOND_STEAD_THORN | SH_CDMG_HP_LOSS)) == 0u &&
        hctx->dmg_type != SH_DMG_ELEMENTAL) {
        int32_t pidx = b->units[ts].player_idx;
        if (valid_player(b, pidx) && ctx->players[pidx].bonds[SH_FBOND_STEAD].active &&
            bond_tier_of(ctx, pidx, SH_FBOND_STEAD) >= 2 &&
            sh_csys_is_bond_member(ctx, ts, SH_FBOND_STEAD)) {
            if (b->time - ctx->units[ts].stead_cd_at >= 0.2 - SH_CSYS_EPS) {
                ctx->units[ts].stead_cd_at = b->time;
                if (valid_slot(b, ss) && b->units[ss].side == SH_SIDE_ENEMY && b->units[ss].alive) {
                    double thorn = 850.0 + 10.0 * (double)sh_csys_bond_layers(ctx, pidx, SH_FBOND_STEAD);
                    sh_csys_deal_damage(b, ctx, ts, ss, thorn, SH_DMG_ARTS,
                                        SH_CDMG_BOND_STEAD_THORN | SH_CDMG_SOURCELESS);
                    if (b->units[ss].alive) {
                        sh_csys_apply_status(b, ctx, ts, ss, SH_STATUS_FRAGILE, 5.0, 0.40);
                    }
                    ctx->bonds_triggered++;
                }
            }
        }
    }

    if (!valid_slot(b, ts) || b->units[ts].side != SH_SIDE_ENEMY || !b->units[ts].alive) return;
    ShUnit *t = &b->units[ts];

    /* Regulation Arcane 3-member enemy RES shred (ANY non-element non-hpLoss hit) */
    if (hctx->dmg_type != SH_DMG_ELEMENTAL && (flags & SH_CDMG_HP_LOSS) == 0u) {
        int32_t max_l = 0;
        bool reg_arcane_met = false;
        for (int32_t p = 0; p < b->player_count && p < SH_MAX_PLAYERS; p++) {
            if (ctx->players[p].bonds[SH_FBOND_ARCANE].active &&
                ctx->players[p].bonds[SH_FBOND_ARCANE].variant == SH_BOND_VAR_REGULATION) {
                int32_t lv = sh_csys_bond_layers(ctx, p, SH_FBOND_ARCANE);
                if (lv > max_l) max_l = lv;
                if (bond_reached(ctx, p, SH_FBOND_ARCANE, 3)) reg_arcane_met = true;
            }
        }
        if (reg_arcane_met) {
            double floor_res = fmax(-100.0, -30.0 - 0.05 * (double)max_l);
            double prev = ctx->units[ts].reg_arcane_res_acc;
            if (prev > floor_res) {
                double acc = fmax(floor_res, prev - 1.0);
                ctx->units[ts].reg_arcane_res_acc = acc;
                ShBuff bf;
                uint32_t kr = sh_key_hash("bond:arcane:res");
                buff_init(&bf, kr, INFINITY, SH_REFRESH_REPLACE, true);
                buff_set_add(&bf, SH_ADD_RES_FLAT, acc);
                const ShUnitBase *tb = sh_unit_base_ro(b, t);
                double eff = (tb ? tb->res : 0.0) + acc;
                double shown = fmin(100.0, fmax(0.0, eff));
                double off_m = (100.0 - eff) / 100.0;
                double eng_m = (100.0 - shown) / 100.0;
                if (eng_m > 0.0 && fabs(off_m - eng_m) > SH_CSYS_EPS) {
                    buff_set_mul(&bf, SH_MUL_ARTS_TAKEN, off_m / eng_m);
                }
                add_passive_buff(b, t, kr, &bf);
            }
        }
    }

    if (!valid_slot(b, ss) || b->units[ss].side != SH_SIDE_ALLY) return;
    ShUnit *u = &b->units[ss];
    int32_t pidx = u->player_idx;
    if (!valid_player(b, pidx)) return;
    ShPlayerCombatRuntime *pr = &ctx->players[pidx];

    /* Siracusa Tier 6 */
    if (pr->bonds[SH_FBOND_SIRACUSA].active && bond_reached(ctx, pidx, SH_FBOND_SIRACUSA, 6) &&
        sh_csys_is_bond_member(ctx, ss, SH_FBOND_SIRACUSA)) {
        if (pr->bonds[SH_FBOND_SIRACUSA].variant == SH_BOND_VAR_DEFAULT) {
            /* Normal hits only (siracusaRolls) */
            bool ok = (hctx->dmg_type != SH_DMG_ELEMENTAL) &&
                      (flags & (SH_CDMG_SPLASH | SH_CDMG_SOURCELESS | SH_CDMG_DOT | SH_CDMG_PERIODIC |
                                SH_CDMG_ADDITION | SH_CDMG_PROC_ITEM | SH_CDMG_HP_LOSS | SH_CDMG_ANY_BOND_MASK)) == 0u;
            if (ok) {
                const ShUnitStats *ust = sh_unit_stats_fast(b, u);
                bool hidden = ((ust->flags & SH_FLAG_STEALTH) != 0u) ||
                              (b->time <= ctx->units[ss].sira_stealth_end + 10.0 + SH_CSYS_EPS);
                if (hidden) {
                    if (pr->sira_prd_c <= 0.0) pr->sira_prd_c = sh_csys_prd_constant(0.03);
                    pr->sira_prd_n++;
                    if (sh_rng_next(&b->rng) < fmin(1.0, pr->sira_prd_c * (double)pr->sira_prd_n)) {
                        pr->sira_prd_n = 0;
                        double dmg = 5000.0 + 50.0 * (double)sh_csys_bond_layers(ctx, pidx, SH_FBOND_SIRACUSA);
                        sh_csys_deal_damage(b, ctx, ss, ts, dmg, SH_DMG_TRUE, SH_CDMG_BOND_SIRACUSA);
                        if (t->alive) sh_csys_apply_status(b, ctx, ss, ts, SH_STATUS_FEAR, 3.0, 0.0);
                        ctx->bonds_triggered++;
                    }
                }
            }
        } else {
            /* Regulation Siracusa 2: 0.2s CD, 30% chance random abnormal status */
            bool ok = (hctx->dmg_type != SH_DMG_ELEMENTAL) &&
                      (flags & (SH_CDMG_HP_LOSS | SH_CDMG_ADDITION | SH_CDMG_DOT | SH_CDMG_PERIODIC | SH_CDMG_BOND_SIRACUSA)) == 0u;
            if (ok && b->time + SH_CSYS_EPS >= ctx->units[ss].reg_sira_cd_until && sh_rng_next(&b->rng) < 0.30) {
                ctx->units[ss].reg_sira_cd_until = b->time + 0.2;
                static const ShStatusId k_sira_st[6] = {
                    SH_STATUS_STUN, SH_STATUS_FEAR, SH_STATUS_ATTRACT,
                    SH_STATUS_COLD, SH_STATUS_PALSY, SH_STATUS_GROUNDBIND
                };
                int32_t pick = sh_rng_int(&b->rng, 6);
                double dur = fmin(100.0, 1.0 + 0.0018 * (double)sh_csys_bond_layers(ctx, pidx, SH_FBOND_SIRACUSA));
                sh_csys_apply_status(b, ctx, ss, ts, k_sira_st[pick], dur, 1.0);
                ctx->bonds_triggered++;
            }
        }
    }

    /* Kazimierz Tier 6 non-blocking true addition (or Regulation Kazimierz 2 30s window) */
    if (pr->bonds[SH_FBOND_KAZIMIERZ].active && bond_reached(ctx, pidx, SH_FBOND_KAZIMIERZ, 6) &&
        sh_csys_is_bond_member(ctx, ss, SH_FBOND_KAZIMIERZ)) {
        if (pr->bonds[SH_FBOND_KAZIMIERZ].variant == SH_BOND_VAR_DEFAULT) {
            if (u->blocking_count == 0 && hctx->dmg_type != SH_DMG_ELEMENTAL &&
                (flags & (SH_CDMG_HP_LOSS | SH_CDMG_ADDITION | SH_CDMG_BOND_KAZIMIERZ)) == 0u) {
                double amt = 0.30 * sh_unit_stats_fast(b, u)->atk;
                sh_csys_deal_damage(b, ctx, ss, ts, amt, SH_DMG_TRUE,
                                    SH_CDMG_ADDITION | SH_CDMG_BOND_KAZIMIERZ | SH_CDMG_SOURCELESS);
                ctx->bonds_triggered++;
            }
        } else {
            if ((flags & (SH_CDMG_HP_LOSS | SH_CDMG_ADDITION | SH_CDMG_BOND_KAZIMIERZ)) == 0u &&
                b->time <= ctx->units[ss].reg_kaz_window_until + SH_CSYS_EPS) {
                double amt = 0.65 * sh_unit_stats_fast(b, u)->atk;
                sh_csys_deal_damage(b, ctx, ss, ts, amt, SH_DMG_TRUE, SH_CDMG_ADDITION | SH_CDMG_BOND_KAZIMIERZ);
                ctx->bonds_triggered++;
            }
        }
    }

    /* Arcane (奥术): standard arts vulnerability OR regulation arts rider */
    if (unit_is_op(u) && pr->bonds[SH_FBOND_ARCANE].active && sh_csys_is_bond_member(ctx, ss, SH_FBOND_ARCANE)) {
        int32_t L = sh_csys_bond_layers(ctx, pidx, SH_FBOND_ARCANE);
        if (pr->bonds[SH_FBOND_ARCANE].variant == SH_BOND_VAR_DEFAULT) {
            if (hctx->dmg_type == SH_DMG_ARTS) {
                double m = 1.20 + 0.01 * (double)L;
                bool low = (bond_tier_of(ctx, pidx, SH_FBOND_ARCANE) >= 2 && unit_hp_ratio(b, t) < 0.50);
                double val = low ? (m * 1.40) : m;
                ShBuff bf;
                buff_init(&bf, sh_key_hash("bond:arcaneShip"), 3.0, SH_REFRESH_REPLACE, false);
                bf.source_uid = ss;
                bf.value = val;
                buff_set_mul(&bf, SH_MUL_ARTS_TAKEN, val);
                sh_unit_apply_strongest(b, t, &bf);
                ctx->bonds_triggered++;
            }
        } else {
            if ((flags & (SH_CDMG_HP_LOSS | SH_CDMG_ADDITION | SH_CDMG_BOND_ARCANE)) == 0u) {
                double sc = 0.20 + 0.004 * (double)L;
                double amt = sc * sh_unit_stats_fast(b, u)->atk;
                if (amt > 0.0) {
                    sh_csys_deal_damage(b, ctx, ss, ts, amt, SH_DMG_ARTS, SH_CDMG_ADDITION | SH_CDMG_BOND_ARCANE);
                    ctx->bonds_triggered++;
                }
            }
        }
    }

    /* Regulation Yan 2: Tier 6 random 5-element damage on hit */
    if (pr->bonds[SH_FBOND_YAN].active && pr->bonds[SH_FBOND_YAN].variant == SH_BOND_VAR_REGULATION &&
        bond_reached(ctx, pidx, SH_FBOND_YAN, 6) && sh_csys_is_bond_member(ctx, ss, SH_FBOND_YAN) &&
        hctx->dmg_type != SH_DMG_ELEMENTAL &&
        (flags & (SH_CDMG_HP_LOSS | SH_CDMG_ADDITION | SH_CDMG_DOT | SH_CDMG_PERIODIC | SH_CDMG_BOND_YAN)) == 0u) {
        static const ShElemId k_yan_elems[5] = {
            SH_ELEM_NEURAL, SH_ELEM_EROSION, SH_ELEM_BURN, SH_ELEM_APOPTOSIS, SH_ELEM_NECROSIS
        };
        ShElemId el = k_yan_elems[sh_rng_int(&b->rng, 5)];
        sh_apply_element(b, ss, ts, el, 0.06 * sh_unit_stats_fast(b, u)->atk);
        ctx->bonds_triggered++;
    }

    /* Regulation Iberia (伊比利亚): DoT stacks + Tier 6 slow & 20% splash */
    if (pr->bonds[SH_FBOND_IBERIA].active && hctx->dmg_type != SH_DMG_ELEMENTAL &&
        (flags & (SH_CDMG_HP_LOSS | SH_CDMG_ADDITION | SH_CDMG_DOT | SH_CDMG_PERIODIC | SH_CDMG_BOND_IBERIA)) == 0u) {
        int32_t who = sh_csys_is_bond_member(ctx, ss, SH_FBOND_IBERIA) ? ss
            : (u->kind == SH_KIND_TOKEN && valid_slot(b, u->owner_slot) &&
               sh_csys_is_bond_member(ctx, u->owner_slot, SH_FBOND_IBERIA) ? u->owner_slot : -1);
        if (who >= 0 && b->time >= ctx->units[ts].reg_iberia_hit_cd) {
            ctx->units[ts].reg_iberia_hit_cd = b->time + 0.2;
            ShCsysUnitRuntime *tr = &ctx->units[ts];
            bool six = bond_reached(ctx, pidx, SH_FBOND_IBERIA, 6);
            if (tr->reg_iberia_stacks < 10) tr->reg_iberia_stacks++;
            tr->reg_iberia_until = b->time + 10.0;
            tr->reg_iberia_atk = sh_unit_stats_fast(b, &b->units[who])->atk;
            tr->reg_iberia_power = six;
            tr->reg_iberia_src_slot = who;
            if (six) {
                if (tr->reg_iberia_slow < 20) tr->reg_iberia_slow++;
                tr->reg_iberia_slow_until = b->time + 10.0;
                ShBuff bfs;
                buff_init(&bfs, sh_key_hash("bond:iberia:slow"), 10.0, SH_REFRESH_REPLACE, false);
                buff_set_mul(&bfs, SH_MUL_MOVE, fmax(0.0, 1.0 - 0.04 * (double)tr->reg_iberia_slow));
                sh_unit_add_buff(b, t, &bfs);
                if (sh_rng_next(&b->rng) < 0.20) {
                    int32_t cands[32], cc = 0;
                    for (int32_t ei = 0; ei < b->enemy_count && cc < 32; ei++) {
                        int32_t es = b->enemy_slots[ei];
                        if (!valid_slot(b, es) || es == ts || !b->units[es].alive) continue;
                        double dx = b->units[es].x - t->x, dy = b->units[es].y - t->y;
                        if (dx * dx + dy * dy <= 1.0 + SH_CSYS_EPS) cands[cc++] = es;
                    }
                    if (cc > 0) {
                        int32_t pick = cands[cc > 1 ? sh_rng_int(&b->rng, cc) : 0];
                        sh_csys_deal_damage(b, ctx, who, pick, 3.0 * tr->reg_iberia_atk, SH_DMG_ARTS,
                                            SH_CDMG_SPLASH | SH_CDMG_ADDITION | SH_CDMG_BOND_IBERIA);
                    }
                }
            }
            ctx->bonds_triggered++;
        }
    }
}

static void on_bonds_death_aegir(ShBattle *b, ShHookCtx *hctx, void *user_ctx) {
    ShCombatSystemsCtx *ctx = (ShCombatSystemsCtx *)user_ctx;
    int32_t slot = hctx->unit_slot >= 0 ? hctx->unit_slot : hctx->target_slot;
    if (!valid_slot(b, slot) || hctx->prevented) return;
    const ShCsysHookMeta *meta = hook_meta_ro(hctx);
    if (meta && meta->death_reason != SH_CSYS_DEATH_KILLED) return;
    ShUnit *u = &b->units[slot];
    if (!unit_is_op(u) || u->alive || u->removed) return;
    int32_t pidx = u->player_idx;
    if (!valid_player(b, pidx)) return;
    ShPlayerCombatRuntime *pr = &ctx->players[pidx];
    if (!pr->bonds[SH_FBOND_EGIR].active || pr->bonds[SH_FBOND_EGIR].variant == SH_BOND_VAR_REGULATION) return;
    if (!bond_reached(ctx, pidx, SH_FBOND_EGIR, 5)) return;
    if (!sh_csys_is_bond_member(ctx, slot, SH_FBOND_EGIR) || ctx->units[slot].aegir_ko_spent) return;

    ctx->units[slot].aegir_ko_spent = true;
    if (ctx->egir_devour_depth > 0) {
        if (pr->aegir_devour_batch_cnt < SH_MAX_ALLIES) {
            pr->aegir_devour_batch[pr->aegir_devour_batch_cnt++] = slot;
        }
        return;
    }
    if (pr->aegir_revives_used >= 3) return;
    if (sh_csys_revive_now(b, ctx, hctx, SH_CSYS_REVIVE_AEGIR)) {
        pr->aegir_revives_used++;
        ctx->bonds_triggered++;
    }
}

static void on_bonds_death_indom(ShBattle *b, ShHookCtx *hctx, void *user_ctx) {
    ShCombatSystemsCtx *ctx = (ShCombatSystemsCtx *)user_ctx;
    int32_t slot = hctx->unit_slot >= 0 ? hctx->unit_slot : hctx->target_slot;
    if (!valid_slot(b, slot)) return;
    ShUnit *u = &b->units[slot];
    const ShCsysHookMeta *meta = hook_meta_ro(hctx);
    ShCsysDeathReason reason = meta ? meta->death_reason : SH_CSYS_DEATH_KILLED;
    if (reason != SH_CSYS_DEATH_KILLED && reason != SH_CSYS_DEATH_RETREAT && reason != SH_CSYS_DEATH_MERCHANT) {
        return;
    }
    int32_t pidx = u->player_idx;
    if (!valid_player(b, pidx)) return;
    ShPlayerCombatRuntime *pr = &ctx->players[pidx];
    bool banked = ctx->units[slot].indom_free_deploy && unit_is_op(u);
    bool is_ground = unit_is_ground_op(ctx, b, slot) && pr->bonds[SH_FBOND_INDOM].active;
    if (!is_ground && !banked) return;

    /* Tier 2: ground op KO grants +5 SP to all on-field ops */
    if (is_ground && reason == SH_CSYS_DEATH_KILLED && bond_tier_of(ctx, pidx, SH_FBOND_INDOM) >= 2) {
        for (int32_t i = 0; i < b->ally_count; i++) {
            int32_t s = b->ally_slots[i];
            if (valid_slot(b, s) && b->units[s].player_idx == pidx && unit_is_op(&b->units[s]) && unit_on_field(&b->units[s])) {
                unit_gain_sp_ex(b, ctx, s, 5.0, false);
            }
        }
    }

    if (u->alive || u->removed || fabs(ctx->units[slot].indom_last_at - b->time) <= SH_CSYS_EPS) return;
    double p = is_ground ? clamp01(0.18 + 0.004 * (double)sh_csys_bond_layers(ctx, pidx, SH_FBOND_INDOM)) : 0.0;
    if (banked || (is_ground && sh_rng_next(&b->rng) < p)) {
        ctx->units[slot].indom_last_at = b->time;
        ctx->units[slot].indom_free_deploy = false;
        if (csys_redeploy_unit(b, ctx, slot, false, 0, 0, false)) {
            hctx->prevented = true;
            log_revive(ctx, SH_CSYS_REVIVE_UNYIELDING);
            ctx->bonds_triggered++;
        }
    }
}

static void on_bonds_doll_swap(ShBattle *b, ShHookCtx *hctx, void *user_ctx) {
    ShCombatSystemsCtx *ctx = (ShCombatSystemsCtx *)user_ctx;
    int32_t slot = hctx->unit_slot >= 0 ? hctx->unit_slot : hctx->target_slot;
    if (!valid_slot(b, slot) || !b->units[slot].alive || ctx->units[slot].indom_free_deploy) return;
    int32_t pidx = b->units[slot].player_idx;
    if (!valid_player(b, pidx) || !ctx->players[pidx].bonds[SH_FBOND_INDOM].active) return;
    if (!unit_is_ground_op(ctx, b, slot)) return;
    double p = clamp01(0.18 + 0.004 * (double)sh_csys_bond_layers(ctx, pidx, SH_FBOND_INDOM));
    if (sh_rng_next(&b->rng) < p) {
        ctx->units[slot].indom_free_deploy = true;
        ctx->bonds_triggered++;
    }
}

static void on_bonds_death_misc(ShBattle *b, ShHookCtx *hctx, void *user_ctx) {
    ShCombatSystemsCtx *ctx = (ShCombatSystemsCtx *)user_ctx;
    int32_t slot = hctx->unit_slot >= 0 ? hctx->unit_slot : hctx->target_slot;
    if (!valid_slot(b, slot)) return;
    ShUnit *u = &b->units[slot];
    const ShCsysHookMeta *meta = hook_meta_ro(hctx);
    ShCsysDeathReason reason = meta ? meta->death_reason : SH_CSYS_DEATH_KILLED;

    /* Skillful aura update on op death */
    if (unit_is_op(u) && valid_player(b, u->player_idx) && ctx->players[u->player_idx].bonds[SH_FBOND_SKILLFUL].active) {
        update_skillful_aura(b, ctx, u->player_idx);
    }

    /* Lethania chorus aura update & summon on enemy (or Tier 6 ally) KO */
    if (reason == SH_CSYS_DEATH_KILLED || reason == SH_CSYS_DEATH_FALLDOWN) {
        if (ctx->units[slot].is_lethania_chorus && valid_player(b, u->player_idx)) {
            apply_player_bond_passives(b, ctx, u->player_idx);
        }
        for (int32_t p = 0; p < b->player_count && p < SH_MAX_PLAYERS; p++) {
            if (!ctx->players[p].bonds[SH_FBOND_LETHANIA].active) continue;
            if (u->side == SH_SIDE_ENEMY) {
                spawn_lethania_summon(b, ctx, p, slot);
            } else if (unit_is_op(u) && u->player_idx == p && bond_reached(ctx, p, SH_FBOND_LETHANIA, 6)) {
                spawn_lethania_summon(b, ctx, p, slot);
            }
        }
    }

    /* Regulation Ursus kill temp layers */
    if (reason == SH_CSYS_DEATH_KILLED) {
        int32_t killer = hctx->credit_slot >= 0 ? hctx->credit_slot : hctx->source_slot;
        if (valid_slot(b, killer) && b->units[killer].kind == SH_KIND_TOKEN && valid_slot(b, b->units[killer].owner_slot)) {
            killer = b->units[killer].owner_slot;
        }
        if (valid_slot(b, killer) && killer != slot && valid_player(b, b->units[killer].player_idx)) {
            int32_t pidx = b->units[killer].player_idx;
            if (ctx->players[pidx].bonds[SH_FBOND_URSUS].active && sh_csys_is_bond_member(ctx, killer, SH_FBOND_URSUS)) {
                int32_t base_n = bond_reached(ctx, pidx, SH_FBOND_URSUS, 6) ? 4 : 2;
                int32_t extra = (int32_t)sh_csys_ursus_temp_extra(b, ctx, pidx);
                sh_csys_add_temp_layers(b, ctx, pidx, SH_FBOND_URSUS, base_n + (extra > 0 ? extra : 0));
                ctx->bonds_triggered++;
            }
        }
    }

    /* Regulation bench switches (priority 0: after all revives) */
    if (reason == SH_CSYS_DEATH_KILLED && !hctx->prevented && unit_is_op(u) && !u->alive && !u->removed &&
        valid_player(b, u->player_idx)) {
        int32_t pidx = u->player_idx;
        ShPlayerCombatRuntime *pr = &ctx->players[pidx];
        if (pr->bonds[SH_FBOND_KAZIMIERZ].active && pr->bonds[SH_FBOND_KAZIMIERZ].variant == SH_BOND_VAR_REGULATION &&
            bond_reached(ctx, pidx, SH_FBOND_KAZIMIERZ, 6) &&
            unit_is_ground_op(ctx, b, slot) && sh_csys_is_bond_member(ctx, slot, SH_FBOND_KAZIMIERZ)) {
            csys_bench_switch(b, ctx, slot, SH_FBOND_KAZIMIERZ, 0u, true, false);
        } else if (pr->bonds[SH_FBOND_EGIR].active && pr->bonds[SH_FBOND_EGIR].variant == SH_BOND_VAR_REGULATION &&
                   bond_reached(ctx, pidx, SH_FBOND_EGIR, 5) && pr->reg_egir2_switches < 3 &&
                   sh_csys_is_bond_member(ctx, slot, SH_FBOND_EGIR)) {
            if (csys_bench_switch(b, ctx, slot, SH_FBOND_EGIR, 0u, false, true)) {
                pr->reg_egir2_switches++;
            }
        }
    }
}

static void bonds_periodic_025_cb(ShBattle *b, uint32_t sched_id, int32_t fire_count, void *user_ctx) {
    (void)sched_id; (void)fire_count;
    ShCombatSystemsCtx *ctx = (ShCombatSystemsCtx *)user_ctx;
    if (!b || !ctx || b->finished) return;
    for (int32_t p = 0; p < b->player_count && p < SH_MAX_PLAYERS; p++) {
        ShPlayerCombatRuntime *pr = &ctx->players[p];
        if (pr->bonds[SH_FBOND_SKILLFUL].active) update_skillful_aura(b, ctx, p);
        if (pr->bonds[SH_FBOND_RAID].active) raid_poll_player(b, ctx, p);
        /* Regulation Doc (聚合): 0.25s hpRegen aura */
        if (pr->bonds[SH_FBOND_DOC].active) {
            double hr = 0.16 + 0.0012 * (double)sh_csys_bond_layers(ctx, p, SH_FBOND_DOC);
            for (int32_t i = 0; i < b->ally_count; i++) {
                int32_t ms = b->ally_slots[i];
                if (!valid_slot(b, ms) || b->units[ms].player_idx != p || !unit_on_field(&b->units[ms])) continue;
                if (!sh_csys_is_bond_member(ctx, ms, SH_FBOND_DOC)) continue;
                double v = hr * sh_unit_stats_fast(b, &b->units[ms])->atk;
                if (!(v > 0.0)) continue;
                uint32_t kd = key_hash_fmt("bond:doc:regen", b->units[ms].id, 0);
                for (int32_t j = 0; j < b->ally_count; j++) {
                    int32_t as = b->ally_slots[j];
                    if (!valid_slot(b, as) || b->units[as].player_idx != p || !unit_on_field(&b->units[as])) continue;
                    if (b->units[as].kind != SH_KIND_OP && b->units[as].kind != SH_KIND_TOKEN) continue;
                    if (!unit_in_attack_range(b, &b->units[ms], &b->units[as])) continue;
                    ShBuff bf;
                    buff_init(&bf, kd, 0.5, SH_REFRESH_REPLACE, false);
                    buff_set_add(&bf, SH_ADD_HP_REGEN, v);
                    sh_unit_add_buff(b, &b->units[as], &bf);
                }
            }
        }
    }
}

static void bonds_periodic_1s_cb(ShBattle *b, uint32_t sched_id, int32_t fire_count, void *user_ctx) {
    (void)sched_id; (void)fire_count;
    ShCombatSystemsCtx *ctx = (ShCombatSystemsCtx *)user_ctx;
    if (!b || !ctx || b->finished) return;

    for (int32_t p = 0; p < b->player_count && p < SH_MAX_PLAYERS; p++) {
        ShPlayerCombatRuntime *pr = &ctx->players[p];

        /* Kazimierz Tier 6 blocking 2s true-damage + stun pulse */
        if (pr->bonds[SH_FBOND_KAZIMIERZ].active && pr->bonds[SH_FBOND_KAZIMIERZ].variant == SH_BOND_VAR_DEFAULT &&
            bond_reached(ctx, p, SH_FBOND_KAZIMIERZ, 6) && (fire_count % 2) == 0) {
            for (int32_t i = 0; i < b->ally_count; i++) {
                int32_t ms = b->ally_slots[i];
                if (!valid_slot(b, ms) || b->units[ms].player_idx != p || !unit_on_field(&b->units[ms])) continue;
                if (b->units[ms].blocking_count <= 0 || !sh_csys_is_bond_member(ctx, ms, SH_FBOND_KAZIMIERZ)) continue;
                double amt = 1.20 * sh_unit_stats_fast(b, &b->units[ms])->atk;
                for (int32_t ei = 0; ei < b->enemy_count; ei++) {
                    int32_t es = b->enemy_slots[ei];
                    if (!valid_slot(b, es) || !b->units[es].alive) continue;
                    if (sh_body_dist(&b->units[es], b->units[ms].x, b->units[ms].y) <= 0.8 + SH_CSYS_EPS) {
                        sh_csys_deal_damage(b, ctx, ms, es, amt, SH_DMG_TRUE, SH_CDMG_SPLASH | SH_CDMG_BOND_KAZIMIERZ);
                        if (b->units[es].alive) sh_csys_apply_status(b, ctx, ms, es, SH_STATUS_STUN, 0.1, 0.0);
                    }
                }
                ctx->bonds_triggered++;
            }
        }

        /* Regulation Yan 2: shorten enemy burstLock every 1s (2 * 0.5s) */
        if (pr->bonds[SH_FBOND_YAN].active && pr->bonds[SH_FBOND_YAN].variant == SH_BOND_VAR_REGULATION &&
            bond_reached(ctx, p, SH_FBOND_YAN, 6)) {
            double rate = fmin(10.0, 0.40 + 0.003 * (double)sh_csys_bond_layers(ctx, p, SH_FBOND_YAN));
            for (int32_t ei = 0; ei < b->enemy_count; ei++) {
                int32_t es = b->enemy_slots[ei];
                if (!valid_slot(b, es) || !b->units[es].alive) continue;
                ShUnit *e = &b->units[es];
                for (int32_t bi = 0; bi < e->buff_count; bi++) {
                    ShBuff *bf = &b->buff_pool[e->buff_ids[bi]];
                    if ((bf->flags & SH_FLAG_BURST_LOCK) && isfinite(bf->time_left)) {
                        bf->time_left -= 1.0 * rate;
                    }
                }
            }
        }

        /* Regulation Ursus Tier 6: blocking members deal arts DoT to blocked enemies */
        if (pr->bonds[SH_FBOND_URSUS].active && bond_reached(ctx, p, SH_FBOND_URSUS, 6)) {
            double sc = 0.50 + 0.0025 * (double)sh_csys_bond_layers(ctx, p, SH_FBOND_URSUS);
            for (int32_t i = 0; i < b->ally_count; i++) {
                int32_t ms = b->ally_slots[i];
                if (!valid_slot(b, ms) || b->units[ms].player_idx != p || !unit_on_field(&b->units[ms])) continue;
                ShUnit *m = &b->units[ms];
                if (m->blocking_count <= 0 || m->ally_idx < 0 || !sh_csys_is_bond_member(ctx, ms, SH_FBOND_URSUS)) continue;
                double amt = sc * sh_unit_stats_fast(b, m)->atk;
                for (int32_t bi = 0; bi < m->blocking_count; bi++) {
                    int32_t es = b->ally_ranges[m->ally_idx].blocking[bi];
                    if (valid_slot(b, es) && b->units[es].alive) {
                        sh_csys_deal_damage(b, ctx, ms, es, amt, SH_DMG_ARTS, SH_CDMG_PERIODIC | SH_CDMG_BOND_URSUS);
                    }
                }
            }
        }

        /* Regulation Siracusa 2: enemies with >= 2 abnormal statuses pulse 800 + 10*L true AoE r=1.1 */
        if (pr->bonds[SH_FBOND_SIRACUSA].active && pr->bonds[SH_FBOND_SIRACUSA].variant == SH_BOND_VAR_REGULATION &&
            bond_reached(ctx, p, SH_FBOND_SIRACUSA, 6)) {
            double amt = 800.0 + 10.0 * (double)sh_csys_bond_layers(ctx, p, SH_FBOND_SIRACUSA);
            for (int32_t ei = 0; ei < b->enemy_count; ei++) {
                int32_t es = b->enemy_slots[ei];
                if (!valid_slot(b, es) || !b->units[es].alive) continue;
                ShUnit *e = &b->units[es];
                const ShUnitStats *est = sh_unit_stats_fast(b, e);
                int32_t ab = 0;
                if (est->flags & SH_FLAG_STUN) ab++;
                if (est->flags & SH_FLAG_COLD) ab++;
                if (est->flags & SH_FLAG_FEAR) ab++;
                if (est->flags & SH_FLAG_ATTRACT) ab++;
                if (est->flags & SH_FLAG_GROUNDBIND) ab++;
                if (unit_has_status_buff(b, e, SH_STATUS_PALSY)) ab++;
                if (ab < 2) continue;
                for (int32_t oj = 0; oj < b->enemy_count; oj++) {
                    int32_t os = b->enemy_slots[oj];
                    if (!valid_slot(b, os) || !b->units[os].alive) continue;
                    double dx = b->units[os].x - e->x, dy = b->units[os].y - e->y;
                    if (dx * dx + dy * dy <= 1.1 * 1.1 + SH_CSYS_EPS) {
                        sh_csys_deal_damage(b, ctx, -1, os, amt, SH_DMG_TRUE,
                                            SH_CDMG_PERIODIC | SH_CDMG_BOND_SIRACUSA | SH_CDMG_SOURCELESS);
                    }
                }
            }
        }

        /* Regulation Doc (聚合): 1s EP recovery & Tier 2 shelter */
        if (pr->bonds[SH_FBOND_DOC].active) {
            int32_t L = sh_csys_bond_layers(ctx, p, SH_FBOND_DOC);
            double ep_r = 0.08 + 0.0006 * (double)L;
            bool three = bond_reached(ctx, p, SH_FBOND_DOC, 3);
            double res_v = three ? (0.15 + 0.0008 * (double)L) : 0.0;
            uint32_t k_res = sh_key_hash("bond:doc:res");
            for (int32_t j = 0; j < b->ally_count; j++) {
                int32_t as = b->ally_slots[j];
                if (!valid_slot(b, as) || b->units[as].player_idx != p || !unit_on_field(&b->units[as])) continue;
                bool cov = false;
                for (int32_t i = 0; i < b->ally_count; i++) {
                    int32_t ms = b->ally_slots[i];
                    if (!valid_slot(b, ms) || b->units[ms].player_idx != p || !unit_on_field(&b->units[ms])) continue;
                    if (!sh_csys_is_bond_member(ctx, ms, SH_FBOND_DOC)) continue;
                    if (!unit_in_attack_range(b, &b->units[ms], &b->units[as])) continue;
                    cov = true;
                    if (b->units[as].kind == SH_KIND_OP || b->units[as].kind == SH_KIND_TOKEN) {
                        sh_heal_element(b, as, SH_ELEM_COUNT, ep_r * sh_unit_stats_fast(b, &b->units[ms])->atk);
                    }
                }
                if (cov && three && unit_is_op(&b->units[as])) {
                    ShBuff bf;
                    buff_init(&bf, k_res, INFINITY, SH_REFRESH_REPLACE, true);
                    buff_set_mul(&bf, SH_MUL_DMG_TAKEN, clamp_min0(1.0 - res_v));
                    add_passive_buff(b, &b->units[as], k_res, &bf);
                } else {
                    remove_buff_by_key(b, &b->units[as], k_res);
                }
            }
        }
    }
}

static void on_bonds_tick(ShBattle *b, ShHookCtx *hctx, void *user_ctx) {
    ShCombatSystemsCtx *ctx = (ShCombatSystemsCtx *)user_ctx;
    double dt = hctx->dt > 0.0 ? hctx->dt : SH_TICK;

    /* Sync Sargon 6 ATK stacks & Siracusa stealth expiry timestamp */
    uint32_t ksira_st = sh_key_hash("bond:siracusa:stealth");
    for (int32_t i = 0; i < b->ally_count; i++) {
        int32_t s = b->ally_slots[i];
        if (!valid_slot(b, s)) continue;
        ShUnit *u = &b->units[s];
        ShCsysUnitRuntime *ur = &ctx->units[s];

        if (u->alive && valid_player(b, u->player_idx)) {
            ShPlayerCombatRuntime *pr = &ctx->players[u->player_idx];
            if (pr->bonds[SH_FBOND_SARGON].active && pr->bonds[SH_FBOND_SARGON].variant == SH_BOND_VAR_DEFAULT &&
                !csys_unit_is_sargon_narant(ctx, u->player_idx) && bond_reached(ctx, u->player_idx, SH_FBOND_SARGON, 6) &&
                sh_csys_is_bond_member(ctx, s, SH_FBOND_SARGON)) {
                sync_sargon_atk(b, u);
            }
        }

        if (ur->sira_stealth_was_on && sh_unit_find_buff(b, u, ksira_st) < 0) {
            ur->sira_stealth_was_on = false;
            ur->sira_stealth_end = b->time;
        }

        /* Ursus bleed ticks */
        if (ur->reg_ursus_bleed_ticks > 0 && u->alive) {
            ur->reg_ursus_bleed_acc += dt;
            if (ur->reg_ursus_bleed_acc >= 1.0 - SH_CSYS_EPS) {
                ur->reg_ursus_bleed_acc -= 1.0;
                ur->reg_ursus_bleed_ticks--;
                if (valid_slot(b, ur->reg_ursus_bleed_src) && b->units[ur->reg_ursus_bleed_src].alive) {
                    sh_csys_deal_damage(b, ctx, ur->reg_ursus_bleed_src, s, ur->reg_ursus_bleed_dmg,
                                        SH_DMG_TRUE, SH_CDMG_PERIODIC | SH_CDMG_BOND_URSUS);
                } else {
                    ur->reg_ursus_bleed_ticks = 0;
                }
            }
        }

        /* Lethania summons & Kjerag giant pursuit + bleed + sit/wake */
        if (u->alive && (ur->is_lethania_note || ur->is_lethania_chorus)) {
            lethania_pursue_tick(b, ctx, s, dt);
            if (ur->summon_bleed_ratio > 0.0) {
                ur->summon_bleed_acc += dt;
                if (ur->summon_bleed_acc >= 1.0 - SH_CSYS_EPS) {
                    ur->summon_bleed_acc -= 1.0;
                    sh_deal_hp_lose(b, s, s, ur->summon_bleed_ratio * sh_unit_stats_fast(b, u)->max_hp);
                }
            }
        } else if (u->alive && ur->is_kjerag_giant) {
            uint32_t ksit = sh_key_hash("kjerag:giant:sit");
            if (ur->giant_sitting) {
                ur->giant_quiet += dt;
                if (ur->giant_quiet + SH_CSYS_EPS >= 5.0) {
                    ur->giant_sitting = false;
                    ur->giant_quiet = 0.0;
                    remove_buff_by_key(b, u, ksit);
                }
            } else {
                for (int32_t ei = 0; ei < b->enemy_count; ei++) {
                    int32_t es = b->enemy_slots[ei];
                    if (!valid_slot(b, es) || !b->units[es].alive) continue;
                    double dx = b->units[es].x - u->x, dy = b->units[es].y - u->y;
                    if (dx * dx + dy * dy <= 0.8 * 0.8 + SH_CSYS_EPS) {
                        ur->giant_sitting = true;
                        ur->giant_quiet = 0.0;
                        ShBuff bf;
                        buff_init(&bf, ksit, INFINITY, SH_REFRESH_REPLACE, true);
                        bf.flags = SH_FLAG_NO_MOVE;
                        add_passive_buff(b, u, ksit, &bf);
                        break;
                    }
                }
                if (!ur->giant_sitting) lethania_pursue_tick(b, ctx, s, dt);
            }
        }
    }

    /* Enemy-side Regulation ticks: Iberia DoT, Sargon 2 sand tiles, Arcane 3 stealth reveal */
    uint32_t k_arc_rev = sh_key_hash("bond:arcane:reveal");
    for (int32_t ei = 0; ei < b->enemy_count; ei++) {
        int32_t es = b->enemy_slots[ei];
        if (!valid_slot(b, es) || !b->units[es].alive) continue;
        ShUnit *e = &b->units[es];
        ShCsysUnitRuntime *er = &ctx->units[es];

        if (er->reg_iberia_stacks > 0) {
            if (b->time > er->reg_iberia_until + SH_CSYS_EPS) {
                er->reg_iberia_stacks = 0;
            } else {
                er->reg_iberia_dot_acc += dt;
                if (er->reg_iberia_dot_acc >= 1.0 - SH_CSYS_EPS) {
                    er->reg_iberia_dot_acc -= 1.0;
                    int32_t who = er->reg_iberia_src_slot;
                    int32_t pidx = valid_slot(b, who) ? b->units[who].player_idx : 0;
                    int32_t L = valid_player(b, pidx) ? sh_csys_bond_layers(ctx, pidx, SH_FBOND_IBERIA) : 0;
                    double sc = (0.11 + 0.0006 * (double)L) * (double)er->reg_iberia_stacks;
                    if (er->reg_iberia_power) sc += sc;
                    sh_csys_deal_damage(b, ctx, who, es, sc * er->reg_iberia_atk, SH_DMG_ARTS,
                                        SH_CDMG_DOT | SH_CDMG_PERIODIC | SH_CDMG_BOND_IBERIA);
                }
            }
        }

        /* Regulation Arcane 3 stealth reveal */
        bool inside_arc = false;
        if (sh_unit_stats_fast(b, e)->flags & SH_FLAG_STEALTH) {
            for (int32_t i = 0; i < b->ally_count; i++) {
                int32_t ms = b->ally_slots[i];
                if (!valid_slot(b, ms) || !unit_on_field(&b->units[ms])) continue;
                int32_t p = b->units[ms].player_idx;
                if (!valid_player(b, p)) continue;
                if (ctx->players[p].bonds[SH_FBOND_ARCANE].active &&
                    ctx->players[p].bonds[SH_FBOND_ARCANE].variant == SH_BOND_VAR_REGULATION &&
                    bond_reached(ctx, p, SH_FBOND_ARCANE, 3) &&
                    sh_csys_is_bond_member(ctx, ms, SH_FBOND_ARCANE) &&
                    unit_in_attack_range(b, &b->units[ms], e)) {
                    inside_arc = true;
                    break;
                }
            }
        }
        if (inside_arc) {
            if (sh_unit_find_buff(b, e, k_arc_rev) < 0) {
                ShBuff bf;
                buff_init(&bf, k_arc_rev, INFINITY, SH_REFRESH_REPLACE, false);
                bf.flags = SH_FLAG_REVEAL;
                sh_unit_add_buff(b, e, &bf);
            }
        } else if (sh_unit_find_buff(b, e, k_arc_rev) >= 0) {
            remove_buff_by_key(b, e, k_arc_rev);
        }
    }

    /* Regulation Sargon 2 sand tiles scan */
    for (int32_t p = 0; p < b->player_count && p < SH_MAX_PLAYERS; p++) {
        ShPlayerCombatRuntime *pr = &ctx->players[p];
        if (pr->sand_tile_count == 0) continue;
        int32_t L = sh_csys_bond_layers(ctx, p, SH_FBOND_SARGON);
        uint32_t ks_slow = sh_key_hash("bond:sargon:slow");
        for (int32_t ei = 0; ei < b->enemy_count; ei++) {
            int32_t es = b->enemy_slots[ei];
            if (!valid_slot(b, es) || !b->units[es].alive) continue;
            ShUnit *e = &b->units[es];
            int32_t ek = e->tile_r * SH_COLS + e->tile_c;
            bool on_sand = false;
            for (int32_t si = 0; si < pr->sand_tile_count; si++) {
                if (pr->sand_tiles[si] == ek) { on_sand = true; break; }
            }
            int32_t ti = -1;
            for (int32_t t = 0; t < pr->sand_tracked_count; t++) {
                if (pr->sand_tracked[t].slot == es && pr->sand_tracked[t].unit_id == e->id) { ti = t; break; }
            }
            if (!on_sand) {
                if (ti >= 0) {
                    remove_buff_by_key(b, e, ks_slow);
                    pr->sand_tracked[ti] = pr->sand_tracked[--pr->sand_tracked_count];
                }
                continue;
            }
            if (ti < 0 && pr->sand_tracked_count < 32) {
                ti = pr->sand_tracked_count++;
                memset(&pr->sand_tracked[ti], 0, sizeof(ShSandTileEnemy));
                pr->sand_tracked[ti].slot = es;
                pr->sand_tracked[ti].unit_id = e->id;
            }
            if (ti < 0) continue;
            bool aura = false;
            for (int32_t i = 0; i < b->ally_count; i++) {
                int32_t ms = b->ally_slots[i];
                if (valid_slot(b, ms) && b->units[ms].player_idx == p && unit_on_field(&b->units[ms]) &&
                    sh_csys_is_bond_member(ctx, ms, SH_FBOND_SARGON) &&
                    unit_skill_active(b, ctx, ms) && unit_in_attack_range(b, &b->units[ms], e)) {
                    aura = true;
                    break;
                }
            }
            double slow = fmin(0.6, 0.2 + 0.00025 * (double)L);
            if (aura) slow += slow;
            if (pr->sand_tracked[ti].last_aura != aura || fabs(pr->sand_tracked[ti].last_slow - slow) > SH_CSYS_EPS) {
                pr->sand_tracked[ti].last_aura = aura;
                pr->sand_tracked[ti].last_slow = slow;
                ShBuff bfs;
                buff_init(&bfs, ks_slow, INFINITY, SH_REFRESH_REPLACE, false);
                buff_set_mul(&bfs, SH_MUL_MOVE, clamp_min0(1.0 - slow));
                sh_unit_add_buff(b, e, &bfs);
            }
            pr->sand_tracked[ti].mag_acc += dt;
            if (pr->sand_tracked[ti].mag_acc >= 5.0 - SH_CSYS_EPS) {
                pr->sand_tracked[ti].mag_acc -= 5.0;
                sh_csys_apply_status(b, ctx, -1, es, SH_STATUS_BIND, 1.0, 0.0);
                double dmg = fmin(100000.0, 5000.0 + 25.0 * (double)L);
                sh_csys_deal_damage(b, ctx, -1, es, dmg, SH_DMG_ARTS, SH_CDMG_PERIODIC | SH_CDMG_BOND_SARGON | SH_CDMG_SOURCELESS);
            }
            pr->sand_tracked[ti].mag2_acc += dt;
            if (pr->sand_tracked[ti].mag2_acc >= 1.0 - SH_CSYS_EPS) {
                pr->sand_tracked[ti].mag2_acc -= 1.0;
                if (aura) {
                    double dmg = fmin(100000.0, 800.0 + 4.0 * (double)L);
                    sh_csys_deal_damage(b, ctx, -1, es, dmg, SH_DMG_ARTS, SH_CDMG_PERIODIC | SH_CDMG_BOND_SARGON | SH_CDMG_SOURCELESS);
                }
            }
        }
    }
}

bool sh_bonds_full_attach(ShBattle *b, const ShDataStore *ds, ShCombatSystemsCtx *ctx) {
    (void)ds;
    if (!b || !ctx || !ctx->bus) return false;
    if (ctx->bonds_attached) return true;
    ctx->bonds_attached = true;

    bool has_kjerag_wind = false;
    for (int32_t p = 0; p < b->player_count && p < SH_MAX_PLAYERS; p++) {
        apply_player_bond_passives(b, ctx, p);
        update_skillful_aura(b, ctx, p);
        if (ctx->players[p].bonds[SH_FBOND_KJERAG].active &&
            ctx->players[p].bonds[SH_FBOND_KJERAG].variant == SH_BOND_VAR_DEFAULT &&
            bond_reached(ctx, p, SH_FBOND_KJERAG, 6)) {
            has_kjerag_wind = true;
        }
    }

    sh_hooks_on(ctx->bus, SH_HOOK_BATTLE_START, on_bonds_battle_start, ctx, 0, -1, false);
    sh_hooks_on(ctx->bus, SH_HOOK_BOND_LAYERS_CHANGED, on_bonds_layers_changed, ctx, SH_CSYS_PRIO_BOND_LAYERS, -1, false);
    sh_hooks_on(ctx->bus, SH_HOOK_DEPLOY, on_bonds_deploy, ctx, 0, -1, false);
    sh_hooks_on(ctx->bus, SH_HOOK_SKILL_START, on_bonds_skill_start_laterano, ctx, SH_CSYS_PRIO_LATERANO_AMMO, -1, false);
    sh_hooks_on(ctx->bus, SH_HOOK_SKILL_START, on_bonds_skill_start, ctx, 0, -1, false);
    sh_hooks_on(ctx->bus, SH_HOOK_SKILL_END, on_bonds_skill_end, ctx, 0, -1, false);
    sh_hooks_on(ctx->bus, SH_HOOK_AMMO_USED, on_bonds_ammo_used, ctx, 0, -1, false);
    sh_hooks_on(ctx->bus, SH_HOOK_HIT, on_bonds_hit, ctx, 0, -1, false);
    sh_hooks_on(ctx->bus, SH_HOOK_HP_DAMAGE, on_bonds_hp_damage_stead, ctx, SH_CSYS_PRIO_STEAD_REDIRECT, -1, false);
    sh_hooks_on(ctx->bus, SH_HOOK_DAMAGED, on_bonds_damaged, ctx, 0, -1, false);
    sh_hooks_on(ctx->bus, SH_HOOK_DEATH, on_bonds_death_aegir, ctx, SH_CSYS_PRIO_AEGIR_REVIVE - 20, -1, false);
    sh_hooks_on(ctx->bus, SH_HOOK_DEATH, on_bonds_death_indom, ctx, SH_CSYS_PRIO_UNYIELDING_REVIVE - 20, -1, false);
    sh_hooks_on(ctx->bus, SH_HOOK_DEATH, on_bonds_death_misc, ctx, SH_CSYS_PRIO_BENCH_SWITCH - 20, -1, false);
    sh_hooks_on(ctx->bus, SH_HOOK_DOLL_SWAP, on_bonds_doll_swap, ctx, 0, -1, false);
    sh_hooks_on(ctx->bus, SH_HOOK_TICK, on_bonds_tick, ctx, 0, -1, false);

    sh_sched_every(ctx->bus, b->time, 0.25, bonds_periodic_025_cb, ctx, -1, false);
    sh_sched_every(ctx->bus, b->time, 1.0, bonds_periodic_1s_cb, ctx, -1, false);
    if (has_kjerag_wind) {
        sh_sched_every(ctx->bus, b->time, 25.0, kjerag_wind_cb, ctx, -1, false);
    }
    return true;
}

/* =========================================================================
 * Part 2: Complete 1:1 Items Combat Engine (items/battle.js)
 *   - All 84 default combat item IDs (41 combat pairs + 变形同构体 pair)
 *   - All 26 non-colliding act3 regulation combat item IDs (110 total IDs)
 *   - Dispatch by official item ID string AND effect_id (all 65 combat effects)
 *   - Shared hammer runtime (Burn/Undying/ASPD/Tremble/Palsy + Steam Heart)
 *   - Disposable scopes & Sargon/Victoria item lending
 * ========================================================================= */

typedef enum ShItemBehavior {
    SH_IB_NONE = 0,
    /* Pure stat & bond-emblem */
    SH_IB_STAT_ONLY,
    SH_IB_BOND_EMBLEM,         /* chess_item_6_09_e: 变形同构体 */
    /* Shared BY_BUFF behaviours */
    SH_IB_SOLVENT,             /* chess_item_1_05_e: periodic_damage */
    SH_IB_ARCANE_CIRCLE,       /* chess_item_3_08_e: silence_attachment */
    SH_IB_SIRA_SUIT,           /* chess_item_3_01_e: side ASPD aura */
    /* Hammers & Steam Heart */
    SH_IB_HAMMER_TREMBLE,      /* chess_item_2_03_e */
    SH_IB_HAMMER_UNDYING,      /* chess_item_3_09_e */
    SH_IB_HAMMER_ASPD,         /* chess_item_3_10_e */
    SH_IB_HAMMER_BURN,         /* chess_item_4_09_e */
    SH_IB_HAMMER_PALSY,        /* act3 eff_acarm140 */
    SH_IB_STEAM_HEART,         /* chess_item_6_05_e / eff_acarm079 */
    SH_IB_ULTIMATE_HAMMER,     /* act3 eff_acarm155 */
    /* 27 BY_EFFECT behaviours */
    SH_IB_SNIPER_SCOPE,        /* eff_acarm063 (3_02) */
    SH_IB_YAN_DAGGER,          /* eff_acarm040 (3_04) */
    SH_IB_SWIFT_RATION,        /* eff_acarm051 (3_05) */
    SH_IB_GOLIATH_HELM,        /* eff_acarm049 (3_06) */
    SH_IB_RAID_GRENADE,        /* eff_acarm064 (3_11) */
    SH_IB_FINITE_ACCEL,        /* eff_acarm052 (4_03) */
    SH_IB_CAMO_SUIT,           /* eff_acarm055 (4_04) */
    SH_IB_RIOT_SHIELD,         /* eff_acarm060 (4_05) */
    SH_IB_DORMANT_SPAWN,       /* eff_acarm065 (4_06) */
    SH_IB_KAZ_BANNER,          /* eff_acarm119 (4_07) */
    SH_IB_LAT_CLIP,            /* eff_acarm057 (4_08) */
    SH_IB_SMELLING_SALTS,      /* eff_acarm059 (4_10) & eff_acarm146 */
    SH_IB_SHIELD_DRONE,        /* eff_acarm061 (4_11) */
    SH_IB_M3_COCOON,           /* eff_acarm068 (4_12) */
    SH_IB_TEAR_GAS,            /* eff_acarm058 (5_01) */
    SH_IB_KJERAG_ICE,          /* eff_acarm062 (5_02) */
    SH_IB_DUAL_ARM,            /* eff_acarm067 (5_03) */
    SH_IB_PEGASUS_HELM,        /* eff_acarm118 (5_09) */
    SH_IB_PEGASUS_LANCE,       /* eff_acarm117 (6_01) */
    SH_IB_GUN_KNIGHT,          /* eff_acarm076 (6_02) */
    SH_IB_YAN_CAULDRON,        /* eff_acarm077 (6_03) */
    SH_IB_SEA_TRENCH,          /* eff_acarm078 (6_04) */
    SH_IB_KJERAG_TEARS,        /* eff_acarm102 (6_06) */
    SH_IB_SAND_COMPASS,        /* eff_acarm103 (6_07) */
    SH_IB_KNIGHT_VOW,          /* eff_acarm120 (6_10) */
    SH_IB_FAMILY_CREST,        /* eff_acarm122 (6_11) */
    /* Act3 Regulation BY_BUFF items */
    SH_IB_RAINBOW_DRINK,       /* eff_acarm126 */
    SH_IB_SNOW_ROBE,           /* eff_acarm127 */
    SH_IB_FIRST_AID,           /* eff_acarm136 */
    SH_IB_TURBO_GLOVE,         /* eff_acarm132 */
    SH_IB_URSUS_RESP,          /* eff_acarm138 */
    SH_IB_MULTI_SUPP,          /* eff_acarm131 */
    SH_IB_BONE_KNIFE,          /* eff_acarm133 */
    SH_IB_LETHANIA_DRUM,       /* eff_acarm134 */
    SH_IB_POCKET_WATCH,        /* eff_acarm137 */
    SH_IB_MERC_TAG,            /* eff_acarm141 */
    SH_IB_VOLATILE_FLASK,      /* eff_acarm158 */
    SH_IB_RIOT_BATON,          /* eff_acarm144 */
    SH_IB_RIOT_GAS,            /* eff_acarm143 */
    SH_IB_UNYIELD_FIELD,       /* eff_acarm147 */
    SH_IB_KINE_ACCEL,          /* eff_acarm149 */
    SH_IB_KINE_XBOW,           /* eff_acarm150 */
    SH_IB_KINE_SIEGE,          /* eff_acarm151 (149 splash + 150) */
    SH_IB_LEECH_BEAK,          /* eff_acarm152 */
    SH_IB_LEECH_HEART,         /* eff_acarm153 */
    SH_IB_LEECH_SCYTHE,        /* eff_acarm154 (152 + 153 doubled) */
    SH_IB_RIOT_GEAR,           /* eff_acarm145 (143 + 144 + spread) */
    SH_IB_UNYIELD_SYS,         /* eff_acarm148 (059 + 147 + attract) */
    SH_IB_PEGASUS_GLORY,       /* eff_acarm156 */
    SH_IB_COUNT
} ShItemBehavior;

typedef struct ShItemRegEntry {
    const char *item_id;
    const char *effect_id;
    int32_t tier;
    bool is_golden;
    ShItemBehavior behavior;
    /* Stat buff params (directMods + flat stats) */
    double atk_pct;
    double def_pct;
    double hp_pct;
    double aspd;
    double res_flat;
    double redeploy_delta;     /* respawn_time (e.g. -0.3 -> mul 0.7) */
    double sp_recovery_flat;
    double res_ignore_pct;
    double taunt;
    /* Primary behavior params (p1..p5) */
    double p1;
    double p2;
    double p3;
    double p4;
    double p5;
    const char *partner_key;
} ShItemRegEntry;

/* Complete official combat item table:
 * 84 default items (41 combat pairs + 变形同构体 pair) + 26 non-colliding act3 items = 110 entries */
static const ShItemRegEntry k_item_registry[] = {
    /* Tier 1 */
    { "chess_item_1_01_e_a", "eff_acarm041",  1, false, SH_IB_STAT_ONLY,     0.15, 0, 0, 0, 0, 0, 0, 0, 0, 0,0,0,0,0, NULL },
    { "chess_item_1_01_e_b", "eff_acgarm041", 1, true,  SH_IB_STAT_ONLY,     0.25, 0, 0, 0, 0, 0, 0, 0, 0, 0,0,0,0,0, NULL },
    { "chess_item_1_02_e_a", "eff_acarm047",  1, false, SH_IB_STAT_ONLY,     0, 0.20, 0, 0, 0, 0, 0, 0, 0, 0,0,0,0,0, NULL },
    { "chess_item_1_02_e_b", "eff_acgarm047", 1, true,  SH_IB_STAT_ONLY,     0, 0.35, 0, 0, 0, 0, 0, 0, 0, 0,0,0,0,0, NULL },
    { "chess_item_1_05_e_a", "eff_acarm125",  1, false, SH_IB_SOLVENT,       0.40, 0, 0, 0, 0, 0, 0, 0, 0, 60.0,0,0,0,0, NULL },
    { "chess_item_1_05_e_b", "eff_acgarm125", 1, true,  SH_IB_SOLVENT,       0.60, 0, 0, 0, 0, 0, 0, 0, 0, 60.0,0,0,0,0, NULL },
    /* Act3 Tier 1 */
    { "chess_item_1_06_e_a", "eff_acarm126",  1, false, SH_IB_RAINBOW_DRINK, 0, 0, 0, 0, 0, 0, 0, 0, 0, 75.0,0,0,0,0, NULL },
    { "chess_item_1_06_e_b", "eff_acgarm126", 1, true,  SH_IB_RAINBOW_DRINK, 0, 0, 0, 0, 0, 0, 0, 0, 0, 150.0,0,0,0,0, NULL },
    { "chess_item_1_07_e_a", "eff_acarm127",  1, false, SH_IB_SNOW_ROBE,     0, 0, 0.15, 0, 0, 0, 0, 0, 0, -1.0,-1.0,0,0,0, NULL },
    { "chess_item_1_07_e_b", "eff_acgarm127", 1, true,  SH_IB_SNOW_ROBE,     0, 0, 0.25, 0, 0, 0, 0, 0, 0, -1.0,-1.0,0,0,0, NULL },

    /* Tier 2 */
    { "chess_item_2_01_e_a", "eff_acarm056",  2, false, SH_IB_STAT_ONLY,     0, 0, -0.30, 0, 0, -0.30, 0, 0, 0, 0,0,0,0,0, NULL },
    { "chess_item_2_01_e_b", "eff_acgarm056", 2, true,  SH_IB_STAT_ONLY,     0, 0, -0.30, 0, 0, -0.50, 0, 0, 0, 0,0,0,0,0, NULL },
    { "chess_item_2_03_e_a", "eff_acarm045",  2, false, SH_IB_HAMMER_TREMBLE,0.20, 0, 0, 0, 0, 0, 0, 0, 0, 0.10, 2.0, 0,0,0, NULL },
    { "chess_item_2_03_e_b", "eff_acgarm045", 2, true,  SH_IB_HAMMER_TREMBLE,0.35, 0, 0, 0, 0, 0, 0, 0, 0, 0.10, 2.0, 0,0,0, NULL },
    { "chess_item_2_04_e_a", "eff_acarm050",  2, false, SH_IB_STAT_ONLY,     0, 0, 0, 0, 0, 0, 0.15, 0, 0, 0,0,0,0,0, NULL },
    { "chess_item_2_04_e_b", "eff_acgarm050", 2, true,  SH_IB_STAT_ONLY,     0, 0, 0, 0, 0, 0, 0.25, 0, 0, 0,0,0,0,0, NULL },
    /* Act3 Tier 2 */
    { "chess_item_2_09_e_a", "eff_acarm136",  2, false, SH_IB_FIRST_AID,     0, 0, 0, 0, 0, 0, 0, 0, 0, 0.50, 0.35, 0,0,0, NULL },
    { "chess_item_2_09_e_b", "eff_acgarm136", 2, true,  SH_IB_FIRST_AID,     0, 0, 0, 0, 0, 0, 0, 0, 0, 0.50, 0.50, 0,0,0, NULL },
    { "chess_item_2_10_e_a", "eff_acarm132",  2, false, SH_IB_TURBO_GLOVE,   0, 0, 0, 0, 0, 0, 0, 0, 0, 2.0, 20.0, 0,0,0, NULL },
    { "chess_item_2_10_e_b", "eff_acgarm132", 2, true,  SH_IB_TURBO_GLOVE,   0, 0, 0, 0, 0, 0, 0, 0, 0, 3.0, 20.0, 0,0,0, NULL },

    /* Tier 3 */
    { "chess_item_3_01_e_a", "eff_acarm121",  3, false, SH_IB_SIRA_SUIT,     0, 0, 0, 15.0, 0, 0, 0, 0, 0, 10.0, 0,0,0,0, NULL },
    { "chess_item_3_01_e_b", "eff_acgarm121", 3, true,  SH_IB_SIRA_SUIT,     0, 0, 0, 25.0, 0, 0, 0, 0, 0, 15.0, 0,0,0,0, NULL },
    { "chess_item_3_02_e_a", "eff_acarm063",  3, false, SH_IB_SNIPER_SCOPE,  0, 0, 0, 0, 0, 0, 0, 0, 0, 3.0, 1.30, 0,0,0, NULL },
    { "chess_item_3_02_e_b", "eff_acgarm063", 3, true,  SH_IB_SNIPER_SCOPE,  0, 0, 0, 0, 0, 0, 0, 0, 0, 3.0, 1.50, 0,0,0, NULL },
    { "chess_item_3_03_e_a", "eff_acarm053",  3, false, SH_IB_STAT_ONLY,     0, 0, 0, 0, 0, 0, 0, 0.25, 0, 0,0,0,0,0, NULL },
    { "chess_item_3_03_e_b", "eff_acgarm053", 3, true,  SH_IB_STAT_ONLY,     0, 0, 0, 0, 0, 0, 0, 0.45, 0, 0,0,0,0,0, NULL },
    { "chess_item_3_04_e_a", "eff_acarm040",  3, false, SH_IB_YAN_DAGGER,    0, 0, 0, 0, 0, 0, 0, 0, 0, 0.05, 10.0, 1.0, 0,0, NULL },
    { "chess_item_3_04_e_b", "eff_acgarm040", 3, true,  SH_IB_YAN_DAGGER,    0, 0, 0, 0, 0, 0, 0, 0, 0, 0.08, 10.0, 1.0, 0,0, NULL },
    { "chess_item_3_05_e_a", "eff_acarm051",  3, false, SH_IB_SWIFT_RATION,  0, 0, 0, 0, 0, 0, 0, 0, 0, 3.0, 0,0,0,0, NULL },
    { "chess_item_3_05_e_b", "eff_acgarm051", 3, true,  SH_IB_SWIFT_RATION,  0, 0, 0, 0, 0, 0, 0, 0, 0, 6.0, 0,0,0,0, NULL },
    { "chess_item_3_06_e_a", "eff_acarm049",  3, false, SH_IB_GOLIATH_HELM,  0, 0, 0, 0, 0, 0, 0, 0, 0, 0.25, 0.15, 0,0,0, NULL },
    { "chess_item_3_06_e_b", "eff_acgarm049", 3, true,  SH_IB_GOLIATH_HELM,  0, 0, 0, 0, 0, 0, 0, 0, 0, 0.45, 0.25, 0,0,0, NULL },
    { "chess_item_3_07_e_a", "eff_acarm046",  3, false, SH_IB_STAT_ONLY,     0.40, 0, 0, -10.0, 0, 0, 0, 0, 0, 0,0,0,0,0, NULL },
    { "chess_item_3_07_e_b", "eff_acgarm046", 3, true,  SH_IB_STAT_ONLY,     0.60, 0, 0, -10.0, 0, 0, 0, 0, 0, 0,0,0,0,0, NULL },
    { "chess_item_3_08_e_a", "eff_acarm048",  3, false, SH_IB_ARCANE_CIRCLE, 0, 0, 0, 0, 20.0, 0, 0, 0, 0, 5.0, 0,0,0,0, NULL },
    { "chess_item_3_08_e_b", "eff_acgarm048", 3, true,  SH_IB_ARCANE_CIRCLE, 0, 0, 0, 0, 30.0, 0, 0, 0, 0, 5.0, 0,0,0,0, NULL },
    { "chess_item_3_09_e_a", "eff_acarm043",  3, false, SH_IB_HAMMER_UNDYING,0.25, 0, 0, 0, 0, 0, 0, 0, 0, 8.0, 0,0,0,0, NULL },
    { "chess_item_3_09_e_b", "eff_acgarm043", 3, true,  SH_IB_HAMMER_UNDYING,0.45, 0, 0, 0, 0, 0, 0, 0, 0, 8.0, 0,0,0,0, NULL },
    { "chess_item_3_10_e_a", "eff_acarm044",  3, false, SH_IB_HAMMER_ASPD,   0.25, 0, 0, 0, 0, 0, 0, 0, 0, 30.0, 0,0,0,0, NULL },
    { "chess_item_3_10_e_b", "eff_acgarm044", 3, true,  SH_IB_HAMMER_ASPD,   0.45, 0, 0, 0, 0, 0, 0, 0, 0, 30.0, 0,0,0,0, NULL },
    { "chess_item_3_11_e_a", "eff_acarm064",  3, false, SH_IB_RAID_GRENADE,  0, 0, 0, 0, 0, 0, 0, 0, 0, 10.0, 2.0, 0,0,0, NULL },
    { "chess_item_3_11_e_b", "eff_acgarm064", 3, true,  SH_IB_RAID_GRENADE,  0, 0, 0, 0, 0, 0, 0, 0, 0, 15.0, 2.0, 0,0,0, NULL },
    /* Act3 Tier 3 */
    { "chess_item_3_13_e_a", "eff_acarm131",  3, false, SH_IB_MULTI_SUPP,    0, 0, 0, 0, 0, 0, 0, 0, 0, 1.0, 12.0, 0,0,0, NULL },
    { "chess_item_3_13_e_b", "eff_acgarm131", 3, true,  SH_IB_MULTI_SUPP,    0, 0, 0, 0, 0, 0, 0, 0, 0, 2.0, 24.0, 0,0,0, NULL },
    { "chess_item_3_14_e_a", "eff_acarm133",  3, false, SH_IB_BONE_KNIFE,    0, 0, 0, 0, 0, 0, 0, 0, 0, 0.25, 1.0, 0,0,0, NULL },
    { "chess_item_3_14_e_b", "eff_acgarm133", 3, true,  SH_IB_BONE_KNIFE,    0, 0, 0, 0, 0, 0, 0, 0, 0, 0.25, 2.0, 0,0,0, NULL },
    { "chess_item_3_16_e_a", "eff_acarm146",  3, false, SH_IB_SMELLING_SALTS,0, 0, 0, 0, 0, 0, 0, 0, 0, 0.0, 0,0,0,0, NULL },
    { "chess_item_3_16_e_b", "eff_acgarm146", 3, true,  SH_IB_SMELLING_SALTS,0, 0, 0, 0, 0, 0, 0, 0, 0, 0.0, 0,0,0,0, NULL },

    /* Tier 4 */
    { "chess_item_4_02_e_a", "eff_acarm054",  4, false, SH_IB_STAT_ONLY,     0, 0, 0.40, 0, 0, 0, 0, 0, 1.0, 0,0,0,0,0, NULL },
    { "chess_item_4_02_e_b", "eff_acgarm054", 4, true,  SH_IB_STAT_ONLY,     0, 0, 0.60, 0, 0, 0, 0, 0, 1.0, 0,0,0,0,0, NULL },
    { "chess_item_4_03_e_a", "eff_acarm052",  4, false, SH_IB_FINITE_ACCEL,  0, 0, 0, 0, 0, 0, 0, 0, 0, 1.0, 60.0, 0,0,0, NULL },
    { "chess_item_4_03_e_b", "eff_acgarm052", 4, true,  SH_IB_FINITE_ACCEL,  0, 0, 0, 0, 0, 0, 0, 0, 0, 2.0, 60.0, 0,0,0, NULL },
    { "chess_item_4_04_e_a", "eff_acarm055",  4, false, SH_IB_CAMO_SUIT,     0, 0, 0, 0, 0, 0, 0, 0, 0, 15.0, 0,0,0,0, NULL },
    { "chess_item_4_04_e_b", "eff_acgarm055", 4, true,  SH_IB_CAMO_SUIT,     0, 0, 0, 0, 0, 0, 0, 0, 0, 25.0, 0,0,0,0, NULL },
    { "chess_item_4_05_e_a", "eff_acarm060",  4, false, SH_IB_RIOT_SHIELD,   0, 0, 0, 0, 0, 0, 0, 0, 0, 0.60, 0,0,0,0, NULL },
    { "chess_item_4_05_e_b", "eff_acgarm060", 4, true,  SH_IB_RIOT_SHIELD,   0, 0, 0, 0, 0, 0, 0, 0, 0, 0.30, 0,0,0,0, NULL },
    { "chess_item_4_06_e_a", "eff_acarm065",  4, false, SH_IB_DORMANT_SPAWN, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0.02, 0,0,0,0, NULL },
    { "chess_item_4_06_e_b", "eff_acgarm065", 4, true,  SH_IB_DORMANT_SPAWN, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0.04, 0,0,0,0, NULL },
    { "chess_item_4_07_e_a", "eff_acarm119",  4, false, SH_IB_KAZ_BANNER,    0, 0, 0, 0, 0, 0, 0, 0, 0, 1.35, 15.0, 0.5, -0.04, 0, NULL },
    { "chess_item_4_07_e_b", "eff_acgarm119", 4, true,  SH_IB_KAZ_BANNER,    0, 0, 0, 0, 0, 0, 0, 0, 0, 1.60, 15.0, 0.5, -0.07, 0, NULL },
    { "chess_item_4_08_e_a", "eff_acarm057",  4, false, SH_IB_LAT_CLIP,      0, 0, 0, 0, 0, 0, 0, 0, 0, 0.50, 0.40, 3.0, 0,0, NULL },
    { "chess_item_4_08_e_b", "eff_acgarm057", 4, true,  SH_IB_LAT_CLIP,      0, 0, 0, 0, 0, 0, 0, 0, 0, 0.60, 0.60, 3.0, 0,0, NULL },
    { "chess_item_4_09_e_a", "eff_acarm042",  4, false, SH_IB_HAMMER_BURN,   0.30, 0, 0, 0, 0, 0, 0, 0, 0, 0.10, 0,0,0,0, NULL },
    { "chess_item_4_09_e_b", "eff_acgarm042", 4, true,  SH_IB_HAMMER_BURN,   0.50, 0, 0, 0, 0, 0, 0, 0, 0, 0.10, 0,0,0,0, NULL },
    { "chess_item_4_10_e_a", "eff_acarm059",  4, false, SH_IB_SMELLING_SALTS,0, 0, 0, 0, 0, 0, 0, 0, 0, 0.70, 0,0,0,0, NULL },
    { "chess_item_4_10_e_b", "eff_acgarm059", 4, true,  SH_IB_SMELLING_SALTS,0, 0, 0, 0, 0, 0, 0, 0, 0, 0.40, 0,0,0,0, NULL },
    { "chess_item_4_11_e_a", "eff_acarm061",  4, false, SH_IB_SHIELD_DRONE,  0, 0, 0, 0, 0, 0, 0, 0, 0, 0.10, 1.0, 0,0,0, NULL },
    { "chess_item_4_11_e_b", "eff_acgarm061", 4, true,  SH_IB_SHIELD_DRONE,  0, 0, 0, 0, 0, 0, 0, 0, 0, 0.15, 1.0, 0,0,0, NULL },
    { "chess_item_4_12_e_a", "eff_acarm068",  4, false, SH_IB_M3_COCOON,     0, 0, 0, 0, 0, 0, 0, 0, 0, 1.0, 0,0,0,0, NULL },
    { "chess_item_4_12_e_b", "eff_acgarm068", 4, true,  SH_IB_M3_COCOON,     0, 0, 0, 0, 0, 0, 0, 0, 0, 2.0, 0,0,0,0, NULL },
    /* Act3 Tier 4 */
    { "chess_item_4_13_e_a", "eff_acarm150",  4, false, SH_IB_KINE_XBOW,     0, 0, 0, 0, 0, 0, 0, 0, 0, 0.30, 1.30, 0,0,0, NULL },
    { "chess_item_4_13_e_b", "eff_acgarm150", 4, true,  SH_IB_KINE_XBOW,     0, 0, 0, 0, 0, 0, 0, 0, 0, 0.30, 1.30, 0,0,0, NULL },
    { "chess_item_4_14_e_a", "eff_acarm152",  4, false, SH_IB_LEECH_BEAK,    0, 0, 0, 0, 0, 0, 0, 0, 0, 0.05, 0,0,0,0, NULL },
    { "chess_item_4_14_e_b", "eff_acgarm152", 4, true,  SH_IB_LEECH_BEAK,    0, 0, 0, 0, 0, 0, 0, 0, 0, 0.05, 0,0,0,0, NULL },

    /* Tier 5 */
    { "chess_item_5_01_e_a", "eff_acarm058",  5, false, SH_IB_TEAR_GAS,      0, 0, 0, 0, 0, 0, 0, 0, 0, 0.03, 0,0,0,0, NULL },
    { "chess_item_5_01_e_b", "eff_acgarm058", 5, true,  SH_IB_TEAR_GAS,      0, 0, 0, 0, 0, 0, 0, 0, 0, 0.05, 0,0,0,0, NULL },
    { "chess_item_5_02_e_a", "eff_acarm062",  5, false, SH_IB_KJERAG_ICE,    0, 0, 0, 0, 0, 0, 0, 0, 0, 0.12, 1.5, 0,0,0, NULL },
    { "chess_item_5_02_e_b", "eff_acgarm062", 5, true,  SH_IB_KJERAG_ICE,    0, 0, 0, 0, 0, 0, 0, 0, 0, 0.20, 1.5, 0,0,0, NULL },
    { "chess_item_5_03_e_a", "eff_acarm067",  5, false, SH_IB_DUAL_ARM,      0.30, 0, 0, 0, 0, 0, 0, 0, 0, 0,0,0,0,0, NULL },
    { "chess_item_5_03_e_b", "eff_acgarm067", 5, true,  SH_IB_DUAL_ARM,      0.50, 0, 0, 0, 0, 0, 0, 0, 0, 0,0,0,0,0, NULL },
    { "chess_item_5_09_e_a", "eff_acarm118",  5, false, SH_IB_PEGASUS_HELM,  0, 0, 0.50, 0, 0, 0, 0, 0, 0, 0.08, 0,0,0,0, "chess_item_6_01_e" },
    { "chess_item_5_09_e_b", "eff_acgarm118", 5, true,  SH_IB_PEGASUS_HELM,  0, 0, 0.75, 0, 0, 0, 0, 0, 0, 0.08, 0,0,0,0, "chess_item_6_01_e" },
    /* Act3 Tier 5 */
    { "chess_item_5_10_e_a", "eff_acarm158",  5, false, SH_IB_VOLATILE_FLASK,0, 0, 0, 0, 0, 0, 0, 0, 0, 1.30, 0,0,0,0, NULL },
    { "chess_item_5_10_e_b", "eff_acgarm158", 5, true,  SH_IB_VOLATILE_FLASK,0, 0, 0, 0, 0, 0, 0, 0, 0, 1.50, 0,0,0,0, NULL },
    { "chess_item_5_11_e_a", "eff_acarm147",  5, false, SH_IB_UNYIELD_FIELD, 0, 0, 0, 0, 0, 0, 0, 0, 0, 2.0, 0.20, 0.20, 0,0, NULL },
    { "chess_item_5_11_e_b", "eff_acgarm147", 5, true,  SH_IB_UNYIELD_FIELD, 0, 0, 0, 0, 0, 0, 0, 0, 0, 2.0, 0.20, 0.20, 0,0, NULL },
    { "chess_item_5_12_e_a", "eff_acarm143",  5, false, SH_IB_RIOT_GAS,      0, 0, 0, 0, 0, 0, 0, 0, 0, 1.0, 0,0,0,0, NULL },
    { "chess_item_5_12_e_b", "eff_acgarm143", 5, true,  SH_IB_RIOT_GAS,      0, 0, 0, 0, 0, 0, 0, 0, 0, 1.0, 0,0,0,0, NULL },

    /* Tier 6 */
    { "chess_item_6_01_e_a", "eff_acarm117",  6, false, SH_IB_PEGASUS_LANCE, 0.40, 0, 0, 0, 0, 0, 0, 0, 0, 0.30, 0,0,0,0, "chess_item_5_09_e" },
    { "chess_item_6_01_e_b", "eff_acgarm117", 6, true,  SH_IB_PEGASUS_LANCE, 0.60, 0, 0, 0, 0, 0, 0, 0, 0, 0.30, 0,0,0,0, "chess_item_5_09_e" },
    { "chess_item_6_02_e_a", "eff_acarm076",  6, false, SH_IB_GUN_KNIGHT,    0.40, 0, 0, 0, 0, 0, 0, 0, 0, 0.35, 1.50, 3.00, 0,0, "chess_item_4_08_e" },
    { "chess_item_6_02_e_b", "eff_acgarm076", 6, true,  SH_IB_GUN_KNIGHT,    0.60, 0, 0, 0, 0, 0, 0, 0, 0, 0.35, 1.50, 3.00, 0,0, "chess_item_4_08_e" },
    { "chess_item_6_03_e_a", "eff_acarm077",  6, false, SH_IB_YAN_CAULDRON,  0, 0, 0.45, 0, 0, 0, 0, 0, 0, 25.0, 3.0, 0,0,0, "chess_item_3_04_e" },
    { "chess_item_6_03_e_b", "eff_acgarm077", 6, true,  SH_IB_YAN_CAULDRON,  0, 0, 0.70, 0, 0, 0, 0, 0, 0, 25.0, 3.0, 0,0,0, "chess_item_3_04_e" },
    { "chess_item_6_04_e_a", "eff_acarm078",  6, false, SH_IB_SEA_TRENCH,    0, 0, 0, 0, 0, 0, 0, 0, 0, 180.0, 0.50, 0.50, 0,0, "chess_item_3_07_e" },
    { "chess_item_6_04_e_b", "eff_acgarm078", 6, true,  SH_IB_SEA_TRENCH,    0, 0, 0, 0, 0, 0, 0, 0, 0, 300.0, 0.50, 0.50, 0,0, "chess_item_3_07_e" },
    { "chess_item_6_05_e_a", "eff_acarm079",  6, false, SH_IB_STEAM_HEART,   0, 0, 0, 35.0, 0, 0, 0, 0, 0, 0.10, 8.0, 30.0, 0.10, 2.0, NULL },
    { "chess_item_6_05_e_b", "eff_acgarm079", 6, true,  SH_IB_STEAM_HEART,   0, 0, 0, 55.0, 0, 0, 0, 0, 0, 0.10, 8.0, 30.0, 0.10, 2.0, NULL },
    { "chess_item_6_06_e_a", "eff_acarm102",  6, false, SH_IB_KJERAG_TEARS,  0, 0, 0, 0, 30.0, 0, 0, 0, 0, 1.0, 0.30, 1.00, 0,0, "chess_item_5_02_e" },
    { "chess_item_6_06_e_b", "eff_acgarm102", 6, true,  SH_IB_KJERAG_TEARS,  0, 0, 0, 0, 50.0, 0, 0, 0, 0, 1.0, 0.30, 1.00, 0,0, "chess_item_5_02_e" },
    { "chess_item_6_07_e_a", "eff_acarm103",  6, false, SH_IB_SAND_COMPASS,  0, 0, 0, 0, 0, 0, 0, 0, 0, 30.0, 30.0, 3.0, 0,0, "chess_item_2_04_e" },
    { "chess_item_6_07_e_b", "eff_acgarm103", 6, true,  SH_IB_SAND_COMPASS,  0, 0, 0, 0, 0, 0, 0, 0, 0, 50.0, 30.0, 3.0, 0,0, "chess_item_2_04_e" },
    { "chess_item_6_09_e_a", "eff_acarm073",  6, false, SH_IB_BOND_EMBLEM,   0, 0, 0, 0, 0, 0, 0, 0, 0, 0,0,0,0,0, NULL },
    { "chess_item_6_09_e_b", "eff_acgarm073", 6, true,  SH_IB_BOND_EMBLEM,   0, 0, 0, 0, 0, 0, 0, 0, 0, 0,0,0,0,0, NULL },
    { "chess_item_6_10_e_a", "eff_acarm120",  6, false, SH_IB_KNIGHT_VOW,    0, 0, 0, 0, 0, -0.40, 0, 0, 0, 20.0, 1.0, 0.65, 0.65, 0, "chess_item_4_07_e" },
    { "chess_item_6_10_e_b", "eff_acgarm120", 6, true,  SH_IB_KNIGHT_VOW,    0, 0, 0, 0, 0, -0.60, 0, 0, 0, 20.0, 1.0, 0.65, 0.65, 0, "chess_item_4_07_e" },
    { "chess_item_6_11_e_a", "eff_acarm122",  6, false, SH_IB_FAMILY_CREST,  0, 0, 0, 0, 0, 0, 0.20, 0, 0, 0.02, 1.0, 8.0, 0,0, "chess_item_3_01_e" },
    { "chess_item_6_11_e_b", "eff_acgarm122", 6, true,  SH_IB_FAMILY_CREST,  0, 0, 0, 0, 0, 0, 0.35, 0, 0, 0.02, 1.0, 8.0, 0,0, "chess_item_3_01_e" },
    /* Act3 Tier 6 */
    { "chess_item_6_12_e_a", "eff_acarm156",  6, false, SH_IB_PEGASUS_GLORY, 0.50, 0, 0.60, 0, 0, 0, 0, 0, 0, 0.30, 0.08, 0,0,0, NULL },
    { "chess_item_6_12_e_b", "eff_acgarm156", 6, true,  SH_IB_PEGASUS_GLORY, 0.50, 0, 0.60, 0, 0, 0, 0, 0, 0, 0.30, 0.08, 0,0,0, NULL },
};

/* Additional act3 effect-keyed items whose chess_item_* IDs overlap with act2 */
static const ShItemRegEntry k_item_effect_extra[] = {
    { "act3:eff_acarm138_a", "eff_acarm138",  3, false, SH_IB_URSUS_RESP,     0, 0, 0, 0, 0, 0, 0, 0, 0, 1.0, 0.20, 2.0, 0,0, NULL },
    { "act3:eff_acarm138_b", "eff_acgarm138", 3, true,  SH_IB_URSUS_RESP,     0, 0, 0, 0, 0, 0, 0, 0, 0, 1.0, 0.30, 3.0, 0,0, NULL },
    { "act3:eff_acarm134_a", "eff_acarm134",  4, false, SH_IB_LETHANIA_DRUM,  0, 0, 0, 0, 0, 0, 0, 0, 0, 2.0, 0,0,0,0, NULL },
    { "act3:eff_acarm134_b", "eff_acgarm134", 4, true,  SH_IB_LETHANIA_DRUM,  0, 0, 0, 0, 0, 0, 0, 0, 0, 4.0, 0,0,0,0, NULL },
    { "act3:eff_acarm137_a", "eff_acarm137",  4, false, SH_IB_POCKET_WATCH,   0, 0, 0, 0, 0, 0, 0, 0, 0, 0.80, 3.0, -0.25, 0,0, NULL },
    { "act3:eff_acarm137_b", "eff_acgarm137", 4, true,  SH_IB_POCKET_WATCH,   0, 0, 0, 0, 0, 0, 0, 0, 0, 0.60, 3.0, -0.25, 0,0, NULL },
    { "act3:eff_acarm144_a", "eff_acarm144",  4, false, SH_IB_RIOT_BATON,     0, 0, 0, 0, 0, 0, 0, 0, 0, 1.30, 0,0,0,0, NULL },
    { "act3:eff_acarm144_b", "eff_acgarm144", 4, true,  SH_IB_RIOT_BATON,     0, 0, 0, 0, 0, 0, 0, 0, 0, 1.30, 0,0,0,0, NULL },
    { "act3:eff_acarm140_a", "eff_acarm140",  5, false, SH_IB_HAMMER_PALSY,   0.30, 0, 0, 0, 0, 0, 0, 0, 0, 0.05, 0.30, 0.30, 0,0, NULL },
    { "act3:eff_acarm140_b", "eff_acgarm140", 5, true,  SH_IB_HAMMER_PALSY,   0.50, 0, 0, 0, 0, 0, 0, 0, 0, 0.05, 0.30, 0.30, 0,0, NULL },
    { "act3:eff_acarm141_a", "eff_acarm141",  5, false, SH_IB_MERC_TAG,       0, 0, 0, 0, 0, 0, 0, 0, 0, 0.06, 0.06, 8.0, 0,0, NULL },
    { "act3:eff_acarm141_b", "eff_acgarm141", 5, true,  SH_IB_MERC_TAG,       0, 0, 0, 0, 0, 0, 0, 0, 0, 0.12, 0.12, 8.0, 0,0, NULL },
    { "act3:eff_acarm145_a", "eff_acarm145",  6, false, SH_IB_RIOT_GEAR,      0, 0, 0, 0, 0, 0, 0, 0, 0, 1.0, 1.30, 0.50, 3.0, 0, NULL },
    { "act3:eff_acarm145_b", "eff_acgarm145", 6, true,  SH_IB_RIOT_GEAR,      0, 0, 0, 0, 0, 0, 0, 0, 0, 1.0, 1.30, 0.50, 3.0, 0, NULL },
    { "act3:eff_acarm148_a", "eff_acarm148",  6, false, SH_IB_UNYIELD_SYS,    0, 0, 0, 0, 0, 0, 0, 0, 0, 2.0, 0.20, 0.20, 3.0, 1.5, NULL },
    { "act3:eff_acarm148_b", "eff_acgarm148", 6, true,  SH_IB_UNYIELD_SYS,    0, 0, 0, 0, 0, 0, 0, 0, 0, 2.0, 0.20, 0.20, 3.0, 1.5, NULL },
    { "act3:eff_acarm149_a", "eff_acarm149",  6, false, SH_IB_KINE_ACCEL,     0, 0, 0, 0, 0, 0, 0, 0, 0, 2.0, 60.0, 0,0,0, NULL },
    { "act3:eff_acarm149_b", "eff_acgarm149", 6, true,  SH_IB_KINE_ACCEL,     0, 0, 0, 0, 0, 0, 0, 0, 0, 2.0, 60.0, 0,0,0, NULL },
    { "act3:eff_acarm151_a", "eff_acarm151",  6, false, SH_IB_KINE_SIEGE,     0, 0, 0, 0, 0, 0, 0, 0, 0, 2.0, 60.0, 0.30, 1.0, 1.5, NULL },
    { "act3:eff_acarm151_b", "eff_acgarm151", 6, true,  SH_IB_KINE_SIEGE,     0, 0, 0, 0, 0, 0, 0, 0, 0, 2.0, 60.0, 0.30, 1.0, 1.5, NULL },
    { "act3:eff_acarm153_a", "eff_acarm153",  6, false, SH_IB_LEECH_HEART,    0, 0, 0, 0, 0, 0, 0, 0, 0, 0.30, 30.0, 0.01, 0,0, NULL },
    { "act3:eff_acarm153_b", "eff_acgarm153", 6, true,  SH_IB_LEECH_HEART,    0, 0, 0, 0, 0, 0, 0, 0, 0, 0.30, 30.0, 0.01, 0,0, NULL },
    { "act3:eff_acarm154_a", "eff_acarm154",  6, false, SH_IB_LEECH_SCYTHE,   0, 0, 0, 0, 0, 0, 0, 0, 0, 0.05, 0.30, 30.0, 0.01, 0, NULL },
    { "act3:eff_acarm154_b", "eff_acgarm154", 6, true,  SH_IB_LEECH_SCYTHE,   0, 0, 0, 0, 0, 0, 0, 0, 0, 0.05, 0.30, 30.0, 0.01, 0, NULL },
    { "act3:eff_acarm155_a", "eff_acarm155",  6, false, SH_IB_ULTIMATE_HAMMER,0, 0, 0, 0, 0, 0, 0, 0, 0, 0.10, 8.0, 30.0, 0.20, 0.05, NULL },
    { "act3:eff_acarm155_b", "eff_acgarm155", 6, true,  SH_IB_ULTIMATE_HAMMER,0, 0, 0, 0, 0, 0, 0, 0, 0, 0.10, 8.0, 30.0, 0.20, 0.05, NULL },
};

static const int32_t k_item_registry_count = (int32_t)(sizeof(k_item_registry) / sizeof(k_item_registry[0]));
static const int32_t k_item_extra_count = (int32_t)(sizeof(k_item_effect_extra) / sizeof(k_item_effect_extra[0]));

/* Binary search on sorted k_item_registry[] + effect_id fallback */
static const ShItemRegEntry *find_item_entry(const ShDataStore *ds, const char *id_or_eff) {
    if (!id_or_eff || !*id_or_eff) return NULL;
    /* If ds is present and has an explicit effect_id, check effect_id match first for version portability */
    if (ds) {
        int32_t di = sh_data_find_item(ds, id_or_eff);
        if (di >= 0 && ds->items[di].effect_id[0] != '\0') {
            const char *eff = ds->items[di].effect_id;
            for (int32_t i = 0; i < k_item_registry_count; i++) {
                if (strcmp(k_item_registry[i].effect_id, eff) == 0) return &k_item_registry[i];
            }
            for (int32_t i = 0; i < k_item_extra_count; i++) {
                if (strcmp(k_item_effect_extra[i].effect_id, eff) == 0) return &k_item_effect_extra[i];
            }
        }
    }
    /* Binary search k_item_registry by item_id */
    int32_t lo = 0, hi = k_item_registry_count - 1;
    while (lo <= hi) {
        int32_t mid = lo + (hi - lo) / 2;
        int cmp = strcmp(k_item_registry[mid].item_id, id_or_eff);
        if (cmp == 0) return &k_item_registry[mid];
        if (cmp < 0) lo = mid + 1;
        else hi = mid - 1;
    }
    /* Fallback: match by effect_id directly */
    for (int32_t i = 0; i < k_item_registry_count; i++) {
        if (strcmp(k_item_registry[i].effect_id, id_or_eff) == 0) return &k_item_registry[i];
    }
    for (int32_t i = 0; i < k_item_extra_count; i++) {
        if (strcmp(k_item_effect_extra[i].item_id, id_or_eff) == 0 ||
            strcmp(k_item_effect_extra[i].effect_id, id_or_eff) == 0) {
            return &k_item_effect_extra[i];
        }
    }
    return NULL;
}

int32_t sh_items_full_registered_count(void) {
    return k_item_registry_count + k_item_extra_count;
}

int32_t sh_items_full_effect_handler_count(void) {
    return (int32_t)SH_IB_COUNT - 1;
}

bool sh_items_full_has_handler(const char *item_id) {
    return find_item_entry(NULL, item_id) != NULL;
}

bool sh_csys_carries_item(const ShCombatSystemsCtx *ctx, int32_t unit_slot, const char *base_key) {
    if (!ctx || !base_key || !*base_key || unit_slot < 0 || unit_slot >= SH_MAX_UNITS) return false;
    char norm[SH_CSYS_ID_LEN];
    strip_ab_suffix(base_key, norm, sizeof(norm));
    const ShCsysUnitRuntime *ur = &ctx->units[unit_slot];
    for (int32_t i = 0; i < ur->item_count; i++) {
        char k[SH_CSYS_ID_LEN];
        strip_ab_suffix(ur->item_ids[i], k, sizeof(k));
        if (strcmp(k, norm) == 0) return true;
    }
    for (int32_t i = 0; i < ctx->grant_count; i++) {
        const ShItemGrantRuntime *g = &ctx->grants[i];
        if (g->active && g->lent && g->unit_slot == unit_slot && strcmp(g->base_key, norm) == 0) {
            return true;
        }
    }
    return false;
}

/* ---- Shared Hammer Runtime (own copies + Steam Heart / Ultimate Hammer) ---- */

static uint32_t hammer_bit_of_behavior(ShItemBehavior ib) {
    switch (ib) {
        case SH_IB_HAMMER_BURN:    return UINT32_C(1) << SH_HAM_BURN;
        case SH_IB_HAMMER_UNDYING: return UINT32_C(1) << SH_HAM_UNDYING;
        case SH_IB_HAMMER_ASPD:    return UINT32_C(1) << SH_HAM_ASPD;
        case SH_IB_HAMMER_TREMBLE: return UINT32_C(1) << SH_HAM_TREMBLE;
        case SH_IB_HAMMER_PALSY:   return UINT32_C(1) << SH_HAM_PALSY;
        default:                   return 0u;
    }
}

static uint32_t field_hammers_mask(ShBattle *b, ShCombatSystemsCtx *ctx, int32_t pidx) {
    if (!valid_player(b, pidx)) return 0u;
    ShPlayerCombatRuntime *pr = &ctx->players[pidx];
    if (!b->started || b->time - pr->field_hammer_at >= 0.5 - SH_CSYS_EPS || pr->field_hammer_at < -1e8) {
        if (b->started) pr->field_hammer_at = b->time;
        uint32_t mask = 0u;
        for (int32_t i = 0; i < b->ally_count; i++) {
            int32_t s = b->ally_slots[i];
            if (!valid_slot(b, s) || b->units[s].player_idx != pidx) continue;
            const ShUnit *u = &b->units[s];
            bool on = unit_on_field(u) || (!b->started && u->alive && !u->removed && !u->hidden);
            if (!unit_is_op(u) || !on) continue;
            const ShCsysUnitRuntime *ur = &ctx->units[s];
            for (int32_t t = 0; t < SH_HAM_COUNT; t++) {
                if (ur->hammer_own[t] > 0) mask |= (UINT32_C(1) << (unsigned int)t);
            }
        }
        pr->field_hammer_mask = mask;
        ctx->steam_cache_rebuilds++;
    }
    return pr->field_hammer_mask;
}

static int32_t hammer_effective_mul(ShBattle *b, ShCombatSystemsCtx *ctx, int32_t slot, ShHammerType type) {
    if (!valid_slot(b, slot)) return 0;
    const ShCsysUnitRuntime *ur = &ctx->units[slot];
    int32_t own = ur->hammer_own[type];
    if (ur->hammer_steam <= 0) return own;
    int32_t pidx = b->units[slot].player_idx;
    bool on_field_has = (field_hammers_mask(b, ctx, pidx) & (UINT32_C(1) << (unsigned int)type)) != 0u;
    if (ur->hammer_regulation) {
        return own > 0 ? own : (on_field_has ? 1 : 0);
    }
    int32_t steam = (sh_csys_is_bond_member(ctx, slot, SH_FBOND_VICTORIA) && on_field_has) ? 1 : 0;
    return own + steam;
}

static void hammer_refresh_unit(ShBattle *b, ShCombatSystemsCtx *ctx, int32_t slot) {
    if (!valid_slot(b, slot)) return;
    ShUnit *u = &b->units[slot];
    ShCsysUnitRuntime *ur = &ctx->units[slot];
    int32_t m_aspd = hammer_effective_mul(b, ctx, slot, SH_HAM_ASPD);
    double aspd_v = (m_aspd > 0) ? ((ur->hammer_aspd_val > 0.0 ? ur->hammer_aspd_val : 30.0) * (double)m_aspd) : 0.0;
    double atk_v = 0.0;
    if (ur->hammer_regulation && ur->hammer_steam > 0 && unit_on_field(u) && ur->hammer_atk_per_hammer > 0.0) {
        uint32_t mask = field_hammers_mask(b, ctx, u->player_idx);
        int32_t distinct = 0;
        for (int32_t t = 0; t < SH_HAM_COUNT; t++) if (mask & (UINT32_C(1) << (unsigned int)t)) distinct++;
        atk_v = ur->hammer_atk_per_hammer * (double)distinct * (double)ur->hammer_steam;
    }
    if (fabs(aspd_v - ur->hammer_aspd_cur) <= SH_CSYS_EPS && fabs(atk_v - ur->hammer_atk_cur) <= SH_CSYS_EPS) return;
    ur->hammer_aspd_cur = aspd_v;
    ur->hammer_atk_cur = atk_v;
    uint32_t kh = key_hash_fmt("item:hammer:aspd", u->id, 0);
    if (aspd_v != 0.0 || atk_v != 0.0) {
        ShBuff bf;
        buff_init(&bf, kh, INFINITY, SH_REFRESH_REPLACE, true);
        if (aspd_v != 0.0) buff_set_add(&bf, SH_ADD_ASPD, aspd_v);
        if (atk_v != 0.0) buff_set_add(&bf, SH_ADD_ATK_PCT, atk_v);
        add_passive_buff(b, u, kh, &bf);
    } else {
        remove_buff_by_key(b, u, kh);
    }
}

/* ---- Global Item Hooks (undying held prio -99, hammer lock prio -100, flat reduce -10, weakness +5, etc.) ---- */

static void on_items_undying_held(ShBattle *b, ShHookCtx *hctx, void *user_ctx) {
    ShCombatSystemsCtx *ctx = (ShCombatSystemsCtx *)user_ctx;
    int32_t slot = hctx->unit_slot >= 0 ? hctx->unit_slot : hctx->target_slot;
    if (!valid_slot(b, slot) || hctx->prevented) return;
    if (sh_csys_holds_undying(b, ctx, slot)) {
        hctx->prevented = true;
        log_fatal(ctx, SH_CSYS_FATAL_UNDYING_HELD);
        ctx->items_triggered++;
    }
}

static void on_items_fatal_knight_vow(ShBattle *b, ShHookCtx *hctx, void *user_ctx) {
    ShCombatSystemsCtx *ctx = (ShCombatSystemsCtx *)user_ctx;
    int32_t slot = hctx->unit_slot >= 0 ? hctx->unit_slot : hctx->target_slot;
    if (!valid_slot(b, slot) || hctx->prevented) return;
    for (int32_t i = 0; i < ctx->grant_count; i++) {
        ShItemGrantRuntime *g = &ctx->grants[i];
        if (!g->active || g->unit_slot != slot) continue;
        const ShItemRegEntry *e = find_item_entry(ctx->ds, g->item_id);
        if (!e || e->behavior != SH_IB_KNIGHT_VOW || !g->flag_combo) continue;
        hctx->prevented = true;
        g->flag_doomed = true;
        log_fatal(ctx, SH_CSYS_FATAL_KNIGHT_VOW);
        ctx->items_triggered++;
        return;
    }
}

static void on_items_fatal_hammer_lock(ShBattle *b, ShHookCtx *hctx, void *user_ctx) {
    ShCombatSystemsCtx *ctx = (ShCombatSystemsCtx *)user_ctx;
    int32_t slot = hctx->unit_slot >= 0 ? hctx->unit_slot : hctx->target_slot;
    if (!valid_slot(b, slot) || hctx->prevented) return;
    ShUnit *u = &b->units[slot];
    ShCsysUnitRuntime *ur = &ctx->units[slot];
    if (ur->hammer_lock_deploy_seq == u->deploy_seq && u->deploy_seq > 0) return;
    int32_t m = hammer_effective_mul(b, ctx, slot, SH_HAM_UNDYING);
    if (m <= 0) return;
    ur->hammer_lock_deploy_seq = u->deploy_seq;
    double dur = (ur->hammer_undying_dur > 0.0 ? ur->hammer_undying_dur : 8.0) * (double)m;
    ur->undying_until = b->time + dur;
    ur->undying_deploy_seq = u->deploy_seq;
    hctx->prevented = true;
    log_fatal(ctx, SH_CSYS_FATAL_ITEM_REVIVE);
    ctx->items_triggered++;
}

static void on_items_death_m3_cocoon(ShBattle *b, ShHookCtx *hctx, void *user_ctx) {
    ShCombatSystemsCtx *ctx = (ShCombatSystemsCtx *)user_ctx;
    int32_t slot = hctx->unit_slot >= 0 ? hctx->unit_slot : hctx->target_slot;
    if (!valid_slot(b, slot) || hctx->prevented) return;
    for (int32_t i = 0; i < ctx->grant_count; i++) {
        ShItemGrantRuntime *g = &ctx->grants[i];
        if (!g->active || g->unit_slot != slot) continue;
        const ShItemRegEntry *e = find_item_entry(ctx->ds, g->item_id);
        if (!e || e->behavior != SH_IB_M3_COCOON) continue;
        int32_t max_r = (int32_t)floor(e->p1 + SH_CSYS_EPS);
        if (g->uses >= max_r) continue;
        if (sh_csys_revive_now(b, ctx, hctx, SH_CSYS_REVIVE_ITEM_RESPAWN)) {
            g->uses++;
            ctx->items_triggered++;
            return;
        }
    }
}

static void on_items_cache_drop(ShBattle *b, ShHookCtx *hctx, void *user_ctx) {
    ShCombatSystemsCtx *ctx = (ShCombatSystemsCtx *)user_ctx;
    int32_t slot = hctx->unit_slot >= 0 ? hctx->unit_slot : hctx->target_slot;
    if (!valid_slot(b, slot)) return;
    if (b->units[slot].kind == SH_KIND_OP) {
        for (int32_t p = 0; p < SH_MAX_PLAYERS; p++) ctx->players[p].field_hammer_at = -1e9;
    }
}

static void on_items_deploy(ShBattle *b, ShHookCtx *hctx, void *user_ctx) {
    ShCombatSystemsCtx *ctx = (ShCombatSystemsCtx *)user_ctx;
    on_items_cache_drop(b, hctx, user_ctx);
    int32_t slot = hctx->unit_slot >= 0 ? hctx->unit_slot : hctx->target_slot;
    if (!valid_slot(b, slot)) return;
    ShUnit *u = &b->units[slot];

    for (int32_t i = 0; i < ctx->grant_count; i++) {
        ShItemGrantRuntime *g = &ctx->grants[i];
        if (!g->active || g->unit_slot != slot) continue;
        const ShItemRegEntry *e = find_item_entry(ctx->ds, g->item_id);
        if (!e) continue;

        if (e->behavior == SH_IB_SWIFT_RATION) {
            /* SP += sp_each_person * (1 + other ops sharing a bond) */
            uint64_t mine = unit_effective_own_bonds(ctx, slot);
            int32_t n = 0;
            if (mine != 0u) {
                for (int32_t j = 0; j < b->ally_count; j++) {
                    int32_t as = b->ally_slots[j];
                    if (as == slot || !valid_slot(b, as) || b->units[as].player_idx != u->player_idx) continue;
                    if (!unit_is_op(&b->units[as]) || (!hctx->initial && !unit_on_field(&b->units[as]))) continue;
                    if ((unit_effective_own_bonds(ctx, as) & mine) != 0u) n++;
                }
            }
            unit_gain_sp_ex(b, ctx, slot, e->p1 * (double)(1 + n), false);
            ctx->items_triggered++;
        } else if (e->behavior == SH_IB_GOLIATH_HELM) {
            int32_t dr = 0, dc = 0;
            sh_dir_vec((ShDir)u->dir, &dr, &dc);
            int32_t fr = u->tile_r + dr, fc = u->tile_c + dc;
            bool occ = false;
            for (int32_t j = 0; j < b->ally_count; j++) {
                int32_t as = b->ally_slots[j];
                if (as == slot || !valid_slot(b, as) || !unit_is_op(&b->units[as])) continue;
                bool here = hctx->initial ? (b->units[as].home_r == fr && b->units[as].home_c == fc)
                                          : (unit_on_field(&b->units[as]) && b->units[as].tile_r == fr && b->units[as].tile_c == fc);
                if (here) { occ = true; break; }
            }
            uint32_t kf = key_hash_fmt("item:goliath:front", g->grant_id, 0);
            if (!occ) {
                ShBuff bf;
                buff_init(&bf, kf, INFINITY, SH_REFRESH_REPLACE, false);
                buff_set_add(&bf, SH_ADD_HP_PCT, e->p2);
                sh_unit_add_buff(b, u, &bf);
            } else {
                remove_buff_by_key(b, u, kf);
            }
            ctx->items_triggered++;
        } else if (e->behavior == SH_IB_SAND_COMPASS) {
            unit_gain_sp_ex(b, ctx, slot, e->p1, true);
            ctx->items_triggered++;
        } else if (e->behavior == SH_IB_TURBO_GLOVE && !g->lent) {
            g->deploy_seq = u->deploy_seq;
            g->stacks = 0;
            remove_buff_by_key(b, u, key_hash_fmt("item:glove", g->grant_id, 0));
        } else if (e->behavior == SH_IB_URSUS_RESP && !g->lent) {
            if (g->deploy_seq != u->deploy_seq) {
                g->deploy_seq = u->deploy_seq;
                int32_t cap = (int32_t)floor(e->p3 + SH_CSYS_EPS);
                if (g->stacks < cap) g->stacks++;
                uint32_t kb = key_hash_fmt("item:breath", g->grant_id, 0);
                ShBuff bf;
                buff_init(&bf, kb, INFINITY, SH_REFRESH_REPLACE, true);
                buff_set_add(&bf, SH_ADD_BLOCK_CNT, e->p1 * (double)g->stacks);
                buff_set_add(&bf, SH_ADD_ATK_PCT, e->p2 * (double)g->stacks);
                add_passive_buff(b, u, kb, &bf);
                ctx->items_triggered++;
            }
        }
    }
    hammer_refresh_unit(b, ctx, slot);
}

static void on_items_attack(ShBattle *b, ShHookCtx *hctx, void *user_ctx) {
    ShCombatSystemsCtx *ctx = (ShCombatSystemsCtx *)user_ctx;
    int32_t ss = hctx->source_slot >= 0 ? hctx->source_slot : hctx->unit_slot;
    if (!valid_slot(b, ss)) return;
    ShUnit *u = &b->units[ss];

    /* Gather attack targets (expand multi-target / all_in_range when hook provides only primary slot) */
    int32_t tgts[SH_MAX_ENEMIES], tcnt = 0;
    const ShCsysHookMeta *meta = hook_meta_ro(hctx);
    if (meta && meta->target_count > 0) {
        for (int32_t i = 0; i < meta->target_count && tcnt < SH_MAX_ENEMIES; i++) tgts[tcnt++] = meta->target_slots[i];
    } else {
        if (valid_slot(b, hctx->target_slot)) {
            tgts[tcnt++] = hctx->target_slot;
        }
        if (u->side == SH_SIDE_ALLY && u->ally_idx >= 0 && b->ally_ranges) {
            const ShAttackProfile *prof = sh_unit_profile_ro(b, u);
            int32_t cap = (prof && prof->all_in_range) ? SH_MAX_ENEMIES
                        : (prof && prof->max_targets > 1 ? prof->max_targets : 1);
            if (cap > 1) {
                for (int32_t ei = 0; ei < b->enemy_count && tcnt < cap && tcnt < SH_MAX_ENEMIES; ei++) {
                    int32_t es = b->enemy_slots[ei];
                    if (es == hctx->target_slot || !valid_slot(b, es)) continue;
                    ShUnit *en = &b->units[es];
                    if (!en->alive || !en->deployed || en->hidden) continue;
                    if (prof && prof->ground_only && sh_unit_is_flying_fast(b, en)) continue;
                    if (prof && !prof->can_hit_fly && sh_unit_is_flying_fast(b, en)) continue;
                    if (unit_in_attack_range(b, u, en) || en->blocked_by == ss) {
                        tgts[tcnt++] = es;
                    }
                }
            }
        }
    }

    /* Tremble hammer (ground op on attack: prob * m -> tremble 2s) */
    if (unit_is_ground_op(ctx, b, ss)) {
        int32_t m = hammer_effective_mul(b, ctx, ss, SH_HAM_TREMBLE);
        if (m > 0) {
            double pr = fmin(1.0, (ctx->units[ss].hammer_tremble_prob > 0.0 ? ctx->units[ss].hammer_tremble_prob : 0.10) * (double)m);
            double dur = ctx->units[ss].hammer_tremble_dur > 0.0 ? ctx->units[ss].hammer_tremble_dur : 2.0;
            for (int32_t ti = 0; ti < tcnt; ti++) {
                int32_t ts = tgts[ti];
                if (valid_slot(b, ts) && b->units[ts].side == SH_SIDE_ENEMY && b->units[ts].alive &&
                    sh_rng_chance(&b->rng, pr)) {
                    sh_csys_apply_status(b, ctx, ss, ts, SH_STATUS_TREMBLE, dur, 0.0);
                    ctx->items_triggered++;
                }
            }
        }
    }

    for (int32_t i = 0; i < ctx->grant_count; i++) {
        ShItemGrantRuntime *g = &ctx->grants[i];
        if (!g->active || g->unit_slot != ss) continue;
        const ShItemRegEntry *e = find_item_entry(ctx->ds, g->item_id);
        if (!e) continue;

        if (e->behavior == SH_IB_ARCANE_CIRCLE) {
            for (int32_t ti = 0; ti < tcnt; ti++) {
                int32_t ts = tgts[ti];
                if (valid_slot(b, ts) && b->units[ts].side == SH_SIDE_ENEMY && b->units[ts].alive) {
                    sh_csys_apply_status(b, ctx, ss, ts, SH_STATUS_SILENCE, e->p1, 0.0);
                    ctx->items_triggered++;
                }
            }
        } else if (e->behavior == SH_IB_RAID_GRENADE) {
            if (b->time - u->deployed_at <= e->p1 + SH_CSYS_EPS) {
                for (int32_t ti = 0; ti < tcnt; ti++) {
                    int32_t ts = tgts[ti];
                    if (valid_slot(b, ts) && b->units[ts].side == SH_SIDE_ENEMY && b->units[ts].alive) {
                        sh_csys_apply_status(b, ctx, ss, ts, SH_STATUS_STUN, e->p2, 0.0);
                        ctx->items_triggered++;
                    }
                }
            }
        } else if (e->behavior == SH_IB_FINITE_ACCEL) {
            int32_t cap = (int32_t)floor(e->p2 + SH_CSYS_EPS);
            if (g->stacks < cap) {
                g->stacks++;
                uint32_t k = key_hash_fmt("item:finaccel", g->grant_id, 0);
                ShBuff bf;
                buff_init(&bf, k, INFINITY, SH_REFRESH_REPLACE, true);
                buff_set_add(&bf, SH_ADD_ASPD, e->p1 * (double)g->stacks);
                add_passive_buff(b, u, k, &bf);
                ctx->items_triggered++;
            }
        } else if (e->behavior == SH_IB_DORMANT_SPAWN) {
            double max_hp = sh_unit_stats_fast(b, u)->max_hp;
            for (int32_t ti = 0; ti < tcnt; ti++) {
                int32_t ts = tgts[ti];
                if (valid_slot(b, ts) && b->units[ts].side == SH_SIDE_ENEMY) {
                    sh_heal_unit(b, ss, ss, max_hp * e->p1, false);
                    ctx->items_triggered++;
                }
            }
        } else if (e->behavior == SH_IB_GUN_KNIGHT) {
            bool has_enemy = false;
            for (int32_t ti = 0; ti < tcnt; ti++) {
                if (valid_slot(b, tgts[ti]) && b->units[tgts[ti]].side == SH_SIDE_ENEMY) { has_enemy = true; break; }
            }
            if (has_enemy && sh_csys_is_bond_member(ctx, ss, SH_FBOND_LATERANO) && sh_rng_chance(&b->rng, e->p1)) {
                int32_t cands[32], cc = 0;
                for (int32_t ei = 0; ei < b->enemy_count && cc < 32; ei++) {
                    int32_t es = b->enemy_slots[ei];
                    if (valid_slot(b, es) && b->units[es].alive && unit_in_attack_range(b, u, &b->units[es])) {
                        cands[cc++] = es;
                    }
                }
                if (cc == 0 && tcnt > 0 && valid_slot(b, tgts[0]) && b->units[tgts[0]].alive) cands[cc++] = tgts[0];
                if (cc > 0) {
                    int32_t pick = cands[sh_rng_int(&b->rng, cc)];
                    double sc = (e->partner_key && sh_csys_carries_item(ctx, ss, e->partner_key)) ? e->p3 : e->p2;
                    sh_csys_deal_damage(b, ctx, ss, pick, sh_unit_stats_fast(b, u)->atk * sc, SH_DMG_PHYS, SH_CDMG_PROC_ITEM);
                    ctx->items_triggered++;
                }
            }
        } else if (e->behavior == SH_IB_KINE_ACCEL || e->behavior == SH_IB_KINE_SIEGE) {
            int32_t cap = (int32_t)floor(e->p2 + SH_CSYS_EPS);
            if (g->stacks < cap) {
                g->stacks++;
                uint32_t k = key_hash_fmt("item:kine", g->grant_id, 0);
                ShBuff bf;
                buff_init(&bf, k, INFINITY, SH_REFRESH_REPLACE, true);
                buff_set_add(&bf, SH_ADD_ASPD, e->p1 * (double)g->stacks);
                add_passive_buff(b, u, k, &bf);
                ctx->items_triggered++;
            } else if (e->behavior == SH_IB_KINE_SIEGE && b->time >= g->ready_at && sh_rng_chance(&b->rng, e->p3)) {
                g->ready_at = b->time + 0.5;
                int32_t pick = (tcnt > 0 && valid_slot(b, tgts[0]) && b->units[tgts[0]].alive) ? tgts[0] : -1;
                if (pick >= 0) {
                    double amt = sh_unit_stats_fast(b, u)->atk * e->p4;
                    double rad = e->p5 > 0.0 ? e->p5 : 1.5;
                    for (int32_t ei = 0; ei < b->enemy_count; ei++) {
                        int32_t es = b->enemy_slots[ei];
                        if (!valid_slot(b, es) || !b->units[es].alive) continue;
                        double dx = b->units[es].x - b->units[pick].x, dy = b->units[es].y - b->units[pick].y;
                        if (dx * dx + dy * dy <= rad * rad + SH_CSYS_EPS) {
                            sh_csys_deal_damage(b, ctx, ss, es, amt, SH_DMG_PHYS, SH_CDMG_SPLASH | SH_CDMG_PROC_ITEM);
                        }
                    }
                    ctx->items_triggered++;
                }
            }
        }
    }
}

static void on_items_hit_weakness(ShBattle *b, ShHookCtx *hctx, void *user_ctx) {
    ShCombatSystemsCtx *ctx = (ShCombatSystemsCtx *)user_ctx;
    int32_t ss = hctx->source_slot, ts = hctx->target_slot;
    if (!valid_slot(b, ss) || !valid_slot(b, ts)) return;
    for (int32_t i = 0; i < ctx->grant_count; i++) {
        ShItemGrantRuntime *g = &ctx->grants[i];
        if (!g->active || g->unit_slot != ss) continue;
        const ShItemRegEntry *e = find_item_entry(ctx->ds, g->item_id);
        if (e && e->behavior == SH_IB_DUAL_ARM) {
            ShDmgType nt = sh_csys_weakness_retype(b, ss, ts, hctx->amount, hctx->dmg_type,
                                                   hctx->def_ign_flat, hctx->def_ign_pct,
                                                   hctx->res_ign_flat, hctx->res_ign_pct);
            if (nt != hctx->dmg_type) {
                hctx->dmg_type = nt;
                ctx->weakness_retypes++;
            }
            ctx->items_triggered++;
            return;
        }
    }
}

static void on_items_hit(ShBattle *b, ShHookCtx *hctx, void *user_ctx) {
    ShCombatSystemsCtx *ctx = (ShCombatSystemsCtx *)user_ctx;
    int32_t ss = hctx->source_slot, ts = hctx->target_slot;
    uint32_t flags = current_dmg_flags(ctx, hctx);
    if (hctx->dmg_type == SH_DMG_ELEMENTAL) return;

    /* Source-side hit modifiers */
    if (valid_slot(b, ss) && valid_slot(b, ts)) {
        ShUnit *u = &b->units[ss];
        ShUnit *t = &b->units[ts];
        /* Palsy hammer DEF/RES ignore vs palsied target */
        if ((flags & SH_CDMG_PROC_ITEM) == 0u && hammer_effective_mul(b, ctx, ss, SH_HAM_PALSY) > 0 &&
            unit_has_status_buff(b, t, SH_STATUS_PALSY)) {
            double dp = ctx->units[ss].hammer_palsy_def_pen > 0.0 ? ctx->units[ss].hammer_palsy_def_pen : 0.30;
            double rp = ctx->units[ss].hammer_palsy_res_pen > 0.0 ? ctx->units[ss].hammer_palsy_res_pen : 0.30;
            hctx->def_ign_pct = fmin(1.0, hctx->def_ign_pct + dp);
            hctx->res_ign_pct = fmin(1.0, hctx->res_ign_pct + rp);
            ctx->items_triggered++;
        }

        for (int32_t i = 0; i < ctx->grant_count; i++) {
            ShItemGrantRuntime *g = &ctx->grants[i];
            if (!g->active || g->unit_slot != ss) continue;
            const ShItemRegEntry *e = find_item_entry(ctx->ds, g->item_id);
            if (!e) continue;

            if (e->behavior == SH_IB_SNIPER_SCOPE && t->side == SH_SIDE_ENEMY) {
                if (hypot(t->x - u->x, t->y - u->y) >= e->p1 - 1e-6) {
                    hctx->mul *= e->p2;
                    ctx->items_triggered++;
                }
            } else if (e->behavior == SH_IB_KAZ_BANNER) {
                double dt_dep = b->time - u->deployed_at;
                double sc = e->p1, win = e->p2, step = e->p3 > 0.1 ? e->p3 : 0.5, minus = e->p4;
                double m = sc;
                if (dt_dep > win + SH_CSYS_EPS) {
                    m = (minus < 0.0) ? fmax(1.0, sc + minus * ceil((dt_dep - win) / step - SH_CSYS_EPS)) : 1.0;
                }
                if (m != 1.0) { hctx->mul *= m; ctx->items_triggered++; }
            } else if (e->behavior == SH_IB_VOLATILE_FLASK && (flags & SH_CDMG_PROC_ITEM) == 0u) {
                if (sh_unit_stats_fast(b, t)->flags & SH_FLAG_BURST_LOCK) {
                    hctx->mul *= e->p1;
                    ctx->items_triggered++;
                }
            } else if ((e->behavior == SH_IB_RIOT_BATON || e->behavior == SH_IB_RIOT_GEAR) &&
                       (flags & SH_CDMG_PROC_ITEM) == 0u) {
                double sc = (e->behavior == SH_IB_RIOT_GEAR) ? e->p2 : e->p1;
                if (unit_is_hard_controlled(b, t)) {
                    hctx->mul *= sc;
                    ctx->items_triggered++;
                }
            } else if ((e->behavior == SH_IB_KINE_XBOW || e->behavior == SH_IB_KINE_SIEGE) &&
                       (flags & SH_CDMG_PROC_ITEM) == 0u) {
                double pr = (e->behavior == SH_IB_KINE_SIEGE) ? 0.30 : e->p1;
                double sc = (e->behavior == SH_IB_KINE_SIEGE) ? 1.30 : e->p2;
                if (sh_rng_chance(&b->rng, pr)) {
                    hctx->amount *= sc;
                    ctx->items_triggered++;
                }
            }
        }
    }

    /* Target-side Riot Shield (while blocking, damage from non-blocked unit * sc) */
    if (valid_slot(b, ts) && valid_slot(b, ss) && ss != ts) {
        ShUnit *t = &b->units[ts];
        if (t->blocking_count > 0 && !unit_is_blocking_slot(b, t, ss)) {
            for (int32_t i = 0; i < ctx->grant_count; i++) {
                ShItemGrantRuntime *g = &ctx->grants[i];
                if (!g->active || g->unit_slot != ts) continue;
                const ShItemRegEntry *e = find_item_entry(ctx->ds, g->item_id);
                if (e && e->behavior == SH_IB_RIOT_SHIELD) {
                    hctx->mul *= e->p1;
                    ctx->items_triggered++;
                }
            }
        }
    }
}

static void on_items_hit_flat_reduce(ShBattle *b, ShHookCtx *hctx, void *user_ctx) {
    ShCombatSystemsCtx *ctx = (ShCombatSystemsCtx *)user_ctx;
    int32_t ts = hctx->target_slot;
    if (!valid_slot(b, ts) || hctx->dmg_type == SH_DMG_ELEMENTAL) return;
    for (int32_t i = 0; i < ctx->grant_count; i++) {
        ShItemGrantRuntime *g = &ctx->grants[i];
        if (!g->active || g->unit_slot != ts) continue;
        const ShItemRegEntry *e = find_item_entry(ctx->ds, g->item_id);
        if (e && e->behavior == SH_IB_SEA_TRENCH && e->p1 > 0.0) {
            hctx->amount = fmax(0.0, hctx->amount - e->p1);
            ctx->items_triggered++;
        }
    }
}

static void on_items_damage_before_apply(ShBattle *b, ShHookCtx *hctx, void *user_ctx) {
    ShCombatSystemsCtx *ctx = (ShCombatSystemsCtx *)user_ctx;
    int32_t ss = hctx->source_slot, ts = hctx->target_slot;
    uint32_t flags = current_dmg_flags(ctx, hctx);
    if (!valid_slot(b, ss) || !valid_slot(b, ts) || (flags & SH_CDMG_ADDITION) != 0u) return;
    if (b->units[ts].side != SH_SIDE_ENEMY || b->units[ts].hp <= 0.0) return;

    /* Pegasus Lance (chess_item_6_01_e) + Pegasus Helm combo */
    for (int32_t i = 0; i < ctx->grant_count; i++) {
        ShItemGrantRuntime *g = &ctx->grants[i];
        if (!g->active || g->unit_slot != ss) continue;
        const ShItemRegEntry *e = find_item_entry(ctx->ds, g->item_id);
        if (!e || e->behavior != SH_IB_PEGASUS_LANCE) continue;
        if (e->partner_key && sh_csys_carries_item(ctx, ss, e->partner_key)) {
            sh_csys_deal_damage(b, ctx, ss, ts, hctx->amount * e->p1, SH_DMG_TRUE,
                                SH_CDMG_ADDITION | SH_CDMG_PROC_ITEM | SH_CDMG_SOURCELESS);
            ctx->items_triggered++;
        }
    }
}

static void on_items_damaged(ShBattle *b, ShHookCtx *hctx, void *user_ctx) {
    ShCombatSystemsCtx *ctx = (ShCombatSystemsCtx *)user_ctx;
    int32_t ss = hctx->source_slot, ts = hctx->target_slot;
    uint32_t flags = current_dmg_flags(ctx, hctx);
    bool is_proc = (flags & SH_CDMG_PROC_ITEM) != 0u;
    bool is_hp_loss = (flags & SH_CDMG_HP_LOSS) != 0u;

    /* Target-side reactions (Camouflage Suit, Sea Trench counter, Turbo Glove reset) */
    if (valid_slot(b, ts) && hctx->amount > 0.0) {
        ShUnit *t = &b->units[ts];
        for (int32_t i = 0; i < ctx->grant_count; i++) {
            ShItemGrantRuntime *g = &ctx->grants[i];
            if (!g->active || g->unit_slot != ts) continue;
            const ShItemRegEntry *e = find_item_entry(ctx->ds, g->item_id);
            if (!e) continue;

            if (e->behavior == SH_IB_CAMO_SUIT && !g->flag_used && !is_hp_loss && t->alive) {
                g->flag_used = true;
                sh_csys_apply_status(b, ctx, ts, ts, SH_STATUS_STEALTH, e->p1, 0.0);
                ctx->items_triggered++;
            } else if (e->behavior == SH_IB_TURBO_GLOVE && !g->lent && !is_hp_loss && g->stacks > 0) {
                g->stacks = 0;
                remove_buff_by_key(b, t, key_hash_fmt("item:glove", g->grant_id, 0));
                ctx->items_triggered++;
            } else if (e->behavior == SH_IB_SEA_TRENCH && !is_proc && t->alive &&
                       valid_slot(b, ss) && b->units[ss].side == SH_SIDE_ENEMY && b->units[ss].alive &&
                       b->time >= g->ready_at && sh_csys_is_bond_member(ctx, ts, SH_FBOND_EGIR)) {
                g->ready_at = b->time + e->p2;
                int32_t hits = (e->partner_key && sh_csys_carries_item(ctx, ts, e->partner_key)) ? 2 : 1;
                double amt = sh_unit_stats_fast(b, t)->atk * e->p3;
                for (int32_t h = 0; h < hits && b->units[ss].alive; h++) {
                    sh_csys_deal_damage(b, ctx, ts, ss, amt, SH_DMG_ARTS, SH_CDMG_PROC_ITEM);
                }
                ctx->items_triggered++;
            }
        }
    }

    if (!valid_slot(b, ss) || !valid_slot(b, ts)) return;
    ShUnit *u = &b->units[ss];
    ShUnit *t = &b->units[ts];

    /* Arcane Circle: enemy-record ally damage also silences enemy targets while any carrier is on field */
    if (u->side == SH_SIDE_ALLY && ctx->units[ss].is_enemy_record && t->side == SH_SIDE_ENEMY && t->alive &&
        hctx->dmg_type != SH_DMG_ELEMENTAL && (flags & SH_CDMG_ARCANE_SILENCED) == 0u) {
        for (int32_t i = 0; i < ctx->grant_count; i++) {
            ShItemGrantRuntime *g = &ctx->grants[i];
            if (!g->active || g->unit_slot == ss || !unit_on_field(&b->units[g->unit_slot])) continue;
            const ShItemRegEntry *e = find_item_entry(ctx->ds, g->item_id);
            if (e && e->behavior == SH_IB_ARCANE_CIRCLE) {
                sh_csys_apply_status(b, ctx, ss, ts, SH_STATUS_SILENCE, e->p1, 0.0);
                ctx->items_triggered++;
                break;
            }
        }
    }

    if (t->side != SH_SIDE_ENEMY || !(hctx->amount > 0.0) || hctx->dmg_type == SH_DMG_ELEMENTAL || is_hp_loss) return;

    /* Burn Hammer: arts dmg -> burn element = 0.10 * dmg * m */
    if (!is_proc && hctx->dmg_type == SH_DMG_ARTS && t->hp > 0.0) {
        int32_t m = hammer_effective_mul(b, ctx, ss, SH_HAM_BURN);
        if (m > 0) {
            double sc = ctx->units[ss].hammer_burn_scale > 0.0 ? ctx->units[ss].hammer_burn_scale : 0.10;
            sh_apply_element(b, ss, ts, SH_ELEM_BURN, hctx->amount * sc * (double)m);
            ctx->items_triggered++;
        }
    }
    /* Palsy Hammer: non-proc dmg -> prob * m -> 1 palsy */
    if (!is_proc && t->alive) {
        int32_t m = hammer_effective_mul(b, ctx, ss, SH_HAM_PALSY);
        if (m > 0) {
            double pr = fmin(1.0, (ctx->units[ss].hammer_palsy_prob > 0.0 ? ctx->units[ss].hammer_palsy_prob : 0.05) * (double)m);
            if (sh_rng_chance(&b->rng, pr)) {
                sh_csys_apply_status(b, ctx, ss, ts, SH_STATUS_PALSY, 999.0, 1.0);
                ctx->items_triggered++;
            }
        }
    }

    for (int32_t i = 0; i < ctx->grant_count; i++) {
        ShItemGrantRuntime *g = &ctx->grants[i];
        if (!g->active || g->unit_slot != ss) continue;
        const ShItemRegEntry *e = find_item_entry(ctx->ds, g->item_id);
        if (!e) continue;

        if (e->behavior == SH_IB_TEAR_GAS && t->hp > 0.0 && sh_rng_chance(&b->rng, e->p1)) {
            sh_csys_apply_status(b, ctx, ss, ts, SH_STATUS_PALSY, 999.0, 1.0);
            ctx->items_triggered++;
        } else if (e->behavior == SH_IB_KJERAG_ICE && t->hp > 0.0 && sh_rng_chance(&b->rng, e->p1)) {
            sh_csys_apply_status(b, ctx, ss, ts, SH_STATUS_COLD, e->p2, 0.0);
            ctx->items_triggered++;
        } else if (e->behavior == SH_IB_FAMILY_CREST && !is_proc && g->bonus > 0.0 &&
                   u->deploy_seq == g->deploy_seq && unit_on_field(u) &&
                   (sh_unit_stats_fast(b, u)->flags & SH_FLAG_STEALTH) == 0u) {
            g->bonus = 0.0;
            if (e->partner_key && sh_csys_carries_item(ctx, ss, e->partner_key) && t->alive) {
                sh_csys_deal_damage(b, ctx, ss, ts, sh_unit_stats_fast(b, u)->atk * e->p3, SH_DMG_TRUE, SH_CDMG_PROC_ITEM);
            }
            remove_buff_by_key(b, u, key_hash_fmt("item:crest", g->grant_id, 0));
            ctx->items_triggered++;
        } else if (e->behavior == SH_IB_MULTI_SUPP && !is_proc && valid_player(b, u->player_idx)) {
            int32_t add = (int32_t)floor(e->p1 + SH_CSYS_EPS);
            int32_t cap = (int32_t)floor(e->p2 + SH_CSYS_EPS);
            uint64_t own = unit_effective_own_bonds(ctx, ss);
            for (int32_t bi = 0; bi < (int32_t)SH_FBOND_COUNT; bi++) {
                if ((own & SH_FBOND_BIT(bi)) == 0u || !sh_csys_bond_active(ctx, u->player_idx, (ShFullBondId)bi)) continue;
                int32_t rem = cap - g->supp_got[bi];
                int32_t n = add < rem ? add : rem;
                if (n > 0) {
                    int32_t got = sh_csys_add_temp_layers(b, ctx, u->player_idx, (ShFullBondId)bi, n);
                    g->supp_got[bi] += got;
                    ctx->items_triggered++;
                }
            }
        } else if (e->behavior == SH_IB_BONE_KNIFE && !is_proc && (flags & SH_CDMG_ADDITION) == 0u && t->hp > 0.0) {
            int32_t hits = (int32_t)floor(e->p2 + SH_CSYS_EPS);
            double amt = sh_unit_stats_fast(b, u)->atk * e->p1;
            for (int32_t h = 0; h < hits && t->alive; h++) {
                sh_csys_deal_damage(b, ctx, ss, ts, amt, SH_DMG_ARTS, SH_CDMG_PROC_ITEM);
            }
            ctx->items_triggered++;
        } else if (e->behavior == SH_IB_PEGASUS_GLORY && !is_proc && (flags & SH_CDMG_ADDITION) == 0u && t->hp > 0.0) {
            sh_csys_deal_damage(b, ctx, ss, ts, sh_unit_stats_fast(b, u)->atk * e->p1, SH_DMG_TRUE, SH_CDMG_PROC_ITEM);
            ctx->items_triggered++;
        } else if ((e->behavior == SH_IB_LEECH_BEAK || e->behavior == SH_IB_LEECH_SCYTHE) && !is_proc) {
            bool dbl = (e->behavior == SH_IB_LEECH_SCYTHE) && unit_skill_active(b, ctx, ss);
            double amt = hctx->amount * e->p1 * (dbl ? 2.0 : 1.0);
            if (amt > 0.0) {
                sh_heal_unit(b, ss, ss, amt, false);
                ctx->items_triggered++;
            }
        }
    }
}

static void on_items_skill_start(ShBattle *b, ShHookCtx *hctx, void *user_ctx) {
    ShCombatSystemsCtx *ctx = (ShCombatSystemsCtx *)user_ctx;
    int32_t slot = hctx->unit_slot >= 0 ? hctx->unit_slot : hctx->source_slot;
    if (!valid_slot(b, slot)) return;
    ShUnit *u = &b->units[slot];

    for (int32_t i = 0; i < ctx->grant_count; i++) {
        ShItemGrantRuntime *g = &ctx->grants[i];
        if (!g->active || g->unit_slot != slot) continue;
        const ShItemRegEntry *e = find_item_entry(ctx->ds, g->item_id);
        if (!e) continue;

        if (e->behavior == SH_IB_YAN_DAGGER) {
            int32_t cap = (int32_t)floor(e->p2 + SH_CSYS_EPS);
            if (g->stacks < cap && sh_rng_chance(&b->rng, e->p3)) {
                g->stacks++;
                uint32_t k = key_hash_fmt("item:yandagger", g->grant_id, 0);
                ShBuff bf;
                buff_init(&bf, k, INFINITY, SH_REFRESH_REPLACE, true);
                buff_set_add(&bf, SH_ADD_ATK_PCT, e->p1 * (double)g->stacks);
                add_passive_buff(b, u, k, &bf);
                ctx->items_triggered++;
            }
        } else if (e->behavior == SH_IB_SAND_COMPASS) {
            if (e->partner_key && sh_csys_is_bond_member(ctx, slot, SH_FBOND_SARGON) &&
                sh_csys_carries_item(ctx, slot, e->partner_key)) {
                for (int32_t j = 0; j < b->ally_count; j++) {
                    int32_t as = b->ally_slots[j];
                    if (valid_slot(b, as) && b->units[as].player_idx == u->player_idx &&
                        unit_is_op(&b->units[as]) && unit_on_field(&b->units[as]) &&
                        sh_csys_is_bond_member(ctx, as, SH_FBOND_SARGON)) {
                        unit_gain_sp_ex(b, ctx, as, e->p3, true);
                    }
                }
                ctx->items_triggered++;
            }
        } else if (e->behavior == SH_IB_KNIGHT_VOW) {
            if (sh_csys_is_bond_member(ctx, slot, SH_FBOND_KAZIMIERZ)) {
                g->until = b->time + e->p1;
                if (e->partner_key && sh_csys_carries_item(ctx, slot, e->partner_key)) {
                    g->flag_combo = true;
                    g->flag_doomed = false;
                    uint32_t kc = key_hash_fmt("item:kvow:combo", g->grant_id, 0);
                    ShBuff bf;
                    buff_init(&bf, kc, INFINITY, SH_REFRESH_REPLACE, false);
                    buff_set_add(&bf, SH_ADD_ATK_PCT, e->p2);
                    sh_unit_add_buff(b, u, &bf);
                }
                ctx->items_triggered++;
            }
        } else if (e->behavior == SH_IB_UNYIELD_SYS && unit_on_field(u)) {
            double dur = e->p4, r = e->p5;
            for (int32_t ei = 0; ei < b->enemy_count; ei++) {
                int32_t es = b->enemy_slots[ei];
                if (!valid_slot(b, es) || !b->units[es].alive) continue;
                double dx = b->units[es].x - u->x, dy = b->units[es].y - u->y;
                if (dx * dx + dy * dy <= r * r + SH_CSYS_EPS) {
                    sh_csys_apply_status(b, ctx, slot, es, SH_STATUS_ATTRACT, dur, 0.0);
                }
            }
            ctx->items_triggered++;
        }
    }
}

static void on_items_skill_end(ShBattle *b, ShHookCtx *hctx, void *user_ctx) {
    ShCombatSystemsCtx *ctx = (ShCombatSystemsCtx *)user_ctx;
    int32_t slot = hctx->unit_slot >= 0 ? hctx->unit_slot : hctx->source_slot;
    if (!valid_slot(b, slot)) return;
    ShUnit *u = &b->units[slot];

    for (int32_t i = 0; i < ctx->grant_count; i++) {
        ShItemGrantRuntime *g = &ctx->grants[i];
        if (!g->active || g->unit_slot != slot) continue;
        const ShItemRegEntry *e = find_item_entry(ctx->ds, g->item_id);
        if (!e) continue;

        if (e->behavior == SH_IB_SAND_COMPASS && !g->flag_used && u->alive &&
            sh_csys_is_bond_member(ctx, slot, SH_FBOND_SARGON)) {
            g->flag_used = true;
            unit_gain_sp_ex(b, ctx, slot, e->p2, true);
            ctx->items_triggered++;
        } else if (e->behavior == SH_IB_KNIGHT_VOW && g->flag_combo) {
            g->flag_combo = false;
            remove_buff_by_key(b, u, key_hash_fmt("item:kvow:combo", g->grant_id, 0));
            if (g->flag_doomed && u->alive) {
                g->flag_doomed = false;
                u->alive = false;
                u->deployed = false;
                if (sh_grid_in_bounds(u->tile_r, u->tile_c) && b->occ[u->tile_r * SH_COLS + u->tile_c] == slot) {
                    b->occ[u->tile_r * SH_COLS + u->tile_c] = -1;
                }
            }
            ctx->items_triggered++;
        }
    }
}

static void on_items_ammo_used(ShBattle *b, ShHookCtx *hctx, void *user_ctx) {
    ShCombatSystemsCtx *ctx = (ShCombatSystemsCtx *)user_ctx;
    int32_t slot = hctx->unit_slot >= 0 ? hctx->unit_slot : hctx->source_slot;
    if (!valid_slot(b, slot)) return;
    ShUnit *u = &b->units[slot];
    ShCsysHookMeta *meta = hook_meta_mut(hctx);
    ShSkillRuntime *rt = (meta && meta->skill_rt) ? meta->skill_rt : ctx->units[slot].skill_rt;
    int32_t left = rt ? rt->ammo_left : (meta ? meta->ammo_left : (int32_t)floor(hctx->n + SH_CSYS_EPS));
    int32_t amax = rt ? rt->ammo_max : (meta ? meta->ammo_max : 10);
    if (left != 1) return;

    for (int32_t i = 0; i < ctx->grant_count; i++) {
        ShItemGrantRuntime *g = &ctx->grants[i];
        if (!g->active || g->unit_slot != slot) continue;
        const ShItemRegEntry *e = find_item_entry(ctx->ds, g->item_id);
        if (!e || e->behavior != SH_IB_LAT_CLIP) continue;
        if (g->deploy_seq != u->deploy_seq) { g->deploy_seq = u->deploy_seq; g->uses = 0; }
        int32_t cap = (int32_t)floor(e->p3 + SH_CSYS_EPS);
        if (g->uses >= cap || !sh_rng_chance(&b->rng, e->p1)) continue;
        g->uses++;
        int32_t add = (int32_t)ceil(e->p2 * (double)amax - SH_CSYS_EPS);
        if (add < 1) add = 1;
        if (rt) sh_skill_rt_add_ammo(rt, add);
        if (meta) meta->ammo_left += add;
        hctx->n = (double)(left + add);
        ctx->items_triggered++;
    }
}

static void on_items_heal(ShBattle *b, ShHookCtx *hctx, void *user_ctx) {
    ShCombatSystemsCtx *ctx = (ShCombatSystemsCtx *)user_ctx;
    int32_t ss = hctx->source_slot, ts = hctx->target_slot;
    uint32_t flags = current_dmg_flags(ctx, hctx);
    if (!valid_slot(b, ss) || !(hctx->amount > 0.0)) return;
    bool regen = (flags & SH_CDMG_REGEN) != 0u;
    bool self = (flags & SH_CDMG_SELF_HEAL) != 0u || (ss == ts);

    for (int32_t i = 0; i < ctx->grant_count; i++) {
        ShItemGrantRuntime *g = &ctx->grants[i];
        if (!g->active || g->unit_slot != ss) continue;
        const ShItemRegEntry *e = find_item_entry(ctx->ds, g->item_id);
        if (!e) continue;

        if (e->behavior == SH_IB_SHIELD_DRONE && !regen && !self && valid_slot(b, ts)) {
            int32_t cap = (int32_t)floor(e->p2 + SH_CSYS_EPS);
            uint32_t sk = sh_key_hash("item:shield_drone");
            if (sh_rng_chance(&b->rng, e->p1) && sh_csys_add_shield_layer(b, ctx, ts, sk, cap)) {
                ctx->items_triggered++;
            }
        } else if (e->behavior == SH_IB_KINE_ACCEL && !regen) {
            int32_t cap = (int32_t)floor(e->p2 + SH_CSYS_EPS);
            if (g->stacks < cap) {
                g->stacks++;
                uint32_t k = key_hash_fmt("item:kine", g->grant_id, 0);
                ShBuff bf;
                buff_init(&bf, k, INFINITY, SH_REFRESH_REPLACE, true);
                buff_set_add(&bf, SH_ADD_ASPD, e->p1 * (double)g->stacks);
                add_passive_buff(b, &b->units[ss], k, &bf);
                ctx->items_triggered++;
            }
        }
    }
}

static void on_items_before_status(ShBattle *b, ShHookCtx *hctx, void *user_ctx) {
    ShCombatSystemsCtx *ctx = (ShCombatSystemsCtx *)user_ctx;
    int32_t ts = hctx->target_slot;
    if (!valid_slot(b, ts)) return;
    ShUnit *t = &b->units[ts];

    /* Smelling Salts / Unyielding Shield / System: CC immunity while hpRatio > thr */
    if (is_cc_status(hctx->status)) {
        for (int32_t i = 0; i < ctx->grant_count; i++) {
            ShItemGrantRuntime *g = &ctx->grants[i];
            if (!g->active || g->unit_slot != ts) continue;
            const ShItemRegEntry *e = find_item_entry(ctx->ds, g->item_id);
            if (!e) continue;
            if (e->behavior == SH_IB_SMELLING_SALTS || e->behavior == SH_IB_UNYIELD_SYS) {
                double thr = (e->behavior == SH_IB_UNYIELD_SYS) ? 0.0 : e->p1;
                if (unit_hp_ratio(b, t) > thr) {
                    hctx->cancel = true;
                    ctx->items_triggered++;
                    return;
                }
            }
        }
    }

    /* Riot Gas / Riot Gear: extend stun/freeze/fear on enemy in carrier's attack range */
    if (is_riot_status(hctx->status) && t->side == SH_SIDE_ENEMY && hctx->duration > 0.0 && isfinite(hctx->duration)) {
        for (int32_t i = 0; i < ctx->grant_count; i++) {
            ShItemGrantRuntime *g = &ctx->grants[i];
            if (!g->active || !valid_slot(b, g->unit_slot) || !unit_on_field(&b->units[g->unit_slot])) continue;
            const ShItemRegEntry *e = find_item_entry(ctx->ds, g->item_id);
            if (!e || (e->behavior != SH_IB_RIOT_GAS && e->behavior != SH_IB_RIOT_GEAR)) continue;
            if (unit_in_attack_range(b, &b->units[g->unit_slot], t)) {
                hctx->duration *= (1.0 + e->p1);
                ctx->items_triggered++;
            }
        }
    }
}

static void on_items_status_applied(ShBattle *b, ShHookCtx *hctx, void *user_ctx) {
    ShCombatSystemsCtx *ctx = (ShCombatSystemsCtx *)user_ctx;
    if (ctx->riot_spread_busy || !hctx->entered || !is_riot_status(hctx->status)) return;
    int32_t ts = hctx->target_slot;
    if (!valid_slot(b, ts) || b->units[ts].side != SH_SIDE_ENEMY) return;

    /* Riot Gear (eff_acarm145): during skill, prob 0.5 spreads CC to another enemy within 1.5 tiles for 3s */
    for (int32_t i = 0; i < ctx->grant_count; i++) {
        ShItemGrantRuntime *g = &ctx->grants[i];
        if (!g->active || !valid_slot(b, g->unit_slot)) continue;
        const ShItemRegEntry *e = find_item_entry(ctx->ds, g->item_id);
        if (!e || e->behavior != SH_IB_RIOT_GEAR) continue;
        int32_t us = g->unit_slot;
        if (!unit_on_field(&b->units[us]) || !unit_skill_active(b, ctx, us)) continue;
        if (!unit_in_attack_range(b, &b->units[us], &b->units[ts])) continue;
        if (!sh_rng_chance(&b->rng, e->p3)) continue;

        int32_t cands[32], cc = 0;
        for (int32_t ei = 0; ei < b->enemy_count && cc < 32; ei++) {
            int32_t es = b->enemy_slots[ei];
            if (!valid_slot(b, es) || es == ts || !b->units[es].alive) continue;
            double dx = b->units[es].x - b->units[ts].x, dy = b->units[es].y - b->units[ts].y;
            if (dx * dx + dy * dy <= 1.5 * 1.5 + SH_CSYS_EPS) cands[cc++] = es;
        }
        if (cc > 0) {
            int32_t pick = cands[sh_rng_int(&b->rng, cc)];
            ctx->riot_spread_busy = true;
            sh_csys_apply_status(b, ctx, us, pick, hctx->status, e->p4, 0.0);
            ctx->riot_spread_busy = false;
            ctx->items_triggered++;
        }
    }
}

static void on_items_death_other(ShBattle *b, ShHookCtx *hctx, void *user_ctx) {
    ShCombatSystemsCtx *ctx = (ShCombatSystemsCtx *)user_ctx;
    on_items_cache_drop(b, hctx, user_ctx);
    int32_t dead = hctx->unit_slot >= 0 ? hctx->unit_slot : hctx->target_slot;
    if (!valid_slot(b, dead)) return;

    for (int32_t i = 0; i < ctx->grant_count; i++) {
        ShItemGrantRuntime *g = &ctx->grants[i];
        if (!g->active || !valid_slot(b, g->unit_slot)) continue;
        const ShItemRegEntry *e = find_item_entry(ctx->ds, g->item_id);
        if (!e) continue;
        if (e->behavior == SH_IB_FAMILY_CREST && g->unit_slot == dead) {
            g->bonus = 0.0;
        } else if (e->behavior == SH_IB_LETHANIA_DRUM && g->unit_slot != dead &&
                   unit_on_field(&b->units[g->unit_slot]) &&
                   unit_in_attack_range(b, &b->units[g->unit_slot], &b->units[dead])) {
            unit_gain_sp_ex(b, ctx, g->unit_slot, e->p1, false);
            ctx->items_triggered++;
        }
    }
}

static void items_periodic_025_cb(ShBattle *b, uint32_t sched_id, int32_t fire_count, void *user_ctx) {
    (void)sched_id;
    ShCombatSystemsCtx *ctx = (ShCombatSystemsCtx *)user_ctx;
    if (!b || !ctx || b->finished) return;
    bool is_05 = (fire_count % 2) == 0;
    bool is_10 = (fire_count % 4) == 0;

    if (is_05) {
        for (int32_t i = 0; i < b->ally_count; i++) {
            int32_t s = b->ally_slots[i];
            if (valid_slot(b, s)) hammer_refresh_unit(b, ctx, s);
        }
    }

    for (int32_t i = 0; i < ctx->grant_count; i++) {
        ShItemGrantRuntime *g = &ctx->grants[i];
        if (!g->active || !valid_slot(b, g->unit_slot)) continue;
        int32_t us = g->unit_slot;
        ShUnit *u = &b->units[us];
        const ShItemRegEntry *e = find_item_entry(ctx->ds, g->item_id);
        if (!e) continue;

        /* 0.25s polls: Family Crest stealth growth, First Aid Kit */
        if (e->behavior == SH_IB_FAMILY_CREST) {
            if (g->deploy_seq != u->deploy_seq) { g->deploy_seq = u->deploy_seq; g->bonus = 0.0; }
            if (unit_on_field(u) && sh_csys_is_bond_member(ctx, us, SH_FBOND_SIRACUSA) &&
                (sh_unit_stats_fast(b, u)->flags & SH_FLAG_STEALTH) && g->bonus < e->p2) {
                g->bonus = fmin(e->p2, g->bonus + e->p1 * 0.25);
                uint32_t k = key_hash_fmt("item:crest", g->grant_id, 0);
                ShBuff bf;
                buff_init(&bf, k, INFINITY, SH_REFRESH_REPLACE, false);
                buff_set_add(&bf, SH_ADD_ATK_PCT, g->bonus);
                sh_unit_add_buff(b, u, &bf);
            }
        } else if (e->behavior == SH_IB_FIRST_AID && unit_on_field(u)) {
            for (int32_t j = 0; j < b->ally_count; j++) {
                int32_t as = b->ally_slots[j];
                if (!valid_slot(b, as) || b->units[as].player_idx != u->player_idx) continue;
                ShUnit *a = &b->units[as];
                if (!unit_is_op(a) || !unit_on_field(a) || !unit_in_attack_range(b, u, a)) continue;
                if (!(unit_hp_ratio(b, a) < e->p1)) continue;
                bool seen = false;
                for (int32_t si = 0; si < g->seen_ally_count; si++) if (g->seen_ally_ids[si] == a->id) { seen = true; break; }
                if (seen) continue;
                if (g->seen_ally_count < 16) g->seen_ally_ids[g->seen_ally_count++] = a->id;
                sh_heal_unit(b, us, as, sh_unit_stats_fast(b, a)->max_hp * e->p2, false);
                ctx->items_triggered++;
            }
        }

        /* 0.5s polls: Siracusa Suit side aura, Knight's Vow slow aura, Merc Tag, Unyielding Field/Sys, Pocket Watch, Leech Heart/Scythe */
        if (is_05) {
            if (e->behavior == SH_IB_SIRA_SUIT && unit_on_field(u)) {
                int32_t sr1, sc1, sr2, sc2;
                sh_rotate_offset(1, 0, (ShDir)u->dir, &sr1, &sc1);
                sh_rotate_offset(-1, 0, (ShDir)u->dir, &sr2, &sc2);
                int32_t sides[2][2] = { { u->tile_r + sr1, u->tile_c + sc1 }, { u->tile_r + sr2, u->tile_c + sc2 } };
                uint32_t ks = key_hash_fmt("item:sirasuit", g->grant_id, 0);
                for (int32_t si = 0; si < 2; si++) {
                    int32_t as = ally_op_at_tile(b, sides[si][0], sides[si][1]);
                    if (as >= 0 && b->units[as].player_idx == u->player_idx) {
                        ShBuff bf;
                        buff_init(&bf, ks, 0.6, SH_REFRESH_REPLACE, false);
                        buff_set_add(&bf, SH_ADD_ASPD, e->p1);
                        sh_unit_add_buff(b, &b->units[as], &bf);
                    }
                }
            } else if (e->behavior == SH_IB_KNIGHT_VOW && b->time < g->until && unit_on_field(u)) {
                uint32_t ka = key_hash_fmt("item:kvow:aura", g->grant_id, 0);
                for (int32_t ei = 0; ei < b->enemy_count; ei++) {
                    int32_t es = b->enemy_slots[ei];
                    if (!valid_slot(b, es) || !b->units[es].alive || !unit_in_attack_range(b, u, &b->units[es])) continue;
                    const ShUnitBase *eb = sh_unit_base_ro(b, &b->units[es]);
                    double base_aspd = eb ? eb->aspd : 100.0;
                    ShBuff bf;
                    buff_init(&bf, ka, 0.6, SH_REFRESH_REPLACE, false);
                    buff_set_add(&bf, SH_ADD_ASPD, -(1.0 - e->p3) * base_aspd);
                    buff_set_mul(&bf, SH_MUL_MOVE, e->p4);
                    sh_unit_add_buff(b, &b->units[es], &bf);
                }
            } else if (e->behavior == SH_IB_MERC_TAG && valid_player(b, u->player_idx)) {
                int32_t cap = (int32_t)floor(e->p3 + SH_CSYS_EPS);
                int32_t n = sh_csys_active_bond_count(ctx, u->player_idx);
                if (n > cap) n = cap;
                uint32_t km = key_hash_fmt("item:merctag", g->grant_id, 0);
                if (n > 0) {
                    ShBuff bf;
                    buff_init(&bf, km, INFINITY, SH_REFRESH_REPLACE, true);
                    buff_set_add(&bf, SH_ADD_ATK_PCT, e->p1 * (double)n);
                    buff_set_add(&bf, SH_ADD_HP_PCT, e->p2 * (double)n);
                    add_passive_buff(b, u, km, &bf);
                } else {
                    remove_buff_by_key(b, u, km);
                }
            } else if (e->behavior == SH_IB_UNYIELD_FIELD || e->behavior == SH_IB_UNYIELD_SYS) {
                int32_t n = unit_on_field(u) ? u->blocking_count : 0;
                uint32_t ku = key_hash_fmt("item:unyield:cell", g->grant_id, 0);
                if (n > 0) {
                    ShBuff bf;
                    buff_init(&bf, ku, INFINITY, SH_REFRESH_REPLACE, true);
                    buff_set_add(&bf, SH_ADD_HP_PCT, e->p2 * (double)n);
                    buff_set_add(&bf, SH_ADD_DEF_PCT, e->p3 * (double)n);
                    add_passive_buff(b, u, ku, &bf);
                } else {
                    remove_buff_by_key(b, u, ku);
                }
            } else if (e->behavior == SH_IB_POCKET_WATCH) {
                uint32_t kw = key_hash_fmt("item:watch:slow", g->grant_id, 0);
                if (unit_skill_active(b, ctx, us)) {
                    const ShUnitBase *ub = sh_unit_base_ro(b, u);
                    ShBuff bf;
                    buff_init(&bf, kw, 0.6, SH_REFRESH_REPLACE, false);
                    buff_set_add(&bf, SH_ADD_ASPD, (ub ? ub->aspd : 100.0) * e->p3);
                    sh_unit_add_buff(b, u, &bf);
                } else {
                    remove_buff_by_key(b, u, kw);
                }
            } else if (e->behavior == SH_IB_LEECH_HEART || e->behavior == SH_IB_LEECH_SCYTHE) {
                bool dbl = (e->behavior == SH_IB_LEECH_SCYTHE) && unit_skill_active(b, ctx, us);
                double mul = dbl ? 2.0 : 1.0;
                double atk = (e->behavior == SH_IB_LEECH_SCYTHE) ? e->p2 : e->p1;
                double aspd = (e->behavior == SH_IB_LEECH_SCYTHE) ? e->p3 : e->p2;
                uint32_t kc = key_hash_fmt("item:leech:core", g->grant_id, 0);
                ShBuff bf;
                buff_init(&bf, kc, INFINITY, SH_REFRESH_REPLACE, true);
                buff_set_add(&bf, SH_ADD_ATK_PCT, atk * mul);
                buff_set_add(&bf, SH_ADD_ASPD, aspd * mul);
                add_passive_buff(b, u, kc, &bf);
                uint32_t kn = key_hash_fmt("item:leech:noheal", g->grant_id, 0);
                if (dbl) {
                    ShBuff bfn;
                    buff_init(&bfn, kn, 0.6, SH_REFRESH_REPLACE, false);
                    bfn.flags = SH_FLAG_NO_HEAL;
                    sh_unit_add_buff(b, u, &bfn);
                } else {
                    remove_buff_by_key(b, u, kn);
                }
            }
        }

        /* 1.0s polls: Originium Solvent, Pegasus Helm, Kjerag Tears, Turbo Glove, Leech Heart/Scythe drain */
        if (is_10 && unit_on_field(u)) {
            if (e->behavior == SH_IB_SOLVENT) {
                sh_csys_deal_damage(b, ctx, us, us, e->p1, SH_DMG_TRUE, SH_CDMG_PERIODIC | SH_CDMG_SOURCELESS);
                for (int32_t j = 0; j < b->ally_count; j++) {
                    int32_t as = b->ally_slots[j];
                    if (as == us || !valid_slot(b, as) || !b->units[as].alive || !ctx->units[as].is_enemy_record) continue;
                    if (b->time - ctx->units[as].solvent_at < 1.0 - 1e-6) continue;
                    ctx->units[as].solvent_at = b->time;
                    sh_csys_deal_damage(b, ctx, -1, as, e->p1, SH_DMG_TRUE, SH_CDMG_PERIODIC | SH_CDMG_SOURCELESS);
                }
                ctx->items_triggered++;
            } else if (e->behavior == SH_IB_PEGASUS_HELM && e->partner_key && sh_csys_carries_item(ctx, us, e->partner_key)) {
                sh_heal_unit(b, us, us, sh_unit_stats_fast(b, u)->max_hp * e->p1, false);
                ctx->items_triggered++;
            } else if (e->behavior == SH_IB_KJERAG_TEARS && sh_csys_is_bond_member(ctx, us, SH_FBOND_KJERAG)) {
                double sc = (e->partner_key && sh_csys_carries_item(ctx, us, e->partner_key)) ? e->p3 : e->p2;
                double dmg = sh_unit_stats_fast(b, u)->atk * sc;
                for (int32_t ei = 0; ei < b->enemy_count; ei++) {
                    int32_t es = b->enemy_slots[ei];
                    if (!valid_slot(b, es) || !b->units[es].alive) continue;
                    if (!unit_in_attack_range(b, u, &b->units[es])) continue;
                    if (sh_unit_stats_fast(b, &b->units[es])->flags & (SH_FLAG_COLD | SH_FLAG_FREEZE)) {
                        sh_csys_deal_damage(b, ctx, us, es, dmg, SH_DMG_ARTS, SH_CDMG_PROC_ITEM);
                        ctx->items_triggered++;
                    }
                }
            } else if (e->behavior == SH_IB_TURBO_GLOVE && !g->lent) {
                if (g->deploy_seq != u->deploy_seq) { g->deploy_seq = u->deploy_seq; g->stacks = 0; }
                int32_t cap = (int32_t)floor(e->p2 + SH_CSYS_EPS);
                if (g->stacks < cap) {
                    g->stacks++;
                    uint32_t kg = key_hash_fmt("item:glove", g->grant_id, 0);
                    ShBuff bf;
                    buff_init(&bf, kg, INFINITY, SH_REFRESH_REPLACE, true);
                    buff_set_add(&bf, SH_ADD_ASPD, e->p1 * (double)g->stacks);
                    add_passive_buff(b, u, kg, &bf);
                    ctx->items_triggered++;
                }
            } else if (e->behavior == SH_IB_LEECH_HEART || e->behavior == SH_IB_LEECH_SCYTHE) {
                bool dbl = (e->behavior == SH_IB_LEECH_SCYTHE) && unit_skill_active(b, ctx, us);
                double ratio = (e->behavior == SH_IB_LEECH_SCYTHE) ? e->p4 : e->p3;
                double want = sh_unit_stats_fast(b, u)->max_hp * ratio * (dbl ? 2.0 : 1.0);
                double room = u->hp - 1.0;
                if (room > 0.0) sh_deal_hp_lose(b, us, us, fmin(want, room));
            }
        }
    }
}

static void lend_expire_cb(ShBattle *b, uint32_t sched_id, int32_t fire_count, void *user_ctx) {
    (void)fire_count;
    ShCombatSystemsCtx *ctx = (ShCombatSystemsCtx *)user_ctx;
    if (!b || !ctx) return;
    for (int32_t i = 0; i < ctx->grant_count; i++) {
        if (ctx->grants[i].active && ctx->grants[i].lent && ctx->grants[i].lend_sched_id == sched_id) {
            sh_items_full_dispose_grant(b, ctx, ctx->grants[i].grant_id);
            break;
        }
    }
}

static void grant_track_buff(ShItemGrantRuntime *g, int32_t slot, uint32_t key_hash) {
    if (!g || g->buff_count >= SH_CSYS_MAX_GRANT_BUFFS) return;
    for (int32_t i = 0; i < g->buff_count; i++) {
        if (g->buff_slots[i] == slot && g->buff_keys[i] == key_hash) return;
    }
    g->buff_slots[g->buff_count] = slot;
    g->buff_keys[g->buff_count] = key_hash;
    g->buff_count++;
}

int32_t sh_items_full_install_item(
    ShBattle *b, ShCombatSystemsCtx *ctx, int32_t unit_slot,
    const char *item_id, bool lent) {
    if (!b || !ctx || !valid_slot(b, unit_slot) || !item_id || !*item_id) return -1;
    ShUnit *u = &b->units[unit_slot];
    if (!unit_is_op(u)) return -1;
    const ShItemRegEntry *e = find_item_entry(ctx->ds, item_id);
    if (!e) return -1;

    /* Find free grant slot */
    int32_t gi = -1;
    for (int32_t i = 0; i < ctx->grant_count; i++) {
        if (!ctx->grants[i].active) { gi = i; break; }
    }
    if (gi < 0) {
        if (ctx->grant_count >= SH_CSYS_MAX_ITEM_GRANTS) return -1;
        gi = ctx->grant_count++;
    }

    ShItemGrantRuntime *g = &ctx->grants[gi];
    memset(g, 0, sizeof(*g));
    g->active = true;
    g->lent = lent;
    g->grant_id = ++ctx->next_grant_id;
    g->unit_slot = unit_slot;
    g->deploy_seq = -1;
    g->ready_at = -1e9;
    g->until = -1e9;
    copy_cstr(g->item_id, sizeof(g->item_id), item_id);
    strip_ab_suffix(item_id, g->base_key, sizeof(g->base_key));
    copy_cstr(g->effect_id, sizeof(g->effect_id), e->effect_id);

    /* Apply standard STAT_BUFFS (directMods + flat stats) */
    if (e->atk_pct != 0.0 || e->def_pct != 0.0 || e->hp_pct != 0.0 || e->aspd != 0.0 ||
        e->res_flat != 0.0 || e->redeploy_delta != 0.0 || e->sp_recovery_flat != 0.0 ||
        e->res_ignore_pct != 0.0 || e->taunt != 0.0) {
        uint32_t ks = key_hash_fmt_str("item:stat", g->item_id, g->grant_id);
        ShBuff bf;
        buff_init(&bf, ks, INFINITY, SH_REFRESH_REPLACE, true);
        if (e->atk_pct != 0.0) buff_set_add(&bf, SH_ADD_ATK_PCT, e->atk_pct);
        if (e->def_pct != 0.0) buff_set_add(&bf, SH_ADD_DEF_PCT, e->def_pct);
        if (e->hp_pct != 0.0) buff_set_add(&bf, SH_ADD_HP_PCT, fmax(-0.99, e->hp_pct));
        if (e->aspd != 0.0) buff_set_add(&bf, SH_ADD_ASPD, e->aspd);
        if (e->res_flat != 0.0) buff_set_add(&bf, SH_ADD_RES_FLAT, e->res_flat);
        if (e->redeploy_delta != 0.0) buff_set_mul(&bf, SH_MUL_REDEPLOY, clamp_min0(1.0 + e->redeploy_delta));
        if (e->sp_recovery_flat != 0.0) buff_set_add(&bf, SH_ADD_SP_RECOVERY_FLAT, e->sp_recovery_flat);
        if (e->res_ignore_pct != 0.0) buff_set_add(&bf, SH_ADD_RES_IGNORE_PCT, e->res_ignore_pct);
        if (e->taunt != 0.0) buff_set_add(&bf, SH_ADD_TAUNT, e->taunt);
        add_passive_buff(b, u, ks, &bf);
        grant_track_buff(g, unit_slot, ks);
    }

    /* Behavior-specific immediate setup */
    ShCsysUnitRuntime *ur = &ctx->units[unit_slot];
    uint32_t hbit = hammer_bit_of_behavior(e->behavior);
    if (hbit != 0u) {
        for (int32_t ht = 0; ht < SH_HAM_COUNT; ht++) {
            if (hbit & (UINT32_C(1) << (unsigned int)ht)) {
                ur->hammer_own[ht]++;
                if (ht == SH_HAM_BURN && ur->hammer_burn_scale <= 0.0) ur->hammer_burn_scale = e->p1;
                if (ht == SH_HAM_UNDYING && ur->hammer_undying_dur <= 0.0) ur->hammer_undying_dur = e->p1;
                if (ht == SH_HAM_ASPD && ur->hammer_aspd_val <= 0.0) ur->hammer_aspd_val = e->p1;
                if (ht == SH_HAM_TREMBLE && ur->hammer_tremble_prob <= 0.0) {
                    ur->hammer_tremble_prob = e->p1;
                    ur->hammer_tremble_dur = e->p2;
                }
                if (ht == SH_HAM_PALSY && ur->hammer_palsy_prob <= 0.0) {
                    ur->hammer_palsy_prob = e->p1;
                    ur->hammer_palsy_def_pen = e->p2;
                    ur->hammer_palsy_res_pen = e->p3;
                }
            }
        }
        for (int32_t p = 0; p < SH_MAX_PLAYERS; p++) ctx->players[p].field_hammer_at = -1e9;
        hammer_refresh_unit(b, ctx, unit_slot);
    } else if (e->behavior == SH_IB_STEAM_HEART || e->behavior == SH_IB_ULTIMATE_HAMMER) {
        ur->hammer_steam++;
        if (e->behavior == SH_IB_ULTIMATE_HAMMER) {
            ur->hammer_regulation = true;
            ur->hammer_atk_per_hammer = e->p4;
            if (ur->hammer_palsy_prob <= 0.0) { ur->hammer_palsy_prob = e->p5; ur->hammer_palsy_def_pen = 0.30; ur->hammer_palsy_res_pen = 0.30; }
        }
        if (ur->hammer_burn_scale <= 0.0) ur->hammer_burn_scale = e->p1;
        if (ur->hammer_undying_dur <= 0.0) ur->hammer_undying_dur = e->p2;
        if (ur->hammer_aspd_val <= 0.0) ur->hammer_aspd_val = e->p3;
        if (ur->hammer_tremble_prob <= 0.0) { ur->hammer_tremble_prob = 0.10; ur->hammer_tremble_dur = 2.0; }
        hammer_refresh_unit(b, ctx, unit_slot);
    } else if (e->behavior == SH_IB_GOLIATH_HELM) {
        uint32_t kh = key_hash_fmt("item:goliath:hp", g->grant_id, 0);
        ShBuff bf;
        buff_init(&bf, kh, INFINITY, SH_REFRESH_REPLACE, true);
        buff_set_add(&bf, SH_ADD_HP_PCT, e->p1);
        add_passive_buff(b, u, kh, &bf);
        grant_track_buff(g, unit_slot, kh);
    } else if (e->behavior == SH_IB_YAN_CAULDRON) {
        if (sh_csys_is_bond_member(ctx, unit_slot, SH_FBOND_YAN) && valid_player(b, u->player_idx)) {
            int32_t cap = (int32_t)floor(e->p2 + SH_CSYS_EPS);
            int32_t k = ctx->players[u->player_idx].spec.gained_chess_round;
            if (k > cap) k = cap;
            if (k > 0) {
                uint32_t ky = key_hash_fmt("item:yancauldron", g->grant_id, 0);
                ShBuff bf;
                buff_init(&bf, ky, INFINITY, SH_REFRESH_REPLACE, true);
                buff_set_add(&bf, SH_ADD_ASPD, e->p1 * (double)k);
                add_passive_buff(b, u, ky, &bf);
                grant_track_buff(g, unit_slot, ky);
            }
        }
    } else if (e->behavior == SH_IB_SAND_COMPASS && unit_on_field(u)) {
        unit_gain_sp_ex(b, ctx, unit_slot, e->p1, true);
    } else if (e->behavior == SH_IB_RAINBOW_DRINK) {
        uint32_t kr = key_hash_fmt("item:rainbow", g->grant_id, 0);
        ShBuff bf;
        buff_init(&bf, kr, INFINITY, SH_REFRESH_REPLACE, true);
        buff_set_add(&bf, SH_ADD_HP_REGEN, e->p1);
        bf.flags = SH_FLAG_NO_HEAL;
        add_passive_buff(b, u, kr, &bf);
        grant_track_buff(g, unit_slot, kr);
    } else if (e->behavior == SH_IB_SNOW_ROBE) {
        uint32_t ks = key_hash_fmt("item:snowrobe", g->grant_id, 0);
        ShBuff bf;
        buff_init(&bf, ks, INFINITY, SH_REFRESH_REPLACE, true);
        buff_set_add(&bf, SH_ADD_BLOCK_CNT, e->p1);
        buff_set_add(&bf, SH_ADD_TAUNT, e->p2);
        add_passive_buff(b, u, ks, &bf);
        grant_track_buff(g, unit_slot, ks);
    } else if (e->behavior == SH_IB_URSUS_RESP) {
        uint32_t kb = key_hash_fmt("item:breath", g->grant_id, 0);
        if (lent || unit_on_field(u)) {
            g->stacks = 1;
            g->deploy_seq = u->deploy_seq;
            ShBuff bf;
            buff_init(&bf, kb, INFINITY, SH_REFRESH_REPLACE, true);
            buff_set_add(&bf, SH_ADD_BLOCK_CNT, e->p1);
            buff_set_add(&bf, SH_ADD_ATK_PCT, e->p2);
            add_passive_buff(b, u, kb, &bf);
            grant_track_buff(g, unit_slot, kb);
        }
    } else if (e->behavior == SH_IB_POCKET_WATCH) {
        if (ur->skill_rt) {
            sh_skill_rt_set_cost_mul(ur->skill_rt, b, u, ur->skill_rt->sp_cost_mul * e->p1);
        } else if (u->has_skill && u->ally_idx >= 0 && b->ally_ranges) {
            ShSkill *sk = &b->ally_ranges[u->ally_idx].skill;
            double raw = floor(sk->sp_cost * e->p1);
            sk->sp_cost = fmax(e->p2, raw);
        }
    } else if (e->behavior == SH_IB_UNYIELD_FIELD || e->behavior == SH_IB_UNYIELD_SYS) {
        uint32_t kb = key_hash_fmt("item:unyield:blk", g->grant_id, 0);
        ShBuff bf;
        buff_init(&bf, kb, INFINITY, SH_REFRESH_REPLACE, true);
        buff_set_add(&bf, SH_ADD_BLOCK_CNT, e->p1);
        add_passive_buff(b, u, kb, &bf);
        grant_track_buff(g, unit_slot, kb);
    } else if (e->behavior == SH_IB_PEGASUS_GLORY) {
        uint32_t kr = key_hash_fmt("item:pegasus:regen", g->grant_id, 0);
        ShBuff bf;
        buff_init(&bf, kr, INFINITY, SH_REFRESH_REPLACE, true);
        buff_set_add(&bf, SH_ADD_HP_REGEN_RATIO, e->p2);
        add_passive_buff(b, u, kr, &bf);
        grant_track_buff(g, unit_slot, kr);
    } else if (e->behavior == SH_IB_BOND_EMBLEM) {
        if (ctx->ds) {
            int32_t di = sh_data_find_item(ctx->ds, item_id);
            if (di >= 0 && ctx->ds->items[di].give_bond_id[0] != '\0') {
                int32_t bid = sh_bonds_full_id_from_name(ctx->ds->items[di].give_bond_id);
                if (bid >= 0) ur->emblem_bond_mask |= SH_FBOND_BIT(bid);
            }
        }
    }

    return g->grant_id;
}

bool sh_items_full_dispose_grant(ShBattle *b, ShCombatSystemsCtx *ctx, int32_t grant_id) {
    if (!b || !ctx || grant_id <= 0) return false;
    for (int32_t i = 0; i < ctx->grant_count; i++) {
        ShItemGrantRuntime *g = &ctx->grants[i];
        if (!g->active || g->grant_id != grant_id) continue;
        g->active = false;
        if (g->lend_sched_id > 0 && ctx->bus) sh_sched_cancel(ctx->bus, g->lend_sched_id);
        for (int32_t j = 0; j < g->buff_count; j++) {
            if (valid_slot(b, g->buff_slots[j])) {
                remove_buff_by_key(b, &b->units[g->buff_slots[j]], g->buff_keys[j]);
            }
        }
        /* Release hammer / steam counts */
        const ShItemRegEntry *e = find_item_entry(ctx->ds, g->item_id);
        if (e && valid_slot(b, g->unit_slot)) {
            ShCsysUnitRuntime *ur = &ctx->units[g->unit_slot];
            uint32_t hbit = hammer_bit_of_behavior(e->behavior);
            if (hbit != 0u) {
                for (int32_t ht = 0; ht < SH_HAM_COUNT; ht++) {
                    if ((hbit & (UINT32_C(1) << (unsigned int)ht)) && ur->hammer_own[ht] > 0) ur->hammer_own[ht]--;
                }
                hammer_refresh_unit(b, ctx, g->unit_slot);
            } else if (e->behavior == SH_IB_STEAM_HEART || e->behavior == SH_IB_ULTIMATE_HAMMER) {
                if (ur->hammer_steam > 0) ur->hammer_steam--;
                if (ur->hammer_steam == 0) ur->hammer_regulation = false;
                hammer_refresh_unit(b, ctx, g->unit_slot);
            } else if (e->behavior == SH_IB_POCKET_WATCH && ur->skill_rt && e->p1 > 0.0) {
                sh_skill_rt_set_cost_mul(ur->skill_rt, b, &b->units[g->unit_slot], ur->skill_rt->sp_cost_mul / e->p1);
            }
        }
        return true;
    }
    return false;
}

int32_t sh_items_full_lend_effects(
    ShBattle *b, ShCombatSystemsCtx *ctx, int32_t from_slot, int32_t to_slot,
    int32_t max_tier, double duration) {
    if (!b || !ctx || !valid_slot(b, from_slot) || !valid_slot(b, to_slot) || from_slot == to_slot) return 0;
    if (!unit_is_op(&b->units[from_slot]) || !unit_is_op(&b->units[to_slot]) || !b->units[to_slot].alive) return 0;
    if (!(duration > 0.0)) return 0;

    int32_t lent_n = 0;
    const ShCsysUnitRuntime *fr = &ctx->units[from_slot];
    for (int32_t i = 0; i < fr->item_count; i++) {
        const char *id = fr->item_ids[i];
        const ShItemRegEntry *e = find_item_entry(ctx->ds, id);
        if (!e || e->tier > max_tier) continue;

        /* Refresh existing lent grant of same item_id on to_slot, or create new */
        ShItemGrantRuntime *existing = NULL;
        for (int32_t gi = 0; gi < ctx->grant_count; gi++) {
            if (ctx->grants[gi].active && ctx->grants[gi].lent &&
                ctx->grants[gi].unit_slot == to_slot && strcmp(ctx->grants[gi].item_id, id) == 0) {
                existing = &ctx->grants[gi];
                break;
            }
        }
        if (!existing) {
            int32_t gid = sh_items_full_install_item(b, ctx, to_slot, id, true);
            if (gid < 0) continue;
            for (int32_t gi = 0; gi < ctx->grant_count; gi++) {
                if (ctx->grants[gi].active && ctx->grants[gi].grant_id == gid) { existing = &ctx->grants[gi]; break; }
            }
            ctx->lend_grants_created++;
        }
        if (!existing) continue;
        if (existing->lend_sched_id > 0 && ctx->bus) sh_sched_cancel(ctx->bus, existing->lend_sched_id);
        existing->lend_until = b->time + duration;
        existing->lend_sched_id = ctx->bus ? sh_sched_after(ctx->bus, b->time, duration, lend_expire_cb, ctx, to_slot, false) : 0u;
        lent_n++;
    }
    return lent_n;
}

static void on_items_battle_start(ShBattle *b, ShHookCtx *hctx, void *user_ctx) {
    (void)hctx;
    ShCombatSystemsCtx *ctx = (ShCombatSystemsCtx *)user_ctx;
    if (!b || !ctx) return;
    for (int32_t p = 0; p < SH_MAX_PLAYERS; p++) ctx->players[p].field_hammer_at = -1e9;
    for (int32_t i = 0; i < b->ally_count; i++) {
        int32_t s = b->ally_slots[i];
        if (!valid_slot(b, s) || !unit_is_op(&b->units[s])) continue;
        ShCsysUnitRuntime *ur = &ctx->units[s];
        if (ur->hammer_steam > 0 || ur->hammer_own[SH_HAM_ASPD] > 0) {
            hammer_refresh_unit(b, ctx, s);
        }
    }
}

bool sh_items_full_attach(ShBattle *b, const ShDataStore *ds, ShCombatSystemsCtx *ctx) {
    (void)ds;
    if (!b || !ctx || !ctx->bus) return false;
    if (ctx->items_attached) return true;
    ctx->items_attached = true;

    for (int32_t p = 0; p < SH_MAX_PLAYERS; p++) ctx->players[p].field_hammer_at = -1e9;

    /* Install all configured equipped items on allies */
    for (int32_t i = 0; i < b->ally_count; i++) {
        int32_t s = b->ally_slots[i];
        if (!valid_slot(b, s) || !unit_is_op(&b->units[s])) continue;
        for (int32_t j = 0; j < ctx->units[s].item_count; j++) {
            sh_items_full_install_item(b, ctx, s, ctx->units[s].item_ids[j], false);
        }
    }

    sh_hooks_on(ctx->bus, SH_HOOK_BATTLE_START, on_items_battle_start, ctx, 0, -1, false);
    sh_hooks_on(ctx->bus, SH_HOOK_FATAL, on_items_fatal_knight_vow, ctx, SH_CSYS_PRIO_KNIGHT_VOW, -1, false);
    sh_hooks_on(ctx->bus, SH_HOOK_FATAL, on_items_undying_held, ctx, SH_CSYS_PRIO_UNDYING_HELD, -1, false);
    sh_hooks_on(ctx->bus, SH_HOOK_FATAL, on_items_fatal_hammer_lock, ctx, SH_CSYS_PRIO_ITEM_REVIVE, -1, false);
    sh_hooks_on(ctx->bus, SH_HOOK_DEATH, on_items_death_m3_cocoon, ctx, SH_CSYS_PRIO_ITEM_RESPAWN - 20, -1, false);
    sh_hooks_on(ctx->bus, SH_HOOK_DEATH, on_items_death_other, ctx, 0, -1, false);
    sh_hooks_on(ctx->bus, SH_HOOK_DEPLOY, on_items_deploy, ctx, 0, -1, false);
    sh_hooks_on(ctx->bus, SH_HOOK_ATTACK, on_items_attack, ctx, 0, -1, false);
    sh_hooks_on(ctx->bus, SH_HOOK_HIT, on_items_hit_weakness, ctx, SH_CSYS_PRIO_WEAKNESS_HIT, -1, false);
    sh_hooks_on(ctx->bus, SH_HOOK_HIT, on_items_hit, ctx, 0, -1, false);
    sh_hooks_on(ctx->bus, SH_HOOK_HIT, on_items_hit_flat_reduce, ctx, SH_CSYS_PRIO_ITEM_FLAT_REDUCE, -1, false);
    sh_hooks_on(ctx->bus, SH_HOOK_DAMAGE_BEFORE_APPLY, on_items_damage_before_apply, ctx, 0, -1, false);
    sh_hooks_on(ctx->bus, SH_HOOK_DAMAGED, on_items_damaged, ctx, 0, -1, false);
    sh_hooks_on(ctx->bus, SH_HOOK_SKILL_START, on_items_skill_start, ctx, 0, -1, false);
    sh_hooks_on(ctx->bus, SH_HOOK_SKILL_END, on_items_skill_end, ctx, 0, -1, false);
    sh_hooks_on(ctx->bus, SH_HOOK_AMMO_USED, on_items_ammo_used, ctx, 0, -1, false);
    sh_hooks_on(ctx->bus, SH_HOOK_HEAL, on_items_heal, ctx, 0, -1, false);
    sh_hooks_on(ctx->bus, SH_HOOK_BEFORE_STATUS, on_items_before_status, ctx, 0, -1, false);
    sh_hooks_on(ctx->bus, SH_HOOK_STATUS_APPLIED, on_items_status_applied, ctx, 0, -1, false);

    sh_sched_every(ctx->bus, b->time, 0.25, items_periodic_025_cb, ctx, -1, false);
    return true;
}

/* =========================================================================
 * Part 3: Complete 1:1 Garrisons Combat Engine
 * (garrisons/battle.js & garrisons/regulation.js — all 34 effect keys)
 * ========================================================================= */

static const char *const k_garrison_effect_keys[] = {
    /* Standard garrisons/battle.js (19 keys) */
    "ADD_BOND",
    "GAIN_BUFF",
    "NONE",
    "attr_common_global_buff",
    "act1autochess_gar_event_useskill",
    "act1autochess_gar_event_selfkillenemy",
    "act1autochess_gar_event_selfdead",
    "act1autochess_gar_event_consume_ammo",
    "act1autochess_gar_event_enemy_abflag_inrange",
    "act1autochess_gar_event_recoverhp_enemy_abflag_inrange",
    "act2autochess_gar_event_onstart",
    "act2autochess_gar_event_allyenemy_sleepstun_inrange",
    "act1autochess_gar_event_addition_cnt",
    "act1autochess_gar_eff_attrByBond",
    "act1autochess_gar_eff_respawnTimeByBond",
    "act2autochess_gar_eff_attrByBond_add_onstart",
    "act2autochess_gar_eff_ab_damageScaleByBond",
    "act1autochess_gar_eff_attack_enemy",
    "act1autochess_gar_eff_chaos",
    /* Regulation garrisons/regulation.js (15 keys) */
    "act3autochess_gar_effect_addsp_inrange",
    "act3autochess_gar_effect_minus_respawn",
    "act3autochess_gar_effect_bondstackmax",
    "act3autochess_gar_effect_switchcharinhand[trigger]",
    "act3autochess_gar_effect_switchhand_triggergar",
    "act3autochess_gar_effect_ursusexbondcnt",
    "act3autochess_gar_effect_ex_bond_cnt",
    "act3autochess_gar_effect_firstdamgecold",
    "act3autochess_gar_effect_attackslow_inrange",
    "act3autochess_gar_effect_attrbybond_inrange",
    "act3autochess_gar_effect_block_eprecoverspeed_inrange",
    "act3autochess_gar_event_battlestart",
    "act3autochess_gar_event_onstart_inrange",
    "act1autochess_gar_event_enemykilled_inrange",
    "act3autochess_gar_event_enemy_epbreak_inrange",
};

static const int32_t k_garrison_effect_count =
    (int32_t)(sizeof(k_garrison_effect_keys) / sizeof(k_garrison_effect_keys[0]));

int32_t sh_garrisons_full_registered_count(void) {
    return k_garrison_effect_count;
}

bool sh_garrisons_full_has_handler(const char *effect_key) {
    if (!effect_key || !*effect_key) return false;
    for (int32_t i = 0; i < k_garrison_effect_count; i++) {
        if (strcmp(k_garrison_effect_keys[i], effect_key) == 0) return true;
    }
    return false;
}

/* Official garrison range grids (garrisons/regulation.js GRIDS) */
static int32_t garrison_grid_offsets(const char *range_id, int32_t out_rc[][2]) {
    if (!range_id || !*range_id || strcmp(range_id, "0-1") == 0) {
        out_rc[0][0] = 0; out_rc[0][1] = 0; return 1;
    }
    if (strcmp(range_id, "1-1") == 0) {
        out_rc[0][0] = 0; out_rc[0][1] = 0;
        out_rc[1][0] = 0; out_rc[1][1] = 1; return 2;
    }
    if (strcmp(range_id, "1-5") == 0) {
        out_rc[0][0] = 0; out_rc[0][1] = 1; return 1;
    }
    if (strcmp(range_id, "b-4") == 0) {
        out_rc[0][0] = 0; out_rc[0][1] = -1; return 1;
    }
    if (strcmp(range_id, "x-5") == 0) {
        static const int32_t pts[5][2] = { {1,0}, {0,-1}, {0,0}, {0,1}, {-1,0} };
        for (int32_t i = 0; i < 5; i++) { out_rc[i][0] = pts[i][0]; out_rc[i][1] = pts[i][1]; }
        return 5;
    }
    if (strcmp(range_id, "x-4") == 0) {
        static const int32_t pts[9][2] = {
            {-1,-1}, {-1,0}, {-1,1}, {0,-1}, {0,0}, {0,1}, {1,-1}, {1,0}, {1,1}
        };
        for (int32_t i = 0; i < 9; i++) { out_rc[i][0] = pts[i][0]; out_rc[i][1] = pts[i][1]; }
        return 9;
    }
    if (strcmp(range_id, "x-1") == 0) {
        static const int32_t pts[13][2] = {
            {2,0}, {1,-1}, {1,0}, {1,1}, {0,-2}, {0,-1}, {0,0}, {0,1}, {0,2},
            {-1,-1}, {-1,0}, {-1,1}, {-2,0}
        };
        for (int32_t i = 0; i < 13; i++) { out_rc[i][0] = pts[i][0]; out_rc[i][1] = pts[i][1]; }
        return 13;
    }
    return 0;
}

static bool target_in_garrison_range(const ShBattle *b, const ShGarrisonRuntime *gr, const ShUnit *target) {
    if (!b || !gr || !target || !valid_slot(b, gr->spec.unit_slot)) return false;
    const ShFullGarrisonSpec *sp = &gr->spec;
    if (sp->use_global_range) return true;
    ShUnit *u = (ShUnit *)&b->units[sp->unit_slot];
    if (sp->use_attack_range || sp->range_id[0] == '\0') {
        return unit_in_attack_range(b, u, target);
    }
    int32_t offs[16][2];
    int32_t n = garrison_grid_offsets(sp->range_id, offs);
    int32_t tr = target->tile_r, tc = target->tile_c;
    for (int32_t i = 0; i < n; i++) {
        int32_t rr = 0, rc = 0;
        sh_rotate_offset(offs[i][0], offs[i][1], (ShDir)u->dir, &rr, &rc);
        int32_t ar = u->tile_r + rr, ac = u->tile_c + rc;
        if (sp->exclude_self && ar == u->tile_r && ac == u->tile_c) continue;
        if (ar == tr && ac == tc) return true;
    }
    return false;
}

static int32_t garrison_steps(const ShBattle *b, const ShCombatSystemsCtx *ctx, const ShGarrisonRuntime *gr) {
    if (!b || !ctx || !gr || !valid_slot(b, gr->spec.unit_slot)) return 0;
    int32_t pidx = b->units[gr->spec.unit_slot].player_idx;
    if (!valid_player(b, pidx)) return 0;
    double div = gr->spec.divide_num >= 1.0 ? gr->spec.divide_num : 1.0;
    int32_t sum = 0;
    for (int32_t bi = 0; bi < (int32_t)SH_FBOND_COUNT; bi++) {
        if ((gr->spec.bond_mask & SH_FBOND_BIT(bi)) == 0u) continue;
        if (sh_csys_bond_active(ctx, pidx, (ShFullBondId)bi)) {
            sum += sh_csys_bond_layers(ctx, pidx, (ShFullBondId)bi);
        }
    }
    return (int32_t)floor((double)sum / div + SH_CSYS_EPS);
}

static int32_t garrison_row_mates(const ShBattle *b, int32_t unit_slot) {
    if (!b || !valid_slot(b, unit_slot)) return 0;
    const ShUnit *u = &b->units[unit_slot];
    int32_t n = 0;
    for (int32_t i = 0; i < b->ally_count; i++) {
        int32_t s = b->ally_slots[i];
        if (!valid_slot(b, s)) continue;
        const ShUnit *a = &b->units[s];
        if (unit_is_op(a) && a->player_idx == u->player_idx && unit_on_field(a) && a->tile_r == u->tile_r) n++;
    }
    return n;
}

static bool garrison_cond_met(const ShBattle *b, const ShGarrisonRuntime *gr) {
    const ShFullGarrisonSpec *sp = &gr->spec;
    if (sp->cond_type == SH_GAR_COND_NONE) return true;
    if (!valid_slot(b, sp->unit_slot)) return false;
    if (sp->cond_type == SH_GAR_COND_SAME_ROW) {
        return garrison_row_mates(b, sp->unit_slot) >= sp->cond_count;
    }
    if (sp->cond_type == SH_GAR_COND_SAME_COL) {
        const ShUnit *u = &b->units[sp->unit_slot];
        int32_t n = 0;
        for (int32_t i = 0; i < b->ally_count; i++) {
            int32_t s = b->ally_slots[i];
            if (!valid_slot(b, s)) continue;
            const ShUnit *a = &b->units[s];
            if (unit_is_op(a) && a->player_idx == u->player_idx && unit_on_field(a) && a->tile_c == u->tile_c) n++;
        }
        return n >= sp->cond_count;
    }
    return true;
}

/* Forward decl for trigger_buff child execution */
static void garrison_run_child(ShBattle *b, ShCombatSystemsCtx *ctx, ShGarrisonRuntime *parent);

static int32_t garrison_fire_gain(ShBattle *b, ShCombatSystemsCtx *ctx, ShGarrisonRuntime *gr) {
    if (!b || !ctx || !gr || !gr->active || !valid_slot(b, gr->spec.unit_slot)) return 0;
    if (!garrison_cond_met(b, gr)) return 0;
    if (gr->spec.is_trigger_buff) {
        garrison_run_child(b, ctx, gr);
        return 0;
    }

    int32_t slot = gr->spec.unit_slot;
    int32_t pidx = b->units[slot].player_idx;
    if (!valid_player(b, pidx)) return 0;

    /* Compute amount */
    double amt_d = gr->spec.add_count;
    if (gr->spec.add_type == SH_GAR_AT_SAMEROW) {
        amt_d = (double)garrison_row_mates(b, slot) * (gr->spec.add_count > 0.0 ? gr->spec.add_count : 1.0);
    } else if (gr->spec.add_type == SH_GAR_AT_CHARLEVEL) {
        amt_d = (double)unit_tier(ctx, slot) * (gr->spec.add_count > 0.0 ? gr->spec.add_count : 1.0);
    }
    int32_t base_n = (int32_t)floor(amt_d + SH_CSYS_EPS);
    if (base_n <= 0) return 0;

    /* Target bond mask */
    uint64_t bmask = 0u;
    if (gr->spec.bond_type == SH_GAR_BT_SELF) {
        uint64_t own = unit_effective_own_bonds(ctx, slot);
        for (int32_t bi = 0; bi < (int32_t)SH_FBOND_COUNT; bi++) {
            if ((own & SH_FBOND_BIT(bi)) && sh_csys_bond_active(ctx, pidx, (ShFullBondId)bi)) {
                bmask |= SH_FBOND_BIT(bi);
            }
        }
    } else if (gr->spec.bond_type == SH_GAR_BT_ACTIVED_MAXSTACK) {
        ShFullBondId top = top_active_bond(ctx, pidx);
        if (top < SH_FBOND_COUNT) bmask = SH_FBOND_BIT(top);
    } else if (gr->spec.bond_type == SH_GAR_BT_ALL_IN_RANGE) {
        /* Grant to allies in bond_range_id (excluding self) */
        const char *rid = gr->spec.bond_range_id[0] ? gr->spec.bond_range_id : "b-4";
        int32_t offs[16][2];
        int32_t n_off = garrison_grid_offsets(rid, offs);
        const ShUnit *u = &b->units[slot];
        int32_t total = 0;
        for (int32_t i = 0; i < b->ally_count; i++) {
            int32_t as = b->ally_slots[i];
            if (as == slot || !valid_slot(b, as) || b->units[as].player_idx != pidx || !unit_on_field(&b->units[as])) continue;
            bool hit = false;
            for (int32_t oi = 0; oi < n_off; oi++) {
                int32_t rr = 0, rc = 0;
                sh_rotate_offset(offs[oi][0], offs[oi][1], (ShDir)u->dir, &rr, &rc);
                if (u->tile_r + rr == b->units[as].tile_r && u->tile_c + rc == b->units[as].tile_c) { hit = true; break; }
            }
            if (!hit) continue;
            uint64_t aown = unit_effective_own_bonds(ctx, as);
            for (int32_t bi = 0; bi < (int32_t)SH_FBOND_COUNT; bi++) {
                if ((aown & SH_FBOND_BIT(bi)) && sh_csys_bond_active(ctx, pidx, (ShFullBondId)bi)) {
                    total += sh_csys_add_bond_layers(b, ctx, pidx, (ShFullBondId)bi, base_n, slot, SH_CSYS_LAYER_GARRISON, true);
                }
            }
        }
        if (total > 0) ctx->garrisons_triggered++;
        return total;
    } else {
        bmask = gr->spec.bond_mask;
    }

    int32_t total_added = 0;
    bool whole_cap = (gr->spec.bond_type == SH_GAR_BT_ACTIVED_MAXSTACK && gr->cap > 0);
    for (int32_t bi = 0; bi < (int32_t)SH_FBOND_COUNT; bi++) {
        if ((bmask & SH_FBOND_BIT(bi)) == 0u) continue;
        int32_t n = base_n;
        if (whole_cap) {
            int32_t rem = gr->cap - gr->whole_used;
            if (rem <= 0) break;
            if (n > rem) n = rem;
        } else if (gr->cap > 0) {
            int32_t rem = gr->cap - gr->per_bond_used[bi];
            if (rem <= 0) continue;
            if (n > rem) n = rem;
        }
        int32_t added = gr->spec.add_as_temp
            ? sh_csys_add_temp_layers(b, ctx, pidx, (ShFullBondId)bi, n)
            : sh_csys_add_bond_layers(b, ctx, pidx, (ShFullBondId)bi, n, slot, SH_CSYS_LAYER_GARRISON, true);
        if (added > 0) {
            if (whole_cap) gr->whole_used += n;
            else gr->per_bond_used[bi] += n;
            total_added += added;
        }
    }
    if (total_added > 0) ctx->garrisons_triggered++;
    return total_added;
}

static void garrison_apply_stack_max(ShBattle *b, ShCombatSystemsCtx *ctx, ShGarrisonRuntime *gr) {
    if (gr->stack_applied || !valid_slot(b, gr->spec.unit_slot)) return;
    gr->stack_applied = true;
    int32_t host = gr->spec.unit_slot;
    int32_t pidx = b->units[host].player_idx;
    uint64_t mine = unit_effective_own_bonds(ctx, host);

    for (int32_t i = 0; i < b->ally_count; i++) {
        int32_t ts = b->ally_slots[i];
        if (!valid_slot(b, ts) || b->units[ts].player_idx != pidx || !unit_is_op(&b->units[ts]) || !unit_on_field(&b->units[ts])) continue;
        if (gr->spec.filter_bond_by_self && (ts == host || (unit_effective_own_bonds(ctx, ts) & mine) == 0u)) continue;
        if (gr->spec.filter_bond_mask != 0u) {
            bool any = false;
            for (int32_t bi = 0; bi < (int32_t)SH_FBOND_COUNT; bi++) {
                if ((gr->spec.filter_bond_mask & SH_FBOND_BIT(bi)) && sh_csys_is_bond_member(ctx, ts, (ShFullBondId)bi)) {
                    any = true; break;
                }
            }
            if (!any) continue;
        }
        if (!target_in_garrison_range(b, gr, &b->units[ts])) continue;
        for (int32_t gi = 0; gi < ctx->garrison_count; gi++) {
            ShGarrisonRuntime *inst = &ctx->garrisons[gi];
            if (!inst->active || inst->spec.unit_slot != ts || inst->cap <= 0) continue;
            if (gr->spec.has_max_add) inst->cap += (int32_t)floor(gr->spec.max_add + SH_CSYS_EPS);
            else if (gr->spec.has_max_factor) inst->cap = (int32_t)floor((double)inst->cap * (1.0 + gr->spec.max_factor) + SH_CSYS_EPS);
        }
    }
    ctx->garrisons_triggered++;
}

static void garrison_apply_respawn_cut_now(ShBattle *b, int32_t slot, double val, bool is_ratio) {
    if (!valid_slot(b, slot)) return;
    ShUnit *u = &b->units[slot];
    if (!isfinite(u->respawn_at)) return;
    if (is_ratio) {
        double rem = fmax(0.0, u->respawn_at - b->time);
        u->respawn_at = b->time + rem * val;
    } else {
        u->respawn_at = fmax(b->time, u->respawn_at - val);
    }
}

static void garrison_run_payload(ShBattle *b, ShCombatSystemsCtx *ctx, ShGarrisonRuntime *gr) {
    if (!b || !ctx || !gr || !valid_slot(b, gr->spec.unit_slot)) return;
    const char *ek = gr->spec.effect_key;
    int32_t host = gr->spec.unit_slot;
    int32_t pidx = b->units[host].player_idx;

    if (strcmp(ek, "act3autochess_gar_effect_addsp_inrange") == 0) {
        if (!(gr->spec.sp_grant > 0.0)) return;
        for (int32_t i = 0; i < b->ally_count; i++) {
            int32_t ts = b->ally_slots[i];
            if (!valid_slot(b, ts) || b->units[ts].player_idx != pidx || !unit_is_op(&b->units[ts]) || !unit_on_field(&b->units[ts])) continue;
            if (!target_in_garrison_range(b, gr, &b->units[ts])) continue;
            if (gr->spec.bond_mask != 0u) {
                bool ok = true;
                for (int32_t bi = 0; bi < (int32_t)SH_FBOND_COUNT; bi++) {
                    if ((gr->spec.bond_mask & SH_FBOND_BIT(bi)) && !sh_csys_is_bond_member(ctx, ts, (ShFullBondId)bi)) { ok = false; break; }
                }
                if (!ok) continue;
            }
            unit_gain_sp_ex(b, ctx, ts, gr->spec.sp_grant, false);
        }
        ctx->garrisons_triggered++;
    } else if (strcmp(ek, "act3autochess_gar_effect_minus_respawn") == 0) {
        for (int32_t i = 0; i < b->ally_count; i++) {
            int32_t ts = b->ally_slots[i];
            if (ts == host || !valid_slot(b, ts) || b->units[ts].player_idx != pidx || !unit_is_op(&b->units[ts])) continue;
            if (gr->spec.respawn_to_attack_range && !target_in_garrison_range(b, gr, &b->units[ts])) continue;
            if (unit_on_field(&b->units[ts])) {
                ctx->units[ts].has_respawn_cut = true;
                if (gr->spec.respawn_is_ratio) {
                    ctx->units[ts].respawn_cut_ratio = (ctx->units[ts].respawn_cut_ratio > 0.0 ? ctx->units[ts].respawn_cut_ratio : 1.0) * gr->spec.respawn_time;
                } else {
                    ctx->units[ts].respawn_cut_flat += gr->spec.respawn_time;
                }
            } else {
                garrison_apply_respawn_cut_now(b, ts, gr->spec.respawn_time, gr->spec.respawn_is_ratio);
            }
        }
        ctx->garrisons_triggered++;
    } else if (strcmp(ek, "act3autochess_gar_effect_bondstackmax") == 0) {
        garrison_apply_stack_max(b, ctx, gr);
    } else if (strcmp(ek, "act3autochess_gar_effect_attrbybond_inrange") == 0) {
        int32_t steps = garrison_steps(b, ctx, gr);
        if (steps <= 0 || !(gr->spec.duration > 0.0)) return;
        uint32_t ka = key_hash_fmt_str("gar:aura", gr->spec.garrison_id, host);
        for (int32_t i = 0; i < b->ally_count; i++) {
            int32_t ts = b->ally_slots[i];
            if (!valid_slot(b, ts) || b->units[ts].player_idx != pidx || !unit_is_op(&b->units[ts]) || !unit_on_field(&b->units[ts])) continue;
            if (!target_in_garrison_range(b, gr, &b->units[ts])) continue;
            ShBuff bf;
            buff_init(&bf, ka, gr->spec.duration, SH_REFRESH_REPLACE, false);
            if (gr->spec.aspd != 0.0) buff_set_add(&bf, SH_ADD_ASPD, gr->spec.aspd * (double)steps);
            if (gr->spec.atk != 0.0) buff_set_add(&bf, SH_ADD_ATK_PCT, gr->spec.atk * (double)steps);
            sh_unit_add_buff(b, &b->units[ts], &bf);
        }
        ctx->garrisons_triggered++;
    } else if (strcmp(ek, "act3autochess_gar_effect_switchcharinhand[trigger]") == 0) {
        csys_bench_switch(b, ctx, host, SH_FBOND_COUNT, gr->spec.filter_bond_mask, false, false);
        ctx->garrisons_triggered++;
    }
}

static void garrison_run_child(ShBattle *b, ShCombatSystemsCtx *ctx, ShGarrisonRuntime *parent) {
    for (int32_t i = 0; i < ctx->garrison_count; i++) {
        ShGarrisonRuntime *c = &ctx->garrisons[i];
        if (!c->active || c->spec.unit_slot != parent->spec.unit_slot) continue;
        bool match_id = parent->spec.child_garrison_id[0] && strcmp(c->spec.garrison_id, parent->spec.child_garrison_id) == 0;
        bool match_ek = parent->spec.child_effect_key[0] && strcmp(c->spec.effect_key, parent->spec.child_effect_key) == 0;
        if (match_id || match_ek) {
            garrison_run_payload(b, ctx, c);
            return;
        }
    }
}

double sh_csys_ursus_temp_extra(const ShBattle *b, const ShCombatSystemsCtx *ctx, int32_t player_idx) {
    if (!b || !ctx || !valid_player(b, player_idx)) return 0.0;
    int32_t distinct_ursus = 0;
    int32_t seen_base[SH_MAX_ALLIES];
    for (int32_t i = 0; i < b->ally_count; i++) {
        int32_t s = b->ally_slots[i];
        if (!valid_slot(b, s) || b->units[s].player_idx != player_idx || !unit_is_op(&b->units[s]) || !unit_on_field(&b->units[s])) continue;
        if ((unit_effective_own_bonds(ctx, s) & SH_FBOND_BIT(SH_FBOND_URSUS)) == 0u) continue;
        int32_t bid = ctx->units[s].base_chess_id > 0 ? ctx->units[s].base_chess_id : b->units[s].id;
        bool dup = false;
        for (int32_t j = 0; j < distinct_ursus; j++) if (seen_base[j] == bid) { dup = true; break; }
        if (!dup && distinct_ursus < SH_MAX_ALLIES) seen_base[distinct_ursus++] = bid;
    }
    bool power = (distinct_ursus >= 6);
    double best = 0.0;
    for (int32_t i = 0; i < ctx->garrison_count; i++) {
        const ShGarrisonRuntime *gr = &ctx->garrisons[i];
        if (!gr->active || strcmp(gr->spec.effect_key, "act3autochess_gar_effect_ursusexbondcnt") != 0) continue;
        if (!valid_slot(b, gr->spec.unit_slot) || b->units[gr->spec.unit_slot].player_idx != player_idx) continue;
        if (!unit_on_field(&b->units[gr->spec.unit_slot])) continue;
        double v = power ? gr->spec.extra_cnt_power : gr->spec.extra_cnt;
        if (v > best) best = v;
    }
    return best;
}

static void recompute_garrison_readers(ShBattle *b, ShCombatSystemsCtx *ctx) {
    for (int32_t i = 0; i < ctx->garrison_count; i++) {
        ShGarrisonRuntime *gr = &ctx->garrisons[i];
        if (!gr->active || !valid_slot(b, gr->spec.unit_slot)) continue;
        const char *ek = gr->spec.effect_key;
        ShUnit *u = &b->units[gr->spec.unit_slot];
        uint32_t gk = key_hash_fmt_str("gar", gr->spec.garrison_id, i);

        if (strcmp(ek, "act1autochess_gar_eff_attrByBond") == 0) {
            int32_t k = garrison_steps(b, ctx, gr);
            if (k == gr->last_k) continue;
            gr->last_k = k;
            if (k > 0) {
                ShBuff bf;
                buff_init(&bf, gk, INFINITY, SH_REFRESH_REPLACE, true);
                if (gr->spec.atk != 0.0) buff_set_add(&bf, SH_ADD_ATK_PCT, gr->spec.atk * (double)k);
                if (gr->spec.max_hp != 0.0) buff_set_add(&bf, SH_ADD_HP_PCT, gr->spec.max_hp * (double)k);
                if (gr->spec.def != 0.0) buff_set_add(&bf, SH_ADD_DEF_PCT, gr->spec.def * (double)k);
                if (gr->spec.aspd != 0.0) buff_set_add(&bf, SH_ADD_ASPD, gr->spec.aspd * (double)k);
                if (gr->spec.hp_regen != 0.0) buff_set_add(&bf, SH_ADD_HP_REGEN, gr->spec.hp_regen * (double)k);
                if (gr->spec.sp_recovery != 0.0) buff_set_add(&bf, SH_ADD_SP_RECOVERY_FLAT, gr->spec.sp_recovery * (double)k);
                add_passive_buff(b, u, gk, &bf);
            } else {
                remove_buff_by_key(b, u, gk);
            }
        } else if (strcmp(ek, "act1autochess_gar_eff_respawnTimeByBond") == 0) {
            int32_t k = garrison_steps(b, ctx, gr);
            if (k == gr->last_k) continue;
            gr->last_k = k;
            if (k > 0) {
                ShBuff bf;
                buff_init(&bf, gk, INFINITY, SH_REFRESH_REPLACE, true);
                buff_set_mul(&bf, SH_MUL_REDEPLOY, clamp_min0(1.0 + gr->spec.respawn_time * (double)k));
                add_passive_buff(b, u, gk, &bf);
            } else {
                remove_buff_by_key(b, u, gk);
            }
        } else if (strcmp(ek, "act2autochess_gar_eff_attrByBond_add_onstart") == 0) {
            int32_t k = garrison_steps(b, ctx, gr);
            gr->last_k = k;
            int32_t bi = sh_unit_find_buff(b, u, gk);
            if (bi >= 0 && b->buff_pool[u->buff_ids[bi]].time_left > 0.0) {
                double rem = b->buff_pool[u->buff_ids[bi]].time_left;
                if (k > 0) {
                    ShBuff bf;
                    buff_init(&bf, gk, rem, SH_REFRESH_REPLACE, false);
                    if (gr->spec.atk != 0.0) buff_set_add(&bf, SH_ADD_ATK_FLAT, gr->spec.atk * (double)k);
                    if (gr->spec.max_hp != 0.0) buff_set_add(&bf, SH_ADD_HP_FLAT, gr->spec.max_hp * (double)k);
                    sh_unit_add_buff(b, u, &bf);
                } else {
                    remove_buff_by_key(b, u, gk);
                }
            }
        } else if (strcmp(ek, "act2autochess_gar_eff_ab_damageScaleByBond") == 0) {
            gr->last_k = garrison_steps(b, ctx, gr);
        } else if (strcmp(ek, "act3autochess_gar_effect_block_eprecoverspeed_inrange") == 0) {
            gr->ep_rate = gr->spec.ep_recover_speed * (double)garrison_steps(b, ctx, gr);
        }
    }
}

static void on_gar_battle_start(ShBattle *b, ShHookCtx *hctx, void *user_ctx) {
    (void)hctx;
    ShCombatSystemsCtx *ctx = (ShCombatSystemsCtx *)user_ctx;
    recompute_garrison_readers(b, ctx);
    for (int32_t i = 0; i < ctx->garrison_count; i++) {
        ShGarrisonRuntime *gr = &ctx->garrisons[i];
        if (!gr->active || gr->payload) continue;
        if (strcmp(gr->spec.effect_key, "act3autochess_gar_effect_bondstackmax") == 0) {
            garrison_apply_stack_max(b, ctx, gr);
        } else if (strcmp(gr->spec.effect_key, "act3autochess_gar_event_battlestart") == 0) {
            garrison_fire_gain(b, ctx, gr);
        }
    }
}

static void on_gar_layers_changed(ShBattle *b, ShHookCtx *hctx, void *user_ctx) {
    (void)hctx;
    recompute_garrison_readers(b, (ShCombatSystemsCtx *)user_ctx);
}

static void on_gar_layer_gain(ShBattle *b, ShHookCtx *hctx, void *user_ctx) {
    ShCombatSystemsCtx *ctx = (ShCombatSystemsCtx *)user_ctx;
    const ShCsysHookMeta *meta = hook_meta_ro(hctx);
    ShCsysLayerReason reason = meta ? meta->layer_reason : SH_CSYS_LAYER_GARRISON;
    int32_t src = hctx->source_slot;
    int32_t pidx = hctx->unit_slot;
    if (!valid_slot(b, src)) return;

    for (int32_t i = 0; i < ctx->garrison_count; i++) {
        ShGarrisonRuntime *gr = &ctx->garrisons[i];
        if (!gr->active || !valid_slot(b, gr->spec.unit_slot)) continue;
        int32_t hs = gr->spec.unit_slot;
        const ShUnit *h = &b->units[hs];
        if (h->player_idx != pidx || !unit_on_field(h)) continue;

        /* MaoWang: act1autochess_gar_event_addition_cnt (source on tile in front 1-1) */
        if (reason == SH_CSYS_LAYER_GARRISON &&
            strcmp(gr->spec.effect_key, "act1autochess_gar_event_addition_cnt") == 0 && src != hs) {
            int32_t dr = 0, dc = 0;
            sh_dir_vec((ShDir)h->dir, &dr, &dc);
            int32_t tr = (meta && meta->has_tile) ? meta->tile_r : b->units[src].tile_r;
            int32_t tc = (meta && meta->has_tile) ? meta->tile_c : b->units[src].tile_c;
            if (tr == h->tile_r + dr && tc == h->tile_c + dc) {
                hctx->n += gr->spec.extra_cnt;
                ctx->garrisons_triggered++;
            }
        }
        /* Regulation act3autochess_gar_effect_ex_bond_cnt (own garrison/item gains) */
        if ((reason == SH_CSYS_LAYER_GARRISON || reason == SH_CSYS_LAYER_ITEM) &&
            strcmp(gr->spec.effect_key, "act3autochess_gar_effect_ex_bond_cnt") == 0 && src == hs) {
            hctx->n += gr->spec.extra_cnt;
            ctx->garrisons_triggered++;
        }
    }
}

static void on_gar_skill_start(ShBattle *b, ShHookCtx *hctx, void *user_ctx) {
    ShCombatSystemsCtx *ctx = (ShCombatSystemsCtx *)user_ctx;
    int32_t slot = hctx->unit_slot >= 0 ? hctx->unit_slot : hctx->source_slot;
    if (!valid_slot(b, slot)) return;
    for (int32_t i = 0; i < ctx->garrison_count; i++) {
        ShGarrisonRuntime *gr = &ctx->garrisons[i];
        if (gr->active && !gr->payload && gr->spec.unit_slot == slot &&
            strcmp(gr->spec.effect_key, "act1autochess_gar_event_useskill") == 0) {
            garrison_fire_gain(b, ctx, gr);
        }
    }
}

static void on_gar_deploy(ShBattle *b, ShHookCtx *hctx, void *user_ctx) {
    ShCombatSystemsCtx *ctx = (ShCombatSystemsCtx *)user_ctx;
    int32_t slot = hctx->unit_slot >= 0 ? hctx->unit_slot : hctx->target_slot;
    if (!valid_slot(b, slot)) return;
    ShUnit *u = &b->units[slot];

    for (int32_t i = 0; i < ctx->garrison_count; i++) {
        ShGarrisonRuntime *gr = &ctx->garrisons[i];
        if (!gr->active || gr->payload) continue;
        if (gr->spec.unit_slot == slot && strcmp(gr->spec.effect_key, "act2autochess_gar_event_onstart") == 0) {
            garrison_fire_gain(b, ctx, gr);
        } else if (gr->spec.unit_slot == slot &&
                   strcmp(gr->spec.effect_key, "act2autochess_gar_eff_attrByBond_add_onstart") == 0) {
            int32_t k = garrison_steps(b, ctx, gr);
            gr->last_k = k;
            uint32_t gk = key_hash_fmt_str("gar", gr->spec.garrison_id, i);
            if (k > 0 && gr->spec.duration > 0.0) {
                ShBuff bf;
                buff_init(&bf, gk, gr->spec.duration, SH_REFRESH_REPLACE, false);
                if (gr->spec.atk != 0.0) buff_set_add(&bf, SH_ADD_ATK_FLAT, gr->spec.atk * (double)k);
                if (gr->spec.max_hp != 0.0) buff_set_add(&bf, SH_ADD_HP_FLAT, gr->spec.max_hp * (double)k);
                sh_unit_add_buff(b, u, &bf);
                ctx->garrisons_triggered++;
            }
        } else if (unit_is_op(u) && strcmp(gr->spec.effect_key, "act3autochess_gar_event_onstart_inrange") == 0 &&
                   valid_slot(b, gr->spec.unit_slot) && b->units[gr->spec.unit_slot].player_idx == u->player_idx &&
                   target_in_garrison_range(b, gr, u)) {
            garrison_fire_gain(b, ctx, gr);
        }
    }
}

static void on_gar_kill(ShBattle *b, ShHookCtx *hctx, void *user_ctx) {
    ShCombatSystemsCtx *ctx = (ShCombatSystemsCtx *)user_ctx;
    int32_t killer = hctx->credit_slot >= 0 ? hctx->credit_slot : hctx->source_slot;
    int32_t victim = hctx->target_slot >= 0 ? hctx->target_slot : hctx->unit_slot;
    if (!valid_slot(b, victim)) return;
    const ShUnit *v = &b->units[victim];

    for (int32_t i = 0; i < ctx->garrison_count; i++) {
        ShGarrisonRuntime *gr = &ctx->garrisons[i];
        if (!gr->active || gr->payload) continue;
        if (gr->spec.unit_slot == killer && strcmp(gr->spec.effect_key, "act1autochess_gar_event_selfkillenemy") == 0) {
            if (v->side == SH_SIDE_ENEMY || (gr->spec.include_ally_ops && unit_is_op(v))) {
                gr->cnt++;
                int32_t every = gr->spec.check_cnt > 0 ? gr->spec.check_cnt : 1;
                if ((gr->cnt % every) == 0) garrison_fire_gain(b, ctx, gr);
            }
        } else if (v->side == SH_SIDE_ENEMY &&
                   strcmp(gr->spec.effect_key, "act1autochess_gar_event_enemykilled_inrange") == 0 &&
                   valid_slot(b, gr->spec.unit_slot) && unit_on_field(&b->units[gr->spec.unit_slot]) &&
                   target_in_garrison_range(b, gr, v)) {
            gr->cnt++;
            int32_t every = gr->spec.check_cnt > 0 ? gr->spec.check_cnt : 1;
            if ((gr->cnt % every) == 0) garrison_fire_gain(b, ctx, gr);
        }
    }
}

static void on_gar_death(ShBattle *b, ShHookCtx *hctx, void *user_ctx) {
    ShCombatSystemsCtx *ctx = (ShCombatSystemsCtx *)user_ctx;
    int32_t slot = hctx->unit_slot >= 0 ? hctx->unit_slot : hctx->target_slot;
    if (!valid_slot(b, slot)) return;
    const ShCsysHookMeta *meta = hook_meta_ro(hctx);
    ShCsysDeathReason reason = meta ? meta->death_reason : SH_CSYS_DEATH_KILLED;

    /* Apply any queued respawn timer cuts from act3autochess_gar_effect_minus_respawn */
    if (unit_is_op(&b->units[slot]) && ctx->units[slot].has_respawn_cut) {
        if (ctx->units[slot].respawn_cut_flat > 0.0) {
            garrison_apply_respawn_cut_now(b, slot, ctx->units[slot].respawn_cut_flat, false);
        }
        if (ctx->units[slot].respawn_cut_ratio > 0.0) {
            garrison_apply_respawn_cut_now(b, slot, ctx->units[slot].respawn_cut_ratio, true);
        }
        ctx->units[slot].has_respawn_cut = false;
        ctx->units[slot].respawn_cut_flat = 0.0;
        ctx->units[slot].respawn_cut_ratio = 0.0;
    }

    if (reason != SH_CSYS_DEATH_KILLED) return;
    for (int32_t i = 0; i < ctx->garrison_count; i++) {
        ShGarrisonRuntime *gr = &ctx->garrisons[i];
        if (!gr->active || gr->payload || gr->spec.unit_slot != slot) continue;
        if (strcmp(gr->spec.effect_key, "act1autochess_gar_event_selfdead") == 0) {
            garrison_fire_gain(b, ctx, gr);
        } else if (strcmp(gr->spec.effect_key, "act3autochess_gar_effect_switchcharinhand[trigger]") == 0) {
            csys_bench_switch(b, ctx, slot, SH_FBOND_COUNT, gr->spec.filter_bond_mask, false, false);
            ctx->garrisons_triggered++;
        } else if (strcmp(gr->spec.effect_key, "act3autochess_gar_effect_switchhand_triggergar") == 0) {
            int32_t prev_cnt = b->unit_count;
            bool ok = csys_bench_switch(b, ctx, slot, SH_FBOND_COUNT, gr->spec.filter_bond_mask, false, false);
            garrison_fire_gain(b, ctx, gr);
            if (ok && b->unit_count > prev_cnt) {
                int32_t spawned = b->unit_count - 1;
                uint64_t sown = unit_effective_own_bonds(ctx, spawned);
                int32_t pidx = b->units[spawned].player_idx;
                for (int32_t bi = 0; bi < (int32_t)SH_FBOND_COUNT; bi++) {
                    if ((sown & SH_FBOND_BIT(bi)) && sh_csys_bond_active(ctx, pidx, (ShFullBondId)bi)) {
                        sh_csys_add_bond_layers(b, ctx, pidx, (ShFullBondId)bi, (int32_t)gr->spec.add_count,
                                                slot, SH_CSYS_LAYER_GARRISON, true);
                    }
                }
            }
            ctx->garrisons_triggered++;
        }
    }
}

static void on_gar_doll_swap(ShBattle *b, ShHookCtx *hctx, void *user_ctx) {
    ShCombatSystemsCtx *ctx = (ShCombatSystemsCtx *)user_ctx;
    int32_t slot = hctx->unit_slot >= 0 ? hctx->unit_slot : hctx->target_slot;
    if (!valid_slot(b, slot)) return;
    for (int32_t i = 0; i < ctx->garrison_count; i++) {
        ShGarrisonRuntime *gr = &ctx->garrisons[i];
        if (!gr->active || gr->payload || gr->spec.unit_slot != slot || !gr->spec.on_doll_swap) continue;
        if (strcmp(gr->spec.effect_key, "act1autochess_gar_event_selfdead") == 0 ||
            strcmp(gr->spec.effect_key, "act2autochess_gar_event_onstart") == 0) {
            garrison_fire_gain(b, ctx, gr);
        }
    }
}

static void on_gar_ammo_used(ShBattle *b, ShHookCtx *hctx, void *user_ctx) {
    ShCombatSystemsCtx *ctx = (ShCombatSystemsCtx *)user_ctx;
    int32_t slot = hctx->unit_slot >= 0 ? hctx->unit_slot : hctx->source_slot;
    if (!valid_slot(b, slot)) return;
    const ShUnit *u = &b->units[slot];

    for (int32_t i = 0; i < ctx->garrison_count; i++) {
        ShGarrisonRuntime *gr = &ctx->garrisons[i];
        if (!gr->active || gr->payload || strcmp(gr->spec.effect_key, "act1autochess_gar_event_consume_ammo") != 0) continue;
        if (!valid_slot(b, gr->spec.unit_slot)) continue;
        const ShUnit *h = &b->units[gr->spec.unit_slot];
        bool in_scope = false;
        if (strcmp(gr->spec.range_id, "1-1") == 0) {
            int32_t dr = 0, dc = 0;
            sh_dir_vec((ShDir)h->dir, &dr, &dc);
            in_scope = unit_on_field(h) && unit_on_field(u) && u->player_idx == h->player_idx &&
                       u->tile_r == h->tile_r + dr && u->tile_c == h->tile_c + dc;
        } else if (strcmp(gr->spec.range_id, "x-5") == 0) {
            in_scope = (slot == gr->spec.unit_slot) ||
                       (unit_on_field(h) && unit_on_field(u) && u->player_idx == h->player_idx &&
                        unit_is_op(u) && (abs(u->tile_r - h->tile_r) + abs(u->tile_c - h->tile_c) == 1));
        } else {
            in_scope = (slot == gr->spec.unit_slot);
        }
        if (!in_scope) continue;
        gr->cnt++;
        int32_t every = gr->spec.check_cnt > 0 ? gr->spec.check_cnt : 1;
        if ((gr->cnt % every) == 0) garrison_fire_gain(b, ctx, gr);
    }
}

static void on_gar_status_applied(ShBattle *b, ShHookCtx *hctx, void *user_ctx) {
    ShCombatSystemsCtx *ctx = (ShCombatSystemsCtx *)user_ctx;
    if (!hctx->entered) return;
    int32_t ts = hctx->target_slot >= 0 ? hctx->target_slot : hctx->unit_slot;
    if (!valid_slot(b, ts)) return;
    const ShUnit *t = &b->units[ts];

    for (int32_t i = 0; i < ctx->garrison_count; i++) {
        ShGarrisonRuntime *gr = &ctx->garrisons[i];
        if (!gr->active || gr->payload || !valid_slot(b, gr->spec.unit_slot)) continue;
        if (!unit_on_field(&b->units[gr->spec.unit_slot])) continue;
        const char *ek = gr->spec.effect_key;

        if (strcmp(ek, "act1autochess_gar_event_enemy_abflag_inrange") == 0 && t->side == SH_SIDE_ENEMY) {
            ShStatusId watch = gr->spec.watch_status != SH_STATUS_NONE ? gr->spec.watch_status : SH_STATUS_FREEZE;
            if (hctx->status == watch && target_in_garrison_range(b, gr, t)) {
                double p = gr->spec.has_prob ? gr->spec.prob : 1.0;
                if (sh_rng_chance(&b->rng, p)) garrison_fire_gain(b, ctx, gr);
            }
        } else if (strcmp(ek, "act1autochess_gar_event_recoverhp_enemy_abflag_inrange") == 0 && t->side == SH_SIDE_ENEMY) {
            ShStatusId watch = gr->spec.watch_status != SH_STATUS_NONE ? gr->spec.watch_status : SH_STATUS_FREEZE;
            if (hctx->status == watch && target_in_garrison_range(b, gr, t)) {
                ShUnit *u = &b->units[gr->spec.unit_slot];
                sh_heal_unit(b, gr->spec.unit_slot, gr->spec.unit_slot, sh_unit_stats_fast(b, u)->max_hp * gr->spec.hp_ratio, false);
                ctx->garrisons_triggered++;
            }
        } else if (strcmp(ek, "act2autochess_gar_event_allyenemy_sleepstun_inrange") == 0) {
            if ((hctx->status == SH_STATUS_SLEEP || hctx->status == SH_STATUS_STUN) &&
                (t->side == SH_SIDE_ENEMY || unit_is_op(t)) &&
                target_in_garrison_range(b, gr, t)) {
                garrison_fire_gain(b, ctx, gr);
            }
        }
    }
}

static void on_gar_element_burst(ShBattle *b, ShHookCtx *hctx, void *user_ctx) {
    ShCombatSystemsCtx *ctx = (ShCombatSystemsCtx *)user_ctx;
    int32_t ts = hctx->target_slot >= 0 ? hctx->target_slot : hctx->unit_slot;
    if (!valid_slot(b, ts) || b->units[ts].side != SH_SIDE_ENEMY) return;
    for (int32_t i = 0; i < ctx->garrison_count; i++) {
        ShGarrisonRuntime *gr = &ctx->garrisons[i];
        if (!gr->active || gr->payload || strcmp(gr->spec.effect_key, "act3autochess_gar_event_enemy_epbreak_inrange") != 0) continue;
        if (!valid_slot(b, gr->spec.unit_slot) || !unit_on_field(&b->units[gr->spec.unit_slot])) continue;
        if (!target_in_garrison_range(b, gr, &b->units[ts])) continue;
        double p = gr->spec.has_prob ? gr->spec.prob : 1.0;
        if (sh_rng_chance(&b->rng, p)) garrison_fire_gain(b, ctx, gr);
    }
}

static void on_gar_hit(ShBattle *b, ShHookCtx *hctx, void *user_ctx) {
    ShCombatSystemsCtx *ctx = (ShCombatSystemsCtx *)user_ctx;
    int32_t ss = hctx->source_slot, ts = hctx->target_slot;
    uint32_t flags = current_dmg_flags(ctx, hctx);
    if (!valid_slot(b, ss) || !valid_slot(b, ts) || b->units[ts].side != SH_SIDE_ENEMY) return;
    if (hctx->dmg_type == SH_DMG_ELEMENTAL) return;

    for (int32_t i = 0; i < ctx->garrison_count; i++) {
        ShGarrisonRuntime *gr = &ctx->garrisons[i];
        if (!gr->active || gr->spec.unit_slot != ss) continue;
        if (strcmp(gr->spec.effect_key, "act1autochess_gar_eff_attack_enemy") == 0) {
            if ((flags & SH_CDMG_DOT) != 0u) continue;
            uint32_t etags = ctx->units[ts].enemy_tags;
            if ((etags & gr->spec.check_enemy_tag) != 0u && gr->spec.atk > 0.0) {
                hctx->amount *= gr->spec.atk;
                ctx->garrisons_triggered++;
            }
        } else if (strcmp(gr->spec.effect_key, "act2autochess_gar_eff_ab_damageScaleByBond") == 0 && gr->last_k > 0) {
            ShUnit *t = &b->units[ts];
            bool hit = (gr->spec.check_bind && ((sh_unit_stats_fast(b, t)->flags & SH_FLAG_BIND) || unit_has_status_buff(b, t, SH_STATUS_BIND))) ||
                       (gr->spec.check_sluggish && unit_has_status_buff(b, t, SH_STATUS_SLUGGISH));
            if (hit) {
                hctx->mul *= (1.0 + gr->spec.damage_scale_per_stack * (double)gr->last_k);
                ctx->garrisons_triggered++;
            }
        }
    }
}

static void on_gar_damage_calculate_chaos(ShBattle *b, ShHookCtx *hctx, void *user_ctx) {
    ShCombatSystemsCtx *ctx = (ShCombatSystemsCtx *)user_ctx;
    int32_t ss = hctx->source_slot, ts = hctx->target_slot;
    if (!valid_slot(b, ss) || !valid_slot(b, ts) || b->units[ts].side != SH_SIDE_ENEMY) return;
    if (hctx->dmg_type != SH_DMG_PHYS && hctx->dmg_type != SH_DMG_ARTS) return;

    for (int32_t i = 0; i < ctx->garrison_count; i++) {
        ShGarrisonRuntime *gr = &ctx->garrisons[i];
        if (!gr->active || gr->spec.unit_slot != ss) continue;
        if (strcmp(gr->spec.effect_key, "act1autochess_gar_eff_chaos") == 0) {
            ShDmgType nt = sh_csys_weakness_retype(b, ss, ts, hctx->amount, hctx->dmg_type,
                                                   hctx->def_ign_flat, hctx->def_ign_pct,
                                                   hctx->res_ign_flat, hctx->res_ign_pct);
            if (nt != hctx->dmg_type) {
                hctx->dmg_type = nt;
                ctx->weakness_retypes++;
            }
            ctx->garrisons_triggered++;
            return;
        }
    }
}

static void on_gar_damaged(ShBattle *b, ShHookCtx *hctx, void *user_ctx) {
    ShCombatSystemsCtx *ctx = (ShCombatSystemsCtx *)user_ctx;
    int32_t ss = hctx->source_slot, cs = hctx->credit_slot, ts = hctx->target_slot;
    if (!(hctx->amount > 0.0) || !valid_slot(b, ts)) return;
    ShUnit *t = &b->units[ts];

    for (int32_t i = 0; i < ctx->garrison_count; i++) {
        ShGarrisonRuntime *gr = &ctx->garrisons[i];
        if (!gr->active || !valid_slot(b, gr->spec.unit_slot)) continue;
        const char *ek = gr->spec.effect_key;

        if (strcmp(ek, "act3autochess_gar_effect_firstdamgecold") == 0 && t->side == SH_SIDE_ENEMY &&
            (ss == gr->spec.unit_slot || cs == gr->spec.unit_slot)) {
            bool seen = false;
            for (int32_t j = 0; j < gr->seen_enemy_count; j++) if (gr->seen_enemy_ids[j] == t->id) { seen = true; break; }
            if (!seen) {
                if (gr->seen_enemy_count < 64) gr->seen_enemy_ids[gr->seen_enemy_count++] = t->id;
                sh_csys_apply_status(b, ctx, gr->spec.unit_slot, ts, SH_STATUS_COLD, gr->spec.duration, 0.0);
                ctx->garrisons_triggered++;
            }
        } else if (strcmp(ek, "act3autochess_gar_effect_attackslow_inrange") == 0) {
            int32_t dealer = valid_slot(b, ss) ? ss : cs;
            if (!valid_slot(b, dealer) || !unit_is_op(&b->units[dealer])) continue;
            if (b->units[dealer].player_idx != b->units[gr->spec.unit_slot].player_idx) continue;
            int32_t steps = garrison_steps(b, ctx, gr);
            if (steps <= 0 || !target_in_garrison_range(b, gr, &b->units[dealer])) continue;
            ShBuff bf;
            buff_init(&bf, key_hash_fmt_str("gar:slow", gr->spec.garrison_id, i), gr->spec.duration, SH_REFRESH_REPLACE, false);
            buff_set_mul(&bf, SH_MUL_MOVE, clamp_min0(1.0 + gr->spec.slow_numerator * (double)steps));
            sh_unit_add_buff(b, t, &bf);
            ctx->garrisons_triggered++;
        }
    }
}

static void on_gar_tick(ShBattle *b, ShHookCtx *hctx, void *user_ctx) {
    ShCombatSystemsCtx *ctx = (ShCombatSystemsCtx *)user_ctx;
    double dt = hctx->dt > 0.0 ? hctx->dt : SH_TICK;
    for (int32_t i = 0; i < ctx->garrison_count; i++) {
        ShGarrisonRuntime *gr = &ctx->garrisons[i];
        if (!gr->active || !(gr->ep_rate > 0.0)) continue;
        if (strcmp(gr->spec.effect_key, "act3autochess_gar_effect_block_eprecoverspeed_inrange") != 0) continue;
        ShStatusId target_st = SH_STATUS_EROSION_BURST;
        if (gr->spec.ep_elem_type == SH_ELEM_BURN) target_st = SH_STATUS_BURN_BURST;
        else if (gr->spec.ep_elem_type == SH_ELEM_NEURAL) target_st = SH_STATUS_NEURAL_BURST;
        else if (gr->spec.ep_elem_type == SH_ELEM_APOPTOSIS) target_st = SH_STATUS_APOPTOSIS_BURST;
        for (int32_t ei = 0; ei < b->enemy_count; ei++) {
            int32_t es = b->enemy_slots[ei];
            if (!valid_slot(b, es) || !b->units[es].alive) continue;
            ShUnit *e = &b->units[es];
            for (int32_t bi = 0; bi < e->buff_count; bi++) {
                ShBuff *bf = &b->buff_pool[e->buff_ids[bi]];
                if ((ShStatusId)bf->status == target_st && isfinite(bf->time_left)) {
                    bf->time_left -= dt * gr->ep_rate;
                }
            }
        }
    }
}

bool sh_garrisons_full_attach(ShBattle *b, const ShDataStore *ds, ShCombatSystemsCtx *ctx) {
    (void)ds;
    if (!b || !ctx || !ctx->bus) return false;
    if (ctx->garrisons_attached) return true;
    ctx->garrisons_attached = true;

    /* 1. Resolve ADD_BOND pre-deploy grants */
    int32_t orig_count = ctx->garrison_count;
    for (int32_t i = 0; i < orig_count; i++) {
        ShGarrisonRuntime *gr = &ctx->garrisons[i];
        if (!gr->active || strcmp(gr->spec.effect_key, "ADD_BOND") != 0) continue;
        if (gr->spec.grant_spec_idx < 0 || gr->spec.grant_spec_idx >= orig_count) continue;
        if (!valid_slot(b, gr->spec.unit_slot)) continue;
        const ShUnit *host = &b->units[gr->spec.unit_slot];
        int32_t pidx = host->player_idx;
        const ShFullGarrisonSpec *tpl = &ctx->garrisons[gr->spec.grant_spec_idx].spec;

        int32_t targets[SH_MAX_ALLIES], tcnt = 0;
        if (gr->spec.grant_scope == SH_GAR_GRANT_ALL_OWN) {
            for (int32_t j = 0; j < b->ally_count; j++) {
                int32_t s = b->ally_slots[j];
                if (valid_slot(b, s) && unit_is_op(&b->units[s]) && b->units[s].player_idx == pidx) targets[tcnt++] = s;
            }
        } else if (gr->spec.grant_scope == SH_GAR_GRANT_RIGHTMOST_ROW) {
            int32_t best_s = -1, best_c = -1000000;
            for (int32_t j = 0; j < b->ally_count; j++) {
                int32_t s = b->ally_slots[j];
                if (!valid_slot(b, s) || !unit_is_op(&b->units[s]) || b->units[s].player_idx != pidx) continue;
                if (b->units[s].home_r != host->home_r) continue;
                int32_t col = board_col(b, &b->units[s], true);
                if (col > best_c) { best_c = col; best_s = s; }
            }
            if (best_s >= 0) targets[tcnt++] = best_s;
        } else {
            if (gr->spec.grant_scope == SH_GAR_GRANT_SELF_AND_FRONT) targets[tcnt++] = gr->spec.unit_slot;
            int32_t dr = 0, dc = 0;
            sh_dir_vec((ShDir)host->dir, &dr, &dc);
            int32_t fr = host->home_r + dr, fc = host->home_c + dc;
            for (int32_t j = 0; j < b->ally_count; j++) {
                int32_t s = b->ally_slots[j];
                if (valid_slot(b, s) && unit_is_op(&b->units[s]) && b->units[s].player_idx == pidx &&
                    b->units[s].home_r == fr && b->units[s].home_c == fc) {
                    targets[tcnt++] = s;
                    break;
                }
            }
        }

        for (int32_t ti = 0; ti < tcnt && ctx->garrison_count < SH_CSYS_MAX_GARRISONS; ti++) {
            int32_t ts = targets[ti];
            if (gr->spec.filter_bond_mask != 0u) {
                bool ok = false;
                for (int32_t bi = 0; bi < (int32_t)SH_FBOND_COUNT; bi++) {
                    if ((gr->spec.filter_bond_mask & SH_FBOND_BIT(bi)) && sh_csys_is_bond_member(ctx, ts, (ShFullBondId)bi)) {
                        ok = true; break;
                    }
                }
                if (!ok) continue;
            }
            /* Prevent duplicate garrison_id on same unit */
            bool dup = false;
            for (int32_t k = 0; k < ctx->garrison_count; k++) {
                if (ctx->garrisons[k].active && ctx->garrisons[k].spec.unit_slot == ts &&
                    tpl->garrison_id[0] && strcmp(ctx->garrisons[k].spec.garrison_id, tpl->garrison_id) == 0) {
                    dup = true; break;
                }
            }
            if (dup) continue;
            ShGarrisonRuntime *ng = &ctx->garrisons[ctx->garrison_count++];
            memset(ng, 0, sizeof(*ng));
            ng->active = true;
            ng->spec = *tpl;
            ng->spec.unit_slot = ts;
            ng->spec.is_payload = false;
            ng->payload = false;
            ng->granted_by_idx = i;
            ng->cap = tpl->max_per_battle > 0 ? tpl->max_per_battle + ctx->units[ts].command_layer_cap_bonus : 0;
            ng->last_k = -1;
        }
    }

    /* 2. Apply static stat garrisons (GAIN_BUFF, attr_common_global_buff) & initial readers */
    for (int32_t i = 0; i < ctx->garrison_count; i++) {
        ShGarrisonRuntime *gr = &ctx->garrisons[i];
        if (!gr->active || gr->payload || !valid_slot(b, gr->spec.unit_slot)) continue;
        ShUnit *u = &b->units[gr->spec.unit_slot];
        uint32_t gk = key_hash_fmt_str("gar", gr->spec.garrison_id, i);
        if (strcmp(gr->spec.effect_key, "GAIN_BUFF") == 0) {
            ShBuff bf;
            buff_init(&bf, gk, INFINITY, SH_REFRESH_REPLACE, true);
            if (gr->spec.atk > 0.0) buff_set_mul(&bf, SH_MUL_ATK, gr->spec.atk);
            if (gr->spec.max_hp > 0.0) buff_set_mul(&bf, SH_MUL_HP, gr->spec.max_hp);
            if (gr->spec.def > 0.0) buff_set_mul(&bf, SH_MUL_DEF, gr->spec.def);
            add_passive_buff(b, u, gk, &bf);
        } else if (strcmp(gr->spec.effect_key, "attr_common_global_buff") == 0) {
            ShBuff bf;
            buff_init(&bf, gk, INFINITY, SH_REFRESH_REPLACE, true);
            if (gr->spec.sp_recovery != 0.0) buff_set_add(&bf, SH_ADD_SP_RECOVERY_FLAT, gr->spec.sp_recovery);
            if (gr->spec.atk != 0.0) buff_set_add(&bf, SH_ADD_ATK_PCT, gr->spec.atk);
            if (gr->spec.max_hp != 0.0) buff_set_add(&bf, SH_ADD_HP_PCT, gr->spec.max_hp);
            if (gr->spec.aspd != 0.0) buff_set_add(&bf, SH_ADD_ASPD, gr->spec.aspd);
            add_passive_buff(b, u, gk, &bf);
        }
    }
    recompute_garrison_readers(b, ctx);

    /* 3. Install garrison event hooks */
    sh_hooks_on(ctx->bus, SH_HOOK_BATTLE_START, on_gar_battle_start, ctx, 0, -1, false);
    sh_hooks_on(ctx->bus, SH_HOOK_BOND_LAYERS_CHANGED, on_gar_layers_changed, ctx, 0, -1, false);
    sh_hooks_on(ctx->bus, SH_HOOK_LAYER_GAIN, on_gar_layer_gain, ctx, 0, -1, false);
    sh_hooks_on(ctx->bus, SH_HOOK_SKILL_START, on_gar_skill_start, ctx, 0, -1, false);
    sh_hooks_on(ctx->bus, SH_HOOK_DEPLOY, on_gar_deploy, ctx, 0, -1, false);
    sh_hooks_on(ctx->bus, SH_HOOK_KILL, on_gar_kill, ctx, 0, -1, false);
    sh_hooks_on(ctx->bus, SH_HOOK_DEATH, on_gar_death, ctx, 0, -1, false);
    sh_hooks_on(ctx->bus, SH_HOOK_DOLL_SWAP, on_gar_doll_swap, ctx, 0, -1, false);
    sh_hooks_on(ctx->bus, SH_HOOK_AMMO_USED, on_gar_ammo_used, ctx, 0, -1, false);
    sh_hooks_on(ctx->bus, SH_HOOK_STATUS_APPLIED, on_gar_status_applied, ctx, 0, -1, false);
    sh_hooks_on(ctx->bus, SH_HOOK_ELEMENT_BURST, on_gar_element_burst, ctx, 0, -1, false);
    sh_hooks_on(ctx->bus, SH_HOOK_HIT, on_gar_hit, ctx, 0, -1, false);
    sh_hooks_on(ctx->bus, SH_HOOK_DAMAGE_CALCULATE, on_gar_damage_calculate_chaos, ctx, SH_CSYS_PRIO_WEAKNESS_CALC, -1, false);
    sh_hooks_on(ctx->bus, SH_HOOK_DAMAGED, on_gar_damaged, ctx, 0, -1, false);
    sh_hooks_on(ctx->bus, SH_HOOK_TICK, on_gar_tick, ctx, 0, -1, false);
    return true;
}

/* =========================================================================
 * Part 4: Complete 1:1 Bands Combat Engine (all 40 Official Bands + Commands)
 * (bands/battle.js & bands/commands.js)
 * ========================================================================= */

typedef enum ShBandBehavior {
    SH_BB_PREP_ONLY = 0,
    SH_BB_AMIYA,          /* act1autochess_band2_buff: active bond count -> ATK/HP */
    SH_BB_ERMENGARD,      /* act1autochess_band28_buff: death prio 12 revive (3x) */
    SH_BB_CLEMENTIA,      /* act1autochess_band13_buff: egir op KO -> +tier layers */
    SH_BB_EMPEROR,        /* act1autochess_band16_buff: deploy stacks uncapped 0.5x redeploy */
    SH_BB_MBERRY,         /* act1autochess_band17_buff: rightmost col attack -> 25% shield */
    SH_BB_HUMUS,          /* act1autochess_band18_buff: ground op skillEnd -> N4 ally +3 SP */
    SH_BB_QALAISA,        /* act1autochess_band15_buff: op KO -> others stack +20% ATK (cap 10) */
    SH_BB_CHEN,           /* act1autochess_band19_buff: hit prio 5 weakness retype */
    SH_BB_DUSK,           /* act2autochess_band12_buff: >=2 same base_chess_id -> +30% ATK */
    SH_BB_IOLETTA,        /* act2autochess_band3_buff: N elites -> elites +10%*N ATK/HP */
    SH_BB_AMEDIC,         /* auto_chess_change_map: Touch / Reserve Medic map char */
    SH_BB_NARANT,         /* Sargon 6 share-item mode */
} ShBandBehavior;

typedef struct ShBandRegEntry {
    const char *band_id;
    const char *effect_id;
    int32_t total_hp;
    ShBandBehavior behavior;
    double p1;
    double p2;
    double p3;
} ShBandRegEntry;

/* Complete 40 official bands from data/bands.json */
static const ShBandRegEntry k_band_registry[40] = {
    { "band_amedic",    "aceffect_band_61", 28, SH_BB_AMEDIC,    1.0, 2.0, 0.0 },
    { "band_amiya",     "aceffect_band_22", 25, SH_BB_AMIYA,     0.20, 0.30, 0.40 },
    { "band_bldsk",     "aceffect_band_21", 28, SH_BB_PREP_ONLY, 0,0,0 },
    { "band_cannot",    "aceffect_band_34", 27, SH_BB_PREP_ONLY, 0,0,0 },
    { "band_cathy",     "aceffect_band_26", 26, SH_BB_PREP_ONLY, 0,0,0 },
    { "band_chen",      "aceffect_band_39", 25, SH_BB_CHEN,      0,0,0 },
    { "band_chiave",    "aceffect_band_59", 23, SH_BB_PREP_ONLY, 0,0,0 },
    { "band_clementia", "aceffect_band_33", 26, SH_BB_CLEMENTIA, 0,0,0 },
    { "band_damaztic",  "aceffect_band_43", 25, SH_BB_PREP_ONLY, 0,0,0 },
    { "band_doberm",    "aceffect_band_25", 30, SH_BB_PREP_ONLY, 0,0,0 },
    { "band_ducklord",  "aceffect_band_49", 29, SH_BB_PREP_ONLY, 0,0,0 },
    { "band_dusk",      "aceffect_band_45", 28, SH_BB_DUSK,      0.30, 0,0 },
    { "band_duyaoy",    "aceffect_band_28", 29, SH_BB_PREP_ONLY, 0,0,0 },
    { "band_emperor",   "aceffect_band_36", 26, SH_BB_EMPEROR,   -0.50, 0,0 },
    { "band_ermengard", "aceffect_band_48", 27, SH_BB_ERMENGARD, 3.0, 0,0 },
    { "band_fang",      "aceffect_band_57", 24, SH_BB_PREP_ONLY, 0,0,0 },
    { "band_harold",    "aceffect_band_30", 23, SH_BB_PREP_ONLY, 0,0,0 },
    { "band_humus",     "aceffect_band_38", 24, SH_BB_HUMUS,     3.0, 0,0 },
    { "band_ioleta",    "aceffect_band_53", 29, SH_BB_IOLETTA,   0.10, 0.10, 0 },
    { "band_jesica",    "aceffect_band_54", 22, SH_BB_PREP_ONLY, 0,0,0 },
    { "band_justin",    "aceffect_band_47", 23, SH_BB_PREP_ONLY, 0,0,0 },
    { "band_kirara",    "aceffect_band_24", 26, SH_BB_PREP_ONLY, 0,0,0 },
    { "band_lisa",      "aceffect_band_51", 20, SH_BB_PREP_ONLY, 0,0,0 },
    { "band_lmlee",     "aceffect_band_46", 27, SH_BB_PREP_ONLY, 0,0,0 },
    { "band_makiri",    "aceffect_band_56", 24, SH_BB_PREP_ONLY, 0,0,0 },
    { "band_malkie",    "aceffect_band_27", 26, SH_BB_PREP_ONLY, 0,0,0 },
    { "band_mberry",    "aceffect_band_37", 28, SH_BB_MBERRY,    0.25, 0,0 },
    { "band_mlynar",    "aceffect_band_58", 24, SH_BB_PREP_ONLY, 0,0,0 },
    { "band_mlyss",     "aceffect_band_55", 28, SH_BB_PREP_ONLY, 0,0,0 },
    { "band_narant",    "aceffect_band_60", 26, SH_BB_NARANT,    0,0,0 },
    { "band_orchid",    "aceffect_band_23", 30, SH_BB_PREP_ONLY, 0,0,0 },
    { "band_paganini",  "aceffect_band_32", 24, SH_BB_PREP_ONLY, 0,0,0 },
    { "band_pepe",      "aceffect_band_29", 23, SH_BB_PREP_ONLY, 0,0,0 },
    { "band_pith",      "aceffect_band_42", 24, SH_BB_PREP_ONLY, 0,0,0 },
    { "band_qalaisa",   "aceffect_band_35", 25, SH_BB_QALAISA,   0.20, 10.0, 0 },
    { "band_quintus",   "aceffect_band_41", 31, SH_BB_PREP_ONLY, 0,0,0 },
    { "band_sarkazb",   "aceffect_band_44", 45, SH_BB_PREP_ONLY, 0,0,0 },
    { "band_sciurus",   "aceffect_band_31", 24, SH_BB_PREP_ONLY, 0,0,0 },
    { "band_vodfox",    "aceffect_band_52", 22, SH_BB_PREP_ONLY, 0,0,0 },
    { "band_yu",        "aceffect_band_50", 27, SH_BB_PREP_ONLY, 0,0,0 },
};

static int32_t find_band_idx(const char *band_id) {
    if (!band_id || !*band_id) return -1;
    int32_t lo = 0, hi = 39;
    while (lo <= hi) {
        int32_t mid = lo + (hi - lo) / 2;
        int cmp = strcmp(k_band_registry[mid].band_id, band_id);
        if (cmp == 0) return mid;
        if (cmp < 0) lo = mid + 1;
        else hi = mid - 1;
    }
    return -1;
}

int32_t sh_bands_full_registered_count(void) {
    return 40;
}

bool sh_bands_full_has_handler(const char *band_id) {
    return find_band_idx(band_id) >= 0;
}

bool sh_bands_full_has_combat_trigger(const char *band_id) {
    int32_t idx = find_band_idx(band_id);
    return idx >= 0 && k_band_registry[idx].behavior != SH_BB_PREP_ONLY;
}

typedef struct AmedicTouchEntry {
    const ShBattle *battle;
    double last_time;
    int32_t slot;
    int32_t uid;
    int32_t extra_atk_seq;
    bool in_extra;
    double pending_main_heal;
} AmedicTouchEntry;

static AmedicTouchEntry g_amedic_touch[SH_MAX_PLAYERS];

static void amedic_touch_reset_if_stale(const ShBattle *b) {
    for (int32_t i = 0; i < SH_MAX_PLAYERS; i++) {
        if (g_amedic_touch[i].battle == b && g_amedic_touch[i].last_time > b->time + SH_CSYS_EPS) {
            g_amedic_touch[i].battle = NULL;
            g_amedic_touch[i].slot = -1;
            g_amedic_touch[i].uid = 0;
        }
    }
}

static AmedicTouchEntry *amedic_touch_find(const ShBattle *b, int32_t slot) {
    amedic_touch_reset_if_stale(b);
    if (!valid_slot(b, slot)) return NULL;
    int32_t uid = b->units[slot].id;
    for (int32_t i = 0; i < SH_MAX_PLAYERS; i++) {
        if (g_amedic_touch[i].battle == b && g_amedic_touch[i].slot == slot && g_amedic_touch[i].uid == uid) {
            g_amedic_touch[i].last_time = b->time;
            return &g_amedic_touch[i];
        }
    }
    return NULL;
}

static void on_bands_amedic_heal(ShBattle *b, ShHookCtx *hctx, void *user_ctx) {
    ShCombatSystemsCtx *ctx = (ShCombatSystemsCtx *)user_ctx;
    if (!b || !hctx || !ctx || !valid_slot(b, hctx->source_slot) || !valid_slot(b, hctx->target_slot)) return;
    AmedicTouchEntry *te = amedic_touch_find(b, hctx->source_slot);
    if (!te) return;
    ShUnit *u = &b->units[hctx->source_slot];
    ShUnit *tg = &b->units[hctx->target_slot];
    if (!unit_on_field(u) || !tg->alive) return;
    bool sk_on = (u->ally_idx >= 0 && b->ally_ranges && b->ally_ranges[u->ally_idx].skill.active);
    double raw_base = hctx->amount;
    if (sk_on) {
        const ShUnitStats *tgs = sh_unit_stats_fast(b, tg);
        double eff_hp = tg->hp + (te->in_extra ? te->pending_main_heal : 0.0);
        double hr = (tgs->max_hp > 0.0) ? fmin(1.0, eff_hp / tgs->max_hp) : 1.0;
        if (hr < 0.5 - 1e-9) hctx->amount *= 1.5;
    }
    /* T0: grant +3 SP to healed ally */
    if (tg->kind != SH_KIND_DEVICE) {
        unit_gain_sp_ex(b, ctx, hctx->target_slot, 3.0, false);
    }
    /* S3 extra heal (30% of main heal base) once per heal action */
    if (sk_on && !te->in_extra && raw_base > 0.0) {
        int32_t seq = u->stat_attacks + 1;
        if (te->extra_atk_seq != seq) {
            te->extra_atk_seq = seq;
            int32_t best = hctx->target_slot;
            const ShUnitStats *b0s = sh_unit_stats_fast(b, tg);
            double best_r = (b0s->max_hp > 0.0) ? fmin(1.0, (tg->hp + hctx->amount) / b0s->max_hp) : 1.0;
            for (int32_t i = 0; i < b->ally_count; i++) {
                int32_t as = b->ally_slots[i];
                ShUnit *a = &b->units[as];
                if (as == hctx->target_slot || !unit_on_field(a) || a->kind == SH_KIND_DEVICE) continue;
                if (a->player_idx != u->player_idx) continue;
                const ShUnitStats *as_st = sh_unit_stats_fast(b, a);
                if (as_st->flags & (SH_FLAG_NO_HEAL | SH_FLAG_HEAL_FREE)) continue;
                int32_t md = abs(a->tile_r - tg->tile_r) + abs(a->tile_c - tg->tile_c);
                if (md != 1) continue;
                double r = (as_st->max_hp > 0.0) ? (a->hp / as_st->max_hp) : 1.0;
                if (r < best_r - 1e-9) { best = as; best_r = r; }
            }
            te->in_extra = true;
            te->pending_main_heal = (best == hctx->target_slot) ? hctx->amount : 0.0;
            sh_heal_unit(b, u->slot, best, raw_base * 0.30, false);
            te->pending_main_heal = 0.0;
            te->in_extra = false;
        }
    }
}

static void on_bands_amedic_death(ShBattle *b, ShHookCtx *hctx, void *user_ctx) {
    (void)user_ctx;
    if (!b || !hctx || !valid_slot(b, hctx->unit_slot)) return;
    amedic_touch_reset_if_stale(b);
    ShUnit *d = &b->units[hctx->unit_slot];
    if (d->kind != SH_KIND_OP) return;
    int32_t dk = d->tile_r * SH_COLS + d->tile_c;
    if (dk < 0 || dk >= SH_TILES) return;
    for (int32_t i = 0; i < SH_MAX_PLAYERS; i++) {
        AmedicTouchEntry *te = &g_amedic_touch[i];
        if (te->battle != b || !valid_slot(b, te->slot)) continue;
        ShUnit *u = &b->units[te->slot];
        if (u->id != te->uid || !unit_on_field(u) || u->player_idx != d->player_idx || u->slot == d->slot) continue;
        if (u->ally_idx >= 0 && b->ally_ranges &&
            (b->ally_ranges[u->ally_idx].range_key_bits[dk >> 6] & (UINT64_C(1) << (dk & 63)))) {
            ShSkill *sk = &b->ally_ranges[u->ally_idx].skill;
            if (sk->enabled && !sk->active) {
                sk->sp += 5.0;
                if (sk->sp > sk->sp_cost) sk->sp = sk->sp_cost;
            }
        }
    }
}

static void spawn_amedic_map_char(ShBattle *b, ShCombatSystemsCtx *ctx, int32_t pidx) {
    if (!valid_player(b, pidx) || ctx->players[pidx].band_amedic_spawned) return;
    ctx->players[pidx].band_amedic_spawned = true;
    amedic_touch_reset_if_stale(b);
    int32_t elites = 0;
    for (int32_t i = 0; i < b->ally_count; i++) {
        int32_t s = b->ally_slots[i];
        if (valid_slot(b, s) && b->units[s].player_idx == pidx && unit_is_op(&b->units[s]) &&
            unit_on_field(&b->units[s]) && unit_is_elite(ctx, s)) {
            elites++;
        }
    }
    bool is_touch = (elites >= 2);
    int32_t r = ctx->has_map_char_pos ? ctx->map_char_r : 10;
    int32_t c = ctx->has_map_char_pos ? ctx->map_char_c : 2;
    if (b->occ[r * SH_COLS + c] >= 0) {
        const ShGrid *g = sh_battle_grid_ro(b);
        for (int32_t rr = g->rect.r0; rr <= g->rect.r1; rr++) {
            bool found = false;
            for (int32_t cc = g->rect.c0; cc <= g->rect.c1; cc++) {
                if (b->occ[rr * SH_COLS + cc] < 0) { r = rr; c = cc; found = true; break; }
            }
            if (found) break;
        }
    }
    ShUnitBase ub;
    memset(&ub, 0, sizeof(ub));
    ub.max_hp = is_touch ? 1314.0 : 1202.0;
    ub.atk = is_touch ? 490.0 : 332.0;
    ub.def = is_touch ? 135.0 : 102.0;
    ub.res = 0.0;
    ub.aspd = 100.0;
    ub.bat = 2.85;
    ub.block_cnt = 1.0;
    ub.sp_recovery = 1.0;
    ShAttackProfile prof;
    memset(&prof, 0, sizeof(prof));
    prof.dmg_type = SH_DMG_HEAL;
    prof.is_heal = true;
    prof.ranged = true;
    prof.max_targets = 1;
    prof.multi_hit = 1;
    prof.dmg_mul = 1.0;
    ShSkill sk;
    memset(&sk, 0, sizeof(sk));
    sk.enabled = true;
    sk.auto_cast = false;
    sk.sp_type = 0;
    sk.dmg_type_override = -1;
    if (is_touch) {
        sk.sp_cost = 70.0;
        sk.init_sp = 50.0;
        sk.sp = 50.0;
        sk.duration = 40.0;
        sk.atk_pct_bonus = 0.40;
        sk.max_targets_override = 2;
        sk.range_extend_bonus = 2;
    } else {
        sk.sp_cost = 32.0;
        sk.init_sp = 10.0;
        sk.sp = 10.0;
        sk.duration = 25.0;
        sk.atk_pct_bonus = 0.50;
    }
    int32_t range_rc[] = { -1,0, 0,0, 1,0, -1,1, 0,1, 1,1, -1,2, 0,2, 1,2, -1,3, 0,3, 1,3 };
    int32_t slot = sh_battle_add_ally(b, pidx, SH_KIND_TOKEN, r, c, SH_DIR_RIGHT, false, &ub, &prof, &sk, range_rc, 12);
    if (slot >= 0) {
        b->units[slot].aggro_seq = -1; /* preBattleAggroSeq precedes ordinary ops */
        csys_deploy_spawned_ally(b, slot, true);
        if (!is_touch) {
            ShBuff tb;
            buff_init(&tb, sh_key_hash("token:cmedic_t0"), INFINITY, SH_REFRESH_REPLACE, true);
            buff_set_add(&tb, SH_ADD_ATK_PCT, 0.04);
            sh_unit_add_buff(b, &b->units[slot], &tb);
        } else {
            g_amedic_touch[pidx].battle = b;
            g_amedic_touch[pidx].last_time = b->time;
            g_amedic_touch[pidx].slot = slot;
            g_amedic_touch[pidx].uid = b->units[slot].id;
            g_amedic_touch[pidx].extra_atk_seq = 0;
            g_amedic_touch[pidx].in_extra = false;
            g_amedic_touch[pidx].pending_main_heal = 0.0;
        }
        ctx->map_chars_spawned++;
        ctx->bands_triggered++;
    }
}

static void on_bands_battle_start(ShBattle *b, ShHookCtx *hctx, void *user_ctx) {
    (void)hctx;
    ShCombatSystemsCtx *ctx = (ShCombatSystemsCtx *)user_ctx;

    for (int32_t p = 0; p < b->player_count && p < SH_MAX_PLAYERS; p++) {
        ShPlayerCombatRuntime *pr = &ctx->players[p];
        int32_t bi = pr->band_idx;
        ShBandBehavior beh = (bi >= 0) ? k_band_registry[bi].behavior : SH_BB_PREP_ONLY;

        /* Amiya: >= 3/4/5 active bonds -> ATK/HP +20%/30%/40% */
        if (beh == SH_BB_AMIYA) {
            int32_t n = sh_csys_active_bond_count(ctx, p);
            double v = (n >= 5) ? 0.40 : (n >= 4) ? 0.30 : (n >= 3) ? 0.20 : 0.0;
            if (v > 0.0) {
                uint32_t k = sh_key_hash("band:band_amiya");
                ShBuff bf;
                buff_init(&bf, k, INFINITY, SH_REFRESH_REPLACE, true);
                buff_set_add(&bf, SH_ADD_ATK_PCT, v);
                buff_set_add(&bf, SH_ADD_HP_PCT, v);
                for (int32_t i = 0; i < b->ally_count; i++) {
                    int32_t s = b->ally_slots[i];
                    if (valid_slot(b, s) && b->units[s].player_idx == p && unit_is_op(&b->units[s])) {
                        add_passive_buff(b, &b->units[s], k, &bf);
                    }
                }
                ctx->bands_triggered++;
            }
        }
        /* Mulberry: mark rightmost column units */
        else if (beh == SH_BB_MBERRY) {
            int32_t max_col = -1000000;
            for (int32_t i = 0; i < b->ally_count; i++) {
                int32_t s = b->ally_slots[i];
                if (!valid_slot(b, s) || b->units[s].player_idx != p || !unit_on_field(&b->units[s])) continue;
                int32_t col = board_col(b, &b->units[s], false);
                if (col > max_col) max_col = col;
            }
            for (int32_t i = 0; i < b->ally_count; i++) {
                int32_t s = b->ally_slots[i];
                if (!valid_slot(b, s) || b->units[s].player_idx != p || !unit_on_field(&b->units[s])) continue;
                if (board_col(b, &b->units[s], false) == max_col) ctx->units[s].mulberry_chosen = true;
            }
        }
        /* Dusk: >= 2 ops with same base_chess_id -> ATK +30% */
        else if (beh == SH_BB_DUSK) {
            uint32_t k = sh_key_hash("band:band_dusk");
            ShBuff bf;
            buff_init(&bf, k, INFINITY, SH_REFRESH_REPLACE, true);
            buff_set_add(&bf, SH_ADD_ATK_PCT, 0.30);
            for (int32_t i = 0; i < b->ally_count; i++) {
                int32_t s = b->ally_slots[i];
                if (!valid_slot(b, s) || b->units[s].player_idx != p || !unit_is_op(&b->units[s]) || !unit_on_field(&b->units[s])) continue;
                int32_t bid = ctx->units[s].base_chess_id;
                if (bid <= 0) continue;
                int32_t cnt = 0;
                for (int32_t j = 0; j < b->ally_count; j++) {
                    int32_t os = b->ally_slots[j];
                    if (valid_slot(b, os) && b->units[os].player_idx == p && unit_is_op(&b->units[os]) &&
                        unit_on_field(&b->units[os]) && ctx->units[os].base_chess_id == bid) cnt++;
                }
                if (cnt >= 2) {
                    add_passive_buff(b, &b->units[s], k, &bf);
                    ctx->bands_triggered++;
                }
            }
        }
        /* Ioletta: n elite ops -> all elites ATK +(0.1*n), HP +(0.1*n) */
        else if (beh == SH_BB_IOLETTA) {
            int32_t n = 0;
            for (int32_t i = 0; i < b->ally_count; i++) {
                int32_t s = b->ally_slots[i];
                if (valid_slot(b, s) && b->units[s].player_idx == p && unit_is_op(&b->units[s]) &&
                    unit_on_field(&b->units[s]) && unit_is_elite(ctx, s)) n++;
            }
            if (n > 0) {
                uint32_t k = sh_key_hash("band:band_ioleta");
                ShBuff bf;
                buff_init(&bf, k, INFINITY, SH_REFRESH_REPLACE, true);
                buff_set_add(&bf, SH_ADD_ATK_PCT, 0.10 * (double)n);
                buff_set_add(&bf, SH_ADD_HP_PCT, 0.10 * (double)n);
                for (int32_t i = 0; i < b->ally_count; i++) {
                    int32_t s = b->ally_slots[i];
                    if (valid_slot(b, s) && b->units[s].player_idx == p && unit_is_op(&b->units[s]) &&
                        unit_on_field(&b->units[s]) && unit_is_elite(ctx, s)) {
                        add_passive_buff(b, &b->units[s], k, &bf);
                    }
                }
                ctx->bands_triggered++;
            }
        }

        /* Touch / Reserve Medic retained team grant */
        if (beh == SH_BB_AMEDIC || pr->spec.has_amedic_team_grant) {
            spawn_amedic_map_char(b, ctx, p);
        }

        /* Generic regulation / standard band stat buff */
        if (pr->spec.has_generic_band_buff) {
            uint32_t kg = key_hash_fmt("band:generic", p, 0);
            ShBuff bf;
            buff_init(&bf, kg, INFINITY, SH_REFRESH_REPLACE, true);
            if (pr->spec.generic_band_atk != 0.0) buff_set_add(&bf, SH_ADD_ATK_PCT, pr->spec.generic_band_atk);
            if (pr->spec.generic_band_hp != 0.0) buff_set_add(&bf, SH_ADD_HP_PCT, pr->spec.generic_band_hp);
            if (pr->spec.generic_band_aspd != 0.0) buff_set_add(&bf, SH_ADD_ASPD, pr->spec.generic_band_aspd);
            for (int32_t i = 0; i < b->ally_count; i++) {
                int32_t s = b->ally_slots[i];
                if (!valid_slot(b, s) || b->units[s].player_idx != p || !unit_is_op(&b->units[s])) continue;
                if (pr->spec.generic_band_elite_only && !unit_is_elite(ctx, s)) continue;
                add_passive_buff(b, &b->units[s], kg, &bf);
            }
        }
    }

    /* Command marks battleStart (act3autochess_band12_buff start_dead, treasure chest spawn) */
    for (int32_t i = 0; i < ctx->cmd_mark_count; i++) {
        ShCmdMarkRuntime *cm = &ctx->cmd_marks[i];
        if (!cm->active) continue;
        if (cm->spec.kind == SH_CMDMARK_REVIVE && cm->spec.start_dead && valid_slot(b, cm->spec.unit_slot)) {
            ShUnit *u = &b->units[cm->spec.unit_slot];
            if (unit_on_field(u)) {
                u->hp = 0.0;
                u->alive = false;
                ShCsysHookMeta dmeta;
                sh_csys_hook_meta_init(&dmeta);
                dmeta.death_reason = SH_CSYS_DEATH_KILLED;
                ShHookCtx dctx;
                sh_hook_ctx_init(&dctx);
                dctx.unit_slot = cm->spec.unit_slot;
                dctx.target_slot = cm->spec.unit_slot;
                dctx.user_data = &dmeta;
                sh_hooks_emit(ctx->bus, b, SH_HOOK_DEATH, &dctx);
            }
        } else if (cm->spec.kind == SH_CMDMARK_CHEST) {
            ShUnitBase ub;
            memset(&ub, 0, sizeof(ub));
            ub.max_hp = 100.0;
            ShAttackProfile prof;
            memset(&prof, 0, sizeof(prof));
            prof.no_attack = true;
            int32_t range_rc[] = { 0, 0 };
            int32_t cs = sh_battle_add_ally(b, cm->spec.player_idx, SH_KIND_DEVICE, cm->spec.row, cm->spec.col,
                                            SH_DIR_RIGHT, true, &ub, &prof, NULL, range_rc, 1);
            if (cs >= 0) {
                cm->chest_slot = cs;
                cm->spawned = true;
                ShBuff bf;
                uint32_t kc = key_hash_fmt("command:chest", cm->spec.id, 0);
                buff_init(&bf, kc, INFINITY, SH_REFRESH_REPLACE, true);
                bf.flags = SH_FLAG_UNTARGETABLE | SH_FLAG_INVULNERABLE | SH_FLAG_NO_MOVE;
                add_passive_buff(b, &b->units[cs], kc, &bf);
            }
        }
    }
}

static void on_bands_death_revive(ShBattle *b, ShHookCtx *hctx, void *user_ctx) {
    ShCombatSystemsCtx *ctx = (ShCombatSystemsCtx *)user_ctx;
    int32_t slot = hctx->unit_slot >= 0 ? hctx->unit_slot : hctx->target_slot;
    if (!valid_slot(b, slot) || hctx->prevented) return;
    ShUnit *u = &b->units[slot];
    if (!unit_is_op(u) || !valid_player(b, u->player_idx)) return;
    int32_t pidx = u->player_idx;
    ShPlayerCombatRuntime *pr = &ctx->players[pidx];

    /* Band Ermengarde (prio 12) */
    if (pr->band_idx >= 0 && k_band_registry[pr->band_idx].behavior == SH_BB_ERMENGARD &&
        pr->band_revives_used < 3) {
        if (sh_csys_revive_now(b, ctx, hctx, SH_CSYS_REVIVE_BAND)) {
            pr->band_revives_used++;
            ctx->bands_triggered++;
            return;
        }
    }

    /* Command mark act3autochess_band12_buff (prio 12) */
    for (int32_t i = 0; i < ctx->cmd_mark_count; i++) {
        ShCmdMarkRuntime *cm = &ctx->cmd_marks[i];
        if (cm->active && cm->spec.kind == SH_CMDMARK_REVIVE && cm->spec.unit_slot == slot && cm->revives_left > 0) {
            if (sh_csys_revive_now(b, ctx, hctx, SH_CSYS_REVIVE_BAND)) {
                cm->revives_left--;
                ctx->bands_triggered++;
                return;
            }
        }
    }
}

static void on_bands_death_other(ShBattle *b, ShHookCtx *hctx, void *user_ctx) {
    ShCombatSystemsCtx *ctx = (ShCombatSystemsCtx *)user_ctx;
    int32_t slot = hctx->unit_slot >= 0 ? hctx->unit_slot : hctx->target_slot;
    if (!valid_slot(b, slot)) return;
    const ShCsysHookMeta *meta = hook_meta_ro(hctx);
    if (meta && meta->death_reason != SH_CSYS_DEATH_KILLED) return;
    ShUnit *d = &b->units[slot];
    if (!unit_is_op(d) || !valid_player(b, d->player_idx)) return;
    int32_t pidx = d->player_idx;
    ShPlayerCombatRuntime *pr = &ctx->players[pidx];
    if (pr->band_idx < 0) return;
    ShBandBehavior beh = k_band_registry[pr->band_idx].behavior;

    /* Clementia: egir op KO -> +tier active egir layers */
    if (beh == SH_BB_CLEMENTIA && (unit_effective_own_bonds(ctx, slot) & SH_FBOND_BIT(SH_FBOND_EGIR)) != 0u) {
        int32_t got = sh_csys_add_bond_layers(b, ctx, pidx, SH_FBOND_EGIR, unit_tier(ctx, slot),
                                              slot, SH_CSYS_LAYER_BAND, true);
        if (got > 0) ctx->bands_triggered++;
    }
    /* Kalisha (Qalaisa): op KO -> every other player ally on field stacks ATK +20% (cap 10) */
    else if (beh == SH_BB_QALAISA) {
        ctx->units[slot].kalisha_stacks = 0;
        uint32_t k = sh_key_hash("band:band_qalaisa");
        for (int32_t i = 0; i < b->ally_count; i++) {
            int32_t as = b->ally_slots[i];
            if (as == slot || !valid_slot(b, as) || b->units[as].player_idx != pidx || !unit_on_field(&b->units[as])) continue;
            if (ctx->units[as].kalisha_stacks < 10) ctx->units[as].kalisha_stacks++;
            ShBuff bf;
            buff_init(&bf, k, INFINITY, SH_REFRESH_REPLACE, false);
            buff_set_add(&bf, SH_ADD_ATK_PCT, 0.20 * (double)ctx->units[as].kalisha_stacks);
            sh_unit_add_buff(b, &b->units[as], &bf);
        }
        ctx->bands_triggered++;
    }
}

static void on_bands_deploy(ShBattle *b, ShHookCtx *hctx, void *user_ctx) {
    ShCombatSystemsCtx *ctx = (ShCombatSystemsCtx *)user_ctx;
    int32_t slot = hctx->unit_slot >= 0 ? hctx->unit_slot : hctx->target_slot;
    if (!valid_slot(b, slot)) return;
    ShUnit *u = &b->units[slot];
    if (!unit_is_op(u) || !valid_player(b, u->player_idx)) return;
    ShPlayerCombatRuntime *pr = &ctx->players[u->player_idx];

    /* Emperor: every deploy stacks uncapped 0.5x redeployMul */
    if (pr->band_idx >= 0 && k_band_registry[pr->band_idx].behavior == SH_BB_EMPEROR) {
        uint32_t k = sh_key_hash("band:band_emperor");
        ShBuff bf;
        buff_init(&bf, k, INFINITY, SH_REFRESH_STACK, true);
        bf.max_stacks = 1000000;
        buff_set_mul(&bf, SH_MUL_REDEPLOY, 0.50);
        sh_unit_add_buff(b, u, &bf);
        ctx->bands_triggered++;
    }
}

static void on_bands_attack(ShBattle *b, ShHookCtx *hctx, void *user_ctx) {
    ShCombatSystemsCtx *ctx = (ShCombatSystemsCtx *)user_ctx;
    int32_t ss = hctx->source_slot >= 0 ? hctx->source_slot : hctx->unit_slot;
    if (!valid_slot(b, ss) || !b->units[ss].alive) return;
    int32_t pidx = b->units[ss].player_idx;
    if (valid_player(b, pidx) && ctx->players[pidx].band_idx >= 0 &&
        k_band_registry[ctx->players[pidx].band_idx].behavior == SH_BB_MBERRY &&
        ctx->units[ss].mulberry_chosen) {
        if (sh_rng_chance(&b->rng, 0.25)) {
            if (sh_csys_add_shield_layer(b, ctx, ss, sh_key_hash("band:band_mberry:shield"), 1)) {
                ctx->bands_triggered++;
            }
        }
    }
    for (int32_t i = 0; i < ctx->cmd_mark_count; i++) {
        ShCmdMarkRuntime *cm = &ctx->cmd_marks[i];
        if (cm->active && cm->spec.kind == SH_CMDMARK_SHIELD_ATK && cm->spec.unit_slot == ss &&
            unit_on_field(&b->units[ss]) && sh_rng_chance(&b->rng, cm->spec.prob)) {
            sh_csys_add_shield_layer(b, ctx, ss, key_hash_fmt("command:shield", cm->spec.id, 0), 1);
            ctx->bands_triggered++;
        }
    }
}

static void on_bands_skill_end(ShBattle *b, ShHookCtx *hctx, void *user_ctx) {
    ShCombatSystemsCtx *ctx = (ShCombatSystemsCtx *)user_ctx;
    int32_t slot = hctx->unit_slot >= 0 ? hctx->unit_slot : hctx->source_slot;
    if (!valid_slot(b, slot) || !unit_on_field(&b->units[slot]) || !unit_is_ground_op(ctx, b, slot)) return;
    int32_t pidx = b->units[slot].player_idx;
    if (!valid_player(b, pidx) || ctx->players[pidx].band_idx < 0) return;
    if (k_band_registry[ctx->players[pidx].band_idx].behavior != SH_BB_HUMUS) return;

    /* Humus: random N4 neighbor op gains +3 SP */
    static const int32_t N4[4][2] = { {1,0}, {-1,0}, {0,1}, {0,-1} };
    const ShUnit *u = &b->units[slot];
    int32_t cands[4], cc = 0;
    for (int32_t d = 0; d < 4; d++) {
        int32_t as = ally_op_at_tile(b, u->tile_r + N4[d][0], u->tile_c + N4[d][1]);
        if (as >= 0 && b->units[as].player_idx == pidx &&
            (ctx->units[as].skill_rt != NULL || b->units[as].has_skill)) {
            cands[cc++] = as;
        }
    }
    if (cc > 0) {
        int32_t pick = cands[cc > 1 ? sh_rng_int(&b->rng, cc) : 0];
        unit_gain_sp_ex(b, ctx, pick, 3.0, false);
        ctx->bands_triggered++;
    }
}

static void on_bands_hit_chen(ShBattle *b, ShHookCtx *hctx, void *user_ctx) {
    ShCombatSystemsCtx *ctx = (ShCombatSystemsCtx *)user_ctx;
    int32_t ss = hctx->source_slot, ts = hctx->target_slot;
    if (!valid_slot(b, ss) || !valid_slot(b, ts) || !unit_is_op(&b->units[ss]) || b->units[ts].side != SH_SIDE_ENEMY) return;
    int32_t pidx = b->units[ss].player_idx;
    if (!valid_player(b, pidx) || ctx->players[pidx].band_idx < 0) return;
    if (k_band_registry[ctx->players[pidx].band_idx].behavior != SH_BB_CHEN) return;

    ShDmgType nt = sh_csys_weakness_retype(b, ss, ts, hctx->amount, hctx->dmg_type,
                                           hctx->def_ign_flat, hctx->def_ign_pct,
                                           hctx->res_ign_flat, hctx->res_ign_pct);
    if (nt != hctx->dmg_type) {
        hctx->dmg_type = nt;
        ctx->weakness_retypes++;
    }
    ctx->bands_triggered++;
}

static void on_bands_damaged_mark(ShBattle *b, ShHookCtx *hctx, void *user_ctx) {
    ShCombatSystemsCtx *ctx = (ShCombatSystemsCtx *)user_ctx;
    int32_t ts = hctx->target_slot;
    if (!valid_slot(b, ts) || !(hctx->amount > 0.0)) return;
    for (int32_t i = 0; i < ctx->cmd_mark_count; i++) {
        ShCmdMarkRuntime *cm = &ctx->cmd_marks[i];
        if (!cm->active || cm->used || cm->spec.kind != SH_CMDMARK_RESERVE_SWAP || cm->spec.unit_slot != ts) continue;
        cm->used = true;
        ShUnit *u = &b->units[ts];
        u->alive = false;
        u->removed = true;
        u->respawn_at = INFINITY;
        if (sh_grid_in_bounds(u->tile_r, u->tile_c) && b->occ[u->tile_r * SH_COLS + u->tile_c] == ts) {
            b->occ[u->tile_r * SH_COLS + u->tile_c] = -1;
        }
        if (valid_slot(b, cm->spec.reserve_slot)) {
            b->units[cm->spec.reserve_slot].defer_deploy = false;
            csys_redeploy_unit(b, ctx, cm->spec.reserve_slot, true, u->tile_r, u->tile_c, false);
        }
        ctx->bands_triggered++;
    }
}

static void on_bands_tick_marks(ShBattle *b, ShHookCtx *hctx, void *user_ctx) {
    (void)hctx;
    ShCombatSystemsCtx *ctx = (ShCombatSystemsCtx *)user_ctx;
    for (int32_t i = 0; i < ctx->cmd_mark_count; i++) {
        ShCmdMarkRuntime *cm = &ctx->cmd_marks[i];
        if (!cm->active) continue;
        if (cm->spec.kind == SH_CMDMARK_FEAR_TILE) {
            for (int32_t ei = 0; ei < b->enemy_count; ei++) {
                int32_t es = b->enemy_slots[ei];
                if (!valid_slot(b, es) || !b->units[es].alive || b->units[es].hidden) continue;
                ShUnit *e = &b->units[es];
                if ((int32_t)llround(e->y) != cm->spec.row || (int32_t)llround(e->x) != cm->spec.col) continue;
                bool seen = false;
                for (int32_t j = 0; j < cm->feared_count; j++) if (cm->feared_ids[j] == e->id) { seen = true; break; }
                if (seen) continue;
                if (cm->feared_count < 64) cm->feared_ids[cm->feared_count++] = e->id;
                sh_csys_apply_status(b, ctx, -1, es, SH_STATUS_FEAR, cm->spec.fear_dur > 0.0 ? cm->spec.fear_dur : 3.0, 0.0);
                ctx->bands_triggered++;
            }
        } else if (cm->spec.kind == SH_CMDMARK_CHEST && cm->spawned && !cm->touched) {
            for (int32_t ei = 0; ei < b->enemy_count; ei++) {
                int32_t es = b->enemy_slots[ei];
                if (!valid_slot(b, es) || b->units[es].hidden || !b->units[es].alive) continue;
                if (b->units[es].tile_r == cm->spec.row && b->units[es].tile_c == cm->spec.col) {
                    cm->touched = true;
                    if (valid_slot(b, cm->chest_slot)) {
                        b->units[cm->chest_slot].alive = false;
                        b->units[cm->chest_slot].removed = true;
                    }
                    break;
                }
            }
        }
    }
}

static void on_bands_battle_end(ShBattle *b, ShHookCtx *hctx, void *user_ctx) {
    (void)hctx;
    ShCombatSystemsCtx *ctx = (ShCombatSystemsCtx *)user_ctx;
    for (int32_t i = 0; i < ctx->cmd_mark_count; i++) {
        ShCmdMarkRuntime *cm = &ctx->cmd_marks[i];
        if (!cm->active || cm->spec.kind != SH_CMDMARK_CHEST) continue;
        if (cm->spawned && !cm->touched && valid_slot(b, cm->chest_slot) && b->units[cm->chest_slot].alive) {
            if (cm->spec.coin_reward > 0) ctx->chest_coins_awarded += cm->spec.coin_reward;
        }
    }
}

bool sh_bands_full_attach(ShBattle *b, const ShDataStore *ds, ShCombatSystemsCtx *ctx) {
    (void)ds;
    if (!b || !ctx || !ctx->bus) return false;
    if (ctx->bands_attached) return true;
    ctx->bands_attached = true;

    for (int32_t p = 0; p < b->player_count && p < SH_MAX_PLAYERS; p++) {
        ctx->players[p].band_idx = find_band_idx(ctx->players[p].spec.band_id);
    }

    sh_hooks_on(ctx->bus, SH_HOOK_BATTLE_START, on_bands_battle_start, ctx, 0, -1, false);
    sh_hooks_on(ctx->bus, SH_HOOK_DEATH, on_bands_death_revive, ctx, SH_CSYS_PRIO_BAND_REVIVE - 20, -1, false);
    sh_hooks_on(ctx->bus, SH_HOOK_DEATH, on_bands_death_other, ctx, 0, -1, false);
    sh_hooks_on(ctx->bus, SH_HOOK_DEPLOY, on_bands_deploy, ctx, 0, -1, false);
    sh_hooks_on(ctx->bus, SH_HOOK_ATTACK, on_bands_attack, ctx, 0, -1, false);
    sh_hooks_on(ctx->bus, SH_HOOK_SKILL_END, on_bands_skill_end, ctx, 0, -1, false);
    sh_hooks_on(ctx->bus, SH_HOOK_HIT, on_bands_hit_chen, ctx, SH_CSYS_PRIO_WEAKNESS_HIT, -1, false);
    sh_hooks_on(ctx->bus, SH_HOOK_DAMAGED, on_bands_damaged_mark, ctx, -100, -1, false);
    sh_hooks_on(ctx->bus, SH_HOOK_HEAL, on_bands_amedic_heal, ctx, 10, -1, false);
    sh_hooks_on(ctx->bus, SH_HOOK_DEATH, on_bands_amedic_death, ctx, 0, -1, false);
    sh_hooks_on(ctx->bus, SH_HOOK_TICK, on_bands_tick_marks, ctx, 0, -1, false);
    sh_hooks_on(ctx->bus, SH_HOOK_BATTLE_END, on_bands_battle_end, ctx, 0, -1, false);
    return true;
}

/* =========================================================================
 * Part 5: Unified Lifecycle & Attachment Entrypoint
 * ========================================================================= */

static void on_master_tick_autostart(ShBattle *b, ShHookCtx *hctx, void *user_ctx) {
    (void)hctx;
    ShCombatSystemsCtx *ctx = (ShCombatSystemsCtx *)user_ctx;
    if (!b || !ctx || ctx->battle_start_ran || !b->started) return;
    ctx->battle_start_ran = true;
    ShHookCtx bsctx;
    sh_hook_ctx_init(&bsctx);
    sh_hooks_emit(ctx->bus, b, SH_HOOK_BATTLE_START, &bsctx);
}

static void on_master_battle_start_latch(ShBattle *b, ShHookCtx *hctx, void *user_ctx) {
    (void)b; (void)hctx;
    ShCombatSystemsCtx *ctx = (ShCombatSystemsCtx *)user_ctx;
    if (ctx) ctx->battle_start_ran = true;
}

void sh_combat_systems_spec_init(ShCombatSystemsSpec *spec) {
    if (!spec) return;
    memset(spec, 0, sizeof(*spec));
    for (int32_t i = 0; i < SH_CSYS_MAX_GARRISONS; i++) {
        spec->garrisons[i].unit_slot = -1;
        spec->garrisons[i].grant_spec_idx = -1;
        spec->garrisons[i].divide_num = 1.0;
        spec->garrisons[i].check_cnt = 1;
        spec->garrisons[i].prob = 1.0;
    }
    for (int32_t i = 0; i < SH_CSYS_MAX_CMD_MARKS; i++) {
        spec->cmd_marks[i].unit_slot = -1;
        spec->cmd_marks[i].reserve_slot = -1;
    }
}

void sh_combat_systems_ctx_init(ShCombatSystemsCtx *ctx) {
    if (!ctx) return;
    memset(ctx, 0, sizeof(*ctx));
    for (int32_t p = 0; p < SH_MAX_PLAYERS; p++) {
        ctx->players[p].band_idx = -1;
        ctx->players[p].field_hammer_at = -1e9;
    }
    for (int32_t i = 0; i < SH_MAX_UNITS; i++) {
        ctx->units[i].sira_stealth_end = -INFINITY;
        ctx->units[i].stead_cd_at = -1e9;
        ctx->units[i].raid_last_jump_at = -1e9;
        ctx->units[i].indom_last_at = -1e9;
        ctx->units[i].hammer_lock_deploy_seq = -1;
        ctx->units[i].undying_until = -1e9;
        ctx->units[i].solvent_at = -1e9;
        ctx->units[i].reg_kaz_window_until = -1e9;
        ctx->units[i].reg_sira_cd_until = -1e9;
        ctx->units[i].reg_iberia_hit_cd = -1e9;
        ctx->units[i].reg_iberia_src_slot = -1;
        ctx->units[i].reg_ursus_bleed_src = -1;
    }
}

typedef struct {
    const ShBattle *battle;
    const ShCombatSystemsCtx *ctx;
} ShCsysBattleBinding;

#define SH_CSYS_BIND_CAP 16
static _Thread_local ShCsysBattleBinding g_csys_bindings[SH_CSYS_BIND_CAP];

static void csys_bind_register(const ShBattle *b, const ShCombatSystemsCtx *ctx) {
    if (!b || !ctx) return;
    int32_t free_i = -1;
    for (int32_t i = 0; i < SH_CSYS_BIND_CAP; i++) {
        if (g_csys_bindings[i].battle == b || g_csys_bindings[i].ctx == ctx) {
            g_csys_bindings[i].battle = b;
            g_csys_bindings[i].ctx = ctx;
            return;
        }
        if (free_i < 0 && g_csys_bindings[i].battle == NULL) free_i = i;
    }
    int32_t idx = free_i >= 0 ? free_i : 0;
    g_csys_bindings[idx].battle = b;
    g_csys_bindings[idx].ctx = ctx;
}

static void csys_bind_unregister(const ShCombatSystemsCtx *ctx) {
    if (!ctx) return;
    for (int32_t i = 0; i < SH_CSYS_BIND_CAP; i++) {
        if (g_csys_bindings[i].ctx == ctx) {
            g_csys_bindings[i].battle = NULL;
            g_csys_bindings[i].ctx = NULL;
        }
    }
}

bool sh_csys_unit_has_enemy_tag(const ShBattle *b, int32_t slot, uint32_t tag_bit) {
    if (!b || !valid_slot(b, slot) || tag_bit == 0u) return false;
    const ShUnit *e = &b->units[slot];
    if (e->side != SH_SIDE_ENEMY) return false;
    const ShCombatSystemsCtx *ctx = NULL;
    for (int32_t i = 0; i < SH_CSYS_BIND_CAP; i++) {
        if (g_csys_bindings[i].battle == b && g_csys_bindings[i].ctx && g_csys_bindings[i].ctx->active) {
            ctx = g_csys_bindings[i].ctx;
            break;
        }
    }
    if (!ctx) return false;
    if ((ctx->units[slot].enemy_tags & tag_bit) != 0u) return true;
    if (ctx->ds && e->def_id >= 0 && e->def_id < ctx->ds->enemy_count) {
        return (ctx->ds->enemies[e->def_id].ability_tags & tag_bit) != 0u;
    }
    return false;
}

bool sh_csys_unit_has_bond(const ShBattle *b, int32_t slot, int32_t bond_id) {
    if (!b || !valid_slot(b, slot) || bond_id < 0 || bond_id >= SH_FBOND_COUNT) return false;
    const ShCombatSystemsCtx *ctx = NULL;
    for (int32_t i = 0; i < SH_CSYS_BIND_CAP; i++) {
        if (g_csys_bindings[i].battle == b && g_csys_bindings[i].ctx && g_csys_bindings[i].ctx->active) {
            ctx = g_csys_bindings[i].ctx;
            break;
        }
    }
    if (!ctx) return false;
    return sh_csys_is_bond_member(ctx, slot, (ShFullBondId)bond_id);
}

void sh_combat_systems_full_detach(ShCombatSystemsCtx *ctx) {
    if (!ctx) return;
    csys_bind_unregister(ctx);
    if (ctx->owns_bus) {
        if (ctx->battle && ctx->battle->hooks == &ctx->owned_bus) {
            sh_battle_attach_hooks(ctx->battle, NULL);
        }
        sh_hooks_destroy(&ctx->owned_bus);
        ctx->owns_bus = false;
    }
    ctx->active = false;
    ctx->battle = NULL;
    ctx->bus = NULL;
}

static ShCombatSystemsCtx *acquire_pool_ctx(ShBattle *b) {
    for (int32_t i = 0; i < SH_CSYS_CTX_POOL_CAP; i++) {
        if (g_csys_pool[i].active && g_csys_pool[i].battle == b) {
            sh_combat_systems_full_detach(&g_csys_pool[i]);
            return &g_csys_pool[i];
        }
    }
    for (int32_t i = 0; i < SH_CSYS_CTX_POOL_CAP; i++) {
        if (!g_csys_pool[i].active) return &g_csys_pool[i];
    }
    sh_combat_systems_full_detach(&g_csys_pool[0]);
    return &g_csys_pool[0];
}

ShCombatSystemsCtx *sh_combat_systems_full_attach(
    ShBattle *b, const ShDataStore *ds, const ShCombatSystemsSpec *spec) {
    if (!b) return NULL;

    bool from_pool = (!spec || !spec->ctx);
    ShCombatSystemsCtx *ctx = from_pool ? acquire_pool_ctx(b) : spec->ctx;
    sh_combat_systems_ctx_init(ctx);
    ctx->active = true;
    ctx->pool_allocated = from_pool;
    ctx->battle = b;
    ctx->ds = ds;
    csys_bind_register(b, ctx);

    if (b->hooks) {
        ctx->bus = b->hooks;
        ctx->owns_bus = false;
    } else {
        sh_hooks_init(&ctx->owned_bus);
        sh_battle_attach_hooks(b, &ctx->owned_bus);
        ctx->bus = &ctx->owned_bus;
        ctx->owns_bus = true;
    }

    if (spec) {
        ctx->has_map_char_pos = spec->has_map_char_pos;
        ctx->map_char_r = spec->map_char_r;
        ctx->map_char_c = spec->map_char_c;

        for (int32_t p = 0; p < SH_MAX_PLAYERS; p++) {
            ctx->players[p].spec = spec->players[p];
            for (int32_t bi = 0; bi < (int32_t)SH_FBOND_COUNT; bi++) {
                ctx->players[p].bonds[bi].active = spec->players[p].bonds[bi].active;
                ctx->players[p].bonds[bi].count = spec->players[p].bonds[bi].count;
                ctx->players[p].bonds[bi].tier = spec->players[p].bonds[bi].tier;
                ctx->players[p].bonds[bi].layers = spec->players[p].bonds[bi].layers;
                ctx->players[p].bonds[bi].temp_layers = spec->players[p].bonds[bi].temp_layers;
                ctx->players[p].bonds[bi].variant = spec->players[p].bonds[bi].variant;
            }
        }

        for (int32_t i = 0; i < spec->unit_spec_count && i < SH_MAX_ALLIES; i++) {
            const ShCsysUnitSpec *us = &spec->units[i];
            if (us->unit_slot < 0 || us->unit_slot >= SH_MAX_UNITS) continue;
            ShCsysUnitRuntime *ur = &ctx->units[us->unit_slot];
            ur->configured = true;
            ur->bond_mask = us->bond_mask;
            ur->is_elite = us->is_elite;
            ur->is_ranged = us->is_ranged;
            ur->is_enemy_record = us->is_enemy_record;
            ur->is_dollkeeper = us->is_dollkeeper;
            ur->carry_down_at_start = us->carry_down_at_start;
            ur->carry_restored_hp = us->carry_restored_hp;
            ur->tier = us->tier > 0 ? us->tier : 1;
            ur->base_chess_id = us->base_chess_id;
            ur->inventory_uid = us->inventory_uid;
            ur->command_layer_cap_bonus = us->command_layer_cap_bonus;
            ur->skill_rt = us->skill_rt;
            ur->enemy_tags = us->enemy_tags;
            ur->item_count = us->item_count < SH_CSYS_MAX_UNIT_ITEMS ? us->item_count : SH_CSYS_MAX_UNIT_ITEMS;
            for (int32_t j = 0; j < ur->item_count; j++) {
                copy_cstr(ur->item_ids[j], sizeof(ur->item_ids[j]), us->item_ids[j]);
            }
            if (us->give_bond_id[0] != '\0') {
                int32_t bid = sh_bonds_full_id_from_name(us->give_bond_id);
                if (bid >= 0) ur->emblem_bond_mask |= SH_FBOND_BIT(bid);
            }
        }

        for (int32_t i = 0; i < spec->garrison_count && i < SH_CSYS_MAX_GARRISONS; i++) {
            ShGarrisonRuntime *gr = &ctx->garrisons[ctx->garrison_count++];
            memset(gr, 0, sizeof(*gr));
            gr->active = true;
            gr->spec = spec->garrisons[i];
            gr->payload = spec->garrisons[i].is_payload;
            gr->granted_by_idx = -1;
            gr->last_k = -1;
            int32_t bonus = (gr->spec.unit_slot >= 0 && gr->spec.unit_slot < SH_MAX_UNITS)
                ? ctx->units[gr->spec.unit_slot].command_layer_cap_bonus : 0;
            gr->cap = gr->spec.max_per_battle > 0 ? (gr->spec.max_per_battle + bonus) : 0;
        }

        ctx->bench_count = spec->bench_count < SH_CSYS_MAX_BENCH_PIECES ? spec->bench_count : SH_CSYS_MAX_BENCH_PIECES;
        for (int32_t i = 0; i < ctx->bench_count; i++) ctx->bench[i] = spec->bench[i];

        ctx->cmd_mark_count = spec->cmd_mark_count < SH_CSYS_MAX_CMD_MARKS ? spec->cmd_mark_count : SH_CSYS_MAX_CMD_MARKS;
        for (int32_t i = 0; i < ctx->cmd_mark_count; i++) {
            ctx->cmd_marks[i].spec = spec->cmd_marks[i];
            ctx->cmd_marks[i].active = true;
            ctx->cmd_marks[i].chest_slot = -1;
            ctx->cmd_marks[i].revives_left = spec->cmd_marks[i].max_respawn_cnt + (spec->cmd_marks[i].start_dead ? 1 : 0);
        }
    }

    /* Install high-priority battleStart latch & tick autostart */
    sh_hooks_on(ctx->bus, SH_HOOK_BATTLE_START, on_master_battle_start_latch, ctx, 1000, -1, false);
    sh_hooks_on(ctx->bus, SH_HOOK_TICK, on_master_tick_autostart, ctx, 1000, -1, false);

    /* Attach all 4 subsystems */
    sh_items_full_attach(b, ds, ctx);
    sh_bonds_full_attach(b, ds, ctx);
    sh_garrisons_full_attach(b, ds, ctx);
    sh_bands_full_attach(b, ds, ctx);

    return ctx;
}
