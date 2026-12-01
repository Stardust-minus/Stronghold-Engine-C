/* src/core/attack.c — Pure mitigation, damage/shield/dodge/kill, heal & element pipeline
 * (exact port of server/sim/attack/{calculation,hit,health,heal,element,effects}.js) */

#include "stronghold/sh_hooks.h"
#include <math.h>
#include <string.h>

static inline double clamp01(double v) {
    return v < 0.0 ? 0.0 : (v > 1.0 ? 1.0 : v);
}

static inline uint32_t burst_status_key(ShStatusId st) {
    return 0x57A70000u + (uint32_t)st;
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

    /* Damage reduction: highest value within each non-zero reduction_group,
     * multiplicative across distinct groups and ungrouped (reduction_group == 0). */
    if (dst->buff_count > 0 && b->buff_pool) {
        uint32_t grp_ids[SH_MAX_BUFFS_PER_UNIT];
        double grp_max[SH_MAX_BUFFS_PER_UNIT];
        int32_t grp_n = 0;

        for (int32_t i = 0; i < dst->buff_count; i++) {
            const ShBuff *bf = &b->buff_pool[dst->buff_ids[i]];
            double dr = bf->damage_reduction;
            if (!(dr > 0.0) || !isfinite(dr)) continue;
            uint32_t rg = bf->reduction_group;
            if (rg != 0u) {
                int32_t found = -1;
                for (int32_t g = 0; g < grp_n; g++) {
                    if (grp_ids[g] == rg) { found = g; break; }
                }
                if (found >= 0) {
                    if (dr > grp_max[found]) grp_max[found] = dr;
                } else if (grp_n < SH_MAX_BUFFS_PER_UNIT) {
                    grp_ids[grp_n] = rg;
                    grp_max[grp_n] = dr;
                    grp_n++;
                }
            }
        }

        double red_mul = 1.0;
        for (int32_t i = 0; i < dst->buff_count; i++) {
            const ShBuff *bf = &b->buff_pool[dst->buff_ids[i]];
            double dr = bf->damage_reduction;
            if (!(dr > 0.0) || !isfinite(dr)) continue;
            uint32_t rg = bf->reduction_group;
            if (rg != 0u) {
                double eff = -1.0;
                for (int32_t g = 0; g < grp_n; g++) {
                    if (grp_ids[g] == rg) {
                        eff = grp_max[g];
                        grp_max[g] = -1.0; /* apply each group once */
                        break;
                    }
                }
                if (!(eff > 0.0)) continue;
                dr = eff;
            }
            if (dr < 1.0) red_mul *= (1.0 - dr);
            else { red_mul = 0.0; break; }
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

    /* Hit-count HP clamping (SH_FLAG_HIT_COUNT / SH_FLAG_HIT_COUNT_ARTS) */
    if (ts->flags & SH_FLAG_HIT_COUNT_ARTS) {
        if (type != SH_DMG_ARTS && type != SH_DMG_TRUE) return 0.0;
        dmg = 1.0;
    } else if (ts->flags & SH_FLAG_HIT_COUNT) {
        dmg = 1.0;
    }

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
            src->stat_boss_dmg += dealt;
            if (src->player_idx >= 0 && src->player_idx < b->player_count) {
                b->players[src->player_idx].boss_dmg += dealt;
            }
        }
        if (b->shared_boss_hp <= 0.0) sh_battle_kill_unit(b, dst_slot, src_slot);
        return dealt;
    }

    double before = dst->hp;
    dst->hp -= dmg;
    if (dst->hp <= 0.0) {
        dst->hp = 0.0;
        if (b->hooks && sh_hooks_has(b->hooks, SH_HOOK_FATAL)) {
            ShHookCtx fc;
            sh_hook_ctx_init(&fc);
            fc.unit_slot = dst_slot;
            fc.target_slot = dst_slot;
            fc.source_slot = src_slot;
            fc.credit_slot = src_slot;
            fc.dmg_type = type;
            fc.amount = dmg;
            sh_hooks_emit(b->hooks, b, SH_HOOK_FATAL, &fc);
            if (fc.prevented && dst->alive) {
                double max_hp = sh_unit_stats_fast(b, dst)->max_hp;
                double min_hp = max_hp < 1.0 ? max_hp : 1.0;
                if (dst->hp < min_hp) dst->hp = min_hp;
            }
        }
    }
    double clamped_hp = dst->hp > 0.0 ? dst->hp : 0.0;
    double dealt = before > clamped_hp ? (before - clamped_hp) : 0.0;
    dst->last_hit_at = b->time;
    dst->stat_taken += dealt;
    if (src && src->side != dst->side) {
        src->stat_dmg += dealt;
        if (dst->is_boss) src->stat_boss_dmg += dealt;
    }

    if (dst->alive && dst->has_skill && dst->ally_idx >= 0 && b->ally_ranges) {
        ShSkill *sk = &b->ally_ranges[dst->ally_idx].skill;
        if (sk->enabled && sk->sp_type == 2 && !sk->active && !(ts->flags & SH_FLAG_NO_SP)) {
            sk->sp += 1.0;
            if (sk->sp > sk->sp_cost) sk->sp = sk->sp_cost;
        }
    }

    if (dst->alive && dst->hp <= 0.0) {
        dst->hp = 0.0;
        sh_battle_kill_unit(b, dst_slot, src_slot);
    }
    return dealt;
}

double sh_deal_hp_lose(ShBattle *b, int32_t src_slot, int32_t dst_slot, double amount) {
    if (!b || dst_slot < 0 || dst_slot >= b->unit_count) return 0.0;
    ShUnit *dst = &b->units[dst_slot];
    if (!dst->alive) return 0.0;
    if (!(amount > 0.0) || !isfinite(amount)) return 0.0;

    ShUnit *src = (src_slot >= 0 && src_slot < b->unit_count) ? &b->units[src_slot] : NULL;

    if (dst->is_boss && b->cfg.has_shared_boss) {
        double before = b->shared_boss_hp;
        double dealt = amount < before ? amount : before;
        b->shared_boss_hp -= dealt;
        if (b->shared_boss_hp < SH_BOSS_POOL_MIN_HP) b->shared_boss_hp = 0.0;
        dst->hp = b->shared_boss_hp;
        dst->last_hit_at = b->time;
        dst->stat_taken += dealt;
        if (src && src->side != dst->side) {
            src->stat_dmg += dealt;
            src->stat_boss_dmg += dealt;
            if (src->side == SH_SIDE_ALLY && src->player_idx >= 0 && src->player_idx < b->player_count) {
                b->players[src->player_idx].boss_dmg += dealt;
            }
        }
        if (b->shared_boss_hp <= 0.0) sh_battle_kill_unit(b, dst_slot, src_slot);
        return dealt;
    }

    double before = dst->hp;
    dst->hp -= amount;
    if (dst->hp <= 0.0) {
        dst->hp = 0.0;
        if (b->hooks && sh_hooks_has(b->hooks, SH_HOOK_FATAL)) {
            ShHookCtx fc;
            sh_hook_ctx_init(&fc);
            fc.unit_slot = dst_slot;
            fc.target_slot = dst_slot;
            fc.source_slot = src_slot;
            fc.credit_slot = src_slot;
            fc.dmg_type = SH_DMG_TRUE;
            fc.amount = amount;
            sh_hooks_emit(b->hooks, b, SH_HOOK_FATAL, &fc);
            if (fc.prevented && dst->alive) {
                double max_hp = sh_unit_stats_fast(b, dst)->max_hp;
                double min_hp = max_hp < 1.0 ? max_hp : 1.0;
                if (dst->hp < min_hp) dst->hp = min_hp;
            }
        }
    }
    double clamped_hp = dst->hp > 0.0 ? dst->hp : 0.0;
    double dealt = before > clamped_hp ? (before - clamped_hp) : 0.0;
    dst->last_hit_at = b->time;
    dst->stat_taken += dealt;
    if (src && src->side != dst->side) {
        src->stat_dmg += dealt;
        if (dst->is_boss) src->stat_boss_dmg += dealt;
    }
    if (dst->alive && dst->hp <= 0.0) {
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

double sh_heal_element(ShBattle *b, int32_t dst_slot, ShElemId elem, double amount) {
    if (!b || dst_slot < 0 || dst_slot >= b->unit_count) return 0.0;
    if (!(amount > 0.0) || !isfinite(amount)) return 0.0;
    ShUnit *dst = &b->units[dst_slot];
    if (!dst->alive) return 0.0;
    if (dst->burst_pending_mask != 0u || (sh_unit_stats_fast(b, dst)->flags & SH_FLAG_BURST_LOCK)) {
        return 0.0;
    }

    if ((int)elem >= 0 && elem < SH_ELEM_COUNT) {
        double cur = dst->elem[elem];
        double take = cur < amount ? cur : amount;
        if (take > 0.0) {
            dst->elem[elem] -= take;
            return take;
        }
        return 0.0;
    }

    double removed = 0.0;
    for (int32_t i = 0; i < SH_ELEM_COUNT; i++) {
        double cur = dst->elem[i];
        double take = cur < amount ? cur : amount;
        if (take > 0.0) {
            dst->elem[i] -= take;
            removed += take;
        }
    }
    return removed;
}

static void add_burst_lock_buff(ShBattle *b, ShUnit *dst, ShStatusId burst_st, double duration,
                                int32_t src_slot, uint64_t extra_flags,
                                uint32_t add_mask, int32_t add_idx, double add_val,
                                uint32_t mul_mask, int32_t mul_idx, double mul_val,
                                double value, double interval, double elem_dps,
                                ShDmgType elem_dps_type, double sp_loss_per_sec) {
    ShBuff bf;
    memset(&bf, 0, sizeof(bf));
    bf.key_hash = burst_status_key(burst_st);
    bf.source_uid = src_slot;
    bf.duration = duration;
    bf.stacks = 1;
    bf.max_stacks = 1;
    bf.refresh = SH_REFRESH_REPLACE;
    bf.status = (uint8_t)burst_st;
    bf.visible = true;
    bf.flags = SH_FLAG_BURST_LOCK | extra_flags;
    bf.value = value;
    bf.interval = interval;
    bf.elem_dps = elem_dps;
    bf.elem_dps_type = (uint8_t)elem_dps_type;
    bf.sp_loss_per_sec = sp_loss_per_sec;
    if (add_mask) {
        bf.add_mask = add_mask;
        bf.add_vals[add_idx] = add_val;
    }
    if (mul_mask) {
        bf.mul_mask = mul_mask;
        bf.mul_vals[mul_idx] = mul_val;
    }
    sh_unit_add_buff(b, dst, &bf);
}

static void deal_burst_credit(ShBattle *b, int32_t credit_slot, int32_t dst_slot,
                              double amount, ShDmgType type) {
    bool was_alive = (dst_slot >= 0 && dst_slot < b->unit_count) ? b->units[dst_slot].alive : false;
    double bd = sh_deal_damage(b, -1, dst_slot, amount, type, 1.0, 0, 0, 0, 0, true);
    if (bd > 0.0 && credit_slot >= 0 && credit_slot < b->unit_count) {
        ShUnit *cr = &b->units[credit_slot];
        cr->stat_dmg += bd;
        if (dst_slot >= 0 && dst_slot < b->unit_count) {
            const ShUnit *dst = &b->units[dst_slot];
            if (dst->is_boss) {
                cr->stat_boss_dmg += bd;
                if (b->cfg.has_shared_boss &&
                    cr->player_idx >= 0 && cr->player_idx < b->player_count) {
                    b->players[cr->player_idx].boss_dmg += bd;
                }
            }
            if (was_alive && !dst->alive && dst->side == SH_SIDE_ENEMY) {
                cr->stat_kills++;
            }
        }
    }
}

void sh_apply_element(ShBattle *b, int32_t src_slot, int32_t dst_slot, ShElemId elem, double amount) {
    if (!b || dst_slot < 0 || dst_slot >= b->unit_count) return;
    if ((int)elem < 0 || elem >= SH_ELEM_COUNT || !(amount > 0.0) || !isfinite(amount)) return;
    ShUnit *dst = &b->units[dst_slot];
    if (!dst->alive || !dst->deployed || dst->hidden) return;
    if (dst->hp <= 0.0 && !(dst->is_boss && b->cfg.has_shared_boss && b->shared_boss_hp > 0.0)) return;

    const ShUnitStats *ts = sh_unit_stats_fast(b, dst);
    ShUnit *src = (src_slot >= 0 && src_slot < b->unit_count) ? &b->units[src_slot] : NULL;
    const ShAttackProfile *src_prof = src ? sh_unit_profile_ro(b, src) : NULL;

    if ((ts->flags & SH_FLAG_INVULNERABLE) || ((ts->flags & SH_FLAG_SLEEP) && !(src_prof && src_prof->hit_sleep))) {
        return;
    }
    if ((ts->flags & SH_FLAG_LIFTOFF) && src && src->side == SH_SIDE_ENEMY && !sh_unit_is_flying_fast(b, src)) {
        return;
    }
    if (dst->burst_pending_mask != 0u || (ts->flags & SH_FLAG_BURST_LOCK)) return;

    const ShUnitBase *dst_base = sh_unit_base_ro(b, dst);
    double ep_res = (dst_base && isfinite(dst_base->ep_damage_resistance)) ? dst_base->ep_damage_resistance : 0.0;
    double res_factor = 1.0 - clamp01(ep_res / 100.0);
    if (res_factor < SH_MIN_DAMAGE_RATIO) res_factor = SH_MIN_DAMAGE_RATIO;

    double gain = amount * ts->elem_taken_mul * res_factor;
    if (!(gain > 0.0) || !isfinite(gain)) return;

    double cap = (dst->kind == SH_KIND_ENEMY && (dst->is_boss || (dst_base && dst_base->rank == SH_RANK_BOSS)))
                 ? SH_ELEMENT_GAUGE_MAX_LEADER : SH_ELEMENT_GAUGE_MAX;
    dst->elem[elem] += gain;
    if (dst->elem[elem] > cap) dst->elem[elem] = cap;
    if (dst->elem[elem] < cap) return;

    uint8_t pbit = (uint8_t)(1u << (uint8_t)elem);
    dst->burst_pending_mask |= pbit;
    dst->elem[elem] = cap;

    bool enemy_target = (dst->kind == SH_KIND_ENEMY);
    switch (elem) {
        case SH_ELEM_BURN:
            add_burst_lock_buff(b, dst, SH_STATUS_BURN_BURST, 10.0, src_slot, 0u,
                                (1u << SH_ADD_RES_FLAT), SH_ADD_RES_FLAT, -20.0,
                                0u, 0, 0.0, 0.0, 0.0, 0.0, SH_DMG_PHYS, 0.0);
            if (enemy_target) deal_burst_credit(b, src_slot, dst_slot, 7000.0, SH_DMG_ELEMENTAL);
            else sh_deal_damage(b, -1, dst_slot, 1200.0, SH_DMG_ARTS, 1.0, 0, 0, 0, 0, true);
            break;
        case SH_ELEM_NEURAL:
            add_burst_lock_buff(b, dst, SH_STATUS_NEURAL_BURST, 10.0, src_slot, 0u,
                                0u, 0, 0.0, 0u, 0, 0.0, 0.0, 0.0, 0.0, SH_DMG_PHYS, 0.0);
            if (enemy_target) {
                sh_unit_apply_status_ex(b, dst, SH_STATUS_PALSY, INFINITY, 3.0, src_slot, false, false);
                if (dst->alive) deal_burst_credit(b, src_slot, dst_slot, 6000.0, SH_DMG_ELEMENTAL);
            } else {
                sh_unit_apply_status_ex(b, dst, SH_STATUS_STUN, 10.0, 0.0, src_slot, true, false);
                if (dst->alive) sh_deal_damage(b, -1, dst_slot, 1000.0, SH_DMG_TRUE, 1.0, 0, 0, 0, 0, true);
            }
            break;
        case SH_ELEM_APOPTOSIS:
            if (enemy_target) {
                /* Enemy apoptosis: 15s, 50% weaken recovering over burst + 800 elemental DoT/s */
                add_burst_lock_buff(b, dst, SH_STATUS_APOPTOSIS_BURST, 15.0, src_slot, 0u,
                                    0u, 0, 0.0,
                                    (1u << SH_MUL_ATK), SH_MUL_ATK, 0.5,
                                    0.5, 1.0, 800.0, SH_DMG_ELEMENTAL, 0.0);
            } else {
                /* Ally apoptosis: 15s silence + noSp, -1 SP/s, 100 arts DoT/s */
                add_burst_lock_buff(b, dst, SH_STATUS_APOPTOSIS_BURST, 15.0, src_slot,
                                    SH_FLAG_SILENCE | SH_FLAG_NO_SP,
                                    0u, 0, 0.0, 0u, 0, 0.0,
                                    0.0, 1.0, 100.0, SH_DMG_ARTS, 1.0);
            }
            break;
        case SH_ELEM_EROSION: {
            double dur = enemy_target ? 8.0 : 10.0;
            add_burst_lock_buff(b, dst, SH_STATUS_EROSION_BURST, dur, src_slot, 0u,
                                0u, 0, 0.0, 0u, 0, 0.0, 0.0, 0.0, 0.0, SH_DMG_PHYS, 0.0);
            /* Permanent flat DEF cut stack (-120 enemy / -100 ally) lands before burst hit */
            ShBuff ed;
            memset(&ed, 0, sizeof(ed));
            ed.key_hash = sh_key_hash("erosionDown");
            ed.source_uid = src_slot;
            ed.duration = INFINITY;
            ed.stacks = 1;
            ed.max_stacks = 1000000;
            ed.refresh = SH_REFRESH_STACK;
            ed.visible = true;
            ed.add_mask = (1u << SH_ADD_DEF_FLAT);
            ed.add_vals[SH_ADD_DEF_FLAT] = enemy_target ? -120.0 : -100.0;
            sh_unit_add_buff(b, dst, &ed);

            if (enemy_target) deal_burst_credit(b, src_slot, dst_slot, 5000.0, SH_DMG_ELEMENTAL);
            else sh_deal_damage(b, -1, dst_slot, 800.0, SH_DMG_PHYS, 1.0, 0, 0, 0, 0, true);
            break;
        }
        case SH_ELEM_NECROSIS:
            /* Necrosis: 12s, ATK -20%, 100 true dmg/s */
            add_burst_lock_buff(b, dst, SH_STATUS_NECROSIS_BURST, 12.0, src_slot, 0u,
                                0u, 0, 0.0,
                                (1u << SH_MUL_ATK), SH_MUL_ATK, 0.8,
                                0.2, 1.0, 100.0, SH_DMG_TRUE, 0.0);
            break;
        default:
            break;
    }

    if (!dst->alive) {
        for (int32_t i = 0; i < SH_ELEM_COUNT; i++) dst->elem[i] = 0.0;
    }
    dst->burst_pending_mask &= (uint8_t)~pbit;
}

void sh_elem_burst_on_tick(ShBattle *b, int32_t unit_slot, ShBuff *bf) {
    if (!b || !bf || unit_slot < 0 || unit_slot >= b->unit_count) return;
    ShUnit *u = &b->units[unit_slot];
    if (!u->alive || !u->deployed) return;

    /* Enemy apoptosis weaken decays linearly with remaining time */
    if (bf->status == SH_STATUS_APOPTOSIS_BURST && u->kind == SH_KIND_ENEMY &&
        isfinite(bf->duration) && bf->duration > 0.0 && bf->value > 0.0) {
        double rem = bf->time_left > 0.0 ? bf->time_left : 0.0;
        bf->mul_mask |= (1u << SH_MUL_ATK);
        bf->mul_vals[SH_MUL_ATK] = 1.0 - bf->value * rem / bf->duration;
        u->dirty = true;
    }

    /* Ally apoptosis drains SP per second (leaves active timed skills alone) */
    if (bf->sp_loss_per_sec > 0.0 && u->has_skill && u->ally_idx >= 0 && b->ally_ranges) {
        ShSkill *sk = &b->ally_ranges[u->ally_idx].skill;
        if (sk->enabled && !(sk->active && sk->duration > 0.0) && sk->sp > 0.0) {
            sk->sp -= bf->sp_loss_per_sec;
            if (sk->sp < 0.0) sk->sp = 0.0;
        }
    }

    /* Burst DoT tick (sourceless damage, credited to original burst triggerer) */
    if (bf->elem_dps > 0.0 && u->alive) {
        if (u->side == SH_SIDE_ENEMY && bf->source_uid >= 0) {
            deal_burst_credit(b, bf->source_uid, unit_slot, bf->elem_dps, (ShDmgType)bf->elem_dps_type);
        } else {
            sh_deal_damage(b, -1, unit_slot, bf->elem_dps, (ShDmgType)bf->elem_dps_type,
                           1.0, 0.0, 0.0, 0.0, 0.0, true);
        }
    }
}

void sh_tick_elem_bursts(ShBattle *b, double dt) {
    if (!b || !(dt > 0.0) || !isfinite(dt) || !b->buff_pool) return;
    for (int32_t pass = 0; pass < 2; pass++) {
        const int16_t *slots = pass == 0 ? b->ally_slots : b->enemy_slots;
        int32_t n = pass == 0 ? b->ally_count : b->enemy_count;
        for (int32_t i = 0; i < n; i++) {
            int32_t uslot = slots[i];
            ShUnit *u = &b->units[uslot];
            if (!u->alive || !u->deployed || u->buff_count <= 0) continue;

            for (int32_t j = u->buff_count - 1; j >= 0; j--) {
                if (!u->alive) break;
                if (j >= u->buff_count) continue;
                int16_t bid = u->buff_ids[j];
                ShBuff *bf = &b->buff_pool[bid];
                if (!(bf->flags & SH_FLAG_BURST_LOCK)) continue;

                double step_rem = dt;
                if (bf->interval > 0.0 && (bf->elem_dps > 0.0 || bf->sp_loss_per_sec > 0.0)) {
                    int32_t ticks = 0;
                    while (u->alive && step_rem > 1e-12 && ticks < 8) {
                        double to_fire = bf->interval - bf->acc;
                        if (to_fire < 0.0) to_fire = 0.0;
                        if (to_fire <= step_rem + 1e-9) {
                            double adv = to_fire < step_rem ? to_fire : step_rem;
                            if (isfinite(bf->time_left)) bf->time_left -= adv;
                            bf->acc = 0.0;
                            step_rem -= adv;
                            ticks++;
                            sh_elem_burst_on_tick(b, uslot, bf);
                            bf = &b->buff_pool[bid];
                            if (!u->alive) break;
                            if (isfinite(bf->time_left) && bf->time_left <= 1e-9) break;
                        } else {
                            bf->acc += step_rem;
                            if (isfinite(bf->time_left)) bf->time_left -= step_rem;
                            step_rem = 0.0;
                        }
                    }
                    if (u->alive && step_rem > 1e-12 && isfinite(bf->time_left)) {
                        bf->time_left -= step_rem;
                    }
                } else if (isfinite(bf->time_left)) {
                    bf->time_left -= step_rem;
                }

                if (!u->alive) break;
                bf = &b->buff_pool[bid];
                if (isfinite(bf->time_left) && bf->time_left <= 1e-9) {
                    int32_t cur_idx = -1;
                    for (int32_t k = 0; k < u->buff_count; k++) {
                        if (u->buff_ids[k] == bid) { cur_idx = k; break; }
                    }
                    if (cur_idx >= 0) sh_unit_remove_buff_idx(b, u, cur_idx);
                }
            }
        }
    }
}
