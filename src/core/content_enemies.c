/* src/core/content_enemies.c — Global Enemy & Boss Ability Dispatcher
 * Pure C23 deterministic implementation matching official hook priorities and archetypes. */

#include "stronghold/sh_content_rules.h"
#include <math.h>
#include <stdlib.h>
#include <string.h>

/* =========================================================================
 * Internal helpers
 * ========================================================================= */

static inline bool valid_slot(const ShBattle *b, int32_t slot) {
    return b != NULL && slot >= 0 && slot < b->unit_count;
}

static inline double dist2_units(const ShUnit *a, const ShUnit *b) {
    double dx = a->x - b->x;
    double dy = a->y - b->y;
    return dx * dx + dy * dy;
}

static void remove_buff_by_key(ShBattle *b, ShUnit *u, uint32_t key_hash) {
    if (!b || !u) return;
    int32_t idx = sh_unit_find_buff(b, u, key_hash);
    while (idx >= 0) {
        sh_unit_remove_buff_idx(b, u, idx);
        idx = sh_unit_find_buff(b, u, key_hash);
    }
}

static bool ally_area_selectable(const ShBattle *b, const ShUnit *enemy, const ShUnit *ally, bool no_air) {
    if (!ally || !ally->alive || !ally->deployed || ally->hidden) return false;
    const ShUnitStats *as = sh_unit_stats_fast(b, (ShUnit *)ally);
    if (as->flags & (SH_FLAG_STEALTH | SH_FLAG_UNTARGETABLE | SH_FLAG_SLEEP)) return false;
    if ((as->flags & SH_FLAG_LIFTOFF) && !sh_unit_is_flying_fast(b, (ShUnit *)enemy)) return false;
    if (no_air && ally->motion == SH_MOTION_FLY) return false;
    return true;
}

static void rebirth_cleanse(ShBattle *b, ShUnit *e) {
    if (!b || !e || !b->buff_pool) return;
    uint32_t k_inf = sh_key_hash("terrain:infection");
    uint32_t k_spd = sh_key_hash("terrain:speedup");
    for (int32_t i = e->buff_count - 1; i >= 0; i--) {
        const ShBuff *bf = &b->buff_pool[e->buff_ids[i]];
        if (bf->persist) continue;
        if (bf->source_uid >= 0 && bf->source_uid < b->unit_count &&
            b->units[bf->source_uid].side == SH_SIDE_ENEMY) {
            continue;
        }
        if (bf->source_uid >= 0 || bf->status != SH_STATUS_NONE ||
            bf->key_hash == k_inf || bf->key_hash == k_spd) {
            sh_unit_remove_buff_idx(b, e, i);
        }
    }
}

static void release_enemy_blocker(ShBattle *b, ShUnit *e) {
    if (!b || !e || e->blocked_by < 0 || e->blocked_by >= b->unit_count) return;
    ShUnit *bl = &b->units[e->blocked_by];
    if (bl->ally_idx >= 0 && b->ally_ranges) {
        int16_t *arr = b->ally_ranges[bl->ally_idx].blocking;
        for (int32_t i = 0; i < bl->blocking_count; i++) {
            if (arr[i] == e->slot) {
                arr[i] = arr[--bl->blocking_count];
                bl->block_used = (int16_t)(bl->block_used - e->block_weight);
                if (bl->block_used < 0) bl->block_used = 0;
                b->block_zone_dirty = true;
                b->block_gen++;
                break;
            }
        }
    }
    e->blocked_by = -1;
}

static bool is_unit_silenced(const ShBattle *b, ShUnit *e) {
    const ShUnitStats *s = sh_unit_stats_fast(b, e);
    return (s->flags & SH_FLAG_SILENCE) != 0u;
}

static bool is_unit_leader(const ShBattle *b, const ShUnit *u) {
    if (!u) return false;
    if (u->is_boss) return true;
    const ShUnitBase *base = sh_unit_base_ro(b, u);
    return base != NULL && base->rank == SH_RANK_BOSS;
}

static ShEnemyAbility *slot_ability(ShEnemyRulesCtx *er, const ShBattle *b, int32_t slot) {
    if (!er || !valid_slot(b, slot)) return NULL;
    if (!er->has_slot_ab[slot]) return NULL;
    if (er->slot_unit_id[slot] != b->units[slot].id) return NULL;
    return &er->slot_ab[slot];
}

static ShBossRuntime *slot_boss_rt(ShEnemyRulesCtx *er, const ShBattle *b, int32_t slot) {
    if (!er || !valid_slot(b, slot)) return NULL;
    if (!er->has_slot_boss[slot] || !er->slot_boss[slot].active) return NULL;
    return &er->slot_boss[slot];
}

/* =========================================================================
 * Default constructors & registration
 * ========================================================================= */

void sh_enemy_ability_default(ShEnemyAbility *ab) {
    if (!ab) return;
    memset(ab, 0, sizeof(*ab));
    ab->stealth_restore = SH_STEALTH_RESTORE;
    ab->stealth_off_until = -INFINITY;
    ab->reborn_hp_ratio = 1.0;
    ab->reflect_res_flat = 70.0;
    ab->thorns_type = SH_DMG_ARTS;
    ab->aura_radius = 1.5;
    ab->aura_interval = 1.0;
    ab->aura_dmg_type = SH_DMG_ARTS;
    ab->explode_radius = SH_BOOM_RADIUS;
    ab->explode_dmg_type = SH_DMG_PHYS;
    ab->explode_elem_id = -1;
    ab->explode_no_air = true;
    ab->split_hp_ratio = 0.5;
    ab->split_atk_ratio = 0.5;
    ab->elem_id = SH_ELEM_EROSION;
    ab->times_n = 3;
    ab->times_dmg_scale = 1.5;
    ab->bomb_interval = 4.0;
    ab->bomb_radius = 1.2;
    ab->bomb_atk_scale = 1.0;
    ab->bomb_charges = -1;
    ab->dmg_cap = SH_BOSS_HIT_LIMIT;
    ab->chalice_radius = SH_CHALICE_RADIUS_DEFAULT;
    ab->chalice_keep_ratio = SH_CHALICE_KEEP_DEFAULT;
}

void sh_boss_spec_default(ShBossSpec *spec, ShBossId id) {
    if (!spec) return;
    memset(spec, 0, sizeof(*spec));
    spec->boss_id = id;
    spec->phase_aoe_type = SH_DMG_ARTS;
    spec->phase_dmg_taken_mul = 1.0;
    spec->skill_dmg_type = SH_DMG_ARTS;
    spec->skill_elem_id = -1;
    spec->part_leader_slot = -1;
    spec->part_transfer_ratio = SH_PART_TRANSFER;

    switch (id) {
        case SH_BOSS_1:
        case SH_BOSS_8:
            spec->self_bound = true;
            spec->phase_hp_ratio = 0.20;
            spec->phase_dmg_taken_mul = 0.5;
            spec->skill_interval = 12.0;
            spec->skill_aoe_radius = 2.0;
            spec->skill_atk_scale = 1.2;
            spec->skill_dmg_type = SH_DMG_ARTS;
            break;
        case SH_BOSS_2:
        case SH_BOSS_9:
            spec->self_bound = false;
            spec->phase_hp_ratio = 0.50;
            spec->phase_dmg_taken_mul = (id == SH_BOSS_9) ? 0.2 : 1.0;
            spec->skill_interval = 15.0;
            spec->skill_aoe_radius = 1.5;
            spec->skill_atk_scale = 1.5;
            spec->skill_dmg_type = SH_DMG_PHYS;
            spec->skill_elem_id = SH_ELEM_EROSION;
            spec->skill_elem_amount = 150.0;
            break;
        case SH_BOSS_3:
        case SH_BOSS_10:
            spec->self_bound = true;
            spec->phase_hp_ratio = 0.50;
            spec->skill_interval = 10.0;
            spec->skill_aoe_radius = SH_ECHO_PULSE_RADIUS;
            spec->skill_atk_scale = 1.0;
            spec->skill_dmg_type = SH_DMG_ARTS;
            spec->skill_elem_id = SH_ELEM_APOPTOSIS;
            spec->skill_elem_amount = 200.0;
            break;
        case SH_BOSS_4:
            spec->self_bound = true;
            spec->phase_hp_ratio = 0.67;
            spec->skill_interval = 14.0;
            spec->skill_aoe_radius = 0.0; /* global tide */
            spec->skill_atk_scale = 0.8;
            spec->skill_dmg_type = SH_DMG_ARTS;
            spec->skill_elem_id = SH_ELEM_NEURAL;
            spec->skill_elem_amount = 250.0;
            break;
        case SH_BOSS_5:
            spec->self_bound = false;
            spec->phase_reborn_on_kill = false;
            spec->phase_hp_ratio = 0.50;
            spec->phase_invuln_dur = 2.0;
            spec->phase_aoe_radius = SH_LUCIEN_AOE_RADIUS;
            spec->phase_aoe_atk_scale = 1.5;
            spec->phase_aoe_type = SH_DMG_PHYS;
            spec->skill_interval = 10.0;
            spec->skill_aoe_radius = SH_LUCIEN_AOE_RADIUS;
            spec->skill_atk_scale = 1.3;
            spec->skill_dmg_type = SH_DMG_PHYS;
            spec->skill_elem_id = SH_ELEM_NEURAL;
            spec->skill_elem_amount = 180.0;
            break;
        case SH_BOSS_6:
            spec->self_bound = true;
            spec->phase_hp_ratio = 0.50;
            spec->phase_def_pct = 1.0;
            spec->phase_res_flat = 45.0;
            spec->skill_interval = 12.0;
            spec->skill_aoe_radius = 1.5;
            spec->skill_atk_scale = 2.0;
            spec->skill_dmg_type = SH_DMG_PHYS;
            break;
        case SH_BOSS_7:
            spec->self_bound = true;
            spec->phase_hp_ratio = 0.50;
            spec->phase_dmg_taken_mul = 0.4;
            spec->skill_interval = 12.0;
            spec->skill_aoe_radius = 2.0;
            spec->skill_atk_scale = 1.0;
            spec->skill_dmg_type = SH_DMG_ARTS;
            break;
        case SH_BOSS_PART:
            spec->self_bound = false;
            spec->part_transfer_ratio = SH_PART_TRANSFER;
            break;
        default:
            break;
    }
}

void sh_enemy_rules_init(ShEnemyRulesCtx *er) {
    if (!er) return;
    memset(er, 0, sizeof(*er));
    for (int32_t i = 0; i < SH_MAX_UNITS; i++) {
        er->slot_unit_id[i] = -1;
        er->slot_boss[i].unit_slot = -1;
        er->slot_boss[i].spec.part_leader_slot = -1;
        er->slot_boss[i].same_target_slot = -1;
    }
}

bool sh_enemy_rules_register_def(ShEnemyRulesCtx *er, int32_t def_id, const ShEnemyAbility *ab) {
    if (!er || !ab) return false;
    for (int32_t i = 0; i < er->def_count; i++) {
        if (er->def_entries[i].def_id == def_id) {
            er->def_entries[i].ab = *ab;
            return true;
        }
    }
    if (er->def_count >= SH_CONTENT_MAX_DEFS) return false;
    er->def_entries[er->def_count].def_id = def_id;
    er->def_entries[er->def_count].ab = *ab;
    er->def_count++;
    return true;
}

bool sh_enemy_rules_register_boss_def(ShEnemyRulesCtx *er, int32_t def_id, const ShBossSpec *spec) {
    if (!er || !spec) return false;
    for (int32_t i = 0; i < er->boss_def_count; i++) {
        if (er->boss_defs[i].def_id == def_id) {
            er->boss_defs[i].spec = *spec;
            return true;
        }
    }
    if (er->boss_def_count >= SH_CONTENT_MAX_DEFS) return false;
    er->boss_defs[er->boss_def_count].def_id = def_id;
    er->boss_defs[er->boss_def_count].spec = *spec;
    er->boss_def_count++;
    return true;
}

/* =========================================================================
 * Reborn & Husk transition completion
 * ========================================================================= */

typedef struct RebornTimerTag {
    ShEnemyRulesCtx *er;
    int32_t slot;
    int32_t unit_id;
} RebornTimerTag;

static void finish_reborn(ShBattle *b, ShEnemyRulesCtx *er, int32_t slot) {
    ShEnemyAbility *ab = slot_ability(er, b, slot);
    if (!ab || ab->reborn_state != SH_REBORN_TRANSITION) return;
    ShUnit *e = &b->units[slot];
    if (!e->alive) return;

    ab->reborn_state = SH_REBORN_FORM2;
    remove_buff_by_key(b, e, sh_key_hash("ab:reborn"));

    if (ab->reborn_atk_pct != 0.0 || ab->reborn_def_pct != 0.0 || ab->reborn_hp_pct != 0.0) {
        ShBuff f2;
        memset(&f2, 0, sizeof(f2));
        f2.key_hash = sh_key_hash("ab:reborn:form2");
        f2.source_uid = slot;
        f2.duration = INFINITY;
        f2.stacks = 1;
        f2.max_stacks = 1;
        f2.refresh = SH_REFRESH_REPLACE;
        f2.persist = true;
        f2.visible = true;
        if (ab->reborn_atk_pct != 0.0) {
            f2.add_mask |= (1u << SH_ADD_ATK_PCT);
            f2.add_vals[SH_ADD_ATK_PCT] = ab->reborn_atk_pct;
        }
        if (ab->reborn_def_pct != 0.0) {
            f2.add_mask |= (1u << SH_ADD_DEF_PCT);
            f2.add_vals[SH_ADD_DEF_PCT] = ab->reborn_def_pct;
        }
        if (ab->reborn_hp_pct != 0.0) {
            f2.add_mask |= (1u << SH_ADD_HP_PCT);
            f2.add_vals[SH_ADD_HP_PCT] = ab->reborn_hp_pct;
        }
        sh_unit_add_buff(b, e, &f2);
    }

    const ShUnitStats *s = sh_unit_stats(b, e);
    double ratio = ab->reborn_hp_ratio;
    if (!(ratio > 0.0) || ratio > 1.0) ratio = 1.0;
    double new_hp = s->max_hp * ratio;
    if (new_hp < 1.0) new_hp = 1.0;
    e->hp = new_hp;
    e->atk_cd = 0.0;

    if (ab->reborn_invuln_dur > 0.0) {
        ShBuff inv;
        memset(&inv, 0, sizeof(inv));
        inv.key_hash = sh_key_hash("ab:reborn:inv");
        inv.source_uid = slot;
        inv.duration = ab->reborn_invuln_dur;
        inv.stacks = 1;
        inv.max_stacks = 1;
        inv.refresh = SH_REFRESH_REPLACE;
        inv.visible = true;
        inv.flags = SH_FLAG_INVULNERABLE;
        sh_unit_add_buff(b, e, &inv);
    }
}

static void finish_husk_revive(ShBattle *b, ShEnemyRulesCtx *er, int32_t slot) {
    ShEnemyAbility *ab = slot_ability(er, b, slot);
    if (!ab || ab->reborn_state != SH_REBORN_HUSK) return;
    ShUnit *e = &b->units[slot];
    if (!e->alive) return;

    ab->reborn_state = SH_REBORN_INIT;
    remove_buff_by_key(b, e, sh_key_hash("ab:ember"));
    remove_buff_by_key(b, e, sh_key_hash("ab:ember:reborn"));
    remove_buff_by_key(b, e, sh_key_hash("ab:hitCount"));
    const ShUnitStats *s = sh_unit_stats(b, e);
    e->hp = s->max_hp;
    e->atk_cd = 0.0;
}

static void apply_enemy_spawn_buffs(ShBattle *b, ShUnit *e, ShEnemyAbility *ab) {
    if (!b || !e || !ab) return;

    if (ab->flags & SH_EAB_INVISIBLE) {
        ShBuff bf;
        memset(&bf, 0, sizeof(bf));
        bf.key_hash = sh_key_hash("ab:stealth");
        bf.source_uid = e->slot;
        bf.duration = INFINITY;
        bf.stacks = 1;
        bf.max_stacks = 1;
        bf.refresh = SH_REFRESH_REPLACE;
        bf.persist = true;
        bf.flags = SH_FLAG_STEALTH;
        bf.stealth_restore = (ab->stealth_restore >= 0.0) ? ab->stealth_restore : SH_STEALTH_RESTORE;
        sh_unit_add_buff(b, e, &bf);
    }

    if ((ab->flags & SH_EAB_SHIELD_HITS) && ab->shield_hits > 0) {
        ShBuff bf;
        memset(&bf, 0, sizeof(bf));
        bf.key_hash = sh_key_hash("ab:shieldHits");
        bf.source_uid = e->slot;
        bf.duration = INFINITY;
        bf.stacks = 1;
        bf.max_stacks = 1;
        bf.refresh = SH_REFRESH_REPLACE;
        bf.persist = true;
        bf.visible = true;
        bf.shield_hits = ab->shield_hits;
        sh_unit_add_buff(b, e, &bf);
    }

    if (ab->flags & SH_EAB_REFLECTION) {
        ab->refraction_on = true;
        ShBuff bf;
        memset(&bf, 0, sizeof(bf));
        bf.key_hash = sh_key_hash("ab:refraction");
        bf.source_uid = e->slot;
        bf.duration = INFINITY;
        bf.stacks = 1;
        bf.max_stacks = 1;
        bf.refresh = SH_REFRESH_REPLACE;
        bf.persist = true;
        bf.visible = true;
        bf.add_mask = (1u << SH_ADD_RES_FLAT);
        bf.add_vals[SH_ADD_RES_FLAT] = (ab->reflect_res_flat > 0.0) ? ab->reflect_res_flat : 70.0;
        if (ab->refraction_hp_pct > 0.0 && !ab->refraction_hp_lost) {
            bf.add_mask |= (1u << SH_ADD_HP_PCT);
            bf.add_vals[SH_ADD_HP_PCT] = ab->refraction_hp_pct;
        }
        sh_unit_add_buff(b, e, &bf);
    }

    if (ab->flags & SH_EAB_UNBLOCKABLE_PHASE) {
        ShBuff bf;
        memset(&bf, 0, sizeof(bf));
        bf.key_hash = sh_key_hash("ab:unblockable");
        bf.source_uid = e->slot;
        bf.duration = INFINITY;
        bf.stacks = 1;
        bf.max_stacks = 1;
        bf.refresh = SH_REFRESH_REPLACE;
        bf.persist = true;
        bf.flags = SH_FLAG_UNBLOCKABLE;
        sh_unit_add_buff(b, e, &bf);
    }

    if (ab->flags & SH_EAB_SELF_BOUND) {
        ShBuff bf;
        memset(&bf, 0, sizeof(bf));
        bf.key_hash = sh_key_hash("ab:selfBound");
        bf.source_uid = e->slot;
        bf.duration = INFINITY;
        bf.stacks = 1;
        bf.max_stacks = 1;
        bf.refresh = SH_REFRESH_REPLACE;
        bf.persist = true;
        bf.flags = SH_FLAG_NO_MOVE | SH_FLAG_SELF_BOUND | SH_FLAG_UNBLOCKABLE;
        sh_unit_add_buff(b, e, &bf);
    }

    if (((ab->flags & SH_EAB_EVADE_PHYS) && ab->evade_phys > 0.0 && !ab->evade_unblocked_only) ||
        ((ab->flags & SH_EAB_EVADE_ARTS) && ab->evade_arts > 0.0 && !ab->evade_unblocked_only)) {
        ShBuff bf;
        memset(&bf, 0, sizeof(bf));
        bf.key_hash = sh_key_hash("ab:evade");
        bf.source_uid = e->slot;
        bf.duration = INFINITY;
        bf.stacks = 1;
        bf.max_stacks = 1;
        bf.refresh = SH_REFRESH_REPLACE;
        bf.persist = true;
        if ((ab->flags & SH_EAB_EVADE_PHYS) && ab->evade_phys > 0.0) {
            bf.add_mask |= (1u << SH_ADD_DODGE_PHYS);
            bf.add_vals[SH_ADD_DODGE_PHYS] = ab->evade_phys;
        }
        if ((ab->flags & SH_EAB_EVADE_ARTS) && ab->evade_arts > 0.0) {
            bf.add_mask |= (1u << SH_ADD_DODGE_ARTS);
            bf.add_vals[SH_ADD_DODGE_ARTS] = ab->evade_arts;
        }
        sh_unit_add_buff(b, e, &bf);
    }
}

bool sh_enemy_rules_attach_unit(ShEnemyRulesCtx *er, ShBattle *b, int32_t unit_slot, const ShEnemyAbility *ab) {
    if (!er || !valid_slot(b, unit_slot) || !ab) return false;
    ShUnit *e = &b->units[unit_slot];
    er->has_slot_ab[unit_slot] = true;
    er->slot_unit_id[unit_slot] = e->id;
    er->slot_ab[unit_slot] = *ab;
    apply_enemy_spawn_buffs(b, e, &er->slot_ab[unit_slot]);
    return true;
}

/* =========================================================================
 * Boss skill timer & phase transition logic
 * ========================================================================= */

typedef struct BossSchedArg {
    ShEnemyRulesCtx *er;
    int32_t slot;
} BossSchedArg;

static void boss_execute_aoe(ShBattle *b, ShUnit *boss, double radius, double atk_scale,
                             ShDmgType dmg_type, int32_t elem_id, double elem_amount) {
    if (!b || !boss || !boss->alive) return;
    const ShUnitStats *bs = sh_unit_stats_fast(b, boss);
    double dmg = bs->atk * atk_scale;
    double r2 = radius * radius;
    for (int32_t i = 0; i < b->ally_count; i++) {
        int32_t aslot = b->ally_slots[i];
        ShUnit *u = &b->units[aslot];
        if (!ally_area_selectable(b, boss, u, false)) continue;
        if (radius > 0.0 && dist2_units(boss, u) > r2 + 1e-9) continue;
        if (dmg > 0.0) {
            sh_deal_damage(b, boss->slot, aslot, dmg, dmg_type, 1.0, 0.0, 0.0, 0.0, 0.0, false);
        }
        if (u->alive && elem_id >= 0 && elem_id < SH_ELEM_COUNT && elem_amount > 0.0) {
            sh_apply_element(b, boss->slot, aslot, (ShElemId)elem_id, elem_amount);
        }
    }
}

static void boss_skill_sched_cb(ShBattle *b, uint32_t sched_id, int32_t fire_count, void *user_ctx) {
    (void)fire_count;
    ShEnemyRulesCtx *er = (ShEnemyRulesCtx *)user_ctx;
    if (!b || !er || b->finished) return;

    int32_t slot = -1;
    for (int32_t i = 0; i < b->unit_count; i++) {
        if (er->has_slot_boss[i] && er->slot_boss[i].active && er->slot_boss[i].skill_sched_id == sched_id) {
            slot = i;
            break;
        }
    }
    if (slot < 0) return;
    ShBossRuntime *br = &er->slot_boss[slot];
    ShUnit *e = &b->units[slot];
    if (!e->alive || !e->deployed || e->hidden) return;
    const ShUnitStats *s = sh_unit_stats_fast(b, e);
    if (s->flags & (SH_FLAG_STUN | SH_FLAG_FREEZE | SH_FLAG_SLEEP)) return;

    br->skill_casts++;
    er->boss_skill_casts++;

    boss_execute_aoe(b, e, br->spec.skill_aoe_radius, br->spec.skill_atk_scale,
                     br->spec.skill_dmg_type, br->spec.skill_elem_id, br->spec.skill_elem_amount);
}

static void boss_trigger_phase_transition(ShBattle *b, ShEnemyRulesCtx *er, ShBossRuntime *br, ShUnit *e) {
    if (!b || !er || !br || !e || !e->alive) return;
    br->phase++;
    er->boss_phase_transitions++;

    if (br->spec.phase_invuln_dur > 0.0) {
        ShBuff inv;
        memset(&inv, 0, sizeof(inv));
        inv.key_hash = sh_key_hash("boss:phaseInv");
        inv.source_uid = e->slot;
        inv.duration = br->spec.phase_invuln_dur;
        inv.stacks = 1;
        inv.max_stacks = 1;
        inv.refresh = SH_REFRESH_REPLACE;
        inv.visible = true;
        inv.flags = SH_FLAG_INVULNERABLE;
        sh_unit_add_buff(b, e, &inv);
    }

    if (br->spec.phase_dmg_taken_mul > 0.0 && fabs(br->spec.phase_dmg_taken_mul - 1.0) > 1e-9) {
        ShBuff dr;
        memset(&dr, 0, sizeof(dr));
        dr.key_hash = sh_key_hash("boss:phaseDr");
        dr.source_uid = e->slot;
        dr.duration = INFINITY;
        dr.stacks = 1;
        dr.max_stacks = 1;
        dr.refresh = SH_REFRESH_REPLACE;
        dr.persist = true;
        dr.visible = true;
        if (br->spec.boss_id == SH_BOSS_7) {
            dr.mul_mask = (1u << SH_MUL_PHYS_TAKEN) | (1u << SH_MUL_ARTS_TAKEN);
            dr.mul_vals[SH_MUL_PHYS_TAKEN] = br->spec.phase_dmg_taken_mul;
            dr.mul_vals[SH_MUL_ARTS_TAKEN] = br->spec.phase_dmg_taken_mul;
        } else {
            dr.mul_mask = (1u << SH_MUL_DMG_TAKEN);
            dr.mul_vals[SH_MUL_DMG_TAKEN] = br->spec.phase_dmg_taken_mul;
        }
        sh_unit_add_buff(b, e, &dr);
    }

    if (br->spec.phase_def_pct != 0.0 || br->spec.phase_res_flat != 0.0) {
        ShBuff adv;
        memset(&adv, 0, sizeof(adv));
        adv.key_hash = sh_key_hash("boss:advance");
        adv.source_uid = e->slot;
        adv.duration = INFINITY;
        adv.stacks = 1;
        adv.max_stacks = 1;
        adv.refresh = SH_REFRESH_REPLACE;
        adv.persist = true;
        adv.visible = true;
        if (br->spec.phase_def_pct != 0.0) {
            adv.add_mask |= (1u << SH_ADD_DEF_PCT);
            adv.add_vals[SH_ADD_DEF_PCT] = br->spec.phase_def_pct;
        }
        if (br->spec.phase_res_flat != 0.0) {
            adv.add_mask |= (1u << SH_ADD_RES_FLAT);
            adv.add_vals[SH_ADD_RES_FLAT] = br->spec.phase_res_flat;
        }
        sh_unit_add_buff(b, e, &adv);
    }

    if (br->spec.phase_aoe_atk_scale > 0.0) {
        boss_execute_aoe(b, e, br->spec.phase_aoe_radius, br->spec.phase_aoe_atk_scale,
                         br->spec.phase_aoe_type, -1, 0.0);
    }
}

bool sh_enemy_rules_attach_boss(ShEnemyRulesCtx *er, ShBattle *b, int32_t unit_slot, const ShBossSpec *spec) {
    if (!er || !valid_slot(b, unit_slot) || !spec) return false;
    ShUnit *e = &b->units[unit_slot];
    ShBossRuntime *br = &er->slot_boss[unit_slot];
    memset(br, 0, sizeof(*br));
    br->spec = *spec;
    br->unit_slot = unit_slot;
    br->phase = 1;
    br->same_target_slot = -1;
    br->active = true;
    br->last_synced_pool_hp = b->cfg.has_shared_boss ? b->shared_boss_hp : e->hp;
    er->has_slot_boss[unit_slot] = true;

    if (spec->boss_id >= SH_BOSS_1 && spec->boss_id <= SH_BOSS_10) {
        e->is_boss = true;
    }

    if (spec->self_bound) {
        ShBuff sb;
        memset(&sb, 0, sizeof(sb));
        sb.key_hash = sh_key_hash("boss:selfBound");
        sb.source_uid = unit_slot;
        sb.duration = INFINITY;
        sb.stacks = 1;
        sb.max_stacks = 1;
        sb.refresh = SH_REFRESH_REPLACE;
        sb.persist = true;
        sb.flags = SH_FLAG_NO_MOVE | SH_FLAG_SELF_BOUND | SH_FLAG_UNBLOCKABLE;
        sh_unit_add_buff(b, e, &sb);
    }

    if (spec->boss_id == SH_BOSS_2 || spec->boss_id == SH_BOSS_9) {
        ShBuff ub;
        memset(&ub, 0, sizeof(ub));
        ub.key_hash = sh_key_hash("boss:unblockable");
        ub.source_uid = unit_slot;
        ub.duration = INFINITY;
        ub.stacks = 1;
        ub.max_stacks = 1;
        ub.refresh = SH_REFRESH_REPLACE;
        ub.persist = true;
        ub.flags = SH_FLAG_UNBLOCKABLE;
        sh_unit_add_buff(b, e, &ub);
    }

    if (spec->boss_id == SH_BOSS_5) {
        /* Lucien: 40% DEF pen + evade 40% while unblocked */
        ShBuff lf;
        memset(&lf, 0, sizeof(lf));
        lf.key_hash = sh_key_hash("boss:lucienPen");
        lf.source_uid = unit_slot;
        lf.duration = INFINITY;
        lf.stacks = 1;
        lf.max_stacks = 1;
        lf.refresh = SH_REFRESH_REPLACE;
        lf.persist = true;
        lf.add_mask = (1u << SH_ADD_DEF_IGNORE_PCT);
        lf.add_vals[SH_ADD_DEF_IGNORE_PCT] = 0.4;
        sh_unit_add_buff(b, e, &lf);
    }

    if (spec->skill_interval > 0.0 && b->hooks) {
        br->skill_sched_id = sh_sched_every(b->hooks, b->time, spec->skill_interval,
                                            boss_skill_sched_cb, er, unit_slot, false);
    }
    return true;
}

/* =========================================================================
 * Global Enemy & Boss Hook Handlers
 * ========================================================================= */

static void hook_enemy_spawn(ShBattle *b, ShHookCtx *ctx, void *user_ctx) {
    ShEnemyRulesCtx *er = (ShEnemyRulesCtx *)user_ctx;
    if (!b || !ctx || !er) return;
    int32_t slot = (ctx->unit_slot >= 0) ? ctx->unit_slot : ctx->target_slot;
    if (!valid_slot(b, slot)) return;
    ShUnit *e = &b->units[slot];
    if (e->side != SH_SIDE_ENEMY) return;

    if (!er->has_slot_ab[slot] || er->slot_unit_id[slot] != e->id) {
        for (int32_t i = 0; i < er->def_count; i++) {
            if (er->def_entries[i].def_id == e->def_id) {
                sh_enemy_rules_attach_unit(er, b, slot, &er->def_entries[i].ab);
                break;
            }
        }
    }
}

static void hook_boss_spawn(ShBattle *b, ShHookCtx *ctx, void *user_ctx) {
    ShEnemyRulesCtx *er = (ShEnemyRulesCtx *)user_ctx;
    if (!b || !ctx || !er) return;
    int32_t slot = (ctx->unit_slot >= 0) ? ctx->unit_slot : ctx->target_slot;
    if (!valid_slot(b, slot)) return;
    ShUnit *e = &b->units[slot];
    if (e->side != SH_SIDE_ENEMY) return;

    if (!er->has_slot_boss[slot]) {
        for (int32_t i = 0; i < er->boss_def_count; i++) {
            if (er->boss_defs[i].def_id == e->def_id) {
                sh_enemy_rules_attach_boss(er, b, slot, &er->boss_defs[i].spec);
                break;
            }
        }
    }
}

/* SH_HOOK_HIT prio 200: enemy outgoing hit modifiers */
static void hook_enemy_hit_out(ShBattle *b, ShHookCtx *ctx, void *user_ctx) {
    ShEnemyRulesCtx *er = (ShEnemyRulesCtx *)user_ctx;
    if (!b || !ctx || !er || ctx->cancel) return;
    if (!valid_slot(b, ctx->source_slot)) return;
    ShUnit *s = &b->units[ctx->source_slot];
    if (s->side != SH_SIDE_ENEMY) return;

    ShEnemyAbility *ab = slot_ability(er, b, ctx->source_slot);
    if (!ab) return;
    if (ab->silenceable && is_unit_silenced(b, s)) return;

    if ((ab->flags & SH_EAB_TIMES_COUNTER) && ab->times_n > 0) {
        if (((ab->times_cur + 1) % ab->times_n) == 0 && ab->times_dmg_scale > 0.0) {
            ctx->amount *= ab->times_dmg_scale;
        }
    }
}

/* SH_HOOK_HIT prio -400: chalice damage sharing for nearby ground enemies */
static void hook_chalice_share(ShBattle *b, ShHookCtx *ctx, void *user_ctx) {
    ShEnemyRulesCtx *er = (ShEnemyRulesCtx *)user_ctx;
    if (!b || !ctx || !er || ctx->cancel || ctx->dmg_type == SH_DMG_ELEMENTAL) return;
    if (!valid_slot(b, ctx->target_slot)) return;
    ShUnit *t = &b->units[ctx->target_slot];
    if (t->side != SH_SIDE_ENEMY || sh_unit_is_flying_fast(b, t)) return;
    if (!(ctx->amount > 0.0)) return;

    for (int32_t i = 0; i < b->enemy_count; i++) {
        int32_t oslot = b->enemy_slots[i];
        if (oslot == ctx->target_slot) continue;
        ShUnit *o = &b->units[oslot];
        if (!o->alive) continue;
        ShEnemyAbility *oab = slot_ability(er, b, oslot);
        if (!oab || !(oab->flags & SH_EAB_CHALICE_SHARE)) continue;
        double r = (oab->chalice_radius > 0.0) ? oab->chalice_radius : SH_CHALICE_RADIUS_DEFAULT;
        if (dist2_units(o, t) > r * r + 1e-9) continue;

        double keep = oab->chalice_keep_ratio;
        if (keep < 0.0) keep = 0.0;
        if (keep > 1.0) keep = 1.0;
        double kept = ctx->amount * keep;
        double part = ctx->amount - kept;
        ctx->amount = kept;
        er->chalice_shares++;
        if (part > 0.0) {
            sh_deal_damage(b, ctx->source_slot, oslot, part, SH_DMG_TRUE, 1.0,
                           0.0, 0.0, 0.0, 0.0, true);
        }
        break;
    }
}

/* SH_HOOK_HIT prio -500: enemy incoming hit (damage cap, unblocked evade, thorns reflection) */
static void hook_enemy_hit_in(ShBattle *b, ShHookCtx *ctx, void *user_ctx) {
    ShEnemyRulesCtx *er = (ShEnemyRulesCtx *)user_ctx;
    if (!b || !ctx || !er || ctx->cancel) return;
    if (!valid_slot(b, ctx->target_slot)) return;
    ShUnit *t = &b->units[ctx->target_slot];
    if (t->side != SH_SIDE_ENEMY || !t->alive) return;

    ShEnemyAbility *ab = slot_ability(er, b, ctx->target_slot);
    if (ab) {
        /* Boss/enemy single-hit damage cap (BOSS_HIT_LIMIT = 300000) */
        if (ab->flags & SH_EAB_DAMAGE_CAP) {
            double cap = (ab->dmg_cap > 0.0) ? ab->dmg_cap : SH_BOSS_HIT_LIMIT;
            if (ctx->amount * ctx->mul > cap) {
                ctx->amount = (ctx->mul > 0.0) ? (cap / ctx->mul) : cap;
            }
        }

        /* Unblocked evasion (e.g. Lucien / agile enemies) */
        if (ab->evade_unblocked_only && t->blocked_by < 0) {
            if ((ab->flags & SH_EAB_EVADE_PHYS) && ctx->dmg_type == SH_DMG_PHYS &&
                ab->evade_phys > 0.0 && sh_rng_chance(&b->rng, ab->evade_phys)) {
                ctx->cancel = true;
                ctx->cancelled = true;
                return;
            }
            if ((ab->flags & SH_EAB_EVADE_ARTS) && ctx->dmg_type == SH_DMG_ARTS &&
                ab->evade_arts > 0.0 && sh_rng_chance(&b->rng, ab->evade_arts)) {
                ctx->cancel = true;
                ctx->cancelled = true;
                return;
            }
        }

        /* Thorns reflection on hit */
        if ((ab->flags & SH_EAB_THORNS) && !(ab->silenceable && is_unit_silenced(b, t))) {
            if (valid_slot(b, ctx->source_slot) && b->units[ctx->source_slot].side == SH_SIDE_ALLY &&
                b->units[ctx->source_slot].alive && ctx->dmg_type != SH_DMG_ELEMENTAL) {
                double refl = ab->thorns_flat + ab->thorns_scale * ctx->amount;
                if (refl > 0.0) {
                    ab->thorns_procs++;
                    sh_deal_damage(b, ctx->target_slot, ctx->source_slot, refl,
                                   ab->thorns_type, 1.0, 0.0, 0.0, 0.0, 0.0, true);
                }
            }
        }
    }

    /* Leader default hit limit */
    if (is_unit_leader(b, t) && ctx->amount * ctx->mul >= SH_BOSS_HIT_LIMIT) {
        ctx->amount = (ctx->mul > 0.0) ? (SH_BOSS_HIT_LIMIT / ctx->mul) : SH_BOSS_HIT_LIMIT;
    }
}

/* SH_HOOK_KILL prio 1000: reborn / husk revival (hides kill from later handlers!) */
static void hook_enemy_kill(ShBattle *b, ShHookCtx *ctx, void *user_ctx) {
    ShEnemyRulesCtx *er = (ShEnemyRulesCtx *)user_ctx;
    if (!b || !ctx || !er) return;
    int32_t vslot = (ctx->target_slot >= 0) ? ctx->target_slot : ctx->unit_slot;
    if (!valid_slot(b, vslot)) return;
    ShUnit *v = &b->units[vslot];
    if (v->side != SH_SIDE_ENEMY) return;

    ShEnemyAbility *ab = slot_ability(er, b, vslot);
    if (ab && (ab->flags & SH_EAB_REBORN) && ab->reborn_state == SH_REBORN_INIT) {
        ab->reborn_state = SH_REBORN_TRANSITION;
        ab->reborn_count++;
        er->reborn_total++;
        v->alive = true;
        v->removed = false;
        v->unbalance_until = -INFINITY;
        rebirth_cleanse(b, v);
        const ShUnitStats *s = sh_unit_stats_fast(b, v);
        v->hp = (s->max_hp < 1.0) ? s->max_hp : 1.0;

        if (!(ab->reborn_dur > 0.0)) {
            finish_reborn(b, er, vslot);
        } else {
            ab->reborn_until = b->time + ab->reborn_dur;
            release_enemy_blocker(b, v);
            ShBuff rb;
            memset(&rb, 0, sizeof(rb));
            rb.key_hash = sh_key_hash("ab:reborn");
            rb.source_uid = vslot;
            rb.duration = ab->reborn_dur;
            rb.stacks = 1;
            rb.max_stacks = 1;
            rb.refresh = SH_REFRESH_REPLACE;
            rb.persist = true;
            rb.visible = true;
            rb.flags = SH_FLAG_INVULNERABLE | SH_FLAG_UNTARGETABLE |
                       SH_FLAG_UNBLOCKABLE | SH_FLAG_NO_MOVE | SH_FLAG_STUN;
            sh_unit_add_buff(b, v, &rb);
        }

        ctx->prevented = true;
        ctx->stop_propagation = true;
        return;
    }

    if (ab && (ab->flags & SH_EAB_HUSK) && ab->husk_hits > 0 && ab->husk_delay > 0.0) {
        if (ab->reborn_state == SH_REBORN_HUSK && b->time < ab->reborn_until) {
            v->alive = true;
            v->removed = false;
            v->hp = (double)ab->husk_hits;
            ctx->prevented = true;
            ctx->stop_propagation = true;
            return;
        }
        if (ab->reborn_state != SH_REBORN_HUSK) {
            ab->reborn_state = SH_REBORN_HUSK;
            ab->reborn_count++;
            er->reborn_total++;
            ab->reborn_until = b->time + SH_HUSK_REBIRTH + ab->husk_delay;
            v->alive = true;
            v->removed = false;
            v->unbalance_until = -INFINITY;
            rebirth_cleanse(b, v);
            release_enemy_blocker(b, v);
            v->hp = (double)ab->husk_hits;

            ShBuff hc;
            memset(&hc, 0, sizeof(hc));
            hc.key_hash = sh_key_hash("ab:ember");
            hc.source_uid = vslot;
            hc.duration = INFINITY;
            hc.stacks = 1;
            hc.max_stacks = 1;
            hc.refresh = SH_REFRESH_REPLACE;
            hc.persist = true;
            hc.visible = true;
            hc.flags = SH_FLAG_HIT_COUNT | SH_FLAG_DISARM | SH_FLAG_STEALTH;
            sh_unit_add_buff(b, v, &hc);

            ShBuff rb;
            memset(&rb, 0, sizeof(rb));
            rb.key_hash = sh_key_hash("ab:ember:reborn");
            rb.source_uid = vslot;
            rb.duration = SH_HUSK_REBIRTH;
            rb.stacks = 1;
            rb.max_stacks = 1;
            rb.refresh = SH_REFRESH_REPLACE;
            rb.flags = SH_FLAG_INVULNERABLE | SH_FLAG_UNTARGETABLE |
                       SH_FLAG_UNBLOCKABLE | SH_FLAG_NO_MOVE | SH_FLAG_NO_DISPLACE;
            sh_unit_add_buff(b, v, &rb);

            ctx->prevented = true;
            ctx->stop_propagation = true;
            return;
        }
    }

    /* Boss phase reborn on kill */
    ShBossRuntime *br = slot_boss_rt(er, b, vslot);
    if (br && br->spec.phase_reborn_on_kill && br->phase == 1) {
        v->alive = true;
        v->removed = false;
        const ShUnitStats *s = sh_unit_stats_fast(b, v);
        v->hp = s->max_hp;
        if (b->cfg.has_shared_boss) b->shared_boss_hp = b->shared_boss_max_hp;
        boss_trigger_phase_transition(b, er, br, v);
        ctx->prevented = true;
        ctx->stop_propagation = true;
    }
}

/* SH_HOOK_DAMAGED prio 50: enemy dealt riders & boss part damage transfer */
static void hook_enemy_damaged(ShBattle *b, ShHookCtx *ctx, void *user_ctx) {
    ShEnemyRulesCtx *er = (ShEnemyRulesCtx *)user_ctx;
    if (!b || !ctx || !er || ctx->dmg_type == SH_DMG_ELEMENTAL) return;

    /* Enemy dealt damage to ally */
    if (valid_slot(b, ctx->source_slot) && valid_slot(b, ctx->target_slot)) {
        ShUnit *s = &b->units[ctx->source_slot];
        ShUnit *t = &b->units[ctx->target_slot];
        if (s->side == SH_SIDE_ENEMY && t->side == SH_SIDE_ALLY && t->alive) {
            ShEnemyAbility *ab = slot_ability(er, b, ctx->source_slot);
            if (ab && !(ab->silenceable && is_unit_silenced(b, s))) {
                if (ab->flags & SH_EAB_ELEMENT_ATTACK) {
                    const ShUnitStats *ss = sh_unit_stats_fast(b, s);
                    double eamt = ab->elem_flat + ss->atk * ab->elem_atk_ratio;
                    if (eamt > 0.0) {
                        ab->elem_procs++;
                        sh_apply_element(b, ctx->source_slot, ctx->target_slot, ab->elem_id, eamt);
                    }
                }
                if ((ab->flags & SH_EAB_RANGED_DEBUFF) && ab->debuff_dur > 0.0 && t->alive) {
                    ShBuff db;
                    memset(&db, 0, sizeof(db));
                    db.key_hash = sh_key_hash("ab:rangedDebuff");
                    db.source_uid = ctx->source_slot;
                    db.duration = ab->debuff_dur;
                    db.stacks = 1;
                    db.max_stacks = 1;
                    db.refresh = SH_REFRESH_REPLACE;
                    db.visible = true;
                    if (ab->debuff_aspd != 0.0) {
                        db.add_mask |= (1u << SH_ADD_ASPD);
                        db.add_vals[SH_ADD_ASPD] = ab->debuff_aspd;
                    }
                    if (ab->debuff_def_flat != 0.0) {
                        db.add_mask |= (1u << SH_ADD_DEF_FLAT);
                        db.add_vals[SH_ADD_DEF_FLAT] = ab->debuff_def_flat;
                    }
                    if (ab->debuff_res_flat != 0.0) {
                        db.add_mask |= (1u << SH_ADD_RES_FLAT);
                        db.add_vals[SH_ADD_RES_FLAT] = ab->debuff_res_flat;
                    }
                    sh_unit_add_buff(b, t, &db);
                    ab->debuff_procs++;
                }
            }
        }
    }

    /* Boss part damage transfer via sh_deal_hp_lose */
    if (valid_slot(b, ctx->target_slot) && ctx->amount > 0.0) {
        ShBossRuntime *br = slot_boss_rt(er, b, ctx->target_slot);
        if (br && br->spec.part_leader_slot >= 0 && br->spec.part_leader_slot != ctx->target_slot &&
            valid_slot(b, br->spec.part_leader_slot)) {
            double ratio = (br->spec.part_transfer_ratio > 0.0) ? br->spec.part_transfer_ratio : SH_PART_TRANSFER;
            double xfer = ctx->amount * ratio;
            if (xfer > 0.0 && b->units[br->spec.part_leader_slot].alive) {
                double lost = sh_deal_hp_lose(b, ctx->source_slot, br->spec.part_leader_slot, xfer);
                er->boss_part_transfers++;
                er->boss_part_transfer_total += lost;
            }
        }
    }
}

/* SH_HOOK_BEFORE_ATTACK & SH_HOOK_ATTACK prio 50 */
static void hook_enemy_before_attack(ShBattle *b, ShHookCtx *ctx, void *user_ctx) {
    (void)b; (void)ctx; (void)user_ctx;
}

static void hook_enemy_attack(ShBattle *b, ShHookCtx *ctx, void *user_ctx) {
    ShEnemyRulesCtx *er = (ShEnemyRulesCtx *)user_ctx;
    if (!b || !ctx || !er) return;
    int32_t aslot = (ctx->source_slot >= 0) ? ctx->source_slot : ctx->unit_slot;
    if (!valid_slot(b, aslot)) return;
    ShUnit *e = &b->units[aslot];
    if (e->side != SH_SIDE_ENEMY || !e->alive) return;

    ShEnemyAbility *ab = slot_ability(er, b, aslot);
    if (ab && (ab->flags & SH_EAB_TIMES_COUNTER) && ab->times_n > 0 &&
        !(ab->silenceable && is_unit_silenced(b, e))) {
        ab->times_cur++;
        if ((ab->times_cur % ab->times_n) == 0) {
            ab->times_procs++;
            const ShUnitStats *es = sh_unit_stats_fast(b, e);
            if (ab->times_aoe_radius > 0.0) {
                double r2 = ab->times_aoe_radius * ab->times_aoe_radius;
                double dmg = es->atk * (ab->times_dmg_scale > 0.0 ? ab->times_dmg_scale : 1.0);
                for (int32_t i = 0; i < b->ally_count; i++) {
                    int32_t tslot = b->ally_slots[i];
                    ShUnit *u = &b->units[tslot];
                    if (!ally_area_selectable(b, e, u, false)) continue;
                    if (dist2_units(e, u) > r2 + 1e-9) continue;
                    sh_deal_damage(b, aslot, tslot, dmg, SH_DMG_PHYS, 1.0, 0.0, 0.0, 0.0, 0.0, false);
                    if (u->alive && ab->times_status != SH_STATUS_NONE && ab->times_status_dur > 0.0) {
                        sh_unit_apply_status(b, u, ab->times_status, ab->times_status_dur, 0.0, aslot);
                    }
                }
            } else if (valid_slot(b, ctx->target_slot) && b->units[ctx->target_slot].alive &&
                       ab->times_status != SH_STATUS_NONE && ab->times_status_dur > 0.0) {
                sh_unit_apply_status(b, &b->units[ctx->target_slot], ab->times_status,
                                     ab->times_status_dur, 0.0, aslot);
            }
        }
    }

    /* Boss 2 / 9: ASPD ramp +80 x 5 on same target */
    ShBossRuntime *br = slot_boss_rt(er, b, aslot);
    if (br && (br->spec.boss_id == SH_BOSS_2 || br->spec.boss_id == SH_BOSS_9) &&
        valid_slot(b, ctx->target_slot)) {
        if (br->same_target_slot == ctx->target_slot) {
            if (br->aspd_ramp_stacks < 5) br->aspd_ramp_stacks++;
        } else {
            br->same_target_slot = ctx->target_slot;
            br->aspd_ramp_stacks = 1;
        }
        ShBuff rp;
        memset(&rp, 0, sizeof(rp));
        rp.key_hash = sh_key_hash("boss:gunRamp");
        rp.source_uid = aslot;
        rp.duration = INFINITY;
        rp.stacks = 1;
        rp.max_stacks = 1;
        rp.refresh = SH_REFRESH_REPLACE;
        rp.persist = true;
        rp.add_mask = (1u << SH_ADD_ASPD);
        rp.add_vals[SH_ADD_ASPD] = 80.0 * (double)br->aspd_ramp_stacks;
        sh_unit_add_buff(b, e, &rp);
    }
}

/* SH_HOOK_BLOCKED prio 50: lift stealth immediately on block */
static void hook_enemy_blocked(ShBattle *b, ShHookCtx *ctx, void *user_ctx) {
    ShEnemyRulesCtx *er = (ShEnemyRulesCtx *)user_ctx;
    if (!b || !ctx || !er) return;
    int32_t eslot = (ctx->target_slot >= 0) ? ctx->target_slot : ctx->unit_slot;
    ShEnemyAbility *ab = slot_ability(er, b, eslot);
    if (!ab || !(ab->flags & SH_EAB_INVISIBLE)) return;
    ShUnit *e = &b->units[eslot];
    ab->was_blocked = true;
    ab->stealth_off_until = INFINITY;
    remove_buff_by_key(b, e, sh_key_hash("ab:stealth"));
}

/* SH_HOOK_DEATH prio 50: death explosion, split on death, drone link */
static void hook_enemy_death(ShBattle *b, ShHookCtx *ctx, void *user_ctx) {
    ShEnemyRulesCtx *er = (ShEnemyRulesCtx *)user_ctx;
    if (!b || !ctx || !er) return;
    int32_t eslot = (ctx->unit_slot >= 0) ? ctx->unit_slot : ctx->target_slot;
    if (!valid_slot(b, eslot)) return;
    ShUnit *e = &b->units[eslot];
    if (e->side != SH_SIDE_ENEMY) return;

    ShEnemyAbility *ab = slot_ability(er, b, eslot);
    if (ab && !(ab->silenceable && is_unit_silenced(b, e))) {
        if (ab->flags & SH_EAB_EXPLODE_ON_DEATH) {
            ab->explode_procs++;
            const ShUnitStats *es = sh_unit_stats_fast(b, e);
            double r = (ab->explode_radius > 0.0) ? ab->explode_radius : SH_BOOM_RADIUS;
            double r2 = r * r;
            double dmg = es->atk * ab->explode_atk_scale;
            for (int32_t i = 0; i < b->ally_count; i++) {
                int32_t aslot = b->ally_slots[i];
                ShUnit *u = &b->units[aslot];
                if (!ally_area_selectable(b, e, u, ab->explode_no_air)) continue;
                if (dist2_units(e, u) > r2 + 1e-9) continue;
                if (dmg > 0.0) {
                    sh_deal_damage(b, eslot, aslot, dmg, ab->explode_dmg_type, 1.0,
                                   0.0, 0.0, 0.0, 0.0, false);
                }
                if (u->alive && ab->explode_elem_id >= 0 && ab->explode_elem_id < SH_ELEM_COUNT &&
                    ab->explode_elem_amount > 0.0) {
                    sh_apply_element(b, eslot, aslot, (ShElemId)ab->explode_elem_id, ab->explode_elem_amount);
                }
                if (u->alive && ab->explode_status != SH_STATUS_NONE && ab->explode_status_dur > 0.0) {
                    sh_unit_apply_status(b, u, ab->explode_status, ab->explode_status_dur, 0.0, eslot);
                }
            }
        }

        if ((ab->flags & SH_EAB_SPLIT_ON_DEATH) && ab->split_count > 0) {
            const ShUnitBase *eb = sh_unit_base_ro(b, e);
            const ShAttackProfile *ep = sh_unit_profile_ro(b, e);
            for (int32_t k = 0; k < ab->split_count; k++) {
                if (b->enemy_count >= SH_MAX_ALIVE_ENEMIES) break;
                ShSpawnEntry sp;
                memset(&sp, 0, sizeof(sp));
                sp.time = b->time;
                sp.player_idx = e->player_idx >= 0 ? e->player_idx : 0;
                sp.def_id = ab->split_child_def_id;
                sp.x = e->x;
                sp.y = e->y;
                sp.motion = e->motion;
                sp.precounted = false;
                sp.block_weight = 1;
                sp.lpr = 1;
                if (eb) {
                    sp.base = *eb;
                    sp.base.max_hp = eb->max_hp * (ab->split_hp_ratio > 0.0 ? ab->split_hp_ratio : 0.5);
                    if (sp.base.max_hp < 1.0) sp.base.max_hp = 1.0;
                    sp.base.atk = eb->atk * (ab->split_atk_ratio > 0.0 ? ab->split_atk_ratio : 0.5);
                } else {
                    sp.base.max_hp = 500.0;
                    sp.base.atk = 100.0;
                    sp.base.aspd = 100.0;
                    sp.base.bat = 1.5;
                    sp.base.move_speed = 1.0;
                }
                if (ep) {
                    sp.profile = *ep;
                } else {
                    sp.profile.dmg_type = SH_DMG_PHYS;
                    sp.profile.max_targets = 1;
                    sp.profile.multi_hit = 1;
                    sp.profile.dmg_mul = 1.0;
                    sp.profile.splash_mul = 1.0;
                    sp.profile.elem_id = -1;
                }
                sp.route.allow_diagonal = true;
                sp.route.leg_count = 1;
                sp.route.legs[0] = (ShRouteLeg){ .type = SH_LEG_MOVE, .r = e->tile_r, .c = 0 };
                if (sh_battle_add_spawn(b, &sp) >= 0) {
                    ab->split_spawned++;
                }
            }
        }
    }

    /* Boss drone death link: 2% of shared boss pool HP loss */
    ShBossRuntime *br = slot_boss_rt(er, b, eslot);
    if (br && br->spec.drone_link_on_death && br->spec.part_leader_slot >= 0 &&
        valid_slot(b, br->spec.part_leader_slot)) {
        ShUnit *leader = &b->units[br->spec.part_leader_slot];
        if (leader->alive) {
            double pool_max = (b->cfg.has_shared_boss && b->shared_boss_max_hp > 0.0)
                                  ? b->shared_boss_max_hp
                                  : sh_unit_stats_fast(b, leader)->max_hp;
            double loss = pool_max * SH_DRONE_LINK_RATIO;
            if (loss > 0.0) {
                double lost = sh_deal_hp_lose(b, ctx->source_slot, br->spec.part_leader_slot, loss);
                er->boss_part_transfers++;
                er->boss_part_transfer_total += lost;
            }
        }
    }
}

static void hook_enemy_status_applied(ShBattle *b, ShHookCtx *ctx, void *user_ctx) {
    ShEnemyRulesCtx *er = (ShEnemyRulesCtx *)user_ctx;
    if (!b || !ctx || !er) return;
    int32_t tslot = (ctx->target_slot >= 0) ? ctx->target_slot : ctx->unit_slot;
    ShEnemyAbility *ab = slot_ability(er, b, tslot);
    if (!ab || !(ab->flags & SH_EAB_REFLECTION)) return;
    if (ctx->status == SH_STATUS_SILENCE) {
        ShUnit *e = &b->units[tslot];
        ab->refraction_on = false;
        if (ab->refraction_hp_pct > 0.0) ab->refraction_hp_lost = true;
        remove_buff_by_key(b, e, sh_key_hash("ab:refraction"));
    }
}

static void hook_enemy_heal_bleed(ShBattle *b, ShHookCtx *ctx, void *user_ctx) {
    (void)user_ctx;
    if (!b || !ctx || !(ctx->amount > 0.0)) return;
    int32_t tslot = (ctx->target_slot >= 0) ? ctx->target_slot : ctx->unit_slot;
    if (!valid_slot(b, tslot)) return;
    ShUnit *u = &b->units[tslot];
    if (u->side == SH_SIDE_ALLY) {
        remove_buff_by_key(b, u, sh_key_hash("ab:bleed"));
    }
}

static void hook_enemy_element_burst(ShBattle *b, ShHookCtx *ctx, void *user_ctx) {
    (void)b; (void)ctx; (void)user_ctx;
}

/* SH_HOOK_ELEMENT_HIT prio 100: leader erosion immunity */
static void hook_boss_element_hit(ShBattle *b, ShHookCtx *ctx, void *user_ctx) {
    ShEnemyRulesCtx *er = (ShEnemyRulesCtx *)user_ctx;
    if (!b || !ctx || !er || ctx->cancel) return;
    int32_t tslot = (ctx->target_slot >= 0) ? ctx->target_slot : ctx->unit_slot;
    if (!valid_slot(b, tslot)) return;
    ShUnit *t = &b->units[tslot];
    if (is_unit_leader(b, t) && ctx->elem_id == SH_ELEM_EROSION) {
        ctx->cancel = true;
        ctx->cancelled = true;
        er->erosion_blocked_count++;
    }
}

/* SH_HOOK_TICK prio 50: stealth restore, refraction, DoT aura, fly bomb, reborn timers, boss pool sync */
static void hook_enemy_tick(ShBattle *b, ShHookCtx *ctx, void *user_ctx) {
    ShEnemyRulesCtx *er = (ShEnemyRulesCtx *)user_ctx;
    if (!b || !er) return;
    double dt = (ctx && ctx->dt > 0.0) ? ctx->dt : b->dt;

    for (int32_t i = 0; i < b->enemy_count; i++) {
        int32_t eslot = b->enemy_slots[i];
        ShUnit *e = &b->units[eslot];
        if (!e->alive || e->hidden) continue;

        /* Auto-attach def-registered enemies spawned without explicit spawn hook */
        if (!er->has_slot_ab[eslot] || er->slot_unit_id[eslot] != e->id) {
            for (int32_t d = 0; d < er->def_count; d++) {
                if (er->def_entries[d].def_id == e->def_id) {
                    sh_enemy_rules_attach_unit(er, b, eslot, &er->def_entries[d].ab);
                    break;
                }
            }
        }
        if (er->bosses_installed && !er->has_slot_boss[eslot]) {
            for (int32_t d = 0; d < er->boss_def_count; d++) {
                if (er->boss_defs[d].def_id == e->def_id) {
                    sh_enemy_rules_attach_boss(er, b, eslot, &er->boss_defs[d].spec);
                    break;
                }
            }
        }

        ShEnemyAbility *ab = slot_ability(er, b, eslot);
        if (ab) {
            /* 1. Reborn / Husk timer completion */
            if (ab->reborn_state == SH_REBORN_TRANSITION && b->time >= ab->reborn_until - 1e-9) {
                finish_reborn(b, er, eslot);
            } else if (ab->reborn_state == SH_REBORN_HUSK && b->time >= ab->reborn_until - 1e-9) {
                finish_husk_revive(b, er, eslot);
            }

            /* 2. Stealth while unblocked + restore delay (default 3.0s) */
            if (ab->flags & SH_EAB_INVISIBLE) {
                uint32_t k_stealth = sh_key_hash("ab:stealth");
                bool blocked = (e->blocked_by >= 0);
                if (blocked) {
                    ab->was_blocked = true;
                    ab->stealth_off_until = INFINITY;
                    if (sh_unit_find_buff(b, e, k_stealth) >= 0) {
                        remove_buff_by_key(b, e, k_stealth);
                    }
                } else {
                    if (ab->was_blocked) {
                        ab->was_blocked = false;
                        double rest = (ab->stealth_restore >= 0.0) ? ab->stealth_restore : SH_STEALTH_RESTORE;
                        ab->stealth_off_until = b->time + rest;
                    }
                    if (b->time >= ab->stealth_off_until - 1e-9 &&
                        sh_unit_find_buff(b, e, k_stealth) < 0) {
                        ShBuff st;
                        memset(&st, 0, sizeof(st));
                        st.key_hash = k_stealth;
                        st.source_uid = eslot;
                        st.duration = INFINITY;
                        st.stacks = 1;
                        st.max_stacks = 1;
                        st.refresh = SH_REFRESH_REPLACE;
                        st.persist = true;
                        st.flags = SH_FLAG_STEALTH;
                        st.stealth_restore = (ab->stealth_restore >= 0.0) ? ab->stealth_restore : SH_STEALTH_RESTORE;
                        sh_unit_add_buff(b, e, &st);
                    }
                }
            }

            /* 3. Reflection / Refraction silence sync */
            if (ab->flags & SH_EAB_REFLECTION) {
                bool on = !is_unit_silenced(b, e);
                if (!on && ab->refraction_hp_pct > 0.0) ab->refraction_hp_lost = true;
                if (on != ab->refraction_on) {
                    ab->refraction_on = on;
                    uint32_t k_ref = sh_key_hash("ab:refraction");
                    if (on) {
                        ShBuff rf;
                        memset(&rf, 0, sizeof(rf));
                        rf.key_hash = k_ref;
                        rf.source_uid = eslot;
                        rf.duration = INFINITY;
                        rf.stacks = 1;
                        rf.max_stacks = 1;
                        rf.refresh = SH_REFRESH_REPLACE;
                        rf.persist = true;
                        rf.visible = true;
                        rf.add_mask = (1u << SH_ADD_RES_FLAT);
                        rf.add_vals[SH_ADD_RES_FLAT] = (ab->reflect_res_flat > 0.0) ? ab->reflect_res_flat : 70.0;
                        if (ab->refraction_hp_pct > 0.0 && !ab->refraction_hp_lost) {
                            rf.add_mask |= (1u << SH_ADD_HP_PCT);
                            rf.add_vals[SH_ADD_HP_PCT] = ab->refraction_hp_pct;
                        }
                        sh_unit_add_buff(b, e, &rf);
                    } else {
                        remove_buff_by_key(b, e, k_ref);
                    }
                }
            }

            /* 4. DoT Aura periodic AoE */
            if ((ab->flags & SH_EAB_DOT_AURA) && ab->aura_interval > 0.0 && ab->aura_dmg > 0.0 &&
                !(ab->silenceable && is_unit_silenced(b, e))) {
                ab->aura_acc += dt;
                int32_t guard = 0;
                while (ab->aura_acc >= ab->aura_interval - 1e-9 && guard++ < 4 && e->alive) {
                    ab->aura_acc -= ab->aura_interval;
                    ab->dot_ticks++;
                    double r2 = ab->aura_radius * ab->aura_radius;
                    for (int32_t j = 0; j < b->ally_count; j++) {
                        int32_t aslot = b->ally_slots[j];
                        ShUnit *u = &b->units[aslot];
                        if (!ally_area_selectable(b, e, u, false)) continue;
                        if (dist2_units(e, u) <= r2 + 1e-9) {
                            sh_deal_damage(b, eslot, aslot, ab->aura_dmg, ab->aura_dmg_type,
                                           1.0, 0.0, 0.0, 0.0, 0.0, false);
                        }
                    }
                }
            }

            /* 5. Flying Bomb Drop */
            if ((ab->flags & SH_EAB_FLY_BOMB) && sh_unit_is_flying_fast(b, e) &&
                ab->bomb_interval > 0.0 && (ab->bomb_charges != 0) &&
                !(ab->silenceable && is_unit_silenced(b, e))) {
                ab->bomb_acc += dt;
                if (ab->bomb_acc >= ab->bomb_interval - 1e-9) {
                    ab->bomb_acc -= ab->bomb_interval;
                    const ShUnitStats *es = sh_unit_stats_fast(b, e);
                    double r2 = ab->bomb_radius * ab->bomb_radius;
                    double dmg = es->atk * (ab->bomb_atk_scale > 0.0 ? ab->bomb_atk_scale : 1.0);
                    bool hit_any = false;
                    for (int32_t j = 0; j < b->ally_count; j++) {
                        int32_t aslot = b->ally_slots[j];
                        ShUnit *u = &b->units[aslot];
                        if (!ally_area_selectable(b, e, u, false)) continue;
                        if (dist2_units(e, u) <= r2 + 1e-9) {
                            hit_any = true;
                            sh_deal_damage(b, eslot, aslot, dmg, SH_DMG_PHYS, 1.0,
                                           0.0, 0.0, 0.0, 0.0, false);
                        }
                    }
                    if (hit_any) {
                        ab->bomb_drops++;
                        if (ab->bomb_charges > 0) ab->bomb_charges--;
                    }
                }
            }
        }

        /* Boss shared pool HP sync & HP-ratio phase transitions */
        ShBossRuntime *br = slot_boss_rt(er, b, eslot);
        if (br && e->alive) {
            if (e->is_boss && b->cfg.has_shared_boss) {
                e->hp = b->shared_boss_hp;
                br->last_synced_pool_hp = b->shared_boss_hp;
            }
            double max_hp = (e->is_boss && b->cfg.has_shared_boss && b->shared_boss_max_hp > 0.0)
                                ? b->shared_boss_max_hp
                                : sh_unit_stats_fast(b, e)->max_hp;
            double hp_ratio = (max_hp > 0.0) ? (e->hp / max_hp) : 1.0;

            if (br->phase == 1 && br->spec.phase_hp_ratio > 0.0 && hp_ratio <= br->spec.phase_hp_ratio + 1e-9) {
                boss_trigger_phase_transition(b, er, br, e);
            } else if (br->spec.boss_id == SH_BOSS_4 && br->phase == 2 && hp_ratio <= 0.34 + 1e-9) {
                boss_trigger_phase_transition(b, er, br, e);
            }
        }
    }
}

/* =========================================================================
 * Public installation entry points
 * ========================================================================= */

void sh_content_install_enemies(ShBattle *b, ShEnemyRulesCtx *er) {
    if (!b || !er || !b->hooks || er->enemies_installed) return;
    er->enemies_installed = true;

    ShHookBus *h = b->hooks;
    int32_t n = 0;
    er->enemy_hooks[n++] = sh_hooks_on(h, SH_HOOK_ENEMY_SPAWN, hook_enemy_spawn, er, SH_PRIO_ENEMY_SPAWN, -1, false);
    er->enemy_hooks[n++] = sh_hooks_on(h, SH_HOOK_HIT, hook_enemy_hit_out, er, SH_PRIO_ENEMY_HIT_OUT, -1, false);
    er->enemy_hooks[n++] = sh_hooks_on(h, SH_HOOK_HIT, hook_chalice_share, er, SH_PRIO_CHALICE_SHARE, -1, false);
    er->enemy_hooks[n++] = sh_hooks_on(h, SH_HOOK_HIT, hook_enemy_hit_in, er, SH_PRIO_ENEMY_HIT_IN, -1, false);
    er->enemy_hooks[n++] = sh_hooks_on(h, SH_HOOK_KILL, hook_enemy_kill, er, SH_PRIO_ENEMY_KILL, -1, false);
    er->enemy_hooks[n++] = sh_hooks_on(h, SH_HOOK_DAMAGED, hook_enemy_damaged, er, SH_PRIO_ENEMY_DISPATCH, -1, false);
    er->enemy_hooks[n++] = sh_hooks_on(h, SH_HOOK_BEFORE_ATTACK, hook_enemy_before_attack, er, SH_PRIO_ENEMY_DISPATCH, -1, false);
    er->enemy_hooks[n++] = sh_hooks_on(h, SH_HOOK_ATTACK, hook_enemy_attack, er, SH_PRIO_ENEMY_DISPATCH, -1, false);
    er->enemy_hooks[n++] = sh_hooks_on(h, SH_HOOK_BLOCKED, hook_enemy_blocked, er, SH_PRIO_ENEMY_DISPATCH, -1, false);
    er->enemy_hooks[n++] = sh_hooks_on(h, SH_HOOK_DEATH, hook_enemy_death, er, SH_PRIO_ENEMY_DISPATCH, -1, false);
    er->enemy_hooks[n++] = sh_hooks_on(h, SH_HOOK_STATUS_APPLIED, hook_enemy_status_applied, er, SH_PRIO_ENEMY_DISPATCH, -1, false);
    er->enemy_hooks[n++] = sh_hooks_on(h, SH_HOOK_ELEMENT_BURST, hook_enemy_element_burst, er, SH_PRIO_ENEMY_DISPATCH, -1, false);
    er->enemy_hooks[n++] = sh_hooks_on(h, SH_HOOK_HEAL, hook_enemy_heal_bleed, er, SH_PRIO_ENEMY_HEAL_BLEED, -1, false);
    er->enemy_hooks[n++] = sh_hooks_on(h, SH_HOOK_TICK, hook_enemy_tick, er, SH_PRIO_ENEMY_DISPATCH, -1, false);
    er->enemy_hook_count = n;
}

void sh_content_install_bosses(ShBattle *b, ShEnemyRulesCtx *er) {
    if (!b || !er || !b->hooks) return;
    sh_content_install_enemies(b, er);
    if (er->bosses_installed) return;
    er->bosses_installed = true;

    ShHookBus *h = b->hooks;
    int32_t n = 0;
    er->boss_hooks[n++] = sh_hooks_on(h, SH_HOOK_ENEMY_SPAWN, hook_boss_spawn, er, SH_PRIO_BOSS_SPAWN, -1, false);
    er->boss_hooks[n++] = sh_hooks_on(h, SH_HOOK_ELEMENT_HIT, hook_boss_element_hit, er, SH_PRIO_BOSS_EROSION_IMMUNE, -1, false);
    er->boss_hook_count = n;
}
