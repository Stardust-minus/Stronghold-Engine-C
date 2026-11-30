/* src/core/content_rules.c — Official Bonds, Battle Items, Garrisons, Bands & Tactical Choices
 * Pure C23 deterministic implementation matching exact hook priorities and formulas. */

#include "stronghold/sh_content_rules.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* =========================================================================
 * Internal helpers
 * ========================================================================= */

static inline bool valid_slot(const ShBattle *b, int32_t slot) {
    return b != NULL && slot >= 0 && slot < b->unit_count;
}

static inline bool valid_player(const ShBattle *b, int32_t pidx) {
    return b != NULL && pidx >= 0 && pidx < b->player_count && pidx < SH_MAX_PLAYERS;
}

static inline double clamp01(double v) {
    return v < 0.0 ? 0.0 : (v > 1.0 ? 1.0 : v);
}

static uint32_t key_hash_fmt(const char *prefix, int32_t a, int32_t b) {
    char buf[64];
    snprintf(buf, sizeof(buf), "%s:%d:%d", prefix, (int)a, (int)b);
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

static bool unit_is_op(const ShUnit *u) {
    return u != NULL && u->side == SH_SIDE_ALLY && u->kind == SH_KIND_OP && !u->removed;
}

static bool unit_on_field(const ShUnit *u) {
    return u != NULL && u->alive && u->deployed && !u->hidden && !u->removed;
}

static bool unit_has_bond(const ShContentRulesCtx *cr, int32_t slot, ShBondId bond) {
    if (!cr || slot < 0 || slot >= SH_MAX_UNITS || (unsigned)bond >= (unsigned)SH_BOND_COUNT) return false;
    return (cr->unit_meta[slot].bond_mask & SH_BOND_BIT(bond)) != 0u;
}

static void log_revive(ShContentRulesCtx *cr, ShReviveSource src) {
    if (!cr || cr->revive_log_count >= SH_CONTENT_EVENT_LOG_CAP) return;
    cr->revive_log[cr->revive_log_count++] = src;
}

static void log_fatal(ShContentRulesCtx *cr, ShFatalSaver saver) {
    if (!cr || cr->fatal_log_count >= SH_CONTENT_EVENT_LOG_CAP) return;
    cr->fatal_log[cr->fatal_log_count++] = saver;
}

static void add_passive_buff(ShBattle *b, ShUnit *u, uint32_t key_hash, const ShBuff *src) {
    if (!b || !u || !src) return;
    ShBuff bf = *src;
    bf.key_hash = key_hash;
    bf.duration = INFINITY;
    bf.stacks = 1;
    bf.max_stacks = 1;
    bf.refresh = SH_REFRESH_REPLACE;
    bf.persist = true;
    sh_unit_add_buff(b, u, &bf);
}

static void unit_gain_sp(ShBattle *b, ShUnit *u, double amount) {
    if (!b || !u || !(amount > 0.0) || !u->has_skill || u->ally_idx < 0 || !b->ally_ranges) return;
    const ShUnitStats *s = sh_unit_stats_fast(b, u);
    if (s->flags & SH_FLAG_NO_SP) return;
    ShSkill *sk = &b->ally_ranges[u->ally_idx].skill;
    if (!sk->enabled || sk->active) return;
    sk->sp += amount;
    if (sk->sp > sk->sp_cost) sk->sp = sk->sp_cost;
}

/* Free instant redeploy on knock-out (matching JS Battle.redeploy({ free: true })) */
bool sh_content_revive_unit_now(ShBattle *b, int32_t unit_slot) {
    if (!valid_slot(b, unit_slot)) return false;
    ShUnit *u = &b->units[unit_slot];
    if (u->side != SH_SIDE_ALLY || u->kind != SH_KIND_OP || u->removed || u->alive) return false;

    int32_t r = sh_grid_in_bounds(u->body_r, u->body_c) ? u->body_r : u->tile_r;
    int32_t c = sh_grid_in_bounds(u->body_r, u->body_c) ? u->body_c : u->tile_c;
    if (sh_grid_in_bounds(r, c)) {
        int32_t occ = b->occ[r * SH_COLS + c];
        if (occ >= 0 && occ != unit_slot) return false;
        b->occ[r * SH_COLS + c] = (int16_t)unit_slot;
        u->tile_r = (int16_t)r;
        u->tile_c = (int16_t)c;
        u->x = (double)c;
        u->y = (double)r;
    }

    u->alive = true;
    u->deployed = true;
    u->hidden = false;
    u->down_at_home = false;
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
        sk->sp = sk->init_sp;
    }

    b->block_zone_dirty = true;
    b->block_gen++;

    if (b->hooks && sh_hooks_has(b->hooks, SH_HOOK_DEPLOY)) {
        ShHookCtx dctx;
        sh_hook_ctx_init(&dctx);
        dctx.unit_slot = unit_slot;
        dctx.target_slot = unit_slot;
        sh_hooks_emit(b->hooks, b, SH_HOOK_DEPLOY, &dctx);
    }
    return true;
}

/* =========================================================================
 * Default Data-Driven Bond Tier Tables (8 Core + Siracusa + 22 Addon Bonds)
 * ========================================================================= */

static void init_default_bond_tables(ShBondTierTable tables[SH_BOND_COUNT]) {
    memset(tables, 0, sizeof(ShBondTierTable) * SH_BOND_COUNT);
    for (int32_t i = 0; i < SH_BOND_COUNT; i++) {
        tables[i].base_dmg_mul = 1.0;
        tables[i].ex_dmg_mul = 1.0;
        tables[i].move_mul = 1.0;
        tables[i].heal_dealt_mul = 1.0;
        tables[i].cost_mul = 1.0;
        tables[i].redeploy_mul = 1.0;
        tables[i].elem_taken_mul = 1.0;
    }

    /* 1. yanShip (炎) */
    tables[SH_BOND_YAN] = (ShBondTierTable){
        .tier_thresholds = { 3, 6, 9, 0 }, .tier_count = 3,
        .base_atk_pct = 0.15, .atk_per_layer = 0.01,
        .base_dmg_mul = 1.0, .ex_dmg_mul = 1.0, .move_mul = 1.0,
        .heal_dealt_mul = 1.0, .cost_mul = 1.0, .redeploy_mul = 1.0, .elem_taken_mul = 1.0
    };
    /* 2. victoriaShip (维多利亚) */
    tables[SH_BOND_VICTORIA] = (ShBondTierTable){
        .tier_thresholds = { 3, 6, 0, 0 }, .tier_count = 2,
        .base_atk_pct = 0.12, .base_def_pct = 0.15,
        .base_dmg_mul = 1.15, .dmg_mul_per_layer = 0.01,
        .shield_base = 300.0, .shield_per_layer = 20.0,
        .ex_dmg_mul = 1.0, .move_mul = 1.0, .heal_dealt_mul = 1.0,
        .cost_mul = 1.0, .redeploy_mul = 1.0, .elem_taken_mul = 1.0
    };
    /* 3. kjeragShip (谢拉格) */
    tables[SH_BOND_KJERAG] = (ShBondTierTable){
        .tier_thresholds = { 3, 6, 0, 0 }, .tier_count = 2,
        .base_dmg_mul = 1.10, .ex_dmg_mul = 1.35, .ex_dmg_per_layer = 0.015,
        .move_mul = 1.0, .heal_dealt_mul = 1.0, .cost_mul = 1.0,
        .redeploy_mul = 1.0, .elem_taken_mul = 1.0
    };
    /* 4. lateranoShip (拉特兰) */
    tables[SH_BOND_LATERANO] = (ShBondTierTable){
        .tier_thresholds = { 3, 6, 0, 0 }, .tier_count = 2,
        .base_aspd = 15.0, .aspd_per_layer = 0.5,
        .ammo_base_pct = 0.25, .ammo_per_layer = 0.02,
        .sp_recovery_flat = 0.15,
        .base_dmg_mul = 1.0, .ex_dmg_mul = 1.0, .move_mul = 1.0,
        .heal_dealt_mul = 1.0, .cost_mul = 1.0, .redeploy_mul = 1.0, .elem_taken_mul = 1.0
    };
    /* 5. aegirShip (阿戈尔) */
    tables[SH_BOND_AEGIR] = (ShBondTierTable){
        .tier_thresholds = { 3, 5, 0, 0 }, .tier_count = 2,
        .base_hp_pct = 0.20, .hp_per_layer = 0.02,
        .base_aspd = 10.0, .max_free_respawn = 3,
        .base_dmg_mul = 1.0, .ex_dmg_mul = 1.0, .move_mul = 1.0,
        .heal_dealt_mul = 1.0, .cost_mul = 1.0, .redeploy_mul = 1.0, .elem_taken_mul = 1.0
    };
    /* 6. kazimierzShip (卡西米尔) */
    tables[SH_BOND_KAZIMIERZ] = (ShBondTierTable){
        .tier_thresholds = { 3, 6, 0, 0 }, .tier_count = 2,
        .base_atk_pct = 0.05, .atk_per_layer = 0.01,
        .base_dmg_mul = 1.0, .ex_dmg_mul = 1.0, .move_mul = 1.0,
        .heal_dealt_mul = 1.0, .cost_mul = 1.0, .redeploy_mul = 1.0, .elem_taken_mul = 1.0
    };
    /* 7. sargonShip (萨尔贡) */
    tables[SH_BOND_SARGON] = (ShBondTierTable){
        .tier_thresholds = { 3, 6, 0, 0 }, .tier_count = 2,
        .base_hp_pct = 0.12, .base_atk_pct = 0.10, .def_ignore_pct = 0.15,
        .base_aspd = 12.0,
        .base_dmg_mul = 1.0, .ex_dmg_mul = 1.0, .move_mul = 1.0,
        .heal_dealt_mul = 1.0, .cost_mul = 1.0, .redeploy_mul = 1.0, .elem_taken_mul = 1.0
    };
    /* 8. columbiaShip (哥伦比亚) */
    tables[SH_BOND_COLUMBIA] = (ShBondTierTable){
        .tier_thresholds = { 3, 6, 0, 0 }, .tier_count = 2,
        .shield_base = 500.0, .shield_per_layer = 25.0,
        .sp_recovery_flat = 0.25, .sp_on_trigger = 5.0,
        .base_dmg_mul = 1.0, .ex_dmg_mul = 1.0, .move_mul = 1.0,
        .heal_dealt_mul = 1.0, .cost_mul = 1.0, .redeploy_mul = 1.0, .elem_taken_mul = 1.0
    };
    /* 8b. siracusaShip (叙拉古) */
    tables[SH_BOND_SIRACUSA] = (ShBondTierTable){
        .tier_thresholds = { 3, 6, 0, 0 }, .tier_count = 2,
        .base_aspd = 20.0, .aspd_per_layer = 1.0,
        .base_dmg_mul = 1.0, .ex_dmg_mul = 1.0, .move_mul = 1.0,
        .heal_dealt_mul = 1.0, .cost_mul = 1.0, .redeploy_mul = 1.0, .elem_taken_mul = 1.0
    };

    /* Addon Bonds */
    tables[SH_BOND_UNYIELDING] = (ShBondTierTable){
        .tier_thresholds = { 2, 4, 0, 0 }, .tier_count = 2,
        .base_prob = 0.35, .prob_per_layer = 0.02, .sp_on_trigger = 4.0,
        .base_dmg_mul = 1.0, .ex_dmg_mul = 1.0, .move_mul = 1.0,
        .heal_dealt_mul = 1.0, .cost_mul = 1.0, .redeploy_mul = 1.0, .elem_taken_mul = 1.0
    };
    tables[SH_BOND_SWIFT] = (ShBondTierTable){
        .tier_thresholds = { 2, 4, 0, 0 }, .tier_count = 2,
        .base_aspd = 18.0, .aspd_per_layer = 0.5, .move_mul = 1.15,
        .base_prob = 0.30, .prob_per_layer = 0.01, .sp_on_trigger = 6.0,
        .base_dmg_mul = 1.0, .ex_dmg_mul = 1.0, .heal_dealt_mul = 1.0,
        .cost_mul = 1.0, .redeploy_mul = 1.0, .elem_taken_mul = 1.0
    };
    tables[SH_BOND_FORTRESS] = (ShBondTierTable){
        .tier_thresholds = { 2, 4, 0, 0 }, .tier_count = 2,
        .base_def_pct = 0.25, .def_per_layer = 0.01,
        .base_hp_pct = 0.15, .hp_per_layer = 0.01,
        .block_cnt_bonus = 1.0, .shield_base = 400.0,
        .base_dmg_mul = 1.0, .ex_dmg_mul = 1.0, .move_mul = 1.0,
        .heal_dealt_mul = 1.0, .cost_mul = 1.0, .redeploy_mul = 1.0, .elem_taken_mul = 1.0
    };
    tables[SH_BOND_PRECISION] = (ShBondTierTable){
        .tier_thresholds = { 2, 3, 0, 0 }, .tier_count = 2,
        .base_atk_pct = 0.15, .atk_per_layer = 0.01,
        .def_ignore_pct = 0.25, .res_ignore_pct = 0.20,
        .base_dmg_mul = 1.0, .ex_dmg_mul = 1.0, .move_mul = 1.0,
        .heal_dealt_mul = 1.0, .cost_mul = 1.0, .redeploy_mul = 1.0, .elem_taken_mul = 1.0
    };
    tables[SH_BOND_ARCANE] = (ShBondTierTable){
        .tier_thresholds = { 2, 4, 0, 0 }, .tier_count = 2,
        .base_dmg_mul = 1.15, .dmg_mul_per_layer = 0.01, .res_ignore_pct = 0.25,
        .ex_dmg_mul = 1.0, .move_mul = 1.0, .heal_dealt_mul = 1.0,
        .cost_mul = 1.0, .redeploy_mul = 1.0, .elem_taken_mul = 1.0
    };
    tables[SH_BOND_ELEMENT] = (ShBondTierTable){
        .tier_thresholds = { 2, 4, 0, 0 }, .tier_count = 2,
        .base_dmg_mul = 1.20, .dmg_mul_per_layer = 0.01, .elem_taken_mul = 1.25,
        .ex_dmg_mul = 1.0, .move_mul = 1.0, .heal_dealt_mul = 1.0,
        .cost_mul = 1.0, .redeploy_mul = 1.0
    };
    tables[SH_BOND_SUMMON] = (ShBondTierTable){
        .tier_thresholds = { 2, 4, 0, 0 }, .tier_count = 2,
        .base_atk_pct = 0.25, .base_hp_pct = 0.25, .base_aspd = 15.0,
        .base_dmg_mul = 1.0, .ex_dmg_mul = 1.0, .move_mul = 1.0,
        .heal_dealt_mul = 1.0, .cost_mul = 1.0, .redeploy_mul = 1.0, .elem_taken_mul = 1.0
    };
    tables[SH_BOND_MEDIC] = (ShBondTierTable){
        .tier_thresholds = { 2, 4, 0, 0 }, .tier_count = 2,
        .heal_dealt_mul = 1.25, .shield_base = 200.0,
        .base_dmg_mul = 1.0, .ex_dmg_mul = 1.0, .move_mul = 1.0,
        .cost_mul = 1.0, .redeploy_mul = 1.0, .elem_taken_mul = 1.0
    };
    tables[SH_BOND_VANGUARD] = (ShBondTierTable){
        .tier_thresholds = { 2, 4, 0, 0 }, .tier_count = 2,
        .cost_mul = 0.80, .sp_on_trigger = 3.0,
        .base_dmg_mul = 1.0, .ex_dmg_mul = 1.0, .move_mul = 1.0,
        .heal_dealt_mul = 1.0, .redeploy_mul = 1.0, .elem_taken_mul = 1.0
    };
    tables[SH_BOND_SNIPER] = (ShBondTierTable){
        .tier_thresholds = { 2, 4, 0, 0 }, .tier_count = 2,
        .base_atk_pct = 0.15, .base_aspd = 12.0,
        .base_dmg_mul = 1.0, .ex_dmg_mul = 1.0, .move_mul = 1.0,
        .heal_dealt_mul = 1.0, .cost_mul = 1.0, .redeploy_mul = 1.0, .elem_taken_mul = 1.0
    };
    tables[SH_BOND_CASTER] = (ShBondTierTable){
        .tier_thresholds = { 2, 4, 0, 0 }, .tier_count = 2,
        .base_atk_pct = 0.15, .res_ignore_pct = 0.15,
        .base_dmg_mul = 1.0, .ex_dmg_mul = 1.0, .move_mul = 1.0,
        .heal_dealt_mul = 1.0, .cost_mul = 1.0, .redeploy_mul = 1.0, .elem_taken_mul = 1.0
    };
    tables[SH_BOND_GUARD] = (ShBondTierTable){
        .tier_thresholds = { 2, 4, 0, 0 }, .tier_count = 2,
        .base_atk_pct = 0.18, .base_hp_pct = 0.10,
        .base_dmg_mul = 1.0, .ex_dmg_mul = 1.0, .move_mul = 1.0,
        .heal_dealt_mul = 1.0, .cost_mul = 1.0, .redeploy_mul = 1.0, .elem_taken_mul = 1.0
    };
    tables[SH_BOND_DEFENDER] = (ShBondTierTable){
        .tier_thresholds = { 2, 4, 0, 0 }, .tier_count = 2,
        .base_def_pct = 0.25, .base_hp_pct = 0.15, .block_cnt_bonus = 1.0,
        .base_dmg_mul = 1.0, .ex_dmg_mul = 1.0, .move_mul = 1.0,
        .heal_dealt_mul = 1.0, .cost_mul = 1.0, .redeploy_mul = 1.0, .elem_taken_mul = 1.0
    };
    tables[SH_BOND_SUPPORTER] = (ShBondTierTable){
        .tier_thresholds = { 2, 4, 0, 0 }, .tier_count = 2,
        .sp_recovery_flat = 0.20, .base_aspd = 10.0,
        .base_dmg_mul = 1.0, .ex_dmg_mul = 1.0, .move_mul = 1.0,
        .heal_dealt_mul = 1.0, .cost_mul = 1.0, .redeploy_mul = 1.0, .elem_taken_mul = 1.0
    };
    tables[SH_BOND_SPECIALIST] = (ShBondTierTable){
        .tier_thresholds = { 2, 4, 0, 0 }, .tier_count = 2,
        .redeploy_mul = 0.75, .base_atk_pct = 0.12,
        .base_dmg_mul = 1.0, .ex_dmg_mul = 1.0, .move_mul = 1.0,
        .heal_dealt_mul = 1.0, .cost_mul = 1.0, .elem_taken_mul = 1.0
    };
    tables[SH_BOND_LETHANIA] = (ShBondTierTable){
        .tier_thresholds = { 2, 4, 0, 0 }, .tier_count = 2,
        .base_atk_pct = 0.16, .res_ignore_pct = 0.15, .base_dmg_mul = 1.12,
        .ex_dmg_mul = 1.0, .move_mul = 1.0, .heal_dealt_mul = 1.0,
        .cost_mul = 1.0, .redeploy_mul = 1.0, .elem_taken_mul = 1.0
    };
    tables[SH_BOND_SKILLFUL] = (ShBondTierTable){
        .tier_thresholds = { 2, 4, 0, 0 }, .tier_count = 2,
        .base_aspd = 20.0, .aspd_per_layer = 0.5,
        .base_dmg_mul = 1.0, .ex_dmg_mul = 1.0, .move_mul = 1.0,
        .heal_dealt_mul = 1.0, .cost_mul = 1.0, .redeploy_mul = 1.0, .elem_taken_mul = 1.0
    };
    tables[SH_BOND_DEPUT] = (ShBondTierTable){
        .tier_thresholds = { 2, 4, 0, 0 }, .tier_count = 2,
        .base_def_pct = 0.20, .def_per_layer = 0.01, .redeploy_mul = 0.80,
        .base_dmg_mul = 1.0, .ex_dmg_mul = 1.0, .move_mul = 1.0,
        .heal_dealt_mul = 1.0, .cost_mul = 1.0, .elem_taken_mul = 1.0
    };
    tables[SH_BOND_RAID] = (ShBondTierTable){
        .tier_thresholds = { 2, 4, 0, 0 }, .tier_count = 2,
        .base_atk_pct = 0.15, .atk_per_layer = 0.01,
        .base_hp_pct = 0.15, .hp_per_layer = 0.01, .base_aspd = 15.0,
        .base_dmg_mul = 1.0, .ex_dmg_mul = 1.0, .move_mul = 1.0,
        .heal_dealt_mul = 1.0, .cost_mul = 1.0, .redeploy_mul = 1.0, .elem_taken_mul = 1.0
    };
    tables[SH_BOND_EMPTY] = (ShBondTierTable){
        .tier_thresholds = { 2, 0, 0, 0 }, .tier_count = 1,
        .base_dmg_mul = 1.15, .ex_dmg_mul = 1.0, .move_mul = 1.0,
        .heal_dealt_mul = 1.0, .cost_mul = 1.0, .redeploy_mul = 1.0, .elem_taken_mul = 1.0
    };
    tables[SH_BOND_SOLO] = (ShBondTierTable){
        .tier_thresholds = { 1, 0, 0, 0 }, .tier_count = 1,
        .base_atk_pct = 0.30, .base_hp_pct = 0.30, .sp_on_trigger = 10.0,
        .base_dmg_mul = 1.0, .ex_dmg_mul = 1.0, .move_mul = 1.0,
        .heal_dealt_mul = 1.0, .cost_mul = 1.0, .redeploy_mul = 1.0, .elem_taken_mul = 1.0
    };
    tables[SH_BOND_SUNT] = (ShBondTierTable){
        .tier_thresholds = { 2, 4, 0, 0 }, .tier_count = 2,
        .base_atk_pct = 0.25,
        .base_dmg_mul = 1.0, .ex_dmg_mul = 1.0, .move_mul = 1.0,
        .heal_dealt_mul = 1.0, .cost_mul = 1.0, .redeploy_mul = 1.0, .elem_taken_mul = 1.0
    };
}

void sh_content_rules_init(ShContentRulesCtx *cr) {
    if (!cr) return;
    memset(cr, 0, sizeof(*cr));
    init_default_bond_tables(cr->bond_tables);
    cr->next_grant_id = 1;
    for (int32_t i = 0; i < SH_MAX_UNITS; i++) {
        cr->unit_meta[i].tier = 1;
        cr->unit_meta[i].undying_until = -INFINITY;
        cr->unit_meta[i].undying_deploy_seq = -1;
        cr->unit_meta[i].hammer_lock_deploy = -1;
    }
}

void sh_content_set_unit_meta(ShContentRulesCtx *cr, int32_t unit_slot,
                              uint64_t bond_mask, bool is_elite, int32_t tier,
                              int32_t base_chess_id, bool is_ranged) {
    if (!cr || unit_slot < 0 || unit_slot >= SH_MAX_UNITS) return;
    ShUnitContentMeta *m = &cr->unit_meta[unit_slot];
    m->bond_mask = bond_mask;
    m->is_elite = is_elite;
    m->tier = tier > 0 ? tier : 1;
    m->base_chess_id = base_chess_id;
    m->is_ranged = is_ranged;
}

void sh_content_set_bond_state(ShContentRulesCtx *cr, int32_t player_idx,
                               ShBondId bond, bool active, int32_t tier,
                               int32_t count, int32_t layers) {
    if (!cr || player_idx < 0 || player_idx >= SH_MAX_PLAYERS || (unsigned)bond >= (unsigned)SH_BOND_COUNT) return;
    ShPlayerBondState *ps = &cr->player_bonds[player_idx][bond];
    ps->active = active;
    ps->tier = tier;
    ps->count = count;
    ps->layers = layers;
}

int32_t sh_content_add_bond_layers(ShBattle *b, ShContentRulesCtx *cr,
                                   int32_t player_idx, ShBondId bond,
                                   int32_t delta, int32_t source_slot,
                                   bool require_active) {
    if (!cr || player_idx < 0 || player_idx >= SH_MAX_PLAYERS || (unsigned)bond >= (unsigned)SH_BOND_COUNT) return 0;
    if (delta <= 0) return 0;
    ShPlayerBondState *ps = &cr->player_bonds[player_idx][bond];
    if (require_active && !ps->active) return 0;

    if (b && b->hooks && sh_hooks_has(b->hooks, SH_HOOK_LAYER_GAIN)) {
        ShHookCtx lctx;
        sh_hook_ctx_init(&lctx);
        lctx.source_slot = source_slot;
        lctx.n = (double)delta;
        lctx.value = (double)bond;
        sh_hooks_emit(b->hooks, b, SH_HOOK_LAYER_GAIN, &lctx);
        if (lctx.cancel) return 0;
        if (lctx.n > 0.0) delta = (int32_t)lctx.n;
    }

    ps->layers += delta;

    if (b && b->hooks && sh_hooks_has(b->hooks, SH_HOOK_BOND_LAYERS_CHANGED)) {
        ShHookCtx cctx;
        sh_hook_ctx_init(&cctx);
        cctx.source_slot = source_slot;
        cctx.n = (double)ps->layers;
        cctx.value = (double)bond;
        sh_hooks_emit(b->hooks, b, SH_HOOK_BOND_LAYERS_CHANGED, &cctx);
    }
    return delta;
}

/* =========================================================================
 * PART 1: Core & Addon Bonds (sh_content_install_bonds)
 * ========================================================================= */

static void apply_bond_standing_buffs(ShBattle *b, ShContentRulesCtx *cr, int32_t pidx, ShBondId bond) {
    if (!b || !cr || !valid_player(b, pidx) || (unsigned)bond >= (unsigned)SH_BOND_COUNT) return;
    const ShPlayerBondState *ps = &cr->player_bonds[pidx][bond];
    if (!ps->active) return;

    const ShBondTierTable *tb = &cr->bond_tables[bond];
    double L = (double)ps->layers;
    int32_t tier = ps->tier > 0 ? ps->tier : 1;
    uint32_t bkey = key_hash_fmt("bond:standing", pidx, (int32_t)bond);

    for (int32_t i = 0; i < b->ally_count; i++) {
        int32_t slot = b->ally_slots[i];
        ShUnit *u = &b->units[slot];
        if (u->player_idx != pidx || u->removed) continue;

        /* Decide target eligibility */
        bool eligible = false;
        if (bond == SH_BOND_SUMMON) {
            eligible = (u->kind == SH_KIND_TOKEN);
        } else if (bond == SH_BOND_FORTRESS || bond == SH_BOND_DEPUT || bond == SH_BOND_EMPTY) {
            eligible = unit_is_op(u);
        } else if (bond == SH_BOND_SUNT) {
            eligible = unit_is_op(u) && cr->unit_meta[slot].is_elite;
        } else if (bond == SH_BOND_PRECISION) {
            eligible = unit_is_op(u) && (unit_has_bond(cr, slot, bond) || (tier >= 2 && cr->unit_meta[slot].is_ranged));
        } else {
            eligible = unit_is_op(u) && unit_has_bond(cr, slot, bond);
        }
        if (!eligible) continue;

        ShBuff bf;
        memset(&bf, 0, sizeof(bf));

        double atk_pct = tb->base_atk_pct + tb->atk_per_layer * L;
        double def_pct = tb->base_def_pct + tb->def_per_layer * L;
        double hp_pct = tb->base_hp_pct + tb->hp_per_layer * L;
        double aspd = tb->base_aspd + tb->aspd_per_layer * L;
        double dmg_mul = tb->base_dmg_mul + tb->dmg_mul_per_layer * L;

        /* Kazimierz uses deploy counter for ATK burst rather than static base */
        if (bond == SH_BOND_KAZIMIERZ) {
            double cap = 0.20 + tb->atk_per_layer * L;
            double bonus = (double)cr->kazimierz_deploys[pidx] * tb->base_atk_pct;
            if (bonus > cap) bonus = cap;
            atk_pct = bonus;
        }

        /* Victoria: extra ATK per equipped item at tier 2 (6-tier) */
        if (bond == SH_BOND_VICTORIA && tier >= 2) {
            int32_t eq = cr->unit_meta[slot].equip_count;
            int32_t geq = cr->unit_meta[slot].golden_equip_count;
            atk_pct += 0.10 * (double)eq + 0.10 * (double)geq;
        }

        if (atk_pct != 0.0) { bf.add_mask |= (1u << SH_ADD_ATK_PCT); bf.add_vals[SH_ADD_ATK_PCT] = atk_pct; }
        if (def_pct != 0.0) { bf.add_mask |= (1u << SH_ADD_DEF_PCT); bf.add_vals[SH_ADD_DEF_PCT] = def_pct; }
        if (hp_pct != 0.0)  { bf.add_mask |= (1u << SH_ADD_HP_PCT);  bf.add_vals[SH_ADD_HP_PCT] = hp_pct; }
        if (aspd != 0.0)    { bf.add_mask |= (1u << SH_ADD_ASPD);    bf.add_vals[SH_ADD_ASPD] = aspd; }
        if (tb->block_cnt_bonus != 0.0) { bf.add_mask |= (1u << SH_ADD_BLOCK_CNT); bf.add_vals[SH_ADD_BLOCK_CNT] = tb->block_cnt_bonus; }
        if (tb->sp_recovery_flat != 0.0) { bf.add_mask |= (1u << SH_ADD_SP_RECOVERY_FLAT); bf.add_vals[SH_ADD_SP_RECOVERY_FLAT] = tb->sp_recovery_flat; }
        if (tb->def_ignore_pct > 0.0 && (bond != SH_BOND_PRECISION || tier >= 2)) {
            bf.add_mask |= (1u << SH_ADD_DEF_IGNORE_PCT);
            bf.add_vals[SH_ADD_DEF_IGNORE_PCT] = tb->def_ignore_pct;
        }
        if (tb->res_ignore_pct > 0.0 && (bond != SH_BOND_PRECISION || tier >= 2)) {
            bf.add_mask |= (1u << SH_ADD_RES_IGNORE_PCT);
            bf.add_vals[SH_ADD_RES_IGNORE_PCT] = tb->res_ignore_pct;
        }
        if (fabs(dmg_mul - 1.0) > 1e-9 && dmg_mul > 0.0) {
            if (bond == SH_BOND_ARCANE || bond == SH_BOND_LETHANIA) {
                bf.mul_mask |= (1u << SH_MUL_ARTS_DEALT);
                bf.mul_vals[SH_MUL_ARTS_DEALT] = dmg_mul;
            } else {
                bf.mul_mask |= (1u << SH_MUL_DMG_DEALT);
                bf.mul_vals[SH_MUL_DMG_DEALT] = dmg_mul;
            }
        }
        if (fabs(tb->move_mul - 1.0) > 1e-9) { bf.mul_mask |= (1u << SH_MUL_MOVE); bf.mul_vals[SH_MUL_MOVE] = tb->move_mul; }
        if (fabs(tb->heal_dealt_mul - 1.0) > 1e-9) { bf.mul_mask |= (1u << SH_MUL_HEALING_DEALT); bf.mul_vals[SH_MUL_HEALING_DEALT] = tb->heal_dealt_mul; }
        if (fabs(tb->cost_mul - 1.0) > 1e-9) { bf.mul_mask |= (1u << SH_MUL_COST); bf.mul_vals[SH_MUL_COST] = tb->cost_mul; }
        if (fabs(tb->redeploy_mul - 1.0) > 1e-9) { bf.mul_mask |= (1u << SH_MUL_REDEPLOY); bf.mul_vals[SH_MUL_REDEPLOY] = tb->redeploy_mul; }

        double sh = tb->shield_base + tb->shield_per_layer * L;
        if (sh > 0.0) bf.shield = sh;

        if (bf.add_mask || bf.mul_mask || bf.shield > 0.0) {
            add_passive_buff(b, u, bkey, &bf);
        }
    }
}

static void hook_bond_layers_changed(ShBattle *b, ShHookCtx *ctx, void *user_ctx) {
    ShContentRulesCtx *cr = (ShContentRulesCtx *)user_ctx;
    if (!b || !cr || !ctx) return;
    int32_t bond_i = (int32_t)ctx->value;
    if (bond_i < 0 || bond_i >= SH_BOND_COUNT) return;
    for (int32_t p = 0; p < b->player_count && p < SH_MAX_PLAYERS; p++) {
        if (cr->player_bonds[p][bond_i].active) {
            apply_bond_standing_buffs(b, cr, p, (ShBondId)bond_i);
        }
    }
}

/* SH_HOOK_BATTLE_START: Yan 6-tier summon */
static void hook_bond_battle_start(ShBattle *b, ShHookCtx *ctx, void *user_ctx) {
    (void)ctx;
    ShContentRulesCtx *cr = (ShContentRulesCtx *)user_ctx;
    if (!b || !cr) return;

    for (int32_t p = 0; p < b->player_count && p < SH_MAX_PLAYERS; p++) {
        const ShPlayerBondState *yan = &cr->player_bonds[p][SH_BOND_YAN];
        if (yan->active && (yan->tier >= 2 || yan->count >= 6) && !cr->yan_summoned[p]) {
            double sum_atk = 0.0, sum_hp = 0.0;
            int32_t sr = -1, sc = -1;
            for (int32_t i = 0; i < b->ally_count; i++) {
                int32_t slot = b->ally_slots[i];
                ShUnit *u = &b->units[slot];
                if (u->player_idx != p || !unit_is_op(u) || !unit_has_bond(cr, slot, SH_BOND_YAN)) continue;
                const ShUnitStats *s = sh_unit_stats_fast(b, u);
                sum_atk += s->atk;
                sum_hp += s->max_hp;
                if (sr < 0) { sr = u->tile_r; sc = u->tile_c; }
            }
            if (sum_hp > 0.0) {
                cr->yan_summoned[p] = true;
                int32_t cnt = (yan->tier >= 3 || yan->count >= 9) ? 2 : 1;
                ShUnitBase tb = {
                    .max_hp = sum_hp * 0.3, .atk = sum_atk * 0.3, .def = 200.0, .res = 20.0,
                    .aspd = 100.0, .bat = 1.2, .block_cnt = 0.0, .sp_recovery = 1.0
                };
                ShAttackProfile tp = {
                    .dmg_type = SH_DMG_ARTS, .max_targets = 2, .multi_hit = 1,
                    .dmg_mul = 1.0, .splash_mul = 1.0, .can_hit_fly = true, .elem_id = -1
                };
                int32_t range_rc[] = { 0, 0, 0, 1, 0, 2 };
                for (int32_t k = 0; k < cnt; k++) {
                    sh_battle_add_ally(b, p, SH_KIND_TOKEN, sr, sc, SH_DIR_RIGHT, false,
                                       &tb, &tp, NULL, range_rc, 3);
                }
            }
        }
    }
}

/* SH_HOOK_DEATH prio 11: Aegir 5-tier free redeploy */
static void hook_aegir_death(ShBattle *b, ShHookCtx *ctx, void *user_ctx) {
    ShContentRulesCtx *cr = (ShContentRulesCtx *)user_ctx;
    if (!b || !cr || !ctx || ctx->prevented) return;
    int32_t slot = (ctx->unit_slot >= 0) ? ctx->unit_slot : ctx->target_slot;
    if (!valid_slot(b, slot)) return;
    ShUnit *u = &b->units[slot];
    if (!unit_is_op(u) || u->alive) return;
    int32_t p = u->player_idx;
    if (!valid_player(b, p)) return;

    const ShPlayerBondState *eg = &cr->player_bonds[p][SH_BOND_AEGIR];
    if (!eg->active || (eg->tier < 2 && eg->count < 5)) return;
    if (!unit_has_bond(cr, slot, SH_BOND_AEGIR)) return;
    if (cr->unit_meta[slot].aegir_ko_spent) return;

    int32_t max_rev = cr->bond_tables[SH_BOND_AEGIR].max_free_respawn;
    if (max_rev <= 0) max_rev = 3;
    cr->unit_meta[slot].aegir_ko_spent = true;
    if (cr->aegir_revives_used[p] >= max_rev) return;

    if (sh_content_revive_unit_now(b, slot)) {
        cr->aegir_revives_used[p]++;
        ctx->prevented = true;
        log_revive(cr, SH_REVIVE_AEGIR);
    }
}

/* SH_HOOK_DEATH prio 10: Unyielding / Indomitable ground-op revive */
static void hook_unyielding_death(ShBattle *b, ShHookCtx *ctx, void *user_ctx) {
    ShContentRulesCtx *cr = (ShContentRulesCtx *)user_ctx;
    if (!b || !cr || !ctx || ctx->prevented) return;
    int32_t slot = (ctx->unit_slot >= 0) ? ctx->unit_slot : ctx->target_slot;
    if (!valid_slot(b, slot)) return;
    ShUnit *u = &b->units[slot];
    if (!unit_is_op(u) || !u->ground || u->alive) return;
    int32_t p = u->player_idx;
    if (!valid_player(b, p)) return;

    const ShPlayerBondState *un = &cr->player_bonds[p][SH_BOND_UNYIELDING];
    if (!un->active) return;

    const ShBondTierTable *tb = &cr->bond_tables[SH_BOND_UNYIELDING];
    double prob = clamp01(tb->base_prob + tb->prob_per_layer * (double)un->layers);
    if (prob <= 0.0) return;
    if (!(prob >= 1.0 || sh_rng_chance(&b->rng, prob))) return;

    if (sh_content_revive_unit_now(b, slot)) {
        ctx->prevented = true;
        log_revive(cr, SH_REVIVE_UNYIELDING);
        if (un->tier >= 2 && tb->sp_on_trigger > 0.0) {
            for (int32_t i = 0; i < b->ally_count; i++) {
                ShUnit *a = &b->units[b->ally_slots[i]];
                if (a->player_idx == p && unit_on_field(a)) {
                    unit_gain_sp(b, a, tb->sp_on_trigger);
                }
            }
        }
    }
}

/* SH_HOOK_SKILL_START prio -10: Laterano ammo scaling + Sargon stacks */
static void hook_bond_skill_start(ShBattle *b, ShHookCtx *ctx, void *user_ctx) {
    ShContentRulesCtx *cr = (ShContentRulesCtx *)user_ctx;
    if (!b || !cr || !ctx) return;
    int32_t slot = (ctx->unit_slot >= 0) ? ctx->unit_slot : ctx->source_slot;
    if (!valid_slot(b, slot)) return;
    ShUnit *u = &b->units[slot];
    if (!unit_is_op(u) || !valid_player(b, u->player_idx)) return;
    int32_t p = u->player_idx;

    /* Laterano ammo scaling */
    const ShPlayerBondState *lat = &cr->player_bonds[p][SH_BOND_LATERANO];
    if (lat->active && unit_has_bond(cr, slot, SH_BOND_LATERANO) && ctx->n > 0.0) {
        const ShBondTierTable *tb = &cr->bond_tables[SH_BOND_LATERANO];
        double mul = 1.0 + tb->ammo_base_pct + tb->ammo_per_layer * (double)lat->layers;
        double scaled = floor(ctx->n * mul + 1e-9);
        if (scaled > ctx->n) ctx->n = scaled;
    }

    /* Sargon skillStart ASPD/ATK stacks */
    const ShPlayerBondState *sar = &cr->player_bonds[p][SH_BOND_SARGON];
    if (sar->active && unit_has_bond(cr, slot, SH_BOND_SARGON)) {
        if (cr->sargon_skill_stacks[p] < 25) cr->sargon_skill_stacks[p]++;
        int32_t st = cr->sargon_skill_stacks[p];
        const ShBondTierTable *tb = &cr->bond_tables[SH_BOND_SARGON];
        double dur = 8.0 + 0.2 * (double)sar->layers;
        for (int32_t i = 0; i < b->ally_count; i++) {
            int32_t mslot = b->ally_slots[i];
            ShUnit *m = &b->units[mslot];
            if (m->player_idx != p || !unit_on_field(m) || !unit_has_bond(cr, mslot, SH_BOND_SARGON)) continue;
            ShBuff sb;
            memset(&sb, 0, sizeof(sb));
            sb.key_hash = sh_key_hash("bond:sargon:skill");
            sb.source_uid = slot;
            sb.duration = dur;
            sb.stacks = 1;
            sb.max_stacks = 1;
            sb.refresh = SH_REFRESH_REPLACE;
            sb.add_mask = (1u << SH_ADD_ASPD);
            sb.add_vals[SH_ADD_ASPD] = tb->base_aspd * (double)st;
            if (sar->tier >= 2) {
                sb.add_mask |= (1u << SH_ADD_ATK_PCT);
                sb.add_vals[SH_ADD_ATK_PCT] = 0.05 * (double)st;
            }
            sh_unit_add_buff(b, m, &sb);
        }
    }
}

static void hook_bond_ammo_used(ShBattle *b, ShHookCtx *ctx, void *user_ctx) {
    ShContentRulesCtx *cr = (ShContentRulesCtx *)user_ctx;
    if (!b || !cr || !ctx) return;
    int32_t slot = (ctx->unit_slot >= 0) ? ctx->unit_slot : ctx->source_slot;
    if (!valid_slot(b, slot)) return;
    ShUnit *u = &b->units[slot];
    if (!unit_is_op(u) || !valid_player(b, u->player_idx)) return;
    int32_t p = u->player_idx;

    const ShPlayerBondState *lat = &cr->player_bonds[p][SH_BOND_LATERANO];
    if (lat->active && lat->tier >= 2 && unit_has_bond(cr, slot, SH_BOND_LATERANO)) {
        cr->laterano_ammo_used[p]++;
        double bonus = 0.02 * (double)cr->laterano_ammo_used[p];
        if (bonus > 0.60) bonus = 0.60;
        for (int32_t i = 0; i < b->ally_count; i++) {
            int32_t mslot = b->ally_slots[i];
            ShUnit *m = &b->units[mslot];
            if (m->player_idx != p || !unit_is_op(m) || !unit_has_bond(cr, mslot, SH_BOND_LATERANO)) continue;
            ShBuff bf;
            memset(&bf, 0, sizeof(bf));
            bf.add_mask = (1u << SH_ADD_ATK_PCT);
            bf.add_vals[SH_ADD_ATK_PCT] = bonus;
            add_passive_buff(b, m, sh_key_hash("bond:laterano:ammo"), &bf);
        }
    }
}

static void hook_bond_deploy(ShBattle *b, ShHookCtx *ctx, void *user_ctx) {
    ShContentRulesCtx *cr = (ShContentRulesCtx *)user_ctx;
    if (!b || !cr || !ctx) return;
    int32_t slot = (ctx->unit_slot >= 0) ? ctx->unit_slot : ctx->target_slot;
    if (!valid_slot(b, slot)) return;
    ShUnit *u = &b->units[slot];
    if (!unit_is_op(u) || !valid_player(b, u->player_idx)) return;
    int32_t p = u->player_idx;

    /* Kazimierz deploy burst */
    if (cr->player_bonds[p][SH_BOND_KAZIMIERZ].active) {
        cr->kazimierz_deploys[p]++;
        apply_bond_standing_buffs(b, cr, p, SH_BOND_KAZIMIERZ);
    }
    /* Columbia SP burst on deploy */
    if (cr->player_bonds[p][SH_BOND_COLUMBIA].active && unit_has_bond(cr, slot, SH_BOND_COLUMBIA)) {
        unit_gain_sp(b, u, cr->bond_tables[SH_BOND_COLUMBIA].sp_on_trigger);
    }
    /* Solo SP on deploy */
    if (cr->player_bonds[p][SH_BOND_SOLO].active && unit_has_bond(cr, slot, SH_BOND_SOLO)) {
        unit_gain_sp(b, u, cr->bond_tables[SH_BOND_SOLO].sp_on_trigger);
    }
    /* Vanguard DP gain on deploy */
    if (cr->player_bonds[p][SH_BOND_VANGUARD].active && unit_has_bond(cr, slot, SH_BOND_VANGUARD)) {
        b->players[p].dp += cr->bond_tables[SH_BOND_VANGUARD].sp_on_trigger;
        if (b->players[p].dp > b->cfg.dp_max) b->players[p].dp = b->cfg.dp_max;
    }
}

/* SH_HOOK_HIT: Kjerag cold/freeze bonus */
static void hook_bond_hit(ShBattle *b, ShHookCtx *ctx, void *user_ctx) {
    ShContentRulesCtx *cr = (ShContentRulesCtx *)user_ctx;
    if (!b || !cr || !ctx || ctx->cancel) return;
    if (!valid_slot(b, ctx->source_slot) || !valid_slot(b, ctx->target_slot)) return;
    ShUnit *s = &b->units[ctx->source_slot];
    ShUnit *t = &b->units[ctx->target_slot];
    if (!unit_is_op(s) || t->side != SH_SIDE_ENEMY || !t->alive || !valid_player(b, s->player_idx)) return;

    int32_t p = s->player_idx;
    const ShPlayerBondState *kj = &cr->player_bonds[p][SH_BOND_KJERAG];
    if (kj->active && unit_has_bond(cr, ctx->source_slot, SH_BOND_KJERAG)) {
        const ShUnitStats *ts = sh_unit_stats_fast(b, t);
        if (ts->flags & (SH_FLAG_COLD | SH_FLAG_FREEZE)) {
            const ShBondTierTable *tb = &cr->bond_tables[SH_BOND_KJERAG];
            double base = tb->base_dmg_mul > 0.0 ? tb->base_dmg_mul : 1.0;
            double ex = tb->ex_dmg_mul + tb->ex_dmg_per_layer * (double)kj->layers;
            if (ex > 0.0) ctx->mul *= (ex / base);
        }
    }
}

/* SH_HOOK_DAMAGED: Arcane vulnerability (strongest) + Kazimierz tier 6 rider */
static void hook_bond_damaged(ShBattle *b, ShHookCtx *ctx, void *user_ctx) {
    ShContentRulesCtx *cr = (ShContentRulesCtx *)user_ctx;
    if (!b || !cr || !ctx || !(ctx->amount > 0.0)) return;
    if (!valid_slot(b, ctx->source_slot) || !valid_slot(b, ctx->target_slot)) return;
    ShUnit *s = &b->units[ctx->source_slot];
    ShUnit *t = &b->units[ctx->target_slot];
    if (!unit_is_op(s) || t->side != SH_SIDE_ENEMY || !t->alive || !valid_player(b, s->player_idx)) return;
    int32_t p = s->player_idx;

    /* Arcane bond: strongest artsTakenMul vulnerability */
    const ShPlayerBondState *arc = &cr->player_bonds[p][SH_BOND_ARCANE];
    if (arc->active && ctx->dmg_type == SH_DMG_ARTS && unit_has_bond(cr, ctx->source_slot, SH_BOND_ARCANE)) {
        const ShBondTierTable *tb = &cr->bond_tables[SH_BOND_ARCANE];
        double mul = tb->base_dmg_mul + tb->dmg_mul_per_layer * (double)arc->layers;
        ShBuff av;
        memset(&av, 0, sizeof(av));
        av.key_hash = sh_key_hash("bond:arcaneShip");
        av.source_uid = ctx->source_slot;
        av.duration = 3.0;
        av.stacks = 1;
        av.max_stacks = 1;
        av.value = mul;
        av.mul_mask = (1u << SH_MUL_ARTS_TAKEN);
        av.mul_vals[SH_MUL_ARTS_TAKEN] = mul;
        sh_unit_apply_strongest(b, t, &av);
    }
}

/* SH_HOOK_SKILL_END: Swift SP refund roll */
static void hook_bond_skill_end(ShBattle *b, ShHookCtx *ctx, void *user_ctx) {
    ShContentRulesCtx *cr = (ShContentRulesCtx *)user_ctx;
    if (!b || !cr || !ctx) return;
    int32_t slot = (ctx->unit_slot >= 0) ? ctx->unit_slot : ctx->source_slot;
    if (!valid_slot(b, slot)) return;
    ShUnit *u = &b->units[slot];
    if (!unit_is_op(u) || !unit_on_field(u) || !valid_player(b, u->player_idx)) return;
    int32_t p = u->player_idx;

    const ShPlayerBondState *sw = &cr->player_bonds[p][SH_BOND_SWIFT];
    if (sw->active && unit_has_bond(cr, slot, SH_BOND_SWIFT)) {
        const ShBondTierTable *tb = &cr->bond_tables[SH_BOND_SWIFT];
        double prob = clamp01(tb->base_prob + tb->prob_per_layer * (double)sw->layers);
        if (prob > 0.0 && (prob >= 1.0 || sh_rng_chance(&b->rng, prob))) {
            unit_gain_sp(b, u, tb->sp_on_trigger);
        }
    }
}

void sh_content_install_bonds(ShBattle *b, ShContentRulesCtx *cr) {
    if (!b || !cr || !b->hooks || cr->bonds_installed) return;
    cr->bonds_installed = true;

    for (int32_t p = 0; p < b->player_count && p < SH_MAX_PLAYERS; p++) {
        for (int32_t bond = 0; bond < SH_BOND_COUNT; bond++) {
            if (cr->player_bonds[p][bond].active) {
                apply_bond_standing_buffs(b, cr, p, (ShBondId)bond);
            }
        }
    }

    ShHookBus *h = b->hooks;
    sh_hooks_on(h, SH_HOOK_BATTLE_START, hook_bond_battle_start, cr, 0, -1, true);
    sh_hooks_on(h, SH_HOOK_BOND_LAYERS_CHANGED, hook_bond_layers_changed, cr, SH_PRIO_BOND_LAYERS_CHANGED, -1, false);
    sh_hooks_on(h, SH_HOOK_DEATH, hook_aegir_death, cr, SH_PRIO_AEGIR_REVIVE, -1, false);
    sh_hooks_on(h, SH_HOOK_DEATH, hook_unyielding_death, cr, SH_PRIO_UNYIELDING_REVIVE, -1, false);
    sh_hooks_on(h, SH_HOOK_SKILL_START, hook_bond_skill_start, cr, SH_PRIO_LATERANO_AMMO, -1, false);
    sh_hooks_on(h, SH_HOOK_AMMO_USED, hook_bond_ammo_used, cr, 0, -1, false);
    sh_hooks_on(h, SH_HOOK_DEPLOY, hook_bond_deploy, cr, 0, -1, false);
    sh_hooks_on(h, SH_HOOK_HIT, hook_bond_hit, cr, 0, -1, false);
    sh_hooks_on(h, SH_HOOK_DAMAGED, hook_bond_damaged, cr, 0, -1, false);
    sh_hooks_on(h, SH_HOOK_SKILL_END, hook_bond_skill_end, cr, 0, -1, false);
}

/* =========================================================================
 * PART 2: Battle Items / Equips (Disposable Scopes + Exact Priorities)
 * ========================================================================= */

bool sh_content_holds_undying(const ShBattle *b, const ShContentRulesCtx *cr, int32_t unit_slot) {
    if (!b || !cr || !valid_slot(b, unit_slot)) return false;
    const ShUnit *u = &b->units[unit_slot];
    const ShUnitContentMeta *m = &cr->unit_meta[unit_slot];
    return m->undying_deploy_seq >= 0 &&
           m->undying_deploy_seq == u->deploy_seq &&
           b->time < m->undying_until - 1e-9;
}

static void scope_track_hook(ShItemGrant *g, uint32_t hid) {
    if (g && hid != 0u && g->hook_count < SH_CONTENT_MAX_SCOPE_HOOKS) {
        g->hook_ids[g->hook_count++] = hid;
    }
}

static void scope_track_buff(ShItemGrant *g, uint32_t key_hash) {
    if (!g) return;
    for (int32_t i = 0; i < g->buff_count; i++) {
        if (g->buff_keys[i] == key_hash) return;
    }
    if (g->buff_count < SH_CONTENT_MAX_SCOPE_BUFFS) {
        g->buff_keys[g->buff_count++] = key_hash;
    }
}

/* SH_HOOK_FATAL prio -99: held undying window (battle-wide) */
static void hook_item_undying_held(ShBattle *b, ShHookCtx *ctx, void *user_ctx) {
    ShContentRulesCtx *cr = (ShContentRulesCtx *)user_ctx;
    if (!b || !cr || !ctx || ctx->prevented) return;
    int32_t slot = (ctx->unit_slot >= 0) ? ctx->unit_slot : ctx->target_slot;
    if (!valid_slot(b, slot)) return;
    if (sh_content_holds_undying(b, cr, slot)) {
        ShUnit *u = &b->units[slot];
        if (u->hp < 1.0) u->hp = 1.0;
        ctx->prevented = true;
        log_fatal(cr, SH_FATAL_UNDYING_HELD);
    }
}

typedef struct ItemGrantBind {
    ShContentRulesCtx *cr;
    int32_t grant_idx;
} ItemGrantBind;

static ShItemGrant *find_grant_for_unit_flag(ShContentRulesCtx *cr, int32_t slot, uint32_t flag) {
    if (!cr) return NULL;
    for (int32_t i = 0; i < cr->grant_count; i++) {
        ShItemGrant *g = &cr->grants[i];
        if (g->active && g->unit_slot == slot && (g->spec.flags & flag)) return g;
    }
    return NULL;
}

/* SH_HOOK_FATAL prio 20: Knight's Vow free in-skill undying */
static void hook_item_knight_vow(ShBattle *b, ShHookCtx *ctx, void *user_ctx) {
    ShContentRulesCtx *cr = (ShContentRulesCtx *)user_ctx;
    if (!b || !cr || !ctx || ctx->prevented) return;
    int32_t slot = (ctx->unit_slot >= 0) ? ctx->unit_slot : ctx->target_slot;
    if (!valid_slot(b, slot)) return;
    ShItemGrant *g = find_grant_for_unit_flag(cr, slot, SH_ITEM_FLAG_KNIGHT_VOW);
    if (!g) return;
    ShUnit *u = &b->units[slot];
    bool skill_on = (u->has_skill && u->ally_idx >= 0 && b->ally_ranges && b->ally_ranges[u->ally_idx].skill.active);
    if (g->spec.knight_require_skill && !skill_on) return;

    if (u->hp < 1.0) u->hp = 1.0;
    ctx->prevented = true;
    log_fatal(cr, SH_FATAL_KNIGHT_VOW);
}

/* SH_HOOK_FATAL prio -100: Sturdy Hammer / Revive lock (once per deployment) */
static void hook_item_revive_lock(ShBattle *b, ShHookCtx *ctx, void *user_ctx) {
    ShContentRulesCtx *cr = (ShContentRulesCtx *)user_ctx;
    if (!b || !cr || !ctx || ctx->prevented) return;
    int32_t slot = (ctx->unit_slot >= 0) ? ctx->unit_slot : ctx->target_slot;
    if (!valid_slot(b, slot)) return;
    ShItemGrant *g = find_grant_for_unit_flag(cr, slot, SH_ITEM_FLAG_REVIVE_UNDYING);
    if (!g) return;

    ShUnit *u = &b->units[slot];
    ShUnitContentMeta *m = &cr->unit_meta[slot];
    if (m->hammer_lock_deploy == u->deploy_seq) return;

    m->hammer_lock_deploy = u->deploy_seq;
    double dur = (g->spec.undying_dur > 0.0) ? g->spec.undying_dur : 8.0;
    m->undying_deploy_seq = u->deploy_seq;
    m->undying_until = b->time + dur;
    if (u->hp < 1.0) u->hp = 1.0;
    ctx->prevented = true;
    log_fatal(cr, SH_FATAL_ITEM_REVIVE);
}

/* SH_HOOK_DEATH prio 13: M3 Cocoon instant free respawn */
static void hook_item_m3_cocoon(ShBattle *b, ShHookCtx *ctx, void *user_ctx) {
    ShContentRulesCtx *cr = (ShContentRulesCtx *)user_ctx;
    if (!b || !cr || !ctx || ctx->prevented) return;
    int32_t slot = (ctx->unit_slot >= 0) ? ctx->unit_slot : ctx->target_slot;
    if (!valid_slot(b, slot)) return;
    for (int32_t i = 0; i < cr->grant_count; i++) {
        ShItemGrant *g = &cr->grants[i];
        if (!g->active || g->unit_slot != slot || !(g->spec.flags & SH_ITEM_FLAG_M3_COCOON)) continue;
        if (g->charges_left <= 0) continue;
        if (sh_content_revive_unit_now(b, slot)) {
            g->charges_left--;
            ctx->prevented = true;
            log_revive(cr, SH_REVIVE_ITEM_RESPAWN);
            return;
        }
    }
}

/* SH_HOOK_HIT prio -10: Flat damage reduction */
static void hook_item_flat_reduce(ShBattle *b, ShHookCtx *ctx, void *user_ctx) {
    ShContentRulesCtx *cr = (ShContentRulesCtx *)user_ctx;
    if (!b || !cr || !ctx || ctx->cancel || ctx->dmg_type == SH_DMG_ELEMENTAL) return;
    int32_t slot = ctx->target_slot;
    if (!valid_slot(b, slot)) return;
    double total_red = 0.0;
    for (int32_t i = 0; i < cr->grant_count; i++) {
        const ShItemGrant *g = &cr->grants[i];
        if (g->active && g->unit_slot == slot && (g->spec.flags & SH_ITEM_FLAG_FLAT_REDUCE)) {
            total_red += g->spec.flat_dmg_reduce;
        }
    }
    if (total_red > 0.0 && ctx->amount > 0.0) {
        double floor_v = SH_MIN_DAMAGE_RATIO * ctx->amount;
        double next = ctx->amount - total_red;
        ctx->amount = next > floor_v ? next : floor_v;
    }
}

/* Steam Heart: live ally-count recalculation, invalidated on deploy / death */
static void recalc_steam_heart(ShBattle *b, ShContentRulesCtx *cr, ShItemGrant *g) {
    if (!b || !cr || !g || !g->active || !valid_slot(b, g->unit_slot)) return;
    ShUnit *u = &b->units[g->unit_slot];
    int32_t p = u->player_idx;
    int32_t live_allies = 0;
    for (int32_t i = 0; i < b->ally_count; i++) {
        ShUnit *a = &b->units[b->ally_slots[i]];
        if (a->player_idx == p && unit_is_op(a) && unit_on_field(a)) {
            live_allies++;
        }
    }
    g->last_steam_allies = live_allies;
    cr->steam_recalc_count++;

    uint32_t skey = key_hash_fmt("item:steam", g->grant_id, g->unit_slot);
    if (live_allies <= 0) {
        remove_buff_by_key(b, u, skey);
        return;
    }

    ShBuff bf;
    memset(&bf, 0, sizeof(bf));
    if (g->spec.steam_atk_per_ally != 0.0) {
        bf.add_mask |= (1u << SH_ADD_ATK_PCT);
        bf.add_vals[SH_ADD_ATK_PCT] = g->spec.steam_atk_per_ally * (double)live_allies;
    }
    if (g->spec.steam_aspd_per_ally != 0.0) {
        bf.add_mask |= (1u << SH_ADD_ASPD);
        bf.add_vals[SH_ADD_ASPD] = g->spec.steam_aspd_per_ally * (double)live_allies;
    }
    if (g->spec.steam_hp_per_ally != 0.0) {
        bf.add_mask |= (1u << SH_ADD_HP_PCT);
        bf.add_vals[SH_ADD_HP_PCT] = g->spec.steam_hp_per_ally * (double)live_allies;
    }
    if (bf.add_mask) {
        add_passive_buff(b, u, skey, &bf);
        scope_track_buff(g, skey);
    }
}

static void hook_steam_invalidate(ShBattle *b, ShHookCtx *ctx, void *user_ctx) {
    (void)ctx;
    ShContentRulesCtx *cr = (ShContentRulesCtx *)user_ctx;
    if (!b || !cr) return;
    for (int32_t i = 0; i < cr->grant_count; i++) {
        ShItemGrant *g = &cr->grants[i];
        if (g->active && (g->spec.flags & SH_ITEM_FLAG_STEAM_HEART)) {
            recalc_steam_heart(b, cr, g);
        }
    }
}

static void hook_item_deploy(ShBattle *b, ShHookCtx *ctx, void *user_ctx) {
    ShContentRulesCtx *cr = (ShContentRulesCtx *)user_ctx;
    if (!b || !cr || !ctx) return;
    int32_t slot = (ctx->unit_slot >= 0) ? ctx->unit_slot : ctx->target_slot;
    if (!valid_slot(b, slot)) return;
    ShUnit *u = &b->units[slot];
    if (!u->alive) return;

    for (int32_t i = 0; i < cr->grant_count; i++) {
        ShItemGrant *g = &cr->grants[i];
        if (!g->active || g->unit_slot != slot) continue;
        if (g->spec.flags & SH_ITEM_FLAG_SHIELD_ON_DEPLOY) {
            uint32_t skey = key_hash_fmt("item:dshield", g->grant_id, slot);
            ShBuff sb;
            memset(&sb, 0, sizeof(sb));
            sb.key_hash = skey;
            sb.source_uid = slot;
            sb.duration = INFINITY;
            sb.stacks = 1;
            sb.max_stacks = 1;
            sb.refresh = SH_REFRESH_REPLACE;
            sb.shield = g->spec.deploy_shield;
            sb.shield_hits = g->spec.deploy_shield_hits;
            sh_unit_add_buff(b, u, &sb);
            scope_track_buff(g, skey);
        }
        if ((g->spec.flags & SH_ITEM_FLAG_SP_ON_DEPLOY) && g->spec.deploy_sp > 0.0) {
            unit_gain_sp(b, u, g->spec.deploy_sp);
        }
    }
}

static void hook_item_attack(ShBattle *b, ShHookCtx *ctx, void *user_ctx) {
    ShContentRulesCtx *cr = (ShContentRulesCtx *)user_ctx;
    if (!b || !cr || !ctx) return;
    int32_t slot = (ctx->source_slot >= 0) ? ctx->source_slot : ctx->unit_slot;
    if (!valid_slot(b, slot)) return;
    ShUnit *u = &b->units[slot];
    if (!u->alive) return;

    for (int32_t i = 0; i < cr->grant_count; i++) {
        ShItemGrant *g = &cr->grants[i];
        if (g->active && g->unit_slot == slot && (g->spec.flags & SH_ITEM_FLAG_SP_ON_ATTACK)) {
            unit_gain_sp(b, u, g->spec.attack_sp);
        }
    }
}

static void hook_item_damaged(ShBattle *b, ShHookCtx *ctx, void *user_ctx) {
    ShContentRulesCtx *cr = (ShContentRulesCtx *)user_ctx;
    if (!b || !cr || !ctx || !(ctx->amount > 0.0) || ctx->dmg_type == SH_DMG_ELEMENTAL) return;
    if (!valid_slot(b, ctx->source_slot) || !valid_slot(b, ctx->target_slot)) return;
    ShUnit *t = &b->units[ctx->target_slot];
    if (t->side != SH_SIDE_ENEMY || !t->alive) return;

    for (int32_t i = 0; i < cr->grant_count; i++) {
        const ShItemGrant *g = &cr->grants[i];
        if (!g->active || g->unit_slot != ctx->source_slot || !(g->spec.flags & SH_ITEM_FLAG_ELEM_RIDER)) continue;
        double eamt = g->spec.elem_flat + ctx->amount * g->spec.elem_dmg_scale;
        if (eamt > 0.0) {
            sh_apply_element(b, ctx->source_slot, ctx->target_slot, g->spec.elem_id, eamt);
        }
    }
}

static void activate_item_grant(ShBattle *b, ShContentRulesCtx *cr, ShItemGrant *g) {
    if (!b || !cr || !g || !g->active || !valid_slot(b, g->unit_slot)) return;
    ShUnit *u = &b->units[g->unit_slot];
    const ShItemSpec *sp = &g->spec;

    /* 1. Stat buff */
    ShBuff bf;
    memset(&bf, 0, sizeof(bf));
    if (sp->atk_pct != 0.0)          { bf.add_mask |= (1u << SH_ADD_ATK_PCT);          bf.add_vals[SH_ADD_ATK_PCT] = sp->atk_pct; }
    if (sp->def_pct != 0.0)          { bf.add_mask |= (1u << SH_ADD_DEF_PCT);          bf.add_vals[SH_ADD_DEF_PCT] = sp->def_pct; }
    if (sp->hp_pct != 0.0)           { bf.add_mask |= (1u << SH_ADD_HP_PCT);           bf.add_vals[SH_ADD_HP_PCT] = sp->hp_pct; }
    if (sp->aspd != 0.0)             { bf.add_mask |= (1u << SH_ADD_ASPD);             bf.add_vals[SH_ADD_ASPD] = sp->aspd; }
    if (sp->res_flat != 0.0)         { bf.add_mask |= (1u << SH_ADD_RES_FLAT);         bf.add_vals[SH_ADD_RES_FLAT] = sp->res_flat; }
    if (sp->block_cnt != 0.0)        { bf.add_mask |= (1u << SH_ADD_BLOCK_CNT);        bf.add_vals[SH_ADD_BLOCK_CNT] = sp->block_cnt; }
    if (sp->range_extend != 0.0)     { bf.add_mask |= (1u << SH_ADD_RANGE_EXTEND);     bf.add_vals[SH_ADD_RANGE_EXTEND] = sp->range_extend; }
    if (sp->def_ignore_flat != 0.0)  { bf.add_mask |= (1u << SH_ADD_DEF_IGNORE_FLAT);  bf.add_vals[SH_ADD_DEF_IGNORE_FLAT] = sp->def_ignore_flat; }
    if (sp->def_ignore_pct != 0.0)   { bf.add_mask |= (1u << SH_ADD_DEF_IGNORE_PCT);   bf.add_vals[SH_ADD_DEF_IGNORE_PCT] = sp->def_ignore_pct; }
    if (sp->res_ignore_flat != 0.0)  { bf.add_mask |= (1u << SH_ADD_RES_IGNORE_FLAT);  bf.add_vals[SH_ADD_RES_IGNORE_FLAT] = sp->res_ignore_flat; }
    if (sp->res_ignore_pct != 0.0)   { bf.add_mask |= (1u << SH_ADD_RES_IGNORE_PCT);   bf.add_vals[SH_ADD_RES_IGNORE_PCT] = sp->res_ignore_pct; }
    if (sp->sp_recovery_flat != 0.0) { bf.add_mask |= (1u << SH_ADD_SP_RECOVERY_FLAT); bf.add_vals[SH_ADD_SP_RECOVERY_FLAT] = sp->sp_recovery_flat; }
    if (sp->dmg_mul > 0.0 && fabs(sp->dmg_mul - 1.0) > 1e-9) {
        bf.mul_mask |= (1u << SH_MUL_DMG_DEALT);
        bf.mul_vals[SH_MUL_DMG_DEALT] = sp->dmg_mul;
    }
    if (sp->redeploy_mul > 0.0 && fabs(sp->redeploy_mul - 1.0) > 1e-9) {
        bf.mul_mask |= (1u << SH_MUL_REDEPLOY);
        bf.mul_vals[SH_MUL_REDEPLOY] = sp->redeploy_mul;
    }
    if (bf.add_mask || bf.mul_mask) {
        uint32_t k = key_hash_fmt("item:stat", g->grant_id, g->unit_slot);
        add_passive_buff(b, u, k, &bf);
        scope_track_buff(g, k);
    }

    /* 2. Hook registrations into disposable scope */
    if (b->hooks) {
        ShHookBus *h = b->hooks;
        if (sp->flags & SH_ITEM_FLAG_KNIGHT_VOW) {
            scope_track_hook(g, sh_hooks_on(h, SH_HOOK_FATAL, hook_item_knight_vow, cr, SH_PRIO_KNIGHT_VOW, g->unit_slot, false));
        }
        if (sp->flags & SH_ITEM_FLAG_REVIVE_UNDYING) {
            if (!cr->undying_held_hooked) {
                cr->undying_held_hooked = true;
                sh_hooks_on(h, SH_HOOK_FATAL, hook_item_undying_held, cr, SH_PRIO_UNDYING_HELD, -1, false);
            }
            scope_track_hook(g, sh_hooks_on(h, SH_HOOK_FATAL, hook_item_revive_lock, cr, SH_PRIO_ITEM_REVIVE, g->unit_slot, false));
        }
        if (sp->flags & SH_ITEM_FLAG_M3_COCOON) {
            scope_track_hook(g, sh_hooks_on(h, SH_HOOK_DEATH, hook_item_m3_cocoon, cr, SH_PRIO_ITEM_RESPAWN, g->unit_slot, false));
        }
        if (sp->flags & SH_ITEM_FLAG_FLAT_REDUCE) {
            scope_track_hook(g, sh_hooks_on(h, SH_HOOK_HIT, hook_item_flat_reduce, cr, SH_PRIO_ITEM_FLAT_REDUCE, g->unit_slot, false));
        }
        if (sp->flags & SH_ITEM_FLAG_STEAM_HEART) {
            recalc_steam_heart(b, cr, g);
            if (!cr->steam_inval_hooked) {
                cr->steam_inval_hooked = true;
                sh_hooks_on(h, SH_HOOK_DEPLOY, hook_steam_invalidate, cr, 0, -1, false);
                sh_hooks_on(h, SH_HOOK_DEATH, hook_steam_invalidate, cr, 0, -1, false);
            }
        }
        if (sp->flags & (SH_ITEM_FLAG_SHIELD_ON_DEPLOY | SH_ITEM_FLAG_SP_ON_DEPLOY)) {
            scope_track_hook(g, sh_hooks_on(h, SH_HOOK_DEPLOY, hook_item_deploy, cr, 0, g->unit_slot, false));
        }
        if (sp->flags & SH_ITEM_FLAG_SP_ON_ATTACK) {
            scope_track_hook(g, sh_hooks_on(h, SH_HOOK_ATTACK, hook_item_attack, cr, 0, g->unit_slot, false));
        }
        if (sp->flags & SH_ITEM_FLAG_ELEM_RIDER) {
            scope_track_hook(g, sh_hooks_on(h, SH_HOOK_DAMAGED, hook_item_damaged, cr, 0, g->unit_slot, false));
        }
    }
}

int32_t sh_content_equip_item(ShBattle *b, ShContentRulesCtx *cr, int32_t unit_slot, const ShItemSpec *spec) {
    if (!cr || !spec || unit_slot < 0 || unit_slot >= SH_MAX_UNITS) return -1;
    if (cr->grant_count >= SH_CONTENT_MAX_ITEMS) return -1;

    ShItemGrant *g = &cr->grants[cr->grant_count++];
    memset(g, 0, sizeof(*g));
    g->active = true;
    g->grant_id = cr->next_grant_id++;
    g->unit_slot = unit_slot;
    g->spec = *spec;
    g->charges_left = (spec->respawn_charges > 0) ? spec->respawn_charges : 1;

    cr->unit_meta[unit_slot].equip_count++;
    if (spec->is_golden) cr->unit_meta[unit_slot].golden_equip_count++;
    cr->unit_meta[unit_slot].hammer_mask |= spec->hammer_bit;

    if (b && cr->items_installed) {
        activate_item_grant(b, cr, g);
    }
    return g->grant_id;
}

bool sh_content_item_dispose(ShBattle *b, ShContentRulesCtx *cr, int32_t grant_id) {
    if (!cr || grant_id <= 0) return false;
    for (int32_t i = 0; i < cr->grant_count; i++) {
        ShItemGrant *g = &cr->grants[i];
        if (!g->active || g->grant_id != grant_id) continue;
        g->active = false;
        if (b && b->hooks) {
            for (int32_t k = 0; k < g->hook_count; k++) sh_hooks_off(b->hooks, g->hook_ids[k]);
            for (int32_t k = 0; k < g->sched_count; k++) sh_sched_cancel(b->hooks, g->sched_ids[k]);
        }
        if (b && valid_slot(b, g->unit_slot)) {
            ShUnit *u = &b->units[g->unit_slot];
            for (int32_t k = 0; k < g->buff_count; k++) remove_buff_by_key(b, u, g->buff_keys[k]);
        }
        g->hook_count = 0;
        g->sched_count = 0;
        g->buff_count = 0;
        if (g->unit_slot >= 0 && g->unit_slot < SH_MAX_UNITS && cr->unit_meta[g->unit_slot].equip_count > 0) {
            cr->unit_meta[g->unit_slot].equip_count--;
            if (g->spec.is_golden && cr->unit_meta[g->unit_slot].golden_equip_count > 0) {
                cr->unit_meta[g->unit_slot].golden_equip_count--;
            }
        }
        return true;
    }
    return false;
}

void sh_content_install_items(ShBattle *b, ShContentRulesCtx *cr) {
    if (!b || !cr || !b->hooks || cr->items_installed) return;
    cr->items_installed = true;

    for (int32_t i = 0; i < cr->grant_count; i++) {
        if (cr->grants[i].active) {
            activate_item_grant(b, cr, &cr->grants[i]);
        }
    }
}

/* =========================================================================
 * PART 3: Garrisons (ADD_BOND, Layer Listeners, Weakness -10, Stat-Per-Layer)
 * ========================================================================= */

int32_t sh_content_add_garrison(ShContentRulesCtx *cr, const ShGarrisonSpec *spec) {
    if (!cr || !spec || cr->garrison_count >= SH_CONTENT_MAX_GARRISONS) return -1;
    int32_t idx = cr->garrison_count++;
    cr->garrisons[idx] = *spec;
    if (cr->garrisons[idx].check_cnt <= 0) cr->garrisons[idx].check_cnt = 1;
    if (cr->garrisons[idx].divide_num <= 0) cr->garrisons[idx].divide_num = 1;
    cr->garrisons[idx].last_steps = -1;
    return idx;
}

ShDmgType sh_content_weakness_type(const ShBattle *b, int32_t src_slot, int32_t dst_slot,
                                   double amount, ShDmgType cur_type,
                                   double def_ign_flat, double def_ign_pct,
                                   double res_ign_flat, double res_ign_pct) {
    if (!b || !valid_slot(b, dst_slot)) return cur_type;
    if (cur_type != SH_DMG_PHYS && cur_type != SH_DMG_ARTS) return cur_type;

    ShUnit *dst = &b->units[dst_slot];
    const ShUnitStats *ts = sh_unit_stats_fast(b, dst);
    const ShUnitStats *ss = valid_slot(b, src_slot) ? sh_unit_stats_fast(b, &b->units[src_slot]) : NULL;

    double df = def_ign_flat + (ss ? ss->def_ignore_flat : 0.0);
    double dp = def_ign_pct + (ss ? ss->def_ignore_pct : 0.0);
    double rf = res_ign_flat + (ss ? ss->res_ignore_flat : 0.0);
    double rp = res_ign_pct + (ss ? ss->res_ignore_pct : 0.0);

    double ph = sh_mitigate(amount, SH_DMG_PHYS, ts->def, ts->res, df, dp, rf, rp, 0.0);
    double ar_in = amount + (isfinite(ts->arts_attack_addition) ? ts->arts_attack_addition : 0.0);
    double ar = sh_mitigate(ar_in, SH_DMG_ARTS, ts->def, ts->res, df, dp, rf, rp, 0.0);

    if (ar > ph + 1e-9) return SH_DMG_ARTS;
    if (ph > ar + 1e-9) return SH_DMG_PHYS;
    return cur_type;
}

static void garrison_fire_layer(ShBattle *b, ShContentRulesCtx *cr, ShGarrisonSpec *g) {
    if (!b || !cr || !g || !valid_slot(b, g->unit_slot)) return;
    ShUnit *u = &b->units[g->unit_slot];
    if (!valid_player(b, u->player_idx)) return;
    g->counter++;
    int32_t need = g->check_cnt > 0 ? g->check_cnt : 1;
    if ((g->counter % need) != 0) return;

    int32_t amt = g->layer_amount > 0 ? g->layer_amount : 1;
    if (g->max_per_battle > 0) {
        int32_t rem = g->max_per_battle - g->added_total;
        if (rem <= 0) return;
        if (amt > rem) amt = rem;
    }

    int32_t added = sh_content_add_bond_layers(b, cr, u->player_idx, g->bond_id, amt, g->unit_slot, false);
    if (added > 0) {
        g->added_total += added;
        cr->garrison_layer_gains += added;
    }
}

static void apply_garrison_reader(ShBattle *b, ShContentRulesCtx *cr, ShGarrisonSpec *g) {
    if (!b || !cr || !g || !valid_slot(b, g->unit_slot)) return;
    ShUnit *u = &b->units[g->unit_slot];
    if (!valid_player(b, u->player_idx)) return;
    const ShPlayerBondState *ps = &cr->player_bonds[u->player_idx][g->bond_id];
    int32_t layers = ps->active ? ps->layers : 0;
    int32_t div = g->divide_num > 0 ? g->divide_num : 1;
    int32_t k = layers / div;
    if (k == g->last_steps) return;
    g->last_steps = k;

    uint32_t key = key_hash_fmt("gar:stat", g->garrison_id, g->unit_slot);
    if (k <= 0) {
        remove_buff_by_key(b, u, key);
        return;
    }

    ShBuff bf;
    memset(&bf, 0, sizeof(bf));
    if (g->kind == SH_GAR_STAT_BY_BOND) {
        if (g->atk_pct_per_step != 0.0) { bf.add_mask |= (1u << SH_ADD_ATK_PCT); bf.add_vals[SH_ADD_ATK_PCT] = g->atk_pct_per_step * (double)k; }
        if (g->def_pct_per_step != 0.0) { bf.add_mask |= (1u << SH_ADD_DEF_PCT); bf.add_vals[SH_ADD_DEF_PCT] = g->def_pct_per_step * (double)k; }
        if (g->hp_pct_per_step != 0.0)  { bf.add_mask |= (1u << SH_ADD_HP_PCT);  bf.add_vals[SH_ADD_HP_PCT] = g->hp_pct_per_step * (double)k; }
        if (g->aspd_per_step != 0.0)    { bf.add_mask |= (1u << SH_ADD_ASPD);    bf.add_vals[SH_ADD_ASPD] = g->aspd_per_step * (double)k; }
    } else if (g->kind == SH_GAR_RESPAWN_BY_BOND) {
        double rm = 1.0 + g->respawn_per_step * (double)k;
        if (rm < 0.0) rm = 0.0;
        bf.mul_mask = (1u << SH_MUL_REDEPLOY);
        bf.mul_vals[SH_MUL_REDEPLOY] = rm;
    }
    if (bf.add_mask || bf.mul_mask) {
        add_passive_buff(b, u, key, &bf);
    }
}

/* SH_HOOK_DAMAGE_CALCULATE prio -10: Adaptive Weakness Damage */
static void hook_garrison_weakness(ShBattle *b, ShHookCtx *ctx, void *user_ctx) {
    ShContentRulesCtx *cr = (ShContentRulesCtx *)user_ctx;
    if (!b || !cr || !ctx) return;
    if (!valid_slot(b, ctx->source_slot) || !valid_slot(b, ctx->target_slot)) return;
    if (b->units[ctx->target_slot].side != SH_SIDE_ENEMY) return;
    if (ctx->dmg_type != SH_DMG_PHYS && ctx->dmg_type != SH_DMG_ARTS) return;

    bool has_weakness = false;
    for (int32_t i = 0; i < cr->garrison_count; i++) {
        if (cr->garrisons[i].kind == SH_GAR_WEAKNESS && cr->garrisons[i].unit_slot == ctx->source_slot) {
            has_weakness = true;
            break;
        }
    }
    if (!has_weakness) return;

    ShDmgType next = sh_content_weakness_type(b, ctx->source_slot, ctx->target_slot,
                                              ctx->amount, ctx->dmg_type,
                                              ctx->def_ign_flat, ctx->def_ign_pct,
                                              ctx->res_ign_flat, ctx->res_ign_pct);
    if (next != ctx->dmg_type) {
        ctx->dmg_type = next;
        cr->weakness_switches++;
    }
}

static void hook_garrison_skill_start(ShBattle *b, ShHookCtx *ctx, void *user_ctx) {
    ShContentRulesCtx *cr = (ShContentRulesCtx *)user_ctx;
    if (!b || !cr || !ctx) return;
    int32_t slot = (ctx->unit_slot >= 0) ? ctx->unit_slot : ctx->source_slot;
    for (int32_t i = 0; i < cr->garrison_count; i++) {
        if (cr->garrisons[i].kind == SH_GAR_LAYER_SKILL_START && cr->garrisons[i].unit_slot == slot) {
            garrison_fire_layer(b, cr, &cr->garrisons[i]);
        }
    }
}

static void hook_garrison_kill(ShBattle *b, ShHookCtx *ctx, void *user_ctx) {
    ShContentRulesCtx *cr = (ShContentRulesCtx *)user_ctx;
    if (!b || !cr || !ctx) return;
    int32_t slot = (ctx->credit_slot >= 0) ? ctx->credit_slot : ctx->source_slot;
    for (int32_t i = 0; i < cr->garrison_count; i++) {
        if (cr->garrisons[i].kind == SH_GAR_LAYER_KILL && cr->garrisons[i].unit_slot == slot) {
            garrison_fire_layer(b, cr, &cr->garrisons[i]);
        }
    }
}

static void hook_garrison_death(ShBattle *b, ShHookCtx *ctx, void *user_ctx) {
    ShContentRulesCtx *cr = (ShContentRulesCtx *)user_ctx;
    if (!b || !cr || !ctx) return;
    int32_t slot = (ctx->unit_slot >= 0) ? ctx->unit_slot : ctx->target_slot;
    for (int32_t i = 0; i < cr->garrison_count; i++) {
        if (cr->garrisons[i].kind == SH_GAR_LAYER_DEATH && cr->garrisons[i].unit_slot == slot) {
            garrison_fire_layer(b, cr, &cr->garrisons[i]);
        }
    }
}

static void hook_garrison_ammo_used(ShBattle *b, ShHookCtx *ctx, void *user_ctx) {
    ShContentRulesCtx *cr = (ShContentRulesCtx *)user_ctx;
    if (!b || !cr || !ctx) return;
    int32_t slot = (ctx->unit_slot >= 0) ? ctx->unit_slot : ctx->source_slot;
    for (int32_t i = 0; i < cr->garrison_count; i++) {
        if (cr->garrisons[i].kind == SH_GAR_LAYER_AMMO_USED && cr->garrisons[i].unit_slot == slot) {
            garrison_fire_layer(b, cr, &cr->garrisons[i]);
        }
    }
}

static void hook_garrison_status_applied(ShBattle *b, ShHookCtx *ctx, void *user_ctx) {
    ShContentRulesCtx *cr = (ShContentRulesCtx *)user_ctx;
    if (!b || !cr || !ctx || !ctx->entered) return;
    for (int32_t i = 0; i < cr->garrison_count; i++) {
        ShGarrisonSpec *g = &cr->garrisons[i];
        if (g->kind != SH_GAR_LAYER_STATUS_APPLIED) continue;
        if (g->watch_status != SH_STATUS_NONE && g->watch_status != ctx->status) continue;
        garrison_fire_layer(b, cr, g);
    }
}

static void hook_garrison_deploy(ShBattle *b, ShHookCtx *ctx, void *user_ctx) {
    ShContentRulesCtx *cr = (ShContentRulesCtx *)user_ctx;
    if (!b || !cr || !ctx) return;
    int32_t slot = (ctx->unit_slot >= 0) ? ctx->unit_slot : ctx->target_slot;
    for (int32_t i = 0; i < cr->garrison_count; i++) {
        if (cr->garrisons[i].kind == SH_GAR_LAYER_DEPLOY && cr->garrisons[i].unit_slot == slot) {
            garrison_fire_layer(b, cr, &cr->garrisons[i]);
        }
    }
}

static void hook_garrison_layers_changed(ShBattle *b, ShHookCtx *ctx, void *user_ctx) {
    (void)ctx;
    ShContentRulesCtx *cr = (ShContentRulesCtx *)user_ctx;
    if (!b || !cr) return;
    for (int32_t i = 0; i < cr->garrison_count; i++) {
        ShGarrisonSpec *g = &cr->garrisons[i];
        if (g->kind == SH_GAR_STAT_BY_BOND || g->kind == SH_GAR_RESPAWN_BY_BOND) {
            apply_garrison_reader(b, cr, g);
        }
    }
}

static bool unit_already_has_garrison_id(const ShContentRulesCtx *cr, int32_t slot, int32_t gid) {
    for (int32_t i = 0; i < cr->garrison_count; i++) {
        if (cr->garrisons[i].unit_slot == slot && cr->garrisons[i].garrison_id == gid) return true;
    }
    return false;
}

static void resolve_add_bond_garrisons(ShBattle *b, ShContentRulesCtx *cr) {
    int32_t orig_count = cr->garrison_count;
    for (int32_t i = 0; i < orig_count; i++) {
        ShGarrisonSpec src = cr->garrisons[i];
        if (src.kind != SH_GAR_ADD_BOND || !valid_slot(b, src.unit_slot)) continue;
        const ShUnit *u = &b->units[src.unit_slot];
        int32_t p = u->player_idx;

        int32_t targets[SH_MAX_ALLIES];
        int32_t tn = 0;

        int32_t dr = 0, dc = 0;
        sh_dir_vec((ShDir)u->dir, &dr, &dc);
        int32_t fr = u->home_r + dr;
        int32_t fc = u->home_c + dc;

        if (src.grant_target == SH_GAR_TGT_ALL_OWN) {
            for (int32_t j = 0; j < b->ally_count && tn < SH_MAX_ALLIES; j++) {
                int32_t s = b->ally_slots[j];
                if (unit_is_op(&b->units[s]) && b->units[s].player_idx == p) targets[tn++] = s;
            }
        } else if (src.grant_target == SH_GAR_TGT_RIGHTMOST_ROW) {
            int32_t best = -1;
            int32_t best_c = -999999;
            for (int32_t j = 0; j < b->ally_count; j++) {
                int32_t s = b->ally_slots[j];
                const ShUnit *a = &b->units[s];
                if (!unit_is_op(a) || a->player_idx != p || a->home_r != u->home_r) continue;
                int32_t col = (valid_player(b, p) && b->players[p].mirror) ? -a->home_c : a->home_c;
                if (best < 0 || col > best_c) { best = s; best_c = col; }
            }
            if (best >= 0) targets[tn++] = best;
        } else {
            if (src.grant_target == SH_GAR_TGT_SELF_AND_FRONT) targets[tn++] = src.unit_slot;
            for (int32_t j = 0; j < b->ally_count; j++) {
                int32_t s = b->ally_slots[j];
                const ShUnit *a = &b->units[s];
                if (unit_is_op(a) && a->player_idx == p && a->home_r == fr && a->home_c == fc) {
                    targets[tn++] = s;
                    break;
                }
            }
        }

        for (int32_t t = 0; t < tn; t++) {
            int32_t tslot = targets[t];
            if (unit_already_has_garrison_id(cr, tslot, src.grant_garrison_id)) continue;
            ShGarrisonSpec ng;
            memset(&ng, 0, sizeof(ng));
            ng.garrison_id = src.grant_garrison_id;
            ng.unit_slot = tslot;
            ng.kind = src.grant_kind;
            ng.bond_id = src.grant_bond_id;
            ng.layer_amount = src.grant_layer_amount > 0 ? src.grant_layer_amount : 1;
            ng.max_per_battle = src.grant_max_per_battle;
            ng.check_cnt = 1;
            ng.divide_num = 1;
            sh_content_add_garrison(cr, &ng);
        }
    }
}

void sh_content_install_garrisons(ShBattle *b, ShContentRulesCtx *cr) {
    if (!b || !cr || !b->hooks || cr->garrisons_installed) return;
    cr->garrisons_installed = true;

    resolve_add_bond_garrisons(b, cr);

    bool need_skill = false, need_kill = false, need_death = false;
    bool need_ammo = false, need_status = false, need_deploy = false;
    bool need_weakness = false, need_reader = false;

    for (int32_t i = 0; i < cr->garrison_count; i++) {
        ShGarrisonSpec *g = &cr->garrisons[i];
        switch (g->kind) {
            case SH_GAR_LAYER_SKILL_START:    need_skill = true; break;
            case SH_GAR_LAYER_KILL:           need_kill = true; break;
            case SH_GAR_LAYER_DEATH:          need_death = true; break;
            case SH_GAR_LAYER_AMMO_USED:      need_ammo = true; break;
            case SH_GAR_LAYER_STATUS_APPLIED: need_status = true; break;
            case SH_GAR_LAYER_DEPLOY:         need_deploy = true; break;
            case SH_GAR_WEAKNESS:             need_weakness = true; break;
            case SH_GAR_STAT_BY_BOND:
            case SH_GAR_RESPAWN_BY_BOND:
                need_reader = true;
                apply_garrison_reader(b, cr, g);
                break;
            default: break;
        }
    }

    ShHookBus *h = b->hooks;
    if (need_skill)    sh_hooks_on(h, SH_HOOK_SKILL_START, hook_garrison_skill_start, cr, 0, -1, false);
    if (need_kill)     sh_hooks_on(h, SH_HOOK_KILL, hook_garrison_kill, cr, 0, -1, false);
    if (need_death)    sh_hooks_on(h, SH_HOOK_DEATH, hook_garrison_death, cr, 0, -1, false);
    if (need_ammo)     sh_hooks_on(h, SH_HOOK_AMMO_USED, hook_garrison_ammo_used, cr, 0, -1, false);
    if (need_status)   sh_hooks_on(h, SH_HOOK_STATUS_APPLIED, hook_garrison_status_applied, cr, 0, -1, false);
    if (need_deploy)   sh_hooks_on(h, SH_HOOK_DEPLOY, hook_garrison_deploy, cr, 0, -1, false);
    if (need_weakness) sh_hooks_on(h, SH_HOOK_DAMAGE_CALCULATE, hook_garrison_weakness, cr, SH_PRIO_WEAKNESS_CALC, -1, false);
    if (need_reader)   sh_hooks_on(h, SH_HOOK_BOND_LAYERS_CHANGED, hook_garrison_layers_changed, cr, 0, -1, false);
}

/* =========================================================================
 * PART 4: Bands (IN_BATTLE + PRIO_BAND_REVIVE = 12)
 * ========================================================================= */

void sh_content_set_band(ShContentRulesCtx *cr, int32_t player_idx, const ShBandSpec *spec) {
    if (!cr || !spec || player_idx < 0 || player_idx >= SH_MAX_PLAYERS) return;
    cr->bands[player_idx] = *spec;
    cr->bands[player_idx].player_idx = player_idx;
}

/* SH_HOOK_DEATH prio 12: Ermengarde band revive */
static void hook_band_revive(ShBattle *b, ShHookCtx *ctx, void *user_ctx) {
    ShContentRulesCtx *cr = (ShContentRulesCtx *)user_ctx;
    if (!b || !cr || !ctx || ctx->prevented) return;
    int32_t slot = (ctx->unit_slot >= 0) ? ctx->unit_slot : ctx->target_slot;
    if (!valid_slot(b, slot)) return;
    ShUnit *u = &b->units[slot];
    if (!unit_is_op(u) || u->alive || !valid_player(b, u->player_idx)) return;

    ShBandSpec *bd = &cr->bands[u->player_idx];
    if (bd->kind != SH_BAND_ERMENGARDE) return;
    int32_t max_rev = (bd->max_respawn_cnt > 0) ? bd->max_respawn_cnt : 3;
    if (bd->revives_used >= max_rev) return;

    if (sh_content_revive_unit_now(b, slot)) {
        bd->revives_used++;
        ctx->prevented = true;
        log_revive(cr, SH_REVIVE_BAND);
    }
}

/* SH_HOOK_DEATH prio 0: Clemensa layers & Kalisha ATK stacks */
static void hook_band_death_other(ShBattle *b, ShHookCtx *ctx, void *user_ctx) {
    ShContentRulesCtx *cr = (ShContentRulesCtx *)user_ctx;
    if (!b || !cr || !ctx) return;
    int32_t slot = (ctx->unit_slot >= 0) ? ctx->unit_slot : ctx->target_slot;
    if (!valid_slot(b, slot)) return;
    ShUnit *u = &b->units[slot];
    if (!unit_is_op(u) || !valid_player(b, u->player_idx)) return;
    int32_t p = u->player_idx;
    ShBandSpec *bd = &cr->bands[p];

    if (bd->kind == SH_BAND_CLEMENSA && unit_has_bond(cr, slot, bd->bond_id)) {
        int32_t n = cr->unit_meta[slot].tier > 0 ? cr->unit_meta[slot].tier : 1;
        sh_content_add_bond_layers(b, cr, p, bd->bond_id, n, slot, true);
    } else if (bd->kind == SH_BAND_KALISHA && bd->atk_pct > 0.0) {
        int32_t cap = bd->max_stacks > 0 ? bd->max_stacks : 10;
        if (bd->kalisha_stacks < cap) bd->kalisha_stacks++;
        uint32_t k = key_hash_fmt("band:kalisha", p, 0);
        for (int32_t i = 0; i < b->ally_count; i++) {
            int32_t aslot = b->ally_slots[i];
            ShUnit *a = &b->units[aslot];
            if (aslot == slot || a->player_idx != p || !unit_on_field(a)) continue;
            ShBuff bf;
            memset(&bf, 0, sizeof(bf));
            bf.key_hash = k;
            bf.duration = INFINITY;
            bf.stacks = 1;
            bf.max_stacks = 1;
            bf.refresh = SH_REFRESH_REPLACE;
            bf.add_mask = (1u << SH_ADD_ATK_PCT);
            bf.add_vals[SH_ADD_ATK_PCT] = bd->atk_pct * (double)bd->kalisha_stacks;
            sh_unit_add_buff(b, a, &bf);
        }
    }
}

/* SH_HOOK_HIT prio 5: Chen band weakness retype */
static void hook_band_chen_hit(ShBattle *b, ShHookCtx *ctx, void *user_ctx) {
    ShContentRulesCtx *cr = (ShContentRulesCtx *)user_ctx;
    if (!b || !cr || !ctx || ctx->cancel) return;
    if (!valid_slot(b, ctx->source_slot) || !valid_slot(b, ctx->target_slot)) return;
    ShUnit *s = &b->units[ctx->source_slot];
    if (!unit_is_op(s) || !valid_player(b, s->player_idx)) return;
    if (cr->bands[s->player_idx].kind != SH_BAND_CHEN) return;
    if (b->units[ctx->target_slot].side != SH_SIDE_ENEMY) return;

    ShDmgType next = sh_content_weakness_type(b, ctx->source_slot, ctx->target_slot,
                                              ctx->amount, ctx->dmg_type,
                                              ctx->def_ign_flat, ctx->def_ign_pct,
                                              ctx->res_ign_flat, ctx->res_ign_pct);
    if (next != ctx->dmg_type) {
        ctx->dmg_type = next;
        cr->weakness_switches++;
    }
}

/* SH_HOOK_DEPLOY: Emperor uncapped redeploy multiplier */
static void hook_band_deploy(ShBattle *b, ShHookCtx *ctx, void *user_ctx) {
    ShContentRulesCtx *cr = (ShContentRulesCtx *)user_ctx;
    if (!b || !cr || !ctx) return;
    int32_t slot = (ctx->unit_slot >= 0) ? ctx->unit_slot : ctx->target_slot;
    if (!valid_slot(b, slot)) return;
    ShUnit *u = &b->units[slot];
    if (!unit_is_op(u) || !valid_player(b, u->player_idx)) return;
    const ShBandSpec *bd = &cr->bands[u->player_idx];
    if (bd->kind == SH_BAND_EMPEROR && bd->redeploy_mul > 0.0 && fabs(bd->redeploy_mul - 1.0) > 1e-9) {
        ShBuff bf;
        memset(&bf, 0, sizeof(bf));
        bf.key_hash = key_hash_fmt("band:emperor", u->player_idx, slot);
        bf.duration = INFINITY;
        bf.stacks = 1;
        bf.max_stacks = 1000000;
        bf.refresh = SH_REFRESH_STACK;
        bf.persist = true;
        bf.mul_mask = (1u << SH_MUL_REDEPLOY);
        bf.mul_vals[SH_MUL_REDEPLOY] = bd->redeploy_mul;
        sh_unit_add_buff(b, u, &bf);
    }
}

/* SH_HOOK_SKILL_END: Humus adjacent SP grant */
static void hook_band_skill_end(ShBattle *b, ShHookCtx *ctx, void *user_ctx) {
    ShContentRulesCtx *cr = (ShContentRulesCtx *)user_ctx;
    if (!b || !cr || !ctx) return;
    int32_t slot = (ctx->unit_slot >= 0) ? ctx->unit_slot : ctx->source_slot;
    if (!valid_slot(b, slot)) return;
    ShUnit *u = &b->units[slot];
    if (!unit_is_op(u) || !u->ground || !unit_on_field(u) || !valid_player(b, u->player_idx)) return;
    const ShBandSpec *bd = &cr->bands[u->player_idx];
    if (bd->kind != SH_BAND_HUMUS || !(bd->sp_amount > 0.0)) return;

    int32_t cands[4];
    int32_t cn = 0;
    for (int32_t i = 0; i < b->ally_count && cn < 4; i++) {
        int32_t aslot = b->ally_slots[i];
        if (aslot == slot) continue;
        ShUnit *a = &b->units[aslot];
        if (!unit_is_op(a) || !unit_on_field(a) || !a->has_skill) continue;
        int32_t manh = abs((int)a->tile_r - (int)u->tile_r) + abs((int)a->tile_c - (int)u->tile_c);
        if (manh == 1) cands[cn++] = aslot;
    }
    if (cn > 0) {
        int32_t pick = cands[sh_rng_int(&b->rng, cn)];
        unit_gain_sp(b, &b->units[pick], bd->sp_amount);
    }
}

static void apply_band_static_buffs(ShBattle *b, ShContentRulesCtx *cr, int32_t p) {
    const ShBandSpec *bd = &cr->bands[p];
    if (bd->kind == SH_BAND_NONE) return;

    if (bd->kind == SH_BAND_AMIYA) {
        int32_t active_n = 0;
        for (int32_t bond = 0; bond < SH_BOND_COUNT; bond++) {
            if (cr->player_bonds[p][bond].active) active_n++;
        }
        if (active_n >= bd->bond_threshold && (bd->atk_pct != 0.0 || bd->hp_pct != 0.0)) {
            ShBuff bf;
            memset(&bf, 0, sizeof(bf));
            if (bd->atk_pct != 0.0) { bf.add_mask |= (1u << SH_ADD_ATK_PCT); bf.add_vals[SH_ADD_ATK_PCT] = bd->atk_pct; }
            if (bd->hp_pct != 0.0)  { bf.add_mask |= (1u << SH_ADD_HP_PCT);  bf.add_vals[SH_ADD_HP_PCT] = bd->hp_pct; }
            uint32_t k = key_hash_fmt("band:amiya", p, 0);
            for (int32_t i = 0; i < b->ally_count; i++) {
                ShUnit *u = &b->units[b->ally_slots[i]];
                if (unit_is_op(u) && u->player_idx == p) add_passive_buff(b, u, k, &bf);
            }
        }
    } else if (bd->kind == SH_BAND_GENERIC_STAT) {
        ShBuff bf;
        memset(&bf, 0, sizeof(bf));
        if (bd->atk_pct != 0.0) { bf.add_mask |= (1u << SH_ADD_ATK_PCT); bf.add_vals[SH_ADD_ATK_PCT] = bd->atk_pct; }
        if (bd->def_pct != 0.0) { bf.add_mask |= (1u << SH_ADD_DEF_PCT); bf.add_vals[SH_ADD_DEF_PCT] = bd->def_pct; }
        if (bd->hp_pct != 0.0)  { bf.add_mask |= (1u << SH_ADD_HP_PCT);  bf.add_vals[SH_ADD_HP_PCT] = bd->hp_pct; }
        if (bd->aspd != 0.0)    { bf.add_mask |= (1u << SH_ADD_ASPD);    bf.add_vals[SH_ADD_ASPD] = bd->aspd; }
        if (bf.add_mask) {
            uint32_t k = key_hash_fmt("band:stat", p, 0);
            for (int32_t i = 0; i < b->ally_count; i++) {
                ShUnit *u = &b->units[b->ally_slots[i]];
                if (unit_is_op(u) && u->player_idx == p) add_passive_buff(b, u, k, &bf);
            }
        }
    } else if (bd->kind == SH_BAND_IOLETTA) {
        int32_t elites = 0;
        for (int32_t i = 0; i < b->ally_count; i++) {
            int32_t s = b->ally_slots[i];
            if (unit_is_op(&b->units[s]) && b->units[s].player_idx == p && cr->unit_meta[s].is_elite) elites++;
        }
        if (elites > 0 && (bd->atk_pct != 0.0 || bd->hp_pct != 0.0)) {
            ShBuff bf;
            memset(&bf, 0, sizeof(bf));
            if (bd->atk_pct != 0.0) { bf.add_mask |= (1u << SH_ADD_ATK_PCT); bf.add_vals[SH_ADD_ATK_PCT] = bd->atk_pct * (double)elites; }
            if (bd->hp_pct != 0.0)  { bf.add_mask |= (1u << SH_ADD_HP_PCT);  bf.add_vals[SH_ADD_HP_PCT] = bd->hp_pct * (double)elites; }
            uint32_t k = key_hash_fmt("band:ioletta", p, 0);
            for (int32_t i = 0; i < b->ally_count; i++) {
                int32_t s = b->ally_slots[i];
                if (unit_is_op(&b->units[s]) && b->units[s].player_idx == p && cr->unit_meta[s].is_elite) {
                    add_passive_buff(b, &b->units[s], k, &bf);
                }
            }
        }
    } else if (bd->kind == SH_BAND_DUSK && bd->atk_pct != 0.0) {
        uint32_t k = key_hash_fmt("band:dusk", p, 0);
        for (int32_t i = 0; i < b->ally_count; i++) {
            int32_t s = b->ally_slots[i];
            if (!unit_is_op(&b->units[s]) || b->units[s].player_idx != p) continue;
            int32_t cid = cr->unit_meta[s].base_chess_id;
            int32_t same = 0;
            for (int32_t j = 0; j < b->ally_count; j++) {
                int32_t s2 = b->ally_slots[j];
                if (unit_is_op(&b->units[s2]) && b->units[s2].player_idx == p &&
                    cr->unit_meta[s2].base_chess_id == cid) same++;
            }
            if (same >= 2) {
                ShBuff bf;
                memset(&bf, 0, sizeof(bf));
                bf.add_mask = (1u << SH_ADD_ATK_PCT);
                bf.add_vals[SH_ADD_ATK_PCT] = bd->atk_pct;
                add_passive_buff(b, &b->units[s], k, &bf);
            }
        }
    }
}

void sh_content_install_bands(ShBattle *b, ShContentRulesCtx *cr) {
    if (!b || !cr || !b->hooks || cr->bands_installed) return;
    cr->bands_installed = true;

    bool need_revive = false, need_death = false, need_chen = false;
    bool need_deploy = false, need_skill_end = false;

    for (int32_t p = 0; p < b->player_count && p < SH_MAX_PLAYERS; p++) {
        apply_band_static_buffs(b, cr, p);
        switch (cr->bands[p].kind) {
            case SH_BAND_ERMENGARDE: need_revive = true; break;
            case SH_BAND_CLEMENSA:
            case SH_BAND_KALISHA:    need_death = true; break;
            case SH_BAND_CHEN:       need_chen = true; break;
            case SH_BAND_EMPEROR:    need_deploy = true; break;
            case SH_BAND_HUMUS:      need_skill_end = true; break;
            default: break;
        }
    }

    ShHookBus *h = b->hooks;
    if (need_revive)    sh_hooks_on(h, SH_HOOK_DEATH, hook_band_revive, cr, SH_PRIO_BAND_REVIVE, -1, false);
    if (need_death)     sh_hooks_on(h, SH_HOOK_DEATH, hook_band_death_other, cr, 0, -1, false);
    if (need_chen)      sh_hooks_on(h, SH_HOOK_HIT, hook_band_chen_hit, cr, SH_PRIO_BAND_CHEN_WEAKNESS, -1, false);
    if (need_deploy)    sh_hooks_on(h, SH_HOOK_DEPLOY, hook_band_deploy, cr, 0, -1, false);
    if (need_skill_end) sh_hooks_on(h, SH_HOOK_SKILL_END, hook_band_skill_end, cr, 0, -1, false);
}

/* =========================================================================
 * PART 5: Tactical Choices (sh_content_install_choices)
 * ========================================================================= */

int32_t sh_content_add_choice(ShContentRulesCtx *cr, const ShChoiceSpec *spec) {
    if (!cr || !spec || cr->choice_count >= SH_CONTENT_MAX_CHOICES) return -1;
    int32_t idx = cr->choice_count++;
    cr->choices[idx] = *spec;
    return idx;
}

static int32_t max_row_ops_for_player(const ShBattle *b, int32_t p) {
    int32_t counts[SH_ROWS];
    memset(counts, 0, sizeof(counts));
    int32_t best = 0;
    for (int32_t i = 0; i < b->ally_count; i++) {
        const ShUnit *u = &b->units[b->ally_slots[i]];
        if (!unit_is_op(u) || u->player_idx != p || !unit_on_field(u)) continue;
        if (u->tile_r >= 0 && u->tile_r < SH_ROWS) {
            counts[u->tile_r]++;
            if (counts[u->tile_r] > best) best = counts[u->tile_r];
        }
    }
    return best;
}

static void apply_choice_op_buffs(ShBattle *b, ShContentRulesCtx *cr, int32_t idx) {
    ShChoiceSpec *c = &cr->choices[idx];
    if (!c->prep_ok) return;
    if (c->same_row_min > 0 && max_row_ops_for_player(b, c->player_idx) < c->same_row_min) {
        c->gate_passed = false;
        return;
    }
    c->gate_passed = true;

    if (c->kind != SH_CHOICE_OP_STAT && c->kind != SH_CHOICE_RESPAWN_MUL) return;

    ShBuff bf;
    memset(&bf, 0, sizeof(bf));
    if (c->atk_pct != 0.0)         { bf.add_mask |= (1u << SH_ADD_ATK_PCT);         bf.add_vals[SH_ADD_ATK_PCT] = c->atk_pct; }
    if (c->def_pct != 0.0)         { bf.add_mask |= (1u << SH_ADD_DEF_PCT);         bf.add_vals[SH_ADD_DEF_PCT] = c->def_pct; }
    if (c->hp_pct != 0.0)          { bf.add_mask |= (1u << SH_ADD_HP_PCT);          bf.add_vals[SH_ADD_HP_PCT] = c->hp_pct; }
    if (c->aspd != 0.0)            { bf.add_mask |= (1u << SH_ADD_ASPD);            bf.add_vals[SH_ADD_ASPD] = c->aspd; }
    if (c->def_ignore_flat != 0.0) { bf.add_mask |= (1u << SH_ADD_DEF_IGNORE_FLAT); bf.add_vals[SH_ADD_DEF_IGNORE_FLAT] = c->def_ignore_flat; }
    if (c->def_ignore_pct != 0.0)  { bf.add_mask |= (1u << SH_ADD_DEF_IGNORE_PCT);  bf.add_vals[SH_ADD_DEF_IGNORE_PCT] = c->def_ignore_pct; }
    if (c->res_ignore_flat != 0.0) { bf.add_mask |= (1u << SH_ADD_RES_IGNORE_FLAT); bf.add_vals[SH_ADD_RES_IGNORE_FLAT] = c->res_ignore_flat; }
    if (c->res_ignore_pct != 0.0)  { bf.add_mask |= (1u << SH_ADD_RES_IGNORE_PCT);  bf.add_vals[SH_ADD_RES_IGNORE_PCT] = c->res_ignore_pct; }
    if (c->dmg_mul > 0.0 && fabs(c->dmg_mul - 1.0) > 1e-9) {
        bf.mul_mask |= (1u << SH_MUL_DMG_DEALT);
        bf.mul_vals[SH_MUL_DMG_DEALT] = c->dmg_mul;
    }
    if (c->kind == SH_CHOICE_RESPAWN_MUL && c->redeploy_mul >= 0.0 && fabs(c->redeploy_mul - 1.0) > 1e-9) {
        bf.mul_mask |= (1u << SH_MUL_REDEPLOY);
        bf.mul_vals[SH_MUL_REDEPLOY] = c->redeploy_mul;
    }
    if (!bf.add_mask && !bf.mul_mask) return;

    uint32_t k = key_hash_fmt("choice:op", c->choice_id, idx);
    for (int32_t i = 0; i < b->ally_count; i++) {
        ShUnit *u = &b->units[b->ally_slots[i]];
        if (unit_is_op(u) && u->player_idx == c->player_idx) {
            add_passive_buff(b, u, k, &bf);
        }
    }
}

static void sync_flawless_for_unit(ShBattle *b, ShContentRulesCtx *cr, ShUnit *u) {
    if (!b || !cr || !unit_is_op(u)) return;
    const ShUnitStats *s = sh_unit_stats_fast(b, u);
    bool full = unit_on_field(u) && u->hp >= s->max_hp - 1e-6;
    for (int32_t i = 0; i < cr->choice_count; i++) {
        const ShChoiceSpec *c = &cr->choices[i];
        if (c->kind != SH_CHOICE_FLAWLESS || !c->prep_ok || c->player_idx != u->player_idx) continue;
        uint32_t k = key_hash_fmt("choice:flawless", c->choice_id, i);
        bool has = sh_unit_find_buff(b, u, k) >= 0;
        if (full && !has) {
            ShBuff bf;
            memset(&bf, 0, sizeof(bf));
            bf.key_hash = k;
            bf.duration = INFINITY;
            bf.stacks = 1;
            bf.max_stacks = 1;
            bf.refresh = SH_REFRESH_REPLACE;
            if (c->atk_pct != 0.0) { bf.add_mask |= (1u << SH_ADD_ATK_PCT); bf.add_vals[SH_ADD_ATK_PCT] = c->atk_pct; }
            if (c->def_pct != 0.0) { bf.add_mask |= (1u << SH_ADD_DEF_PCT); bf.add_vals[SH_ADD_DEF_PCT] = c->def_pct; }
            sh_unit_add_buff(b, u, &bf);
        } else if (!full && has) {
            remove_buff_by_key(b, u, k);
        }
    }
}

static void hook_choice_battle_start(ShBattle *b, ShHookCtx *ctx, void *user_ctx) {
    (void)ctx;
    ShContentRulesCtx *cr = (ShContentRulesCtx *)user_ctx;
    if (!b || !cr) return;
    for (int32_t i = 0; i < cr->choice_count; i++) {
        apply_choice_op_buffs(b, cr, i);
    }
    for (int32_t i = 0; i < b->ally_count; i++) {
        sync_flawless_for_unit(b, cr, &b->units[b->ally_slots[i]]);
    }
}

static void hook_choice_damaged(ShBattle *b, ShHookCtx *ctx, void *user_ctx) {
    ShContentRulesCtx *cr = (ShContentRulesCtx *)user_ctx;
    if (!b || !cr || !ctx) return;
    int32_t tslot = ctx->target_slot;
    if (!valid_slot(b, tslot)) return;
    ShUnit *t = &b->units[tslot];
    if (t->side != SH_SIDE_ALLY || (t->kind != SH_KIND_OP && t->kind != SH_KIND_TOKEN)) return;

    /* Self-heal on damaged (自愈) */
    if (ctx->amount > 0.0 && ctx->dmg_type != SH_DMG_ELEMENTAL && t->alive && t->deployed && t->hp > 0.0) {
        const ShUnitStats *ts = sh_unit_stats_fast(b, t);
        if (!(ts->flags & SH_FLAG_NO_HEAL)) {
            double total_heal = 0.0;
            for (int32_t i = 0; i < cr->choice_count; i++) {
                const ShChoiceSpec *c = &cr->choices[i];
                if (c->kind == SH_CHOICE_SELF_HEAL_ON_DMG && c->prep_ok && c->player_idx == t->player_idx) {
                    total_heal += c->heal_value;
                }
            }
            if (total_heal > 0.0) {
                double healed = sh_heal_unit(b, -1, tslot, total_heal, false);
                if (healed > 0.0) {
                    cr->choice_heal_procs++;
                    cr->choice_heal_total += healed;
                }
            }
        }
    }

    /* Flawless check */
    if (t->kind == SH_KIND_OP) sync_flawless_for_unit(b, cr, t);
}

static void hook_choice_tick(ShBattle *b, ShHookCtx *ctx, void *user_ctx) {
    (void)ctx;
    ShContentRulesCtx *cr = (ShContentRulesCtx *)user_ctx;
    if (!b || !cr) return;
    for (int32_t i = 0; i < b->ally_count; i++) {
        sync_flawless_for_unit(b, cr, &b->units[b->ally_slots[i]]);
    }
}

static void hook_choice_enemy_spawn(ShBattle *b, ShHookCtx *ctx, void *user_ctx) {
    ShContentRulesCtx *cr = (ShContentRulesCtx *)user_ctx;
    if (!b || !cr || !ctx) return;
    int32_t eslot = (ctx->unit_slot >= 0) ? ctx->unit_slot : ctx->target_slot;
    if (!valid_slot(b, eslot)) return;
    ShUnit *e = &b->units[eslot];
    if (e->side != SH_SIDE_ENEMY || !e->alive) return;

    int32_t p = (e->player_idx >= 0) ? e->player_idx : 0;
    const ShUnitBase *eb = sh_unit_base_ro(b, e);
    int32_t rank = eb ? (int32_t)eb->rank : (int32_t)SH_RANK_NORMAL;

    for (int32_t i = 0; i < cr->choice_count; i++) {
        const ShChoiceSpec *c = &cr->choices[i];
        if (c->kind != SH_CHOICE_ENEMY_SCALE || !c->prep_ok || c->player_idx != p) continue;
        if (c->target_rank >= 0 && c->target_rank != rank) continue;

        ShBuff bf;
        memset(&bf, 0, sizeof(bf));
        if (c->enemy_atk_mul > 0.0 && fabs(c->enemy_atk_mul - 1.0) > 1e-9)   { bf.mul_mask |= (1u << SH_MUL_ATK);  bf.mul_vals[SH_MUL_ATK] = c->enemy_atk_mul; }
        if (c->enemy_def_mul > 0.0 && fabs(c->enemy_def_mul - 1.0) > 1e-9)   { bf.mul_mask |= (1u << SH_MUL_DEF);  bf.mul_vals[SH_MUL_DEF] = c->enemy_def_mul; }
        if (c->enemy_hp_mul > 0.0 && fabs(c->enemy_hp_mul - 1.0) > 1e-9)     { bf.mul_mask |= (1u << SH_MUL_HP);   bf.mul_vals[SH_MUL_HP] = c->enemy_hp_mul; }
        if (c->enemy_res_mul > 0.0 && fabs(c->enemy_res_mul - 1.0) > 1e-9)   { bf.mul_mask |= (1u << SH_MUL_RES);  bf.mul_vals[SH_MUL_RES] = c->enemy_res_mul; }
        if (c->enemy_move_mul > 0.0 && fabs(c->enemy_move_mul - 1.0) > 1e-9) { bf.mul_mask |= (1u << SH_MUL_MOVE); bf.mul_vals[SH_MUL_MOVE] = c->enemy_move_mul; }
        if (c->enemy_aspd_add != 0.0) { bf.add_mask |= (1u << SH_ADD_ASPD); bf.add_vals[SH_ADD_ASPD] = c->enemy_aspd_add; }
        if (bf.add_mask || bf.mul_mask) {
            add_passive_buff(b, e, key_hash_fmt("choice:enemy", c->choice_id, i), &bf);
        }
    }
}

void sh_content_install_choices(ShBattle *b, ShContentRulesCtx *cr) {
    if (!b || !cr || !b->hooks || cr->choices_installed) return;
    cr->choices_installed = true;

    bool need_heal = false, need_flawless = false, need_enemy = false;
    for (int32_t i = 0; i < cr->choice_count; i++) {
        const ShChoiceSpec *c = &cr->choices[i];
        if (!c->prep_ok) continue;
        if (c->same_row_min <= 0 && (c->kind == SH_CHOICE_OP_STAT || c->kind == SH_CHOICE_RESPAWN_MUL)) {
            apply_choice_op_buffs(b, cr, i);
        }
        if (c->kind == SH_CHOICE_SELF_HEAL_ON_DMG) need_heal = true;
        if (c->kind == SH_CHOICE_FLAWLESS) need_flawless = true;
        if (c->kind == SH_CHOICE_ENEMY_SCALE) need_enemy = true;
    }

    ShHookBus *h = b->hooks;
    sh_hooks_on(h, SH_HOOK_BATTLE_START, hook_choice_battle_start, cr, SH_PRIO_CHOICE_BATTLE_START, -1, true);
    if (need_heal || need_flawless) {
        sh_hooks_on(h, SH_HOOK_DAMAGED, hook_choice_damaged, cr, 0, -1, false);
    }
    if (need_flawless) {
        sh_hooks_on(h, SH_HOOK_TICK, hook_choice_tick, cr, 0, -1, false);
    }
    if (need_enemy) {
        sh_hooks_on(h, SH_HOOK_ENEMY_SPAWN, hook_choice_enemy_spawn, cr, 0, -1, false);
    }
}
