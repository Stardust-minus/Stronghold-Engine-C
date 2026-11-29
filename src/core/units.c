/* src/core/units.c — Unit defaults, stat aggregation & range cache
 * (exact port of server/sim/units.js and server/sim/buffs.js aggregateMods) */

#include "stronghold/sh_sim.h"
#include <math.h>
#include <string.h>

static inline double clamp_d(double v, double a, double b) {
    return v < a ? a : (v > b ? b : v);
}

static inline double fin_d(double v, double d) {
    return isfinite(v) ? v : d;
}

static const ShUnitBase DEFAULT_UNIT_BASE = {
    .max_hp = 1.0,
    .aspd = 100.0,
    .bat = 1.0,
    .sp_recovery = 1.0
};

void sh_unit_init_defaults(ShUnit *u) {
    memset(u, 0, sizeof(*u));
    u->player_idx = -1;
    u->owner_slot = -1;
    u->blocked_by = -1;
    u->ally_idx = -1;
    u->route_idx = -1;
    u->spawn_idx = -1;
    u->dir = SH_DIR_RIGHT;
    u->motion = SH_MOTION_GROUND;
    u->cult_atk = 1.0;
    u->cult_def = 1.0;
    u->cult_hp = 1.0;
    u->dirty = true;
    u->alive = true;
    u->block_weight = 1;
    u->lpr = 1;
    u->last_attack_at = -INFINITY;
    u->last_hit_at = -INFINITY;
    u->deployed_at = -INFINITY;
    u->death_at = -INFINITY;
    u->respawn_at = INFINITY;
    u->persist_redeploy_mul = 1.0;
}

void sh_unit_mark_dirty(ShUnit *u) {
    if (u) u->dirty = true;
}

static void unit_recalc(const ShBattle *bat_ctx, ShUnit *u) {
    const ShUnitBase *b = sh_unit_base_ro(bat_ctx, u);
    if (!b) b = &DEFAULT_UNIT_BASE;
    double prev_max = u->has_stats ? u->s.max_hp : b->max_hp;

    double add[SH_ADD_COUNT];
    double mul[SH_MUL_COUNT];
    memset(add, 0, sizeof(add));
    for (int32_t i = 0; i < SH_MUL_COUNT; i++) mul[i] = 1.0;

    uint64_t flags = 0u;
    double shield = 0.0;
    double perm_range_extend = 0.0;
    int32_t dp_n = 0, da_n = 0;
    double dp_p = 0.0, dp_miss = 1.0;
    double da_p = 0.0, da_miss = 1.0;

    if (u->buff_count > 0 && bat_ctx && bat_ctx->buff_pool) {
        for (int32_t i = 0; i < u->buff_count; i++) {
            const ShBuff *bf = &bat_ctx->buff_pool[u->buff_ids[i]];
            int32_t st = bf->stacks;
            uint32_t am = bf->add_mask;
            while (am) {
                int32_t k = __builtin_ctz(am);
                am &= am - 1u;
                double v = bf->add_vals[k];
                if (!isfinite(v)) continue;
                if (k == SH_ADD_DODGE_PHYS && v > 0.0) {
                    double p = v < 1.0 ? v : 1.0;
                    double q = (st == 1) ? (1.0 - p) : sh_powi(1.0 - p, st);
                    if (!dp_n) { dp_n = st; dp_p = p; dp_miss = q; }
                    else { dp_n += st; dp_miss *= q; }
                } else if (k == SH_ADD_DODGE_ARTS && v > 0.0) {
                    double p = v < 1.0 ? v : 1.0;
                    double q = (st == 1) ? (1.0 - p) : sh_powi(1.0 - p, st);
                    if (!da_n) { da_n = st; da_p = p; da_miss = q; }
                    else { da_n += st; da_miss *= q; }
                } else {
                    add[k] += v * (double)st;
                    if (k == SH_ADD_RANGE_EXTEND && bf->persist && isinf(bf->duration)) {
                        perm_range_extend += v * (double)st;
                    }
                }
            }
            uint32_t mm = bf->mul_mask;
            while (mm) {
                int32_t k = __builtin_ctz(mm);
                mm &= mm - 1u;
                double v = bf->mul_vals[k];
                if (!isfinite(v)) continue;
                mul[k] *= (st == 1) ? v : sh_powi(v, st);
            }
            flags |= bf->flags;
            if (bf->shield > 0.0) shield += bf->shield;
        }
    }

    if (dp_n) add[SH_ADD_DODGE_PHYS] += (dp_n == 1) ? dp_p : (1.0 - dp_miss);
    if (da_n) add[SH_ADD_DODGE_ARTS] += (da_n == 1) ? da_p : (1.0 - da_miss);

    double b_hp = fin_d(b->max_hp, 1.0);
    if (b_hp <= 0.0) b_hp = 1.0;
    double hp_pct = 1.0 + add[SH_ADD_HP_PCT];
    if (hp_pct < 0.0) hp_pct = 0.0;
    double max_hp = fin_d((b_hp + add[SH_ADD_HP_FLAT]) * hp_pct * mul[SH_MUL_HP] * u->cult_hp, b_hp);
    if (max_hp < 1.0) max_hp = 1.0;

    double atk_pct = 1.0 + add[SH_ADD_ATK_PCT];
    if (atk_pct < 0.0) atk_pct = 0.0;
    double atk = fin_d(((b->atk + add[SH_ADD_ATK_FLAT]) * atk_pct + add[SH_ADD_ATK_FINAL]) * mul[SH_MUL_ATK] * u->cult_atk, fin_d(b->atk, 0.0));
    if (atk < 0.0) atk = 0.0;

    double def_pct = 1.0 + add[SH_ADD_DEF_PCT];
    if (def_pct < 0.0) def_pct = 0.0;
    double def = fin_d((b->def + add[SH_ADD_DEF_FLAT]) * def_pct * mul[SH_MUL_DEF] * u->cult_def, fin_d(b->def, 0.0));
    if (def < 0.0) def = 0.0;

    double res = clamp_d(fin_d((b->res + add[SH_ADD_RES_FLAT]) * mul[SH_MUL_RES], fin_d(b->res, 0.0)), 0.0, 100.0);
    double aspd = clamp_d(fin_d(b->aspd + add[SH_ADD_ASPD], 100.0), SH_ASPD_MIN, SH_ASPD_MAX);
    double b_bat = fin_d(b->bat, 1.0);
    if (b_bat <= 0.0) b_bat = 1.0;
    double bat_mul = 1.0 + add[SH_ADD_BAT_PCT];
    if (bat_mul < 0.1) bat_mul = 0.1;
    double bat = fin_d(b_bat * bat_mul, b_bat);

    ShUnitStats *s = &u->s;
    s->max_hp = max_hp;
    s->atk = atk;
    s->def = def;
    s->res = res;
    s->aspd = aspd;
    s->bat = bat;
    s->interval = (bat * 100.0) / aspd;

    double blk = fin_d(sh_js_round(b->block_cnt + add[SH_ADD_BLOCK_CNT]), 0.0);
    s->block_cnt = blk > 0.0 ? (int32_t)blk : 0;

    double ms = fin_d((b->move_speed + add[SH_ADD_MOVE_FLAT]) * mul[SH_MUL_MOVE], fin_d(b->move_speed, 0.0));
    s->move_speed = ms > u->move_speed_floor ? ms : u->move_speed_floor;

    double re = sh_js_round(add[SH_ADD_RANGE_EXTEND]);
    s->range_extend = re > 0.0 ? (int32_t)re : 0;
    double brs = fin_d(add[SH_ADD_BLOCK_RADIUS_SCALE], 0.0);
    s->block_radius_scale = brs > 0.0 ? brs : 0.0;
    double bre = fin_d(sh_js_round(perm_range_extend), 0.0);
    s->base_range_extend = bre > 0.0 ? (int32_t)bre : 0;

    double mass = fin_d(fin_d(b->mass_level, 0.0) + add[SH_ADD_MASS_FLAT], 0.0);
    s->mass_level = mass > 0.0 ? mass : 0.0;
    s->max_targets = add[SH_ADD_MAX_TARGETS];
    s->taunt = fin_d(b->taunt_level, 0.0) + add[SH_ADD_TAUNT] + ((flags & SH_FLAG_TAUNT) ? 1.0 : 0.0);
    s->dodge_phys = clamp_d(add[SH_ADD_DODGE_PHYS], 0.0, 1.0);
    s->dodge_arts = clamp_d(add[SH_ADD_DODGE_ARTS], 0.0, 1.0);
    s->def_ignore_flat = add[SH_ADD_DEF_IGNORE_FLAT];
    s->def_ignore_pct = clamp_d(add[SH_ADD_DEF_IGNORE_PCT], 0.0, 1.0);
    s->res_ignore_flat = add[SH_ADD_RES_IGNORE_FLAT];
    s->res_ignore_pct = clamp_d(add[SH_ADD_RES_IGNORE_PCT], 0.0, 1.0);

    s->dmg_dealt_mul = mul[SH_MUL_DMG_DEALT];
    s->phys_dealt_mul = mul[SH_MUL_PHYS_DEALT];
    s->arts_dealt_mul = mul[SH_MUL_ARTS_DEALT];
    s->dmg_taken_mul = mul[SH_MUL_DMG_TAKEN];
    s->phys_taken_mul = mul[SH_MUL_PHYS_TAKEN];
    s->arts_attack_addition = add[SH_ADD_ARTS_ATTACK_ADDITION];
    s->arts_taken_mul = mul[SH_MUL_ARTS_TAKEN];
    s->true_taken_mul = mul[SH_MUL_TRUE_TAKEN];
    s->elem_taken_mul = mul[SH_MUL_ELEM_TAKEN];
    s->elemental_taken_mul = mul[SH_MUL_ELEMENTAL_TAKEN];
    s->healing_dealt_mul = mul[SH_MUL_HEALING_DEALT];
    s->healing_taken_mul = mul[SH_MUL_HEALING_TAKEN];
    s->atk_scale_mul = mul[SH_MUL_ATK_SCALE];

    double spr = fin_d((b->sp_recovery + add[SH_ADD_SP_RECOVERY_FLAT]) * mul[SH_MUL_SP_RECOVERY], 0.0);
    s->sp_recovery = spr > 0.0 ? spr : 0.0;
    s->sp_cost_flat = add[SH_ADD_SP_COST_FLAT];
    s->redeploy_mul = mul[SH_MUL_REDEPLOY];
    s->cost_mul = mul[SH_MUL_COST];
    s->hp_regen = fin_d(b->hp_recovery_per_sec + add[SH_ADD_HP_REGEN] + add[SH_ADD_HP_REGEN_RATIO] * max_hp, 0.0);
    s->shield = shield;

    if (flags & (SH_FLAG_STUN | SH_FLAG_FREEZE | SH_FLAG_SLEEP | SH_FLAG_LEVITATE)) {
        flags |= SH_FLAG_STUN;
    }
    s->flags = flags;

    u->has_stats = true;
    u->dirty = false;

    if (u->alive && prev_max > 0.0 && fabs(prev_max - max_hp) > 1e-9) {
        u->hp = clamp_d(fin_d(u->hp * (max_hp / prev_max), max_hp), 0.0, max_hp);
    }
}

const ShUnitStats *sh_unit_stats(const ShBattle *b, ShUnit *u) {
    if (u->dirty || !u->has_stats) unit_recalc(b, u);
    return &u->s;
}

bool sh_unit_is_flying(const ShBattle *b, ShUnit *u) {
    if (u->side != SH_SIDE_ENEMY) return u->motion == SH_MOTION_FLY;
    const ShUnitStats *s = sh_unit_stats(b, u);
    if (s->flags & SH_FLAG_LEVITATE) return true;
    if (s->flags & SH_FLAG_GROUNDBIND) return false;
    return u->motion == SH_MOTION_FLY || (s->flags & SH_FLAG_FLOAT) != 0u;
}

void sh_unit_refresh_range(ShBattle *b, ShUnit *u) {
    if (!b || !u || u->ally_idx < 0 || !b->ally_ranges) return;
    ShAllyRange *ar = &b->ally_ranges[u->ally_idx];
    const ShUnitStats *s = sh_unit_stats(b, u);
    int32_t ext = s->range_extend;
    int32_t rel_tmp[SH_MAX_RANGE_CELLS * 2];
    int32_t key_tmp[SH_MAX_RANGE_CELLS];
    int32_t rcnt = ar->rel_range_count;
    for (int32_t i = 0; i < rcnt * 2; i++) rel_tmp[i] = (int32_t)ar->rel_range_rc[i];
    int32_t kn = sh_absolute_range_keys(
        rel_tmp, rcnt,
        u->tile_r, u->tile_c, (ShDir)u->dir, ext,
        key_tmp, SH_MAX_RANGE_CELLS);
    ar->range_key_count = (int16_t)kn;
    memset(ar->range_key_bits, 0, sizeof(ar->range_key_bits));
    for (int32_t i = 0; i < kn; i++) {
        int32_t k = key_tmp[i];
        ar->range_keys[i] = (uint16_t)k;
        if (k >= 0 && k < SH_TILES) ar->range_key_bits[k >> 6] |= (UINT64_C(1) << (k & 63));
    }
    ar->cached_range_extend = (int16_t)ext;
    ar->cached_base_extend = (int16_t)s->base_range_extend;
}
