/* src/core/content_kits.c — Shared Kit Primitives & Official Operator Kit Registry
 * Pure C23 equivalents of server/sim/content/kits (index, shared tier1..6, summoner, injury, ops) */

#include "stronghold/sh_kits.h"
#include <math.h>
#include <string.h>

extern void sh_battle_kill_unit(ShBattle *b, int32_t unit_slot, int32_t killer_slot);

/* =========================================================================
 * Internal Helpers
 * ========================================================================= */

static inline bool valid_slot(const ShBattle *b, int32_t slot) {
    return b != NULL && slot >= 0 && slot < b->unit_count;
}

static inline bool unit_live(const ShBattle *b, int32_t slot) {
    if (!valid_slot(b, slot)) return false;
    const ShUnit *u = &b->units[slot];
    return u->alive && u->deployed && !u->removed && !u->hidden;
}

static bool enemy_in_unit_range_bits(const ShBattle *b, const ShUnit *u, const ShUnit *e) {
    if (!b || !u || !e || !e->alive || e->hidden) return false;
    if (u->ally_idx < 0 || !b->ally_ranges) return false;
    const ShAllyRange *ar = &b->ally_ranges[u->ally_idx];
    if (e->hit_area.active) {
        int32_t keys[32];
        int32_t n = sh_body_keys(e, keys, 32);
        for (int32_t i = 0; i < n; i++) {
            int32_t k = keys[i];
            if (k >= 0 && k < SH_TILES && (ar->range_key_bits[k >> 6] & (UINT64_C(1) << (k & 63)))) {
                return true;
            }
        }
        return false;
    }
    int32_t r = sh_js_round_i32(e->y);
    int32_t c = sh_js_round_i32(e->x);
    if (!sh_grid_in_bounds(r, c)) return false;
    int32_t k = r * SH_COLS + c;
    return (ar->range_key_bits[k >> 6] & (UINT64_C(1) << (k & 63))) != 0u;
}

static bool ally_in_unit_range_bits(const ShBattle *b, const ShUnit *u, const ShUnit *a) {
    if (!b || !u || !a || !a->alive || !a->deployed || a->hidden) return false;
    if (u->ally_idx < 0 || !b->ally_ranges) return false;
    if (!sh_grid_in_bounds(a->tile_r, a->tile_c)) return false;
    int32_t k = a->tile_r * SH_COLS + a->tile_c;
    const ShAllyRange *ar = &b->ally_ranges[u->ally_idx];
    return (ar->range_key_bits[k >> 6] & (UINT64_C(1) << (k & 63))) != 0u;
}

static bool tile_reserved(const ShBattle *b, int32_t r, int32_t c) {
    if (!sh_grid_in_bounds(r, c)) return true;
    int32_t k = r * SH_COLS + c;
    if (b->occ[k] >= 0) return true;
    for (int32_t i = 0; i < b->ally_count; i++) {
        const ShUnit *a = &b->units[b->ally_slots[i]];
        if (a->removed) continue;
        if (!a->alive && a->kind == SH_KIND_OP) {
            if ((a->home_r == r && a->home_c == c) ||
                (a->has_body && a->body_r == r && a->body_c == c)) {
                return true;
            }
        }
    }
    return false;
}

static bool is_abnormal_status(ShStatusId st) {
    switch (st) {
        case SH_STATUS_STUN:
        case SH_STATUS_FREEZE:
        case SH_STATUS_COLD:
        case SH_STATUS_SLEEP:
        case SH_STATUS_SILENCE:
        case SH_STATUS_FEAR:
        case SH_STATUS_ATTRACT:
        case SH_STATUS_TREMBLE:
        case SH_STATUS_BIND:
        case SH_STATUS_LEVITATE:
        case SH_STATUS_DISARM:
        case SH_STATUS_PALSY:
        case SH_STATUS_SLUGGISH:
        case SH_STATUS_SLOW:
            return true;
        default:
            return false;
    }
}

static int32_t find_nearest_enemy_in_range(const ShBattle *b, const ShUnit *u, bool global_ok) {
    int32_t best = -1;
    double best_d = INFINITY;
    for (int32_t i = 0; i < b->enemy_count; i++) {
        int32_t eslot = b->enemy_slots[i];
        const ShUnit *e = &b->units[eslot];
        if (!e->alive || e->hidden) continue;
        if (!global_ok && !enemy_in_unit_range_bits(b, u, e)) continue;
        double d = sh_hypot_fast(e->x - u->x, e->y - u->y);
        if (d < best_d - 1e-9) {
            best_d = d;
            best = eslot;
        }
    }
    return best;
}

static bool has_any_injured_ally(const ShBattle *b, const ShUnit *u, double radius, bool use_range) {
    for (int32_t i = 0; i < b->ally_count; i++) {
        int32_t aslot = b->ally_slots[i];
        ShUnit *a = &b->units[aslot];
        if (!a->alive || !a->deployed || a->hidden || a->kind == SH_KIND_DEVICE) continue;
        if (a->player_idx != u->player_idx) continue;
        if (use_range) {
            if (!ally_in_unit_range_bits(b, u, a)) continue;
        } else if (radius > 0.0 && sh_hypot_fast(a->x - u->x, a->y - u->y) > radius + 1e-9) {
            continue;
        }
        const ShUnitStats *as = sh_unit_stats_fast(b, a);
        if (a->hp < as->max_hp - 1e-9) return true;
    }
    return false;
}

static void normalize_kit_key(const char *raw, char *out, size_t cap) {
    if (!out || cap == 0) return;
    out[0] = '\0';
    if (!raw) return;
    size_t n = strlen(raw);
    if (n >= 2 && raw[n - 2] == '_' && (raw[n - 1] == 'a' || raw[n - 1] == 'b')) {
        n -= 2;
    }
    if (n >= cap) n = cap - 1;
    memcpy(out, raw, n);
    out[n] = '\0';
}

/* =========================================================================
 * Part 2: Shared Kit Primitives
 * ========================================================================= */

bool sh_kit_best_free_tile(const ShBattle *b, int32_t ref_r, int32_t ref_c,
                           bool ranged, bool ground_passable, bool farthest,
                           int32_t max_cheb, int32_t *out_r, int32_t *out_c) {
    if (!b || !out_r || !out_c) return false;
    const ShGrid *g = sh_battle_grid_ro(b);
    if (!g) return false;

    bool found = false;
    int32_t best_r = -1, best_c = -1;
    double best_d = farthest ? -1.0 : INFINITY;

    for (int32_t r = b->cfg.rect.r0; r <= b->cfg.rect.r1; r++) {
        for (int32_t c = b->cfg.rect.c0; c <= b->cfg.rect.c1; c++) {
            if (r == ref_r && c == ref_c) continue;
            if (!sh_grid_in_rect(g, r, c)) continue;
            if (max_cheb > 0) {
                int32_t dr = r - ref_r; if (dr < 0) dr = -dr;
                int32_t dc = c - ref_c; if (dc < 0) dc = -dc;
                if ((dr > dc ? dr : dc) > max_cheb) continue;
            }
            if (tile_reserved(b, r, c)) continue;
            if (!sh_grid_can_stand(g, r, c, ranged)) continue;
            if (ground_passable && !sh_grid_ground_passable(g, r, c, true)) continue;

            double d = sh_hypot_fast((double)(c - ref_c), (double)(r - ref_r));
            bool better = !found ||
                          (farthest ? (d > best_d + 1e-9) : (d < best_d - 1e-9));
            if (better) {
                found = true;
                best_d = d;
                best_r = r;
                best_c = c;
            }
        }
    }
    if (!found) return false;
    *out_r = best_r;
    *out_c = best_c;
    return true;
}

double sh_kit_aoe_damage(ShBattle *b, int32_t src_slot,
                         double cx, double cy, double radius, bool use_unit_range,
                         double amount, ShDmgType dmg_type,
                         bool can_hit_fly, bool ground_only,
                         int32_t max_targets, int32_t *out_hits) {
    if (out_hits) *out_hits = 0;
    if (!b || !(amount > 0.0) || !isfinite(amount)) return 0.0;
    const ShUnit *src = valid_slot(b, src_slot) ? &b->units[src_slot] : NULL;
    int32_t limit = max_targets > 0 ? max_targets : SH_MAX_ENEMIES;

    double total = 0.0;
    int32_t hits = 0;
    for (int32_t i = 0; i < b->enemy_count && hits < limit; i++) {
        int32_t eslot = b->enemy_slots[i];
        ShUnit *e = &b->units[eslot];
        if (!e->alive || e->hidden) continue;
        bool fly = sh_unit_is_flying_fast(b, e);
        if (fly && (!can_hit_fly || ground_only)) continue;

        bool in_area = false;
        if (use_unit_range && src) {
            in_area = enemy_in_unit_range_bits(b, src, e);
        } else {
            in_area = (sh_body_dist(e, cx, cy) <= radius + 1e-9);
        }
        if (!in_area) continue;

        double dealt = sh_deal_damage(b, src_slot, eslot, amount, dmg_type,
                                      1.0, 0.0, 0.0, 0.0, 0.0, true);
        total += dealt;
        hits++;
    }
    if (out_hits) *out_hits = hits;
    return total;
}

double sh_kit_aoe_heal(ShBattle *b, int32_t src_slot,
                       double cx, double cy, double radius, bool use_unit_range,
                       double amount, bool overheal, double overheal_dur,
                       bool exclude_self, int32_t max_targets, int32_t *out_healed) {
    if (out_healed) *out_healed = 0;
    if (!b || !(amount > 0.0) || !isfinite(amount)) return 0.0;
    const ShUnit *src = valid_slot(b, src_slot) ? &b->units[src_slot] : NULL;
    int32_t player_idx = src ? src->player_idx : -1;
    int32_t limit = max_targets > 0 ? max_targets : SH_MAX_ALLIES;

    double total = 0.0;
    int32_t healed = 0;
    for (int32_t i = 0; i < b->ally_count && healed < limit; i++) {
        int32_t aslot = b->ally_slots[i];
        ShUnit *a = &b->units[aslot];
        if (!a->alive || !a->deployed || a->hidden || a->kind == SH_KIND_DEVICE) continue;
        if (exclude_self && aslot == src_slot) continue;
        if (player_idx >= 0 && a->player_idx != player_idx) continue;

        bool in_area = false;
        if (use_unit_range && src) {
            in_area = ally_in_unit_range_bits(b, src, a);
        } else {
            in_area = (sh_hypot_fast(a->x - cx, a->y - cy) <= radius + 1e-9);
        }
        if (!in_area) continue;

        double h = overheal
            ? sh_prof_heal_single_with_opts(b, src_slot, aslot, amount, true,
                                            overheal_dur > 0.0 ? overheal_dur : INFINITY,
                                            false, false)
            : sh_heal_unit(b, src_slot, aslot, amount, false);
        if (h > 0.0 || overheal) {
            total += h;
            healed++;
        }
    }
    if (out_healed) *out_healed = healed;
    return total;
}

int32_t sh_kit_aoe_status(ShBattle *b, int32_t src_slot,
                          double cx, double cy, double radius, bool use_unit_range,
                          ShStatusId status, double duration, double value,
                          bool can_hit_fly, int32_t max_targets) {
    if (!b || status == SH_STATUS_NONE || !(duration > 0.0)) return 0;
    const ShUnit *src = valid_slot(b, src_slot) ? &b->units[src_slot] : NULL;
    int32_t limit = max_targets > 0 ? max_targets : SH_MAX_ENEMIES;

    int32_t applied = 0;
    for (int32_t i = 0; i < b->enemy_count && applied < limit; i++) {
        int32_t eslot = b->enemy_slots[i];
        ShUnit *e = &b->units[eslot];
        if (!e->alive || e->hidden) continue;
        if (!can_hit_fly && sh_unit_is_flying_fast(b, e)) continue;

        bool in_area = (use_unit_range && src)
            ? enemy_in_unit_range_bits(b, src, e)
            : (sh_body_dist(e, cx, cy) <= radius + 1e-9);
        if (!in_area) continue;

        if (sh_unit_apply_status(b, e, status, duration, value, src_slot)) {
            applied++;
        }
    }
    return applied;
}

int32_t sh_kit_aoe_element(ShBattle *b, int32_t src_slot,
                           double cx, double cy, double radius, bool use_unit_range,
                           ShElemId elem, double amount,
                           bool can_hit_fly, int32_t max_targets) {
    if (!b || !(amount > 0.0) || !isfinite(amount)) return 0;
    if ((int)elem < 0 || elem >= SH_ELEM_COUNT) return 0;
    const ShUnit *src = valid_slot(b, src_slot) ? &b->units[src_slot] : NULL;
    int32_t limit = max_targets > 0 ? max_targets : SH_MAX_ENEMIES;

    int32_t applied = 0;
    for (int32_t i = 0; i < b->enemy_count && applied < limit; i++) {
        int32_t eslot = b->enemy_slots[i];
        ShUnit *e = &b->units[eslot];
        if (!e->alive || e->hidden) continue;
        if (!can_hit_fly && sh_unit_is_flying_fast(b, e)) continue;

        bool in_area = (use_unit_range && src)
            ? enemy_in_unit_range_bits(b, src, e)
            : (sh_body_dist(e, cx, cy) <= radius + 1e-9);
        if (!in_area) continue;

        sh_apply_element(b, src_slot, eslot, elem, amount);
        applied++;
    }
    return applied;
}

double sh_kit_pull_toward(ShBattle *b, int32_t src_slot, int32_t dst_slot,
                          int32_t strength, double stop_radius) {
    if (!valid_slot(b, src_slot) || !valid_slot(b, dst_slot)) return 0.0;
    const ShUnit *src = &b->units[src_slot];
    ShDisplaceOpts opts;
    memset(&opts, 0, sizeof(opts));
    opts.mode = SH_DISPLACE_PULL;
    opts.strength = strength;
    opts.has_to = true;
    opts.to_x = src->x;
    opts.to_y = src->y;
    opts.has_center = true;
    opts.center_x = src->x;
    opts.center_y = src->y;
    opts.use_src_as_center = (src->side == SH_SIDE_ALLY);
    opts.has_stop_radius = true;
    opts.stop_radius = stop_radius > 0.0 ? stop_radius : SH_PULL_STOP_RADIUS;
    return sh_displace_unit(b, src_slot, dst_slot, &opts);
}

double sh_kit_push_away(ShBattle *b, int32_t src_slot, int32_t dst_slot,
                        int32_t strength, bool directional, bool effect) {
    if (!valid_slot(b, src_slot) || !valid_slot(b, dst_slot)) return 0.0;
    const ShUnit *src = &b->units[src_slot];
    ShDisplaceOpts opts;
    memset(&opts, 0, sizeof(opts));
    opts.mode = SH_DISPLACE_PUSH;
    opts.strength = strength;
    opts.has_from = true;
    opts.from_x = src->x;
    opts.from_y = src->y;
    opts.effect = effect;
    if (directional) {
        int32_t dr = 0, dc = 0;
        sh_dir_vec((ShDir)src->dir, &dr, &dc);
        opts.has_dir = true;
        opts.dir_x = (double)dc;
        opts.dir_y = (double)dr;
    }
    return sh_displace_unit(b, src_slot, dst_slot, &opts);
}

double sh_kit_multi_hit(ShBattle *b, int32_t src_slot, int32_t dst_slot,
                        int32_t hits, double amount_per_hit, ShDmgType dmg_type,
                        double mul, double def_ign_flat, double def_ign_pct,
                        double res_ign_flat, double res_ign_pct,
                        int32_t *out_landed) {
    if (out_landed) *out_landed = 0;
    if (!valid_slot(b, dst_slot) || hits <= 0 || !(amount_per_hit > 0.0)) return 0.0;

    double total = 0.0;
    int32_t landed = 0;
    for (int32_t i = 0; i < hits; i++) {
        if (!b->units[dst_slot].alive) break;
        total += sh_deal_damage(b, src_slot, dst_slot, amount_per_hit, dmg_type,
                                mul, def_ign_flat, def_ign_pct,
                                res_ign_flat, res_ign_pct, true);
        landed++;
    }
    if (out_landed) *out_landed = landed;
    return total;
}

double sh_kit_crit_roll(ShBattle *b, double crit_chance, double crit_mul) {
    if (!b || !(crit_chance > 0.0) || !isfinite(crit_chance)) return 1.0;
    if (!(crit_mul > 1.0) || !isfinite(crit_mul)) return 1.0;
    if (crit_chance >= 1.0) return crit_mul;
    return sh_rng_chance(&b->rng, crit_chance) ? crit_mul : 1.0;
}

int32_t sh_kit_cleanse_abnormal(ShBattle *b, int32_t unit_slot) {
    if (!valid_slot(b, unit_slot) || !b->buff_pool) return 0;
    ShUnit *u = &b->units[unit_slot];
    int32_t removed = 0;
    for (int32_t i = 0; i < u->buff_count; ) {
        const ShBuff *bf = &b->buff_pool[u->buff_ids[i]];
        if (is_abnormal_status((ShStatusId)bf->status)) {
            sh_unit_remove_buff_idx(b, u, i);
            removed++;
        } else {
            i++;
        }
    }
    return removed;
}

bool sh_kit_apply_protect(ShBattle *b, int32_t target_slot,
                          double value, double duration, int32_t source_slot) {
    if (!valid_slot(b, target_slot) || !(value > 0.0) || !(duration > 0.0)) return false;
    if (value > 0.99) value = 0.99;
    ShBuff bf;
    memset(&bf, 0, sizeof(bf));
    bf.key_hash = sh_key_hash("protect");
    bf.source_uid = source_slot;
    bf.duration = duration;
    bf.time_left = duration;
    bf.stacks = 1;
    bf.max_stacks = 1;
    bf.refresh = SH_REFRESH_REPLACE;
    bf.value = value;
    bf.mul_mask = (1u << SH_MUL_PHYS_TAKEN) | (1u << SH_MUL_ARTS_TAKEN);
    bf.mul_vals[SH_MUL_PHYS_TAKEN] = 1.0 - value;
    bf.mul_vals[SH_MUL_ARTS_TAKEN] = 1.0 - value;
    return sh_unit_apply_strongest(b, &b->units[target_slot], &bf);
}

static void hold_protect_on_fatal(ShBattle *b, ShHookCtx *ctx, void *user_ctx) {
    ShHoldProtect *hp = (ShHoldProtect *)user_ctx;
    if (!hp || !hp->active || !b || !ctx || ctx->prevented) return;
    int32_t uslot = ctx->unit_slot >= 0 ? ctx->unit_slot : ctx->target_slot;
    if (uslot != hp->unit_slot || !valid_slot(b, uslot)) return;

    ctx->prevented = true;
    hp->saves++;
    ShUnit *u = &b->units[uslot];
    if (u->hp < 1.0) u->hp = 1.0;
}

static void hold_protect_on_tick(ShBattle *b, ShHookCtx *ctx, void *user_ctx) {
    ShHoldProtect *hp = (ShHoldProtect *)user_ctx;
    if (!hp || !hp->active || !b || !valid_slot(b, hp->unit_slot)) return;
    double dt = (ctx && ctx->dt > 0.0) ? ctx->dt : b->dt;
    ShUnit *u = &b->units[hp->unit_slot];

    /* Native battle.c kill guard while undying hold is active */
    if (!u->alive && hp->time_left > 1e-9) {
        u->alive = true;
        u->deployed = true;
        u->removed = false;
        if (u->has_body) {
            u->has_body = false;
            if (b->down_op_count > 0) b->down_op_count--;
        }
        u->hp = 1.0;
        if (sh_grid_in_bounds(u->tile_r, u->tile_c)) {
            int32_t k = u->tile_r * SH_COLS + u->tile_c;
            if (b->occ[k] < 0) b->occ[k] = (int16_t)u->slot;
            b->block_zone_dirty = true;
            b->block_gen++;
        }
        hp->saves++;
    }

    hp->time_left -= dt;
    if (hp->time_left <= 1e-9) {
        hp->active = false;
        int32_t bi = sh_unit_find_buff(b, u, sh_key_hash("kit:hold_protect"));
        if (bi >= 0) sh_unit_remove_buff_idx(b, u, bi);
        bool do_retreat = hp->retreat_on_end;
        sh_kit_hold_protect_uninstall(hp);
        if (do_retreat && u->alive) {
            sh_battle_kill_unit(b, u->slot, -1);
        }
    }
}

bool sh_kit_hold_protect(ShBattle *b, ShHookBus *bus, ShHoldProtect *hp_state,
                         int32_t unit_slot, double duration, bool retreat_on_end) {
    if (!b || !bus || !hp_state || !valid_slot(b, unit_slot) || !(duration > 0.0)) return false;
    if (hp_state->installed) sh_kit_hold_protect_uninstall(hp_state);

    memset(hp_state, 0, sizeof(*hp_state));
    hp_state->active = true;
    hp_state->retreat_on_end = retreat_on_end;
    hp_state->unit_slot = unit_slot;
    hp_state->duration = duration;
    hp_state->time_left = duration;
    hp_state->battle = b;
    hp_state->bus = bus;

    ShBuff bf;
    memset(&bf, 0, sizeof(bf));
    bf.key_hash = sh_key_hash("kit:hold_protect");
    bf.source_uid = unit_slot;
    bf.duration = duration;
    bf.time_left = duration;
    bf.stacks = 1;
    bf.max_stacks = 1;
    bf.refresh = SH_REFRESH_REPLACE;
    bf.visible = true;
    sh_unit_add_buff(b, &b->units[unit_slot], &bf);

    hp_state->h_fatal = sh_hooks_on(bus, SH_HOOK_FATAL, hold_protect_on_fatal,
                                    hp_state, -80, unit_slot, false);
    hp_state->h_tick  = sh_hooks_on(bus, SH_HOOK_TICK, hold_protect_on_tick,
                                    hp_state, 20, unit_slot, false);
    hp_state->installed = true;
    return true;
}

void sh_kit_hold_protect_uninstall(ShHoldProtect *hp_state) {
    if (!hp_state || !hp_state->installed) return;
    if (hp_state->bus) {
        if (hp_state->h_fatal) sh_hooks_off(hp_state->bus, hp_state->h_fatal);
        if (hp_state->h_tick)  sh_hooks_off(hp_state->bus, hp_state->h_tick);
    }
    hp_state->h_fatal = 0;
    hp_state->h_tick = 0;
    hp_state->active = false;
    hp_state->installed = false;
}

/* =========================================================================
 * Part 3: Native Operator Kit Archetypes (28 Official Families)
 * ========================================================================= */

static double bb_or(const ShBlackboard *bb, const char *key, double fallback) {
    double v = fallback;
    if (bb && sh_bb_get_stat(bb, key, &v)) return v;
    return fallback;
}

static void native_emit_skill_hook(ShKitInstance *inst, ShHookEvent ev) {
    if (!inst || !inst->bus || !sh_hooks_has(inst->bus, ev)) return;
    ShHookCtx sctx;
    sh_hook_ctx_init(&sctx);
    sctx.unit_slot = inst->unit_slot;
    sctx.source_slot = inst->unit_slot;
    sh_hooks_emit(inst->bus, inst->battle, ev, &sctx);
}

static void native_skill_on_start(ShSkillRuntime *rt, ShBattle *b, ShUnit *u, void *user_data) {
    (void)rt;
    ShKitInstance *inst = (ShKitInstance *)user_data;
    if (!inst || !b || !u) return;
    inst->skill_casts++;

    const ShUnitStats *us = sh_unit_stats_fast(b, u);
    double atk = us->atk;
    ShAllyRange *ar = (u->ally_idx >= 0 && b->ally_ranges) ? &b->ally_ranges[u->ally_idx] : NULL;

    switch (inst->archetype) {
        case SH_KIT_ARCH_MULTI_HIT_BURST: {
            int32_t hits = (int32_t)floor(bb_or(&inst->bb, "times", 5.0));
            if (hits < 2) hits = 5;
            double scale = bb_or(&inst->bb, "atk_scale", 1.10);
            int32_t tgt = find_nearest_enemy_in_range(b, u, false);
            if (tgt >= 0) {
                int32_t landed = 0;
                sh_kit_multi_hit(b, u->slot, tgt, hits, atk * scale,
                                 ar ? (ShDmgType)ar->profile.dmg_type : SH_DMG_PHYS,
                                 1.0, 0.0, 0.0, 0.0, 0.0, &landed);
                inst->extra_hits += (uint32_t)landed;
            }
            break;
        }
        case SH_KIT_ARCH_TRUE_DMG_EXECUTOR: {
            if (ar && !inst->saved_profile_valid) {
                inst->saved_profile = ar->profile;
                inst->saved_profile_valid = true;
            }
            if (ar) ar->profile.dmg_type = SH_DMG_TRUE;
            double scale = bb_or(&inst->bb, "atk_scale", 1.8);
            sh_kit_aoe_damage(b, u->slot, u->x, u->y, 1.5, false,
                              atk * scale, SH_DMG_TRUE, true, false, 0, NULL);
            sh_kit_aoe_status(b, u->slot, u->x, u->y, 1.5, false, SH_STATUS_STUN, 2.0, 0.0, true, 0);
            break;
        }
        case SH_KIT_ARCH_GLOBAL_SNIPER: {
            double scale = bb_or(&inst->bb, "atk_scale", 2.2);
            int32_t tgt = find_nearest_enemy_in_range(b, u, true);
            if (tgt >= 0) {
                const ShUnit *e = &b->units[tgt];
                int32_t h = 0;
                sh_kit_aoe_damage(b, u->slot, e->x, e->y, 1.5, false,
                                  atk * scale, SH_DMG_PHYS, true, false, 0, &h);
                inst->extra_hits += (uint32_t)h;
            }
            break;
        }
        case SH_KIT_ARCH_GLOBAL_CASTER: {
            double scale = bb_or(&inst->bb, "atk_scale", 1.6);
            int32_t tgt = find_nearest_enemy_in_range(b, u, true);
            if (tgt >= 0) {
                const ShUnit *e = &b->units[tgt];
                sh_kit_aoe_damage(b, u->slot, e->x, e->y, 2.0, false,
                                  atk * scale, SH_DMG_ARTS, true, false, 4, NULL);
                sh_kit_aoe_status(b, u->slot, e->x, e->y, 2.0, false, SH_STATUS_SLUGGISH, 1.5, 0.0, true, 4);
            }
            break;
        }
        case SH_KIT_ARCH_ELEM_BURN: {
            double er = bb_or(&inst->bb, "ep_damage_ratio", 0.50);
            int32_t n = sh_kit_aoe_element(b, u->slot, u->x, u->y, 2.0, false,
                                           SH_ELEM_BURN, atk * er, true, 0);
            inst->elem_procs += (uint32_t)n;
            sh_kit_apply_protect(b, u->slot, 0.25, 10.0, u->slot);
            break;
        }
        case SH_KIT_ARCH_ELEM_NEURAL: {
            double er = bb_or(&inst->bb, "ep_damage_ratio", 0.45);
            int32_t n = sh_kit_aoe_element(b, u->slot, u->x, u->y, 2.0, true,
                                           SH_ELEM_NEURAL, atk * er, true, 0);
            inst->elem_procs += (uint32_t)n;
            sh_kit_aoe_status(b, u->slot, u->x, u->y, 2.0, true, SH_STATUS_COLD, 4.0, 0.0, true, 0);
            break;
        }
        case SH_KIT_ARCH_ELEM_NECROSIS: {
            double er = bb_or(&inst->bb, "ep_damage_ratio", 0.55);
            int32_t n = sh_kit_aoe_element(b, u->slot, u->x, u->y, 2.5, true,
                                           SH_ELEM_NECROSIS, atk * er, true, 0);
            inst->elem_procs += (uint32_t)n;
            break;
        }
        case SH_KIT_ARCH_ELEM_EROSION: {
            double er = bb_or(&inst->bb, "ep_damage_ratio", 0.40);
            int32_t n = sh_kit_aoe_element(b, u->slot, u->x, u->y, 2.0, true,
                                           SH_ELEM_EROSION, atk * er, true, 0);
            inst->elem_procs += (uint32_t)n;
            sh_kit_aoe_status(b, u->slot, u->x, u->y, 2.0, true, SH_STATUS_ARTS_FRAGILE, 6.0, 0.30, true, 0);
            break;
        }
        case SH_KIT_ARCH_TACTICIAN_WOLF: {
            if (u->player_idx >= 0 && u->player_idx < b->player_count) {
                double dp = bb_or(&inst->bb, "cost", 8.0);
                b->players[u->player_idx].dp += dp;
                if (b->players[u->player_idx].dp > b->cfg.dp_max) b->players[u->player_idx].dp = b->cfg.dp_max;
                inst->dp_generated += dp;
            }
            if (inst->tokens) {
                if (inst->spawned_token_slot >= 0 && sh_token_wolf_in_tactical(inst->tokens, inst->spawned_token_slot)) {
                    sh_token_wolf_return_now(inst->tokens, b, inst->spawned_token_slot);
                } else if (sh_token_count_active(inst->tokens, u->slot, SH_TOK_VIGIL_WOLF) == 0) {
                    int32_t tr = -1, tc = -1;
                    if (sh_kit_best_free_tile(b, u->tile_r, u->tile_c, false, true, false, 3, &tr, &tc)) {
                        ShTokenSpec sp;
                        sh_token_spec_from_official_id(&sp, "token_10028_vigil_wolf");
                        inst->spawned_token_slot = sh_token_spawn(inst->tokens, b, u->slot, u->player_idx, tr, tc, (ShDir)u->dir, &sp);
                        if (inst->spawned_token_slot >= 0) inst->tokens_spawned++;
                    }
                }
            }
            break;
        }
        case SH_KIT_ARCH_TACTICIAN_CLONE: {
            if (inst->tokens) {
                if (sh_token_count_active(inst->tokens, u->slot, SH_TOK_CLONE_COPY) == 0) {
                    int32_t tr = -1, tc = -1;
                    if (sh_kit_best_free_tile(b, u->tile_r, u->tile_c, false, true, false, 3, &tr, &tc)) {
                        ShTokenSpec sp;
                        sh_token_spec_from_official_id(&sp, "token_10030_mlyss_wtrman");
                        inst->spawned_token_slot = sh_token_spawn(inst->tokens, b, u->slot, u->player_idx, tr, tc, (ShDir)u->dir, &sp);
                        if (inst->spawned_token_slot >= 0) inst->tokens_spawned++;
                    }
                }
            }
            sh_kit_aoe_status(b, u->slot, u->x, u->y, 2.5, true, SH_STATUS_BIND, 3.0, 0.0, true, 0);
            break;
        }
        case SH_KIT_ARCH_SUMMONER_DRONE: {
            if (inst->tokens) {
                int32_t released = sh_token_release_docked(inst->tokens, b, u->slot, SH_TOK_HEAL_DRONE);
                if (released < 0) {
                    int32_t tr = -1, tc = -1;
                    if (sh_kit_best_free_tile(b, u->tile_r, u->tile_c, true, false, false, 3, &tr, &tc)) {
                        ShTokenSpec sp;
                        sh_token_spec_from_official_id(&sp, "token_10000_silent_healrb");
                        released = sh_token_spawn(inst->tokens, b, u->slot, u->player_idx, tr, tc, (ShDir)u->dir, &sp);
                    }
                }
                if (released >= 0) {
                    inst->spawned_token_slot = released;
                    inst->tokens_spawned++;
                }
            }
            break;
        }
        case SH_KIT_ARCH_SUMMONER_DOLL: {
            if (inst->tokens) {
                int32_t released = sh_token_release_docked(inst->tokens, b, u->slot, SH_TOK_SUMMON_RANGED);
                if (released < 0) {
                    int32_t tr = -1, tc = -1;
                    if (sh_kit_best_free_tile(b, u->tile_r, u->tile_c, true, false, false, 3, &tr, &tc)) {
                        ShTokenSpec sp;
                        sh_token_spec_from_official_id(&sp, "token_10006_vodfox_doll");
                        released = sh_token_spawn(inst->tokens, b, u->slot, u->player_idx, tr, tc, (ShDir)u->dir, &sp);
                    }
                }
                if (released >= 0) {
                    inst->spawned_token_slot = released;
                    inst->tokens_spawned++;
                }
            }
            break;
        }
        case SH_KIT_ARCH_SUMMONER_TRAP: {
            if (inst->tokens) {
                int32_t tr = -1, tc = -1;
                if (sh_kit_best_free_tile(b, u->tile_r, u->tile_c, false, true, false, 3, &tr, &tc)) {
                    ShTokenSpec sp;
                    sh_token_spec_from_official_id(&sp, "token_10031_swire2_gdtrap");
                    int32_t tslot = sh_token_spawn(inst->tokens, b, u->slot, u->player_idx, tr, tc, (ShDir)u->dir, &sp);
                    if (tslot >= 0) {
                        inst->spawned_token_slot = tslot;
                        inst->tokens_spawned++;
                    }
                }
            }
            break;
        }
        case SH_KIT_ARCH_SUMMONER_TURRET: {
            if (inst->tokens) {
                int32_t tr = -1, tc = -1;
                if (sh_kit_best_free_tile(b, u->tile_r, u->tile_c, true, false, false, 3, &tr, &tc)) {
                    ShTokenSpec sp;
                    sh_token_spec_init(&sp, SH_TOK_TURRET_SUMMON);
                    sp.owner_range = true;
                    sp.life_sec = 20.0;
                    int32_t tslot = sh_token_spawn(inst->tokens, b, u->slot, u->player_idx, tr, tc, (ShDir)u->dir, &sp);
                    if (tslot >= 0) {
                        inst->spawned_token_slot = tslot;
                        inst->tokens_spawned++;
                    }
                }
            }
            break;
        }
        case SH_KIT_ARCH_SHIFTER_PUSH: {
            int32_t force = sh_js_round_i32(bb_or(&inst->bb, "force", 2.0));
            double scale = bb_or(&inst->bb, "atk_scale", 1.8);
            for (int32_t i = 0; i < b->enemy_count; i++) {
                int32_t eslot = b->enemy_slots[i];
                ShUnit *e = &b->units[eslot];
                if (!e->alive || e->hidden || !enemy_in_unit_range_bits(b, u, e)) continue;
                sh_deal_damage(b, u->slot, eslot, atk * scale, SH_DMG_PHYS, 1.0, 0.0, 0.0, 0.0, 0.0, true);
                if (e->alive) sh_kit_push_away(b, u->slot, eslot, force, true, false);
            }
            break;
        }
        case SH_KIT_ARCH_SHIFTER_PULL: {
            int32_t force = sh_js_round_i32(bb_or(&inst->bb, "force", 2.0));
            double scale = bb_or(&inst->bb, "atk_scale", 1.8);
            for (int32_t i = 0; i < b->enemy_count; i++) {
                int32_t eslot = b->enemy_slots[i];
                ShUnit *e = &b->units[eslot];
                if (!e->alive || e->hidden || !enemy_in_unit_range_bits(b, u, e)) continue;
                sh_deal_damage(b, u->slot, eslot, atk * scale, SH_DMG_ARTS, 1.0, 0.0, 0.0, 0.0, 0.0, true);
                if (e->alive) sh_kit_pull_toward(b, u->slot, eslot, force, SH_PULL_STOP_RADIUS);
            }
            break;
        }
        case SH_KIT_ARCH_CRIT_SNIPER: {
            double prob = bb_or(&inst->bb, "prob", 0.50);
            double cmul = bb_or(&inst->bb, "atk_scale", 1.80);
            int32_t tgt = find_nearest_enemy_in_range(b, u, false);
            if (tgt >= 0) {
                double m = sh_kit_crit_roll(b, prob, cmul);
                if (m > 1.0) inst->crit_procs++;
                sh_deal_damage(b, u->slot, tgt, atk * m, SH_DMG_PHYS, 1.0, 0.0, 0.20, 0.0, 0.0, true);
            }
            break;
        }
        case SH_KIT_ARCH_FRAGILE_DEBUFFER: {
            double frag = bb_or(&inst->bb, "fragile", 0.40);
            sh_kit_aoe_status(b, u->slot, u->x, u->y, 2.5, true, SH_STATUS_FRAGILE, 6.0, frag, true, 0);
            sh_kit_aoe_status(b, u->slot, u->x, u->y, 2.5, true, SH_STATUS_SLUGGISH, 6.0, 0.0, true, 0);
            break;
        }
        case SH_KIT_ARCH_SHIELD_OVERHEAL: {
            double hscale = bb_or(&inst->bb, "heal_scale", 1.5);
            sh_kit_aoe_heal(b, u->slot, u->x, u->y, 2.5, true, atk * hscale, true, 12.0, false, 0, NULL);
            for (int32_t i = 0; i < b->ally_count; i++) {
                int32_t aslot = b->ally_slots[i];
                if (unit_live(b, aslot) && b->units[aslot].player_idx == u->player_idx) {
                    sh_heal_element(b, aslot, SH_ELEM_COUNT, atk * 0.5);
                }
            }
            break;
        }
        case SH_KIT_ARCH_CLEANSE_MEDIC: {
            double hscale = bb_or(&inst->bb, "heal_scale", 1.4);
            for (int32_t i = 0; i < b->ally_count; i++) {
                int32_t aslot = b->ally_slots[i];
                ShUnit *a = &b->units[aslot];
                if (!a->alive || !a->deployed || a->player_idx != u->player_idx) continue;
                int32_t cl = sh_kit_cleanse_abnormal(b, aslot);
                inst->cleanses += (uint32_t)cl;
                sh_unit_apply_status(b, a, SH_STATUS_RESIST, 8.0, 0.5, u->slot);
                sh_heal_unit(b, u->slot, aslot, atk * hscale, false);
            }
            break;
        }
        case SH_KIT_ARCH_AURA_BARD: {
            double inspire = bb_or(&inst->bb, "atk", 0.55);
            for (int32_t i = 0; i < b->ally_count; i++) {
                int32_t aslot = b->ally_slots[i];
                ShUnit *a = &b->units[aslot];
                if (!a->alive || !a->deployed || aslot == u->slot || a->player_idx != u->player_idx) continue;
                if (sh_hypot_fast(a->x - u->x, a->y - u->y) <= 2.5 + 1e-9) {
                    ShBuff ib;
                    memset(&ib, 0, sizeof(ib));
                    ib.key_hash = sh_key_hash("inspire:bard");
                    ib.source_uid = u->slot;
                    ib.duration = 6.0;
                    ib.time_left = 6.0;
                    ib.stacks = 1;
                    ib.max_stacks = 1;
                    ib.refresh = SH_REFRESH_REPLACE;
                    ib.add_mask = (1u << SH_ADD_ATK_FLAT);
                    ib.add_vals[SH_ADD_ATK_FLAT] = atk * inspire;
                    sh_unit_add_buff(b, a, &ib);
                }
            }
            sh_kit_aoe_damage(b, u->slot, u->x, u->y, 2.5, false, atk * 0.70, SH_DMG_TRUE, true, false, 0, NULL);
            break;
        }
        case SH_KIT_ARCH_DP_VANGUARD: {
            double dp = bb_or(&inst->bb, "cost", 12.0);
            if (u->player_idx >= 0 && u->player_idx < b->player_count) {
                b->players[u->player_idx].dp += dp;
                if (b->players[u->player_idx].dp > b->cfg.dp_max) b->players[u->player_idx].dp = b->cfg.dp_max;
                inst->dp_generated += dp;
            }
            sh_kit_aoe_damage(b, u->slot, u->x, u->y, 2.0, false, atk * 1.7, SH_DMG_ARTS, true, false, 0, NULL);
            sh_kit_aoe_status(b, u->slot, u->x, u->y, 2.0, false, SH_STATUS_STUN, 3.0, 0.0, true, 0);
            sh_kit_aoe_status(b, u->slot, u->x, u->y, 2.5, false, SH_STATUS_REVEAL, 5.0, 0.0, true, 0);
            break;
        }
        case SH_KIT_ARCH_UNDYING_JUGGERNAUT: {
            double hold_dur = bb_or(&inst->bb, "duration", 8.0);
            sh_kit_hold_protect(b, inst->bus, &inst->hold_protect, u->slot, hold_dur, false);
            if (ar) ar->profile.max_targets = 3;
            break;
        }
        case SH_KIT_ARCH_SHIELD_JUGGERNAUT: {
            ShBuff sb;
            memset(&sb, 0, sizeof(sb));
            sb.key_hash = sh_key_hash("kit:jugg_shield");
            sb.source_uid = u->slot;
            sb.duration = 15.0;
            sb.time_left = 15.0;
            sb.stacks = 1;
            sb.max_stacks = 1;
            sb.refresh = SH_REFRESH_REPLACE;
            sb.shield_hits = 2;
            sb.visible = true;
            sh_unit_add_buff(b, u, &sb);
            sh_kit_aoe_damage(b, u->slot, u->x, u->y, 1.8, false, atk * 2.0, SH_DMG_PHYS, false, true, 0, NULL);
            sh_kit_aoe_status(b, u->slot, u->x, u->y, 1.8, false, SH_STATUS_STUN, 2.5, 0.0, false, 0);
            break;
        }
        case SH_KIT_ARCH_TRUE_SILVER_SLASH: {
            if (ar && !inst->saved_profile_valid) {
                inst->saved_profile = ar->profile;
                inst->saved_profile_valid = true;
            }
            if (ar) ar->profile.max_targets = 6;
            sh_kit_aoe_status(b, u->slot, u->x, u->y, 3.5, false, SH_STATUS_REVEAL, 10.0, 0.0, true, 0);
            sh_kit_aoe_damage(b, u->slot, u->x, u->y, 3.5, false, atk * 2.0, SH_DMG_PHYS, true, false, 6, NULL);
            break;
        }
        case SH_KIT_ARCH_FAST_REDEPLOY_EXEC: {
            sh_kit_aoe_damage(b, u->slot, u->x, u->y, 1.8, false, atk * 2.4, SH_DMG_ARTS, true, false, 0, NULL);
            sh_kit_aoe_status(b, u->slot, u->x, u->y, 1.8, false, SH_STATUS_STUN, 2.0, 0.0, true, 0);
            break;
        }
        case SH_KIT_ARCH_BIND_ARTS_FIGHTER: {
            sh_kit_aoe_status(b, u->slot, u->x, u->y, 2.0, true, SH_STATUS_BIND, 3.0, 0.0, true, 3);
            sh_kit_aoe_damage(b, u->slot, u->x, u->y, 2.0, true, atk * 1.5, SH_DMG_ARTS, true, false, 3, NULL);
            break;
        }
        case SH_KIT_ARCH_FORTRESS_ARTILLERY: {
            int32_t tgt = find_nearest_enemy_in_range(b, u, false);
            double tx = (tgt >= 0) ? b->units[tgt].x : u->x;
            double ty = (tgt >= 0) ? b->units[tgt].y : u->y;
            sh_kit_aoe_damage(b, u->slot, tx, ty, 1.8, false, atk * 2.2, SH_DMG_PHYS, false, true, 0, NULL);
            sh_kit_aoe_status(b, u->slot, tx, ty, 1.8, false, SH_STATUS_SLOW, 3.0, 0.4, false, 0);
            break;
        }
        default:
            break;
    }

    native_emit_skill_hook(inst, SH_HOOK_SKILL_START);
}

static void native_skill_on_end(ShSkillRuntime *rt, ShBattle *b, ShUnit *u,
                                ShSkillEndReason reason, void *user_data) {
    (void)rt;
    (void)reason;
    ShKitInstance *inst = (ShKitInstance *)user_data;
    if (!inst || !b || !u) return;
    if (inst->saved_profile_valid && u->ally_idx >= 0 && b->ally_ranges) {
        b->ally_ranges[u->ally_idx].profile = inst->saved_profile;
        inst->saved_profile_valid = false;
    }
    native_emit_skill_hook(inst, SH_HOOK_SKILL_END);
}

static void native_on_tick(ShBattle *b, ShHookCtx *ctx, void *user_ctx) {
    ShKitInstance *inst = (ShKitInstance *)user_ctx;
    if (!inst || !b || b->finished || !valid_slot(b, inst->unit_slot)) return;
    ShUnit *u = &b->units[inst->unit_slot];
    if (!u->alive || !u->deployed) return;

    double dt = (ctx && ctx->dt > 0.0) ? ctx->dt : b->dt;

    /* Deploy-triggered burst for Fast Redeploy Executor */
    if (inst->archetype == SH_KIT_ARCH_FAST_REDEPLOY_EXEC && u->deploy_seq != inst->last_deploy_seq) {
        inst->last_deploy_seq = u->deploy_seq;
        double atk = sh_unit_stats_fast(b, u)->atk;
        sh_kit_aoe_damage(b, u->slot, u->x, u->y, 1.8, false, atk * 1.5, SH_DMG_ARTS, true, false, 0, NULL);
        sh_kit_aoe_status(b, u->slot, u->x, u->y, 1.8, false, SH_STATUS_STUN, 1.5, 0.0, true, 0);
    }

    /* Periodic bard regen aura */
    if (inst->archetype == SH_KIT_ARCH_AURA_BARD) {
        inst->aura_acc += dt;
        if (inst->aura_acc + 1e-9 >= 0.5) {
            inst->aura_acc -= 0.5;
            double h = sh_unit_stats_fast(b, u)->atk * 0.10;
            sh_kit_aoe_heal(b, u->slot, u->x, u->y, 2.0, false, h, false, 0.0, true, 0, NULL);
        }
    }

    /* Native attack tracking */
    if (u->stat_attacks > inst->last_stat_attacks) {
        int32_t da = u->stat_attacks - inst->last_stat_attacks;
        inst->last_stat_attacks = u->stat_attacks;
        for (int32_t k = 0; k < da && u->alive; k++) {
            sh_skill_rt_on_attack(&inst->skill_rt, b, u);
        }
    }

    /* Tick skill runtime & auto-cast when ready */
    sh_skill_rt_tick(&inst->skill_rt, b, u, dt);
    if (!inst->skill_rt.active) {
        bool is_global = (inst->archetype == SH_KIT_ARCH_GLOBAL_SNIPER ||
                          inst->archetype == SH_KIT_ARCH_GLOBAL_CASTER);
        bool is_medic = (inst->archetype == SH_KIT_ARCH_SHIELD_OVERHEAL ||
                         inst->archetype == SH_KIT_ARCH_CLEANSE_MEDIC ||
                         inst->archetype == SH_KIT_ARCH_SUMMONER_DRONE);
        bool has_tgt = false;
        if (inst->archetype == SH_KIT_ARCH_DP_VANGUARD ||
            inst->archetype == SH_KIT_ARCH_AURA_BARD ||
            inst->archetype == SH_KIT_ARCH_TACTICIAN_WOLF ||
            inst->archetype == SH_KIT_ARCH_TACTICIAN_CLONE ||
            inst->archetype == SH_KIT_ARCH_SUMMONER_DOLL ||
            inst->archetype == SH_KIT_ARCH_SUMMONER_TRAP ||
            inst->archetype == SH_KIT_ARCH_SUMMONER_TURRET) {
            has_tgt = true;
        } else if (is_medic) {
            has_tgt = has_any_injured_ally(b, u, 2.5, false) || b->enemy_count > 0;
        } else {
            has_tgt = (find_nearest_enemy_in_range(b, u, is_global) >= 0);
        }
        bool ally_low = has_any_injured_ally(b, u, 2.5, false);
        if (sh_skill_rt_can_cast(&inst->skill_rt, b, u, has_tgt, ally_low)) {
            sh_skill_rt_cast(&inst->skill_rt, b, u);
        }
    }
}

static void native_on_summon_kill(ShBattle *b, ShHookCtx *ctx, void *user_ctx) {
    ShKitInstance *inst = (ShKitInstance *)user_ctx;
    if (!inst || !b || !ctx || ctx->credit_slot != inst->unit_slot) return;
    if (!valid_slot(b, inst->unit_slot)) return;
    ShUnit *u = &b->units[inst->unit_slot];
    if (!u->alive) return;

    /* Summon kill stacking buff (e.g. Dusk 化境 +ATK per summon kill) */
    inst->stacks++;
    if (inst->stacks > 15) inst->stacks = 15;
    ShBuff sb;
    memset(&sb, 0, sizeof(sb));
    sb.key_hash = sh_key_hash("kit:summon_kill_stack");
    sb.source_uid = u->slot;
    sb.duration = INFINITY;
    sb.time_left = INFINITY;
    sb.stacks = 1;
    sb.max_stacks = 1;
    sb.refresh = SH_REFRESH_REPLACE;
    sb.persist = true;
    sb.add_mask = (1u << SH_ADD_ATK_PCT);
    sb.add_vals[SH_ADD_ATK_PCT] = 0.04 * (double)inst->stacks;
    sh_unit_add_buff(b, u, &sb);
}

static bool install_native_archetype(ShKitInstance *inst, ShBattle *b, ShHookBus *bus,
                                     ShTokenManager *tokens, int32_t unit_slot,
                                     const ShBlackboard *bb, ShKitArchetypeId arch) {
    if (!inst || !b || !bus || !valid_slot(b, unit_slot)) return false;

    inst->source = SH_KIT_SRC_NATIVE;
    inst->archetype = arch;
    inst->battle = b;
    inst->bus = bus;
    inst->tokens = tokens;
    inst->unit_slot = unit_slot;
    inst->spawned_token_slot = -1;
    if (bb) inst->bb = *bb;
    else sh_bb_init(&inst->bb);

    double sp_cost = bb_or(&inst->bb, "sp_cost", 10.0);
    double init_sp = bb_or(&inst->bb, "init_sp", 5.0);
    double dur = bb_or(&inst->bb, "duration", 8.0);

    ShSkillKind sk_kind = (dur > 0.0) ? SH_SK_DURATION : SH_SK_INSTANT;
    if (arch == SH_KIT_ARCH_DP_VANGUARD || arch == SH_KIT_ARCH_SHIFTER_PUSH ||
        arch == SH_KIT_ARCH_SHIFTER_PULL || arch == SH_KIT_ARCH_FAST_REDEPLOY_EXEC ||
        arch == SH_KIT_ARCH_SUMMONER_DRONE || arch == SH_KIT_ARCH_SUMMONER_DOLL ||
        arch == SH_KIT_ARCH_SUMMONER_TRAP) {
        sk_kind = SH_SK_INSTANT;
        dur = 0.0;
    }

    ShSkillTrigger trig = SH_TRIG_DEFAULT;
    if (arch == SH_KIT_ARCH_DP_VANGUARD || arch == SH_KIT_ARCH_TACTICIAN_WOLF ||
        arch == SH_KIT_ARCH_TACTICIAN_CLONE || arch == SH_KIT_ARCH_AURA_BARD) {
        trig = SH_TRIG_SP_FULL;
    }

    sh_skill_rt_init(&inst->skill_rt, sk_kind, trig, SH_SP_TIME, sp_cost, init_sp, dur, 0, 1);
    inst->skill_rt.on_start = native_skill_on_start;
    inst->skill_rt.on_end = native_skill_on_end;
    inst->skill_rt.user_data = inst;

    /* Attach skill ATK% / ASPD buff if present in blackboard or archetype default */
    double atk_pct = bb_or(&inst->bb, "atk", 0.0);
    if (atk_pct == 0.0 && sk_kind == SH_SK_DURATION) {
        if (arch == SH_KIT_ARCH_UNDYING_JUGGERNAUT) atk_pct = 2.0;
        else if (arch == SH_KIT_ARCH_TRUE_SILVER_SLASH) atk_pct = 1.5;
        else if (arch == SH_KIT_ARCH_TRUE_DMG_EXECUTOR) atk_pct = 1.0;
    }
    if (atk_pct != 0.0 && sk_kind == SH_SK_DURATION) {
        memset(&inst->skill_rt.skill_buff, 0, sizeof(inst->skill_rt.skill_buff));
        inst->skill_rt.skill_buff.duration = INFINITY;
        inst->skill_rt.skill_buff.stacks = 1;
        inst->skill_rt.skill_buff.max_stacks = 1;
        inst->skill_rt.skill_buff.refresh = SH_REFRESH_REPLACE;
        inst->skill_rt.skill_buff.add_mask = (1u << SH_ADD_ATK_PCT);
        inst->skill_rt.skill_buff.add_vals[SH_ADD_ATK_PCT] = atk_pct;
        inst->skill_rt.has_skill_buff = true;
    }

    inst->h_tick = sh_hooks_on(bus, SH_HOOK_TICK, native_on_tick, inst, 0, unit_slot, false);
    inst->h_summon_kill = sh_hooks_on(bus, SH_HOOK_SUMMON_KILL, native_on_summon_kill, inst, 0, unit_slot, false);
    inst->installed = true;
    return true;
}

#define DEFINE_ARCH_INSTALLER(FN_NAME, ARCH_ENUM) \
    static bool FN_NAME(ShKitInstance *inst, ShBattle *b, ShHookBus *bus, \
                        ShTokenManager *tokens, int32_t unit_slot, const ShBlackboard *bb) { \
        return install_native_archetype(inst, b, bus, tokens, unit_slot, bb, ARCH_ENUM); \
    }

DEFINE_ARCH_INSTALLER(kit_install_multi_hit_burst,    SH_KIT_ARCH_MULTI_HIT_BURST)
DEFINE_ARCH_INSTALLER(kit_install_true_dmg_executor,  SH_KIT_ARCH_TRUE_DMG_EXECUTOR)
DEFINE_ARCH_INSTALLER(kit_install_global_sniper,      SH_KIT_ARCH_GLOBAL_SNIPER)
DEFINE_ARCH_INSTALLER(kit_install_global_caster,      SH_KIT_ARCH_GLOBAL_CASTER)
DEFINE_ARCH_INSTALLER(kit_install_elem_burn,          SH_KIT_ARCH_ELEM_BURN)
DEFINE_ARCH_INSTALLER(kit_install_elem_neural,        SH_KIT_ARCH_ELEM_NEURAL)
DEFINE_ARCH_INSTALLER(kit_install_elem_necrosis,      SH_KIT_ARCH_ELEM_NECROSIS)
DEFINE_ARCH_INSTALLER(kit_install_elem_erosion,       SH_KIT_ARCH_ELEM_EROSION)
DEFINE_ARCH_INSTALLER(kit_install_tactician_wolf,     SH_KIT_ARCH_TACTICIAN_WOLF)
DEFINE_ARCH_INSTALLER(kit_install_tactician_clone,    SH_KIT_ARCH_TACTICIAN_CLONE)
DEFINE_ARCH_INSTALLER(kit_install_summoner_drone,     SH_KIT_ARCH_SUMMONER_DRONE)
DEFINE_ARCH_INSTALLER(kit_install_summoner_doll,      SH_KIT_ARCH_SUMMONER_DOLL)
DEFINE_ARCH_INSTALLER(kit_install_summoner_trap,      SH_KIT_ARCH_SUMMONER_TRAP)
DEFINE_ARCH_INSTALLER(kit_install_summoner_turret,    SH_KIT_ARCH_SUMMONER_TURRET)
DEFINE_ARCH_INSTALLER(kit_install_shifter_push,       SH_KIT_ARCH_SHIFTER_PUSH)
DEFINE_ARCH_INSTALLER(kit_install_shifter_pull,       SH_KIT_ARCH_SHIFTER_PULL)
DEFINE_ARCH_INSTALLER(kit_install_crit_sniper,        SH_KIT_ARCH_CRIT_SNIPER)
DEFINE_ARCH_INSTALLER(kit_install_fragile_debuffer,   SH_KIT_ARCH_FRAGILE_DEBUFFER)
DEFINE_ARCH_INSTALLER(kit_install_shield_overheal,    SH_KIT_ARCH_SHIELD_OVERHEAL)
DEFINE_ARCH_INSTALLER(kit_install_cleanse_medic,      SH_KIT_ARCH_CLEANSE_MEDIC)
DEFINE_ARCH_INSTALLER(kit_install_aura_bard,          SH_KIT_ARCH_AURA_BARD)
DEFINE_ARCH_INSTALLER(kit_install_dp_vanguard,        SH_KIT_ARCH_DP_VANGUARD)
DEFINE_ARCH_INSTALLER(kit_install_undying_juggernaut, SH_KIT_ARCH_UNDYING_JUGGERNAUT)
DEFINE_ARCH_INSTALLER(kit_install_shield_juggernaut,  SH_KIT_ARCH_SHIELD_JUGGERNAUT)
DEFINE_ARCH_INSTALLER(kit_install_true_silver_slash,  SH_KIT_ARCH_TRUE_SILVER_SLASH)
DEFINE_ARCH_INSTALLER(kit_install_fast_redeploy_exec, SH_KIT_ARCH_FAST_REDEPLOY_EXEC)
DEFINE_ARCH_INSTALLER(kit_install_bind_arts_fighter,  SH_KIT_ARCH_BIND_ARTS_FIGHTER)
DEFINE_ARCH_INSTALLER(kit_install_fortress_artillery, SH_KIT_ARCH_FORTRESS_ARTILLERY)

/* =========================================================================
 * O(1) FNV-1a Kit Registry
 * ========================================================================= */

void sh_kit_registry_init(ShKitRegistry *reg) {
    if (!reg) return;
    memset(reg, 0, sizeof(*reg));
}

bool sh_kit_registry_register(ShKitRegistry *reg, const char *key,
                              ShKitArchetypeId archetype, ShKitInstallFn fn) {
    if (!reg || !key || key[0] == '\0' || !fn) return false;
    char norm[SH_KIT_KEY_MAX];
    normalize_kit_key(key, norm, sizeof(norm));
    if (norm[0] == '\0') return false;

    uint32_t h = sh_key_hash(norm);
    uint32_t mask = (uint32_t)(SH_KIT_REG_CAP - 1);
    uint32_t idx = h & mask;

    for (uint32_t probe = 0; probe < SH_KIT_REG_CAP; probe++) {
        ShKitRegEntry *e = &reg->entries[idx];
        if (!e->occupied) {
            e->occupied = true;
            e->hash = h;
            size_t len = strlen(norm);
            memcpy(e->key, norm, len + 1);
            e->archetype = archetype;
            e->install_fn = fn;
            reg->count++;
            return true;
        }
        if (e->hash == h && strcmp(e->key, norm) == 0) {
            e->archetype = archetype;
            e->install_fn = fn;
            return true;
        }
        idx = (idx + 1u) & mask;
    }
    return false;
}

static const ShKitRegEntry *lookup_single_key(const ShKitRegistry *reg, const char *key) {
    if (!reg || !key || key[0] == '\0') return NULL;
    char norm[SH_KIT_KEY_MAX];
    normalize_kit_key(key, norm, sizeof(norm));
    if (norm[0] == '\0') return NULL;

    uint32_t h = sh_key_hash(norm);
    uint32_t mask = (uint32_t)(SH_KIT_REG_CAP - 1);
    uint32_t idx = h & mask;

    for (uint32_t probe = 0; probe < SH_KIT_REG_CAP; probe++) {
        const ShKitRegEntry *e = &reg->entries[idx];
        if (!e->occupied) return NULL;
        if (e->hash == h && strcmp(e->key, norm) == 0) return e;
        idx = (idx + 1u) & mask;
    }
    return NULL;
}

const ShKitRegEntry *sh_kit_registry_lookup(const ShKitRegistry *reg,
                                            const char *chess_id,
                                            const char *char_id) {
    if (!reg) return NULL;
    const ShKitRegEntry *e = lookup_single_key(reg, chess_id);
    if (e) return e;
    return lookup_single_key(reg, char_id);
}

void sh_kit_registry_init_official(ShKitRegistry *reg) {
    if (!reg) return;
    sh_kit_registry_init(reg);

    typedef struct KitBinding {
        const char *chess_id;
        const char *char_id;
        ShKitArchetypeId arch;
        ShKitInstallFn fn;
    } KitBinding;

    static const KitBinding k_bindings[] = {
        /* 1. Multi-hit bursts */
        { "chess_char_3_01", "char_103_angel",   SH_KIT_ARCH_MULTI_HIT_BURST,    kit_install_multi_hit_burst },
        { "chess_char_6_19", "char_4116_blkkgt", SH_KIT_ARCH_MULTI_HIT_BURST,    kit_install_multi_hit_burst },
        { "chess_char_4_06", "char_1021_kroos2", SH_KIT_ARCH_MULTI_HIT_BURST,    kit_install_multi_hit_burst },
        /* 2. True-damage executors */
        { "chess_char_6_07", "char_1019_siege2", SH_KIT_ARCH_TRUE_DMG_EXECUTOR,  kit_install_true_dmg_executor },
        { "chess_char_6_17", "char_1014_nearl2", SH_KIT_ARCH_TRUE_DMG_EXECUTOR,  kit_install_true_dmg_executor },
        { NULL,              "char_003_kalts",   SH_KIT_ARCH_TRUE_DMG_EXECUTOR,  kit_install_true_dmg_executor },
        /* 3. Global snipers */
        { "chess_char_6_01", "char_4193_lemuen", SH_KIT_ARCH_GLOBAL_SNIPER,      kit_install_global_sniper },
        { "chess_char_4_20", "char_430_fartth",  SH_KIT_ARCH_GLOBAL_SNIPER,      kit_install_global_sniper },
        { NULL,              "char_377_gdglow",  SH_KIT_ARCH_GLOBAL_SNIPER,      kit_install_global_sniper },
        /* 4. Global casters */
        { "chess_char_6_05", "char_472_pasngr",  SH_KIT_ARCH_GLOBAL_CASTER,      kit_install_global_caster },
        { "chess_char_6_18", "char_1038_whitw2", SH_KIT_ARCH_GLOBAL_CASTER,      kit_install_global_caster },
        /* 5. Elemental Burn specialists */
        { "chess_char_6_03", "char_2026_yu",     SH_KIT_ARCH_ELEM_BURN,          kit_install_elem_burn },
        { "chess_char_5_03", "char_1040_blaze2", SH_KIT_ARCH_ELEM_BURN,          kit_install_elem_burn },
        /* 6. Elemental Neural specialists */
        { "chess_char_6_02", "char_1046_sbell2", SH_KIT_ARCH_ELEM_NEURAL,        kit_install_elem_neural },
        { "chess_char_1_15", "char_616_pithst",  SH_KIT_ARCH_ELEM_NEURAL,        kit_install_elem_neural },
        /* 7. Elemental Necrosis/Apoptosis specialists */
        { "chess_char_6_09", "char_245_cello",   SH_KIT_ARCH_ELEM_NECROSIS,      kit_install_elem_necrosis },
        { "chess_char_6_10", "char_4146_nymph",  SH_KIT_ARCH_ELEM_NECROSIS,      kit_install_elem_necrosis },
        { "chess_char_5_22", NULL,               SH_KIT_ARCH_ELEM_NECROSIS,      kit_install_elem_necrosis },
        /* 8. Elemental Erosion specialists */
        { "chess_char_6_08", "char_1020_reed2",  SH_KIT_ARCH_ELEM_EROSION,       kit_install_elem_erosion },
        { "chess_char_5_15", "char_1039_thorn2", SH_KIT_ARCH_ELEM_EROSION,       kit_install_elem_erosion },
        /* 9. Tactician Wolf Pack */
        { "chess_char_3_19", "char_427_vigil",   SH_KIT_ARCH_TACTICIAN_WOLF,     kit_install_tactician_wolf },
        /* 10. Tactician Clone Copy */
        { "chess_char_6_11", "char_249_mlyss",   SH_KIT_ARCH_TACTICIAN_CLONE,    kit_install_tactician_clone },
        /* 11. Summoner Heal Drone */
        { "chess_char_2_02", "char_108_silent",  SH_KIT_ARCH_SUMMONER_DRONE,     kit_install_summoner_drone },
        /* 12. Summoner Doll / Dragon */
        { "chess_char_3_15", "char_254_vodfox",  SH_KIT_ARCH_SUMMONER_DOLL,      kit_install_summoner_doll },
        { "chess_char_5_12", "char_2015_dusk",   SH_KIT_ARCH_SUMMONER_DOLL,      kit_install_summoner_doll },
        /* 13. Summoner Mine Trap */
        { "chess_char_3_04", "char_1033_swire2", SH_KIT_ARCH_SUMMONER_TRAP,      kit_install_summoner_trap },
        { NULL,              "char_4048_doroth", SH_KIT_ARCH_SUMMONER_TRAP,      kit_install_summoner_trap },
        /* 14. Summoner Turret / Gear */
        { "chess_char_6_12", "char_391_rosmon",  SH_KIT_ARCH_SUMMONER_TURRET,    kit_install_summoner_turret },
        { "chess_char_4_11", "char_4162_cathy",  SH_KIT_ARCH_SUMMONER_TURRET,    kit_install_summoner_turret },
        /* 15. Push Shifters */
        { "chess_char_3_07", "char_4036_forcer", SH_KIT_ARCH_SHIFTER_PUSH,       kit_install_shifter_push },
        { NULL,              "char_400_weedy",   SH_KIT_ARCH_SHIFTER_PUSH,       kit_install_shifter_push },
        /* 16. Pull Shifters */
        { "chess_char_4_12", "char_474_glady",   SH_KIT_ARCH_SHIFTER_PULL,       kit_install_shifter_pull },
        { "chess_char_2_03", "char_173_slchan",  SH_KIT_ARCH_SHIFTER_PULL,       kit_install_shifter_pull },
        /* 17. Crit Snipers */
        { "chess_char_1_07", "char_145_prove",   SH_KIT_ARCH_CRIT_SNIPER,        kit_install_crit_sniper },
        { "chess_char_6_13", "char_1041_angel2", SH_KIT_ARCH_CRIT_SNIPER,        kit_install_crit_sniper },
        { NULL,              "char_340_shwaz",   SH_KIT_ARCH_CRIT_SNIPER,        kit_install_crit_sniper },
        /* 18. Fragile Debuffers */
        { "chess_char_5_10", "char_358_lisa",    SH_KIT_ARCH_FRAGILE_DEBUFFER,   kit_install_fragile_debuffer },
        { "chess_char_4_13", "char_206_gnosis",  SH_KIT_ARCH_FRAGILE_DEBUFFER,   kit_install_fragile_debuffer },
        { "chess_char_6_16", "char_1047_halo2",  SH_KIT_ARCH_FRAGILE_DEBUFFER,   kit_install_fragile_debuffer },
        /* 19. Shield / Overheal Medics */
        { "chess_char_6_20", "char_1016_agoat2", SH_KIT_ARCH_SHIELD_OVERHEAL,    kit_install_shield_overheal },
        { "chess_char_5_11", "char_202_demkni",  SH_KIT_ARCH_SHIELD_OVERHEAL,    kit_install_shield_overheal },
        { "chess_char_5_16", "char_128_plosis",  SH_KIT_ARCH_SHIELD_OVERHEAL,    kit_install_shield_overheal },
        /* 20. Cleanse Medics */
        { "chess_char_6_14", "char_4042_lumen",  SH_KIT_ARCH_CLEANSE_MEDIC,      kit_install_cleanse_medic },
        { NULL,              "char_613_acmedc",  SH_KIT_ARCH_CLEANSE_MEDIC,      kit_install_cleanse_medic },
        /* 21. Aura Bards & Buffers */
        { "chess_char_6_04", "char_1012_skadi2", SH_KIT_ARCH_AURA_BARD,          kit_install_aura_bard },
        { "chess_char_5_09", "char_4134_cetsyr", SH_KIT_ARCH_AURA_BARD,          kit_install_aura_bard },
        { "chess_char_5_04", "char_171_bldsk",   SH_KIT_ARCH_AURA_BARD,          kit_install_aura_bard },
        /* 22. DP-Generating Vanguards */
        { "chess_char_1_08", "char_102_texas",   SH_KIT_ARCH_DP_VANGUARD,        kit_install_dp_vanguard },
        { "chess_char_4_04", "char_4087_ines",   SH_KIT_ARCH_DP_VANGUARD,        kit_install_dp_vanguard },
        { "chess_char_4_07", "char_222_bpipe",   SH_KIT_ARCH_DP_VANGUARD,        kit_install_dp_vanguard },
        /* 23. Undying Juggernauts */
        { "chess_char_5_07", "char_350_surtr",   SH_KIT_ARCH_UNDYING_JUGGERNAUT, kit_install_undying_juggernaut },
        { "chess_char_2_07", "char_143_ghost",   SH_KIT_ARCH_UNDYING_JUGGERNAUT, kit_install_undying_juggernaut },
        { "chess_char_5_05", "char_4145_ulpia",  SH_KIT_ARCH_UNDYING_JUGGERNAUT, kit_install_undying_juggernaut },
        /* 24. Shield Juggernauts */
        { "chess_char_4_18", "char_311_mudrok",  SH_KIT_ARCH_SHIELD_JUGGERNAUT,  kit_install_shield_juggernaut },
        { "chess_char_4_17", "char_136_hsguma",  SH_KIT_ARCH_SHIELD_JUGGERNAUT,  kit_install_shield_juggernaut },
        { "chess_char_6_06", "char_4058_pepe",   SH_KIT_ARCH_SHIELD_JUGGERNAUT,  kit_install_shield_juggernaut },
        /* 25. Wide-Cleave Reveal Guards */
        { "chess_char_4_22", "char_172_svrash",  SH_KIT_ARCH_TRUE_SILVER_SLASH,  kit_install_true_silver_slash },
        { "chess_char_5_19", "char_4064_mlynar", SH_KIT_ARCH_TRUE_SILVER_SLASH,  kit_install_true_silver_slash },
        { "chess_char_5_14", "char_1045_svash2", SH_KIT_ARCH_TRUE_SILVER_SLASH,  kit_install_true_silver_slash },
        /* 26. Fast-Redeploy Executors */
        { "chess_char_4_16", "char_1028_texas2", SH_KIT_ARCH_FAST_REDEPLOY_EXEC, kit_install_fast_redeploy_exec },
        { "chess_char_2_12", "char_237_gravel",  SH_KIT_ARCH_FAST_REDEPLOY_EXEC, kit_install_fast_redeploy_exec },
        /* 27. Bind / Arts Fighters */
        { "chess_char_6_15", "char_4082_qiubai", SH_KIT_ARCH_BIND_ARTS_FIGHTER,  kit_install_bind_arts_fighter },
        { "chess_char_5_01", "char_1032_excu2",  SH_KIT_ARCH_BIND_ARTS_FIGHTER,  kit_install_bind_arts_fighter },
        { "chess_char_5_17", "char_264_f12yin",  SH_KIT_ARCH_BIND_ARTS_FIGHTER,  kit_install_bind_arts_fighter },
        /* 28. Fortress Artillery / Slow Zones */
        { "chess_char_5_08", "char_4039_horn",   SH_KIT_ARCH_FORTRESS_ARTILLERY, kit_install_fortress_artillery },
        { "chess_char_4_05", "char_344_beewax",  SH_KIT_ARCH_FORTRESS_ARTILLERY, kit_install_fortress_artillery },
        { "chess_char_4_02", "char_213_mostma",  SH_KIT_ARCH_FORTRESS_ARTILLERY, kit_install_fortress_artillery },
    };

    for (size_t i = 0; i < sizeof(k_bindings) / sizeof(k_bindings[0]); i++) {
        if (k_bindings[i].chess_id) {
            sh_kit_registry_register(reg, k_bindings[i].chess_id, k_bindings[i].arch, k_bindings[i].fn);
        }
        if (k_bindings[i].char_id) {
            sh_kit_registry_register(reg, k_bindings[i].char_id, k_bindings[i].arch, k_bindings[i].fn);
        }
    }
}

const char *sh_kit_archetype_name(ShKitArchetypeId arch) {
    switch (arch) {
        case SH_KIT_ARCH_MULTI_HIT_BURST:    return "multi_hit_burst";
        case SH_KIT_ARCH_TRUE_DMG_EXECUTOR:  return "true_dmg_executor";
        case SH_KIT_ARCH_GLOBAL_SNIPER:      return "global_sniper";
        case SH_KIT_ARCH_GLOBAL_CASTER:      return "global_caster";
        case SH_KIT_ARCH_ELEM_BURN:          return "elem_burn";
        case SH_KIT_ARCH_ELEM_NEURAL:        return "elem_neural";
        case SH_KIT_ARCH_ELEM_NECROSIS:      return "elem_necrosis";
        case SH_KIT_ARCH_ELEM_EROSION:       return "elem_erosion";
        case SH_KIT_ARCH_TACTICIAN_WOLF:     return "tactician_wolf";
        case SH_KIT_ARCH_TACTICIAN_CLONE:    return "tactician_clone";
        case SH_KIT_ARCH_SUMMONER_DRONE:     return "summoner_drone";
        case SH_KIT_ARCH_SUMMONER_DOLL:      return "summoner_doll";
        case SH_KIT_ARCH_SUMMONER_TRAP:      return "summoner_trap";
        case SH_KIT_ARCH_SUMMONER_TURRET:    return "summoner_turret";
        case SH_KIT_ARCH_SHIFTER_PUSH:       return "shifter_push";
        case SH_KIT_ARCH_SHIFTER_PULL:       return "shifter_pull";
        case SH_KIT_ARCH_CRIT_SNIPER:        return "crit_sniper";
        case SH_KIT_ARCH_FRAGILE_DEBUFFER:   return "fragile_debuffer";
        case SH_KIT_ARCH_SHIELD_OVERHEAL:    return "shield_overheal";
        case SH_KIT_ARCH_CLEANSE_MEDIC:      return "cleanse_medic";
        case SH_KIT_ARCH_AURA_BARD:          return "aura_bard";
        case SH_KIT_ARCH_DP_VANGUARD:        return "dp_vanguard";
        case SH_KIT_ARCH_UNDYING_JUGGERNAUT: return "undying_juggernaut";
        case SH_KIT_ARCH_SHIELD_JUGGERNAUT:  return "shield_juggernaut";
        case SH_KIT_ARCH_TRUE_SILVER_SLASH:  return "true_silver_slash";
        case SH_KIT_ARCH_FAST_REDEPLOY_EXEC: return "fast_redeploy_exec";
        case SH_KIT_ARCH_BIND_ARTS_FIGHTER:  return "bind_arts_fighter";
        case SH_KIT_ARCH_FORTRESS_ARTILLERY: return "fortress_artillery";
        case SH_KIT_ARCH_NONE:
        default:                             return "none";
    }
}

/* =========================================================================
 * Seamless Resolution: DSL -> Registered Native C Kit -> Generic + Talents
 * ========================================================================= */

bool sh_kit_resolve_and_install(ShKitInstance *inst,
                                const ShKitRegistry *reg,
                                ShBattle *b, ShHookBus *bus,
                                int32_t unit_slot,
                                const ShKitResolveOpts *opts) {
    if (!inst || !b || !bus || !valid_slot(b, unit_slot)) return false;
    memset(inst, 0, sizeof(*inst));
    inst->unit_slot = unit_slot;
    inst->spawned_token_slot = -1;
    inst->battle = b;
    inst->bus = bus;
    inst->tokens = opts ? opts->tokens : NULL;

    /* 1. Highest priority: Plugin DSL Program */
    if (opts && opts->dsl_prog) {
        ShDslValidationResult verr;
        if (sh_dsl_install_program(&inst->dsl_rt, opts->dsl_prog, opts->skill_bb,
                                   b, bus, unit_slot, NULL, &verr)) {
            inst->source = SH_KIT_SRC_DSL;
            inst->installed = true;
            if (opts->talents && opts->talent_count > 0) {
                sh_generic_talents_install(b, unit_slot, opts->talents, opts->talent_count);
            }
            return true;
        }
        /* Invalid DSL falls through cleanly to Native/Generic */
    }

    /* 2. Registered Native C23 Operator Kit */
    if (reg && opts) {
        const ShKitRegEntry *entry = sh_kit_registry_lookup(reg, opts->chess_id, opts->char_id);
        if (entry && entry->install_fn) {
            if (entry->install_fn(inst, b, bus, opts->tokens, unit_slot, opts->skill_bb)) {
                if (opts->talents && opts->talent_count > 0) {
                    sh_generic_talents_install(b, unit_slot, opts->talents, opts->talent_count);
                }
                return true;
            }
        }
    }

    /* 3. Automatic Fallback: Generic Kit + Generic Talents */
    ShSubProf sp = opts ? opts->subprof : SH_SUBPROF_NONE;
    const ShBlackboard *bb = opts ? opts->skill_bb : NULL;
    const ShGenericSkillMeta *meta = opts ? opts->meta : NULL;

    if (!sh_generic_kit_build(&inst->generic_kit, sp, bb, meta)) return false;
    if (!sh_generic_kit_install(&inst->generic_kit, b, bus, unit_slot)) return false;
    if (opts && opts->talents && opts->talent_count > 0) {
        sh_generic_talents_install(b, unit_slot, opts->talents, opts->talent_count);
    }
    inst->source = SH_KIT_SRC_GENERIC;
    inst->installed = true;
    return true;
}

void sh_kit_uninstall(ShKitInstance *inst) {
    if (!inst || !inst->installed) return;

    sh_kit_hold_protect_uninstall(&inst->hold_protect);

    if (inst->source == SH_KIT_SRC_DSL) {
        sh_dsl_uninstall(&inst->dsl_rt);
    } else if (inst->source == SH_KIT_SRC_GENERIC) {
        sh_generic_kit_uninstall(&inst->generic_kit);
    } else if (inst->source == SH_KIT_SRC_NATIVE) {
        if (inst->bus) {
            if (inst->h_tick)        sh_hooks_off(inst->bus, inst->h_tick);
            if (inst->h_attack)      sh_hooks_off(inst->bus, inst->h_attack);
            if (inst->h_hit)         sh_hooks_off(inst->bus, inst->h_hit);
            if (inst->h_damaged)     sh_hooks_off(inst->bus, inst->h_damaged);
            if (inst->h_kill)        sh_hooks_off(inst->bus, inst->h_kill);
            if (inst->h_death)       sh_hooks_off(inst->bus, inst->h_death);
            if (inst->h_fatal)       sh_hooks_off(inst->bus, inst->h_fatal);
            if (inst->h_summon_kill) sh_hooks_off(inst->bus, inst->h_summon_kill);
        }
    }
    inst->h_tick = inst->h_attack = inst->h_hit = inst->h_damaged = 0;
    inst->h_kill = inst->h_death = inst->h_fatal = inst->h_summon_kill = 0;
    inst->installed = false;
}
