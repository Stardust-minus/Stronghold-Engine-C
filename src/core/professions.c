/* src/core/professions.c — Complete profession archetype mechanics
 * (exact port of server/sim/professions.js, ai.js & attack/heal.js) */

#include "stronghold/sh_skills.h"
#include <math.h>
#include <stdlib.h>
#include <string.h>

/* =========================================================================
 * Internal Helpers
 * ========================================================================= */

static inline bool is_enemy_stealthed(const ShBattle *b, const ShUnit *e) {
    const ShUnitStats *s = sh_unit_stats_fast(b, (ShUnit *)e);
    if (!(s->flags & SH_FLAG_STEALTH) || (s->flags & SH_FLAG_REVEAL) || e->blocked_by >= 0) return false;
    if (!(s->flags & SH_FLAG_STEALTH_OFF)) return true;
    if (!b->buff_pool) return true;
    for (int32_t i = 0; i < e->buff_count; i++) {
        const ShBuff *bf = &b->buff_pool[e->buff_ids[i]];
        if (bf->flags & SH_FLAG_STEALTH) {
            bool switched_off = false;
            for (int32_t j = 0; j < e->buff_count; j++) {
                const ShBuff *ob = &b->buff_pool[e->buff_ids[j]];
                if ((ob->flags & SH_FLAG_STEALTH_OFF) && ob->stealth_target_key == bf->key_hash) {
                    switched_off = true;
                    break;
                }
            }
            if (!switched_off) return true;
        }
    }
    return false;
}

static inline bool can_chain_target_enemy(const ShBattle *b, ShUnit *e, bool can_hit_fly) {
    if (!e || e->side != SH_SIDE_ENEMY || !e->alive || !e->deployed || e->hidden) return false;
    const ShUnitStats *s = sh_unit_stats_fast(b, e);
    if (s->flags & (SH_FLAG_UNTARGETABLE | SH_FLAG_SLEEP)) return false;
    if ((s->flags & SH_FLAG_STEALTH) && is_enemy_stealthed(b, e)) return false;
    if (!can_hit_fly && sh_unit_is_flying_fast(b, e)) return false;
    return true;
}

static void release_unit_blocked(ShBattle *b, ShUnit *u) {
    if (!b || !u) return;
    if (u->blocking_count > 0) {
        b->block_zone_dirty = true;
        b->block_gen++;
    }
    if (u->ally_idx >= 0 && b->ally_ranges) {
        int16_t *blk = b->ally_ranges[u->ally_idx].blocking;
        while (u->blocking_count > 0) {
            int32_t eslot = blk[--u->blocking_count];
            if (eslot >= 0 && eslot < b->unit_count && b->units[eslot].blocked_by == u->slot) {
                b->units[eslot].blocked_by = -1;
            }
        }
    } else {
        u->blocking_count = 0;
    }
    u->block_used = 0;
}

static void clear_unit_status_buffs(ShBattle *b, ShUnit *u) {
    if (!b || !u || !b->buff_pool) return;
    for (int32_t i = u->buff_count - 1; i >= 0; i--) {
        if (b->buff_pool[u->buff_ids[i]].status != SH_STATUS_NONE) {
            sh_unit_remove_buff_idx(b, u, i);
        }
    }
}

static inline bool tile_in_ally_range(const ShBattle *b, const ShUnit *u, int32_t r, int32_t c) {
    if (!b || !u || u->ally_idx < 0 || !b->ally_ranges) return false;
    if (r < 0 || r >= SH_ROWS || c < 0 || c >= SH_COLS) return false;
    int32_t k = r * SH_COLS + c;
    const ShAllyRange *ar = &b->ally_ranges[u->ally_idx];
    return (ar->range_key_bits[k >> 6] & (UINT64_C(1) << (k & 63))) != 0u;
}

static inline double unit_hp_ratio(const ShBattle *b, ShUnit *u) {
    const ShUnitStats *s = sh_unit_stats_fast(b, u);
    return s->max_hp > 0.0 ? (u->hp / s->max_hp) : 1.0;
}

/* =========================================================================
 * 1. Boomerang (Loopshooter)
 * ========================================================================= */

void sh_boomerang_pool_init(ShBoomerangPool *pool) {
    if (!pool) return;
    memset(pool, 0, sizeof(*pool));
}

bool sh_boomerang_can_attack(const ShBoomerangPool *pool, int32_t thrower_slot) {
    if (!pool || thrower_slot < 0 || thrower_slot >= SH_MAX_UNITS) return false;
    return pool->boomerangs_out[thrower_slot] <= 0;
}

void sh_boomerang_reset_unit(ShBoomerangPool *pool, int32_t thrower_slot) {
    if (!pool || thrower_slot < 0 || thrower_slot >= SH_MAX_UNITS) return;
    pool->boomerangs_out[thrower_slot] = 0;
    for (int32_t i = 0; i < SH_MAX_BOOMERANGS; i++) {
        if (pool->items[i].active && pool->items[i].thrower_slot == thrower_slot) {
            pool->items[i].active = false;
            if (pool->count > 0) pool->count--;
        }
    }
}

int32_t sh_boomerang_throw(ShBoomerangPool *pool, ShBattle *b,
                           int32_t thrower_slot, int32_t target_slot,
                           double amount, ShDmgType dmg_type, double mul,
                           double out_speed) {
    if (!pool || !b) return -1;
    if (thrower_slot < 0 || thrower_slot >= b->unit_count || thrower_slot >= SH_MAX_UNITS) return -1;
    if (target_slot < 0 || target_slot >= b->unit_count) return -1;

    const ShUnit *thrower = &b->units[thrower_slot];
    const ShUnit *target = &b->units[target_slot];
    if (!thrower->alive || !thrower->deployed) return -1;

    int32_t slot = -1;
    for (int32_t i = 0; i < SH_MAX_BOOMERANGS; i++) {
        if (!pool->items[i].active) { slot = i; break; }
    }
    if (slot < 0) return -1;

    ShBoomerang *bm = &pool->items[slot];
    memset(bm, 0, sizeof(*bm));
    bm->active = true;
    bm->returning = false;
    bm->thrower_slot = thrower_slot;
    bm->thrower_deploy_seq = thrower->deploy_seq;
    bm->target_slot = target_slot;
    bm->target_deploy_seq = target->deploy_seq;
    bm->x = thrower->x;
    bm->y = thrower->y;
    bm->tx = target->x;
    bm->ty = target->y;
    bm->out_speed = (isfinite(out_speed) && out_speed > 0.0) ? out_speed : SH_BOOMERANG_OUT_SPEED;
    bm->return_speed = SH_BOOMERANG_RETURN_SPEED;
    bm->amount = amount;
    bm->mul = isfinite(mul) ? mul : 1.0;
    bm->dmg_type = (uint8_t)dmg_type;

    pool->count++;
    pool->boomerangs_out[thrower_slot]++;
    return slot;
}

int32_t sh_boomerang_tick(ShBoomerangPool *pool, ShBattle *b, double dt) {
    if (!pool || !b || !(dt > 0.0) || !isfinite(dt)) return 0;
    int32_t caught = 0;

    for (int32_t i = 0; i < SH_MAX_BOOMERANGS; i++) {
        ShBoomerang *bm = &pool->items[i];
        if (!bm->active) continue;

        ShUnit *thrower = (bm->thrower_slot >= 0 && bm->thrower_slot < b->unit_count)
                          ? &b->units[bm->thrower_slot] : NULL;
        bool home = thrower && thrower->alive && thrower->deployed &&
                    thrower->deploy_seq == bm->thrower_deploy_seq;

        if (!bm->returning) {
            /* Outbound leg toward target */
            ShUnit *tgt = (bm->target_slot >= 0 && bm->target_slot < b->unit_count)
                          ? &b->units[bm->target_slot] : NULL;
            bool tgt_valid = tgt && tgt->alive && tgt->deployed &&
                             tgt->deploy_seq == bm->target_deploy_seq;
            if (tgt_valid) {
                bm->tx = tgt->x;
                bm->ty = tgt->y;
            }
            double dx = bm->tx - bm->x;
            double dy = bm->ty - bm->y;
            double dist = sh_hypot(dx, dy);
            double step = bm->out_speed * dt;
            if (dist <= step + 1e-9) {
                bm->x = bm->tx;
                bm->y = bm->ty;
                if (tgt_valid) {
                    sh_deal_damage(b, bm->thrower_slot, bm->target_slot,
                                   bm->amount, (ShDmgType)bm->dmg_type, bm->mul,
                                   0.0, 0.0, 0.0, 0.0, false);
                }
                if (bm->splash_radius > 0.0) {
                    double smul = bm->splash_mul > 0.0 ? bm->splash_mul : 1.0;
                    for (int32_t u = 0; u < b->unit_count; u++) {
                        if (u == bm->target_slot) continue;
                        ShUnit *e = &b->units[u];
                        if (!can_chain_target_enemy(b, e, true)) continue;
                        if (sh_hypot(e->x - bm->x, e->y - bm->y) <= bm->splash_radius + 1e-9) {
                            sh_deal_damage(b, bm->thrower_slot, u,
                                           bm->amount * smul, (ShDmgType)bm->dmg_type, bm->mul,
                                           0.0, 0.0, 0.0, 0.0, false);
                        }
                    }
                }
                /* Re-check thrower home state after hit */
                home = thrower && thrower->alive && thrower->deployed &&
                       thrower->deploy_seq == bm->thrower_deploy_seq;
                if (home) {
                    bm->returning = true;
                    bm->tx = thrower->x;
                    bm->ty = thrower->y;
                } else {
                    bm->active = false;
                    if (pool->count > 0) pool->count--;
                    if (bm->thrower_slot >= 0 && bm->thrower_slot < SH_MAX_UNITS &&
                        pool->boomerangs_out[bm->thrower_slot] > 0) {
                        pool->boomerangs_out[bm->thrower_slot]--;
                    }
                }
            } else if (dist > 0.0) {
                bm->x += (dx / dist) * step;
                bm->y += (dy / dist) * step;
            }
        } else {
            /* Return leg at SH_BOOMERANG_RETURN_SPEED (3.75 tiles/s) */
            if (home) {
                bm->tx = thrower->x;
                bm->ty = thrower->y;
            }
            double dx = bm->tx - bm->x;
            double dy = bm->ty - bm->y;
            double dist = sh_hypot(dx, dy);
            double step = bm->return_speed * dt;
            if (dist <= step + 1e-9) {
                bm->x = bm->tx;
                bm->y = bm->ty;
                bm->active = false;
                if (pool->count > 0) pool->count--;
                if (bm->thrower_slot >= 0 && bm->thrower_slot < SH_MAX_UNITS &&
                    pool->boomerangs_out[bm->thrower_slot] > 0) {
                    pool->boomerangs_out[bm->thrower_slot]--;
                    if (home) caught++;
                }
            } else if (dist > 0.0) {
                bm->x += (dx / dist) * step;
                bm->y += (dy / dist) * step;
            }
        }
    }
    return caught;
}

/* =========================================================================
 * 2. Chain Caster / Chain Medic
 * ========================================================================= */

double sh_prof_chain_attack(ShBattle *b, int32_t src_slot, int32_t primary_target_slot,
                            double amount, ShDmgType dmg_type,
                            const ShChainConfig *cfg,
                            int32_t *out_hit_slots, int32_t *out_hit_count) {
    if (out_hit_count) *out_hit_count = 0;
    if (!b || primary_target_slot < 0 || primary_target_slot >= b->unit_count) return 0.0;

    ShUnit *primary = &b->units[primary_target_slot];
    if (!primary->alive || !primary->deployed || primary->hidden) return 0.0;

    int32_t max_targets = (cfg && cfg->max_targets > 0) ? cfg->max_targets : 3;
    double bounce_mul = (cfg && isfinite(cfg->bounce_mul) && cfg->bounce_mul > 0.0) ? cfg->bounce_mul : 0.85;
    double radius = (cfg && isfinite(cfg->radius) && cfg->radius > 0.0) ? cfg->radius : SH_CHAIN_RADIUS;
    double sluggish_dur = cfg ? (isfinite(cfg->sluggish_dur) && cfg->sluggish_dur >= 0.0 ? cfg->sluggish_dur : 0.0) : 0.5;
    ShStatusId slow_st = (cfg && cfg->slow_status != SH_STATUS_NONE) ? cfg->slow_status : SH_STATUS_SLUGGISH;
    double slow_val = (cfg && slow_st == SH_STATUS_SLOW && isfinite(cfg->slow_value) && cfg->slow_value > 0.0)
                      ? cfg->slow_value : NAN;
    bool can_hit_fly = cfg ? cfg->can_hit_fly : true;

    bool visited[SH_MAX_UNITS];
    memset(visited, 0, sizeof(visited));
    visited[primary_target_slot] = true;

    double total_dealt = sh_deal_damage(b, src_slot, primary_target_slot,
                                        amount, dmg_type, 1.0,
                                        0.0, 0.0, 0.0, 0.0, false);
    int32_t hits = 0;
    if (out_hit_slots) out_hit_slots[hits] = primary_target_slot;
    hits++;

    double prev_x = primary->x;
    double prev_y = primary->y;

    for (int32_t k = 1; k < max_targets; k++) {
        int32_t best_slot = -1;
        double best_dist = INFINITY;

        for (int32_t i = 0; i < b->unit_count && i < SH_MAX_UNITS; i++) {
            if (visited[i]) continue;
            ShUnit *e = &b->units[i];
            if (!can_chain_target_enemy(b, e, can_hit_fly)) continue;
            double d = sh_hypot(e->x - prev_x, e->y - prev_y);
            if (d > radius + 1e-9) continue;
            if (best_slot < 0 || d < best_dist - 1e-9 ||
                (fabs(d - best_dist) <= 1e-9 && e->spawn_seq < b->units[best_slot].spawn_seq)) {
                best_dist = d;
                best_slot = i;
            }
        }
        if (best_slot < 0) break;

        visited[best_slot] = true;
        ShUnit *best = &b->units[best_slot];
        double hop_amt = amount * sh_powi(bounce_mul, k);
        total_dealt += sh_deal_damage(b, src_slot, best_slot,
                                      hop_amt, dmg_type, 1.0,
                                      0.0, 0.0, 0.0, 0.0, false);
        if (sluggish_dur > 0.0 && best->alive) {
            sh_unit_apply_status(b, best, slow_st, sluggish_dur, slow_val, src_slot);
        }
        if (out_hit_slots) out_hit_slots[hits] = best_slot;
        hits++;
        prev_x = best->x;
        prev_y = best->y;
    }

    if (sluggish_dur > 0.0 && primary->alive) {
        sh_unit_apply_status(b, primary, slow_st, sluggish_dur, slow_val, src_slot);
    }

    if (out_hit_count) *out_hit_count = hits;
    return total_dealt;
}

static int32_t chain_heal_next_ally(const ShBattle *b, const ShUnit *healer, const ShUnit *prev,
                                    const bool *visited, ShHealThroughFn heal_through, void *ht_ctx) {
    int32_t r0 = prev->tile_r;
    int32_t c0 = prev->tile_c;
    int32_t best_slot = -1;
    double best_ratio = INFINITY;

    for (int32_t i = 0; i < b->unit_count && i < SH_MAX_UNITS; i++) {
        if (visited[i]) continue;
        ShUnit *a = &b->units[i];
        if (a->side != SH_SIDE_ALLY || !a->alive || !a->deployed || a->hidden || a->kind == SH_KIND_DEVICE) continue;
        if (abs(a->tile_r - r0) > 1 || abs(a->tile_c - c0) > 1) continue;

        const ShUnitStats *as = sh_unit_stats_fast(b, a);
        bool through = (heal_through && healer && heal_through(healer, a, ht_ctx));
        if (a != healer) {
            if (as->flags & SH_FLAG_ISOLATED) continue;
            if ((as->flags & SH_FLAG_NO_HEAL) && !through) continue;
            if ((as->flags & SH_FLAG_HEAL_FREE) && !through) continue;
        }
        double ratio = unit_hp_ratio(b, a);
        if (best_slot < 0 || ratio < best_ratio - 1e-12 ||
            (fabs(ratio - best_ratio) <= 1e-12 && a->aggro_seq > b->units[best_slot].aggro_seq)) {
            best_ratio = ratio;
            best_slot = i;
        }
    }
    return best_slot;
}

double sh_prof_chain_heal(ShBattle *b, int32_t healer_slot, int32_t primary_ally_slot,
                          double amount, int32_t max_targets, double bounce_mul,
                          ShHealThroughFn heal_through, void *ht_ctx,
                          int32_t *out_healed_slots, int32_t *out_healed_count) {
    if (out_healed_count) *out_healed_count = 0;
    if (!b || primary_ally_slot < 0 || primary_ally_slot >= b->unit_count) return 0.0;

    ShUnit *healer = (healer_slot >= 0 && healer_slot < b->unit_count) ? &b->units[healer_slot] : NULL;
    ShUnit *primary = &b->units[primary_ally_slot];
    if (!primary->alive || !primary->deployed || primary->hidden) return 0.0;

    int32_t n = max_targets > 0 ? max_targets : 3;
    double mul = (isfinite(bounce_mul) && bounce_mul > 0.0) ? bounce_mul : 0.75;

    bool visited[SH_MAX_UNITS];
    memset(visited, 0, sizeof(visited));
    visited[primary_ally_slot] = true;

    bool ht0 = (heal_through && healer && heal_through(healer, primary, ht_ctx));
    double total_healed = sh_prof_heal_single_with_opts(b, healer_slot, primary_ally_slot,
                                                        amount, false, INFINITY, false, ht0);
    int32_t cnt = 0;
    if (out_healed_slots) out_healed_slots[cnt] = primary_ally_slot;
    cnt++;

    ShUnit *prev = primary;
    for (int32_t k = 1; k < n; k++) {
        int32_t next_slot = chain_heal_next_ally(b, healer, prev, visited, heal_through, ht_ctx);
        if (next_slot < 0) break;
        visited[next_slot] = true;
        ShUnit *next_ally = &b->units[next_slot];
        bool ht = (heal_through && healer && heal_through(healer, next_ally, ht_ctx));
        double hop_amt = amount * sh_powi(mul, k);
        total_healed += sh_prof_heal_single_with_opts(b, healer_slot, next_slot,
                                                      hop_amt, false, INFINITY, false, ht);
        if (out_healed_slots) out_healed_slots[cnt] = next_slot;
        cnt++;
        prev = next_ally;
    }

    if (out_healed_count) *out_healed_count = cnt;
    return total_healed;
}

/* =========================================================================
 * 3. Medic / Healer Modes
 * ========================================================================= */

double sh_prof_heal_element(ShUnit *target, double amount, int32_t elem_id) {
    if (!target || !target->alive || !(amount > 0.0) || !isfinite(amount)) return 0.0;
    if ((target->s.flags & SH_FLAG_BURST_LOCK) || target->burst_pending_mask != 0u) return 0.0;

    double removed = 0.0;
    if (elem_id >= 0 && elem_id < SH_ELEM_COUNT) {
        double take = target->elem[elem_id] < amount ? target->elem[elem_id] : amount;
        if (take > 0.0) {
            target->elem[elem_id] -= take;
            removed += take;
        }
    } else {
        for (int32_t i = 0; i < SH_ELEM_COUNT; i++) {
            double take = target->elem[i] < amount ? target->elem[i] : amount;
            if (take > 0.0) {
                target->elem[i] -= take;
                removed += take;
            }
        }
    }
    return removed;
}

double sh_prof_heal_single_with_opts(ShBattle *b, int32_t healer_slot, int32_t target_slot,
                                     double amount, bool overheal, double overheal_duration,
                                     bool ignore_heal_free, bool heal_through) {
    if (!b || target_slot < 0 || target_slot >= b->unit_count) return 0.0;
    ShUnit *dst = &b->units[target_slot];
    if (!dst->alive || dst->removed || !dst->deployed || dst->hidden) return 0.0;
    if (!(amount > 0.0) || !isfinite(amount)) return 0.0;

    ShUnit *src = (healer_slot >= 0 && healer_slot < b->unit_count) ? &b->units[healer_slot] : NULL;
    const ShUnitStats *ts = sh_unit_stats_fast(b, dst);
    const ShUnitStats *ss = src ? sh_unit_stats_fast(b, src) : NULL;

    bool self = (src != NULL && healer_slot == target_slot);
    if (!self && (ts->flags & SH_FLAG_NO_HEAL) && !heal_through) return 0.0;
    if ((ts->flags & SH_FLAG_HEAL_FREE) && !ignore_heal_free && !heal_through) return 0.0;

    double amt = amount * (ss ? ss->healing_dealt_mul : 1.0) * ts->healing_taken_mul;
    if (!(amt > 0.0) || !isfinite(amt)) return 0.0;

    double max_hp = ts->max_hp;
    double missing = max_hp - dst->hp;
    if (missing < 0.0) missing = 0.0;
    double actual = amt < missing ? amt : missing;
    dst->hp += actual;
    if (dst->hp > max_hp) dst->hp = max_hp;

    if (overheal && amt > actual) {
        double excess = amt - actual;
        uint32_t key = sh_key_hash("overheal");
        int32_t existing = sh_unit_find_buff(b, dst, key);
        double cur_shield = (existing >= 0 && b->buff_pool) ? b->buff_pool[dst->buff_ids[existing]].shield : 0.0;
        double new_shield = cur_shield + excess;
        if (new_shield > max_hp) new_shield = max_hp;

        ShBuff sb;
        memset(&sb, 0, sizeof(sb));
        sb.key_hash = key;
        sb.source_uid = healer_slot;
        sb.duration = (isfinite(overheal_duration) && overheal_duration > 0.0) ? overheal_duration : INFINITY;
        sb.stacks = 1;
        sb.max_stacks = 1;
        sb.refresh = SH_REFRESH_REPLACE;
        sb.shield = new_shield;
        sb.visible = true;
        sh_unit_add_buff(b, dst, &sb);
    }

    if (src) src->stat_heal += actual;
    return actual;
}

static bool ally_needs_elem_heal(const ShUnit *a) {
    if ((a->s.flags & SH_FLAG_BURST_LOCK) || a->burst_pending_mask != 0u) return false;
    for (int32_t i = 0; i < SH_ELEM_COUNT; i++) {
        if (a->elem[i] > 0.0) return true;
    }
    return false;
}

static double apply_far_mul(const ShUnit *healer, const ShUnit *target, double amount, const ShHealSpec *spec) {
    if (!healer || !target || !spec) return amount;
    if (isfinite(spec->far_mul) && spec->far_mul > 0.0 && spec->far_mul != 1.0) {
        int32_t near_dist = spec->near_dist > 0 ? spec->near_dist : 2;
        int32_t dr = abs(target->tile_r - healer->tile_r);
        int32_t dc = abs(target->tile_c - healer->tile_c);
        int32_t cheb = dr > dc ? dr : dc;
        if (cheb > near_dist) amount *= spec->far_mul;
    }
    return amount;
}

double sh_prof_heal_execute(ShBattle *b, int32_t healer_slot, int32_t primary_target_slot,
                            double base_amount, const ShHealSpec *spec,
                            int32_t *out_targets, int32_t *out_count) {
    if (out_count) *out_count = 0;
    if (!b || healer_slot < 0 || healer_slot >= b->unit_count) return 0.0;

    ShUnit *healer = &b->units[healer_slot];
    if (!healer->alive || !healer->deployed || healer->hidden) return 0.0;

    ShHealSpec def_spec;
    memset(&def_spec, 0, sizeof(def_spec));
    def_spec.mode = SH_HEAL_SINGLE;
    def_spec.count = 1;
    def_spec.bounce_mul = 0.75;
    def_spec.far_mul = 1.0;
    def_spec.near_dist = 2;
    def_spec.overheal_duration = INFINITY;
    const ShHealSpec *sp = spec ? spec : &def_spec;

    double atk = sh_unit_stats_fast(b, healer)->atk;
    double amount = (isfinite(base_amount) && base_amount > 0.0) ? base_amount : atk;
    double elem_ratio = (isfinite(sp->element_heal_ratio) && sp->element_heal_ratio > 0.0) ? sp->element_heal_ratio : 0.0;

    /* Select candidates if primary_target_slot < 0 or SH_HEAL_MULTI */
    if (sp->mode == SH_HEAL_SINGLE) {
        int32_t tslot = primary_target_slot;
        if (tslot < 0) {
            double best_ratio = INFINITY;
            for (int32_t i = 0; i < b->unit_count; i++) {
                ShUnit *a = &b->units[i];
                if (a->side != SH_SIDE_ALLY || !a->alive || !a->deployed || a->hidden || a->kind == SH_KIND_DEVICE) continue;
                if (healer->ally_idx >= 0 && !tile_in_ally_range(b, healer, a->tile_r, a->tile_c)) continue;
                const ShUnitStats *as = sh_unit_stats_fast(b, a);
                bool through = (sp->heal_through && sp->heal_through(healer, a, sp->heal_through_ctx));
                if (a != healer && ((as->flags & SH_FLAG_NO_HEAL) || (as->flags & SH_FLAG_HEAL_FREE)) && !through) continue;
                bool injured = (a->hp < as->max_hp - 1e-9) || (elem_ratio > 0.0 && ally_needs_elem_heal(a));
                if (!injured) continue;
                double ratio = unit_hp_ratio(b, a);
                if (sp->hp_at_most > 0.0 && ratio > sp->hp_at_most + 1e-9) continue;
                if (tslot < 0 || ratio < best_ratio - 1e-12 ||
                    (fabs(ratio - best_ratio) <= 1e-12 && a->aggro_seq > b->units[tslot].aggro_seq)) {
                    best_ratio = ratio;
                    tslot = i;
                }
            }
        }
        if (tslot < 0 || tslot >= b->unit_count) return 0.0;
        ShUnit *t = &b->units[tslot];
        double final_amt = apply_far_mul(healer, t, amount, sp);
        if (elem_ratio > 0.0) sh_prof_heal_element(t, atk * elem_ratio, -1);
        bool through = (sp->heal_through && sp->heal_through(healer, t, sp->heal_through_ctx));
        double restored = sh_prof_heal_single_with_opts(b, healer_slot, tslot, final_amt,
                                                        sp->overheal, sp->overheal_duration,
                                                        false, through);
        if (out_targets) out_targets[0] = tslot;
        if (out_count) *out_count = 1;
        return restored;
    }

    if (sp->mode == SH_HEAL_MULTI) {
        int32_t max_n = sp->count > 0 ? sp->count : 3;
        int32_t cands[SH_MAX_ALLIES];
        double ratios[SH_MAX_ALLIES];
        int32_t cn = 0;

        for (int32_t i = 0; i < b->unit_count && cn < SH_MAX_ALLIES; i++) {
            ShUnit *a = &b->units[i];
            if (a->side != SH_SIDE_ALLY || !a->alive || !a->deployed || a->hidden || a->kind == SH_KIND_DEVICE) continue;
            if (healer->ally_idx >= 0 && b->ally_ranges && b->ally_ranges[healer->ally_idx].range_key_count > 0 &&
                !tile_in_ally_range(b, healer, a->tile_r, a->tile_c)) {
                continue;
            }
            const ShUnitStats *as = sh_unit_stats_fast(b, a);
            bool through = (sp->heal_through && sp->heal_through(healer, a, sp->heal_through_ctx));
            if (a != healer && ((as->flags & SH_FLAG_NO_HEAL) || (as->flags & SH_FLAG_HEAL_FREE)) && !through) continue;
            bool injured = (a->hp < as->max_hp - 1e-9) || (elem_ratio > 0.0 && ally_needs_elem_heal(a)) || sp->overheal;
            if (!injured) continue;
            double ratio = unit_hp_ratio(b, a);
            if (sp->hp_at_most > 0.0 && ratio > sp->hp_at_most + 1e-9) continue;
            cands[cn] = i;
            ratios[cn] = ratio;
            cn++;
        }

        /* Deterministic insertion sort: lowest HP ratio first, ties by highest aggro_seq */
        for (int32_t i = 1; i < cn; i++) {
            int32_t cs = cands[i];
            double cr = ratios[i];
            int32_t j = i - 1;
            while (j >= 0 && (cr < ratios[j] - 1e-12 ||
                   (fabs(cr - ratios[j]) <= 1e-12 && b->units[cs].aggro_seq > b->units[cands[j]].aggro_seq))) {
                cands[j + 1] = cands[j];
                ratios[j + 1] = ratios[j];
                j--;
            }
            cands[j + 1] = cs;
            ratios[j + 1] = cr;
        }

        int32_t take = cn < max_n ? cn : max_n;
        double total = 0.0;
        for (int32_t i = 0; i < take; i++) {
            int32_t tslot = cands[i];
            ShUnit *t = &b->units[tslot];
            double final_amt = apply_far_mul(healer, t, amount, sp);
            if (elem_ratio > 0.0) sh_prof_heal_element(t, atk * elem_ratio, -1);
            bool through = (sp->heal_through && sp->heal_through(healer, t, sp->heal_through_ctx));
            total += sh_prof_heal_single_with_opts(b, healer_slot, tslot, final_amt,
                                                   sp->overheal, sp->overheal_duration,
                                                   false, through);
            if (out_targets) out_targets[i] = tslot;
        }
        if (out_count) *out_count = take;
        return total;
    }

    /* SH_HEAL_CHAIN */
    int32_t tslot = primary_target_slot;
    if (tslot < 0) {
        double best_ratio = INFINITY;
        for (int32_t i = 0; i < b->unit_count; i++) {
            ShUnit *a = &b->units[i];
            if (a->side != SH_SIDE_ALLY || !a->alive || !a->deployed || a->hidden || a->kind == SH_KIND_DEVICE) continue;
            if (healer->ally_idx >= 0 && b->ally_ranges && b->ally_ranges[healer->ally_idx].range_key_count > 0 &&
                !tile_in_ally_range(b, healer, a->tile_r, a->tile_c)) {
                continue;
            }
            const ShUnitStats *as = sh_unit_stats_fast(b, a);
            if (a->hp >= as->max_hp - 1e-9 && !(elem_ratio > 0.0 && ally_needs_elem_heal(a))) continue;
            double ratio = unit_hp_ratio(b, a);
            if (tslot < 0 || ratio < best_ratio - 1e-12 ||
                (fabs(ratio - best_ratio) <= 1e-12 && a->aggro_seq > b->units[tslot].aggro_seq)) {
                best_ratio = ratio;
                tslot = i;
            }
        }
    }
    if (tslot < 0 || tslot >= b->unit_count) return 0.0;

    int32_t max_n = sp->count > 0 ? sp->count : 3;
    double mul = (isfinite(sp->bounce_mul) && sp->bounce_mul > 0.0) ? sp->bounce_mul : 0.75;

    bool visited[SH_MAX_UNITS];
    memset(visited, 0, sizeof(visited));
    visited[tslot] = true;

    ShUnit *primary = &b->units[tslot];
    double base_h = apply_far_mul(healer, primary, amount, sp);
    if (elem_ratio > 0.0) sh_prof_heal_element(primary, atk * elem_ratio, -1);
    bool ht0 = (sp->heal_through && sp->heal_through(healer, primary, sp->heal_through_ctx));
    double total = sh_prof_heal_single_with_opts(b, healer_slot, tslot, base_h,
                                                 sp->overheal, sp->overheal_duration,
                                                 false, ht0);
    int32_t cnt = 0;
    if (out_targets) out_targets[cnt] = tslot;
    cnt++;

    ShUnit *prev = primary;
    for (int32_t k = 1; k < max_n; k++) {
        int32_t next_slot = chain_heal_next_ally(b, healer, prev, visited, sp->heal_through, sp->heal_through_ctx);
        if (next_slot < 0) break;
        visited[next_slot] = true;
        ShUnit *next_ally = &b->units[next_slot];
        double hop_amt = base_h * sh_powi(mul, k);
        if (elem_ratio > 0.0) sh_prof_heal_element(next_ally, atk * elem_ratio, -1);
        bool ht = (sp->heal_through && sp->heal_through(healer, next_ally, sp->heal_through_ctx));
        total += sh_prof_heal_single_with_opts(b, healer_slot, next_slot, hop_amt,
                                               sp->overheal, sp->overheal_duration,
                                               false, ht);
        if (out_targets) out_targets[cnt] = next_slot;
        cnt++;
        prev = next_ally;
    }
    if (out_count) *out_count = cnt;
    return total;
}

/* =========================================================================
 * 4. Drone / Mech-Accord Caster (Funnel)
 * ========================================================================= */

void sh_funnel_init(ShFunnelState *st, double init_scale, double delta_scale, double max_scale) {
    if (!st) return;
    st->target_id = -1;
    st->hits = 0;
    st->init_scale = (isfinite(init_scale) && init_scale > 0.0) ? init_scale : SH_FUNNEL_INIT_DEFAULT;
    st->delta_scale = (isfinite(delta_scale) && delta_scale >= 0.0) ? delta_scale : SH_FUNNEL_DELTA_DEFAULT;
    st->max_scale = (isfinite(max_scale) && max_scale >= st->init_scale) ? max_scale : SH_FUNNEL_MAX_DEFAULT;
    st->cur_scale = st->init_scale;
}

void sh_funnel_reset(ShFunnelState *st) {
    if (!st) return;
    st->target_id = -1;
    st->hits = 0;
    st->cur_scale = st->init_scale;
}

double sh_funnel_step(ShFunnelState *st, int32_t target_id) {
    if (!st) return SH_FUNNEL_INIT_DEFAULT;
    if (st->target_id == target_id) {
        st->hits++;
        double s = st->init_scale + st->delta_scale * (double)st->hits;
        if (s > st->max_scale) s = st->max_scale;
        st->cur_scale = s;
    } else {
        st->target_id = target_id;
        st->hits = 0;
        st->cur_scale = st->init_scale;
    }
    return st->cur_scale;
}

/* =========================================================================
 * 5. Mystic Caster
 * ========================================================================= */

void sh_mystic_init(ShMysticState *st, int32_t store_max) {
    if (!st) return;
    st->stored = 0;
    st->store_max = store_max > 0 ? store_max : 3;
}

void sh_mystic_reset(ShMysticState *st) {
    if (!st) return;
    st->stored = 0;
}

bool sh_mystic_store(ShMysticState *st) {
    if (!st || st->stored >= st->store_max) return false;
    st->stored++;
    return true;
}

int32_t sh_mystic_release(ShMysticState *st) {
    if (!st) return 0;
    int32_t n = st->stored;
    st->stored = 0;
    return n;
}

double sh_prof_mystic_attack(ShMysticState *st, ShBattle *b, int32_t src_slot,
                             int32_t target_slot, double atk_amount, ShDmgType dmg_type,
                             int32_t *out_hits) {
    int32_t energy = st ? sh_mystic_release(st) : 0;
    int32_t total_hits = 1 + energy;
    if (out_hits) *out_hits = total_hits;
    if (!b || target_slot < 0 || target_slot >= b->unit_count) return 0.0;

    ShUnit *target = &b->units[target_slot];
    double dealt = 0.0;
    for (int32_t h = 0; h < total_hits && target->alive; h++) {
        dealt += sh_deal_damage(b, src_slot, target_slot, atk_amount, dmg_type, 1.0,
                                0.0, 0.0, 0.0, 0.0, false);
    }
    return dealt;
}

/* =========================================================================
 * 6. Dollkeeper
 * ========================================================================= */

static uint32_t doll_sub_key(void) { return sh_key_hash("trait:substitute"); }
static uint32_t doll_sw_key(void)  { return sh_key_hash("trait:dollSwitching"); }

void sh_doll_init(ShDollState *st, double swap_dur, double doll_hp_mul, bool doll_no_attack) {
    if (!st) return;
    memset(st, 0, sizeof(*st));
    st->swap_dur = (isfinite(swap_dur) && swap_dur > 0.0) ? swap_dur : SH_DOLL_SWAP_DEFAULT;
    st->switch_dur = SH_DOLL_SWITCH_DUR;
    st->doll_hp_mul = (isfinite(doll_hp_mul) && doll_hp_mul >= 0.05) ? doll_hp_mul : 1.0;
    st->doll_no_attack = doll_no_attack;
}

static void doll_start_switch(ShDollState *st, ShBattle *b, ShUnit *u) {
    clear_unit_status_buffs(b, u);
    if (st->switch_dur > 0.0) {
        st->switching = true;
        st->switch_left = st->switch_dur;
        ShBuff sw;
        memset(&sw, 0, sizeof(sw));
        sw.key_hash = doll_sw_key();
        sw.source_uid = u->slot;
        sw.duration = st->switch_dur;
        sw.stacks = 1;
        sw.max_stacks = 1;
        sw.refresh = SH_REFRESH_REPLACE;
        sw.flags = SH_FLAG_INVULNERABLE | SH_FLAG_NO_SP | SH_FLAG_NO_HEAL |
                   SH_FLAG_HEAL_FREE | SH_FLAG_ISOLATED | SH_FLAG_DISARM;
        sh_unit_add_buff(b, u, &sw);
    }
}

bool sh_doll_on_fatal(ShDollState *st, ShBattle *b, ShUnit *u) {
    if (!st || !b || !u || !u->alive || !u->deployed) return false;
    /* Undying while switch animation is playing */
    if (st->switching) return true;
    /* Substitute form cannot prevent fatal blow */
    if (st->in_doll) return false;

    st->in_doll = true;
    st->swap_count++;
    doll_start_switch(st, b, u);

    double total_dur = st->switch_dur + st->swap_dur;
    st->swap_left = total_dur;

    ShBuff sub;
    memset(&sub, 0, sizeof(sub));
    sub.key_hash = doll_sub_key();
    sub.source_uid = u->slot;
    sub.duration = total_dur;
    sub.stacks = 1;
    sub.max_stacks = 1;
    sub.refresh = SH_REFRESH_REPLACE;
    sub.visible = true;
    sub.add_mask |= (1u << SH_ADD_BLOCK_CNT);
    sub.add_vals[SH_ADD_BLOCK_CNT] = -99.0;
    if (fabs(st->doll_hp_mul - 1.0) > 1e-9) {
        sub.mul_mask |= (1u << SH_MUL_HP);
        sub.mul_vals[SH_MUL_HP] = st->doll_hp_mul;
    }
    sub.flags = SH_FLAG_NO_SP | (st->doll_no_attack ? (SH_FLAG_DISARM | SH_FLAG_SILENCE) : 0u);
    sh_unit_add_buff(b, u, &sub);

    release_unit_blocked(b, u);
    sh_unit_mark_dirty(u);
    u->hp = sh_unit_stats(b, u)->max_hp;
    return true;
}

bool sh_doll_tick(ShDollState *st, ShBattle *b, ShUnit *u, double dt) {
    if (!st || !b || !u || !(dt > 0.0) || !isfinite(dt)) return false;
    if (!u->alive || !u->deployed) {
        st->in_doll = false;
        st->switching = false;
        st->swap_left = 0.0;
        st->switch_left = 0.0;
        return false;
    }

    if (st->switching) {
        st->switch_left -= dt;
        if (st->switch_left <= 1e-9) {
            st->switching = false;
            st->switch_left = 0.0;
            int32_t sidx = sh_unit_find_buff(b, u, doll_sw_key());
            if (sidx >= 0) sh_unit_remove_buff_idx(b, u, sidx);
            sh_unit_mark_dirty(u);
            u->hp = sh_unit_stats(b, u)->max_hp;
        }
    }

    if (st->in_doll) {
        st->swap_left -= dt;
        if (st->swap_left <= 1e-9) {
            st->in_doll = false;
            st->swap_left = 0.0;
            int32_t bidx = sh_unit_find_buff(b, u, doll_sub_key());
            if (bidx >= 0) sh_unit_remove_buff_idx(b, u, bidx);
            doll_start_switch(st, b, u);
            sh_unit_mark_dirty(u);
            u->hp = sh_unit_stats(b, u)->max_hp;
            return true;
        }
    }
    return false;
}

/* =========================================================================
 * 7. Musha / Reaper / Juggernaut / Hit-All-Blocked
 * ========================================================================= */

double sh_prof_musha_on_hit(ShBattle *b, int32_t unit_slot, double self_heal) {
    if (!b || unit_slot < 0 || unit_slot >= b->unit_count) return 0.0;
    double amt = (isfinite(self_heal) && self_heal > 0.0) ? self_heal : 50.0;
    /* Musha self-heal ignores noHeal and healFree (exact match to professions.js line 82) */
    return sh_prof_heal_single_with_opts(b, unit_slot, unit_slot, amt, false, INFINITY, true, true);
}

double sh_prof_reaper_on_aoe_hit(ShBattle *b, int32_t unit_slot, int32_t targets_hit, double self_heal) {
    if (!b || unit_slot < 0 || unit_slot >= b->unit_count || targets_hit <= 0) return 0.0;
    ShUnit *u = &b->units[unit_slot];
    if (!u->alive || !u->deployed) return 0.0;
    int32_t cap = sh_unit_stats_fast(b, u)->block_cnt;
    if (cap <= 0) return 0.0;
    int32_t count = targets_hit < cap ? targets_hit : cap;
    double per_hit = (isfinite(self_heal) && self_heal > 0.0) ? self_heal : 50.0;
    double total = 0.0;
    for (int32_t i = 0; i < count; i++) {
        total += sh_prof_heal_single_with_opts(b, unit_slot, unit_slot, per_hit, false, INFINITY, true, true);
    }
    return total;
}

void sh_reaper_queue_init(ShReaperQueue *q) {
    if (!q) return;
    memset(q, 0, sizeof(*q));
    q->window_end = -INFINITY;
    q->next_heal_at = -INFINITY;
}

bool sh_reaper_queue_record_hit(ShReaperQueue *q, const ShBattle *b, ShUnit *u, double self_heal) {
    if (!q || !b || !u || !u->alive || !u->deployed) return false;
    if (b->time + 1e-9 >= q->window_end) {
        q->limit = sh_unit_stats_fast(b, u)->block_cnt;
        if (q->limit <= 0) return false;
        q->window_end = b->time + SH_REAPER_WINDOW_DUR;
        q->accepted = 0;
    }
    if (q->accepted >= q->limit || q->count >= SH_REAPER_QUEUE_CAP) return false;
    q->accepted++;
    int32_t tail = (q->head + q->count) % SH_REAPER_QUEUE_CAP;
    q->amounts[tail] = (isfinite(self_heal) && self_heal > 0.0) ? self_heal : 50.0;
    q->count++;
    return true;
}

double sh_reaper_queue_tick(ShReaperQueue *q, ShBattle *b, ShUnit *u) {
    if (!q || !b || !u) return 0.0;
    if (!u->alive || !u->deployed) {
        sh_reaper_queue_init(q);
        return 0.0;
    }
    double healed = 0.0;
    while (q->count > 0 && b->time + 1e-9 >= q->next_heal_at) {
        double amt = q->amounts[q->head];
        q->head = (q->head + 1) % SH_REAPER_QUEUE_CAP;
        q->count--;
        q->next_heal_at = b->time + SH_REAPER_DELIVERY_IV;
        healed += sh_prof_heal_single_with_opts(b, u->slot, u->slot, amt, false, INFINITY, true, true);
    }
    return healed;
}

int32_t sh_prof_hit_all_blocked_count(const ShBattle *b, ShUnit *u, int32_t extra_max_targets) {
    int32_t blk = (b && u) ? sh_unit_stats_fast(b, u)->block_cnt : 1;
    int32_t base = blk > 1 ? blk : 1;
    int32_t extra = (b && u) ? (int32_t)floor(sh_unit_stats_fast(b, u)->max_targets) : 0;
    int32_t total = base + extra + extra_max_targets;
    return total > 1 ? total : 1;
}

/* =========================================================================
 * 8. Merchant
 * ========================================================================= */

void sh_merchant_init(ShMerchantState *st, double interval, double cost) {
    if (!st) return;
    memset(st, 0, sizeof(*st));
    st->interval = (isfinite(interval) && interval > 0.0) ? interval : SH_MERCHANT_INTERVAL_DEFAULT;
    st->cost = (isfinite(cost) && cost >= 0.0) ? cost : SH_MERCHANT_COST_DEFAULT;
}

int32_t sh_prof_merchant_tick(ShMerchantState *st, ShBattle *b, ShUnit *u, double dt) {
    if (!st || !b || !u || !(dt > 0.0) || !isfinite(dt)) return 0;
    if (!u->alive || !u->deployed) return 0;
    if (u->player_idx < 0 || u->player_idx >= b->player_count) return 0;

    ShPlayerState *pl = &b->players[u->player_idx];
    st->acc += dt;
    int32_t result = 0;

    while (st->acc >= st->interval - 1e-9) {
        st->acc -= st->interval;
        if (st->acc < 0.0) st->acc = 0.0;

        if (pl->dp >= st->cost - 1e-9) {
            pl->dp -= st->cost;
            if (pl->dp < 0.0) pl->dp = 0.0;
            st->payments++;
            result = 1;
        } else {
            /* Insufficient DP: retreat merchant cleanly */
            release_unit_blocked(b, u);
            if (sh_grid_in_bounds(u->tile_r, u->tile_c) &&
                b->occ[u->tile_r * SH_COLS + u->tile_c] == u->slot) {
                b->occ[u->tile_r * SH_COLS + u->tile_c] = -1;
            }
            b->block_zone_dirty = true;
            b->block_gen++;
            u->alive = false;
            u->deployed = false;
            u->removed = true;
            u->hp = 0.0;
            u->death_at = b->time;
            st->retreated = true;
            return -1;
        }
    }
    return result;
}

/* =========================================================================
 * 9. Bard
 * ========================================================================= */

void sh_bard_init(ShBardState *st, double aura_ratio) {
    if (!st) return;
    st->aura_ratio = (isfinite(aura_ratio) && aura_ratio > 0.0) ? aura_ratio : SH_BARD_AURA_RATIO;
    st->interval = SH_BARD_REGEN_IV;
    st->buff_dur = SH_BARD_REGEN_DUR;
    st->acc = 0.0;
}

int32_t sh_prof_bard_tick(ShBardState *st, ShBattle *b, ShUnit *bard, double dt) {
    if (!st || !b || !bard || !(dt > 0.0) || !isfinite(dt)) return 0;
    /* Aura continues while stunned; only death/undeploy/hidden stops it */
    if (!bard->alive || !bard->deployed || bard->hidden) return 0;

    st->acc += dt;
    if (st->acc < st->interval - 1e-9) return 0;
    while (st->acc >= st->interval - 1e-9) {
        st->acc -= st->interval;
        if (st->acc < 0.0) st->acc = 0.0;
    }

    double regen_val = sh_unit_stats_fast(b, bard)->atk * st->aura_ratio;
    if (!(regen_val > 0.0) || !isfinite(regen_val)) return 0;

    uint32_t key = 0xBA2D0000u ^ (uint32_t)(bard->id > 0 ? bard->id : (bard->slot + 1));
    int32_t refreshed = 0;

    for (int32_t i = 0; i < b->unit_count; i++) {
        ShUnit *a = &b->units[i];
        if (a->side != SH_SIDE_ALLY || !a->alive || !a->deployed || a->hidden || a->kind == SH_KIND_DEVICE) continue;
        if (bard->ally_idx >= 0 && b->ally_ranges && b->ally_ranges[bard->ally_idx].range_key_count > 0) {
            if (!tile_in_ally_range(b, bard, a->tile_r, a->tile_c)) continue;
        }
        ShBuff rb;
        memset(&rb, 0, sizeof(rb));
        rb.key_hash = key;
        rb.source_uid = bard->slot;
        rb.duration = st->buff_dur;
        rb.stacks = 1;
        rb.max_stacks = 1;
        rb.refresh = SH_REFRESH_REPLACE;
        rb.add_mask |= (1u << SH_ADD_HP_REGEN);
        rb.add_vals[SH_ADD_HP_REGEN] = regen_val;
        if (sh_unit_add_buff(b, a, &rb)) {
            sh_unit_stats(b, a);
            refreshed++;
        }
    }
    return refreshed;
}

/* =========================================================================
 * 10. Fortress Defender
 * ========================================================================= */

ShFortressMode sh_prof_fortress_mode(const ShBattle *b, const ShUnit *u) {
    if (!b || !u) return SH_FORTRESS_RANGED_ARTILLERY;
    /* Blocking >= 1 enemy forces melee mode immediately */
    if (u->blocking_count > 0) return SH_FORTRESS_MELEE;

    /* Check if any ground enemy is in ranged grid; if none, check own-tile melee fallback */
    bool has_ranged_target = false;
    bool has_own_tile_enemy = false;
    for (int32_t i = 0; i < b->unit_count; i++) {
        ShUnit *e = &b->units[i];
        if (!can_chain_target_enemy(b, e, false)) continue; /* fortress is ground-only */
        int32_t er = sh_round_half_even_i32(e->y);
        int32_t ec = sh_round_half_even_i32(e->x);
        if (tile_in_ally_range(b, u, er, ec)) {
            has_ranged_target = true;
            break;
        }
        if (er == u->tile_r && ec == u->tile_c) {
            has_own_tile_enemy = true;
        }
    }
    if (!has_ranged_target && has_own_tile_enemy) return SH_FORTRESS_MELEE;
    return SH_FORTRESS_RANGED_ARTILLERY;
}

void sh_prof_fortress_effective_profile(const ShBattle *b, const ShUnit *u,
                                        const ShAttackProfile *base,
                                        ShAttackProfile *out,
                                        ShFortressMode *out_mode) {
    ShFortressMode mode = sh_prof_fortress_mode(b, u);
    if (out_mode) *out_mode = mode;
    if (!out) return;

    if (base) *out = *base;
    else memset(out, 0, sizeof(*out));

    out->can_hit_fly = false;
    out->ground_only = true;

    if (mode == SH_FORTRESS_MELEE) {
        out->ranged = false;
        out->splash_radius = 0.0;
        out->projectile_speed = 0.0;
        out->max_targets = 1;
    } else {
        out->ranged = true;
        if (!(out->splash_radius > 0.0)) out->splash_radius = 1.0;
        if (!(out->projectile_speed > 0.0)) out->projectile_speed = 8.0;
    }
}
