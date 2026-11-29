/* src/core/attack.c — Pure mitigation, damage/shield/dodge/kill, heal & element pipeline
 * (exact port of server/sim/attack/{calculation,hit,health,heal,element,effects}.js) */

#include "stronghold/sh_sim.h"
#include <math.h>
#include <string.h>

static inline double clamp01(double v) {
    return v < 0.0 ? 0.0 : (v > 1.0 ? 1.0 : v);
}

extern void sh_battle_kill_unit(ShBattle *b, int32_t unit_slot, int32_t killer_slot);

double sh_mitigate(double amount, ShDmgType type, double def, double res,
                   double def_ign_flat, double def_ign_pct,
                   double res_ign_flat, double res_ign_pct,
                   double elem_res) {
    if (type == SH_DMG_PHYS) {
        double d = def - def_ign_flat;
        if (d < 0.0) d = 0.0;
        double eff = d * (1.0 - clamp01(def_ign_pct));
        double a = amount - eff;
        double floor_v = SH_MIN_DAMAGE_RATIO * amount;
        return a > floor_v ? a : floor_v;
    }
    if (type == SH_DMG_ARTS) {
        double r = res - res_ign_flat;
        if (r < 0.0) r = 0.0;
        double eff = r * (1.0 - clamp01(res_ign_pct));
        if (eff > 100.0) eff = 100.0;
        double a = amount * (1.0 - eff / 100.0);
        double floor_v = SH_MIN_DAMAGE_RATIO * amount;
        return a > floor_v ? a : floor_v;
    }
    if (type == SH_DMG_ELEMENTAL) {
        double d = isfinite(elem_res) ? elem_res : 0.0;
        if (d < 0.0) d = 0.0;
        if (d > 100.0) d = 100.0;
        double a = amount * (1.0 - d / 100.0);
        double floor_v = SH_MIN_DAMAGE_RATIO * amount;
        return a > floor_v ? a : floor_v;
    }
    return amount;
}

double sh_deal_damage(ShBattle *b, int32_t src_slot, int32_t dst_slot,
                      double amount, ShDmgType type, double mul,
                      double def_ign_flat, double def_ign_pct,
                      double res_ign_flat, double res_ign_pct,
                      bool ignore_select) {
    if (!b || dst_slot < 0 || dst_slot >= b->unit_count) return 0.0;
    ShUnit *dst = &b->units[dst_slot];
    if (!dst->alive || !dst->deployed || dst->hidden) return 0.0;
    if (!(amount > 0.0) || !isfinite(amount)) return 0.0;

    ShUnit *src = (src_slot >= 0 && src_slot < b->unit_count) ? &b->units[src_slot] : NULL;
    const ShUnitStats *ts = sh_unit_stats_fast(b, dst);
    const ShUnitStats *ss = src ? sh_unit_stats_fast(b, src) : NULL;

    if (!ignore_select && (ts->flags & SH_FLAG_LIFTOFF) && src && src->side == SH_SIDE_ENEMY && !sh_unit_is_flying_fast(b, src)) {
        return 0.0;
    }
    const ShAttackProfile *src_prof = src ? sh_unit_profile_ro(b, src) : NULL;
    if ((ts->flags & SH_FLAG_INVULNERABLE) || ((ts->flags & SH_FLAG_SLEEP) && !(src_prof && src_prof->hit_sleep))) {
        return 0.0;
    }

    if (type == SH_DMG_PHYS && ts->dodge_phys > 0.0 && sh_rng_chance(&b->rng, ts->dodge_phys)) return 0.0;
    if (type == SH_DMG_ARTS && ts->dodge_arts > 0.0 && sh_rng_chance(&b->rng, ts->dodge_arts)) return 0.0;

    const ShUnitBase *dst_base = (type == SH_DMG_ELEMENTAL) ? sh_unit_base_ro(b, dst) : NULL;
    double in_amt = amount + (type == SH_DMG_ARTS && isfinite(ts->arts_attack_addition) ? ts->arts_attack_addition : 0.0);
    double base = sh_mitigate(
        in_amt, type, ts->def, ts->res,
        def_ign_flat + (ss ? ss->def_ignore_flat : 0.0),
        def_ign_pct + (ss ? ss->def_ignore_pct : 0.0),
        res_ign_flat + (ss ? ss->res_ignore_flat : 0.0),
        res_ign_pct + (ss ? ss->res_ignore_pct : 0.0),
        dst_base ? dst_base->ep_damage_resistance : 0.0);

    double m = isfinite(mul) ? mul : 1.0;
    if (ss) {
        m *= ss->dmg_dealt_mul * (type == SH_DMG_PHYS ? ss->phys_dealt_mul : (type == SH_DMG_ARTS ? ss->arts_dealt_mul : 1.0));
    }
    double dmg = base * m;
    if (!(dmg > 0.0) || !isfinite(dmg)) return 0.0;

    double tmul = (type == SH_DMG_ELEMENTAL ? 1.0 : ts->dmg_taken_mul) *
                  (type == SH_DMG_PHYS ? ts->phys_taken_mul
                 : type == SH_DMG_ARTS ? ts->arts_taken_mul
                 : type == SH_DMG_ELEMENTAL ? ts->elemental_taken_mul
                 : ts->true_taken_mul);
    dmg *= tmul;

    if (dst->buff_count > 0 && b->buff_pool) {
        double red_mul = 1.0;
        for (int32_t i = 0; i < dst->buff_count; i++) {
            double dr = b->buff_pool[dst->buff_ids[i]].damage_reduction;
            if (dr > 0.0 && dr < 1.0) red_mul *= (1.0 - dr);
            else if (dr >= 1.0) { red_mul = 0.0; break; }
        }
        dmg *= red_mul;
    }

    if (!(dmg > 0.0) || !isfinite(dmg)) return 0.0;

    if (dst->buff_count > 0 && b->buff_pool) {
        uint8_t type_bit = (uint8_t)(1u << (uint8_t)type);
        for (int32_t i = 0; i < dst->buff_count && dmg > 0.0; ) {
            ShBuff *bf = &b->buff_pool[dst->buff_ids[i]];
            bool match = (bf->shield_type_mask == 0u) || ((bf->shield_type_mask & type_bit) != 0u);
            if (match && bf->shield_hits > 0) {
                bf->shield_hits--;
                dmg = 0.0;
                if (bf->shield_hits <= 0 && bf->shield <= 0.0 && !bf->keep_empty_shield) {
                    sh_unit_remove_buff_idx(b, dst, i);
                    continue;
                }
                dst->dirty = true;
                break;
            }
            if (match && bf->shield > 0.0) {
                if (bf->shield >= dmg) {
                    bf->shield -= dmg;
                    dmg = 0.0;
                    dst->dirty = true;
                    if (bf->shield <= 1e-9 && !bf->keep_empty_shield) {
                        sh_unit_remove_buff_idx(b, dst, i);
                        continue;
                    }
                    break;
                } else {
                    dmg -= bf->shield;
                    bf->shield = 0.0;
                    dst->dirty = true;
                    if (!bf->keep_empty_shield) {
                        sh_unit_remove_buff_idx(b, dst, i);
                        continue;
                    }
                }
            }
            i++;
        }
    }

    if (!(dmg > 0.0)) return 0.0;

    if (dst->is_boss && b->cfg.has_shared_boss) {
        double before = b->shared_boss_hp;
        double dealt = dmg < before ? dmg : before;
        b->shared_boss_hp -= dealt;
        if (b->shared_boss_hp < SH_BOSS_POOL_MIN_HP) b->shared_boss_hp = 0.0;
        dst->hp = b->shared_boss_hp;
        dst->last_hit_at = b->time;
        dst->stat_taken += dealt;
        if (src) {
            src->stat_dmg += dealt;
            if (src->player_idx >= 0 && src->player_idx < b->player_count) {
                b->players[src->player_idx].boss_dmg += dealt;
            }
        }
        if (b->shared_boss_hp <= 0.0) sh_battle_kill_unit(b, dst_slot, src_slot);
        return dealt;
    }

    double dealt = dmg < dst->hp ? dmg : dst->hp;
    dst->hp -= dmg;
    dst->last_hit_at = b->time;
    dst->stat_taken += dealt;
    if (src) src->stat_dmg += dealt;

    if (dst->alive && dst->has_skill && dst->ally_idx >= 0 && b->ally_ranges) {
        ShSkill *sk = &b->ally_ranges[dst->ally_idx].skill;
        if (sk->enabled && sk->sp_type == 2 && !sk->active && !(ts->flags & SH_FLAG_NO_SP)) {
            sk->sp += 1.0;
            if (sk->sp > sk->sp_cost) sk->sp = sk->sp_cost;
        }
    }

    if (dst->hp <= 0.0) {
        dst->hp = 0.0;
        sh_battle_kill_unit(b, dst_slot, src_slot);
    }
    return dealt;
}

double sh_heal_unit(ShBattle *b, int32_t src_slot, int32_t dst_slot, double amount, bool ignore_no_heal) {
    if (!b || dst_slot < 0 || dst_slot >= b->unit_count) return 0.0;
    ShUnit *dst = &b->units[dst_slot];
    if (!dst->alive || !dst->deployed || dst->hidden) return 0.0;
    if (!(amount > 0.0) || !isfinite(amount)) return 0.0;

    ShUnit *src = (src_slot >= 0 && src_slot < b->unit_count) ? &b->units[src_slot] : NULL;
    const ShUnitStats *ts = sh_unit_stats_fast(b, dst);
    const ShUnitStats *ss = src ? sh_unit_stats_fast(b, src) : NULL;

    if (!ignore_no_heal) {
        if (ts->flags & SH_FLAG_HEAL_FREE) return 0.0;
        if ((ts->flags & SH_FLAG_NO_HEAL) && src_slot != dst_slot) return 0.0;
    }

    double h = amount * (ss ? ss->healing_dealt_mul : 1.0) * ts->healing_taken_mul;
    if (!(h > 0.0) || !isfinite(h)) return 0.0;
    double missing = ts->max_hp - dst->hp;
    if (missing <= 0.0) return 0.0;
    double actual = h < missing ? h : missing;
    dst->hp += actual;
    if (src) src->stat_heal += actual;
    return actual;
}

void sh_apply_element(ShBattle *b, int32_t src_slot, int32_t dst_slot, ShElemId elem, double amount) {
    if (!b || dst_slot < 0 || dst_slot >= b->unit_count) return;
    if (elem < 0 || elem >= SH_ELEM_COUNT || !(amount > 0.0) || !isfinite(amount)) return;
    ShUnit *dst = &b->units[dst_slot];
    if (!dst->alive || !dst->deployed || dst->hidden) return;

    const ShUnitStats *ts = sh_unit_stats_fast(b, dst);
    if (ts->flags & SH_FLAG_BURST_LOCK) return;

    double gain = amount * ts->elem_taken_mul;
    if (!(gain > 0.0) || !isfinite(gain)) return;

    const ShUnitBase *dst_base = sh_unit_base_ro(b, dst);
    double cap = (dst->kind == SH_KIND_ENEMY && (dst->is_boss || (dst_base && dst_base->rank == SH_RANK_BOSS)))
                 ? SH_ELEMENT_GAUGE_MAX_LEADER : SH_ELEMENT_GAUGE_MAX;
    dst->elem[elem] += gain;
    if (dst->elem[elem] < cap) return;

    for (int32_t i = 0; i < SH_ELEM_COUNT; i++) dst->elem[i] = 0.0;
    bool enemy_target = (dst->kind == SH_KIND_ENEMY);
    ShStatusId burst_st = SH_STATUS_BURN_BURST;
    double dur = 10.0;
    switch (elem) {
        case SH_ELEM_BURN:
            burst_st = SH_STATUS_BURN_BURST; dur = 10.0;
            sh_unit_apply_status(b, dst, SH_STATUS_RES_DOWN, dur, 20.0, -1);
            if (enemy_target) sh_deal_damage(b, -1, dst_slot, 7000.0, SH_DMG_ELEMENTAL, 1.0, 0, 0, 0, 0, true);
            else sh_deal_damage(b, -1, dst_slot, 1200.0, SH_DMG_ARTS, 1.0, 0, 0, 0, 0, true);
            break;
        case SH_ELEM_NEURAL:
            burst_st = SH_STATUS_NEURAL_BURST; dur = 10.0;
            if (enemy_target) {
                sh_unit_apply_status(b, dst, SH_STATUS_PALSY, INFINITY, 3.0, -1);
                sh_deal_damage(b, -1, dst_slot, 6000.0, SH_DMG_ELEMENTAL, 1.0, 0, 0, 0, 0, true);
            } else {
                sh_unit_apply_status(b, dst, SH_STATUS_STUN, 10.0, 0.0, -1);
                sh_deal_damage(b, -1, dst_slot, 1000.0, SH_DMG_TRUE, 1.0, 0, 0, 0, 0, true);
            }
            break;
        case SH_ELEM_APOPTOSIS:
            burst_st = SH_STATUS_APOPTOSIS_BURST; dur = 15.0;
            if (enemy_target) sh_unit_apply_status(b, dst, SH_STATUS_WEAKEN, dur, 0.5, -1);
            break;
        case SH_ELEM_EROSION:
            burst_st = SH_STATUS_EROSION_BURST; dur = enemy_target ? 8.0 : 10.0;
            if (enemy_target) {
                sh_unit_apply_status(b, dst, SH_STATUS_DEF_DOWN, dur, 0.0, -1);
                sh_deal_damage(b, -1, dst_slot, 5000.0, SH_DMG_ELEMENTAL, 1.0, 0, 0, 0, 0, true);
            } else {
                sh_deal_damage(b, -1, dst_slot, 800.0, SH_DMG_PHYS, 1.0, 0, 0, 0, 0, true);
            }
            break;
        case SH_ELEM_NECROSIS:
            burst_st = SH_STATUS_NECROSIS_BURST; dur = 12.0;
            sh_unit_apply_status(b, dst, SH_STATUS_WEAKEN, dur, 0.2, -1);
            break;
        default: break;
    }
    if (dst->alive) sh_unit_apply_status(b, dst, burst_st, dur, 0.0, src_slot);
}
